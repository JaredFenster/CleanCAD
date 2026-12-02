#include "cc/py/Embed.h"

#include "cc/doc/MainThread.h"
#include "cc/doc/Progress.h"
#include "cc/py/AppHooks.h"

#include "Gil.h"

#include <Python.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <exception>
#include <future>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace cc::py {

namespace {

std::atomic<bool> g_running{false};
std::atomic<bool> g_initialized{false};   // (Python fully up: the GIL may be asked for)

#if defined(_WIN32)
constexpr char kPathSep = ';';
#else
constexpr char kPathSep = ':';
#endif

void setEnv(const char* name, const std::string& value)
{
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

void printError()
{
    if (PyErr_Occurred())
        PyErr_Print();
}

// Runs fn with the GIL held, whether or not this thread holds it now.
template <typename Fn>
auto withGil(Fn&& fn)
{
    const PyGILState_STATE s = PyGILState_Ensure();
    auto r = fn();
    PyGILState_Release(s);
    return r;
}

// ---- The script thread

struct Job {
    std::function<void()> fn;
    bool entry = true;
};

struct ScriptThread {
    std::mutex mutex;
    std::condition_variable wake, idle;
    std::deque<Job> jobs;
    bool stopping = false;
    bool busy = false;
    bool started = false;
    std::atomic<std::thread::id> id{};
    unsigned long pyIdent = 0;   // its Python thread ident, once Python runs there
    std::function<void(bool)> listener;
    PyThreadState* saved = nullptr;   // its thread state while it waits for a job (the GIL let go)
#if defined(_WIN32)
    HANDLE handle = nullptr;
#else
    pthread_t handle{};
#endif
};

ScriptThread& script()
{
    static ScriptThread s;
    return s;
}

void scriptLoop()
{
    ScriptThread& s = script();
    s.id = std::this_thread::get_id();
    for (;;) {
        Job job;
        {
            std::unique_lock lock(s.mutex);
            s.wake.wait(lock, [&] { return s.stopping || !s.jobs.empty(); });
            if (s.jobs.empty())
                break;
            job = std::move(s.jobs.front());
            s.jobs.pop_front();
            s.busy = true;
        }
        if (s.saved) {
            PyEval_RestoreThread(s.saved);
            s.saved = nullptr;
        }
        if (job.entry && s.listener)
            s.listener(true);
        try {
            job.fn();
        } catch (const std::exception& e) {
            spdlog::error("script thread: {}", e.what());
        } catch (...) {
            spdlog::error("script thread: an unknown exception");
        }
        if (g_running && PyGILState_Check() && PyErr_Occurred())
            printError();
        if (job.entry && s.listener)
            s.listener(false);
        if (g_running && PyGILState_Check())
            s.saved = PyEval_SaveThread();   // (other Python threads run while it waits)
        {
            std::lock_guard lock(s.mutex);
            s.busy = false;
        }
        s.idle.notify_all();
    }
    if (g_running) {
        if (s.saved) {
            PyEval_RestoreThread(s.saved);
            s.saved = nullptr;
        }
        g_initialized = false;
        Py_FinalizeEx();
        g_running = false;
    }
}

#if defined(_WIN32)
unsigned __stdcall scriptMain(void*)
{
    scriptLoop();
    return 0;
}
#else
void* scriptMain(void*)
{
    scriptLoop();
    return nullptr;
}
#endif

constexpr size_t kScriptStack = size_t(16) << 20;   // (Python's recursion, and the kernel's, with room: not a thread's 1 MB)

// While a job runs, a helper takes the GIL and gives it back every 100 ms. CPython 3.12 marks a signal for the eval loop
// only as seen from the thread that caught it, and the kernel gives a process's signals to its first thread (the window's):
// the script thread then looks at them only when something checks explicitly (print does). Each time it hands the GIL over
// and takes it back it looks again: the worker's interrupt (a signal, its handler raising KeyboardInterrupt) reaches a busy
// entry within 0.1 s, as when entries ran on the first thread. (A helper, never the window's thread: that one mustn't wait
// for the GIL.)
struct Nudge {
    std::mutex mutex;
    std::condition_variable wake;
    bool stop = false;
    std::thread thread;
} g_nudge;

void nudgeLoop()
{
    std::unique_lock lock(g_nudge.mutex);
    while (!g_nudge.wake.wait_for(lock, std::chrono::milliseconds(100), [] { return g_nudge.stop; })) {
        if (!g_initialized || !scriptBusy())
            continue;
        lock.unlock();
        const PyGILState_STATE g = PyGILState_Ensure();
        PyGILState_Release(g);
        lock.lock();
    }
}

} // namespace

void startScriptThread()
{
    ScriptThread& s = script();
    if (s.started)
        return;
    s.started = true;
    g_nudge.stop = false;
    g_nudge.thread = std::thread(nudgeLoop);
#if defined(_WIN32)
    s.handle = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, unsigned(kScriptStack), &scriptMain, nullptr,
                                                       STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
    if (!s.handle)
        throw std::runtime_error("can't start the script thread");
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kScriptStack);
    const int rc = pthread_create(&s.handle, &attr, &scriptMain, nullptr);
    pthread_attr_destroy(&attr);
    if (rc != 0)
        throw std::runtime_error("can't start the script thread");
#endif
}

void postScript(std::function<void()> job, bool entry)
{
    ScriptThread& s = script();
    {
        std::lock_guard lock(s.mutex);
        if (s.stopping)
            return;
        s.jobs.push_back({std::move(job), entry});
    }
    s.wake.notify_all();
}

void runScriptAndWait(std::function<void()> job)
{
    auto done = std::make_shared<std::promise<void>>();
    std::future<void> f = done->get_future();
    postScript([job = std::move(job), done] {
        try {
            job();
            done->set_value();
        } catch (...) {
            done->set_exception(std::current_exception());
        }
    }, false);
    f.get();
}

bool scriptBusy()
{
    ScriptThread& s = script();
    std::lock_guard lock(s.mutex);
    return s.busy;
}

bool onScriptThread()
{
    return std::this_thread::get_id() == script().id.load();
}

void dropQueuedScripts()
{
    ScriptThread& s = script();
    std::lock_guard lock(s.mutex);
    s.jobs.clear();
}

void interruptScript(bool exit)
{
    ScriptThread& s = script();
    if (!g_running || !s.pyIdent)
        return;
    const PyGILState_STATE g = PyGILState_Ensure();
    PyThreadState_SetAsyncExc(s.pyIdent, exit ? PyExc_SystemExit : PyExc_KeyboardInterrupt);
    PyGILState_Release(g);
}

void stopScriptThread()
{
    ScriptThread& s = script();
    if (!s.started)
        return;
    {
        std::lock_guard lock(g_nudge.mutex);
        g_nudge.stop = true;
    }
    g_nudge.wake.notify_all();
    if (g_nudge.thread.joinable())
        g_nudge.thread.join();
    {
        std::lock_guard lock(s.mutex);
        s.jobs.clear();
        s.stopping = true;
    }
    s.wake.notify_all();
#if defined(_WIN32)
    WaitForSingleObject(s.handle, INFINITE);
    CloseHandle(s.handle);
    s.handle = nullptr;
#else
    pthread_join(s.handle, nullptr);
#endif
    s.started = false;
}

void setEntryListener(std::function<void(bool running)> listener)
{
    script().listener = std::move(listener);
}

void setMainPoster(std::function<void(std::function<void(bool run)>)> post, std::thread::id mainThread)
{
    if (!post) {
        cc::doc::setMainRunner({}, {}, {});
        cc::doc::setBlockingHook({});
        return;
    }
    // A script's thread blocking on a rebuild lets the GIL go meanwhile (other Python threads, the main thread's own Python).
    cc::doc::setBlockingHook([](const std::function<void()>& wait) {
        NoGil unlocked;
        wait();
    });
    cc::doc::setMainRunner(
        [post](const std::function<void()>& fn, const char* what) {
            struct Wait {
                std::mutex mutex;
                std::condition_variable cv;
                bool done = false;
                std::exception_ptr error;
            };
            auto w = std::make_shared<Wait>();
            NoGil unlocked;   // (the main thread may need it while this waits: an add-in command this call clicks)
            post([w, &fn, what](bool run) {
                if (run) {
                    try {
                        cc::doc::StallScope stall("script call", what);
                        fn();
                    } catch (...) {
                        w->error = std::current_exception();
                    }
                } else {
                    w->error = std::make_exception_ptr(std::runtime_error("CleanCAD is closing"));
                }
                {
                    std::lock_guard lock(w->mutex);
                    w->done = true;
                }
                w->cv.notify_all();
            });
            std::unique_lock lock(w->mutex);
            w->cv.wait(lock, [&] { return w->done; });
            if (w->error)
                std::rethrow_exception(w->error);
        },
        [post](std::function<void()> fn) {
            post([fn = std::move(fn)](bool run) {
                if (!run)
                    return;
                try {
                    cc::doc::StallScope stall("script call", "posted");
                    fn();
                } catch (const std::exception& e) {
                    spdlog::warn("a script's call on the main thread failed: {}", e.what());
                } catch (...) {
                }
            });
        },
        mainThread);
}

// ---- Python

bool startPython(const PythonOptions& opts)
{
    if (g_running)
        return true;
    registerBuiltinModule();

    // The cleancad package (and any extra paths) go on PYTHONPATH *before* start-up, so the
    // The first worker entry that runs during start-up can already import it.
    std::string package = CC_PACKAGE_DIR;
    // An updater-staged runtime carries its own Python package. Do not import a changing source checkout after restart.
    std::filesystem::path executable;
#ifdef _WIN32
    wchar_t executablePath[32768];
    const DWORD count = GetModuleFileNameW(nullptr, executablePath, DWORD(std::size(executablePath)));
    if (count && count < std::size(executablePath)) executable = std::wstring(executablePath, count);
#else
    std::error_code ec;
    executable = std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
    const auto installed = executable.parent_path();
    const auto bundledHome = installed / "python";
    const bool bundled = std::filesystem::exists(bundledHome / "Lib/encodings/__init__.py") ||
                         std::filesystem::exists(bundledHome / "lib/python3.12/encodings/__init__.py");
    if (!executable.empty() && std::filesystem::exists(installed / "update-install.json") &&
        std::filesystem::exists(installed / "py/cleancad/__init__.py"))
        package = (installed / "py").string();
    std::string path = package;
    for (const auto& p : opts.extraPaths)
        path += kPathSep + p;
    if (!bundled) path += kPathSep + std::string(CC_PYTHON_SITE);
    if (const char* existing = std::getenv("PYTHONPATH"); existing && *existing)
        path = std::string(existing) + kPathSep + path;   // explicit module search path supplied by the launcher
    setEnv("PYTHONPATH", path);

    PyConfig config;
    PyConfig_InitPythonConfig(&config);
    config.install_signal_handlers = 0;   // Ctrl+C stops the app; the worker installs its own handlers
    config.parse_argv = 0;
    PyStatus st;
    const char* home = std::getenv("CLEANCAD_PYTHONHOME");
    const std::string defaultHome = bundled ? bundledHome.string() : CC_PYTHON_HOME;
    if (const char* pythonHome = std::getenv("PYTHONHOME"); !pythonHome || !*pythonHome)
        st = PyConfig_SetBytesString(&config, &config.home, home && *home ? home : defaultHome.c_str());
    st = PyConfig_SetBytesString(&config, &config.program_name, opts.programName.c_str());
    char* argv[] = {const_cast<char*>(opts.programName.c_str())};
    st = PyConfig_SetBytesArgv(&config, 1, argv);
    // (The first worker entry may run in here, cc.app and all: Python counts as running for it.)
    g_running = true;
    st = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if (PyStatus_Exception(st)) {
        g_running = false;
        spdlog::error("Python failed to start: {}", st.err_msg ? st.err_msg : "?");
        return false;
    }
    if (onScriptThread())
        script().pyIdent = PyThread_get_thread_ident();
    g_initialized = true;
    spdlog::info("Python {} embedded", Py_GetVersion());
    return true;
}

bool runPythonString(const std::string& code)
{
    if (!g_running)
        return false;
    return withGil([&] {
        PyObject* main = PyImport_AddModule("__main__");   // borrowed
        PyObject* globals = PyModule_GetDict(main);         // borrowed
        PyObject* r = PyRun_String(code.c_str(), Py_file_input, globals, globals);
        if (!r) {
            printError();
            return false;
        }
        Py_DECREF(r);
        return true;
    });
}

std::string evalPythonString(const std::string& expression)
{
    if (!g_running)
        return {};
    return withGil([&] {
        PyObject* main = PyImport_AddModule("__main__");
        PyObject* globals = PyModule_GetDict(main);
        PyObject* r = PyRun_String(expression.c_str(), Py_eval_input, globals, globals);
        if (!r) {
            printError();
            return std::string();
        }
        const char* text = PyUnicode_AsUTF8(r);
        std::string out = text ? text : "";
        Py_DECREF(r);
        if (PyErr_Occurred())
            printError();
        return out;
    });
}

long long evalPythonInt(const std::string& expression, long long fallback)
{
    if (!g_running)
        return fallback;
    return withGil([&] {
        PyObject* main = PyImport_AddModule("__main__");
        PyObject* globals = PyModule_GetDict(main);
        PyObject* r = PyRun_String(expression.c_str(), Py_eval_input, globals, globals);
        if (!r) {
            printError();
            return fallback;
        }
        const long long v = PyLong_AsLongLong(r);
        Py_DECREF(r);
        if (PyErr_Occurred()) {
            printError();
            return fallback;
        }
        return v;
    });
}

bool callPython(const char* module, const char* function)
{
    if (!g_running)
        return false;
    return withGil([&] {
        PyObject* mod = PyImport_ImportModule(module);
        if (!mod) {
            printError();
            return false;
        }
        PyObject* r = PyObject_CallMethod(mod, function, nullptr);
        Py_DECREF(mod);
        if (!r) {
            printError();
            return false;
        }
        Py_DECREF(r);
        return true;
    });
}

bool runPythonFile(const std::string& path)
{
    // runpy gives the file a proper __file__ and runs it as __main__ (the worker's boot file expects that).
    std::string quoted;
    for (char c : path) {
        if (c == '\\' || c == '\'')
            quoted += '\\';
        quoted += c;
    }
    return runPythonString("import runpy as _r; _r.run_path('" + quoted + "', run_name='__main__'); del _r");
}

int automationWaitingFd()
{
    if (!g_running)
        return -1;
    return withGil([] {
        PyObject* worker = PyImport_ImportModule("cleancad.automation");
        if (!worker) {
            printError();
            return -1;
        }
        PyObject* r = PyObject_CallMethod(worker, "_waiting_fd", nullptr);
        Py_DECREF(worker);
        if (!r) {
            printError();
            return -1;
        }
        const long fd = PyLong_AsLong(r);
        Py_DECREF(r);
        return int(fd);
    });
}

void automationDispatch()
{
    if (!g_running)
        return;
    withGil([] {
        PyObject* worker = PyImport_ImportModule("cleancad.automation");
        if (worker) {
            PyObject* r = PyObject_CallMethod(worker, "_dispatch", nullptr);
            if (!r)
                printError();
            Py_XDECREF(r);
            Py_DECREF(worker);
        } else {
            printError();
        }
        return 0;
    });
}

bool pythonRunning() { return g_running; }

} // namespace cc::py
