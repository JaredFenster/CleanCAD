#include "cc/ui/GitPanel.h"
#include "cc/ui/MainWindow.h"
#include "cc/ui/Theme.h"
#include "cc/doc/ChangeReview.h"
#include "cc/doc/Dependencies.h"
#include <list>
#include <mutex>
#include <unordered_map>
#include <string_view>
#include <QElapsedTimer>
#include <spdlog/spdlog.h>
#include "cc/doc/Project.h"
#include "cc/render/Viewport.h"

#include <QApplication>
#include <QButtonGroup>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <atomic>
#include <cmath>
#include <map>
#include <set>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace cc::ui {
namespace {
using cc::doc::Json;
using cc::render::SceneObject;
using ObjectList = std::vector<SceneObject>;
QString field(const Json& row, const char* key)
{
    return row.contains(key) && row.at(key).is_string() ? QString::fromStdString(row.at(key).get<std::string>()) : QString();
}
bool isDesign(const QString& path)
{
    return path.endsWith(".cca", Qt::CaseInsensitive) || path.endsWith(".ccd", Qt::CaseInsensitive);
}
QIcon fileIcon(const QString& path)
{
    return theme::icon(path.endsWith(".cca", Qt::CaseInsensitive) ? "document-assembly" : "document");
}

using MeshPtr = std::shared_ptr<const cc::kernel::MeshData>;

// Retain only what a preview needs. In particular don't keep a document, its
// regeneration history, a worker or any reservation alive when the dialog closes.
struct Revision {
    cc::doc::DefinitionPtr definition;
    ObjectList objects;
    size_t errors = 0;
    size_t cost = 0;
    // Views into this immutable definition, never into a temporary Git file.
    std::unordered_map<std::string_view, MeshPtr> byBlob;
};
using RevisionPtr = std::shared_ptr<const Revision>;
using Revisions = std::map<std::string, RevisionPtr>;

class RevisionCache {
    struct Entry { QString root; std::set<std::string> keys; RevisionPtr revision; };
    std::list<Entry> recent;
    size_t bytes = 0;
    std::mutex mutex;
public:
    Revisions snapshot(const QString& root)
    {
        std::lock_guard lock(mutex);
        Revisions out;
        for (const auto& e : recent)
            if (e.root == root)
                for (const auto& key : e.keys) out.emplace(key, e.revision);
        return out;
    }
    void remember(const QString& root, const std::string& key, const RevisionPtr& revision)
    {
        std::lock_guard lock(mutex);
        for (auto it = recent.begin(); it != recent.end(); ++it)
            if (it->root == root && (it->keys.count(key) || it->revision == revision)) {
                if (it->keys.size() < 4) it->keys.insert(key);
                recent.splice(recent.begin(), recent, it);
                return;
            }
        recent.push_front({root, {key}, revision});
        bytes += revision->cost;
        while (recent.size() > 12 || bytes > (size_t(1536) << 20)) {
            bytes -= recent.back().revision->cost;
            recent.pop_back();
        }
    }
};
RevisionCache& previewCache()
{
    static RevisionCache cache;
    return cache;
}

// A raw insert blob identifies a final mesh only in assemblies whose remaining
// features can't modify that insert. In particular never cross a mirror, cut,
// move-body or other downstream modeling operation with this shortcut.
std::unordered_map<std::string, std::string_view> storedGeometry(const cc::doc::Definition& d)
{
    std::unordered_map<std::string, std::string_view> out;
    if (!d.isAssembly()) return out;
    for (const auto& f : d.features) {
        if (f->type != "external_design") {
            if (f->type == "joint" || f->type == "rigid_group" || f->type == "position" ||
                f->type == "motion_link" || f->type == "tendon" || f->type == "deformation") continue;
            return {};
        }
        if (f->data.contains("mirror") || !f->data.contains("bodies")) continue;
        size_t i = 0;
        for (const auto& b : f->data.at("bodies")) {
            if (b.contains("shape") && b.at("shape").is_string())
                out.emplace(f->id + ".b" + std::to_string(i), b.at("shape").get_ref<const std::string&>());
            ++i;
        }
    }
    return out;
}

struct Job {
    Json request, result;
    std::mutex progressLock;
    QString phase;
    int percent = -1;

    void readProgress(QProcess& worker)
    {
        while (worker.canReadLine()) {
            auto fields = worker.readLine().trimmed().split(' ');
            if (fields.size() != 3 || fields[0] != "cc-git") continue;
            bool valid;
            const int value = fields[2].toInt(&valid);
            if (!valid || value < -1 || value > 100) continue;
            std::lock_guard lock(progressLock);
            phase = QString::fromLatin1(fields[1]);
            percent = value;
        }
    }
    QString error;
    std::atomic<bool> done{false};
    std::atomic<uint64_t> cancel{0};
    ObjectList before, after, overlay;
    QList<QStringList> details;
    QString summary;

    std::map<std::string, cc::doc::RegenResultPtr> saved;
    std::atomic<RevisionPtr> availableAfter;
    int builds = 0, hits = 0, live = 0, reused = 0;

    RevisionPtr collect(const cc::doc::RegenResultPtr& r, const RevisionPtr& other, bool existingOnly = false)
    {
        if (!r || cancel) return {};
        auto view = std::make_shared<Revision>();
        view->definition = r->definition;
        view->errors = r->errorCount();
        const auto blobs = storedGeometry(*r->definition);
        std::unordered_map<std::string, MeshPtr> meshes;
        for (const auto& item : cc::doc::placedBodies(*r)) {
            if (cancel) return {};
            auto& mesh = meshes[item.body];
            if (!mesh) {
                const auto blob = blobs.find(item.body);
                if (blob != blobs.end() && other) {
                    auto it = other->byBlob.find(blob->second);
                    if (it != other->byBlob.end()) { mesh = it->second; ++reused; }
                }
                if (!mesh && existingOnly && !r->meshes.count(item.body)) return {};
                if (!mesh) mesh = r->meshFor(item.body);
                if (!mesh) continue;
                if (blob != blobs.end()) {
                    view->byBlob.emplace(blob->second, mesh);
                    view->cost += blob->second.size();
                }
                view->cost += mesh->vertices.size() * sizeof(mesh->vertices.front()) +
                              mesh->indices.size() * sizeof(mesh->indices.front());
            }
            SceneObject o;
            o.id = item.object;
            o.mesh = mesh;
            if (r->assembly && !item.path.empty()) {
                const auto& pose = r->assembly->poses.at(size_t(item.part));
                for (int row = 0; row < 3; ++row) {
                    for (int col = 0; col < 3; ++col) o.transform(row, col) = float(pose.r(row, col));
                    o.transform(row, 3) = float(pose.p[row]);
                }
            }
            o.pickable = false;
            view->objects.push_back(std::move(o));
        }
        view->cost += view->objects.size() * sizeof(SceneObject);
        return view;
    }

    void buildComparison(const QString& folder, Revisions& known)
    {
        auto cache = std::make_shared<cc::doc::RegenCache>();
        cache->setDiskCache(MainWindow::meshDiskCache());
        RevisionPtr a, b;
        const auto load = [&](const char* side, RevisionPtr& dest, const RevisionPtr& other, bool allowBuild) {
            if (dest || !result.value(side, false) || cancel) return;
            const auto key = result.at(std::string(side) + "_key").get<std::string>();
            const auto version = result.value(std::string(side) + "_version", std::string());
            if (auto it = known.find(version.empty() ? key : version); it != known.end()) {
                dest = it->second;
                ++hits;
            } else if (auto match = saved.find(version); match != saved.end()) {
                dest = collect(match->second, other);
                ++live;
            } else {
                if (!allowBuild) return;
                auto definition = cc::doc::Document::readDefinition((folder + "/" + side + ".ccd").toStdString());
                if (cancel) return;
                // Like native Change Review, take feature and mesh hits from the
                // model's thread-safe regeneration cache. This includes standalone
                // tendons whose evaluated routes are identical across revisions.
                // Only immutable results cross threads. No live document operations.
                for (const auto& [_, built] : saved) {
                    if (definition->uuid.empty() || built->definition->uuid != definition->uuid) continue;
                    if (auto shared = built->meshCache.lock()) cache = std::move(shared);
                    break;
                }
                ++builds;
                dest = collect(cc::doc::regenerate(definition, 0, *cache, &cancel, false), other);
            }
            if (dest && !cancel) {
                known[key] = dest;
                previewCache().remember(field(request, "root"), key, dest);
            }
        };
        // The already displayed side can lend thousands of unchanged meshes to the other.
        load("after", b, a, false);
        if (b && result.value("before", false)) availableAfter.store(b);
        load("before", a, b, true);
        load("after", b, a, true);
        if (cancel || (!a && !b)) return;
        if (a) before = a->objects;
        if (b) after = b->objects;
        if (a && b) {
            const auto report = cc::doc::compareDefinitions(*a->definition, *b->definition);
            for (const auto& p : report.at("parameters"))
                details.append({field(p, "id"), field(p, "before"), field(p, "after")});
            // Translations are stored on occurrences, outside the component's feature data.
            std::map<std::string, const cc::doc::Occurrence*> previous;
            for (const auto& o : a->definition->occurrences) previous[o.id] = &o;
            for (const auto& o : b->definition->occurrences) {
                auto it = previous.find(o.id);
                if (it == previous.end() || it->second->parent != o.parent) continue;
                const auto& from = it->second->transform;
                for (int axis = 0; axis < 3; ++axis) {
                    const int i = axis * 4 + 3;
                    if (std::abs(o.transform[i] - from[i]) < 1e-9) continue;
                    details.append({QString::fromStdString(o.name) + " · " + QLatin1Char("XYZ"[axis]),
                                    QString::number(from[i], 'g', 9) + " mm", QString::number(o.transform[i], 'g', 9) + " mm"});
                }
            }
            const QDir owner(QFileInfo(QDir(field(request, "root")).filePath(field(result, "path"))).absolutePath());
            for (const auto& f : report.at("features")) {
                QStringList fields;
                for (const auto& key : f.at("fields")) fields << QString::fromStdString(key.get<std::string>());
                // Opening a project expands relative insert paths. A stored revision
                // and a displayed one may therefore spell the same link differently.
                if ((fields.contains("source") || fields.contains("relative")) &&
                    !f.at("before").is_null() && !f.at("after").is_null()) {
                    const auto id = f.at("id").get<std::string>();
                    const auto left = field(a->definition->feature(id)->data, "source");
                    const auto right = field(b->definition->feature(id)->data, "source");
                    if (!left.isEmpty() && !right.isEmpty() &&
                        QDir::cleanPath(owner.absoluteFilePath(left)) == QDir::cleanPath(owner.absoluteFilePath(right))) {
                        fields.removeAll("source");
                        fields.removeAll("relative");
                        if (fields.empty() && f.at("before") == f.at("after")) continue;
                    }
                }
                details.append({field(f.at("after").is_null() ? f.at("before") : f.at("after"), "name"),
                                field(f, "change"), fields.join(", ")});
            }
        }
        // Independently loaded snapshots can have different OCCT handles for the same displayed mesh.
        std::set<std::string> unchanged;
        std::map<std::string, const SceneObject*> old;
        for (const auto& o : before) old[o.id] = &o;
        for (const auto& o : after) {
            auto it = old.find(o.id);
            if (it == old.end() || o.transform != it->second->transform) continue;
            if (o.mesh == it->second->mesh) { unchanged.insert(o.id); continue; }
            const auto& x = *it->second->mesh;
            const auto& y = *o.mesh;
            if (x.indices == y.indices && std::equal(x.vertices.begin(), x.vertices.end(), y.vertices.begin(), y.vertices.end(),
                    [](const auto& v, const auto& w) { return v.px == w.px && v.py == w.py && v.pz == w.pz; }))
                unchanged.insert(o.id);
        }
        auto add = [&](const ObjectList& objects, bool first) {
            for (auto o : objects) {
                const bool same = unchanged.count(o.id);
                if (first && same) continue;
                o.id = (first ? "before:" : "after:") + o.id;
                o.color = same ? theme::kReviewUnchanged : first ? theme::kReviewRemoved : theme::kReviewAdded;
                o.opacity = first ? .65f : 1.f;
                overlay.push_back(std::move(o));
            }
        };
        add(before, true);
        add(after, false);
        if (details.empty() && (before.size() > unchanged.size() || after.size() > unchanged.size()))
            details.append({QObject::tr("Changed bodies"), QString::number(before.size() - unchanged.size()),
                            QString::number(after.size() - unchanged.size())});
        summary = QObject::tr("%1 → %2 bodies   ·   %3 unchanged").arg(before.size()).arg(after.size()).arg(unchanged.size());
        const auto errors = (a ? a->errors : 0) + (b ? b->errors : 0);
        if (errors) summary += QObject::tr("   ·   %1 build errors").arg(errors);
    }

    void run()
    {
        QElapsedTimer timer;
        timer.start();
        try {
            Revisions known;
            if (request.at("action") == "compare") {
                known = previewCache().snapshot(field(request, "root"));
                for (const auto& [key, _] : known) {
                    const bool version = key.size() == 17 && key.front() == 'd';
                    request[version ? "versions" : "cached"].push_back(key);
                }
                for (const auto& [version, _] : saved) request["versions"].push_back(version);
            }
            QTemporaryDir dir;
            QFile input(dir.filePath("request.json"));
            const auto bytes = QByteArray::fromStdString(request.dump());
            if (!dir.isValid() || !input.open(QIODevice::WriteOnly) || input.write(bytes) != bytes.size())
                throw std::runtime_error("Cannot create a temporary Git request.");
            input.close();
            QProcess worker;
#ifdef Q_OS_WIN
            worker.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* p) { p->flags |= CREATE_NO_WINDOW; });
#endif
            worker.start(QCoreApplication::applicationFilePath(), {"--git-worker", input.fileName()});
            if (!worker.waitForStarted()) throw std::runtime_error("Cannot start the CleanCAD Git worker.");
            while (!worker.waitForFinished(100) && worker.state() != QProcess::NotRunning) {
                readProgress(worker);
                // Only read-only jobs are cancellable. Never interrupt a Git mutation.
                if (cancel && (request.at("action") == "compare" || request.at("action") == "references")) {
                    worker.kill();
                    worker.waitForFinished(-1);
                    break;
                }
            }
            readProgress(worker);
            QFile output(dir.filePath("result.json"));
            if (!output.open(QIODevice::ReadOnly))
                throw std::runtime_error("Git worker failed. " + worker.readAllStandardError().right(500).toStdString());
            result = Json::parse(output.readAll().toStdString());
            error = field(result, "error");
            const auto io = timer.elapsed();
            if (!cancel && error.isEmpty() && request.at("action") == "compare") buildComparison(dir.path(), known);
            if (qEnvironmentVariableIsSet("CLEANCAD_TIMING"))
                spdlog::info("Git {}: {} ms ({} ms worker), {} saved, {} cached, {} built, {} shared meshes",
                             field(request, "action").toStdString(), timer.elapsed(), io, live, hits, builds, reused);
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }
        availableAfter.store({});
        saved.clear();
        done = true;
    }
};

class GitPanel final : public QDialog {
    MainWindow* editor;
    GitPanelHost host;
    QString root, currentPath;
    Json state = Json::object(), queued;
    std::shared_ptr<Job> operation, preview, scene, scan;
    bool showingAfter = false;
    QFileSystemWatcher watcher;
    QTimer debounce;
    bool filling = false;
    int stageCount = 0;
    QComboBox *branches, *paths, *left, *right;
    QPushButton *init, *create, *pull, *push, *refresh, *stage, *unstage, *stageAll,
                *validate, *commit, *open, *ours, *theirs;
    QLabel *sync, *status, *summary, *health, *selection, *nextStep, *activity;
    QProgressBar* progress;
    QElapsedTimer elapsed;
    QString activityKind;
    int ahead = -1;
    QTreeWidget *changes, *history, *dependencies, *details;
    QTabWidget* tabs;
    QLineEdit* message;
    QButtonGroup* modes;
    cc::render::Viewport* viewport;

    static QLabel* label(const QString& text, const char* name = "")
    {
        auto* l = new QLabel(text);
        l->setTextFormat(Qt::PlainText);
        l->setObjectName(name);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        return l;
    }
    static QPushButton* button(const char* name, const QString& title, const char* icon = "")
    {
        auto* b = new QPushButton(title);
        b->setAutoDefault(false);
        b->setObjectName("git:" + QString::fromLatin1(name));
        if (*icon) b->setIcon(theme::icon(icon));
        b->setMinimumHeight(29);
        return b;
    }
    static QComboBox* combo(const char* id)
    {
        auto* c = new QComboBox;
        c->setObjectName("git:" + QString::fromLatin1(id));
        c->setMinimumHeight(29);
        c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        c->setMinimumContentsLength(8);
        return c;
    }
    static QTreeWidget* tree(const char* id, const QStringList& columns)
    {
        auto* t = new QTreeWidget;
        t->setObjectName("git:" + QString::fromLatin1(id));
        t->setHeaderLabels(columns);
        t->setRootIsDecorated(false);
        t->setUniformRowHeights(true);
        t->setTextElideMode(Qt::ElideMiddle);
        t->header()->setStretchLastSection(false);
        t->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        t->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        t->setStyleSheet("QTreeWidget::item { height: 29px; padding: 0 3px; } QHeaderView::section { padding: 6px; }");
        return t;
    }
    static void titleFont(QWidget* widget, int size)
    {
        auto font = widget->font();
        font.setBold(true);
        font.setPixelSize(size);
        widget->setFont(font);
    }
    void notice(const QString& text, bool error = false)
    {
        status->setToolTip(text.toHtmlEscaped());
        status->setText(status->fontMetrics().elidedText(text.simplified(), Qt::ElideRight, std::max(width() - 54, 500)));
        status->setStyleSheet("color:" + (error ? theme::pal().danger : theme::pal().textDim).name());
    }
    void header(QVBoxLayout* layout)
    {
        auto* bar = new QHBoxLayout;
        auto* symbol = label("");
        symbol->setPixmap(theme::icon("git-branch").pixmap(31, 31));
        bar->addWidget(symbol);
        auto* names = new QVBoxLayout;
        names->setSpacing(2);
        auto* project = label(QFileInfo(root).fileName(), "git:project");
        project->setToolTip(root);
        project->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        titleFont(project, 17);
        names->addWidget(project);
        sync = label("", "git:sync");
        sync->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        names->addWidget(sync);
        bar->addLayout(names, 1);
        init = button("init", tr("Initialize Git"));
        branches = combo("branch");
        branches->setMinimumWidth(136);
        create = button("new_branch", tr("New branch"), "plus");
        pull = button("pull", tr("Pull"));
        push = button("push", tr("Push"));
        refresh = button("refresh", tr("Refresh"), "refresh");
        bar->addWidget(init);
        bar->addWidget(branches);
        for (auto* b : {create, pull, push, refresh}) bar->addWidget(b);
        init->hide();
        layout->addLayout(bar);
        connect(refresh, &QPushButton::clicked, this, [this] { run("status"); });
        connect(init, &QPushButton::clicked, this, [this] {
            if (host.confirm(tr("Initialize Git"), tr("Create a local repository in %1?").arg(root))) run("init");
        });
        connect(create, &QPushButton::clicked, this, [this] {
            QString name;
            if (host.ask(tr("Create and switch branch"), tr("New branch name"), name))
                run("branch", {{"branch", name.toStdString()}});
        });
        connect(branches, &QComboBox::activated, this, [this](int i) {
            const auto name = branches->itemText(i);
            branches->setCurrentText(field(state, "branch"));
            if (name == field(state, "branch") || !canReplace()) return;
            if (host.confirm(tr("Switch branch"), tr("Switch this checkout to %1?").arg(name)))
                run("switch", {{"branch", name.toStdString()}});
        });
        for (auto* b : {pull, push}) connect(b, &QPushButton::clicked, this, [this, b] {
            if (b == pull && !canReplace()) return;
            const auto target = field(state, "remote") + "/" + field(state, "destination");
            QString question = (b == push ? tr("Push commits from %1 to %2?") : tr("Fast-forward %1 from %2?"))
                                   .arg(field(state, "branch"), target);
            if (b == push && changes->topLevelItemCount())
                question += tr("\n\nStaged and unstaged edits will stay on this computer. Commit them first to include them.");
            if (host.confirm(b->text(), question))
                run(b == push ? "push" : "pull", {{"remote", state["remote"]}, {"destination", state["destination"]}});
        });
    }

    QWidget* files()
    {
        auto* pane = new QWidget;
        auto* layout = new QVBoxLayout(pane);
        layout->setContentsMargins(0, 0, 0, 0);
        tabs = new QTabWidget;
        tabs->tabBar()->setObjectName("git:tabs");
        tabs->tabBar()->setStyleSheet("QTabBar::tab { padding: 7px 8px; }");
        tabs->setMinimumWidth(288);
        auto* page = new QWidget;
        auto* box = new QVBoxLayout(page);
        box->setContentsMargins(5, 5, 5, 8);
        changes = tree("changes", {tr("File"), tr("Working"), tr("Staged")});
        changes->setSelectionMode(QAbstractItemView::ExtendedSelection);
        box->addWidget(changes, 1);
        selection = label("", "git:selection");
        selection->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        box->addWidget(selection);
        auto* buttons = new QHBoxLayout;
        stage = button("stage", tr("Stage"));
        unstage = button("unstage", tr("Unstage"));
        stageAll = button("stage_all", tr("Stage all"));
        for (auto* b : {stage, unstage, stageAll}) buttons->addWidget(b);
        box->addLayout(buttons);
        auto* conflict = new QHBoxLayout;
        ours = button("ours", tr("Keep ours"));
        theirs = button("theirs", tr("Keep theirs"));
        for (auto* b : {ours, theirs}) conflict->addWidget(b);
        box->addLayout(conflict);
        tabs->addTab(page, tr("Changes"));
        history = tree("history", {tr("Commit"), tr("Date"), tr("Revision")});
        tabs->addTab(history, tr("History"));
        dependencies = tree("dependencies", {tr("Design"), tr("Reference")});
        dependencies->setRootIsDecorated(true);
        dependencies->setIndentation(16);
        tabs->addTab(dependencies, tr("Dependencies"));
        layout->addWidget(tabs, 1);
        health = label("", "git:health");
        health->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        layout->addWidget(health);
        nextStep = label("", "git:next_step");
        nextStep->setWordWrap(true);
        nextStep->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        layout->addWidget(nextStep);
        message = new QLineEdit;
        message->setObjectName("git:message");
        message->setPlaceholderText(tr("Describe the staged changes"));
        message->setMinimumHeight(34);
        layout->addWidget(message);
        auto* actions = new QHBoxLayout;
        validate = button("check", tr("Check staged"));
        commit = button("commit", tr("Commit staged"));
        const auto& p = theme::pal();
        commit->setStyleSheet(QString("QPushButton:enabled { background:%1; color:%2; border-color:%1; font-weight:600; }"
                                      "QPushButton:enabled:hover { border-color:%2; }").arg(p.accentFill.name(), p.onAccent.name()));
        actions->addWidget(validate);
        actions->addWidget(commit, 1);
        layout->addLayout(actions);
        connect(message, &QLineEdit::textChanged, this, [this] { controls(); });
        connect(validate, &QPushButton::clicked, this, [this] { run("validate"); });
        connect(commit, &QPushButton::clicked, this, [this] {
            if (host.confirm(tr("Commit staged changes"), tr("Create a local commit on %2 with %1 staged file(s)?\nUse Push afterward to upload it.\n\n%3").arg(stageCount)
                    .arg(field(state, "branch"), message->text()))) run("commit", {{"message", message->text().toStdString()}});
        });
        connect(changes, &QTreeWidget::itemSelectionChanged, this, [this] { controls(); });
        for (auto* b : {stage, unstage, stageAll, ours, theirs})
            connect(b, &QPushButton::clicked, this, [this, b] { changeIndex(b); });
        connect(changes, &QTreeWidget::currentItemChanged, this, [this] { selectItem(); });
        connect(history, &QTreeWidget::currentItemChanged, this, [this] { selectItem(); });
        connect(dependencies, &QTreeWidget::currentItemChanged, this, [this] { selectItem(); });
        connect(tabs, &QTabWidget::currentChanged, this, [this] { selectItem(); });
        for (auto* t : {changes, dependencies})
            connect(t, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) { openFile(item->data(0, Qt::UserRole).toString()); });
        return pane;
    }

    QWidget* comparison()
    {
        auto* pane = new QWidget;
        auto* layout = new QVBoxLayout(pane);
        layout->setContentsMargins(0, 0, 0, 0);
        auto* file = new QHBoxLayout;
        paths = combo("file");
        open = button("open", tr("Open design"), "folder");
        file->addWidget(paths, 1);
        file->addWidget(open);
        layout->addLayout(file);
        connect(open, &QPushButton::clicked, this, [this] { openFile(currentPath); });
        auto* range = new QHBoxLayout;
        left = combo("before");
        right = combo("after");
        range->addWidget(left, 1);
        range->addWidget(label(QStringLiteral(" → ")));
        range->addWidget(right, 1);
        layout->addLayout(range);
        for (auto* c : {paths, left, right}) connect(c, &QComboBox::activated, this, [this] { requestPreview(false); });
        viewport = new cc::render::Viewport(editor->viewport()->view()->api(), pane);
        viewport->setObjectName("git:view");
        viewport->setMinimumHeight(150);
        viewport->setBackground(theme::pal().canvasTop, theme::pal().canvasBottom);
        layout->addWidget(viewport, 1);
        auto* modesBar = new QHBoxLayout;
        modes = new QButtonGroup(this);
        int index = 0;
        for (auto pair : {std::pair{"old", tr("Before")}, std::pair{"overlay", tr("Overlay")}, std::pair{"new", tr("After")}}) {
            auto* b = button(pair.first, pair.second);
            b->setCheckable(true);
            modes->addButton(b, index++);
            modesBar->addWidget(b);
        }
        modes->button(1)->setChecked(true);
        connect(modes, &QButtonGroup::idClicked, this, [this] {
            if (!scene && showingAfter && modes->checkedId() == 0) {
                viewport->setScene({}, false);
                showingAfter = false;
                summary->setText(tr("Loading the earlier revision…"));
            }
            display(false);
        });
        modesBar->addStretch();
        for (auto pair : {std::pair{tr("Before"), theme::kReviewRemoved}, std::pair{tr("After"), theme::kReviewAdded},
                          std::pair{tr("Same"), theme::kReviewUnchanged}}) {
            auto* dot = label(QStringLiteral("●"));
            dot->setStyleSheet("color:" + pair.second.name() + ";font-size:17px");
            modesBar->addWidget(dot);
            modesBar->addWidget(label(pair.first));
        }
        layout->addLayout(modesBar);
        summary = label("", "git:summary");
        summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        layout->addWidget(summary);
        details = tree("details", {tr("Design change"), tr("Before / status"), tr("After / fields")});
        details->header()->setSectionResizeMode(QHeaderView::Stretch);
        details->setFixedHeight(116);
        layout->addWidget(details);
        return pane;
    }

    bool canReplace(const QString& oneFile = {})
    {
        auto affected = [&](const QString& path) {
            if (path.isEmpty()) return false;
            auto rel = QDir(root).relativeFilePath(QFileInfo(path).absoluteFilePath());
            return oneFile.isEmpty() ? !rel.startsWith("../") && !QDir::isAbsolutePath(rel) : rel == oneFile;
        };
        for (const auto& doc : editor->documents()) {
            auto path = QString::fromStdString(doc->path().generic_string());
            if (affected(path)) {
                notice(tr("Close %1 first. This panel stays open while you close project tabs.").arg(QFileInfo(path).fileName()), true);
                return false;
            }
        }
        for (const auto& lease : cc::doc::agentReservations()) {
            if (affected(field(lease, "path"))) {
                notice(tr("An agent holds a project file. Release its reservation first."), true);
                return false;
            }
            if (lease.contains("paths"))
                for (const auto& path : lease.at("paths"))
                    if (path.is_string() && affected(QString::fromStdString(path.get<std::string>()))) {
                        notice(tr("An agent holds a project path. Release its reservation first."), true);
                        return false;
                    }
        }
        if (cc::doc::pendingWrites()) {
            notice(tr("Wait for pending file saves to finish."), true);
            return false;
        }
        return true;
    }
    void openFile(const QString& file)
    {
        auto absolute = QFileInfo(QDir(root).filePath(file)).canonicalFilePath();
        if (isDesign(file) && absolute.startsWith(root + "/")) host.open(absolute);
        else notice(tr("Select an existing design in the working folder."), true);
    }
    void changeIndex(QPushButton* b)
    {
        Json names = Json::array();
        bool conflict = false;
        for (int i = 0; i < changes->topLevelItemCount(); ++i) {
            auto* row = changes->topLevelItem(i);
            if (!row->isSelected() && b != stageAll) continue;
            const auto& file = state.at("changes").at(i);
            const bool unmerged = file.value("conflict", false);
            if (b == stageAll && unmerged) continue;
            if (b == unstage ? (unmerged || file["index"] == ".") : file["work"] == ".") continue;
            conflict |= unmerged;
            names.push_back(file["path"]);
        }
        if (names.empty()) return;
        if (b == ours || b == theirs) {
            const auto path = QString::fromStdString(names[0].get<std::string>());
            if (!canReplace(path) || !host.confirm(b->text(), tr("Replace %1 with this side and stage the resolution?").arg(path))) return;
        } else if (conflict && !host.confirm(tr("Resolve conflicts"), tr("Stage the working files as the conflict resolution?"))) return;
        run(b == ours ? "ours" : b == theirs ? "theirs" : b == unstage ? "unstage" : "stage", {{"paths", names}});
    }
    void controls()
    {
        if (filling) return;
        bool add = false, remove = false, resolve = false, all = false, conflicts = false;
        const auto selected = changes->selectedItems();
        for (int i = 0; i < changes->topLevelItemCount(); ++i) {
            auto* row = changes->topLevelItem(i);
            const auto& file = state.at("changes").at(i);
            const bool conflict = file.value("conflict", false);
            conflicts |= conflict;
            all |= file["work"] != "." && !conflict;
            if (!row->isSelected()) continue;
            add |= file["work"] != ".";
            remove |= file["index"] != "." && !conflict;
            resolve |= conflict && selected.size() == 1 && isDesign(field(file, "path"));
        }
        const bool initialized = state.value("initialized", false);
        const bool ready = !operation && initialized;
        const bool merging = state.value("merging", false);
        const bool published = !field(state, "remote").isEmpty() && field(state, "branch") != "(detached)";
        init->setVisible(state.contains("initialized") && !initialized);
        branches->setVisible(initialized);
        for (auto* b : {create, pull, push}) b->setVisible(initialized);
        init->setEnabled(!operation);
        refresh->setEnabled(!operation);
        branches->setEnabled(ready && !merging);
        create->setEnabled(ready && !field(state, "head").isEmpty() && !conflicts && !merging);
        pull->setEnabled(ready && published && !conflicts && !merging);
        const bool pushing = operation && field(operation->request, "action") == "push";
        push->setText(pushing ? tr("Pushing…") : ahead >= 0 ? tr("Push (%1)").arg(ahead) : tr("Push"));
        push->setEnabled(ready && published && !field(state, "head").isEmpty() && !conflicts && ahead != 0);
        const auto target = field(state, "remote") + "/" + field(state, "destination");
        pull->setToolTip(published ? tr("Fast-forward from %1").arg(target) : tr("Configure an upstream or origin in Git first."));
        push->setToolTip(!published ? pull->toolTip() : ahead == 0 ?
            tr("No commits ahead of %1 at the last sync. Commit staged changes first.").arg(target) :
            tr("Upload local commits to %1. Staged and unstaged edits stay local.").arg(target));
        QString hint;
        if (conflicts) hint = tr("Resolve conflicts before committing.");
        else if (stageCount) {
            hint = stageCount == 1 ? tr("1 file staged locally.") : tr("%1 files staged locally.").arg(stageCount);
            if (merging) hint += tr(" Enter a message and click Commit merge.");
            else if (ahead > 0) hint += tr(" Push will send only earlier commits. Click Commit staged to include these files.");
            else hint += tr(" Enter a message and click Commit staged, then Push.");
        } else if (ahead > 0) {
            hint = ahead == 1 ? tr("1 local commit ready to push.") : tr("%1 local commits ready to push.").arg(ahead);
            if (all) hint += tr(" Unstaged edits stay local.");
        } else if (all) hint = tr("Stage the files you want to commit, then push the commit.");
        else if (published && ahead < 0 && !field(state, "head").isEmpty()) hint = tr("Push to publish this branch to %1.").arg(target);
        nextStep->setText(hint);
        nextStep->setVisible(initialized && !hint.isEmpty());
        selection->setText(selected.size() == 1 ? selected.first()->data(0, Qt::UserRole).toString() :
            changes->topLevelItemCount() ? tr("%1 files selected").arg(selected.size()) :
            ready ? tr("Working tree clean") : tr("No staged files"));
        stage->setEnabled(ready && add);
        stageAll->setEnabled(ready && all);
        unstage->setEnabled(ready && remove);
        for (auto* b : {ours, theirs}) { b->setVisible(resolve); b->setEnabled(ready); }
        message->setEnabled(ready);
        validate->setEnabled(ready);
        commit->setText(merging ? tr("Commit merge") : tr("Commit staged (%1)").arg(stageCount));
        commit->setEnabled(ready && !conflicts && (stageCount || merging) && !message->text().trimmed().isEmpty());
        open->setEnabled(!operation && isDesign(currentPath));
    }
    void run(const char* action, Json args = Json::object())
    {
        if (operation) return;
        debounce.stop();
        // A status refresh or index operation supersedes the old comparison.
        // It may still be reading an earlier selection while the user saves.
        if (preview) preview->cancel = 1;
        queued = nullptr;
        args["action"] = action;
        args["quick"] = std::string_view(action) == "status" || std::string_view(action) == "push";
        args["root"] = root.toStdString();
        args["snapshot"] = field(state, "snapshot").toStdString();
        operation = std::make_shared<Job>();
        operation->request = std::move(args);
        notice(std::string_view(action) == "push" ?
            tr("Pushing to %1/%2…").arg(field(state, "remote"), field(state, "destination")) :
            tr("Git · %1…").arg(QString::fromLatin1(action)));
        controls();
        updateProgress();
        QThreadPool::globalInstance()->start([job = operation] { job->run(); });
    }
    void showEdges()
    {
        dependencies->clear();
        std::map<QString, QList<std::pair<QString, QString>>> graph;
        for (const auto& edge : state.at("edges"))
            graph[field(edge, "owner")].append({field(edge, "path"), field(edge, "state")});
        std::set<QString> visited;
        std::function<void(QTreeWidgetItem*, const QString&, const QString&)> add;
        add = [&](QTreeWidgetItem* parent, const QString& path, const QString& kind) {
            auto* row = new QTreeWidgetItem(parent, {QFileInfo(path).fileName(), kind});
            row->setData(0, Qt::UserRole, path);
            row->setData(0, Qt::UserRole + 1, path);
            row->setToolTip(0, path);
            row->setIcon(0, fileIcon(path));
            if (kind == "missing" || kind == "stale") row->setForeground(1, theme::pal().danger);
            if (path == currentPath) dependencies->setCurrentItem(row);
            if (!visited.insert(path).second) return; // shared sources and assembly-sketch backlinks
            for (const auto& [child, status] : graph[path]) add(row, child, status);
        };
        auto* rootItem = dependencies->invisibleRootItem();
        for (const auto& [child, status] : graph["cleancad.project.json"]) add(rootItem, child, status);
        for (const auto& design : state.at("designs")) {
            auto path = QString::fromStdString(design.get<std::string>());
            if (!visited.count(path)) add(rootItem, path, tr("standalone"));
        }
        dependencies->expandAll();
        if (state["changes"].empty()) dependencies->setCurrentItem(nullptr);
        else if (!dependencies->currentItem()) dependencies->setCurrentItem(dependencies->topLevelItem(0));
    }
    void fill()
    {
        filling = true;
        branches->clear();
        const bool initialized = state.value("initialized", false);
        const auto branch = field(state, "branch"), head = field(state, "head"), upstream = field(state, "upstream");
        for (const auto& item : state["branches"]) branches->addItem(QString::fromStdString(item.get<std::string>()));
        if (branches->findText(branch) < 0) branches->addItem(branch);
        branches->setCurrentText(branch);
        auto counts = field(state, "counts").split(' ');
        ahead = counts.size() == 2 && counts[0].startsWith('+') ? counts[0].mid(1).toInt() : -1;
        const QString tracking = counts.size() == 2 ?
            tr("%1 ahead · %2 behind").arg(counts[0].mid(1), counts[1].mid(1)) : QString();
        sync->setText(!initialized ? tr("Git has not been initialized") : upstream.isEmpty() ?
            tr("Local branch  ·  %1").arg(head.isEmpty() ? tr("No commits") : head.left(8)) : upstream + " · " + tracking);
        sync->setToolTip(root + "\n" + sync->text());
        changes->clear();
        stageCount = 0;
        auto change = [](const QString& code) {
            if (code == "M") return tr("Modified");
            if (code == "D") return tr("Deleted");
            if (code == "A") return tr("Added");
            if (code == "?") return tr("New");
            return code == "." ? QString() : code;
        };
        for (const auto& item : state["changes"]) {
            const auto path = field(item, "path");
            bool conflict = item.value("conflict", false);
            if (!conflict && item.at("index") != ".") ++stageCount;
            auto* row = new QTreeWidgetItem(changes, {isDesign(path) ? QFileInfo(path).fileName() : path,
                conflict ? tr("Conflict") : change(field(item, "work")), conflict ? QString() : change(field(item, "index"))});
            row->setData(0, Qt::UserRole, path);
            row->setData(0, Qt::UserRole + 1, path);
            row->setToolTip(0, path);
            row->setIcon(0, fileIcon(path));
            row->setForeground(1, conflict ? theme::pal().danger : theme::pal().accentText);
            row->setForeground(2, theme::pal().success);
            if (currentPath == path) changes->setCurrentItem(row);
        }
        tabs->setTabText(0, tr("Changes (%1)").arg(changes->topLevelItemCount()));
        if (!changes->currentItem() && changes->topLevelItemCount()) {
            auto* first = changes->topLevelItem(0);
            for (int i = 0; i < changes->topLevelItemCount(); ++i)
                if (isDesign(changes->topLevelItem(i)->data(0, Qt::UserRole).toString())) { first = changes->topLevelItem(i); break; }
            changes->setCurrentItem(first);
        }
        history->clear();
        left->clear();
        right->clear();
        left->addItem(tr("Empty"), "");
        right->addItem(tr("Working file"), "work");
        if (initialized) for (auto* c : {left, right}) c->addItem(tr("Staged file"), "index");
        for (const auto& rev : state["history"]) {
            const auto id = field(rev, "oid"), subject = field(rev, "subject");
            auto* row = new QTreeWidgetItem(history, {subject, field(rev, "date"), id.left(8)});
            row->setData(0, Qt::UserRole, id);
            row->setData(0, Qt::UserRole + 1, field(rev, "parent"));
            const auto tip = subject + "\n" + field(rev, "author") + "\n" + id;
            row->setToolTip(0, tip);
            for (auto* c : {left, right}) {
                c->addItem((id == head ? "HEAD  " : "") + id.left(8) + "  " + subject, id);
                c->setItemData(c->count() - 1, tip, Qt::ToolTipRole);
            }
        }
        if (history->topLevelItemCount()) history->setCurrentItem(history->topLevelItem(0));
        if (scan) { scan->cancel = 1; scan.reset(); }
        if (state.value("scanning", false)) {
            dependencies->clear();
            health->setText(tr("Checking saved references…"));
            health->setToolTip({});
            health->setStyleSheet({});
            scan = std::make_shared<Job>();
            scan->request = {{"action", "references"}, {"root", root.toStdString()}};
            QThreadPool::globalInstance()->start([job = scan] { job->run(); });
        } else showHealth();
        if (!initialized || (changes->topLevelItemCount() == 0 && tabs->currentIndex() == 0)) tabs->setCurrentIndex(2);
        if (tabs->currentIndex() == 1 && !history->topLevelItemCount()) tabs->setCurrentIndex(2);
        auto watched = watcher.files() + watcher.directories();
        if (!watched.isEmpty()) watcher.removePaths(watched);
        QStringList watch{root, root + "/.git/index", root + "/.git/HEAD", root + "/cleancad.project.json"};
        for (const auto& d : state.at("designs")) watch << QFileInfo(root + "/" + QString::fromStdString(d.get<std::string>())).path();
        watch.removeDuplicates();
        watcher.addPaths(watch);
        filling = false;
        controls();
        selectItem();
    }
    void showHealth()
    {
        showEdges();
        QStringList problems;
        for (const auto& issue : state.at("errors")) problems << QString::fromStdString(issue.get<std::string>());
        health->setText(problems.isEmpty() ? tr("%1 saved designs  ·  References checked").arg(state["designs"].size()) :
            tr("%1 project issues  ·  %2").arg(problems.size()).arg(problems.first()));
        health->setToolTip(problems.join('\n').toHtmlEscaped());
        health->setStyleSheet("color:" + (problems.isEmpty() ? theme::pal().success : theme::pal().danger).name());
    }
    void fillPaths(const Json& list, const QString& chosen)
    {
        paths->clear();
        for (const auto& item : list) {
            const auto path = QString::fromStdString(item.get<std::string>());
            paths->addItem(fileIcon(path), path, path);
        }
        if (!chosen.isEmpty() && paths->findData(chosen) < 0) paths->addItem(fileIcon(chosen), chosen, chosen);
        if (!chosen.isEmpty()) paths->setCurrentIndex(paths->findData(chosen));
        currentPath = paths->currentData().toString();
    }
    void selectItem()
    {
        if (filling || !state.contains("designs")) return;
        const bool past = tabs->currentIndex() == 1;
        auto* tree = tabs->currentIndex() == 0 ? changes : past ? history : dependencies;
        auto* item = tree->currentItem();
        if (!item) {
            if (preview) preview->cancel = 1;
            queued = nullptr;
            scene.reset();
            details->clear();
            viewport->setScene({}, false);
            summary->setText(tr("Select a part or assembly to compare."));
            return;
        }
        auto a = field(state, "head"), b = QString("work");
        if (past) {
            a = item->data(0, Qt::UserRole + 1).toString();
            b = item->data(0, Qt::UserRole).toString();
        } else {
            currentPath = item->data(0, Qt::UserRole).toString();
            if (tree == changes) {
                const auto& change = state.at("changes").at(changes->indexOfTopLevelItem(item));
                if (change.value("conflict", false)) {
                    a = "ours"; b = "theirs";
                } else if (change.at("work") == ".") b = "index";
                else if (change.at("index") != ".") a = "index";
            }
            fillPaths(state["designs"], currentPath);
        }
        if (left->findData(a) < 0) left->addItem(a == "ours" ? tr("Ours") : a.left(8), a);
        if (right->findData(b) < 0) right->addItem(b == "theirs" ? tr("Theirs") : b.left(8), b);
        left->setCurrentIndex(left->findData(a));
        right->setCurrentIndex(right->findData(b));
        requestPreview(past);
    }
    void requestPreview(bool past)
    {
        if (!past) currentPath = paths->currentData().toString();
        controls();
        if (preview) preview->cancel = 1;
        queued = nullptr;
        scene.reset();
        showingAfter = false;
        details->clear();
        viewport->setScene({}, false);
        if (!past && (!isDesign(currentPath) || !state.value("initialized", false))) {
            summary->setText(!isDesign(currentPath) ? tr("Select a part or assembly to compare.") : tr("Initialize Git to compare revisions."));
            return;
        }
        queued = {{"action", "compare"}, {"path", currentPath.toStdString()}, {"root", root.toStdString()}, {"history", past},
                  {"before", left->currentData().toString().toStdString()}, {"after", right->currentData().toString().toStdString()}};
        summary->setText(tr("Building comparison…"));
        startPreview();
    }
    void startPreview()
    {
        if (preview || queued.is_null()) return;
        preview = std::make_shared<Job>();
        preview->request = std::exchange(queued, Json());
        for (const auto& doc : editor->documents()) {
            if (doc->path().empty()) continue;
            const auto rel = QDir(root).relativeFilePath(QString::fromStdString(doc->path().generic_string()));
            if (rel.startsWith("../") || QDir::isAbsolutePath(rel)) continue;
            auto [version, built] = doc->savedGitGeometry();
            if (built) preview->saved.emplace(version, std::move(built));
        }
        QThreadPool::globalInstance()->start([job = preview] { job->run(); });
    }
    void display(bool fit)
    {
        if (!scene) return;
        const int mode = modes->checkedId();
        auto objects = mode == 0 ? scene->before : mode == 2 ? scene->after : scene->overlay;
        if (mode != 1) for (auto& o : objects) o.color = theme::pal().modelBody;
        viewport->setScene(std::move(objects), fit);
    }
    void updateProgress()
    {
        const QString kind = operation ? field(operation->request, "action") :
                             preview && !preview->cancel ? QStringLiteral("compare") :
                             scan ? QStringLiteral("references") : QString();
        if (kind != activityKind) {
            activityKind = kind;
            elapsed.start();
            progress->setVisible(!kind.isEmpty());
            activity->setVisible(!kind.isEmpty());
        }
        if (kind.isEmpty()) return;
        QString phase;
        int percent = -1;
        if (operation) {
            std::lock_guard lock(operation->progressLock);
            phase = operation->phase;
            percent = operation->percent;
        }
        QString label;
        if (phase == "count") label = tr("Counting objects");
        else if (phase == "compress") label = tr("Compressing");
        else if (phase == "upload") label = tr("Uploading");
        else if (phase == "resolve") label = tr("Resolving deltas");
        else if (phase == "ack") label = tr("Waiting for remote");
        else if (phase == "refresh") label = tr("Refreshing status");
        else if (phase == "check" || kind == "validate") label = tr("Checking staged files");
        else if (phase == "commit" || kind == "commit") label = tr("Committing locally");
        else if (kind == "push") label = tr("Connecting");
        else if (kind == "pull") label = tr("Pulling");
        else if (kind == "compare") label = tr("Comparing");
        else if (kind == "references") label = tr("Checking references");
        else if (kind == "stage") label = tr("Staging");
        else if (kind == "unstage") label = tr("Unstaging");
        else label = tr("Updating project");
        progress->setAccessibleName(label);
        progress->setRange(0, percent < 0 ? 0 : 100);
        if (percent >= 0) {
            progress->setValue(percent);
            label += QStringLiteral("  %1%").arg(percent);
        }
        const auto seconds = elapsed.elapsed() / 1000;
        activity->setText(tr("%1  ·  %2:%3").arg(label).arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0')));
    }
    void poll()
    {
        if (scan && scan->done) {
            auto job = std::exchange(scan, {});
            if (!job->error.isEmpty()) {
                health->setText(job->error);
            } else {
                state.update(job->result);
                filling = true;
                showHealth();
                filling = false;
                if (tabs->currentIndex() == 2) selectItem();
            }
        }
        if (operation && operation->done) {
            auto job = std::exchange(operation, {});
            const auto action = field(job->request, "action");
            if (!job->error.isEmpty()) {
                notice(action == "push" ? tr("Push · %1").arg(job->error) : job->error, true);
                controls();
            } else {
                if (action == "commit") message->clear();
                state = std::move(job->result);
                fill();
                if (action == "init") tabs->setCurrentIndex(0);
                auto text = action == "validate" ? tr("Staged project passed validation.") :
                    action == "commit" ? tr("Committed %1 locally.").arg(field(state, "head").left(8)) :
                    action == "status" ? tr("Saved files only. Double-click a design to open it.") :
                    tr("Git %1 complete.").arg(action);
                if (action == "push") {
                    const auto target = field(job->request, "remote") + "/" + field(job->request, "destination");
                    text = field(state, "push_outcome") == "current" ?
                        tr("%1 was already up to date. No commits sent.").arg(target) :
                        tr("Push complete · %1 accepted the update.").arg(target);
                    if (stageCount) text += tr(" Staged files remain local.");
                }
                notice(text);
            }
        }
        updateProgress();
        if (preview && !preview->done && !preview->cancel && !showingAfter && modes->checkedId() != 0) {
            if (auto after = preview->availableAfter.exchange({})) {
                auto objects = after->objects;
                for (auto& o : objects) o.color = theme::pal().modelBody;
                viewport->setScene(std::move(objects), true);
                summary->setText(tr("Showing After while comparing the earlier revision…"));
                showingAfter = true;
            }
        }
        if (preview && preview->done) {
            auto job = std::exchange(preview, {});
            if (job->cancel) { startPreview(); return; }
            if (!job->error.isEmpty()) {
                viewport->setScene({}, false);
                summary->setText(job->error);
                summary->setToolTip(job->error.toHtmlEscaped());
                return;
            }
            if (job->result.contains("paths")) {
                fillPaths(job->result["paths"], field(job->result, "path"));
                controls();
            }
            scene = std::move(job);
            summary->setText(scene->summary.isEmpty() ? tr("No CAD files changed in this commit.") : scene->summary);
            summary->setToolTip(summary->text());
            for (const auto& fields : scene->details) {
                auto* row = new QTreeWidgetItem(details, fields);
                for (int i = 0; i < fields.size(); ++i) row->setToolTip(i, fields[i]);
            }
            display(!showingAfter);
        }
    }
public:
    GitPanel(MainWindow* window, GitPanelHost actions, QString folder)
        : QDialog(window), editor(window), host(std::move(actions)), root(std::move(folder))
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(tr("Git Project — %1").arg(QFileInfo(root).fileName()));
        setWindowIcon(theme::icon("git-branch"));
        setObjectName("gitProject");
        setProperty("gitRoot", root);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(16, 13, 16, 12);
        layout->setSpacing(12);
        if (root.isEmpty()) {
            setWindowTitle(tr("Git Project"));
            auto* title = label(tr("Open a CleanCAD Git project"));
            titleFont(title, 17);
            layout->addWidget(title);
            layout->addWidget(label(tr("Choose a folder with cleancad.project.json or copy this design and its linked files.")));
            auto* row = new QHBoxLayout;
            auto* browse = button("browse", tr("Open folder…"), "folder");
            auto* copy = button("copy", tr("Save Git Project Copy…"), "save");
            row->addWidget(browse);
            row->addWidget(copy);
            layout->addLayout(row);
            connect(browse, &QPushButton::clicked, this, [this] {
                auto folder = QFileDialog::getExistingDirectory(this, tr("Choose a Git project"));
                if (folder.isEmpty()) return;
                if (!QFileInfo::exists(folder + "/cleancad.project.json")) {
                    editor->showStatus(tr("Choose the folder containing cleancad.project.json."));
                    return;
                }
                showGitPanel(editor, host, folder);
                close();
            });
            connect(copy, &QPushButton::clicked, this, [this] { auto save = host.copy; close(); save(); });
            return;
        }
        auto* active = window->document().get();
        if (active && !active->path().empty()) {
            auto rel = QDir(root).relativeFilePath(QString::fromStdString(active->path().generic_string()));
            if (!rel.startsWith("../") && !QDir::isAbsolutePath(rel)) currentPath = rel;
        }
        header(layout);
        auto* splitter = new QSplitter;
        splitter->setChildrenCollapsible(false);
        splitter->setHandleWidth(12);
        splitter->addWidget(files());
        splitter->addWidget(comparison());
        splitter->setSizes({370, 660});
        layout->addWidget(splitter, 1);
        status = label("", "git:status");
        status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto* footer = new QHBoxLayout;
        footer->addWidget(status, 1);
        activity = label("", "git:activity");
        activity->hide();
        footer->addWidget(activity);
        progress = new QProgressBar;
        progress->setObjectName("git:progress");
        progress->setTextVisible(false);
        progress->setFixedSize(210, 10);
        progress->hide();
        footer->addWidget(progress);
        layout->addLayout(footer);
        const auto available = window->screen()->availableGeometry().size();
        resize(QSize(1120, 735).boundedTo(available - QSize(42, 80)));
        auto* timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { poll(); });
        timer->start(45);
        debounce.setSingleShot(true);
        connect(&debounce, &QTimer::timeout, this, [this] { if (!operation && isVisible()) run("status"); });
        auto changed = [this] { if (!operation) debounce.start(600); };
        connect(&watcher, &QFileSystemWatcher::fileChanged, this, changed);
        connect(&watcher, &QFileSystemWatcher::directoryChanged, this, changed);
        run("status");
    }
    ~GitPanel() override {
        if (preview) preview->cancel = 1;
        if (scan) scan->cancel = 1;
    }
    void reject() override {
        if (operation && field(operation->request, "action") != "status") {
            notice(tr("Wait for the current Git operation to finish.")); return;
        }
        QDialog::reject();
    }
};
} // namespace

void rememberGitPreview(cc::doc::Document& doc)
{
    // Keep the pre-edit revision while it is still displayed. Only index meshes
    // the viewport already built. This path never requests a rebuild or a read.
    auto [version, result] = doc.savedGitGeometry();
    if (!result || result->meshes.empty()) return;
    const auto path = doc.path();
    QThreadPool::globalInstance()->start([path, version, result] {
        try {
            const auto folder = cc::doc::gitProjectRoot(path, false);
            if (folder.empty()) return;
            const auto root = QFileInfo(QString::fromStdString(folder.generic_string())).canonicalFilePath();
            if (root.isEmpty() || previewCache().snapshot(root).count(version)) return;
            Job job;
            if (auto revision = job.collect(result, {}, true)) previewCache().remember(root, version, revision);
        } catch (const std::exception&) {
            // Cache population is optional, e.g. a project was moved while open.
        }
    });
}

void showGitPanel(MainWindow* window, GitPanelHost host, const QString& folder)
{
    QString root = folder;
    if (root.isEmpty() && window->document() && !window->document()->path().empty())
        root = QString::fromStdString(cc::doc::gitProjectRoot(window->document()->path(), false).generic_string());
    if (!root.isEmpty()) root = QFileInfo(root).canonicalFilePath();
    for (auto* w : QApplication::topLevelWidgets())
        if (w->objectName() == "gitProject" && w->property("gitRoot").toString() == root && w->isVisible()) {
            w->raise(); w->activateWindow(); return;
        }
    auto* panel = new GitPanel(window, std::move(host), root);
    panel->show();
    panel->raise();
    panel->activateWindow();
}
} // namespace cc::ui
