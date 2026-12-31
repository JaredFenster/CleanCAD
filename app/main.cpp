#include "cc/doc/Document.h"
#include "cc/doc/Regen.h"
#include "cc/doc/Progress.h"
#include "cc/doc/Project.h"

#include <nlohmann/json.hpp>
#include "cc/kernel/DemoParts.h"
#include "cc/kernel/Faults.h"
#include "cc/kernel/Mesh.h"
#include "cc/py/AppHooks.h"
#include "cc/ui/AddinForm.h"
#include "cc/py/Embed.h"
#include "cc/render/Viewport.h"
#include "cc/ui/ActivityPanel.h"
#include "cc/ui/MainWindow.h"
#include "cc/ui/AgentTabBar.h"
#include "cc/ui/Theme.h"
#include "cc/ui/SketchEditor.h"

#include <cstdlib>
#include <QLabel>
#include <QSettings>
#include <QStandardPaths>
#include <QApplication>
#include <optional>
#include <QContextMenuEvent>
#include <QAbstractItemView>
#include <QPointer>
#include <QTranslator>
#include <QDialog>
#include <QMessageBox>
#include <QTabBar>
#include <QEnterEvent>
#include <QMenu>
#include <QComboBox>
#include <QCheckBox>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <cstdlib>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QKeySequenceEdit>
#include <QListWidget>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QPainter>
#include <QPixmap>
#include <QIcon>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QKeySequence>
#include <QAction>
#include <QWheelEvent>
#include <QMouseEvent>
#include <QSocketNotifier>
#include <QTimer>
#include <QTreeWidget>
#include <QTableWidget>
#include <QTreeWidgetItemIterator>

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <Standard_Failure.hxx>

#include <exception>
#include <functional>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <future>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <random>
#include <set>
#include <string>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

// What a failure that got as far as the event loop is told to (the window's status line, flagged), once there's a window.
std::function<void(const QString&)> g_reportFailure;

// How deep the main thread is in waits that pump its events (a rebuild waited for here: Regenerator::setWaitHook).
int g_mainPumping = 0;

// Calls from other threads carried to this one (cc::py::setMainPoster: a script's cc.app.* and its ops on the designs the window
// shows), run in the order they came, one at a time: one that pumps events here (a rebuild waited for) doesn't start the next
// inside it, that waits till it's done. At the app's end (close) the event loop no longer runs them: whoever waits for the
// script thread then serves them (serve: run, or refused once it's given up).
class MainCalls : public QObject {
public:
    using Task = std::function<void(bool run)>;
    void post(Task task)
    {
        {
            std::lock_guard lock(m_mutex);
            m_tasks.push_back(std::move(task));
            if (m_closing) {
                m_cv.notify_all();
                return;
            }
            if (m_posted)
                return;
            m_posted = true;
        }
        QMetaObject::invokeMethod(this, [this] { drain(); }, Qt::QueuedConnection);
    }
    // (This thread.) Is a call running here now: a thread waits for it (and so holds no GIL)?
    bool serving() const { return m_running; }
    void close()
    {
        std::lock_guard lock(m_mutex);
        m_closing = true;
    }
    // (Closing, this thread.) What's asked meanwhile, run (or refused) for up to ms.
    void serve(int ms, bool run)
    {
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait_for(lock, std::chrono::milliseconds(ms), [&] { return !m_tasks.empty(); });
        }
        while (std::optional<Task> t = pop())
            (*t)(run);
    }

private:
    std::optional<Task> pop()
    {
        std::lock_guard lock(m_mutex);
        if (m_tasks.empty())
            return std::nullopt;
        Task t = std::move(m_tasks.front());
        m_tasks.pop_front();
        return t;
    }
    void drain()
    {
        {
            std::lock_guard lock(m_mutex);
            m_posted = false;
        }
        if (m_running)
            return;   // (inside one that pumps: it takes these when it's done)
        m_running = true;
        while (std::optional<Task> t = pop())
            (*t)(true);
        m_running = false;
    }
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<Task> m_tasks;
    bool m_posted = false;
    bool m_closing = false;
    bool m_running = false;
};

void reportFailure(const std::string& where, const std::string& what)
{
    spdlog::error("{} failed: {}", where, what);
    spdlog::default_logger()->flush();
    if (g_reportFailure)
        g_reportFailure(QString::fromStdString("Something went wrong (" + what + "); nothing was lost: what failed was undone"));
}

// An exception thrown in an event handler (a click, a key, a timer) and caught by nothing on the way: reported and
// the event dropped, instead of the whole app ending (std::terminate) with the user's work in it.
class GuardedApplication : public QApplication {
public:
    using QApplication::QApplication;
    bool notify(QObject* receiver, QEvent* event) override
    {
        try {
            return QApplication::notify(receiver, event);
        } catch (const std::exception& e) {
            reportFailure(eventName(receiver, event), e.what());
        } catch (const Standard_Failure& e) {
            reportFailure(eventName(receiver, event), std::string("the geometry kernel: ") + (e.GetMessageString() ? e.GetMessageString() : "?"));
        } catch (...) {
            reportFailure(eventName(receiver, event), "an unknown error");
        }
        return false;
    }

private:
    static std::string eventName(QObject* receiver, QEvent* event)
    {
        std::string who = receiver ? receiver->metaObject()->className() : "?";
        if (receiver && !receiver->objectName().isEmpty())
            who += " '" + receiver->objectName().toStdString() + "'";
        return who + " (event " + std::to_string(event ? int(event->type()) : -1) + ")";
    }
};

// Where the log goes (beside the journals): <state>/logs/cleancad.log, kept for the last session and this one.
void startLogFile()
{
    try {
        const fs::path dir = cc::doc::Document::defaultRecoveryDir().parent_path() / "logs";
        fs::create_directories(dir);
        const fs::path now = dir / "cleancad.log", before = dir / "cleancad.previous.log";
        std::error_code ec;
        if (fs::exists(now, ec)) {
            fs::remove(before, ec);
            fs::rename(now, before, ec);
        }
        auto console = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
        auto file = std::make_shared<spdlog::sinks::basic_file_sink_mt>(now.string(), true);
        auto logger = std::make_shared<spdlog::logger>("cleancad", spdlog::sinks_init_list{console, file});
        logger->flush_on(spdlog::level::warn);
        spdlog::set_default_logger(logger);
        spdlog::flush_every(std::chrono::seconds(2));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "no log file: %s\n", e.what());
    }
    // A failure nothing can catch: said in the log before the end (the journal has the work: the next start
    // brings it back).
    std::set_terminate([] {
        std::string what = "no exception";
        if (const std::exception_ptr p = std::current_exception()) {
            try {
                std::rethrow_exception(p);
            } catch (const std::exception& e) {
                what = e.what();
            } catch (const Standard_Failure& e) {
                what = e.GetMessageString() ? e.GetMessageString() : "a kernel failure";
            } catch (...) {
                what = "an unknown exception";
            }
        }
        spdlog::critical("terminating: {}", what);
        spdlog::default_logger()->flush();
        std::abort();
    });
}

cc::render::GraphicsApi pickApi(const QString& requested)
{
    using cc::render::GraphicsApi;
    if (requested == "d3d12") return GraphicsApi::Direct3D12;
    if (requested == "d3d11") return GraphicsApi::Direct3D11;
    if (requested == "vulkan") return GraphicsApi::Vulkan;
    if (requested == "opengl") return GraphicsApi::OpenGL;
    if (!requested.isEmpty() && requested != "auto")
        spdlog::warn("unknown --api '{}', using the platform default", requested.toStdString());
#if defined(Q_OS_WIN)
    // D3D11: same frame rate as D3D12 here, but less CPU per frame and steadier worst frames.
    return GraphicsApi::Direct3D11;
#else
    // WSLg exposes the GPU through Mesa's D3D12 layer, which is solid for OpenGL.
    if (qEnvironmentVariableIsSet("WSL_DISTRO_NAME"))
        return GraphicsApi::OpenGL;
    return GraphicsApi::Vulkan;
#endif
}

// WSLg: Mesa falls back to its software rasterizer unless told to use the D3D12 driver, and then
// picks the first adapter (often the integrated GPU). Prefer the GPU path, and the NVIDIA GPU when
// its driver is there. Anything already set in the environment wins.
void configureWslGpu()
{
#if !defined(Q_OS_WIN)
    if (!qEnvironmentVariableIsSet("WSL_DISTRO_NAME"))
        return;
    if (!qEnvironmentVariableIsSet("GALLIUM_DRIVER"))
        qputenv("GALLIUM_DRIVER", "d3d12");
    if (!qEnvironmentVariableIsSet("MESA_D3D12_DEFAULT_ADAPTER_NAME") && QFile::exists("/usr/lib/wsl/lib/libcuda.so"))
        qputenv("MESA_D3D12_DEFAULT_ADAPTER_NAME", "NVIDIA");
#endif
}

std::shared_ptr<const cc::kernel::MeshData> meshOf(const TopoDS_Shape& shape, double deflection)
{
    cc::kernel::TessellationParams tp;
    tp.linearDeflection = deflection;
    tp.angularDeflection = deflection > 0 ? std::clamp(deflection * 6.0, 0.08, 0.5) : tp.angularDeflection;
    auto m = std::make_shared<cc::kernel::MeshData>(cc::kernel::tessellate(shape, tp));
    m->buildPickData();
    return m;
}

// --demo N: N x N copies of one bracket (one mesh, instanced).
std::vector<cc::render::SceneObject> demoScene(int n)
{
    const TopoDS_Shape shape = cc::kernel::makeDemoBracket();
    auto mesh = meshOf(shape, 0);
    std::vector<cc::render::SceneObject> objs;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            cc::render::SceneObject o;
            o.id = "demo" + std::to_string(i) + "_" + std::to_string(j);
            o.mesh = mesh;
            o.shape = shape;
            o.transform.translate(float(i) * 100.f, float(j) * 70.f, 0.f);
            objs.push_back(std::move(o));
        }
    return objs;
}

// --assembly UxC: U different bracket variants (finely tessellated), C copies of each, spread
// out with random orientations. Variants are built in parallel.
std::vector<cc::render::SceneObject> assemblyScene(int unique, int copies, double deflection)
{
    QElapsedTimer t;
    t.start();
    using Part = std::pair<TopoDS_Shape, std::shared_ptr<const cc::kernel::MeshData>>;
    std::vector<std::future<Part>> jobs;
    for (int v = 0; v < unique; ++v)
        jobs.push_back(std::async(std::launch::async, [v, deflection] {
            const TopoDS_Shape s = cc::kernel::makeDemoBracketVariant(v);
            return Part{s, meshOf(s, deflection)};
        }));
    std::vector<Part> parts;
    size_t tris = 0;
    for (auto& j : jobs) {
        parts.push_back(j.get());
        tris += parts.back().second->triangleCount();
    }
    const int total = unique * copies;
    const int side = int(std::ceil(std::cbrt(double(total))));
    std::mt19937 rng(42);
    std::uniform_real_distribution<float> angle(0.f, 360.f);
    std::vector<cc::render::SceneObject> objs;
    for (int k = 0; k < total; ++k) {
        cc::render::SceneObject o;
        o.id = "part" + std::to_string(k);
        o.mesh = parts[size_t(k % unique)].second;
        o.shape = parts[size_t(k % unique)].first;
        o.transform.translate(float(k % side) * 140.f, float((k / side) % side) * 140.f, float(k / (side * side)) * 140.f);
        o.transform.rotate(angle(rng), 0.3f, 0.5f, 0.8f);
        const int hue = (k * 37) % 360;
        o.color = QColor::fromHsv(hue, 40, 200);
        objs.push_back(std::move(o));
    }
    spdlog::info("assembly: {} objects, {} unique meshes, {:.2f} M triangles ({:.2f} M drawn), built in {:.1f} s",
                 total, unique, double(tris) / 1e6, double(tris) * copies / 1e6, t.nsecsElapsed() / 1e9);
    return objs;
}

// Every menu that comes up, for scripts: what it offered, and (if asked beforehand) the entry it was answered with. A context
// menu's exec() would otherwise hold a script till someone clicked it.
class MenuWatcher : public QObject {
public:
    std::optional<QString> next;   // the entry the next menu is answered with; "" closes it untouched
    nlohmann::json seen = nlohmann::json::array();

    static void entries(const QMenu* menu, const QString& prefix, nlohmann::json& out)
    {
        for (QAction* a : menu->actions()) {
            if (a->isSeparator() || !a->isVisible())
                continue;
            const QString text = prefix + a->text().remove(QLatin1Char('&'));
            if (a->menu())
                entries(a->menu(), text + QStringLiteral(" > "), out);
            else
                out.push_back({{"text", text.toStdString()}, {"enabled", a->isEnabled()}, {"checked", a->isChecked()}});
        }
    }
    static QAction* find(const QMenu* menu, const QString& want, const QString& prefix = {})
    {
        for (QAction* a : menu->actions()) {
            if (a->isSeparator())
                continue;
            const QString text = prefix + a->text().remove(QLatin1Char('&'));
            if (a->menu()) {
                if (QAction* hit = find(a->menu(), want, text + QStringLiteral(" > ")))
                    return hit;
            } else if (text.compare(want, Qt::CaseInsensitive) == 0) {
                return a;
            }
        }
        return nullptr;
    }
    bool eventFilter(QObject* o, QEvent* e) override
    {
        if (e->type() != QEvent::Show || !next)
            return false;
        auto* menu = qobject_cast<QMenu*>(o);
        if (!menu || menu->parentWidget() && qobject_cast<QMenu*>(menu->parentWidget()))
            return false;   // (a submenu: its parent's the one answered)
        nlohmann::json items = nlohmann::json::array();
        entries(menu, {}, items);
        const QString want = *next;
        next.reset();
        nlohmann::json row{{"name", menu->objectName().toStdString()}, {"items", items}, {"answered", want.toStdString()}};
        QAction* hit = want.isEmpty() ? nullptr : find(menu, want);
        row["found"] = want.isEmpty() || hit != nullptr;
        seen.push_back(row);
        QPointer<QMenu> m(menu);
        QPointer<QAction> a(hit);
        QTimer::singleShot(0, menu, [m, a] {
            if (m)
                m->close();
            if (a && a->isEnabled())
                a->trigger();
        });
        return false;
    }
};

// English plurals: "%n edge(s)", "%n body(ies)". Qt only resolves them through a translator, and there are no translations.
class EnglishPlurals : public QTranslator {
public:
    bool isEmpty() const override { return false; }
    QString translate(const char*, const char* source, const char*, int n) const override
    {
        QString text = QString::fromUtf8(source);
        if (n < 0 || !text.contains(QLatin1Char('(')))
            return {};
        text.replace(QStringLiteral("(ies)"), n == 1 ? QStringLiteral("y") : QStringLiteral("ies"));
        text.replace(QStringLiteral("(s)"), n == 1 ? QString() : QStringLiteral("s"));
        return text;
    }
};

// The main thread's stall watchdog: a 50 ms timer on it stamps a beat (it fires in every event loop, the pumped waits'
// included, so a wait kept alive isn't a stall); a thread watching the beat notices when it hasn't come for 250 ms and
// samples what the main thread is in (cc::doc::StallScope's labels). When it's back it logs how long and where:
// "main thread stalled 1840 ms in: script call op > op feature.add (90%)"; still stalled after 5 s, it says so
// every 5 s (a hang leaves a trace before it's killed). CLEANCAD_STALL_MS sets the threshold.
class StallWatchdog {
public:
    StallWatchdog()
    {
        cc::doc::StallScope::watchThisThread();
        const int env = qEnvironmentVariableIntValue("CLEANCAD_STALL_MS");
        m_threshold = env > 0 ? env : 250;
        m_beat = nowMs();
        m_timer.setInterval(50);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            m_beat = nowMs();
            cc::doc::StallScope::beat();
        });
        m_timer.start();
        m_thread = std::thread([this] { watch(); });
    }
    ~StallWatchdog()
    {
        m_stop = true;
        if (m_thread.joinable())
            m_thread.join();
    }

private:
    static int64_t nowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    void watch()
    {
        bool stalled = false;
        int64_t since = 0, nextNote = 0;
        std::map<std::string, int> where;
        const auto summary = [&] {
            int total = 0;
            for (const auto& [k, n] : where)
                total += n;
            std::vector<std::pair<int, std::string>> top;
            for (const auto& [k, n] : where)
                top.emplace_back(n, k);
            std::sort(top.rbegin(), top.rend());
            std::string out;
            for (size_t i = 0; i < top.size() && i < 3; ++i) {
                if (!out.empty())
                    out += "; ";
                out += (top[i].second.empty() ? std::string("(no label)") : top[i].second) + " (" +
                       std::to_string(total ? top[i].first * 100 / total : 0) + "%)";
            }
            return out;
        };
        while (!m_stop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            const int64_t now = nowMs(), beat = m_beat;
            if (now - beat > m_threshold) {
                if (!stalled) {
                    stalled = true;
                    since = beat;
                    nextNote = now + 5000;
                    where.clear();
                }
                ++where[cc::doc::StallScope::current()];
                if (now >= nextNote) {
                    spdlog::warn("main thread stalled for {} ms so far, in: {}", now - since, summary());
                    nextNote += 5000;
                }
            } else if (stalled) {
                stalled = false;
                const int64_t ms = beat - since;
                const std::string in = summary();
                spdlog::warn("main thread stalled {} ms in: {}", ms, in);
                cc::doc::StallScope::record(double(ms), in);
            }
        }
    }
    QTimer m_timer;
    std::atomic<int64_t> m_beat{0};
    int m_threshold = 250;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
};

struct BridgeStdio {
    int in = -1;
    int out = -1;
};

// `--bridge`: stdin/stdout carry the bridge protocol. Take them first, then point fds 0 and 1
// (and Windows' standard handles) elsewhere, so nothing else -- logs, a stray print, native
// code -- can ever write into the protocol stream.
BridgeStdio takeStdioForBridge()
{
    BridgeStdio s;
#if defined(_WIN32)
    s.in = _dup(0);
    s.out = _dup(1);
    _setmode(s.in, _O_BINARY);
    _setmode(s.out, _O_BINARY);
    const int nul = _open("NUL", _O_RDONLY);
    _dup2(nul, 0);
    _close(nul);
    _dup2(_fileno(stderr), 1);
    SetStdHandle(STD_INPUT_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(0)));
    SetStdHandle(STD_OUTPUT_HANDLE, GetStdHandle(STD_ERROR_HANDLE));
#else
    s.in = dup(0);
    s.out = dup(1);
    const int nul = open("/dev/null", O_RDONLY);
    dup2(nul, 0);
    close(nul);
    dup2(2, 1);
#endif
    return s;
}

// The offscreen platform (headless UI tests, automation in an offscreen app) says "This plugin does not support
// raise()" for every window shown: dozens of lines in each entry's output that mean nothing. Those alone are dropped.
QtMessageHandler g_qtHandler = nullptr;
void quietQtMessages(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (message.startsWith(QLatin1String("This plugin does not support")))
        return;
    if (g_qtHandler)
        g_qtHandler(type, context, message);
    else
        std::fprintf(stderr, "%s\n", qPrintable(qFormatLogMessage(type, context, message)));
}

bool hasArg(int argc, char** argv, const char* name)
{
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], name) == 0)
            return true;
    return false;
}

} // namespace

int main(int argc, char** argv)
{
    // Version queries need no GUI, script thread, preferences or graphics initialization.
    if (argc == 2 && (std::strcmp(argv[1], "--version") == 0 || std::strcmp(argv[1], "-v") == 0)) {
        std::printf("CleanCAD %s\n", CC_APP_VERSION);
        return 0;
    }
    // Git and update workers run without a window, graphics, bridge or recovery session.
    const bool gitWorker = argc == 3 && std::strcmp(argv[1], "--git-worker") == 0;
    if (gitWorker || (argc == 3 && std::strcmp(argv[1], "--update-worker") == 0)) {
        cc::py::startScriptThread();
        int result = 1;
        cc::py::runScriptAndWait([&] {
            if (!cc::py::startPython({argv[0]})) return;
            const std::string call = !gitWorker && std::strcmp(argv[2], "--self-test") == 0 ? "self_test()" :
                "main(" + nlohmann::json(std::string(argv[2])).dump() + ")";
            const std::string module = gitWorker ? "cleancad._git_panel" : "cleancad._updater";
            result = int(cc::py::evalPythonInt("__import__('" + module + "', fromlist=['main'])." + call, 1));
        });
        cc::py::stopScriptThread();
        return result;
    }
    cc::kernel::installFaultHandling();   // (a kernel fault in a feature: that feature red, not the app gone)
    const bool bridgeMode = hasArg(argc, argv, "--bridge");
    // Python lives on a thread of its own, the script thread: started there, every entry run there (py/include/cc/py/Embed.h).
    cc::py::startScriptThread();
    BridgeStdio bridgeIo;
    if (bridgeMode) {
        bridgeIo = takeStdioForBridge();
        // A CleanCAD already running? Then this process is only a relay to it.
        bool relayed = false;
        cc::py::runScriptAndWait([&] {
            if (!cc::py::startPython({}))
                return;
            const std::string expr = "int(__import__('cleancad._bridge', fromlist=['_']).relay_if_running(" +
                                     std::to_string(bridgeIo.in) + ", " + std::to_string(bridgeIo.out) + "))";
            relayed = cc::py::evalPythonInt(expr, 0) == 1;
        });
        if (relayed) {
            cc::py::stopScriptThread();   // (Python finalised there)
            return 0;
        }
    }

    configureWslGpu();
    g_qtHandler = qInstallMessageHandler(quietQtMessages);
    GuardedApplication app(argc, argv);
    startLogFile();
    QApplication::setOrganizationName("CleanCAD");
    QApplication::setApplicationName("CleanCAD");
    {
        // The logo (app/logo, drawn by scripts/make_logo.py): every window's title bar and the taskbar. (The .exe's own
        // icon, which Explorer and shortcuts show, is app/cleancad.rc's.)
        QIcon logo;
        for (int s : {16, 20, 24, 32, 40, 48, 64, 128, 256, 512})
            logo.addFile(QStringLiteral(":/logo/cleancad-%1.png").arg(s), QSize(s, s));
        QApplication::setWindowIcon(logo);
    }
    static EnglishPlurals plurals;
    QCoreApplication::installTranslator(&plurals);
    // Another instance beside this one (a test, another checkout) keeps its settings to itself, like its journals.
    if (const QByteArray state = qgetenv("CLEANCAD_STATE_DIR"); !state.isEmpty()) {
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, QString::fromLocal8Bit(state) + QStringLiteral("/settings"));
    }
    QApplication::setApplicationVersion(CC_APP_VERSION);

    QCommandLineParser cli;
    cli.setApplicationDescription("CleanCAD");
    cli.addHelpOption();
    cli.addVersionOption();
    cli.addPositionalArgument("design", "A design to open: a part (.ccd) or an assembly (.cca).", "[design.ccd]");
    cli.addOption({"api", "Graphics API: auto, d3d12, d3d11, vulkan, opengl.", "api", "auto"});
    cli.addOption({"python", "Run a Python file at start-up (repeatable).", "file"});
    cli.addOption({"exec", "Run Python code at start-up (repeatable).", "code"});
    cli.addOption({"no-python", "Don't start Python."});
    cli.addOption({"no-recover", "Don't recover unsaved work from the last session."});
    cli.addOption({"bridge", "Serve the bridge protocol on stdin/stdout (cleancad_bridge.py starts this); "
                             "relays to a CleanCAD that is already running."});
    cli.addOption({"no-bridge-server", "Don't accept bridge connections on localhost."});
    cli.addOption({"screenshot", "Save the viewport to <png> once the design is built, and exit.", "png"});
    cli.addOption({"bench", "Orbit the scene for <frames> frames, print frame times and picking speed, and exit.", "frames"});
    cli.addOption({"demo", "Show <n> x <n> copies of a demo part (one mesh, instanced) instead of a design.", "n"});
    cli.addOption({"assembly", "Show a benchmark assembly: <unique>x<copies> bracket variants.", "UxC"});
    cli.addOption({"animate", "Spin the first <n> objects of a demo or assembly every frame.", "n"});
    cli.addOption({"deflection", "Tessellation tolerance (mm) of the benchmark assembly.", "mm"});
    cli.addOption({"size", "Window size in logical pixels.", "WxH"});
    cli.addOption({"ui-sheet", "Write every icon and toolbar dropdown as PNGs to <dir>, and exit.", "dir"});
    cli.process(app);

    cc::ui::MainWindow window(pickApi(cli.value("api")));
    g_reportFailure = [&window](const QString& message) { window.flagFailure(message); };
    cc::render::Viewport* vp = window.viewport();
    if (cli.isSet("ui-sheet")) {
        window.resize(1600, 900);
        window.writeUiSheet(cli.value("ui-sheet"));
        cc::py::stopScriptThread();
        return 0;
    }
    if (cli.isSet("bench"))
        vp->setVSync(false);   // measure what the renderer can do, not the display's refresh rate

    const bool demo = cli.isSet("demo") || cli.isSet("assembly") || cli.isSet("bench");
    QString startMessage;
    bool recoverLater = false;
    if (demo) {
        if (cli.isSet("assembly")) {
            const QStringList uc = cli.value("assembly").split('x');
            const int unique = std::max(1, uc.value(0).toInt());
            const int copies = std::max(1, uc.value(1, "1").toInt());
            const double deflection = cli.isSet("deflection") ? cli.value("deflection").toDouble() : 0.02;
            vp->setScene(assemblyScene(unique, copies, deflection), true);
        } else {
            vp->setScene(demoScene(std::max(1, cli.value("demo").toInt())), true);
        }
        const int animated = std::min<int>(cli.value("animate").toInt(), int(vp->scene().objects().size()));
        if (animated > 0) {
            // Spin objects about their own axes: transforms only, meshes untouched.
            std::vector<QMatrix4x4> base;
            for (int i = 0; i < animated; ++i)
                base.push_back(vp->scene().objects()[size_t(i)].transform);
            vp->setAnimation([base](cc::render::Scene& scene, double seconds) {
                for (size_t i = 0; i < base.size(); ++i) {
                    QMatrix4x4 m = base[i];
                    m.rotate(float(seconds * 90.0 + double(i) * 7.0), 0.f, 0.f, 1.f);
                    scene.setTransform(i, m);
                }
            });
        }
    } else {
        std::shared_ptr<cc::doc::Document> doc;
        const QStringList files = cli.positionalArguments();
        if (!files.isEmpty()) {
            try {
                doc = std::shared_ptr<cc::doc::Document>(cc::doc::Document::open(files.first().toStdString(), true));   // (shown)
            } catch (const std::exception& e) {
                spdlog::error("{}", e.what());
            }
        }
        if (doc) {
            window.setDocument(doc);
        } else if (cli.isSet("no-recover")) {
            window.setDocument(std::make_shared<cc::doc::Document>());
        } else {
            // Restore only the saved tabs from the last session. Unsaved journals are listed separately below.
            window.restoreSession();
            if (!window.document())
                window.setDocument(std::make_shared<cc::doc::Document>());
        }
        if (!cli.isSet("no-recover")) {
            window.setRememberSession(true);
            recoverLater = true;
        }
    }

    // Calls from the script thread (and any other) carried here: cc.app.*, and the ops on the designs the window shows.
    MainCalls calls;
    cc::py::setMainPoster([&calls](std::function<void(bool)> task) { calls.post(std::move(task)); }, std::this_thread::get_id());
    // Python asked for from this thread (an add-in command clicked, Scripts and Add-ins' Run, Fusion's import): while a script
    // waits on this thread (it clicked it: its GIL is free) it runs here and now, as it always did; else it goes to the script
    // thread, after what runs there (the window free meanwhile).
    const auto guiRun = [&calls](const std::string& code) -> bool {
        if (!cc::py::pythonRunning())
            return false;
        if (calls.serving())
            return cc::py::runPythonString(code);
        cc::py::postScript([code] { cc::py::runPythonString(code); });
        return true;
    };
    // (A quick answer wanted here, now: the GIL taken here, for as long as that takes.)
    const auto guiEval = [](const std::string& expression) { return cc::py::evalPythonString(expression); };

    // What Python's cleancad.app sees.
    auto& hooks = cc::py::appHooks();
    // Scripts get the view they asked for at once: a camera transition jumps to its end.
    // (CLEANCAD_SCRIPT_FLIGHTS=1: they don't, to record one.)
    auto settle = [&window, keep = qEnvironmentVariableIntValue("CLEANCAD_SCRIPT_FLIGHTS") != 0] {
        if (!keep) {
            window.scriptWindow()->viewport()->view()->finishFlight();
            window.scriptWindow()->finishPendingOk();   // (an OK whose check was still running: committed)
            window.scriptWindow()->finishGlide();       // (parts gliding into place: there)
        }
    };
    hooks.documentViewCall = [&window](const std::function<void()>& call) { window.withScriptView(call); };
    hooks.agentMarkup = [&window](const std::string& request) { return window.agentMarkup(nlohmann::json::parse(request)).dump(); };
    hooks.documentContext = [&window](std::shared_ptr<cc::doc::Document> d, bool bind) { return window.scriptDocumentContext(std::move(d), bind); };
    hooks.activeDocument = [&window] { return window.scriptDocument(); };
    hooks.inspectDocument = [&window](const std::string& name) {
        const auto documents = window.documents();
        if (name.empty()) {
            auto target = window.scriptDocumentContext(nullptr, false);
            if (!target) target = window.scriptWindow()->document();
            if (target && std::find(documents.begin(), documents.end(), target) == documents.end())
                throw std::runtime_error("The agent's target document was closed; inspect an open design by name");
            return target;
        }
        std::shared_ptr<cc::doc::Document> found;
        for (const auto& doc : documents)
            if (doc->definition()->name == name) {
                if (found) throw std::runtime_error("More than one open design is named '" + name + "'");
                found = doc;
            }
        if (!found) throw std::runtime_error("No open design named '" + name + "'");
        return found;
    };
    hooks.showDocument = [&window](std::shared_ptr<cc::doc::Document> d) { window.showScriptDocument(std::move(d)); };
    hooks.documents = [&window] { return window.documents(); };
    hooks.closeDocument = [&window](std::shared_ptr<cc::doc::Document> d, const std::string& answer) {
        if (d) d->requireWritable();
        if (answer == "cancel")
            return false;
        window.protectScriptDocument(d);
        if (d == window.scriptWindow()->document()) {
            bool closed = false;
            window.withScriptView([&] { closed = window.closeDocument(d, QString::fromStdString(answer), true); });
            return closed;
        }
        if (answer.empty() || answer == "save")
            throw std::runtime_error("Closing a background document requires answer='discard' or 'cancel'; save it with Design.save first");
        return window.closeDocument(std::move(d), QString::fromStdString(answer), true);
    };
    hooks.nextAnswer = [&window](const std::string& answer) { window.scriptWindow()->setNextAnswer(QString::fromStdString(answer)); };
    hooks.screenshot = [&window, settle](const std::string& path, int width, int) {
        settle();
        if (width < 0) {   // the whole window (dialogs, browser, timeline), the view in it
            window.scriptWindow()->refreshNow(false);
            window.scriptWindow()->finishPictures();
            QPixmap all = window.scriptWindow()->grabWorkspace();
            if (!all.save(QString::fromStdString(path)))
                throw std::runtime_error("screenshot failed: " + path);
            return path;
        }
        if (!window.scriptWindow()->screenshotNow(QString::fromStdString(path)))
            throw std::runtime_error("screenshot failed: " + path);
        return path;
    };
    hooks.screenshots = [&window, settle](const std::string& spec) {
        settle();
        window.scriptWindow()->refreshNow(false);
        const auto shots = nlohmann::json::parse(spec);
        const cc::render::Camera saved = window.scriptWindow()->viewport()->camera();
        nlohmann::json out = nlohmann::json::array();
        try {
        for (const auto& s : shots) {
            const std::string path = s.at("path").get<std::string>();
            if (s.contains("yaw") || s.contains("pitch")) {
                window.scriptWindow()->viewport()->view()->setViewDirection(s.value("yaw", -45.0f), s.value("pitch", 35.264f));
                window.scriptWindow()->viewport()->view()->finishFlight();
                const double zoom = s.value("zoom", 1.0);
                if (zoom > 0 && zoom != 1.0) {
                    cc::render::Camera c = window.scriptWindow()->viewport()->camera();
                    c.setPose(c.target(), float(c.distance() / zoom), c.yaw(), c.pitch());
                    window.scriptWindow()->viewport()->flyTo(c);
                }
            } else if (s.contains("view")) {
                const std::string name = s["view"].get<std::string>();
                if (!window.scriptWindow()->restoreNamedView(name) && !window.scriptWindow()->viewport()->setView(QString::fromStdString(name), s.value("zoom", 1.0)))
                    throw std::runtime_error("unknown view '" + name + "' (home, iso, top, bottom, front, back, left, right, or a named view)");
            }
            window.scriptWindow()->viewport()->view()->finishFlight();
            if (!window.scriptWindow()->screenshotNow(QString::fromStdString(path)))
                throw std::runtime_error("screenshot failed: " + path);
            out.push_back(path);
        }
        } catch (...) {
            window.scriptWindow()->viewport()->flyTo(saved);
            window.scriptWindow()->viewport()->view()->finishFlight();
            throw;
        }
        window.scriptWindow()->viewport()->flyTo(saved);   // (the view as it was)
        window.scriptWindow()->viewport()->view()->finishFlight();
        return out.dump();
    };
    hooks.fit = [&window, settle] { window.scriptWindow()->viewport()->fitAll(); settle(); };
    hooks.resetGraphics = [&window] {
        const bool ok = window.scriptWindow()->viewport()->view()->restartGraphics("asked by a script");
        return nlohmann::json{{"ok", ok}, {"restarts", window.scriptWindow()->viewport()->view()->graphicsRestarts()}}.dump();
    };
    hooks.wait = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(std::max(0, ms), &loop, &QEventLoop::quit);
        loop.exec();
    };
    hooks.view = [&window, settle](const std::string& name, double zoom) {
        window.scriptWindow()->refreshNow(false);
        const bool ok = window.scriptWindow()->restoreNamedView(name) || window.scriptWindow()->viewport()->setView(QString::fromStdString(name), zoom);
        settle();
        return ok;
    };
    hooks.status = [&window](const std::string& m) { window.scriptWindow()->showStatus(QString::fromStdString(m)); };
    hooks.play = [&window](const std::string& spec) { window.scriptWindow()->play(spec); };
    hooks.playStats = [&window] { return window.scriptWindow()->playStats(); };
    hooks.playStop = [&window] { window.scriptWindow()->stopPlaying(); };
    hooks.visibility = [&window](const std::string& key, int show) { return window.scriptWindow()->setVisibility(key, show); };
    hooks.command = [&window, settle](const std::string& id) {
        // What the script just built, in the window first: a command opened straight after d.sketch(...) took the
        // sketch as it was before (Extrude's default profile not there, Return extruding nothing).
        window.scriptWindow()->refreshNow(false);
        for (QAction* a : window.scriptWindow()->findChildren<QAction*>(QString::fromStdString(id)))
            if (a->isEnabled()) {
                a->trigger();
                settle();
                return true;
            }
        return false;
    };
    hooks.activity = [&window](const std::string& event) { window.scriptWindow()->activityPanel()->handle(nlohmann::json::parse(event)); };
    hooks.activityAnswer = [&window](int id) { return window.scriptWindow()->activityPanel()->answer(id).dump(); };
    hooks.activityPicks = [&window](bool clear) {
        const std::string out = window.scriptWindow()->activityPanel()->picks().dump();
        if (clear)
            window.scriptWindow()->activityPanel()->clearPicks();
        return out;
    };
    hooks.notifications = [&window] {
        nlohmann::json out = nlohmann::json::array();
        for (const QString& n : window.scriptWindow()->notifications())
            out.push_back(n.toStdString());
        return out.dump();
    };
    hooks.nextFolder = [&window](const std::string& folder) { window.scriptWindow()->setNextFolder(QString::fromStdString(folder)); };
    hooks.imagePixel = [](const std::string& path, double x, double y) {
        const QImage img(QString::fromStdString(path));
        if (img.isNull())
            throw std::runtime_error("can't read " + path);
        const QColor c = img.pixelColor(std::clamp(int(x * img.width()), 0, img.width() - 1), std::clamp(int(y * img.height()), 0, img.height() - 1));
        return nlohmann::json::array({c.red(), c.green(), c.blue()}).dump();
    };
    hooks.addCommand = [&window, guiRun](const std::string& id, const std::string& label, const std::string& icon, const std::string& key, const std::string& group) {
        window.scriptWindow()->addCommand(id, QString::fromStdString(label), QString::fromStdString(icon), QString::fromStdString(key), [id, guiRun] {
            guiRun("import cleancad.addins as _a; _a._fire(" + nlohmann::json(id).dump() + ")");
        }, QString::fromStdString(group));
    };
    hooks.removeCommand = [&window](const std::string& id) { window.scriptWindow()->removeCommand(id); };
    hooks.addinForm = [&window, guiRun](const std::string& spec) {
        cc::ui::showAddinForm(window.scriptWindow(), spec, [guiRun](const std::string& id, const std::string& data) {
            guiRun("import cleancad.addins as _a; _a._form_event(" + nlohmann::json(id).dump() + ", " + nlohmann::json(data).dump() + ")");
        });
    };
    hooks.loadPlugin = [&window](const std::string& path) { window.scriptWindow()->loadPlugin(QString::fromStdString(path)); };
    hooks.pluginLoaded = [&window](const std::string& path) { return window.scriptWindow()->pluginLoaded(QString::fromStdString(path)); };
    hooks.dataDir = [] { return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation).toStdString(); };
    hooks.autostartAddins = [] {
        nlohmann::json out = nlohmann::json::array();
        for (const QString& n : QSettings().value("addins/autostart").toStringList())
            out.push_back(n.toStdString());
        return out.dump();
    };
    hooks.pendingCommands = [&window] {
        nlohmann::json out = nlohmann::json::array();
        for (const QString& id : window.scriptWindow()->pendingCommands())
            out.push_back(id.toStdString());
        return out.dump();
    };
    hooks.theme = [&window](const std::string& spec) {
        namespace th = cc::ui::theme;
        if (spec == "dark" || spec == "light") {
            window.scriptWindow()->setDarkTheme(spec == "dark");
        } else if (!spec.empty()) {
            const auto j = nlohmann::json::parse(spec);
            th::ThemeChoice c = th::currentTheme();
            if (j.contains("preset"))
                c = th::presetChoice(QString::fromStdString(j["preset"].get<std::string>()));
            if (j.contains("mode"))
                c.mode = j["mode"].get<std::string>() == "dark" ? th::Mode::Dark : th::Mode::Light;
            if (j.contains("body"))
                c.body = QString::fromStdString(j["body"].get<std::string>());
            if (j.contains("accent"))
                c.accent = QString::fromStdString(j["accent"].get<std::string>());
            if (j.contains("usage"))
                c.usage = QString::fromStdString(j["usage"].get<std::string>());
            window.scriptWindow()->applyTheme(c);
        }
        const th::ThemeChoice& c = th::currentTheme();
        return nlohmann::json{{"mode", th::dark() ? "dark" : "light"}, {"body", c.body.toStdString()},
                              {"accent", c.accent.toStdString()}, {"usage", c.usage.toStdString()}}.dump();
    };
    hooks.preferences = [&window](const std::string& tab) { window.scriptWindow()->showPreferences(QString::fromStdString(tab)); };
    hooks.nextFile = [&window](const std::string& path) { window.scriptWindow()->setNextFile(QString::fromStdString(path)); };
    // Selection and picking for scripts: items as {"body", "kind": body|face|edge, "index", "topo"}.
    auto itemJson = [&window](const cc::render::SelectionItem& item) {
        // An occurrence's body: its id with the occurrence's path beside it.
        std::string bodyId, occurrence;
        cc::doc::splitObjectId(item.object, bodyId, occurrence);
        nlohmann::json j{{"body", bodyId}};
        if (!occurrence.empty())
            j["occurrence"] = occurrence;
        const int idx = window.scriptWindow()->viewport()->scene().indexOf(item.object);
        const auto* mesh = idx >= 0 ? window.scriptWindow()->viewport()->scene().objects()[size_t(idx)].mesh.get() : nullptr;
        switch (item.kind) {
        case cc::render::PickKind::Face:
            j["kind"] = "face";
            j["index"] = item.index;
            if (mesh && size_t(item.index) < mesh->faces.size())
                j["topo"] = mesh->faces[size_t(item.index)].topoIndex;
            break;
        case cc::render::PickKind::Vertex:
            j["kind"] = "vertex";
            j["index"] = item.index;
            j["topo"] = item.index;   // the vertex map's order is the references' own
            break;
        case cc::render::PickKind::Edge:
            j["kind"] = "edge";
            j["index"] = item.index;
            if (mesh && size_t(item.index) < mesh->edges.size())
                j["topo"] = mesh->edges[size_t(item.index)].topoIndex;
            break;
        default:
            j["kind"] = "body";
        }
        return j;
    };
    hooks.selection = [itemJson, &window] {
        window.scriptWindow()->refreshNow(false);   // the view shows the design's current result
        nlohmann::json out = nlohmann::json::array();
        for (const auto& item : window.scriptWindow()->viewport()->scene().selection)
            out.push_back(itemJson(item));
        // Reference geometry picked in the view: sketch curves / points, construction, origin.
        for (const auto& id : window.scriptWindow()->viewport()->view()->referenceSelection()) {
            nlohmann::json j{{"kind", "reference"}, {"id", id}};
            if (id.rfind("sketch:", 0) == 0 && id.find('/') != std::string::npos) {
                const size_t slash = id.find('/');
                const std::string what = id.substr(slash + 1);
                j["sketch"] = id.substr(7, slash - 7);
                j[what.substr(0, what.find(':'))] = what.substr(what.find(':') + 1);
            }
            out.push_back(j);
        }
        return out.dump();
    };
    window.scriptWindow()->activityPanel()->setSelectionReader([] { return nlohmann::json::parse(cc::py::appHooks().selection()); });
    hooks.select = [&window](const std::string& text) {
        window.scriptWindow()->refreshNow(false);
        const auto items = nlohmann::json::parse(text);
        std::vector<cc::render::SelectionItem> sel;
        std::vector<std::string> refs;
        bool anyRef = items.empty();
        for (const auto& j : items) {
            if (j.value("kind", "") == "reference") {   // reference geometry: {'kind': 'reference', 'id': 'plane:f4' | 'joint:f9' | ...}
                refs.push_back(j.at("id").get<std::string>());
                anyRef = true;
                continue;
            }
            cc::render::SelectionItem it;
            it.object = j.at("body").get<std::string>();
            if (j.contains("occurrence") && j["occurrence"].is_string() && !j["occurrence"].get<std::string>().empty())
                it.object += "@" + j["occurrence"].get<std::string>();
            const std::string kind = j.value("kind", "body");
            it.kind = kind == "face" ? cc::render::PickKind::Face
                    : kind == "edge" ? cc::render::PickKind::Edge
                    : kind == "vertex" ? cc::render::PickKind::Vertex : cc::render::PickKind::Body;
            it.index = it.kind == cc::render::PickKind::Body ? -1 : j.value("index", -1);
            if (window.scriptWindow()->viewport()->scene().indexOf(it.object) < 0)
                throw std::runtime_error("no body '" + it.object + "' in the view");
            sel.push_back(std::move(it));
        }
        window.scriptWindow()->viewport()->scene().selection = std::move(sel);
        if (anyRef) {
            window.scriptWindow()->viewport()->view()->setReferenceSelection(std::move(refs));
            static_cast<cc::render::ReferenceInput&>(*window.scriptWindow()).referenceSelectionChanged();
        }
        window.scriptWindow()->viewport()->sceneChanged();
        emit window.scriptWindow()->viewport()->view()->selectionChanged();   // as a click's: the selection readout and the jog follow
    };
    hooks.editSketch = [&window, settle](const std::string& sketch) {
        window.scriptWindow()->refreshNow(false);
        if (sketch.empty())
            window.scriptWindow()->finishSketch();
        else
            window.scriptWindow()->editSketch(sketch);
        // The sketch's Look At starts once its result is in (a moment later): there, then at its end, as every camera move
        // a script asks for (it eased on after the script went on, and clicks landed where the view had been).
        window.scriptWindow()->refreshNow(false);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        settle();
    };
    hooks.sketchTool = [&window](const std::string& name) {
        using Tool = cc::ui::SketchEditor::Tool;
        static const std::map<std::string, Tool> tools = {
            {"select", Tool::Select}, {"line", Tool::Line}, {"midpoint_line", Tool::MidpointLine}, {"rectangle", Tool::Rectangle},
            {"center_rectangle", Tool::CenterRectangle}, {"circle", Tool::Circle}, {"arc3", Tool::Arc3},
            {"point", Tool::Point}, {"dimension", Tool::Dimension}, {"coincident", Tool::Coincident}, {"pierce", Tool::Pierce},
            {"path_length", Tool::PathLength}, {"equal_length", Tool::EqualLength},
            {"slot", Tool::Slot}, {"polygon", Tool::Polygon}, {"circumscribed_polygon", Tool::CircumPolygon},
            {"edge_polygon", Tool::EdgePolygon}, {"slot_overall", Tool::SlotOverall},
            {"slot_center", Tool::SlotCenter}, {"slot_arc3", Tool::SlotArc3}, {"slot_arc_center", Tool::SlotArcCenter}, {"tangent_circle2", Tool::TangentCircle2}, {"tangent_arc", Tool::TangentArc},
            {"fillet", Tool::Fillet}, {"trim", Tool::Trim}, {"mirror", Tool::Mirror}, {"offset", Tool::Offset},
            {"ellipse", Tool::Ellipse}, {"spline", Tool::Spline}, {"fit_spline", Tool::FitSpline},
            {"conic", Tool::Conic}, {"extend", Tool::Extend}, {"circular_pattern", Tool::CircularPattern},
            {"rectangular_pattern", Tool::RectangularPattern}, {"project", Tool::Project},
            {"curvature", Tool::Curvature}, {"break", Tool::Break}, {"move", Tool::Move}, {"copy", Tool::Copy},
            {"rotate", Tool::Rotate}, {"scale", Tool::Scale}, {"text", Tool::Text},
            {"rect3", Tool::Rect3}, {"circle2", Tool::Circle2}, {"circle3", Tool::Circle3},
            {"arc_center", Tool::ArcCenter}, {"tangent_circle", Tool::TangentCircle}, {"chamfer", Tool::Chamfer},
            {"intersect", Tool::Intersect},
            {"horizontal_vertical", Tool::HorizontalVertical}, {"parallel", Tool::Parallel},
            {"perpendicular", Tool::Perpendicular}, {"tangent", Tool::Tangent}, {"equal", Tool::Equal},
            {"concentric", Tool::Concentric}, {"midpoint", Tool::Midpoint}, {"collinear", Tool::Collinear},
            {"symmetric", Tool::Symmetric}, {"fix", Tool::Fix},
        };
        if (name == "infinite_line") {
            if (!window.scriptWindow()->sketchEditor())
                throw std::runtime_error("not in sketch mode (cc.app.edit_sketch first)");
            window.scriptWindow()->sketchEditor()->setInfiniteLine(true);
            return;
        }
        auto it = tools.find(name);
        if (it == tools.end())
            throw std::runtime_error("unknown sketch tool '" + name + "'");
        if (!window.scriptWindow()->sketchEditor())
            throw std::runtime_error("not in sketch mode (cc.app.edit_sketch first)");
        window.scriptWindow()->sketchEditor()->setTool(it->second);
    };
    hooks.mouse = [&window, settle](const std::string& action, double x, double y, const std::string& button,
                                const std::string& modifiers) {
        window.scriptWindow()->refreshNow(false);
        settle();
        auto* w = window.scriptWindow()->viewport()->view();
        const Qt::MouseButton b = button == "right" ? Qt::RightButton : button == "middle" ? Qt::MiddleButton : Qt::LeftButton;
        Qt::KeyboardModifiers mods;
        if (modifiers.find("ctrl") != std::string::npos)
            mods |= Qt::ControlModifier;
        if (modifiers.find("shift") != std::string::npos)
            mods |= Qt::ShiftModifier;
        if (modifiers.find("alt") != std::string::npos)
            mods |= Qt::AltModifier;
        const QPointF local(x, y);
        const QPointF global = w->mapToGlobal(local);
        auto send = [&](QEvent::Type t, Qt::MouseButton which, Qt::MouseButtons held) {
            QMouseEvent ev(t, local, local, global, which, held, mods);
            QCoreApplication::sendEvent(w, &ev);
        };
        if (action == "press") {
            send(QEvent::MouseButtonPress, b, b);
        } else if (action == "release") {
            send(QEvent::MouseButtonRelease, b, Qt::NoButton);
        } else if (action == "move") {
            send(QEvent::MouseMove, Qt::NoButton, QGuiApplication::mouseButtons());
        } else if (action == "drag") {
            send(QEvent::MouseMove, Qt::NoButton, b);
        } else if (action == "click") {
            send(QEvent::MouseMove, Qt::NoButton, Qt::NoButton);
            send(QEvent::MouseButtonPress, b, b);
            send(QEvent::MouseButtonRelease, b, Qt::NoButton);
        } else if (action == "double") {
            send(QEvent::MouseButtonPress, b, b);
            send(QEvent::MouseButtonRelease, b, Qt::NoButton);
            // QWindow gets the second native press before the double-click notification. Include it in tests: leaving
            // that press armed used to let the final release replace a double-click's selection with a cycling click.
            send(QEvent::MouseButtonPress, b, b);
            send(QEvent::MouseButtonDblClick, b, b);
            send(QEvent::MouseButtonRelease, b, Qt::NoButton);
        } else if (action == "wheel") {
            // (button: the wheel's delta, 120 a notch towards the screen; "left" and the like: one notch)
            int delta = 120;
            try {
                delta = std::stoi(button);
            } catch (...) {
            }
            QWheelEvent ev(local, global, QPoint(), QPoint(0, delta), Qt::NoButton, mods, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(w, &ev);
        } else {
            throw std::runtime_error("mouse action: press, release, move, drag, click, double or wheel");
        }
        QCoreApplication::processEvents();
        settle();
    };
    hooks.postInput = [&window](const std::string& spec) {
        static nlohmann::json found = nlohmann::json::array();   // (what "read" and "state" saw, till asked)
        const nlohmann::json events = nlohmann::json::parse(spec);
        for (const nlohmann::json& e : events)
            QTimer::singleShot(std::max(0, e.value("at", 0)), &window, [&window, e] {
                const std::string kind = e.value("kind", std::string());
                auto* editor = e.contains("pane") ? window.paneById(e.at("pane").get<int>()) : window.scriptWindow();
                if (!editor) return;
                // As the user's: what the busy window holds off holds it off too (ViewWindow::userInput).
                cc::render::ViewWindow::setSimulatingUser(true);
                struct Done {
                    ~Done() { cc::render::ViewWindow::setSimulatingUser(false); }
                } done;
                if (kind == "close_window") {
                    editor->window()->close();
                    return;
                }
                if (kind == "activate_window") {
                    editor->window()->raise();
                    editor->window()->activateWindow();
                    editor->activatePane();
                    return;
                }
                if (kind == "move_window") {
                    editor->window()->move(e.value("x", 0), e.value("y", 0));
                    return;
                }
                if (kind == "read" || kind == "state") {
                    // (Read as they are: widget_text's way refreshes the window first, which waits for the rebuild.)
                    std::string text;
                    if (kind == "state") {
                        text = editor->uiState();
                    } else if (auto* label = editor->findChild<QLabel*>(QString::fromStdString(e.value("widget", std::string())))) {
                        text = label->text().toStdString();
                    } else if (auto* line = editor->findChild<QLineEdit*>(QString::fromStdString(e.value("widget", std::string())))) {
                        text = line->text().toStdString();
                    } else if (auto* tree = editor->findChild<QTreeWidget*>(QString::fromStdString(e.value("widget", std::string())))) {
                        // A tree: JSON, a row each {key, selected, expanded}, and whether a row's name is being edited.
                        nlohmann::json rows = nlohmann::json::array();
                        for (QTreeWidgetItemIterator it(tree); *it; ++it)
                            rows.push_back({{"key", (*it)->data(0, Qt::UserRole + 1).toString().toStdString()},
                                            {"selected", (*it)->isSelected()}, {"expanded", (*it)->isExpanded()}});
                        bool editing = false;   // (a name's editor open: a line edit shown in it)
                        for (QLineEdit* ed : tree->viewport()->findChildren<QLineEdit*>())
                            editing = editing || ed->isVisible();
                        text = nlohmann::json{{"rows", rows}, {"editing", editing}}.dump();
                    }
                    // (t: when it was read, in seconds as Python's time.time())
                    const double t = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
                    found.push_back({{"at", e.value("at", 0)}, {"kind", kind}, {"widget", e.value("widget", std::string())}, {"text", text},
                                     {"t", t}});
                    return;
                }
                QObject* target = editor->viewport()->view();
                QPointF local(e.value("x", 0.0), e.value("y", 0.0)), global;
                if (const std::string name = e.value("widget", std::string()); !name.empty()) {
                    QWidget* w = editor->findChild<QWidget*>(QString::fromStdString(name));
                    if (!w) {
                        spdlog::warn("post_input: no widget '{}'", name);
                        return;
                    }
                    target = w;
                    if (!e.contains("x"))
                        local = QPointF(w->width() / 2.0, w->height() / 2.0);
                    // A tree's row by its key ("row"; "eye": on its eye): the mouse to its viewport there, as a user's.
                    if (auto* tree = qobject_cast<QTreeWidget*>(w); tree && e.contains("row")) {
                        QTreeWidgetItem* found = nullptr;
                        for (QTreeWidgetItemIterator it(tree); *it && !found; ++it)
                            if ((*it)->data(0, Qt::UserRole + 1).toString().toStdString() == e.value("row", std::string()))
                                found = *it;
                        if (!found) {
                            spdlog::warn("post_input: no row '{}'", e.value("row", std::string()));
                            return;
                        }
                        const QRect r = tree->visualItemRect(found);
                        local = e.value("eye", false) ? QPointF(r.left() + 9, r.center().y()) : QPointF(r.left() + 60, r.center().y());
                        if (kind != "key")
                            target = w = tree->viewport();
                    }
                    global = w->mapToGlobal(local);
                } else {
                    global = editor->viewport()->view()->mapToGlobal(local);
                }
                // Native input reaches a QWidgetWindow before Qt routes it to the child widget. Exercise that
                // application-filter path too; sending straight to the widget misses window-level filtering bugs.
                if (e.value("window", false)) {
                    if (auto* w = qobject_cast<QWidget*>(target)) {
                        if (auto* handle = w->window()->windowHandle()) {
                            target = handle;
                            local = handle->mapFromGlobal(global);
                        }
                    }
                }
                const auto button = [](const std::string& b) {
                    return b == "middle" ? Qt::MiddleButton : b == "right" ? Qt::RightButton : b == "left" ? Qt::LeftButton : Qt::NoButton;
                };
                const Qt::MouseButton b = button(e.value("button", std::string("left")));
                if (kind == "wheel") {
                    QWheelEvent ev(local, global, QPoint(), QPoint(0, e.value("delta", 120)), Qt::NoButton, Qt::NoModifier,
                                   Qt::NoScrollPhase, false);
                    QCoreApplication::sendEvent(target, &ev);
                } else if (kind == "press" || kind == "release" || kind == "double") {
                    const QEvent::Type t = kind == "press" ? QEvent::MouseButtonPress : kind == "release" ? QEvent::MouseButtonRelease
                                                                                                         : QEvent::MouseButtonDblClick;
                    QMouseEvent ev(t, local, local, global, b, kind == "release" ? Qt::NoButton : Qt::MouseButtons(b), Qt::NoModifier);
                    QCoreApplication::sendEvent(target, &ev);
                } else if (kind == "move") {
                    QMouseEvent ev(QEvent::MouseMove, local, local, global, Qt::NoButton,
                                   button(e.value("buttons", std::string())), Qt::NoModifier);
                    QCoreApplication::sendEvent(target, &ev);
                } else if (kind == "key") {
                    const QKeySequence seq = QKeySequence::fromString(QString::fromStdString(e.value("key", std::string())));
                    if (seq.isEmpty())
                        return;
                    const QKeyCombination c = seq[0];
                    QKeyEvent down(QEvent::KeyPress, c.key(), c.keyboardModifiers(), QKeySequence(c.key()).toString().toLower());
                    QCoreApplication::sendEvent(target, &down);
                    QKeyEvent up(QEvent::KeyRelease, c.key(), c.keyboardModifiers());
                    QCoreApplication::sendEvent(target, &up);
                } else if (kind == "context") {   // a right-click's menu asked for there
                    QContextMenuEvent ev(QContextMenuEvent::Mouse, local.toPoint(), global.toPoint());
                    QCoreApplication::sendEvent(target, &ev);
                } else {
                    spdlog::warn("post_input: unknown kind '{}'", kind);
                }
            });
        const std::string out = found.dump();
        found = nlohmann::json::array();
        return out;
    };
    // Keys go to an open popup (a dimension's value box) if there is one, else to the view.
    hooks.key = [&window, settle](const std::string& name) {
        // An open menu (a right-click's) counts as the popup too: synthetic input may leave Qt
        // not calling it the active one.
        QWidget* popup = QApplication::activePopupWidget();
        if (!popup)
            for (QWidget* w : QApplication::topLevelWidgets())
                if (w->inherits("QMenu") && w->isVisible())
                    popup = w;
        QObject* target = popup;
        // As a keyboard: keys go to a text field that has the focus (a dialog's value, focused
        // when it opened, ready to type over), not round it to the view.
        if (!target)
            if (QWidget* f = QApplication::focusWidget();
                f && f->isVisible() && f->window() == window.scriptWindow()->viewport()->window() &&
                ((f->inherits("QLineEdit") && !static_cast<QLineEdit*>(f)->isReadOnly()) ||
                 f->inherits("QAbstractSpinBox") || f->inherits("QTextEdit") || f->inherits("QPlainTextEdit")))
                target = f;
        if (!target)
            target = window.scriptWindow()->viewport()->view();
        if (name.size() > 1 && name[0] == '\x01') {   // text (from type())
            const QString text = QString::fromStdString(name.substr(1));
            for (const QChar ch : text) {
                QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
                QCoreApplication::sendEvent(target, &press);
            }
            QCoreApplication::processEvents();
            return;
        }
        const QKeySequence seq(QString::fromStdString(name));
        if (seq.isEmpty())
            throw std::runtime_error("unknown key '" + name + "'");
        const int code = seq[0].key();
        // As the keyboard does: a shortcut first, unless what has the focus wants the key (a
        // value being typed); two enabled commands on one key run neither (Qt's rule).
        if (!popup) {
            const QString ch = code >= Qt::Key_A && code <= Qt::Key_Z ? QString(QChar(code)).toLower() : QString();
            QKeyEvent over(QEvent::ShortcutOverride, code, seq[0].keyboardModifiers(), ch);
            over.ignore();   // (as Qt asks: claimed only if the target accepts it)
            QCoreApplication::sendEvent(target, &over);
            if (!over.isAccepted()) {
                QList<QAction*> hits;
                for (QAction* a : window.scriptWindow()->viewport()->window()->findChildren<QAction*>())
                    if (a->isEnabled() && a->shortcuts().contains(seq))
                        hits.push_back(a);
                if (!hits.isEmpty()) {
                    if (hits.size() == 1)
                        hits[0]->trigger();
                    QCoreApplication::processEvents();
                    settle();
                    return;
                }
            }
        }
        // (A letter to a menu: its text too, as a keyboard gives it: QMenu's mnemonics go by it.)
        const QString text = code == Qt::Key_Return ? QStringLiteral("\r")
                             : (popup || target != window.scriptWindow()->viewport()->view()) && code >= Qt::Key_A && code <= Qt::Key_Z
                                 ? QString(QChar(code)).toLower()
                                 : QString();
        QKeyEvent press(QEvent::KeyPress, code, seq[0].keyboardModifiers(), text);
        QCoreApplication::sendEvent(target, &press);
        QKeyEvent release(QEvent::KeyRelease, code, seq[0].keyboardModifiers(), text);
        QCoreApplication::sendEvent(target, &release);
        QCoreApplication::processEvents();
        settle();
    };
    hooks.widgetInput = [&window](const std::string& name, const std::string& action, double x, double y,
                                  const std::string& button, const std::string& modifiers) {
        if (!(action == "text" && (name.starts_with("progress:") || name.starts_with("activity:") || name == "docTabs")))
            window.scriptWindow()->refreshNow(false);
        static const std::map<std::string, QString> names = {{"timeline", "timelineStrip"}};
        auto it = names.find(name);
        // (Several of one name, a dialog's fields shown by turns (a size list per family): the one shown.)
        QWidget* w = nullptr;
        for (QWidget* c : window.scriptWindow()->findChildren<QWidget*>(it != names.end() ? it->second : QString::fromStdString(name))) {
            if (!w)
                w = c;
            if (c->isVisible()) {
                w = c;
                break;
            }
        }
        if (!w)   // (a popup has no parent)
            for (QWidget* top : QApplication::topLevelWidgets())
                if (top->objectName() == QString::fromStdString(name))
                    w = top;
        if (!w)
            throw std::runtime_error("no widget '" + name + "'");
        if (action == "context") {   // its context menu, as a right-click asks for it: where (x, y), or where a row ("row:<n>", a key, or its text)
            QWidget* target = w;
            QPoint where{int(x), int(y)};
            const QString which = QString::fromStdString(button);
            if (auto* view = qobject_cast<QAbstractItemView*>(w))
                target = view->viewport();
            if (!which.isEmpty()) {
                bool found = false;
                if (auto* tree = qobject_cast<QTreeWidget*>(w)) {
                    int n = 0;
                    for (QTreeWidgetItemIterator it(tree); *it && !found; ++it) {
                        if ((*it)->isHidden())
                            continue;
                        const bool hit = which == QStringLiteral("row:%1").arg(n++) || (*it)->text(0) == which ||
                                         (*it)->data(0, Qt::UserRole + 1).toString() == which;
                        if (hit) {
                            for (QTreeWidgetItem* p = (*it)->parent(); p; p = p->parent())
                                p->setExpanded(true);
                            tree->scrollToItem(*it);
                            where = tree->visualItemRect(*it).center();
                            found = true;
                        }
                    }
                } else if (auto* list = qobject_cast<QListWidget*>(w)) {
                    for (int i = 0; i < list->count() && !found; ++i)
                        if (which == QStringLiteral("row:%1").arg(i) || list->item(i)->text().startsWith(which)) {
                            list->scrollToItem(list->item(i));
                            where = list->visualItemRect(list->item(i)).center();
                            found = true;
                        }
                } else if (auto* bar = qobject_cast<QTabBar*>(w)) {
                    for (int i = 0; i < bar->count() && !found; ++i)
                        if (which == QStringLiteral("row:%1").arg(i) || bar->tabText(i).startsWith(which)) {
                            where = bar->tabRect(i).center();
                            found = true;
                        }
                }
                if (!found)
                    throw std::runtime_error("'" + name + "' has no row '" + button + "'");
            }
            QContextMenuEvent ev(QContextMenuEvent::Mouse, where, target->mapToGlobal(where));
            QCoreApplication::sendEvent(target, &ev);
            QCoreApplication::processEvents();
            return;
        }
        if (action == "rows") {   // (cc.app.rows: a tree's shown rows as JSON, with their keys)
            auto* tree = qobject_cast<QTreeWidget*>(w);
            if (!tree)
                throw std::runtime_error("'" + name + "' isn't a tree");
                nlohmann::json rows = nlohmann::json::array();
                for (QTreeWidgetItemIterator it(tree); *it; ++it) {
                    if ((*it)->isHidden())
                        continue;
                    int depth = 0;
                    bool open = true;   // (every row above it opened out: it's there to see)
                    for (QTreeWidgetItem* p = (*it)->parent(); p; p = p->parent()) {
                        ++depth;
                        open = open && p->isExpanded();
                    }
                    rows.push_back({{"text", (*it)->text(0).toStdString()}, {"key", (*it)->data(0, Qt::UserRole + 1).toString().toStdString()},
                                    {"kind", (*it)->data(0, Qt::UserRole + 3).toString().toStdString()}, {"depth", depth},
                                    {"tip", (*it)->toolTip(0).toStdString()}, {"selected", (*it)->isSelected()},
                                    {"open", open}});
                }
                throw std::runtime_error("text:" + rows.dump());
        }
        if (action == "trigger") {   // a menu's entry by its text (button), as clicked
            // (Of the widgets by that name, the newest first: an old menu may wait to be deleted.)
            const auto all = window.scriptWindow()->findChildren<QWidget*>(QString::fromStdString(name));
            std::string have;
            for (auto it = all.rbegin(); it != all.rend(); ++it)
                for (QAction* a : (*it)->actions()) {
                    if (a->text().remove('&').compare(QString::fromStdString(button), Qt::CaseInsensitive) == 0) {
                        if (auto* m = qobject_cast<QMenu*>(*it))
                            m->close();
                        a->trigger();
                        QCoreApplication::processEvents();
                        return;
                    }
                    have += " '" + a->text().remove('&').toStdString() + "'";
                }
            throw std::runtime_error("no entry '" + button + "' in '" + name + "' (has" + have + ")");
        }
        if (action == "geometry") {   // (cc.app.widget_rect: in the view's logical pixels, as an error's text)
            const QPoint tl = window.scriptWindow()->viewport()->view()->mapFromGlobal(w->mapToGlobal(QPoint(0, 0)));
            std::string extra;
            if (w->property("arrowFrom").isValid()) {
                const QPointF a = w->property("arrowFrom").toPointF(), b = w->property("arrowTo").toPointF();
                extra = " " + std::to_string(int(a.x())) + " " + std::to_string(int(a.y())) + " " + std::to_string(int(b.x())) +
                        " " + std::to_string(int(b.y()));
            }
            throw std::runtime_error("geometry " + std::to_string(tl.x()) + " " + std::to_string(tl.y()) + " " +
                                     std::to_string(w->width()) + " " + std::to_string(w->height()) + extra);
        }
        // A tree's row by its name (the first column's user data) and a column by its heading.
        auto treeCell = [&](QTreeWidget* t, const QString& row, const QString& column) {
            int col = -1;
            for (int c = 0; c < t->columnCount(); ++c)
                if (t->headerItem()->text(c).compare(column, Qt::CaseInsensitive) == 0)
                    col = c;
            if (col < 0)
                throw std::runtime_error("'" + name + "' has no column '" + column.toStdString() + "'");
            QTreeWidgetItem* found = nullptr;
            for (QTreeWidgetItemIterator it(t); *it; ++it)
                if ((*it)->data(0, Qt::UserRole).toString() == row)
                    found = *it;   // (the last: its own group rather than Favorites)
            if (!found)
                throw std::runtime_error("'" + name + "' has no row '" + row.toStdString() + "'");
            return std::pair(found, col);
        };
        if (action == "popup") {   // a menu shown, at (x, y) of the view (logical px), as its button would show it
            auto* m = qobject_cast<QMenu*>(w);
            if (!m)
                throw std::runtime_error("'" + name + "' isn't a menu");
            m->popup(window.scriptWindow()->viewport()->mapToGlobal(QPoint(int(x), int(y))));
            QCoreApplication::processEvents();
            return;
        }
        if (action == "text") {   // (cc.app.widget_text: as an error's text)
            QString text;
            if (auto* m = qobject_cast<QMenu*>(w)) {   // JSON: each entry's text, whether ticked, its centre in the menu (px)
                nlohmann::json rows = nlohmann::json::array();
                for (QAction* a : m->actions()) {
                    if (a->isSeparator() || !a->isVisible())
                        continue;
                    const QRect r = m->actionGeometry(a);
                    rows.push_back({{"text", a->text().remove('&').toStdString()}, {"checkable", a->isCheckable()}, {"checked", a->isChecked()},
                                    {"enabled", a->isEnabled()}, {"x", r.center().x()}, {"y", r.center().y()}});
                }
                throw std::runtime_error("text:" + nlohmann::json{{"visible", m->isVisible()}, {"entries", rows}}.dump());
            }
            if (w->property("testText").isValid())
                text = w->property("testText").toString();
            else if (auto* l = qobject_cast<QLabel*>(w))
                text = l->text();
            else if (auto* e = qobject_cast<QKeySequenceEdit*>(w))
                text = e->keySequence().toString(QKeySequence::PortableText);
            else if (auto* e = qobject_cast<QLineEdit*>(w))
                text = e->text();
            else if (auto* e = qobject_cast<QPlainTextEdit*>(w))
                text = e->toPlainText();
            else if (auto* c = qobject_cast<QComboBox*>(w))
                text = c->currentText();
            else if (auto* bar = qobject_cast<QTabBar*>(w)) {   // JSON: each tab's text, where it is, which is current
                nlohmann::json tabs = nlohmann::json::array();
                for (int i = 0; i < bar->count(); ++i) {
                    const QRect r = bar->tabRect(i);
                    tabs.push_back({{"text", bar->tabText(i).toStdString()}, {"x", r.center().x()}, {"y", r.center().y()}, {"current", i == bar->currentIndex()},
                                    {"tooltip", bar->tabToolTip(i).toStdString()}, {"agent", bar->tabData(i).toString().toStdString()},
                                    {"icon", !bar->tabIcon(i).isNull()}});
                    if (const auto* agentTabs = dynamic_cast<const cc::ui::AgentTabBar*>(bar)) {
                        tabs.back()["agent_glow"] = agentTabs->agentActive(i);
                        tabs.back()["agent_color"] = agentTabs->agentActive(i) ? agentTabs->agentColor().name().toStdString() : "";
                        tabs.back()["glow_animating"] = agentTabs->animating();
                        tabs.back()["glow_frames"] = agentTabs->animationFrames();
                    }
                }
                text = QString::fromStdString(tabs.dump());
            } else if (auto* l = qobject_cast<QListWidget*>(w)) {   // a row a line: text, tip; "> " the current one
                for (int i = 0; i < l->count(); ++i)
                    text += (i == l->currentRow() ? QStringLiteral("> ") : QString()) + l->item(i)->text() +
                            QLatin1Char('\t') + l->item(i)->toolTip() + QLatin1Char('\n');
            } else if (auto* t = qobject_cast<QTreeWidget*>(w)) {
                for (QTreeWidgetItemIterator it(t); *it; ++it) {
                    if ((*it)->isHidden())
                        continue;
                    int depth = 0;
                    for (QTreeWidgetItem* p = (*it)->parent(); p; p = p->parent())
                        ++depth;
                    text += QString::number(depth);
                    for (int c = 0; c < t->columnCount(); ++c)
                        text += QLatin1Char('\t') + (*it)->text(c);
                    text += QLatin1Char('\n');
                }
            } else
                throw std::runtime_error("'" + name + "' has no text");
            throw std::runtime_error("text:" + text.toStdString());
        }
        if (action == "grab_self") {   // (cc.app.grab_panel: just it)
            if (!w->grab().save(QString::fromStdString(button)))
                throw std::runtime_error("could not save '" + button + "'");
            return;
        }
        if (action == "grab") {   // (cc.app.grab_widget: its whole window, as drawn)
            auto* top = w->window();
            auto image = top->grab();
            // QWidget::grab skips the native 3D windows embedded in review dialogs.
            if (qobject_cast<QDialog*>(top)) {
                QPainter painter(&image);
                for (auto* view : top->findChildren<cc::render::Viewport*>())
                    if (view->window() == top && view->isVisible())
                        painter.drawImage(QRect(view->mapTo(top, QPoint()), view->size()), view->grabFramebuffer());
            }
            if (!image.save(QString::fromStdString(button)))
                throw std::runtime_error("could not save '" + button + "'");
            return;
        }
        if (action == "cell") {   // (cc.app.click_cell)
            auto* t = qobject_cast<QTreeWidget*>(w);
            const QStringList parts = QString::fromStdString(button).split('|');
            if (!t || parts.size() != 2)
                throw std::runtime_error("'" + name + "' has no cell '" + button + "'");
            const auto [item, col] = treeCell(t, parts[0], parts[1]);
            t->setCurrentItem(item, col);
            emit t->itemClicked(item, col);
            QCoreApplication::processEvents();
            return;
        }
        if (action == "double_row") {   // (cc.app.double_click_row: a tree's row by its key or text, double-clicked)
            auto* t = qobject_cast<QTreeWidget*>(w);
            if (!t)
                throw std::runtime_error("'" + name + "' isn't a tree");
            const QString which = QString::fromStdString(button);
            for (QTreeWidgetItemIterator it(t); *it; ++it)
                if (!(*it)->isHidden() && ((*it)->text(0) == which || (*it)->data(0, Qt::UserRole + 1).toString() == which)) {
                    t->setCurrentItem(*it, 0);
                    emit t->itemDoubleClicked(*it, 0);
                    QCoreApplication::processEvents();
                    return;
                }
            throw std::runtime_error("'" + name + "' has no row '" + button + "'");
        }
        // (cc.app.expand_row: a tree's row by its key or text opened out ("<row>|1") or closed ("<row>|0"), as its arrow does;
        // cc.app.click_row: clicked on its name, as the mouse does: the rows above it opened out and it scrolled to first.)
        if (action == "expand_row" || action == "click_row") {
            auto* t = qobject_cast<QTreeWidget*>(w);
            if (!t)
                throw std::runtime_error("'" + name + "' isn't a tree");
            QString which = QString::fromStdString(button);
            bool open = true;
            if (action == "expand_row" && which.size() > 2 && which[which.size() - 2] == QLatin1Char('|')) {
                open = which.endsWith(QLatin1Char('1'));
                which.chop(2);
            }
            for (QTreeWidgetItemIterator it(t); *it; ++it)
                if (!(*it)->isHidden() && ((*it)->data(0, Qt::UserRole + 1).toString() == which || (*it)->text(0) == which)) {
                    if (action == "expand_row") {
                        (*it)->setExpanded(open);
                    } else {
                        for (QTreeWidgetItem* p = (*it)->parent(); p; p = p->parent())
                            p->setExpanded(true);
                        t->scrollToItem(*it);
                        QCoreApplication::processEvents();
                        const QRect r = t->visualItemRect(*it);
                        const QPointF at(r.left() + std::min(60, r.width() / 2), r.center().y());
                        Qt::KeyboardModifiers mods;
                        if (modifiers.find("ctrl") != std::string::npos)
                            mods |= Qt::ControlModifier;
                        if (modifiers.find("shift") != std::string::npos)
                            mods |= Qt::ShiftModifier;
                        QMouseEvent press(QEvent::MouseButtonPress, at, t->viewport()->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, mods);
                        QCoreApplication::sendEvent(t->viewport(), &press);
                        QMouseEvent release(QEvent::MouseButtonRelease, at, t->viewport()->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, mods);
                        QCoreApplication::sendEvent(t->viewport(), &release);
                    }
                    QCoreApplication::processEvents();
                    return;
                }
            throw std::runtime_error("'" + name + "' has no row '" + button + "'");
        }
        if (action == "visible") {   // (cc.app.visible_widget: raises when hidden)
            if (!w->isVisible())
                throw std::runtime_error("widget '" + name + "' is hidden");
            return;
        }
        Qt::KeyboardModifiers mods;
        if (modifiers.find("ctrl") != std::string::npos)
            mods |= Qt::ControlModifier;
        if (modifiers.find("shift") != std::string::npos)
            mods |= Qt::ShiftModifier;
        if (action == "set") {   // a field's value: text, a count, a check
            const QString v = QString::fromStdString(button);
            if (auto* e = qobject_cast<QKeySequenceEdit*>(w))
                e->setKeySequence(QKeySequence(v, QKeySequence::PortableText));
            else if (auto* e = qobject_cast<QLineEdit*>(w))
                e->setText(v);
            else if (auto* e = qobject_cast<QPlainTextEdit*>(w))
                e->setPlainText(v);
            else if (auto* sb = qobject_cast<QSpinBox*>(w))
                sb->setValue(v.toInt());
            else if (auto* sb = qobject_cast<QDoubleSpinBox*>(w))
                sb->setValue(v.toDouble());
            else if (auto* c = qobject_cast<QAbstractButton*>(w); c && c->isCheckable())
                c->setChecked(v == "1" || v.toLower() == "true");
            else if (auto* cb = qobject_cast<QComboBox*>(w)) {
                const int i = cb->findText(v, Qt::MatchFixedString);
                if (i < 0)
                    throw std::runtime_error("'" + name + "' has no choice '" + button + "'");
                cb->setCurrentIndex(i);
                emit cb->activated(i);   // (chosen, as a user chooses it)
            }
            else if (auto* l = qobject_cast<QListWidget*>(w)) {   // a row by its number (-1: none); "check:<its text>" ticks it or not
                if (v.startsWith(QStringLiteral("check:"))) {
                    const QString wanted = v.mid(6);
                    QListWidgetItem* found = nullptr;
                    for (int i = 0; i < l->count() && !found; ++i)
                        if (l->item(i)->text() == wanted)
                            found = l->item(i);
                    if (!found)
                        throw std::runtime_error("'" + name + "' has no row '" + wanted.toStdString() + "'");
                    found->setCheckState(found->checkState() == Qt::Checked ? Qt::Unchecked : Qt::Checked);
                } else {
                    l->setCurrentRow(v.toInt());
                }
            }
            else if (auto* lab = qobject_cast<QLabel*>(w))        // a message
                lab->setText(v);
            else if (auto* table = qobject_cast<QTableWidget*>(w)) {   // Zero-based "row|column|text", as edited.
                const int a = v.indexOf('|'), b = v.indexOf('|', a + 1);
                bool rowOk = false, colOk = false;
                const int row = v.left(a).toInt(&rowOk), col = v.mid(a + 1, b - a - 1).toInt(&colOk);
                if (a < 0 || b < 0 || !rowOk || !colOk || row < 0 || col < 0 || row >= table->rowCount() || col >= table->columnCount())
                    throw std::runtime_error("'" + name + "' takes a valid zero-based row|column|text");
                if (auto* item = table->item(row, col))
                    item->setText(v.mid(b + 1));
                else
                    table->setItem(row, col, new QTableWidgetItem(v.mid(b + 1)));
            }
            else if (auto* t = qobject_cast<QTreeWidget*>(w)) {   // "row|column|text": as edited
                const int a = v.indexOf('|'), b = v.indexOf('|', a + 1);
                if (a < 0 || b < 0)
                    throw std::runtime_error("'" + name + "' takes row|column|text");
                const auto [item, col] = treeCell(t, v.left(a), v.mid(a + 1, b - a - 1));
                item->setText(col, v.mid(b + 1));
            }
            else
                throw std::runtime_error("'" + name + "' takes no value");
            QCoreApplication::processEvents();
            return;
        }
        if (action == "key") {
            const QKeySequence seq(QString::fromStdString(button));
            if (seq.isEmpty())
                throw std::runtime_error("unknown key '" + button + "'");
            // Explicit widget input has the same focus as typing into that widget. Offscreen windows may otherwise
            // retain a stale global focus, making Return bubble into a panel as a second OK or suppressing OK entirely.
            if (!(w->window()->windowFlags() & Qt::WindowDoesNotAcceptFocus))
                QApplication::setActiveWindow(w->window());
            w->setFocus(Qt::OtherFocusReason);
            // (with its text, as a real key's: a digit is "7")
            const int code = int(seq[0].key());
            const QString keyText = code >= 0x20 && code < 0x7f && !(seq[0].keyboardModifiers() & Qt::ControlModifier)
                                        ? QString(QChar(code)).toLower()
                                        : QString();
            QKeyEvent press(QEvent::KeyPress, seq[0].key(), seq[0].keyboardModifiers(), keyText);
            QCoreApplication::sendEvent(w, &press);
            QCoreApplication::processEvents();
            return;
        }
        const Qt::MouseButton b = button == "right" ? Qt::RightButton : button == "middle" ? Qt::MiddleButton : Qt::LeftButton;
        const QPointF local(x, y), global = w->mapToGlobal(local);
        auto send = [&](QEvent::Type t, Qt::MouseButton which, Qt::MouseButtons held) {
            QMouseEvent ev(t, local, local, global, which, held, mods);
            QCoreApplication::sendEvent(w, &ev);
        };
        if (action == "click") {
            send(QEvent::MouseButtonPress, b, b);
            send(QEvent::MouseButtonRelease, b, Qt::NoButton);
        } else if (action == "press") {
            send(QEvent::MouseButtonPress, b, b);
        } else if (action == "release") {
            send(QEvent::MouseButtonRelease, b, Qt::NoButton);
        } else if (action == "move") {
            send(QEvent::MouseMove, Qt::NoButton, Qt::NoButton);
        } else if (action == "drag") {
            send(QEvent::MouseMove, Qt::NoButton, b);
        } else if (action == "double") {
            send(QEvent::MouseButtonPress, b, b);
            send(QEvent::MouseButtonRelease, b, Qt::NoButton);
            send(QEvent::MouseButtonDblClick, b, b);
            send(QEvent::MouseButtonRelease, b, Qt::NoButton);
        } else if (action == "enter") {   // hovering it (a dialog's row, a button)
            QEnterEvent ev(local, local, global);
            QCoreApplication::sendEvent(w, &ev);
        } else if (action == "leave") {
            QEvent ev(QEvent::Leave);
            QCoreApplication::sendEvent(w, &ev);
        } else {
            throw std::runtime_error("widget mouse: press, release, move, drag, click, double, enter or leave");
        }
        QCoreApplication::processEvents();
    };
    hooks.dimensionLabel = [&window, settle](const std::string& id) -> std::string {
        window.scriptWindow()->refreshNow(false);
        settle();
        (void)window.scriptWindow()->viewport()->grabFramebuffer();   // a frame drawn now: the labels where they are now
        auto* ed = window.scriptWindow()->sketchEditor();
        QPointF at;
        if (!ed || !ed->labelCenter(id, at))
            return "null";
        return nlohmann::json::array({at.x(), at.y()}).dump();
    };
    hooks.project = [&window, settle](double x, double y, double z) {
        window.scriptWindow()->refreshNow(false);
        settle();
        QPointF p;
        if (!window.scriptWindow()->viewport()->view()->toPixels(QVector3D(float(x), float(y), float(z)), p))
            return std::string("null");
        return nlohmann::json::array({p.x(), p.y()}).dump();
    };
    hooks.annotations = [&window](const std::string& uuid, const std::string& items) { window.scriptWindow()->setAnnotations(uuid, items); };
    hooks.commandSpecs = [&window] { return window.scriptWindow()->commandSpecs(); };
    hooks.uiState = [&window] { return window.scriptWindow()->uiState(); };
    static MenuWatcher menuWatcher;
    qApp->installEventFilter(&menuWatcher);
    hooks.nextMenu = [](const std::string& answer) { menuWatcher.next = QString::fromStdString(answer); };
    hooks.menus = [] {
        const std::string out = menuWatcher.seen.dump();
        menuWatcher.seen = nlohmann::json::array();
        return out;
    };
    // Which commands ran, by name, since last asked (a key's, a menu's, a button's).
    static nlohmann::json triggered = nlohmann::json::array();
    window.setPaneInitializer([](cc::ui::MainWindow* pane) {
        pane->activityPanel()->setSelectionReader([] { return nlohmann::json::parse(cc::py::appHooks().selection()); });
        for (QAction* a : pane->findChildren<QAction*>())
            if (!a->objectName().isEmpty())
                QObject::connect(a, &QAction::triggered, qApp, [a] { triggered.push_back(a->objectName().toStdString()); });
    });
    hooks.triggered = [] {
        const std::string out = triggered.dump();
        triggered = nlohmann::json::array();
        return out;
    };
    // For a script that runs every command: a dialog it can't click in closes itself, and says it came up.
    static nlohmann::json modalsSeen = nlohmann::json::array();
    if (qEnvironmentVariableIsSet("CLEANCAD_TEST_MODALS")) {
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        auto* closer = new QTimer(&window);
        closer->setInterval(250);
        QObject::connect(closer, &QTimer::timeout, closer, [] {
            QWidget* modal = QApplication::activeModalWidget();
            if (!modal)
                return;
            QString text, informative;
            if (auto* box = qobject_cast<QMessageBox*>(modal)) {
                text = box->text();
                informative = box->informativeText();
            }
            modalsSeen.push_back({{"title", modal->windowTitle().toStdString()}, {"text", text.toStdString()},
                                  {"informative", informative.toStdString()}});
            if (auto* dialog = qobject_cast<QDialog*>(modal))
                dialog->reject();
            modal->close();
        });
        closer->start();
    }
    hooks.modals = [] {
        const std::string out = modalsSeen.dump();
        modalsSeen = nlohmann::json::array();
        return out;
    };
    hooks.saveView = [&window](const std::string& name) { window.scriptWindow()->saveNamedView(name); };
    hooks.viewSize = [&window] { return nlohmann::json::array({window.scriptWindow()->viewport()->view()->width(), window.scriptWindow()->viewport()->view()->height()}).dump(); };
    hooks.projection = [&window](const std::string& to) {
        if (to == "orthographic" || to == "perspective") {
            // (The Display menu's Camera entry, so the menu and the remembered choice follow.)
            const QString text = to == "orthographic" ? QObject::tr("Orthographic") : QObject::tr("Perspective");
            for (QAction* a : window.scriptWindow()->findChildren<QAction*>())
                if (a->text() == text && a->isCheckable()) {
                    a->trigger();
                    break;
                }
        } else if (!to.empty()) {
            throw std::runtime_error("projection: \"orthographic\" or \"perspective\"");
        }
        return std::string(window.scriptWindow()->viewport()->camera().projection() == cc::render::Camera::Projection::Orthographic ? "orthographic"
                                                                                                          : "perspective");
    };
    hooks.pick = [itemJson, &window, settle](double x, double y) {
        window.scriptWindow()->refreshNow(false);
        settle();
        const qreal dpr = window.scriptWindow()->viewport()->view()->devicePixelRatio();
        const auto r = window.scriptWindow()->viewport()->pickAt(QPointF(x * dpr, y * dpr));
        if (!r.hit())
            return std::string("null");
        nlohmann::json j = itemJson(r.item);
        j["point"] = {r.point.x(), r.point.y(), r.point.z()};
        return j.dump();
    };
    hooks.pickList = [itemJson, &window, settle](double x, double y, const std::string& mode) {
        window.scriptWindow()->refreshNow(false);
        settle();
        auto* view = window.scriptWindow()->viewport()->view();
        static const char* const names[] = {"handle", "sketch_point", "point", "sketch_curve", "vertex", "edge", "axis", "profile", "face", "plane"};
        auto hitJson = [&](const cc::render::PickHit& h, bool accepted) {
            nlohmann::json j = h.model() ? itemJson(h.item) : nlohmann::json{{"kind", "reference"}, {"id", h.ref}};
            j["hit"] = names[int(h.kind)];
            j["point"] = {h.point.x(), h.point.y(), h.point.z()};
            j["pixels"] = h.pixels;
            j["depth"] = h.depth;
            j["hidden"] = h.hidden;
            j["accepted"] = accepted;
            return j;
        };
        nlohmann::json out = nlohmann::json::array();
        const QPointF at(x, y);
        if (mode == "candidate") {
            if (const auto c = view->candidateAt(at))
                out.push_back(hitJson(*c, true));
        } else if (mode == "other") {
            for (const auto& h : view->selectOtherList(at))
                out.push_back(hitJson(h, true));
        } else if (mode == "all") {
            const std::vector<cc::render::PickHit> hits = view->pickList(at);
            for (const auto& h : hits) {
                cc::render::PickHit c = h;
                const bool ok = view->accepts(c);
                out.push_back(hitJson(h, ok));
            }
        } else {
            throw std::runtime_error("pick_list mode: all, other or candidate");
        }
        return out.dump();
    };
    hooks.hover = [itemJson, &window] {
        window.scriptWindow()->refreshNow(false);
        auto* view = window.scriptWindow()->viewport()->view();
        const auto& h = window.scriptWindow()->viewport()->scene().hover;
        return nlohmann::json{{"model", h ? itemJson(*h) : nlohmann::json()}, {"reference", view->referenceHover()}}.dump();
    };
    // (Any thread. A script asking is let close the window while its entry still runs: the entry ends first, below.)
    hooks.quit = [&window] {
        QMetaObject::invokeMethod(qApp, [&window] {
            window.allowCloseWhileBusy();
            QApplication::quit();
        }, Qt::QueuedConnection);
    };

    // Benchmarks need the first frame; connect before show() (it can render synchronously).
    if (cli.isSet("bench")) {
        const int frames = std::max(10, cli.value("bench").toInt());
        QObject::connect(vp, &cc::render::Viewport::firstFrameRendered, &app,
                         [vp, frames] { QTimer::singleShot(500, vp, [vp, frames] { vp->startBenchmark(frames); }); });
        QObject::connect(vp, &cc::render::Viewport::benchmarkFinished, &app,
                         [vp](double avgMs, double worstMs, double cpuMs) {
                             const auto st = vp->stats();
                             const double pickUs = vp->measurePicking(2000);
                             std::printf("bench %s: %.0f fps avg (%.2f ms), worst %.2f ms, cpu %.3f ms/frame | "
                                         "%zu/%zu objects drawn, %.2f M tris, %zu draws, %zu GPU meshes, "
                                         "silhouettes %.2f/%.2f M | pick %.1f us\n",
                                         qPrintable(vp->backendName()), 1000.0 / avgMs, avgMs, worstMs, cpuMs,
                                         st.objects, st.totalObjects, double(st.triangles) / 1e6, st.drawCalls,
                                         st.gpuMeshes, double(st.silhouettes) / 1e6,
                                         double(st.silhouettesTotal) / 1e6, pickUs);
                             std::fflush(stdout);
                             QApplication::exit(0);
                         });
    }

    if (cli.isSet("size")) {
        const QStringList wh = cli.value("size").split('x');
        window.resize(std::max(200, wh.value(0).toInt()), std::max(150, wh.value(1).toInt()));
    }
    window.show();
    QApplication::processEvents();   // the viewport initialises its GPU resources
    if (!startMessage.isEmpty())
        window.showStatus(startMessage, 15000);
    StallWatchdog watchdog;
    if (recoverLater)
        window.showRecoveryManager(true);

    // What a script asks of the window, carried to this thread from wherever it's asked (the script thread).
    cc::py::carryHooksToMainThread(hooks);
    window.setPython(guiRun, guiEval);

    // Python starts once the window and the design exist, on the script thread: a startup script runs its first
    // entry against the live app.
    std::unique_ptr<QSocketNotifier> automationNotifier;
    std::unique_ptr<QSocketNotifier> bridgeNotifier;
    bool bridgeStarted = false;
    // Busy (MainWindow::setScriptBusy): while an entry runs on the script thread, and while this thread waits on long work of
    // its own (a rebuild an op here waits for: Regenerator::setWaitHook; Regenerator::runPumping: a preview, an exact measure).
    // The window works on all along (an entry doesn't hold this thread at all; a wait here handles everything queued every
    // 20 ms: it repaints, the progress board moves, Windows doesn't call it hung); of the user's input only the 3D view's
    // navigation is taken (the wheel, the middle button's orbit / pan / zoom, hover: the filter drops the rest, so nothing can
    // start a command or change the design meanwhile; the script's own input goes through). The cursor says busy once it's
    // lasted 0.4 s, and the window won't close under it. One entry at a time: what comes meanwhile waits its turn.
    struct Busy {
        bool entry = false;
        bool waitCursor = false;
        bool inside = false;
        QElapsedTimer since;
    };
    auto busy = std::make_shared<Busy>();
    const auto updateBusy = [busy, &window] {
        window.setScriptEntry(busy->entry);
        window.setScriptBusy(g_mainPumping > 0);
    };
    cc::py::setEntryListener([&calls, &window, busy, updateBusy](bool running) {
        if (running) {
            cc::doc::setDocumentAccessHook([&window, seen = std::set<const cc::doc::Document*>(), revision = uint64_t(0)](const cc::doc::Document& d) mutable {
                if (revision != cc::doc::agentReservationRevision()) {
                    revision = cc::doc::agentReservationRevision();
                    seen.clear();
                }
                if (seen.count(&d))
                    return;
                if (auto doc = d.weak_from_this().lock()) {
                    cc::doc::onMain([&] { window.protectScriptDocument(std::const_pointer_cast<cc::doc::Document>(doc)); }, "reserve document");
                    revision = cc::doc::agentReservationRevision();
                    seen.insert(&d);
                }
            });
        } else {
            cc::doc::setDocumentAccessHook({});
        }
        calls.post([busy, updateBusy, running](bool run) {   // (in order with the entry's own calls)
            if (!run)
                return;
            busy->entry = running;
            updateBusy();
        });
    });
    cc::doc::Regenerator::setWaitHook([busy, updateBusy, &window](int phase) {
        if (phase == 0) {
            if (g_mainPumping++ > 0)
                return;
            updateBusy();
            busy->since.start();
        } else if (phase == 2) {
            if (--g_mainPumping > 0)
                return;
            updateBusy();
            if (busy->waitCursor)
                QApplication::restoreOverrideCursor();
            busy->waitCursor = false;
            return;
        }
        if (busy->inside)
            return;
        if (!busy->waitCursor && busy->since.elapsed() > 400) {   // (a moment's wait doesn't flash it)
            busy->waitCursor = true;
            QApplication::setOverrideCursor(Qt::BusyCursor);
        }
        busy->inside = true;
        window.noteScriptBusyPump();
        QApplication::processEvents(QEventLoop::AllEvents, 15);
        busy->inside = false;
    });
    // A notifier's fd ready: it waits (off) while the script thread runs what came, then watches again.
    const auto watch = [&app, &calls](std::unique_ptr<QSocketNotifier>& notifier, int fd, std::function<bool()> pump) {
        notifier = std::make_unique<QSocketNotifier>(qintptr(fd), QSocketNotifier::Read);
        QSocketNotifier* n = notifier.get();
        QObject::connect(n, &QSocketNotifier::activated, &app, [n, &notifier, &calls, pump] {
            n->setEnabled(false);
            cc::py::postScript([&notifier, &calls, n, pump] {
                const bool again = pump();
                calls.post([&notifier, n, again](bool run) {
                    if (run && notifier.get() == n)
                        n->setEnabled(again);
                });
            });
        });
    };
    if (!cli.isSet("no-python") || bridgeMode) {
        const QStringList pythonFiles = cli.values("python"), execs = cli.values("exec");
        const QStringList autostart = QSettings().value("addins/autostart").toStringList();
        const bool listenTcp = !cli.isSet("no-bridge-server");
        cc::py::postScript([=, &calls, &window, &bridgeNotifier, &automationNotifier, &bridgeStarted] {
            if (!cc::py::startPython({}))
                return;
            // Add-ins ticked to start with the app (a test or a script run gets a plain app).
            if (!autostart.isEmpty() && pythonFiles.isEmpty()) {
                nlohmann::json names = nlohmann::json::array();
                for (const QString& n : autostart)
                    names.push_back(n.toStdString());
                cc::py::runPythonString("import cleancad.addins as _a; _a._autostart(" + names.dump() + ")");
            }
            // The bridge: other processes (REPL in WSL, scripts) run code in this app.
            if (bridgeMode || listenTcp) {
                const std::string stdio = bridgeMode
                    ? "(" + std::to_string(bridgeIo.in) + ", " + std::to_string(bridgeIo.out) + ")" : std::string("None");
                cc::py::runPythonString("import cleancad._bridge as _cc_bridge, cleancad.app as _cc_app; "
                                        "_cc_bridge_fd = _cc_bridge.start(stdio=" + stdio + ", listen=" + (listenTcp ? "True" : "False") +
                                        ", on_stdio_closed=_cc_app.quit)");
                const long long fd = cc::py::evalPythonInt("_cc_bridge_fd");
                if (fd >= 0)   // (by value what's this job's own: it's gone when this runs)
                    calls.post([watch, fd, bridgeMode, &bridgeStarted, &bridgeNotifier](bool run) {
                        if (!run)
                            return;
                        bridgeStarted = true;
                        watch(bridgeNotifier, int(fd), [] { cc::py::callPython("cleancad._bridge", "pump"); return true; });
                        spdlog::info("bridge: serving{}", bridgeMode ? " on stdio" : "");
                    });
            }
            for (const QString& code : execs)
                cc::py::runPythonString(code.toStdString());
            for (const QString& file : pythonFiles)
                cc::py::runPythonFile(file.toStdString());
            const int fd = cc::py::automationWaitingFd();
            if (fd >= 0)
                calls.post([watch, fd, &automationNotifier, &window](bool run) {
                    if (!run)
                        return;
                    // Each REPL entry runs on the script thread, the moment it arrives (and the one before is done).
                    watch(automationNotifier, fd, [] {
                        cc::py::automationDispatch();
                        return cc::py::automationWaitingFd() >= 0;
                    });
                    spdlog::info("Automation event source attached (fd {})", fd);
                    window.showStatus(QStringLiteral("Automation event source attached"), 5000);
                });
        });
    }

    if (cli.isSet("screenshot")) {
        const QString path = cli.value("screenshot");
        QTimer::singleShot(0, &window, [&window, vp, path, demo] {
            bool ok;
            if (demo) {
                const QImage img = vp->grabFramebuffer();
                ok = !img.isNull() && img.save(path);
            } else {
                ok = window.screenshotNow(path);
            }
            std::printf("screenshot %s: %s (%s)\n", ok ? "saved" : "FAILED", qPrintable(path), qPrintable(vp->backendName()));
            std::fflush(stdout);
            QApplication::exit(ok ? 0 : 1);
        });
    }

    const int rc = app.exec();
    // An entry still running ends first, what it asks of the window still answered here (no event loop now: a wait just
    // waits); what's queued after it is dropped. One that won't end is interrupted (SystemExit), and at last left behind.
    cc::py::dropQueuedScripts();
    calls.close();
    {
        QElapsedTimer t;
        t.start();
        bool interrupted = false;
        while (cc::py::scriptBusy()) {
            calls.serve(20, t.elapsed() < 15000);
            if (!interrupted && t.elapsed() > 10000) {
                spdlog::warn("exit: the script's entry still runs after 10 s: interrupting it");
                cc::py::interruptScript(true);
                interrupted = true;
            }
            if (t.elapsed() > 30000) {
                spdlog::warn("exit: the script's entry doesn't end; ending without it");
                spdlog::shutdown();
                std::quick_exit(rc);
            }
        }
    }
    cc::doc::waitForPendingWrites();   // (what an Update is still writing in the background: written whole before the end)
    cc::doc::Regenerator::setWaitHook({});
    g_reportFailure = nullptr;   // (the window goes before anything late could report)
    automationNotifier.reset();
    bridgeNotifier.reset();
    if (bridgeStarted) {
        std::atomic<bool> stopped{false};
        cc::py::postScript([&stopped] {
            cc::py::callPython("cleancad._bridge", "stop");
            stopped = true;
        }, false);
        QElapsedTimer t;
        t.start();
        while (!stopped && t.elapsed() < 5000)
            calls.serve(20, true);
    }
    window.close();
    cc::py::appHooks() = {};
    // (From here what Python does as it ends runs where it is: nothing else touches the designs now.)
    cc::py::setMainPoster({}, {});
    cc::py::setEntryListener({});
    cc::py::stopScriptThread();   // Python finalised on its own thread, then the thread joined
    // Designs closed mid-rebuild left their workers to stop at their next feature: let them, a moment; if one is still in
    // a long kernel op, end without static destructors running under it.
    if (!cc::doc::Regenerator::drainDetached(3000)) {
        spdlog::warn("exit: a rebuild of a closed design is still in the kernel; ending without waiting for it");
        spdlog::shutdown();
        std::quick_exit(rc);
    }
    return rc;
}
