#include "cc/ui/SpaceMouse.h"
#include "cc/doc/Project.h"
#include "cc/doc/Tendon.h"
#include "cc/doc/Deformation.h"
#include "cc/doc/Describe.h"
#include "cc/doc/Progress.h"
#include "cc/ui/Plugin.h"
#include "cc/ui/ProjectPanel.h"
#include "cc/ui/DrawingPanel.h"

#include <QInputDialog>
#include "cc/ui/MainWindow.h"
#include "cc/ui/AgentTabBar.h"
#include "cc/ui/AgentMarkup.h"
#include "cc/ui/AppUpdate.h"
#include "cc/ui/RecoveryManager.h"
#include "cc/ui/ChangeReviewPanel.h"
#include "cc/ui/GitPanel.h"
#include "cc/ui/RepairGuidePanel.h"
#include "cc/ui/DesignChecksPanel.h"
#include "cc/ui/AssemblyOverviewPanel.h"
#include "cc/ui/DocumentUnits.h"
#include "cc/doc/Dependencies.h"

#include "cc/ui/PreferencesDialog.h"
#include "cc/ui/InspectTools.h"
#include "cc/ui/JointJog.h"

#include "cc/doc/Drawing2D.h"
#include "cc/doc/Measure.h"
#include "cc/doc/Exchange.h"
#include "cc/kernel/Exchange.h"
#include "cc/kernel/SurfaceReduction.h"

#include <QFile>
#include <QDesktopServices>
#include <QDir>
#include <QUrl>
#include <QFileInfo>
#include <QPointer>
#include <QThreadPool>

#include "cc/render/Viewport.h"
#include "cc/ui/ActivityPanel.h"
#include "cc/ui/Browser.h"
#include "cc/ui/Canvas.h"
#include "cc/ui/CommandSearch.h"
#include "cc/ui/FeatureDialog.h"
#include "cc/ui/MarkingMenu.h"
#include "cc/ui/KeyBindings.h"
#include <QJsonDocument>
#include "cc/ui/ParametersDialog.h"
#include "cc/ui/Ribbon.h"
#include "cc/ui/SketchEditor.h"
#include "cc/ui/SketchStyle.h"
#include "cc/ui/Theme.h"
#include "ViewportColours.h"
#include "cc/ui/Timeline.h"
#include "cc/ui/ViewTools.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QComboBox>
#include <QCursor>
#include <QToolTip>
#include <QDialog>
#include <QDockWidget>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QLineEdit>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWindow>
#include <QMessageBox>
#include <QPainter>
#include <QFontMetrics>
#include <QLineF>
#include <QPointer>
#include <QTimer>
#include <QQuaternion>
#include <QMatrix3x3>
#include <QDateTime>
#include <QRegularExpression>
#include <QSettings>
#include <QToolButton>
#include <QTabBar>
#include <QVBoxLayout>

#include "cc/sketch/Solver.h"
#include "SketchDrag.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <map>
#include <set>
#include <unordered_set>
#include <GCPnts_TangentialDeflection.hxx>
#include <Standard_Failure.hxx>
#include <spdlog/spdlog.h>

namespace cc::ui {

namespace fs = std::filesystem;
using Tool = SketchEditor::Tool;

namespace {

constexpr auto recentFilesKey = "files/recent";

void rememberRecentFile(const QString& file)
{
    if (file.isEmpty()) return;
    const QFileInfo info(file);
    const QString canonical = info.canonicalFilePath();
    const QString path = canonical.isEmpty() ? info.absoluteFilePath() : canonical;
    QSettings settings;
    QStringList files = settings.value(recentFilesKey).toStringList();
    const auto old = files;
#ifdef Q_OS_WIN
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    files.removeIf([&](const QString& existing) { return existing.compare(path, sensitivity) == 0; });
    files.prepend(path);
    while (files.size() > 20) files.removeLast();
    if (files != old) settings.setValue(recentFilesKey, files);
}

// A menu whose entries don't close it (the Selection Filters: several ticked or unticked in a row, Fusion's): a click (the
// release) or Return / Space on one runs it and the menu stays, till a click outside it or Esc.
class StayOpenMenu : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject* o, QEvent* e) override
    {
        auto* menu = qobject_cast<QMenu*>(o);
        if (!menu)
            return false;
        QAction* a = nullptr;
        if (e->type() == QEvent::MouseButtonRelease && static_cast<QMouseEvent*>(e)->button() == Qt::LeftButton)
            a = menu->actionAt(static_cast<QMouseEvent*>(e)->position().toPoint());
        else if (e->type() == QEvent::KeyPress)
            if (const int k = static_cast<QKeyEvent*>(e)->key(); k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_Space)
                a = menu->activeAction();
        if (!a || !a->isEnabled() || a->menu() || a->isSeparator())
            return false;
        a->trigger();
        menu->update();
        return true;
    }
};

// The view's colours from the theme's tokens (SolidCraft's highlight look: the same blues whatever the accent).
cc::render::ViewWindow::HighlightStyle highlightStyle()
{
    const auto& p = theme::pal();
    cc::render::ViewWindow::HighlightStyle s;
    s.selectFace = p.selectFace;
    s.selectEdge = p.selectEdge;
    s.selectRim = p.selectRim;
    s.bodySelected = p.bodySelected;
    s.hoverEdge = p.hoverCore;
    s.hoverHalo = p.hoverHalo;
    s.referenceHover = p.referenceHover;
    s.referenceSelect = p.referenceSelect;
    s.edge = p.bodyEdge;
    s.previewCut = p.previewCut;
    s.previewCutEdge = p.previewCutEdge;
    s.windowBox = p.windowBox;
    s.crossingBox = p.crossingBox;
    s.orbitPivot = p.orbitPivot;
    s.orbitPivotRim = p.orbitPivotRim;
    return s;
}

} // namespace

MainWindow::MainWindow(cc::render::GraphicsApi api, QWidget* parent, MainWindow* workspace)
    : QMainWindow(parent), m_graphicsApi(api), m_workspaceRoot(workspace ? workspace : this)
{
    m_paneId = workspace ? workspace->m_nextPaneId++ : 0;
    m_workspaceRoot->m_workspacePanes.push_back(this);
    if (!workspace) activatePane();
    m_markupStore = workspace ? workspace->m_markupStore : new AgentMarkupStore(this);
    setObjectName(QStringLiteral("workspace:pane:%1").arg(m_paneId));
    resize(1600, 1000);
    if (!workspace) {
        theme::setTheme(theme::savedTheme());
        qApp->setStyleSheet(theme::styleSheet());
    }

    m_viewport = new cc::render::Viewport(api, this);
    m_viewport->setBackground(theme::pal().canvasTop, theme::pal().canvasBottom);
    m_viewport->view()->setHighlightStyle(highlightStyle());
    m_viewport->view()->refreshCursor();
    m_viewport->view()->installEventFilter(this);   // (a sketch's input kept attached: see eventFilter)
    auto* central = new QWidget(this);
    m_paneContent = central;
    auto* v = new QVBoxLayout(central);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    v->addWidget(buildAppBar());
    m_ribbon = new Ribbon(central);
    v->addWidget(m_ribbon);
    v->addWidget(m_viewport, 1);
    DrawingPanel::Host drawingHost;
    drawingHost.document = [this] { return m_doc; };
    drawingHost.last = [this] { return m_last; };
    drawingHost.askFile = [this](bool save, const QString& title, const QString& filter, const QString& suggested) { return askFile(save, title, filter, suggested); };
    drawingHost.status = [this](const QString& message) { showStatus(message, 5000); };
    drawingHost.close = [this] { closeDrawing(); };
    m_drawing = new DrawingPanel(std::move(drawingHost), central);
    m_drawing->hide();
    v->addWidget(m_drawing, 1);
    m_timeline = new TimelineBar(central);
    v->addWidget(m_timeline);
    setCentralWidget(central);

    buildRibbon();
    m_timeline->setComponentColorsAction(findChild<QAction*>(QStringLiteral("display_component_colors")));
    buildCanvas();
    qApp->installEventFilter(this);
    m_viewport->view()->setBodyDrag([this](QPointF at) { return startOccurrenceDrag(at); },
                                    [this](QPointF at) { moveOccurrenceDrag(at); }, [this] { endOccurrenceDrag(); });
    makeCommandReal("new_component", [this] {
        if (!m_doc)
            newDocument();
        op("component.create", {{"activate", true}});
    });
    makeCommandReal("drive_joints", [this] { startTool<DriveTool>(); });
    makeCommandReal("motion_study", [this] { startTool<DriveTool>(); });
    makeCommandReal("motion_link", [this] { startTool<MotionLinkTool>(); });
    // The agents' panel: a dock beside the view, shut till it's wanted.
    m_activity = new ActivityPanel(this);
    addDockWidget(Qt::RightDockWidgetArea, m_activity);
    m_activity->hide();
    connect(m_viewport->view(), &cc::render::ViewWindow::selectionChanged, m_activity, &ActivityPanel::selectionChanged);
    connect(m_activity, &ActivityPanel::pickWanted, this, [this](const QString& kind) {
        // A question that wants a pick: only that kind picks till it's answered; what's in the
        // way (a command's dialog, an Inspect tool) goes first.
        auto* view = m_viewport->view();
        if (kind.isEmpty()) {
            if (m_askFilter) {
                view->selectionFilter() = m_filterBeforeAsk;
                view->setReferenceFilter({});
            }
            m_askFilter = false;
            return;
        }
        endTool();
        endFeature();
        if (!m_askFilter)
            m_filterBeforeAsk = view->selectionFilter();
        m_askFilter = true;
        cc::render::SelectionFilter f{false, false, false, false};
        f.bodies = kind == "body";
        f.faces = kind == "face" || kind == "any";
        f.edges = kind == "edge" || kind == "any";
        f.vertices = kind == "vertex" || kind == "any";
        view->selectionFilter() = f;
        // (Only the kind asked for is hovered and taken: reference geometry too only for "any".)
        if (kind == "any")
            view->setReferenceFilter({});
        else
            view->setReferenceFilter([](const std::string&) { return false; });
        view->scene().selection.clear();
        m_viewport->sceneChanged();
    });
    applyShortcuts();
    m_spaceMouse = new SpaceMouse(m_viewport, this, [this] { return !m_sketch && !m_feature && !m_tool; });

    auto* reservations = new QTimer(this);
    connect(reservations, &QTimer::timeout, this, [this, seen = uint64_t(0)]() mutable {
        const auto revision = cc::doc::agentReservationRevision();
        if (seen == revision) return;
        seen = revision;
        applyBusy();
        updateTabs();
    });
    reservations->start(100);

    // The timeline drives the document.
    connect(m_timeline, &TimelineBar::rollbackTo, this, [this](const std::string& f) {
        op("timeline.rollback", f.empty() ? cc::doc::Json{{"to", nullptr}} : cc::doc::Json{{"to", f}});
    });
    connect(m_timeline, &TimelineBar::editFeature, this, &MainWindow::editFeature);
    connect(m_timeline, &TimelineBar::capturePosition, this, [this] { capturePosition(); });
    connect(m_timeline, &TimelineBar::revertPosition, this, [this] { revertPosition(); });
    connect(m_timeline, &TimelineBar::selectionChanged, this, [this](const std::vector<std::string>& ids) {
        m_timelineSelection = ids;
        // With a dialog open that takes features (a pattern's, a mirror's): that's what the click is for.
        if (!(m_feature && m_feature->timelinePicked(ids, true)))   // (a pattern's or mirror's turns to Features)
            highlightFeatures(ids);
        // A joint clicked on the timeline: its jog handles (the last one picked).
        m_jogTimeline.clear();
        if (m_doc && m_last && m_last->assembly)
            for (auto it = ids.rbegin(); it != ids.rend() && m_jogTimeline.empty(); ++it) {
                const auto f = m_doc->definition()->feature(*it);
                if (!f || f->type != "joint" || f->data.value("type", "") == "rigid")
                    continue;
                for (const cc::doc::AssemblyJoint& j : m_last->assembly->joints)
                    if (j.feature == f->id && (m_jogTimeline.empty() || j.prefix.empty()))
                        m_jogTimeline = j.key;
            }
        updateJog();
    });
    connect(m_timeline, &TimelineBar::renameFeature, this,
            [this](const std::string& id, const QString& n) { op("feature.rename", {{"feature", id}, {"name", n.toStdString()}}); });
    connect(m_timeline, &TimelineBar::suppressFeature, this,
            [this](const std::string& id, bool s) { op("feature.suppress", {{"feature", id}, {"suppressed", s}}); });
    connect(m_timeline, &TimelineBar::lockJoint, this,
            [this](const std::string& id, bool locked) { op("joint.lock", {{"joint", id}, {"locked", locked}}); });
    connect(m_timeline, &TimelineBar::disregardWarning, this, [this](const std::string& id, bool on) {
        if (!op("feature.disregard_warning", {{"feature", id}, {"disregard", on}}).is_null())
            if (const auto f = m_doc ? m_doc->definition()->feature(id) : nullptr)
                showStatus(on ? tr("%1: warning disregarded (right-click it to show it again)").arg(QString::fromStdString(f->name))
                              : tr("%1: its warning shows again").arg(QString::fromStdString(f->name)),
                           5000);
    });
    connect(m_timeline, &TimelineBar::suppressFeatures, this, [this](const std::vector<std::string>& ids, bool s) {
        if (!m_doc || ids.empty())
            return;
        m_doc->beginTransaction(s ? "Suppress Features" : "Unsuppress Features");
        try {
            for (const auto& id : ids)
                m_doc->apply("feature.suppress", {{"feature", id}, {"suppressed", s}});
            m_doc->commitTransaction();
        } catch (const std::exception& e) {
            m_doc->abortTransaction();
            showStatus(QString::fromUtf8(e.what()), 6000);
        }
    });
    connect(m_timeline, &TimelineBar::renameRequested, this, [this](const std::string& id) {
        const auto f = m_doc ? m_doc->definition()->feature(id) : nullptr;
        QString name = f ? QString::fromStdString(f->name) : QString();
        if (f && askText(tr("Rename"), tr("Name"), name))
            op("feature.rename", {{"feature", id}, {"name", name.toStdString()}});
    });
    connect(m_timeline, &TimelineBar::groupFeatures, this, [this](const std::vector<std::string>& ids) {
        cc::doc::Json list = cc::doc::Json::array();
        for (const std::string& id : ids)
            list.push_back(id);
        op("timeline.group", {{"features", std::move(list)}});
    });
    connect(m_timeline, &TimelineBar::ungroup, this, [this](const std::string& group) { op("timeline.ungroup", {{"group", group}}); });
    // Branches of the timeline (Definition.h: Branch): one off a main feature, named; its name clicked, its configuration.
    connect(m_timeline, &TimelineBar::branchFrom, this, [this](const std::string& after) {
        if (!m_doc)
            return;
        const auto def = m_doc->definition();
        QString name = tr("Branch%1").arg(def->branchCounter + 1);
        if (!askText(tr("New Branch"), tr("Name (its configuration's too)"), name) || name.trimmed().isEmpty())
            return;
        cc::doc::Json args{{"name", name.trimmed().toStdString()}};
        if (!after.empty())
            args["after"] = after;
        // A branch comes off the main timeline: from inside another, back to the main one first (one undo step).
        std::string mainConfig;
        if (!def->activeBranch().empty())
            for (const auto& c : def->configurations)
                if (c.branch.empty()) {
                    mainConfig = c.name;
                    break;
                }
        m_doc->beginTransaction("Branch " + name.trimmed().toStdString());
        if (!mainConfig.empty())
            op("config.activate", {{"name", mainConfig}});
        op("branch.create", args);
        m_doc->commitTransaction();
        showStatus(tr("%1: what you add now goes in this branch only (click Main on the timeline to go back)").arg(name.trimmed()), 8000);
    });
    connect(m_timeline, &TimelineBar::activateConfiguration, this, [this](const QString& name) {
        if (!m_doc)
            return;
        std::string want = name.toStdString();
        if (want.empty())   // the main timeline: its first configuration
            for (const auto& c : m_doc->definition()->configurations)
                if (c.branch.empty()) {
                    want = c.name;
                    break;
                }
        if (!want.empty() && want != m_doc->definition()->activeConfiguration)
            op("config.activate", {{"name", want}});
    });
    connect(m_timeline, &TimelineBar::deleteBranch, this, [this](const std::string& branch) {
        const cc::doc::Branch* b = m_doc ? m_doc->definition()->branch(branch) : nullptr;
        if (b && confirm(tr("Delete Branch"), tr("Delete the branch %1 and what's in it? Its configuration builds the main timeline again.")
                                                    .arg(QString::fromStdString(b->name))))
            op("branch.delete", {{"branch", branch}});
    });
    connect(m_timeline, &TimelineBar::renameBranch, this, [this](const std::string& branch) {
        const cc::doc::Branch* b = m_doc ? m_doc->definition()->branch(branch) : nullptr;
        QString name = b ? QString::fromStdString(b->name) : QString();
        if (b && askText(tr("Rename Branch"), tr("Name"), name))
            op("branch.rename", {{"branch", branch}, {"name", name.toStdString()}});
    });
    connect(m_timeline, &TimelineBar::collapseGroup, this, [this](const std::string& group, bool collapsed) { op("timeline.group_set", {{"group", group}, {"collapsed", collapsed}}); });
    connect(m_timeline, &TimelineBar::deleteFeatures, this, [this](const std::vector<std::string>& ids) {
        if (!m_doc)
            return;
        // Last first (what uses an earlier one goes before it), one undo step.
        m_doc->beginTransaction("Delete features");
        for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
            if (m_sketch && m_sketch->featureId() == *it)
                finishSketch();
            op("feature.delete", {{"feature", *it}});
        }
        m_doc->commitTransaction();
        showStatus(tr("Deleted %1 features").arg(ids.size()));
    });
    connect(m_timeline, &TimelineBar::deleteFeature, this, [this](const std::string& id) {
        if (m_sketch && m_sketch->featureId() == id)
            finishSketch();
        op("feature.delete", {{"feature", id}});
    });
    connect(m_timeline, &TimelineBar::moveFeature, this, [this](const std::string& id, const std::string& after) {
        op("feature.move", {{"feature", id}, {"after", after.empty() ? cc::doc::Json(nullptr) : cc::doc::Json(after)}});
    });
    // An Update that brings a sub-assembly up to date does it in its tab when it's open here, not behind its back (Project.h).
    cc::doc::setDefaultMeshDiskCache(meshDiskCache());   // (a design opened to be shown meshes from it as it's first built)
    if (!workspace) cc::doc::setOpenDesigns({[this](const std::filesystem::path& p) { return cc::doc::onMain([&] { return openDesign(p); }, "open designs"); },
                             [this](const std::string& name) {
                                 return cc::doc::onMain([&] { return askSaveUpdated(QString::fromStdString(name)); }, "ask");
                             }});
    updateTitle();
}

MainWindow::~MainWindow()
{
    delete m_spaceMouse; // release input before the viewport and dialogs are destroyed
    m_spaceMouse = nullptr;
    if (this == m_workspaceRoot) {
        m_workspaceClosing = true;
        const auto panes = m_workspacePanes;
        for (const auto& pane : panes) if (pane && pane != this) delete pane;
        cc::doc::setOpenDesigns({});
        delete m_markupStore;
        m_markupStore = nullptr;
    } else {
        std::erase_if(m_workspaceRoot->m_workspacePanes, [this](const auto& p) { return !p || p == this; });
        if (m_workspaceRoot->m_activePane == this) m_workspaceRoot->m_activePane = m_workspaceRoot;
    }
    delete m_recovery; // join its worker while the window and shared caches still exist
    m_recovery = nullptr;
    m_alive->store(false);   // (an Update's worker, done after this, finds no window to tell)
    delete m_jog;
    m_jog = nullptr;
    m_tool.reset();
    m_feature.reset();
    m_sketch.reset();
    // Docked panels clear their viewport insets when destroyed. Sketch tools can
    // leave a panel queued for deleteLater while the application is already
    // quitting, so dispose of every remaining panel before Qt deletes the native
    // rendering container. Deleting only the browser leaves those panels dangling.
    for (auto* panel : m_viewport->findChildren<CanvasPanel*>(Qt::FindDirectChildrenOnly))
        delete panel;
    m_browser = nullptr;
    // Stop results from arriving while the window goes away, then let the documents' workers end.
    for (auto& d : m_shown)
        d->setResultCallback(nullptr);
    m_doc.reset();
    m_shown.clear();
}

// While a script's entry runs (or the main thread waits on long work: setScriptBusy), the user's input but navigation in the 3D
// view is dropped: nothing can start a command, change the design or re-enter the op being waited on. Only the user's
// (ViewWindow::userInput: the platform's, or cc.app.post_input's standing for it): what the script itself sends (cc.app.mouse,
// key, widget input) goes through. Let through: to the view, mouse moves
// with no button but the middle one held (hover; a middle drag), the middle button, the wheel, entering and leaving it, and
// releases (the view keeps one whose press came before, for after the wait: ViewWindow::setNavigationOnly); to
// a modal dialog or popup that came up after the wait began, everything (it's that wait's own); to the browser's tree, what
// looks at it without changing the design (browserLooks: rows selected, expanded and collapsed, scrolled, hovered, the eyes
// shown / hidden: view state, no undo step; not a rename, a delete, its right-click menu, a drag into a folder, a double-click
// that edits, its rows' Update buttons). Not input (paints, timers, resizes, a close: the window refuses that itself), untouched.
class BusyInputFilter : public QObject {
public:
    BusyInputFilter(QWindow* view, QWidget* browser, int* blocked, std::function<bool()> tabsAllowed, QObject* parent)
        : QObject(parent), m_view(view), m_browser(browser), m_blocked(blocked),
          m_modalAtStart(QApplication::activeModalWidget()), m_popupAtStart(QApplication::activePopupWidget()),
          m_tabsAllowed(std::move(tabsAllowed))
    {
    }

protected:
    bool eventFilter(QObject* o, QEvent* e) override
    {
        if (auto* pane = qobject_cast<MainWindow*>(parent()); pane && !pane->ownsInput(o, e)) return false;
        switch (e->type()) {
        case QEvent::MouseButtonPress: case QEvent::MouseButtonRelease: case QEvent::MouseButtonDblClick:
        case QEvent::MouseMove: case QEvent::Wheel: case QEvent::Enter: case QEvent::Leave:
        case QEvent::HoverEnter: case QEvent::HoverLeave: case QEvent::HoverMove:
        case QEvent::KeyPress: case QEvent::KeyRelease: case QEvent::ShortcutOverride: case QEvent::Shortcut:
        case QEvent::InputMethod: case QEvent::ContextMenu: case QEvent::WhatsThis:
        case QEvent::TabletPress: case QEvent::TabletMove: case QEvent::TabletRelease:
        case QEvent::TouchBegin: case QEvent::TouchUpdate: case QEvent::TouchEnd: case QEvent::TouchCancel:
        case QEvent::NativeGesture: case QEvent::Gesture: case QEvent::GestureOverride:
        case QEvent::DragEnter: case QEvent::DragMove: case QEvent::DragLeave: case QEvent::Drop:
        case QEvent::NonClientAreaMouseButtonPress: case QEvent::NonClientAreaMouseButtonRelease:
        case QEvent::NonClientAreaMouseButtonDblClick:
            break;
        default:
            return false;
        }
        if (!cc::render::ViewWindow::userInput(e) || ownDialog(o) || browserLooks(o, e) || stopButton(o, e) || markupInput(o, e) || documentNavigation(o, e))
            return false;
        if (o == m_view.data() || qobject_cast<cc::render::ViewWindow*>(o) || o->objectName().startsWith("viewpane:")) {
            switch (e->type()) {
            case QEvent::Enter: case QEvent::Leave: case QEvent::Wheel:
                return false;
            case QEvent::MouseMove:
                if (!(static_cast<QMouseEvent*>(e)->buttons() & ~Qt::MouseButtons(Qt::MiddleButton)))
                    return false;
                break;
            case QEvent::MouseButtonRelease:
                return false;   // (the view keeps a release whose press came before, for after: setNavigationOnly)
            case QEvent::MouseButtonPress: case QEvent::MouseButtonDblClick:
                if (static_cast<QMouseEvent*>(e)->button() == Qt::MiddleButton)
                    return false;
                break;
            default:
                break;
            }
        }
        // (Moves over the rest of the window aren't counted: they're not something the user asked for.)
        if (e->type() != QEvent::MouseMove && e->type() != QEvent::Enter && e->type() != QEvent::Leave &&
            e->type() != QEvent::HoverMove && e->type() != QEvent::HoverEnter && e->type() != QEvent::HoverLeave &&
            e->type() != QEvent::ShortcutOverride)
            ++*m_blocked;
        return true;
    }

private:
    static bool markupInput(QObject* object, QEvent* event) {
        QWidget* w = qobject_cast<QWidget*>(object);
        if (object->isWindowType()) {
            if (event->isSinglePointEvent()) {
                const auto at = static_cast<QSinglePointEvent*>(event)->globalPosition().toPoint();
                for (auto* top : QApplication::topLevelWidgets()) if (top->windowHandle() == object) {
                    w = top->childAt(top->mapFromGlobal(at)); if (!w) w = top; break;
                }
            } else w = QApplication::focusWidget();
        }
        for (; w; w = w->parentWidget())
            if (w->objectName() == "app:markup" || w->objectName() == "markup:dialog") return true;
        return false;
    }
    bool documentNavigation(QObject* o, QEvent* e) const
    {
        if (!m_tabsAllowed())
            return false;
        if (e->type() == QEvent::KeyPress || e->type() == QEvent::KeyRelease || e->type() == QEvent::ShortcutOverride) {
            const int key = static_cast<QKeyEvent*>(e)->key();
            if (key == Qt::Key_Escape || key == Qt::Key_Tab || key == Qt::Key_Backtab || key == Qt::Key_Up || key == Qt::Key_Down ||
                key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_PageUp || key == Qt::Key_PageDown || key == Qt::Key_Home || key == Qt::Key_End)
                for (auto* w = QApplication::focusWidget(); w; w = w->parentWidget())
                    if (w->objectName() == QLatin1String("assemblyOverview")) return true;
            return false;
        }
        // Tab menus and close buttons enforce their own reservation guards. Double-click rename stays blocked.
        switch (e->type()) {
        case QEvent::MouseButtonPress: case QEvent::MouseButtonRelease: case QEvent::MouseMove: case QEvent::Wheel:
        case QEvent::Enter: case QEvent::Leave: case QEvent::HoverEnter: case QEvent::HoverLeave: case QEvent::HoverMove:
        case QEvent::ContextMenu:
            break;
        default:
            return false;
        }
        QWidget* w = o->isWidgetType() ? static_cast<QWidget*>(o) :
            e->isSinglePointEvent() ? QApplication::widgetAt(static_cast<QSinglePointEvent*>(e)->globalPosition().toPoint()) : nullptr;
        // Platform context menus arrive at the top-level QWindow first. They carry a global position but aren't
        // QSinglePointEvents, so the mouse-event lookup above cannot identify the tab under a native right-click.
        if (!w && e->type() == QEvent::ContextMenu)
            w = QApplication::widgetAt(static_cast<QContextMenuEvent*>(e)->globalPos());
        // Resolve within the receiving native window as well. widgetAt can miss the right side of a window
        // extending beyond the primary screen (including a headless desktop or a second monitor).
        if (o->isWindowType() && (e->isSinglePointEvent() || e->type() == QEvent::ContextMenu)) {
            const QPoint global = e->isSinglePointEvent() ? static_cast<QSinglePointEvent*>(e)->globalPosition().toPoint()
                                                        : static_cast<QContextMenuEvent*>(e)->globalPos();
            for (auto* top : QApplication::topLevelWidgets())
                if (top->windowHandle() == o) {
                    w = top->childAt(top->mapFromGlobal(global));
                    break;
                }
        }
        for (; w; w = w->parentWidget())
            if (w->objectName() == QLatin1String("docTabs") || w->objectName() == QLatin1String("doc:new") ||
                w->objectName() == QLatin1String("app:file") || w->objectName() == QLatin1String("app:update") ||
                w->objectName() == QLatin1String("updater:dialog") || w->objectName() == QLatin1String("recovery:dialog") ||
                w->objectName() == QLatin1String("assemblyOverview"))
                return true;
        return false;
    }
    // Input for the browser's tree that only looks: let through. (Real input reaches the window first, then the widget: at the
    // window it's the tree's when the pointer is over it, or, a key, when the tree has the focus.)
    bool browserLooks(QObject* o, QEvent* e) const
    {
        if (!m_browser)
            return false;
        QWidget* w = nullptr;
        const bool key = e->type() == QEvent::KeyPress || e->type() == QEvent::KeyRelease || e->type() == QEvent::ShortcutOverride;
        if (o->isWidgetType()) {
            w = static_cast<QWidget*>(o);
        } else if (o->isWindowType() && o != m_view.data()) {
            if (key)
                w = QApplication::focusWidget();
            else if (e->isSinglePointEvent())
                w = QApplication::widgetAt(static_cast<QSinglePointEvent*>(e)->globalPosition().toPoint());
            else if (e->type() == QEvent::Enter || e->type() == QEvent::Leave)
                return true;   // (entering the window: harmless)
        }
        if (!w || (w != m_browser && !m_browser->isAncestorOf(w)) || qobject_cast<QAbstractButton*>(w))
            return false;   // (not the tree; a row's Update button changes the design)
        switch (e->type()) {
        case QEvent::MouseButtonPress: case QEvent::MouseButtonRelease: case QEvent::Wheel:
        case QEvent::Enter: case QEvent::Leave: case QEvent::HoverEnter: case QEvent::HoverLeave: case QEvent::HoverMove:
            return true;   // (a row selected, an eye clicked, an arrow expanding it, scrolled, hovered)
        case QEvent::MouseMove:
            return !(static_cast<QMouseEvent*>(e)->buttons() & Qt::LeftButton);   // (not a drag into a folder)
        case QEvent::KeyPress: case QEvent::KeyRelease: case QEvent::ShortcutOverride:
            switch (static_cast<QKeyEvent*>(e)->key()) {   // moving through the rows, expanding and collapsing them
            case Qt::Key_Up: case Qt::Key_Down: case Qt::Key_Left: case Qt::Key_Right: case Qt::Key_Home: case Qt::Key_End:
            case Qt::Key_PageUp: case Qt::Key_PageDown: case Qt::Key_Plus: case Qt::Key_Minus: case Qt::Key_Asterisk:
                return true;
            default:
                return false;   // (F2 renames, Delete deletes, a letter is a command)
            }
        default:
            return false;   // a double-click (edits a sketch), the right-click menu, a drop
        }
    }
    // The progress board's Stop: the one thing that must answer while an entry waits on a rebuild (it stops the step the
    // rebuild is on; the entry gets the rebuild with that feature left out). Its clicks and hovers, not keys.
    static bool stopButton(QObject* o, QEvent* e)
    {
        if (!e->isSinglePointEvent() && e->type() != QEvent::Enter && e->type() != QEvent::Leave &&
            e->type() != QEvent::HoverEnter && e->type() != QEvent::HoverLeave)
            return false;
        if (e->type() == QEvent::ContextMenu)
            return false;
        QWidget* w = nullptr;
        if (o->isWidgetType())
            w = static_cast<QWidget*>(o);
        else if (o->isWindowType() && e->isSinglePointEvent())
            w = QApplication::widgetAt(static_cast<QSinglePointEvent*>(e)->globalPosition().toPoint());
        if (!w)
            return false;
        if (qobject_cast<QAbstractButton*>(w) && w->objectName().startsWith(QStringLiteral("progress:stop_")))
            return true;
        // (Pressed, it turns to a disabled "Stopping...": the release then goes to its card behind it, which does nothing.)
        if (e->type() != QEvent::MouseButtonRelease && e->type() != QEvent::MouseMove)
            return false;
        for (; w; w = w->parentWidget())
            if (w->objectName().startsWith(QStringLiteral("progress:task_")))
                return true;
        return false;
    }
    bool ownDialog(QObject* o) const
    {
        const auto belongs = [&](QWidget* top) {
            if (!top)
                return false;
            if (o->isWidgetType())
                return static_cast<QWidget*>(o)->window() == top;
            return o->isWindowType() && top->windowHandle() == static_cast<QWindow*>(o);
        };
        QWidget* modal = QApplication::activeModalWidget();
        QWidget* popup = QApplication::activePopupWidget();
        return (modal && modal != m_modalAtStart && belongs(modal)) || (popup && popup != m_popupAtStart && belongs(popup));
    }
    QPointer<QWindow> m_view;
    QPointer<QWidget> m_browser;   // the browser's tree
    int* m_blocked;
    QPointer<QWidget> m_modalAtStart, m_popupAtStart;
    std::function<bool()> m_tabsAllowed;
};

namespace {

// Over the ribbon while an agent's entry runs: its tools don't answer the user then (BusyInputFilter), and this says so,
// plainly, and what does work meanwhile. Clicks go through it (the filter decides; a script's own clicks are let through).
class BusyVeil : public QWidget {
public:
    explicit BusyVeil(QWidget* over) : QWidget(over)
    {
        setObjectName(QStringLiteral("busy:veil"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        over->installEventFilter(this);
        setGeometry(over->rect());
    }
    QString text() const
    {
        if (!property("agentText").toString().isEmpty()) return property("agentText").toString();
        return QCoreApplication::translate("MainWindow", "An agent is working: modelling tools are paused till its step is done. "
                                                         "Look around, browse and show or hide meanwhile.");
    }

protected:
    bool eventFilter(QObject* o, QEvent* e) override
    {
        if (o == parent() && e->type() == QEvent::Resize)
            setGeometry(static_cast<QWidget*>(o)->rect());
        return false;
    }
    void paintEvent(QPaintEvent*) override
    {
        const auto& pal = theme::pal();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QColor wash = pal.toolbar;
        wash.setAlpha(185);
        p.fillRect(rect(), wash);
        QFont f = font();
        f.setPixelSize(12);
        p.setFont(f);
        const QString t = text();
        const int tw = QFontMetrics(f).horizontalAdvance(t);
        const int h = 30, lock = 14, pad = 14;
        const QRectF pill(width() / 2.0 - (tw + lock + 3 * pad) / 2.0, height() / 2.0 - h / 2.0, tw + lock + 3 * pad, h);
        p.setPen(QPen(pal.cardBorder, 1));
        p.setBrush(pal.card);
        p.drawRoundedRect(pill, h / 2.0, h / 2.0);
        // A padlock: its shackle, its body.
        const QPointF c(pill.left() + pad + lock / 2.0, pill.center().y());
        p.setPen(QPen(pal.textDim, 1.6));
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(c.x() - 4, c.y() - 7.5, 8, 9), 0, 180 * 16);
        p.drawLine(QPointF(c.x() - 4, c.y() - 3), QPointF(c.x() - 4, c.y() - 1));
        p.drawLine(QPointF(c.x() + 4, c.y() - 3), QPointF(c.x() + 4, c.y() - 1));
        p.setPen(Qt::NoPen);
        p.setBrush(pal.textDim);
        p.drawRoundedRect(QRectF(c.x() - 6, c.y() - 1, 12, 8.5), 1.5, 1.5);
        p.setPen(pal.text);
        p.drawText(QRectF(c.x() + lock / 2.0 + pad / 2.0, pill.top(), tw + pad, h), Qt::AlignVCenter | Qt::AlignLeft, t);
    }
};

} // namespace

void MainWindow::setScriptEntry(bool on)
{
    if (on == m_scriptEntry)
        return;
    m_scriptEntry = on;
    m_scriptDocuments.clear();
    m_scriptDocument.reset();
    m_scriptInitialDocument = on ? activePane()->m_doc : nullptr;
    if (this == m_workspaceRoot)
        for (const auto& pane : m_workspacePanes) if (pane && pane != this) pane->setScriptEntry(on);
    m_entryMature = false;
    const int serial = ++m_entrySerial;
    applyBusy();
    updateTabs();
    if (!on)
        return;
    QTimer::singleShot(400, this, [this, serial] {   // (a moment's entry doesn't flash it)
        if (!m_scriptEntry || serial != m_entrySerial)
            return;
        m_entryMature = true;
        updateBusyVeil();
    });
}

bool MainWindow::scriptProtects(const cc::doc::Document* doc) const
{
    if (this != m_workspaceRoot) return m_workspaceRoot->scriptProtects(doc);
    return doc && (!cc::doc::agentReservation(*doc).is_null() ||
                  std::any_of(m_scriptDocuments.begin(), m_scriptDocuments.end(),
                              [doc](const auto& d) { return d.get() == doc || (!doc->path().empty() && d->path() == doc->path()); }));
}

void MainWindow::protectScriptDocument(std::shared_ptr<cc::doc::Document> doc)
{
    if (this != m_workspaceRoot) { m_workspaceRoot->protectScriptDocument(doc); return; }
    if (!m_scriptEntry || !doc)
        return;
    const auto owner = cc::doc::runningAgent();
    const auto held = cc::doc::agentReservation(*doc);
    const bool inEntry = std::find(m_scriptDocuments.begin(), m_scriptDocuments.end(), doc) != m_scriptDocuments.end();
    // Do not enter a transaction under a user's unfinished tool in another file.
    auto* pane = documentPane(doc.get());
    if (held.is_null() && pane && doc == pane->m_doc && !pane->m_scriptViewDepth &&
        ((!owner.empty() && held.is_null()) || (!inEntry && m_scriptDocument && doc != m_scriptDocument)) &&
        (pane->m_sketch || pane->m_feature || pane->m_tool || pane->m_drawing->isVisible()))
        throw std::runtime_error("This document has an active user tool; finish it before the agent edits this file");
    // Always check the owner, even if an earlier client in this script-thread pump touched the same document.
    cc::doc::reserveAgentDocument(*doc, {}, owner);
    if (inEntry) return;
    m_scriptDocuments.push_back(doc);
    if (!m_scriptDocument)
        m_scriptDocument = std::move(doc);
    for (const auto& editor : m_workspacePanes) if (editor) { editor->applyBusy(); editor->updateTabs(); }
}

std::shared_ptr<cc::doc::Document> MainWindow::scriptDocument()
{
    if (this != m_workspaceRoot) return m_workspaceRoot->scriptDocument();
    if (!m_scriptEntry)
        return activePane()->m_doc;
    if (m_scriptDocument && !documentPane(m_scriptDocument.get()))
        throw std::runtime_error("The agent's target document was closed. Choose an open document with cc.app.design(name)");
    if (!m_scriptDocument)
        m_scriptDocument = m_scriptInitialDocument;
    protectScriptDocument(m_scriptDocument);
    return m_scriptDocument;
}

std::shared_ptr<cc::doc::Document> MainWindow::scriptDocumentContext(std::shared_ptr<cc::doc::Document> doc, bool bind)
{
    if (this != m_workspaceRoot) return m_workspaceRoot->scriptDocumentContext(doc, bind);
    if (bind) {
        // One bridge pump can execute several clients. Their persistent leases protect earlier entries;
        // the per-entry list must never make the next client look as though it already owns a document.
        if (!cc::doc::runningAgent().empty()) m_scriptDocuments.clear();
        m_scriptDocument = std::move(doc);
        m_scriptInitialDocument = activePane()->m_doc;
    }
    return m_scriptDocument;
}

void MainWindow::showScriptDocument(std::shared_ptr<cc::doc::Document> doc)
{
    auto* root = m_workspaceRoot;
    if (this == root && scriptWindow() != this) { scriptWindow()->showScriptDocument(doc); return; }
    if (auto* ownerPane = documentPane(doc.get()); ownerPane && ownerPane != this) {
        protectScriptDocument(doc);
        root->m_scriptDocument = doc;
        return;
    }
    const auto visibleLease = m_doc ? cc::doc::agentReservation(*m_doc) : nlohmann::json(nullptr);
    const auto owner = cc::doc::runningAgent();
    const bool foreground = !m_scriptEntry ||
        (m_doc == (root->m_scriptDocument ? root->m_scriptDocument : root->m_scriptInitialDocument) &&
         (owner.empty() || visibleLease.is_null() || visibleLease["owner"] == owner) &&
         (owner.empty() || !visibleLease.is_null() || !(m_sketch || m_feature || m_tool || m_drawing->isVisible())));
    protectScriptDocument(doc);
    root->m_scriptDocument = doc;
    if (foreground) {
        setDocument(std::move(doc));
    } else {
        registerDocument(doc);
        updateTabs();
    }
}

void MainWindow::withScriptView(const std::function<void()>& call)
{
    if (this != m_workspaceRoot) { m_workspaceRoot->withScriptView(call); return; }
    const auto target = scriptDocument();
    QPointer<MainWindow> pane = scriptWindow();
    if (target != pane->m_doc)
        throw std::runtime_error("The agent's document is in the background. Use its Design API; view commands require its tab to be active");
    const auto previous = m_scriptPane;
    m_scriptPane = pane;
    ++pane->m_scriptViewDepth;
    try {
        call();
    } catch (...) {
        if (pane) --pane->m_scriptViewDepth;
        m_scriptPane = previous;
        throw;
    }
    // A tab move can remove its empty source editor. A hook may flush deferred deletes
    // before returning, so the original editor is not guaranteed to survive this call.
    if (pane) --pane->m_scriptViewDepth;
    m_scriptPane = previous;
}

void MainWindow::updateBusyVeil()
{
    const auto held = m_doc ? cc::doc::agentReservation(*m_doc) : nlohmann::json(nullptr);
    if ((m_entryMature || !held.is_null()) && scriptProtects(m_doc.get()) && m_ribbon) {
        if (!m_busyVeil)
            m_busyVeil = new BusyVeil(m_ribbon);
        m_busyVeil->setProperty("agentText", held.is_null() ? QString() :
            tr("Reserved by %1. Other tabs remain editable.%2").arg(QString::fromStdString(held["agent"].get<std::string>()),
               held["running"].get<bool>() ? QString() : tr(" Right-click this tab to release.")));
        m_busyVeil->update();
        m_busyVeil->setGeometry(m_ribbon->rect());
        m_busyVeil->raise();
        m_busyVeil->show();
    } else if (m_busyVeil) {
        m_busyVeil->hide();
    }
}

void MainWindow::setScriptBusy(bool on)
{
    if (this == m_workspaceRoot)
        for (const auto& pane : m_workspacePanes) if (pane && pane != this) pane->setScriptBusy(on);
    m_busyRequested = on;
    applyBusy();
}

// Busy is a script's (setScriptBusy) or an Update's (startUpdate): either keeps the user's input to navigation and the browser.
void MainWindow::applyBusy()
{
    const bool on = m_busyRequested || m_updating || scriptProtects(m_doc.get());
    updateBusyVeil();
    if (on == m_scriptBusy)
        return;
    m_scriptBusy = on;
    m_scriptBusyWaits += on;
    m_viewport->view()->setNavigationOnly(on);
    if (on) {
        m_busyFilter = new BusyInputFilter(m_viewport->view(), m_browser ? m_browser->findChild<QWidget*>(QStringLiteral("browser:tree")) : nullptr,
                                           &m_busyBlocked, [this] { return !m_busyRequested && !m_updating && !m_scriptViewDepth; }, this);
        qApp->installEventFilter(m_busyFilter);
    } else if (m_busyFilter) {
        qApp->removeEventFilter(m_busyFilter);
        m_busyFilter->deleteLater();
        m_busyFilter = nullptr;
    }
}

void MainWindow::closeEvent(QCloseEvent* e)
{
    if (this != m_workspaceRoot) {
        // QApplication may send Quit's close events to detached windows before the main one.
        // Preserve the complete layout before any secondary window can return its tabs.
        if (m_workspaceRoot->m_workspaceClosing) { e->accept(); return; }
        if (m_workspaceRoot->m_closeWhileBusy) {
            if (m_workspaceRoot->close()) e->accept(); else e->ignore();
            return;
        }
        if (returnPaneDocuments()) e->accept(); else e->ignore();
        return;
    }
    if (m_recovery && m_recovery->busy()) {
        e->ignore();
        showStatus(tr("Recovery is still working. Close again when it finishes."), 5000);
        return;
    }
    const bool workspaceBusy = std::any_of(m_workspacePanes.begin(), m_workspacePanes.end(), [](const auto& pane) {
        return pane && (pane->m_busyRequested || pane->m_updating || pane->m_scriptEntry);
    });
    if (workspaceBusy && !m_closeWhileBusy) {
        e->ignore();
        showStatus(m_scriptEntry ? QStringLiteral("Busy: a script is running (Inspect > Agent Activity). Close again when it's done.")
                   : m_updating  ? QStringLiteral("Busy: an Update is running (see the progress board). Close again when it's done.")
                                 : QStringLiteral("Busy: a script's change is being built (see the progress board). Close again when it's done."),
                   8000);
        return;
    }
    // Only these saved tabs reopen; unsaved work remains in the Recovery Manager until the user resolves it.
    persistSession();
    for (auto& d : documents()) {
        d->setResultCallback(nullptr);
        if (!d->modified())
            d->close();
        else
            d->keepForNextStart();   // (comes back as it is: nothing replayed or built next start)
    }
    m_workspaceClosing = true;
    for (const auto& pane : m_workspacePanes) if (pane && pane != this) pane->hide();
    e->accept();
}

// ---- Commands -------------------------------------------------------------------------------

// ---- Application bar ------------------------------------------------------------------------

QWidget* MainWindow::buildAppBar()
{
    auto* bar = new QWidget(this);
    bar->setObjectName("appBar");
    bar->setAttribute(Qt::WA_StyledBackground);
    bar->setFixedHeight(36);
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(6, 3, 8, 0);
    h->setSpacing(2);
    auto button = [&](const QString& icon, const QString& tip, QMenu* menu = nullptr) {
        auto* b = new QToolButton(bar);
        b->setIcon(theme::icon(icon));
        b->setIconSize(QSize(20, 20));
        b->setFixedSize(30, 28);
        b->setToolTip(tip);
        b->setAutoRaise(true);
        if (menu) {
            b->setMenu(menu);
            b->setPopupMode(QToolButton::InstantPopup);
        }
        h->addWidget(b);
        return b;
    };
    QToolButton* dataButton = button("data", tr("Show Data Panel"));
    dataButton->setDefaultAction(commandId("show_data_panel", tr("Show Data Panel"), "data", [this] { toggleDataPanel(); }));

    auto* file = new QMenu(this);
    file->setObjectName("file:menu");
    // A reserved document still lets the user open/create another file. Keep these shared commands in a
    // separate menu: exposing the full File menu would also enable saves/imports against the agent's document.
    auto* navigationFile = new QMenu(this);
    navigationFile->setObjectName("file:navigation_menu");
    QAction* newPart = commandId("new_part", tr("New Part"), "plus", [this] { newDocument("part"); }, QKeySequence::New,
                               tr("A part (.ccd): models anything, assemblies too"));
    newPart->setObjectName("new_design");   // (its id from before parts and assemblies)
    file->addAction(newPart);
    navigationFile->addAction(newPart);
    QAction* newAssembly = commandId("new_assembly", tr("New Assembly"), "document-assembly", [this] { newDocument("assembly"); }, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N),
                                   tr("An assembly (.cca): only assembles: inserts designs, joins and moves them"));
    file->addAction(newAssembly);
    navigationFile->addAction(newAssembly);
    QAction* open = commandId("open_", tr("Open..."), "file", [this] { openDocument(); }, QKeySequence::Open);
    file->addAction(open);
    navigationFile->addAction(open);
    auto* recent = new QMenu(tr("Open Recent"), this);
    recent->setIcon(theme::icon("file"));
    recent->setObjectName("file:recent_menu");
    recent->setProperty("keybindTransient", true); // File rows expire when history changes; bind the Open Recent command.
    recent->setToolTipsVisible(true);
    file->addMenu(recent);
    navigationFile->addMenu(recent);
    connect(recent, &QMenu::aboutToShow, this, [this, recent] {
        persistSession(); // Notice files saved through Python too, without claiming any document.
        recent->clear();
        const QStringList paths = QSettings().value(recentFilesKey).toStringList();
        if (paths.isEmpty()) {
            recent->addAction(tr("No recent files"))->setEnabled(false);
            return;
        }
        for (const QString& path : paths) {
            const QFileInfo info(path);
            const QString label = info.fileName() + QStringLiteral(" \u2014 ") + QDir::toNativeSeparators(info.absolutePath());
            const QString text = recent->fontMetrics().elidedText(label, Qt::ElideMiddle, 640);
            auto* action = recent->addAction(theme::icon(info.suffix().compare("cca", Qt::CaseInsensitive) == 0 ?
                                                       "document-assembly" : "document"), QString(text).replace('&', "&&"));
            action->setToolTip(QDir::toNativeSeparators(path));
            connect(action, &QAction::triggered, this, [this, path] { openPath(path); });
        }
        recent->addSeparator();
        recent->addAction(tr("Clear Recent Files"), this, [] { QSettings().setValue(recentFilesKey, QStringList()); });
    });
    // A standalone command keeps the submenu available in Preferences' shortcut manager and command search.
    commandId("open_recent", tr("Open Recent"), "file", [this, recent] {
        if (auto* button = findChild<QToolButton*>("app:file"))
            recent->popup(button->mapToGlobal(QPoint(0, button->height())));
    });
    file->addAction(commandId("close_design", tr("Close Design"), "close", [this] { closeDocument(m_doc); }, QKeySequence(Qt::CTRL | Qt::Key_W)));
    const auto stepTab = [this](int by) {
        const int n = int(m_shown.size());
        const auto at = std::find(m_shown.begin(), m_shown.end(), m_doc);
        if (n > 1 && at != m_shown.end())
            setDocument(m_shown[size_t((int(at - m_shown.begin()) + by + n) % n)]);
    };
    navigationFile->addSeparator();
    for (auto* action : {
             commandId("next_design", tr("Next Design"), "document", [stepTab] { stepTab(1); }, QKeySequence(Qt::CTRL | Qt::Key_Tab)),
             commandId("previous_design", tr("Previous Design"), "document", [stepTab] { stepTab(-1); }, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab))}) {
        file->addAction(action);
        navigationFile->addAction(action);
    }
    navigationFile->addSeparator();
    navigationFile->addAction(tr("Current document is reserved by an agent"))->setEnabled(false);
    auto* assemblyAgents = commandId("assembly_agents", tr("Assembly Agents..."), "scripts", [this] {
        showAssemblyOverview(this, [this](const std::string& path) { openPath(QString::fromStdString(path)); }, [this] {
            startTool<ReferenceTool>([this](const std::string& f) { openReference(f); }, [this](const cc::doc::Json& r) { reportReferenceUpdate(r); });
        });
    });
    file->addAction(assemblyAgents);
    navigationFile->addAction(assemblyAgents);
    file->addSeparator();
    QAction* saveAction = commandId("save", tr("Save"), "save", [this] { saveDocument(false); }, QKeySequence::Save);
    file->addAction(saveAction);
    file->addAction(commandId("save_as_", tr("Save As..."), "save", [this] { saveDocument(true); }, QKeySequence::SaveAs));
    file->addAction(commandId("change_review", tr("Change Review..."), "history", [this] { showChangeReview(this); }));
    file->addAction(commandId("design_checks", tr("Design Checks..."), "check", [this] { showDesignChecks(this); }));
    file->addAction(commandId("repair_guide", tr("Repair Guide..."), "repair", [this] {
        showRepairGuide(this, [this](const std::string& id) { editFeature(id); });
    }));
    const auto saveCopy = [this](bool gitProject) {
        if (!m_doc) return;
        const QString folder = askFile(true, gitProject ? tr("New folder for Git project") : tr("New folder for portable copy"), {},
                                       QString::fromStdString(m_doc->definition()->name) + (gitProject ? " project" : " portable"));
        if (folder.isEmpty()) return;
        const auto definition = cc::doc::portableSnapshot(*m_doc); const auto path = m_doc->path();
        QPointer<MainWindow> self(this);
        showStatus(tr("Copying design and dependencies…"), 0);
        QThreadPool::globalInstance()->start([self, definition, path, folder, gitProject] {
            QString message;
            try {
                const auto result = cc::doc::portableCopy(*definition, path, folder.toStdString(), gitProject);
                message = (gitProject ? tr("Git project copy saved. Open %1 to work in the copy (%2 designs).")
                                      : tr("Portable copy saved: %1 (%2 files)"))
                              .arg(QString::fromStdString(result["entry"].get<std::string>())).arg(result["files"].get<int>());
            } catch (const std::exception& e) { message = QString::fromUtf8(e.what()); }
            QMetaObject::invokeMethod(qApp, [self, message] { if (self) self->showStatus(message, 12000); }, Qt::QueuedConnection);
        });
    };
    file->addAction(commandId("save_portable_copy", tr("Save Portable Copy"), "save", [saveCopy] { saveCopy(false); }, {},
                              tr("Copy this design and all linked designs into a new portable folder")));
    file->addAction(commandId("save_git_project", tr("Save Git Project Copy..."), "save", [saveCopy] { saveCopy(true); }, {},
                              tr("Copy this design and its saved dependencies into a new folder ready for git init")));
    auto* gitPanel = commandId("git_project", tr("Git Project..."), "git-branch", [this, saveCopy] {
        showGitPanel(this, {
            [this](const QString& path) { openPath(path); },
            [this](const QString& title, const QString& question) { return confirm(title, question); },
            [this](const QString& title, const QString& label, QString& answer) { return askText(title, label, answer); },
            [saveCopy] { saveCopy(true); }
        });
    }, {}, tr("Review changes, compare revisions, commit and sync this Git project"));
    file->addAction(gitPanel);
    file->addSeparator();
    file->addAction(commandId("import_", tr("Import..."), "insert", [this] { importFile(); }));
    file->addAction(commandId("export_", tr("Export..."), "insert", [this] {
        exportDesign(tr("Export"), tr("STEP (*.step);;IGES (*.iges);;BREP (*.brep);;STL (*.stl);;OBJ (*.obj);;3MF (*.3mf)"), {});
    }));
    file->addAction(commandId("3d_print", tr("3D Print"), "print3d", [this] { exportDesign(tr("3D Print"), tr("3MF (*.3mf);;STL (*.stl);;OBJ (*.obj)"), {}); }));
    file->addAction(commandId("capture_image_", tr("Capture Image..."), "views", [this] { captureImage(); }));
    file->addSeparator();
    QMenu* prefs = file->addMenu(theme::icon("gear"), tr("Preferences"));
    prefs->addAction(commandId("preferences_", tr("Preferences..."), "gear", [this] { showPreferences(); }, QKeySequence(Qt::CTRL | Qt::Key_Comma)));
    prefs->addAction(commandId("theme_", tr("Theme..."), "appearance", [this] { showPreferences(QStringLiteral("theme")); }));
    prefs->addMenu(buildThemeMenu());
    QAction* keys = commandId("keyboard_shortcuts_", tr("Keyboard Shortcuts..."), "gear", [this] { showShortcuts(); });
    prefs->addAction(keys);
    file->addSeparator();
    file->addAction(commandId("exit", tr("Exit"), "close", [this] { close(); }, QKeySequence::Quit));
    auto* fileButton = button("file", tr("File"));
    fileButton->setObjectName("app:file");
    connect(fileButton, &QToolButton::clicked, this, [this, fileButton, file, navigationFile] {
        auto* menu = m_scriptBusy && !m_scriptViewDepth ? navigationFile : file;
        menu->popup(fileButton->mapToGlobal(QPoint(0, fileButton->height())));
    });
    button("save", tr("Save (Ctrl+S)"))->setDefaultAction(saveAction);
    auto* undo = commandId("undo", tr("Undo"), "undo", [this] {
        if (m_doc && m_doc->canUndo()) {
            const QString label = QString::fromStdString(m_doc->undoLabel());
            m_doc->undo();
            // The sketch being edited was just made: undoing that takes it away, and sketch mode.
            if (m_sketch && !m_doc->definition()->indexOf(m_sketch->featureId()))
                finishSketch();
            showStatus(tr("Undo %1").arg(label));
        }
    }, QKeySequence::Undo);
    auto* redo = commandId("redo", tr("Redo"), "redo", [this] {
        if (m_doc && m_doc->canRedo()) {
            const QString label = QString::fromStdString(m_doc->redoLabel());
            m_doc->redo();
            showStatus(tr("Redo %1").arg(label));
        }
    }, QKeySequence(Qt::CTRL | Qt::Key_Y));
    {   // Ctrl+Y and the platform's Redo (Ctrl+Shift+Z elsewhere), once each.
        QList<QKeySequence> keys{QKeySequence(Qt::CTRL | Qt::Key_Y)};
        for (const QKeySequence& k : QKeySequence::keyBindings(QKeySequence::Redo))
            if (!keys.contains(k))
                keys.push_back(k);
        if (!keys.contains(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)))
            keys.push_back(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z));
        redo->setShortcuts(keys);
        QStringList defaults;
        for (const auto& k : keys) defaults << k.toString(QKeySequence::PortableText);
        redo->setProperty("defaultShortcuts", defaults);
    }
    // The timeline's marker a feature back / on (its Step Back / Step Forward buttons), on keys
    // (Ctrl+Left / Ctrl+Right; Preferences > Keyboard Shortcuts changes them). A text field with
    // the focus keeps them (word by word).
    // From the document as it is now, not the strip (which redraws after the next regeneration).
    const auto stepTimeline = [this](int delta) {
        if (!m_doc || !m_timeline || !m_timeline->isVisible())
            return;
        // (Through the features the active configuration builds: a branch's, or the main timeline's.)
        const auto def = m_doc->definition();
        const std::vector<char> in = def->branchMask();
        std::vector<int> built;
        for (size_t i = 0; i < def->features.size(); ++i)
            if (in[i])
                built.push_back(int(i));
        const int n = int(built.size());
        int at = 0;   // how many of them are before the marker
        for (const int i : built)
            at += i < def->activeCount() ? 1 : 0;
        const int to = at + delta;
        if (n == 0 || to < 1 || at == (delta < 0 ? 1 : n))
            return;   // already at that end
        op("timeline.rollback", to >= n ? cc::doc::Json{{"to", nullptr}}
                                        : cc::doc::Json{{"to", def->features[size_t(built[size_t(to - 1)])]->id}});
    };
    commandId("step_back", tr("Step Back"), "tl-prev", [stepTimeline] { stepTimeline(-1); }, QKeySequence(Qt::CTRL | Qt::Key_Left),
            tr("The timeline's marker back a feature"));
    commandId("step_forward", tr("Step Forward"), "tl-next", [stepTimeline] { stepTimeline(1); }, QKeySequence(Qt::CTRL | Qt::Key_Right),
            tr("The timeline's marker on a feature"));
    button("undo", tr("Undo (Ctrl+Z)"))->setDefaultAction(undo);
    button("redo", tr("Redo (Ctrl+Y)"))->setDefaultAction(redo);
    h->addSpacing(18);

    // A tab a design, and a new one.
    m_docTabs = new AgentTabBar(bar);
    static_cast<AgentTabBar*>(m_docTabs)->setDocumentDrag([this](const QString& id, const QPoint& at, int phase) { tabDrag(id, at, phase); });
    m_docTabs->setObjectName("docTabs");
    m_docTabs->setExpanding(false);
    m_docTabs->setDrawBase(false);
    m_docTabs->setMovable(true);
    m_docTabs->setElideMode(Qt::ElideRight);
    m_docTabs->setUsesScrollButtons(true);
    m_docTabs->setIconSize(QSize(16, 16));
    m_docTabs->setFocusPolicy(Qt::NoFocus);
    m_docTabs->setContextMenuPolicy(Qt::CustomContextMenu);
    m_docTabs->setFixedHeight(33);
    connect(m_docTabs, &QTabBar::currentChanged, this, [this](int i) {
        if (!m_tabsUpdating && i >= 0 && size_t(i) < m_shown.size())
            setDocument(m_shown[size_t(i)]);
    });
    connect(m_docTabs, &QTabBar::tabMoved, this, [this](int from, int to) {
        if (m_tabsUpdating || from < 0 || to < 0 || size_t(from) >= m_shown.size() || size_t(to) >= m_shown.size())
            return;
        auto doc = m_shown[size_t(from)];
        m_shown.erase(m_shown.begin() + from);
        m_shown.insert(m_shown.begin() + to, std::move(doc));
        updateTabs();
        persistSession();
    });
    connect(m_docTabs, &QTabBar::tabBarDoubleClicked, this, [this](int i) {
        if (i >= 0 && size_t(i) < m_shown.size()) {
            if (scriptProtects(m_shown[size_t(i)].get()) && !m_scriptViewDepth)
                return;
            setDocument(m_shown[size_t(i)]);
            renameCurrentDocument();
        }
    });
    connect(m_docTabs, &QWidget::customContextMenuRequested, this, [this](const QPoint& at) { showDocTabMenu(at); });
    h->addWidget(m_docTabs, 0, Qt::AlignBottom);
    for (const auto& item : std::vector<std::tuple<const char*, QString, QString>>{
             {"split_right", tr("Split Right"), "right"}, {"split_below", tr("Split Below"), "bottom"},
             {"move_to_new_window", tr("Move to New Window"), "window"}, {"move_to_main_window", tr("Move to Main Window"), "main"}})
        commandId(std::get<0>(item), std::get<1>(item), "document", [this, mode = std::get<2>(item)] {
            if (m_doc) moveDocument(m_doc, mode);
        });
    auto* plus = button("plus", tr("New Part (Ctrl+N); its arrow: New Assembly"));
    plus->setObjectName("doc:new");
    connect(plus, &QToolButton::clicked, this, [this] { newDocument("part"); });
    plus->setFixedSize(42, 28);   // room for its arrow beside the +
    plus->setProperty("split", true);
    {
        auto* kinds = new QMenu(plus);
        kinds->setObjectName("doc:new_menu");
        for (QAction* a : findChildren<QAction*>())
            if (a->objectName() == "new_design" || a->objectName() == "new_assembly")
                kinds->addAction(a);
        plus->setMenu(kinds);
        plus->setPopupMode(QToolButton::MenuButtonPopup);
    }
    h->addStretch(1);
    auto* gitButton = button("git-branch", tr("Git Project"));
    gitButton->setObjectName("app:git");
    gitButton->setDefaultAction(gitPanel);
    auto* screenshot = button("camera", tr("Screenshot"));
    screenshot->setObjectName("app:screenshot");
    screenshot->setDefaultAction(commandId("screenshot", tr("Screenshot..."), "camera", [this] { showScreenshot(); }));
    auto* markup = button("drawing-note", tr("Mark up for Agent"));
    markup->setObjectName("app:markup");
    markup->setDefaultAction(commandId("agent_markup", tr("Mark up for Agent"), "drawing-note", [this] { showAgentMarkup(); }));
    connect(m_markupStore, &AgentMarkupStore::changed, markup, [this, markup] {
        const auto state = m_markupStore->state();
        markup->setToolTip(tr("Mark up for Agent (%1 pending)").arg(state["pending"].get<int>()));
    });
    auto* updateBadge = new QToolButton(bar);
    updateBadge->setFixedHeight(28);
    h->addWidget(updateBadge);
    if (this == m_workspaceRoot) m_appUpdate = new AppUpdate(this, updateBadge, [this] { return workspaceRestartGuard(); }, [this] {
        m_rememberSession = true;
        return close();   // normal close journals unsaved work; never force a process to stop
    });
    else {
        m_appUpdate = m_workspaceRoot->m_appUpdate;
        updateBadge->hide();
    }
    m_bellMenu = new QMenu(this);
    m_bell = button("bell", tr("Notifications"), m_bellMenu);
    connect(m_bellMenu, &QMenu::aboutToShow, this, [this] {
        m_bellMenu->clear();
        if (m_notifications.isEmpty())
            m_bellMenu->addAction(tr("Nothing to tell you"))->setEnabled(false);
        for (const QString& n : m_notifications) {
            const bool reference = n.contains(tr("out of date")) || n.contains(tr("file missing"));
            m_bellMenu->addAction(n, this, [this, reference] {
                if (reference)
                    startTool<ReferenceTool>([this](const std::string& f) { openReference(f); }, [this](const cc::doc::Json& r) { reportReferenceUpdate(r); });
            });
        }
    });
    auto* helpMenu = new QMenu(this);
    helpMenu->addAction(commandId("recovery_manager", tr("Recovery Manager..."), "document", [this] { showRecoveryManager(); }));
    helpMenu->addAction(commandId("check_for_updates", tr("Check for Updates..."), "refresh", [this] { m_appUpdate->check(); }));
    helpMenu->addAction(tr("Command Search (S)"), this, [this] { showCommandSearch(); });
    helpMenu->addAction(tr("Keyboard Shortcuts..."), this, [this] { showShortcuts(); });
    helpMenu->addAction(tr("Driving It from Python (AGENTS.md)"), this, [] {
        const QString guide = QCoreApplication::applicationDirPath() + "/../../AGENTS.md";
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(guide).absoluteFilePath()));
    });
    helpMenu->addSeparator();
    helpMenu->addAction(commandId("about_cleancad", tr("About CleanCAD"), "help", [this] {
        auto* box = new QMessageBox(QMessageBox::NoIcon, tr("About CleanCAD"),
                                    tr("CleanCAD %1\n\nParametric mechanical CAD with an editable feature history and MCP automation."
                                       "\n\nGeometry kernel: Open CASCADE.\nLicense: GPL-3.0-or-later.").arg(QCoreApplication::applicationVersion()),
                                    QMessageBox::Close, this);
        box->setObjectName("help:about");
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setModal(false);
        box->show();
    }));
    button("help", tr("Help"), helpMenu);
    auto* user = new QToolButton(bar);
    user->setText(QStringLiteral("CC"));
    user->setFixedSize(24, 24);
    user->setObjectName("userBadge");
    user->setPopupMode(QToolButton::InstantPopup);
    auto* userMenu = new QMenu(user);
    QMenu* userPrefs = userMenu->addMenu(theme::icon("gear"), tr("Preferences"));
    userPrefs->addAction(theme::icon("gear"), tr("Preferences..."), this, [this] { showPreferences(); });
    userPrefs->addAction(theme::icon("appearance"), tr("Theme..."), this, [this] { showPreferences(QStringLiteral("theme")); });
    for (QAction* a : m_themeGroup->actions())
        userPrefs->addAction(a);
    userPrefs->addAction(keys);
    user->setMenu(userMenu);
    h->addSpacing(4);
    h->addWidget(user);
    return bar;
}

QMenu* MainWindow::buildThemeMenu()
{
    auto* menu = new QMenu(tr("Theme"), this);
    m_themeGroup = new QActionGroup(this);
    for (const auto& [label, dark] : std::vector<std::pair<QString, bool>>{{tr("Light"), false}, {tr("Dark"), true}}) {
        QAction* a = menu->addAction(label);
        a->setCheckable(true);
        a->setChecked(theme::dark() == dark);
        m_themeGroup->addAction(a);
        const bool d = dark;
        connect(a, &QAction::triggered, this, [this, d] { setDarkTheme(d); });
    }
    return menu;
}

void MainWindow::writeUiSheet(const QString& dir)
{
    QDir().mkpath(dir);
    const bool wasDark = theme::dark();
    for (bool dark : {false, true}) {
        setDarkTheme(dark);
        const QString tag = dark ? QStringLiteral("dark") : QStringLiteral("light");
        // Icons: 64 px, with their names, on the toolbar colour.
        const QStringList names = theme::iconNames();
        const int cols = 12, cw = 108, ch = 96;
        QImage sheet(cols * cw, int((names.size() + cols - 1) / cols) * ch, QImage::Format_ARGB32);
        sheet.fill(theme::pal().toolbar);
        {
            QPainter p(&sheet);
            QFont f = font();
            f.setPixelSize(10);
            p.setFont(f);
            p.setPen(theme::pal().text);
            for (int i = 0; i < names.size(); ++i) {
                const int x = (i % cols) * cw, y = (i / cols) * ch;
                theme::icon(names[i]).paint(&p, QRect(x + (cw - 64) / 2, y + 6, 64, 64));
                p.drawText(QRect(x, y + 72, cw, 20), Qt::AlignCenter, names[i]);
            }
        }
        sheet.save(dir + "/icons-" + tag + ".png");
        // The same at the sizes they're drawn at (docs/solidcraft/theme.md 9.4): 64, then 32, 24, 20 and 16 beside it.
        {
            const int scols = 6, sw = 200, sh = 88;
            QImage sizes(scols * sw, int((names.size() + scols - 1) / scols) * sh, QImage::Format_ARGB32);
            sizes.fill(theme::pal().toolbar);
            {
                QPainter p(&sizes);
                QFont f = font();
                f.setPixelSize(10);
                p.setFont(f);
                p.setPen(theme::pal().text);
                for (int i = 0; i < names.size(); ++i) {
                    const int x = (i % scols) * sw + 6, y = (i / scols) * sh + 4;
                    const QIcon ic = theme::icon(names[i]);
                    ic.paint(&p, QRect(x, y, 64, 64));
                    int cx = x + 70;
                    for (int s : {32, 24, 20, 16}) {
                        ic.paint(&p, QRect(cx, y + 64 - s, s, s));
                        cx += s + 6;
                    }
                    p.drawText(QRect(x, y + 66, sw - 8, 16), Qt::AlignLeft | Qt::AlignVCenter, names[i]);
                }
            }
            sizes.save(dir + "/icons-sizes-" + tag + ".png");
        }
        // The bar of each tab, and every dropdown (and fly-out) of its groups.
        for (RibbonGroup* g : m_ribbon->findChildren<RibbonGroup*>()) {
            QList<QMenu*> menus{g->menu()};
            menus += g->menu()->findChildren<QMenu*>();
            for (QMenu* m : menus) {
                if (m->actions().isEmpty())
                    continue;
                m->ensurePolished();
                m->adjustSize();
                QString name = g->key() + (m == g->menu() ? QString() : "-" + m->title());
                name.replace(QRegularExpression("[^A-Za-z0-9]+"), "_");
                m->grab().save(dir + "/menu-" + tag + "-" + name + ".png");
            }
        }
        m_ribbon->grab().save(dir + "/ribbon-" + tag + ".png");
    }
    setDarkTheme(wasDark);
}

void MainWindow::showPreferences(const QString& tab)
{
    if (!m_preferences) {
        m_preferences = new PreferencesDialog([this](const theme::ThemeChoice& c) { applyTheme(c); }, this);
        m_preferences->addPage(m_spaceMouse->createPage(m_preferences), tr("SpaceMouse"));
        m_preferences->addAction(tr("SpaceMouse"), tr("Enable mouse-and-keyboard navigation, including direct Logitech M650 input."),
                                 [this] { m_preferences->showTab(tr("SpaceMouse")); });
        connect(m_preferences, &PreferencesDialog::interfaceChanged, this, [this] {
            m_ribbon->refreshStyle();
            CanvasPanel::refreshLayout(m_viewport);
            for (int i = 0; i < 4; ++i)
                if (auto* pane = m_viewport->pane(i)) pane->refreshCursor();
        });
        if (m_keybindings) {
            m_keybindings->discover();
            m_preferences->addPage(m_keybindings->createPage(m_preferences), tr("Keybindings"));
            m_preferences->addAction(tr("Keybindings"), tr("Find commands and customize their keyboard shortcuts."),
                                     [this] { m_preferences->showTab(tr("Keybindings")); });
        }
    }
    m_preferences->themeChanged();
    if (!tab.isEmpty())
        m_preferences->showTab(tab.compare("shortcuts", Qt::CaseInsensitive) == 0 || tab.compare("keyboard shortcuts", Qt::CaseInsensitive) == 0 ? QStringLiteral("Keybindings") : tab);
    m_preferences->show();
    m_preferences->raise();
    m_preferences->activateWindow();
}

void MainWindow::setDarkTheme(bool dark)
{
    theme::ThemeChoice c = theme::currentTheme();
    c.mode = dark ? theme::Mode::Dark : theme::Mode::Light;
    applyTheme(c);
}

void MainWindow::applyTheme(const theme::ThemeChoice& choice)
{
    static bool applyingWorkspace = false;
    if (!applyingWorkspace) {
        applyingWorkspace = true;
        try {
            for (const auto& pane : m_workspaceRoot->m_workspacePanes) if (pane) pane->applyTheme(choice);
        } catch (...) { applyingWorkspace = false; throw; }
        applyingWorkspace = false;
        return;
    }
    theme::setTheme(choice);
    theme::saveTheme();
    const bool dark = theme::dark();
    qApp->setStyleSheet(theme::styleSheet());
    m_viewport->setBackground(QSettings().value("view/environment", "photo_booth").toString() == "solid"
                                 ? theme::pal().canvasBottom : theme::pal().canvasTop,
                             theme::pal().canvasBottom);
    m_viewport->view()->setHighlightStyle(highlightStyle());
    for (QAction* a : m_themeGroup->actions())
        a->setChecked(a->text() == (dark ? tr("Dark") : tr("Light")));
    refreshNow();   // bodies with no appearance of their own take the theme's colour
    // Icons and the hand-drawn parts repaint in the new colours.
    for (QWidget* w : QApplication::allWidgets())
        w->update();
    if (m_params)
        m_params->themeChanged();
    if (m_preferences)
        m_preferences->themeChanged();
    if (m_activity)
        m_activity->themeChanged();
    if (m_sketch)
        m_sketch->setDisplay(m_sketch->display());   // redraws the sketch overlay
    if (m_cube)
        m_cube->refresh();
    // A dialog open now: its pane in the new colours.
    for (CommandPanel* p : m_viewport->findChildren<CommandPanel*>())
        p->applyStyle();
    updateReference();
}

// ---- Toolbar --------------------------------------------------------------------------------

void MainWindow::buildRibbon()
{
    buildSolidTab();
    buildOtherTabs();
    // The commands with a dialog (cc/ui/FeatureDialog.h): theirs instead of "to come".
    for (QAction* a : findChildren<QAction*>()) {
        const std::string id = a->objectName().toStdString();
        if (!a->property("pending").toBool() || !featureSpec(id))
            continue;
        a->setProperty("pending", false);
        disconnect(a, &QAction::triggered, this, nullptr);
        connect(a, &QAction::triggered, this, [this, id] { startFeature(id); });
    }
    buildSketchTab();
    makeCommandReal(QStringLiteral("insert_mesh"), [this] {
        const QString path = askFile(false, tr("Insert Mesh"), tr("Meshes (*.stl *.obj *.3mf)"));
        if (!path.isEmpty())
            importPath(path, 1.0);
    });
    for (const char* id : {"insert_dxf", "insert_svg"})
        makeCommandReal(QString::fromLatin1(id), [this] { insertDrawing(); });
    makeCommandReal(QStringLiteral("create_base_feature"), [this] {
        if (!m_doc)
            return;
        std::vector<std::string> bodies;
        for (const auto& item : m_viewport->scene().selection) {
            std::string body, path;
            cc::doc::splitObjectId(item.object, body, path);
            if (std::find(bodies.begin(), bodies.end(), body) == bodies.end())
                bodies.push_back(body);
        }
        if (bodies.empty()) {
            showStatus(tr("Select the bodies to freeze, then Create Base Feature"), 5000);
            return;
        }
        try {
            if (const auto r = m_doc->result(true)) {
                cc::doc::freezeBodies(*m_doc, *r, bodies);
                showStatus(tr("Base feature made"), 4000);
            }
        } catch (const std::exception& e) {
            showStatus(QString::fromUtf8(e.what()), 8000);
        }
    });
    makeCommandReal(QStringLiteral("zebra_analysis"), [this] { startTool<AnalysisToolOf<AnalysisTool::Zebra>>(); });
    makeCommandReal(QStringLiteral("deviation_analysis"), [this] { startTool<DeviationTool>(); });
    makeCommandReal(QStringLiteral("draft_analysis"), [this] { startTool<AnalysisToolOf<AnalysisTool::Draft>>(); });
    makeCommandReal(QStringLiteral("curvature_map_analysis"), [this] { startTool<AnalysisToolOf<AnalysisTool::Curvature>>(); });
    makeCommandReal(QStringLiteral("accessibility_analysis"), [this] { startTool<AnalysisToolOf<AnalysisTool::Accessibility>>(); });
    makeCommandReal(QStringLiteral("minimum_radius_analysis"), [this] { startTool<AnalysisToolOf<AnalysisTool::MinimumRadius>>(); });
    makeCommandReal(QStringLiteral("curvature_comb_analysis"), [this] { startTool<CurvatureCombTool>(); });
    makeCommandReal(QStringLiteral("center_of_mass"), [this] { startTool<MassTool>(); });
    for (const char* id : {"physical_material", "manage_materials"})
        makeCommandReal(QString::fromLatin1(id), [this] { startTool<MaterialTool>(); });
    makeCommandReal(QStringLiteral("display_component_colors"), [this] {
        m_componentColors = !m_componentColors;
        QSettings().setValue("view/componentColors", m_componentColors);
        for (auto* a : findChildren<QAction*>(QStringLiteral("display_component_colors")))
            a->setChecked(m_componentColors);
        showStatus(m_componentColors ? tr("Each component in a colour of its own") : tr("Component colors off"), 3000);
        refreshNow();
    });
    m_componentColors = QSettings().value("view/componentColors", false).toBool();
    for (auto* a : findChildren<QAction*>(QStringLiteral("display_component_colors"))) {
        a->setCheckable(true);
        a->setChecked(m_componentColors);
    }
    using SelectMode = cc::render::ViewWindow::SelectMode;
    for (const auto& [id, mode, say] : {std::tuple{"window_selection", SelectMode::Window, tr("Window selection: left to right takes what's inside, right to left what it touches")},
                                        std::tuple{"freeform_selection", SelectMode::Freeform, tr("Freeform selection: drag an outline round what you want")},
                                        std::tuple{"paint_selection", SelectMode::Paint, tr("Paint selection: drag over what you want")}}) {
        const SelectMode m = mode;
        const QString text = say;
        makeCommandReal(QString::fromLatin1(id), [this, m, text] {
            m_viewport->view()->setSelectMode(m);
            showStatus(text, 4000);
        });
    }
    // Priority: what a click takes, kept in step with Selection Filters.
    for (const auto& [id, which] : {std::pair{"select_body_priority", 0}, std::pair{"select_face_priority", 1}, std::pair{"select_edge_priority", 2}}) {
        const int w = which;
        makeCommandReal(QString::fromLatin1(id), [this, w] {
            for (int i = 0; i < 4; ++i)
                if (m_filterActions[i])
                    m_filterActions[i]->setChecked(i == w);
            showStatus(w == 0 ? tr("Clicks select bodies") : w == 1 ? tr("Clicks select faces") : tr("Clicks select edges"), 3000);
        });
    }
    makeCommandReal(QStringLiteral("selection_sets"), [this] { startTool<SelectionSetsTool>(); });
    makeCommandReal(QStringLiteral("enable_contact_sets"), [this] {
        if (!m_doc)
            return;
        const auto r = m_doc->result(false);
        const bool on = !(r && r->definition && r->definition->contactEnabled);
        try {
            m_doc->apply("contact.set", {{"enabled", on}, {"occurrences", nlohmann::json::array()}});
            showStatus(on ? tr("Contact sets on: parts stop at each other as they're driven or dragged") : tr("Contact sets off"), 4000);
        } catch (const std::exception& e) {
            showStatus(QString::fromUtf8(e.what()), 4000);
        }
    });
    QTimer::singleShot(0, this, [this] { aliasTabCommands(); });
    QTimer::singleShot(0, this, [this] { updateNotifications(); });
    makeCommandReal(QStringLiteral("canvas"), [this] {
        if (setFeatureImage(askFile(false, tr("Canvas"), tr("Pictures (*.png *.jpg *.jpeg *.bmp)"))))
            startFeature("canvas");
    });
    makeCommandReal(QStringLiteral("decal"), [this] {
        if (setFeatureImage(askFile(false, tr("Decal"), tr("Pictures (*.png *.jpg *.jpeg *.bmp)"))))
            startFeature("decal");
    });
    makeCommandReal(QStringLiteral("scripts_and_add_ins"), [this] { startTool<AddinsTool>(m_pythonRun, m_pythonEval); });
    makeCommandReal(QStringLiteral("configurations"), [this] { startTool<ConfigurationsTool>(); });
    makeCommandReal(QStringLiteral("drawing"), [this] { openDrawing(); });
    makeCommandReal(QStringLiteral("import_from_fusion"), [this] {
        QString folder;
        if (m_nextFolder) {
            folder = *m_nextFolder;
            m_nextFolder.reset();
        } else {
            folder = QFileDialog::getExistingDirectory(this, tr("A folder for the export from Fusion"));
        }
        if (folder.isEmpty() || !m_pythonRun)
            return;
        m_pythonRun("import cleancad.fusion as _f; _f.import_folder(" + nlohmann::json(folder.toStdString()).dump() + ")");
    });
    makeCommandReal(QStringLiteral("parts_list"), [this] { startTool<BomTool>(false); });
    makeCommandReal(QStringLiteral("cut_list"), [this] { startTool<BomTool>(true); });
    makeCommandReal(QStringLiteral("undercut_analysis"), [this] { startTool<UndercutTool>(); });
    makeCommandReal(QStringLiteral("sheet_metal_check"), [this] { startTool<SheetCheckTool>(); });
    makeCommandReal(QStringLiteral("insert_sketch_from_assembly"), [this] {
        startTool<AssemblySketchTool>([this] { return askFile(false, tr("An Assembly This Part Is In"), tr("CleanCAD assemblies (*.cca)")); });
    });
    makeCommandReal(QStringLiteral("insert_derive"), [this] {
        const QString path = askFile(false, tr("Insert Derive"), tr("CleanCAD designs (*.ccd)"));
        if (!path.isEmpty())
            startTool<DeriveTool>(path);
    });
    makeCommandReal(QStringLiteral("3d_print"), [this] { exportDesign(tr("3D Print"), tr("3MF (*.3mf);;STL (*.stl);;OBJ (*.obj)"), {}); });
    buildAssembleTab();
    commandId("command_search", tr("Command Search"), "search", [this] { showCommandSearch(); }, QKeySequence(Qt::Key_S),
            tr("Find a command by name and run it"));
    shortcuts::restore(this);   // the user's own keys over the defaults
}

void MainWindow::buildSolidTab()
{
    using Cmds = std::vector<std::pair<QString, QString>>;
    auto menuOnly = [this](RibbonGroup* g, const Cmds& cmds) {
        for (const auto& [t, i] : cmds)
            g->addMenu(command(t, i));
    };
    m_solidTab = m_ribbon->addTab(tr("Solid"));
    m_modelTabs.push_back(m_solidTab);

    RibbonGroup* create = m_solidTab->addGroup(tr("Create"));
    // Pinned under Assemble. Keep it in Create's menu and honour existing pins.
    create->addMenu(commandId("new_component", tr("New Component"), "component"));
    create->addBig(commandId("create_sketch", tr("Create Sketch"), "sketch", [this] { chooseSketchPlane(); }, {},
                           tr("Creates a new sketch on a plane")));
    menuOnly(create, {{tr("Create Base Feature"), "base-feature"}});
    create->addSeparator();
    create->addBig(commandId("extrude", tr("Extrude"), "extrude", {}, QKeySequence(Qt::Key_E)));
    create->addBig(commandId("revolve", tr("Revolve"), "revolve"));
    menuOnly(create, {{tr("Sweep"), "sweep"}, {tr("Loft"), "loft"}, {tr("Rib"), "rib"}, {tr("Web"), "web"},
                      {tr("Emboss"), "emboss"}});
    create->addSeparator();
    create->addBig(commandId("hole", tr("Hole"), "hole", {}, QKeySequence(Qt::Key_H)));
    menuOnly(create, {{tr("Thread"), "thread"}});
    create->addSeparator();
    menuOnly(create, {{tr("Box"), "box"}, {tr("Cylinder"), "cylinder"}, {tr("Sphere"), "sphere"}, {tr("Torus"), "torus"},
                      {tr("Coil"), "coil"}, {tr("Gear"), "spur-gear"}, {tr("Helix"), "helix"}, {tr("Projected Curve"), "projected_curve"}, {tr("Pipe"), "pipe"}});
    create->addSeparator();
    auto* curves = create->addSubmenu(tr("Curves"), "projected_curve");
    for (const auto& item : std::vector<std::pair<QString, std::string>>{
             {tr("Composite Curve"), "composite_curve"}, {tr("Curve Through XYZ Points"), "curve_through_xyz"},
             {tr("Curve Through Reference Points"), "curve_through_points"},
             {tr("Equation Driven Curve"), "equation_curve"}, {tr("Intersection Curve"), "intersection_curve"},
             {tr("Face Curves"), "face_curves"}, {tr("Spline on Surface"), "spline_on_surface"}, {tr("Offset on Surface"), "offset_on_surface"}})
        curves->addAction(commandId(item.second.c_str(), item.first, QString::fromStdString(item.second)));
    auto* fastening = create->addSubmenu(tr("Fastening Features"), "rib");
    for (const auto& item : std::vector<std::pair<QString, std::string>>{
             {tr("Lip and Groove"), "lip_groove"}, {tr("Snap Hook"), "snap_hook"}, {tr("Mounting Boss"), "mounting_boss"}, {tr("Vent"), "vent"}})
        fastening->addAction(commandId(item.second.c_str(), item.first, QString::fromStdString(item.second)));
    QMenu* pattern = create->addSubmenu(tr("Pattern"), "pattern-rect");
    QAction* rectPattern = commandId("rectangular_pattern", tr("Rectangular Pattern"), "pattern-rect");
    pattern->addAction(rectPattern);
    pattern->addAction(commandId("circular_pattern", tr("Circular Pattern"), "pattern-circ"));
    pattern->addAction(commandId("pattern_on_path", tr("Pattern on Path"), "pattern-path"));
    pattern->addAction(commandId("fill_pattern", tr("Fill Pattern"), "fill_pattern"));
    pattern->addAction(commandId("variable_pattern", tr("Variable Pattern"), "variable_pattern"));
    pattern->addAction(commandId("sketch_pattern", tr("Sketch Driven Pattern"), "sketch_pattern"));
    pattern->addAction(commandId("table_pattern", tr("Table Driven Pattern"), "table_pattern"));
    create->addBig(rectPattern);
    create->menu()->removeAction(rectPattern);   // (in the fly-out, not twice)
    create->addMenu(commandId("mirror", tr("Mirror"), "mirror"));
    create->addSeparator();
    menuOnly(create, {{tr("Thicken"), "thicken"}, {tr("Boundary Fill"), "boundary-fill"}});

    RibbonGroup* modify = m_solidTab->addGroup(tr("Modify"));
    modify->addBig(commandId("press_pull", tr("Press Pull"), "presspull", {}, QKeySequence(Qt::Key_Q)));
    modify->addBig(commandId("fillet", tr("Fillet"), "fillet", {}, QKeySequence(Qt::Key_F)));
    modify->addBig(commandId("chamfer", tr("Chamfer"), "chamfer"));
    modify->addBig(commandId("shell", tr("Shell"), "shell"));
    menuOnly(modify, {{tr("Draft"), "draft"}, {tr("Scale"), "scale"}});
    for (const auto& item : std::vector<std::pair<QString, std::string>>{
             {tr("Flex"), "flex"}, {tr("Freeform"), "freeform"}, {tr("Indent"), "indent"}, {tr("Dome"), "dome"}})
        modify->menu()->addAction(commandId(item.second.c_str(), item.first, QString::fromStdString(item.second)));
    modify->addBig(commandId("combine", tr("Combine"), "combine"));
    modify->addSeparator();
    menuOnly(modify, {{tr("Offset Face"), "offset-face"}, {tr("Replace Face"), "replace-face"},
                      {tr("Split Face"), "split-face"}, {tr("Split Body"), "split-body"},
                      {tr("Silhouette Split"), "silhouette-split"}});
    modify->addSeparator();
    modify->addMenu(commandId("move_copy", tr("Move/Copy"), "move", {}, QKeySequence(Qt::Key_M)));   // (Fusion's M; in a sketch M is Midline)
    menuOnly(modify, {{tr("Align"), "align"}});
    modify->addMenu(commandId("delete", tr("Delete"), "delete", [this] { deleteSelection(); }));
    modify->addSeparator();
    modify->addMenu(commandId("physical_material", tr("Physical Material"), "physical-material"));
    modify->addMenu(commandId("appearance", tr("Appearance"), "appearance", [this] { startTool<AppearanceTool>(); }, QKeySequence(Qt::Key_A)));
    menuOnly(modify, {{tr("Manage Materials"), "manage-materials"}, {tr("Configurations"), "configurations"}});
    modify->addSeparator();
    modify->addMenu(commandId("change_parameters", tr("Change Parameters"), "params", [this] { showParameters(); }));
    modify->addMenu(commandId("compute_all", tr("Compute All"), "compute", [this] { refreshNow(); }, QKeySequence(Qt::CTRL | Qt::Key_B)));

    RibbonGroup* assemble = m_solidTab->addGroup(tr("Assemble"));
    assemble->addBig(commandId("new_component", tr("New Component"), "component"));
    assemble->addSeparator();
    assemble->addBig(commandId("joint", tr("Joint"), "joint", {}, QKeySequence(Qt::Key_J)));
    assemble->addBig(commandId("mate", tr("Mate"), "mate", {}));   // SolidWorks': every standard mate in one dialog
    menuOnly(assemble, {{tr("As-built Joint"), "joint-asbuilt"}, {tr("Joint Origin"), "joint-origin"},
                        {tr("Rigid Group"), "rigid-group"}});
    assemble->addSeparator();
    menuOnly(assemble, {{tr("Drive Joints"), "drive-joints"}, {tr("Motion Link"), "motion-link"}});
    assemble->addSeparator();
    menuOnly(assemble, {{tr("Enable Contact Sets"), "contact-sets"}, {tr("Motion Study"), "motion-study"}});
    assemble->addSeparator();
    {   // Fusion's Position: moves (a drag, a jog, Drive Joints, a motion played) are pending until captured or reverted.
        QAction* capture = commandId("capture_position", tr("Capture Position"), "capture-position", [this] { capturePosition(); }, {},
                                   tr("Keep where the moved components are now: a Position on the timeline (one undo step)"));
        QAction* revert = commandId("revert_position", tr("Revert Position"), "revert-position", [this] { revertPosition(); }, {},
                                  tr("Put the moved components back where they were last captured"));
        revert->setText(tr("Revert"));   // (its id stays revert_position)
        capture->setEnabled(false);
        revert->setEnabled(false);
        assemble->addMenu(capture);
        assemble->addMenu(revert);
        // Named poses (the browser's Poses folder: a row each, double-clicked to switch to).
        assemble->addMenu(commandId("save_pose", tr("Save Pose"), "save-pose", [this] { savePose({}); }, {},
                                  tr("Keep where everything stands now as a named pose: the browser's Poses folder switches to it")));
        // Fusion's Replace Component, on the selected component.
        assemble->addMenu(commandId("replace_component", tr("Replace Component"), "replace-component", [this] { replaceComponent({}); }, {},
                                  tr("Show another design's file in the selected component's place (its name, place and joints kept)")));
        // Fusion's assembly Mirror, on the selected component.
        assemble->addMenu(commandId("mirror_component", tr("Mirror Component"), "mirror", [this] { mirrorComponent({}); }, {},
                                  tr("The selected component's mirror image across a plane, a component of its own linked to its file")));
    }
    {
        QAction* reference = commandId("reference_sketch", tr("Reference Sketch"), "sketch", [this] { chooseSketchPlane(); }, {},
                                     tr("A sketch in an assembly to lay parts out by; a part takes it in with Insert Sketch from Assembly"));
        reference->setEnabled(false);   // (an assembly's: applyDocumentKind turns it on there)
        assemble->addMenu(reference);
    }
    assemble->addMenu(commandId("reference_manager", tr("Reference Manager"), "insert-derive", [this] {
        startTool<ReferenceTool>([this](const std::string& f) { openReference(f); }, [this](const cc::doc::Json& r) { reportReferenceUpdate(r); });
    }));
    assemble->addMenu(commandId("insert_into_current_design", tr("Insert into Current Design"), "insert", [this] {
        const QString path = askFile(false, tr("Insert into Current Design"), tr("CleanCAD designs (*.ccd *.cca);;Parts (*.ccd);;Assemblies (*.cca)"));
        if (!path.isEmpty())
            insertDesign(path);
    }));
    // SolidWorks' Mirror Part / Fusion's mirrored component: the design's mirror image as a component of its own, linked to its
    // file (an Update follows it mirrored). The plane asked after the file ("insert:mirror_yz" / "_xz" / "_xy").
    assemble->addMenu(commandId("insert_mirrored_into_current_design", tr("Insert Mirrored into Current Design"), "mirror", [this] {
        const QString path = askFile(false, tr("Insert Mirrored into Current Design"), tr("CleanCAD parts (*.ccd)"));
        if (path.isEmpty())
            return;
        const QString plane = askMirrorPlane(QFileInfo(path).fileName());
        if (!plane.isEmpty())
            insertDesign(path, plane);
    }));

    RibbonGroup* construct = m_solidTab->addGroup(tr("Construct"));
    construct->addBig(commandId("offset_plane", tr("Offset Plane"), "plane-offset"));
    construct->addBig(commandId("plane_at_angle", tr("Plane at Angle"), "plane-angle"));
    menuOnly(construct, {{tr("Tangent Plane"), "plane-tangent"}});
    construct->addBig(commandId("midplane", tr("Midplane"), "plane-mid"));
    menuOnly(construct, {{tr("Plane Through Two Edges"), "plane-2edges"}, {tr("Plane Through Three Points"), "plane-3points"},
                         {tr("Plane Tangent to Face at Point"), "plane-tangent"}, {tr("Plane Along Path"), "plane-path"}});
    construct->addSeparator();
    construct->addBig(commandId("axis_through_cylinder_cone_torus", tr("Axis Through Cylinder/Cone/Torus"), "axis"));
    menuOnly(construct, {{tr("Axis Perpendicular at Point"), "axis-point"}, {tr("Axis Through Two Planes"), "axis-2planes"},
                         {tr("Axis Through Two Points"), "axis-2points"}, {tr("Axis Through Edge"), "axis-edge"},
                         {tr("Axis Perpendicular to Face at Point"), "axis-point"}});
    construct->addSeparator();
    construct->addMenu(commandId("point_at_vertex", tr("Point at Vertex"), "point3d"));
    menuOnly(construct, {{tr("Point Through Two Edges"), "point-2edges"}, {tr("Point Through Three Planes"), "point-3planes"},
                         {tr("Point at Center of Circle/Sphere/Torus"), "point-center"},
                         {tr("Point at Edge and Plane"), "point-2edges"}, {tr("Point Along Path"), "point-path"}});

    RibbonGroup* inspect = m_solidTab->addGroup(tr("Inspect"));
    inspect->addBig(commandId("measure", tr("Measure"), "measure", [this] { startTool<MeasureTool>(); }, QKeySequence(Qt::Key_I)));
    inspect->addMenu(findChild<QAction*>(QStringLiteral("agent_markup")));
    inspect->addMenu(findChild<QAction*>(QStringLiteral("screenshot")));
    inspect->addBig(commandId("interference", tr("Interference"), "interference", [this] { startTool<InterferenceTool>(); }));
    inspect->addMenu(commandId("agent_activity", tr("Agent Activity"), "scripts", [this] {
        m_activity->setVisible(!m_activity->isVisible());
        if (m_activity->isVisible())
            m_activity->raise();
    }));
    inspect->addSeparator();
    menuOnly(inspect, {{tr("Curvature Comb Analysis"), "curvature-comb"}, {tr("Zebra Analysis"), "zebra"},
                       {tr("Draft Analysis"), "draft-analysis"}, {tr("Curvature Map Analysis"), "curvature-map"},
                       {tr("Accessibility Analysis"), "accessibility"}, {tr("Minimum Radius Analysis"), "min-radius"},
                       {tr("Deviation Analysis"), "deviation"}});
    inspect->addSeparator();
    inspect->addBig(commandId("section_analysis", tr("Section Analysis"), "section", [this] { startSection({}); }));
    menuOnly(inspect, {{tr("Center of Mass"), "center-of-mass"}, {tr("Parts List"), "drawing-bom"}});
    menuOnly(inspect, {{tr("Sheet Metal Check"), "sheet-check"}});
    inspect->addSeparator();
    menuOnly(inspect, {{tr("Display Component Colors"), "component-colors"}});

    RibbonGroup* insert = m_solidTab->addGroup(tr("Insert"));
    insert->addBig(commandId("insert_derive", tr("Insert Derive"), "insert-derive"));
    insert->addMenu(commandId("insert_sketch_from_assembly", tr("Insert Sketch from Assembly"), "sketch", {}, {},
                           tr("A reference sketch of an assembly this part is in, where it stands relative to the part")));
    insert->addSeparator();
    insert->addBig(commandId("decal", tr("Decal"), "decal"));
    insert->addBig(commandId("canvas", tr("Canvas"), "canvas"));
    insert->addSeparator();
    menuOnly(insert, {{tr("Insert Mesh"), "insert-mesh"}, {tr("Insert SVG"), "insert-svg"}, {tr("Insert DXF"), "insert-dxf"}});
    insert->addSeparator();
    menuOnly(insert, {{tr("Insert Standard Part"), "insert-part"}});

    RibbonGroup* select = m_solidTab->addGroup(tr("Select"));
    select->addBig(commandId("select", tr("Select"), "select", [this] {
        if (m_sketch)
            m_sketch->setTool(Tool::Select);
    }));
    menuOnly(select, {{tr("Window Selection"), "select-window"}, {tr("Freeform Selection"), "select-freeform"},
                      {tr("Paint Selection"), "select-paint"}});
    select->addSeparator();
    QMenu* priority = select->addSubmenu(tr("Selection Priority"), "select");
    priority->addAction(commandId("select_body_priority", tr("Select Body Priority"), "body"));
    priority->addAction(commandId("select_face_priority", tr("Select Face Priority"), "face"));
    priority->addAction(commandId("select_edge_priority", tr("Select Edge Priority"), "edge"));
    QMenu* filters = select->addSubmenu(tr("Selection Filters"), "select-filter");
    // (Its own name, for scripts; styled as the ribbon's menus are by the property.)
    filters->setObjectName("select:filters");
    filters->setProperty("ribbonMenu", true);
    // Ticking and unticking leaves it open, Fusion's: it closes on a click outside it or Esc.
    filters->installEventFilter(new StayOpenMenu(filters));
    QAction* all = filters->addAction(tr("Select All"));
    QAction* none = filters->addAction(tr("Deselect All"));
    filters->addSeparator();
    connect(all, &QAction::triggered, this, [this] {
        for (QAction* a : m_filterActions)
            if (a)
                a->setChecked(true);
    });
    connect(none, &QAction::triggered, this, [this] {
        for (QAction* a : m_filterActions)
            if (a)
                a->setChecked(false);
    });
    const std::pair<QString, bool cc::render::SelectionFilter::*> fs[] = {
        {tr("Bodies"), &cc::render::SelectionFilter::bodies},
        {tr("Faces"), &cc::render::SelectionFilter::faces},
        {tr("Edges"), &cc::render::SelectionFilter::edges},
        {tr("Vertices"), &cc::render::SelectionFilter::vertices},
    };
    int filterIndex = 0;
    for (const auto& [label, member] : fs) {
        QAction* a = filters->addAction(label);
        m_filterActions[filterIndex++] = a;
        a->setCheckable(true);
        a->setChecked(m_viewport->selectionFilter().*member);
        const auto mem = member;
        connect(a, &QAction::toggled, this, [this, mem](bool on) { m_viewport->selectionFilter().*mem = on; });
    }
    select->addSeparator();
    menuOnly(select, {{tr("Selection Sets"), "selection-sets"}});
    select->addMenu(commandId("clear_selection", tr("Clear Selection"), "select-clear", [this] {
        m_viewport->scene().selection.clear();
        m_viewport->sceneChanged();
    }));
    m_solidTab->finish();
}

void MainWindow::buildOtherTabs()
{
    // The other tabs of the Design workspace, with their groups (commands to come).
    using Cmds = std::vector<std::pair<QString, QString>>;
    const std::vector<std::pair<QString, std::vector<std::pair<QString, Cmds>>>> tabs = {
        {tr("Surface"),
         {{tr("Create"), {{tr("Extrude"), "extrude"}, {tr("Revolve"), "revolve"}, {tr("Sweep"), "sweep"}, {tr("Loft"), "loft"},
                          {tr("Patch"), "patch"}, {tr("Offset"), "offset-face"}, {tr("Boundary Surface"), "boundary_surface"}, {tr("Ruled Surface"), "ruled_surface"}}},
          {tr("Modify"), {{tr("Trim"), "surface-trim"}, {tr("Untrim"), "surface-untrim"}, {tr("Extend"), "surface-extend"},
                          {tr("Stitch"), "stitch"}, {tr("Unstitch"), "stitch"}, {tr("Thicken"), "thicken"}, {tr("Flatten"), "surface_flatten"}, {tr("Freeform"), "freeform"}}},
          {tr("Construct"), {{tr("Offset Plane"), "plane-offset"}, {tr("Axis Through Cylinder/Cone/Torus"), "axis"},
                             {tr("Point at Vertex"), "point3d"}}},
          {tr("Inspect"), {{tr("Measure"), "measure"}, {tr("Zebra Analysis"), "zebra"}}},
          {tr("Select"), {{tr("Select"), "select"}}}}},
        {tr("Mesh"),
         {{tr("Create"), {{tr("Insert Mesh"), "insert-mesh"}, {tr("Tessellate"), "tessellate"}}},
          {tr("Prepare"), {{tr("Repair"), "mesh-repair"}, {tr("Generate Face Groups"), "face-groups"}}},
          {tr("Modify"), {{tr("Remesh"), "remesh"}, {tr("Reduce"), "mesh-reduce"}, {tr("Plane Cut"), "plane-cut"}}},
          {tr("Convert"), {{tr("Convert Mesh"), "convert-mesh"}}},
          {tr("Select"), {{tr("Select"), "select"}}}}},
        {tr("Sheet Metal"),
         {{tr("Rules"), {{tr("Sheet Metal Rules"), "gear"}}},
          {tr("Create"), {{tr("Flange"), "flange"}, {tr("Contour Flange"), "contour-flange"}, {tr("Bend"), "bend"}}},
          {tr("Modify"), {{tr("Unfold"), "unfold"}, {tr("Refold Faces"), "refold"}, {tr("Create Flat Pattern"), "flat-pattern"}}},
          {tr("Inspect"), {{tr("Sheet Metal Check"), "sheet-check"}}},
          {tr("Weldment"), {{tr("Structural Member"), "weld-member"}, {tr("Gusset"), "weld-gusset"},
                            {tr("End Cap"), "weld-cap"}, {tr("Cut List"), "drawing-bom"}}},
          {tr("Select"), {{tr("Select"), "select"}}}}},
        {tr("Mold"),
         {{tr("Tools"), {{tr("Mold Tool"), "mold-tool"}, {tr("Scale"), "scale"}}},
          {tr("Analyze"), {{tr("Undercut Analysis"), "mold-undercut"}, {tr("Draft Analysis"), "draft-analysis"}}},
          {tr("Select"), {{tr("Select"), "select"}}}}},
        {tr("Utilities"),
         {{tr("Make"), {{tr("3D Print"), "print3d"}}},
          {tr("Inspect"), {{tr("Measure"), "measure"}}},
          {tr("Drawings"), {{tr("Drawing"), "drawing"}}},
          {tr("Add-ins"), {{tr("Scripts and Add-ins"), "scripts"}, {tr("Import from Fusion"), "import"}}},
          {tr("Select"), {{tr("Select"), "select"}}}}},
    };
    for (const auto& [name, groups] : tabs) {
        RibbonTab* tab = m_ribbon->addTab(name);
        if (name != tr("Utilities"))
            m_modelTabs.push_back(tab);
        if (name == tr("Utilities")) {
            m_utilitiesTab = tab;
            // The document's own settings and named views (Fusion keeps them in its browser).
            RibbonGroup* g = tab->addGroup(tr("Document"));
            g->addBig(commandId("document_settings", tr("Document Settings"), "gear", [this] { documentSettings(); }));
            QAction* views = commandId("named_views", tr("Named Views"), "views", [] {});
            auto* menu = new QMenu(this);
            connect(menu, &QMenu::aboutToShow, this, [this, menu] {
                menu->clear();
                for (const auto& [label, view] : std::vector<std::pair<QString, QString>>{
                         {tr("Home"), "home"}, {tr("Top"), "top"}, {tr("Front"), "front"}, {tr("Right"), "right"},
                         {tr("Bottom"), "bottom"}, {tr("Back"), "back"}, {tr("Left"), "left"}}) {
                    const QString v = view;
                    menu->addAction(theme::icon("views"), label, this, [this, v] { m_viewport->setView(v); });
                }
                const auto saved = m_doc ? m_doc->definition()->namedViews : std::vector<cc::doc::NamedView>();
                if (!saved.empty())
                    menu->addSeparator();
                for (const cc::doc::NamedView& v : saved) {
                    const std::string name = v.name;
                    menu->addAction(theme::icon("views"), QString::fromStdString(name), this, [this, name] { restoreNamedView(name); });
                }
                menu->addSeparator();
                menu->addAction(tr("Save Current View..."), this, [this] {
                    bool ok = false;
                    const QString name = QInputDialog::getText(this, tr("Save View"), tr("Name"), QLineEdit::Normal, QString(), &ok);
                    if (ok && !name.trimmed().isEmpty())
                        saveNamedView(name.trimmed().toStdString());
                });
                for (const cc::doc::NamedView& v : saved) {
                    const std::string name = v.name;
                    menu->addAction(tr("Delete \"%1\"").arg(QString::fromStdString(name)), this, [this, name] { op("view.delete", {{"name", name}}); });
                }
            });
            views->setMenu(menu);
            g->addBig(views);
            g->addBig(commandId("do_not_capture_design_history", tr("Do Not Capture Design History"), "timeline-flatten", [this] {
                op("design.flatten", cc::doc::Json::object());
                if (m_doc && m_doc->undoLabel() == "Do not capture design history")
                    showStatus(tr("The history's gone, the bodies as they are. Undo brings it back."), 6000);
            }));
        }
        for (const auto& [caption, cmds] : groups) {
            RibbonGroup* g = tab->addGroup(caption);
            if (caption == tr("Add-ins"))
                m_addinsGroup = g;
            for (const auto& [t, i] : cmds) {
                QAction* a = command(t, i);
                // Its own id where the Solid tab has the same command name (Surface's Extrude
                // isn't the solid one): else they'd share its shortcut, and a key on two
                // commands runs neither. The Surface tab's are always its own (the Sketch tab,
                // built after, has a Trim and an Extend).
                if (findChildren<QAction*>(a->objectName()).size() > 1 || name == tr("Surface")) {
                    QString tabId = name.toLower();
                    tabId.replace(QRegularExpression("[^a-z0-9]+"), "_");
                    a->setObjectName(tabId + "_" + a->objectName());
                }
                g->addBig(a);
            }
        }
        tab->finish();
    }
}

namespace {

void actionsOf(QMenu* m, QList<QAction*>& out)
{
    for (QAction* a : m->actions()) {
        if (a->menu())
            actionsOf(a->menu(), out);
        else if (!a->isSeparator() && !out.contains(a))
            out.push_back(a);
    }
}

} // namespace

void MainWindow::buildAssembleTab()
{
    // The Solid tab's own commands (other tabs' of the same name are aliases of them).
    QList<QAction*> solid;
    for (RibbonGroup* g : m_solidTab->findChildren<RibbonGroup*>())
        actionsOf(g->menu(), solid);
    const auto find = [&](const char* id) -> QAction* {
        for (QAction* a : solid)
            if (a->objectName() == QLatin1String(id))
                return a;
        return nullptr;
    };
    m_assembleTab = m_ribbon->addTab(tr("Assemble"), false, 0);
    QSet<QAction*> here;
    const auto group = [&](const QString& caption, std::initializer_list<const char*> bar, std::initializer_list<const char*> more) {
        RibbonGroup* g = m_assembleTab->addGroup(caption);
        for (const char* id : bar)
            if (QAction* a = find(id)) {
                g->addBig(a);
                here.insert(a);
            }
        for (const char* id : more)
            if (QAction* a = find(id)) {
                g->addMenu(a);
                here.insert(a);
            }
    };
    group(tr("Insert"), {"insert_into_current_design", "insert_standard_part", "new_component"},
          {"insert_mirrored_into_current_design", "mirror_component", "reference_manager", "replace_component"});
    group(tr("Sketch"), {"reference_sketch"}, {});
    group(tr("Joint"), {"joint", "mate", "as_built_joint"}, {"joint_origin", "rigid_group"});
    group(tr("Motion"), {"drive_joints", "motion_link"}, {"enable_contact_sets", "motion_study"});
    group(tr("Position"), {"capture_position", "revert_position"}, {"save_pose"});
    group(tr("Construct"), {"offset_plane"}, {"plane_at_angle", "midplane", "plane_through_three_points", "axis_through_cylinder_cone_torus", "axis_through_two_points",
                                              "point_at_vertex", "point_at_center_of_circle_sphere_torus"});
    group(tr("Modify"), {"appearance", "change_parameters"}, {"configurations", "compute_all"});
    group(tr("Inspect"), {"measure", "interference", "section_analysis"}, {"parts_list", "center_of_mass", "display_component_colors", "agent_activity", "agent_markup", "screenshot"});
    group(tr("Select"), {"select"}, {"window_selection", "freeform_selection", "paint_selection", "select_body_priority", "select_face_priority",
                                     "select_edge_priority", "selection_sets", "clear_selection"});
    m_assembleTab->finish();
    m_ribbon->setTabShown(m_assembleTab, false);

    // What an assembly greys out: the modelling tabs' commands that aren't its own, nor only look.
    const QSet<QString> looks = {"delete", "zebra_analysis", "draft_analysis", "curvature_map_analysis", "accessibility_analysis", "minimum_radius_analysis",
                                 "curvature_comb_analysis", "deviation_analysis", "undercut_analysis", "cut_list", "3d_print"};
    QList<QAction*> model;
    for (RibbonTab* tab : m_modelTabs)
        for (RibbonGroup* g : tab->findChildren<RibbonGroup*>())
            actionsOf(g->menu(), model);
    QSet<QString> own;
    for (QAction* a : here)
        own.insert(a->objectName());
    for (QAction* a : model) {
        const QString id = a->objectName();
        if (id.isEmpty() || here.contains(a) || a->isCheckable() || looks.contains(id))
            continue;
        // An alias on another tab of a command an assembly has (Surface's Measure, ...).
        bool alias = false;
        for (const char* prefix : {"surface_", "mesh_", "sheet_metal_", "weldment_", "mold_"})
            alias = alias || (id.startsWith(QLatin1String(prefix)) && (own.contains(id.mid(int(qstrlen(prefix)))) || looks.contains(id.mid(int(qstrlen(prefix))))));
        if (!alias)
            m_partOnly.push_back(a);
    }
    for (QAction* a : findChildren<QAction*>())
        if (a->objectName() == "do_not_capture_design_history" || a->objectName() == "insert_derive")
            if (!m_partOnly.contains(a))
                m_partOnly.push_back(a);
}

void MainWindow::applyDocumentKind()
{
    const bool assembly = m_doc && m_doc->definition()->isAssembly();
    if (!m_assembleTab || (assembly == m_assemblyMode && m_ribbon->tabShown(m_assembleTab) == assembly))
        return;
    m_assemblyMode = assembly;
    for (RibbonTab* tab : m_modelTabs)
        m_ribbon->setTabShown(tab, !assembly);
    m_ribbon->setTabShown(m_assembleTab, assembly);
    for (QAction* a : m_partOnly)
        a->setEnabled(!assembly);
    // An assembly's own: a part's sketches are Create Sketch's.
    for (QAction* a : findChildren<QAction*>(QStringLiteral("reference_sketch")))
        a->setEnabled(assembly);
    if (assembly)
        m_ribbon->setCurrent(m_assembleTab);
    else if (m_ribbon->current() == m_assembleTab || !m_ribbon->tabShown(m_ribbon->current()))
        m_ribbon->setCurrent(m_solidTab);
    // Repeat may be a command this one hasn't.
    if (m_lastCommand && !m_lastCommand->isEnabled())
        m_lastCommand = nullptr;
}

void MainWindow::buildSketchTab()
{
    m_sketchTools = new QActionGroup(this);
    m_sketchTools->setExclusive(true);
    buildDrawingTab();
    m_sketchTab = m_ribbon->addTab(tr("Sketch"), true);

    // Linetypes (X, M): under Line in Create, in Select, and on the sketch palette.
    QAction* construction = commandId("construction", tr("Construction"), "construction", [this] {
        if (m_sketch)
            m_sketch->toggleConstruction();
    }, QKeySequence(Qt::Key_X));
    m_construction = construction;
    m_sketchActions.push_back(construction);
    construction->setEnabled(false);
    QAction* midline = commandId("midline", tr("Midline"), "midline", [this] {
        if (m_sketch)
            m_sketch->toggleCenterline();
    }, QKeySequence(Qt::Key_M), tr("Lines as midlines: distances across them are diameters"));
    m_centerline = midline;
    m_sketchActions.push_back(midline);
    midline->setEnabled(false);
    // A key changed (the dialog, a right-click): the sketch being edited takes it at once.
    connect(construction, &QAction::changed, this, [this] {
        if (m_sketch)
            m_sketch->setConstructionKey(m_construction->shortcut());
    });
    connect(midline, &QAction::changed, this, [this] {
        if (m_sketch)
            m_sketch->setCenterlineKey(m_centerline->shortcut());
    });
    RibbonGroup* create = m_sketchTab->addGroup(tr("Create"));
    QAction* line = sketchToolId("line", tr("Line"), "line", int(Tool::Line), QKeySequence(Qt::Key_L));
    QAction* rect2 = sketchToolId("2_point_rectangle", tr("2-Point Rectangle"), "rect", int(Tool::Rectangle), QKeySequence(Qt::Key_R));
    QAction* circle = sketchToolId("center_diameter_circle", tr("Center Diameter Circle"), "circle", int(Tool::Circle), QKeySequence(Qt::Key_C));
    QAction* arc3 = sketchToolId("3_point_arc", tr("3-Point Arc"), "arc3", int(Tool::Arc3));
    QAction* polygon = sketchToolId("inscribed_polygon", tr("Inscribed Polygon"), "polygon", int(Tool::Polygon));
    QAction* fitSpline = sketchToolId("fit_point_spline", tr("Fit Point Spline"), "spline", int(Tool::FitSpline));
    create->addBig(line);
    create->addMenu(sketchToolId("midpoint_line", tr("Midpoint Line"), "line-mid", int(Tool::MidpointLine)));
    {
        // SolidWorks' infinite line: through two clicks, construction, drawn on past them.
        QAction* inf = commandId("infinite_line", tr("Infinite Line"), "line", [this] {
            if (m_sketch)
                m_sketch->setInfiniteLine(true);
        });
        inf->setObjectName("infinite_line");
        inf->setCheckable(true);
        m_sketchTools->addAction(inf);
        m_sketchActions.push_back(inf);
        inf->setEnabled(false);
        create->addMenu(inf);
    }
    create->addMenu(construction);
    create->addMenu(midline);
    QMenu* rect = create->addSubmenu(tr("Rectangle"), "rect");
    rect->addAction(rect2);
    rect->addAction(sketchToolId("3_point_rectangle", tr("3-Point Rectangle"), "rect3", int(Tool::Rect3)));
    rect->addAction(sketchToolId("center_rectangle", tr("Center Rectangle"), "rect-center", int(Tool::CenterRectangle)));
    QMenu* circ = create->addSubmenu(tr("Circle"), "circle");
    circ->addAction(circle);
    circ->addAction(sketchToolId("2_point_circle", tr("2-Point Circle"), "circle2", int(Tool::Circle2)));
    circ->addAction(sketchToolId("3_point_circle", tr("3-Point Circle"), "circle3", int(Tool::Circle3)));
    circ->addAction(sketchToolId("2_tangent_circle", tr("2-Tangent Circle"), "circle-tangent", int(Tool::TangentCircle2)));
    circ->addAction(sketchToolId("3_tangent_circle", tr("3-Tangent Circle"), "circle-tangent", int(Tool::TangentCircle)));
    QMenu* arc = create->addSubmenu(tr("Arc"), "arc3");
    arc->addAction(arc3);
    arc->addAction(sketchToolId("center_point_arc", tr("Center Point Arc"), "arc-center", int(Tool::ArcCenter)));
    arc->addAction(sketchToolId("tangent_arc", tr("Tangent Arc"), "arc-tangent", int(Tool::TangentArc)));
    QMenu* poly = create->addSubmenu(tr("Polygon"), "polygon");
    poly->addAction(sketchToolId("circumscribed_polygon", tr("Circumscribed Polygon"), "polygon", int(Tool::CircumPolygon)));
    poly->addAction(polygon);
    poly->addAction(sketchToolId("edge_polygon", tr("Edge Polygon"), "polygon", int(Tool::EdgePolygon)));
    create->addMenu(sketchToolId("ellipse", tr("Ellipse"), "ellipse", int(Tool::Ellipse)));
    QMenu* slot = create->addSubmenu(tr("Slot"), "slot");
    slot->addAction(sketchToolId("center_to_center_slot", tr("Center to Center Slot"), "slot", int(Tool::Slot)));
    slot->addAction(sketchToolId("overall_slot", tr("Overall Slot"), "slot", int(Tool::SlotOverall)));
    slot->addAction(sketchToolId("center_point_slot", tr("Center Point Slot"), "slot", int(Tool::SlotCenter)));
    slot->addAction(sketchToolId("three_point_arc_slot", tr("Three Point Arc Slot"), "slot", int(Tool::SlotArc3)));
    slot->addAction(sketchToolId("center_point_arc_slot", tr("Center Point Arc Slot"), "slot", int(Tool::SlotArcCenter)));
    QMenu* spline = create->addSubmenu(tr("Spline"), "spline");
    spline->addAction(fitSpline);
    spline->addAction(sketchToolId("control_point_spline", tr("Control Point Spline"), "spline-cv", int(Tool::Spline)));
    create->addMenu(sketchToolId("conic_curve", tr("Conic Curve"), "conic", int(Tool::Conic)));
    create->addMenu(sketchToolId("point", tr("Point"), "point", int(Tool::Point), QKeySequence(Qt::Key_P)));
    create->addMenu(sketchToolId("text", tr("Text"), "text", int(Tool::Text)));
    create->addSeparator();
    create->addMenu(sketchToolId("mirror", tr("Mirror"), "mirror2d", int(Tool::Mirror)));
    create->addMenu(sketchToolId("circular_pattern", tr("Circular Pattern"), "pattern2d-circ", int(Tool::CircularPattern)));
    create->addMenu(sketchToolId("rectangular_pattern", tr("Rectangular Pattern"), "pattern2d-rect", int(Tool::RectangularPattern)));
    create->addSeparator();
    QMenu* project = create->addSubmenu(tr("Project / Include"), "project");
    project->addAction(sketchToolId("project", tr("Project"), "project", int(Tool::Project)));
    project->addAction(sketchToolId("intersect", tr("Intersect"), "intersect", int(Tool::Intersect)));
    create->addSeparator();
    create->addMenu(sketchToolId("sketch_dimension", tr("Sketch Dimension"), "dimension", int(Tool::Dimension), QKeySequence(Qt::Key_D)));
    create->addMenu(sketchToolId("path_length", tr("Path Length"), "path-length", int(Tool::PathLength)));
    // On the bar by default, as Fusion: line, rectangle, circle, arc, polygon, spline.
    for (QAction* a : {rect2, circle, arc3, polygon, fitSpline}) {
        create->addBig(a);
        create->menu()->removeAction(a);   // they are in their fly-outs
    }

    RibbonGroup* modify = m_sketchTab->addGroup(tr("Modify"));
    modify->addBig(sketchToolId("fillet", tr("Fillet"), "fillet2d", int(Tool::Fillet)));
    modify->addMenu(sketchToolId("chamfer", tr("Chamfer"), "chamfer2d", int(Tool::Chamfer)));
    modify->addBig(sketchToolId("trim", tr("Trim"), "trim", int(Tool::Trim), QKeySequence(Qt::Key_T)));
    modify->addMenu(sketchToolId("extend", tr("Extend"), "extend", int(Tool::Extend)));
    modify->addMenu(sketchToolId("break", tr("Break"), "break", int(Tool::Break)));
    modify->addMenu(sketchToolId("sketch_scale", tr("Sketch Scale"), "scale2d", int(Tool::Scale)));
    modify->addBig(sketchToolId("offset", tr("Offset"), "offset2d", int(Tool::Offset), QKeySequence(Qt::Key_O)));
    modify->addSeparator();
    modify->addMenu(sketchToolId("move_copy", tr("Move/Copy"), "move2d", int(Tool::Move)));   // M is Midline's
    modify->addMenu(sketchToolId("copy", tr("Copy"), "copy2d", int(Tool::Copy)));
    modify->addMenu(sketchToolId("rotate", tr("Rotate"), "rotate2d", int(Tool::Rotate)));
    modify->addSeparator();
    modify->addMenu(commandId("change_parameters", tr("Change Parameters"), "params", [this] { showParameters(); }));

    RibbonGroup* cons = m_sketchTab->addGroup(tr("Constraints"));
    // As Fusion's bar: the constraints in one row of full-size icons (the rarer ones in the
    // dropdown; right-click pins any of them).
    for (QAction* a : {sketchToolId("coincident", tr("Coincident"), "c-coincident", int(Tool::Coincident)),
                       sketchToolId("collinear", tr("Collinear"), "c-collinear", int(Tool::Collinear)),
                       sketchToolId("concentric", tr("Concentric"), "c-concentric", int(Tool::Concentric)),
                       sketchToolId("midpoint", tr("Midpoint"), "c-midpoint", int(Tool::Midpoint)),
                       sketchToolId("fix_unfix", tr("Fix/Unfix"), "c-fix", int(Tool::Fix)),
                       sketchToolId("parallel", tr("Parallel"), "c-parallel", int(Tool::Parallel)),
                       sketchToolId("perpendicular", tr("Perpendicular"), "c-perpendicular", int(Tool::Perpendicular)),
                       sketchToolId("horizontal_vertical", tr("Horizontal/Vertical"), "c-hv", int(Tool::HorizontalVertical)),
                       sketchToolId("tangent", tr("Tangent"), "c-tangent", int(Tool::Tangent)),
                       sketchToolId("equal", tr("Equal"), "c-equal", int(Tool::Equal))})
        cons->addBig(a);
    cons->addMenu(sketchToolId("curvature", tr("Curvature"), "c-curvature", int(Tool::Curvature)));
    cons->addMenu(sketchToolId("pierce", tr("Pierce"), "c-pierce", int(Tool::Pierce)));
    cons->addMenu(sketchToolId("equal_length", tr("Equal Curve Length"), "c-equal-length", int(Tool::EqualLength)));
    cons->addMenu(sketchToolId("symmetric", tr("Symmetric"), "c-symmetric", int(Tool::Symmetric)));

    RibbonGroup* inspect = m_sketchTab->addGroup(tr("Inspect"));
    inspect->addBig(commandId("measure", tr("Measure"), "measure", [this] { startTool<MeasureTool>(); }));
    RibbonGroup* insert = m_sketchTab->addGroup(tr("Insert"));
    insert->addBig(commandId("insert_dxf", tr("Insert DXF"), "insert-dxf"));
    insert->addMenu(commandId("insert_svg", tr("Insert SVG"), "insert-svg"));
    insert->addBig(commandId("canvas", tr("Canvas"), "canvas"));
    RibbonGroup* select = m_sketchTab->addGroup(tr("Select"));
    select->addBig(sketchToolId("select", tr("Select"), "select", int(Tool::Select)));
    select->addSeparator();
    select->addMenu(m_construction);
    select->addMenu(m_centerline);
    RibbonGroup* finish = m_sketchTab->addGroup(tr("Finish Sketch"));
    finish->setFinishStyle();
    finish->addBig(commandId("finish_sketch", tr("Finish Sketch"), "finish", [this] { finishSketch(); }));
    m_sketchTab->finish();
}

// ---- The canvas and what floats on it -------------------------------------------------------

QMenu* MainWindow::buildDisplayMenu()
{
    auto* menu = new QMenu(this);
    menu->setObjectName("display");
    QMenu* style = menu->addMenu(theme::icon("box"), tr("Visual Style"));
    style->setObjectName("display:visual_style");
    auto* visualGroup = new QActionGroup(this);
    const QString savedStyle = QSettings().value("view/visualStyle", "visible_edges").toString();
    const std::tuple<const char*, QString, cc::render::VisualStyle> visualStyles[] = {
        {"shaded", tr("Shaded"), cc::render::VisualStyle::Shaded},
        {"hidden_edges", tr("Shaded with Hidden Edges"), cc::render::VisualStyle::HiddenEdges},
        {"visible_edges", tr("Shaded with Visible Edges Only"), cc::render::VisualStyle::VisibleEdges},
        {"wireframe", tr("Wireframe"), cc::render::VisualStyle::Wireframe}};
    for (const auto& [key, label, value] : visualStyles) {
        QAction* a = style->addAction(label);
        QString actionKey = label.toLower();
        actionKey.replace(QRegularExpression("[^a-z0-9]+"), "_");
        a->setObjectName("action/display/visual_style/" + actionKey);
        a->setCheckable(true);
        visualGroup->addAction(a);
        const QString setting = QString::fromLatin1(key);
        connect(a, &QAction::triggered, this, [this, setting, value] {
            m_viewport->view()->setVisualStyle(value);
            QSettings().setValue("view/visualStyle", setting);
        });
        if (setting == savedStyle) {
            a->setChecked(true);
            m_viewport->view()->setVisualStyle(value);
        }
    }
    QMenu* env = menu->addMenu(theme::icon("sphere"), tr("Environment"));
    auto* environments = new QActionGroup(this);
    for (const auto& [key, label] : {std::pair{"photo_booth", tr("Photo Booth")},
                                    std::pair{"solid", tr("Solid Background")}}) {
        auto* action = env->addAction(label);
        action->setCheckable(true);
        environments->addAction(action);
        const QString setting = QString::fromLatin1(key);
        action->setChecked(QSettings().value("view/environment", "photo_booth").toString() == setting);
        connect(action, &QAction::triggered, this, [this, setting] {
            QSettings().setValue("view/environment", setting);
            m_viewport->setBackground(setting == "solid" ? theme::pal().canvasBottom : theme::pal().canvasTop,
                                      theme::pal().canvasBottom);
            for (auto* panel : m_viewport->findChildren<CanvasPanel*>())
                panel->update();
        });
        if (action->isChecked())
            m_viewport->setBackground(setting == "solid" ? theme::pal().canvasBottom : theme::pal().canvasTop,
                                      theme::pal().canvasBottom);
    }
    QMenu* camera = menu->addMenu(theme::icon("views"), tr("Camera"));
    auto* camGroup = new QActionGroup(this);
    QAction* ortho = camera->addAction(tr("Orthographic"));
    QAction* persp = camera->addAction(tr("Perspective"));
    for (QAction* a : {ortho, persp}) {
        a->setCheckable(true);
        camGroup->addAction(a);
    }
    // Orthographic by default (as engineering drawings read); the choice is remembered.
    const bool orthoSaved = QSettings().value("view/camera", "orthographic").toString() != "perspective";
    (orthoSaved ? ortho : persp)->setChecked(true);
    m_viewport->setOrthographic(orthoSaved);
    connect(ortho, &QAction::triggered, this, [this] {
        m_viewport->setOrthographic(true);
        QSettings().setValue("view/camera", "orthographic");
    });
    connect(persp, &QAction::triggered, this, [this] {
        m_viewport->setOrthographic(false);
        QSettings().setValue("view/camera", "perspective");
    });

    // Navigation, remembered between sessions.
    QMenu* nav = menu->addMenu(theme::icon("orbit"), tr("Navigation"));
    auto* navGroup = new QActionGroup(this);
    const QString saved = QSettings().value("view/navigation", "solidworks").toString();
    const std::pair<QString, cc::render::NavigationStyle> styles[] = {
        {"solidworks", cc::render::NavigationStyle::SolidWorks},
        {"fusion", cc::render::NavigationStyle::Fusion},
    };
    for (const auto& [key, st] : styles) {
        QAction* a = nav->addAction(key == "solidworks" ? tr("SolidWorks (middle: orbit, Ctrl: pan, Shift: zoom)")
                                                         : tr("Fusion (middle: pan, Shift: orbit)"));
        a->setCheckable(true);
        navGroup->addAction(a);
        const auto styleCopy = st;
        const QString keyCopy = key;
        connect(a, &QAction::triggered, this, [this, styleCopy, keyCopy] {
            m_viewport->setNavigationStyle(styleCopy);
            QSettings().setValue("view/navigation", keyCopy);
        });
        if (key == saved) {
            a->setChecked(true);
            m_viewport->setNavigationStyle(st);
        }
    }
    // The ground grid (Fusion's layout grid) and the sketch focus (the model standing back while a sketch is edited), both
    // on by default and remembered.
    menu->addSeparator();
    m_layoutGrid = menu->addAction(theme::icon("grid"), tr("Layout Grid"));
    m_layoutGrid->setObjectName("layout_grid");
    m_layoutGrid->setCheckable(true);
    m_layoutGrid->setChecked(QSettings().value("view/layoutGrid", true).toBool());
    connect(m_layoutGrid, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue("view/layoutGrid", on);
        updateOrigin();
    });
    QAction* focus = menu->addAction(tr("Fade the Model While Sketching"));
    focus->setObjectName("sketch_focus");
    focus->setCheckable(true);
    focus->setChecked(QSettings().value("view/sketchFocus", true).toBool());
    connect(focus, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue("view/sketchFocus", on);
        refreshNow();
    });
    menu->addSeparator();
    menu->addAction(commandId("fit", tr("Fit"), "fit", [this] { m_viewport->fitAll(); }, QKeySequence(Qt::Key_F6)));
    menu->addAction(commandId("home", tr("Home"), "home", [this] { m_viewport->homeView(); }, QKeySequence(Qt::Key_Home)));
    menu->addSeparator();
    // V uses whole-component picks in assemblies; explicit body picks retain body visibility.
    menu->addAction(commandId("toggle_visibility", tr("Toggle Visibility"), "eye", [this] { toggleVisibilityUnderCursor(); }, QKeySequence(Qt::Key_V),
                            tr("Hides the component or body under the cursor, or the selection")));
    menu->addAction(commandId("show_all_bodies", tr("Show All Bodies"), "eye", [this] { showAllBodies(); }, QKeySequence(Qt::SHIFT | Qt::Key_V),
                            tr("Every hidden body shown again")));
    menu->addSeparator();
    menu->addAction(commandId("frame_statistics", tr("Frame Statistics"), "display", [this] {
        const auto& s = m_viewport->stats();
        showStatus(tr("%1  |  %2/%3 objects  |  %4 k tris  |  %5 draws  |  cpu %6 ms")
                       .arg(m_viewport->backendName())
                       .arg(s.objects)
                       .arg(s.totalObjects)
                       .arg(double(s.triangles) / 1000.0, 0, 'f', 1)
                       .arg(s.drawCalls)
                       .arg(s.cpuMs, 0, 'f', 3),
                   10000);
    }));
    menu->addAction(commandId("benchmark_600_frames_", tr("Benchmark (600 frames)"), "display", [this] { m_viewport->startBenchmark(600); }));
    connect(m_viewport, &cc::render::Viewport::benchmarkFinished, this, [this](double avgMs, double worstMs, double cpuMs) {
        showStatus(tr("Benchmark: %1 fps avg (%2 ms), worst %3 ms, CPU %4 ms/frame")
                       .arg(1000.0 / avgMs, 0, 'f', 0)
                       .arg(avgMs, 0, 'f', 2)
                       .arg(worstMs, 0, 'f', 2)
                       .arg(cpuMs, 0, 'f', 3),
                   15000);
    });
    return menu;
}

void MainWindow::buildCanvas()
{
    for (int i = 0; i < 4; ++i)
        if (auto* pane = m_viewport->pane(i)) pane->setCursorFactory(theme::cursor);
    connect(m_viewport, &cc::render::Viewport::activeViewChanged, this, [this] {
        m_viewport->view()->setCursorFactory(theme::cursor);
    });
    m_browser = new BrowserPanel(m_viewport);
    m_cube = new ViewCube(m_viewport);
    m_jog = new JointJog({m_viewport, [this] { return m_doc; }, [this] { return m_last; }, [this](const QString& m) { showStatus(m, 4000); }});
    m_viewport->view()->setReferenceInput(this);
    connect(m_viewport->view(), &cc::render::ViewWindow::selectionChanged, this, [this] {
        if (m_pickingSketchPlane)
            sketchPlanePicked();
        m_jogTimeline.clear();   // (a click in the view: what the timeline picked is done with)
        updateQuickMeasure();
        // The browser's rows for what's selected (Fusion's): a body, or the body a face / edge / vertex is of; a sketch for its curves.
        std::vector<std::string> objects;
        for (const auto& s : m_viewport->scene().selection)
            objects.push_back(s.object);
        // Whole-part clicks keep the part rows selected, including Shift / Ctrl selections of several parts.
        std::vector<std::string> parts;
        for (const auto& part : m_viewport->view()->selectedParts())
            parts.push_back(part.key);
        m_browser->showSelected(objects, m_viewport->view()->referenceSelection(), parts);
    });
    // A click on a body in an assembly: the whole lowest-level part file it came from (a part file of a rigidly
    // inserted sub-assembly, however deep; else the occurrence placing it), its row selected in the browser.
    m_viewport->view()->setPartPicker([this](const std::string& object) {
        const auto [key, bodies] = m_browser->partOf(object);
        return cc::render::ViewWindow::PartSelection{key, bodies, m_browser->partPending(object)};
    });
    connect(m_browser, &BrowserPanel::partTreesChanged, m_viewport->view(), &cc::render::ViewWindow::retryPartPick);
    connect(m_browser, &BrowserPanel::selectBodies, this, [this](const std::vector<std::string>& objects, const std::string& key) {
        m_viewport->view()->selectPart({key, objects});
    });
    connect(m_browser, &BrowserPanel::bodyClicked, this, [this](const std::string& object) {
        if (m_feature)
            m_feature->pickBody(object);
    });
    // A joint's row in the browser's Joints folder: its jog handles, as its glyph clicked.
    connect(m_browser, &BrowserPanel::jointClicked, this, [this](const std::string& feature) {
        if (!m_last || !m_last->assembly)
            return;
        std::string key;
        for (const cc::doc::AssemblyJoint& j : m_last->assembly->joints)
            if (j.feature == feature && (key.empty() || j.prefix.empty()))
                key = j.key;
        if (key.empty())
            return;   // (suppressed, rolled back, or one that can't hold: no handles)
        m_viewport->scene().selection.clear();
        m_viewport->view()->setReferenceSelection({"joint:" + key});
        m_browser->showSelected({}, {"joint:" + key}); // keep the row selected when a lock refreshes the browser
        m_viewport->sceneChanged();
        m_jogTimeline.clear();
        updateReference();
        updateQuickMeasure();
    });
    connect(m_browser, &BrowserPanel::suppressFeature, this,
            [this](const std::string& id, bool on) { op("feature.suppress", {{"feature", id}, {"suppressed", on}}); });
    connect(m_browser, &BrowserPanel::lockJoint, this,
            [this](const std::string& id, bool locked) { op("joint.lock", {{"joint", id}, {"locked", locked}}); });
    connect(m_browser, &BrowserPanel::driveJoint, this, [this](const std::string& id) {
        const auto f = m_doc ? m_doc->definition()->feature(id) : nullptr;
        if (f && f->data.value("locked", false)) {
            showStatus(tr("%1 is locked: unlock it to move it").arg(QString::fromStdString(f->name)), 6000);
            return;
        }
        startTool<DriveTool>();
        if (auto* joint = m_viewport->findChild<QComboBox*>(QStringLiteral("drive:joint")))
            if (const int at = joint->findData(QString::fromStdString(id)); at >= 0)
                joint->setCurrentIndex(at);
    });
    connect(m_viewport->view(), &cc::render::ViewWindow::contextPressed, this,
            [this](QPoint global, QPointF logical) { showMarkingMenu(global, logical); });
    connect(m_viewport->view(), &cc::render::ViewWindow::selectOtherRequested, this,
            [this](QPoint global, QPointF logical) { showSelectOther(global, logical); });
    connect(m_viewport->view(), &cc::render::ViewWindow::contextMoved, this, [this](QPoint global) {
        if (m_marking)
            m_marking->track(global);
    });
    connect(m_viewport->view(), &cc::render::ViewWindow::contextReleased, this, [this](QPoint global) {
        if (m_marking)
            m_marking->released(global);
    });
    connect(m_viewport->view(), &cc::render::ViewWindow::meshesRefined, this, [this] {
        if (!m_previewShown) updatePictures(m_last);
    });
    connect(m_viewport->view(), &cc::render::ViewWindow::capturePreparing, this, &MainWindow::finishPictures);
    connect(m_viewport->view(), &cc::render::ViewWindow::cameraChanged, this, [this] {
        if (m_jog)
            m_jog->refresh();   // (a fixed size on screen)
        // The origin keeps its size on screen: resized for every view, also while picking a
        // sketch plane or while a dialog or tool shows it for picking (whatever the browser says).
        if (m_pickingSketchPlane || m_dialogOrigin || m_toolPlanes) {
            updateOrigin();
            return;
        }
        for (const char* k : {"origin:O", "origin:X", "origin:Y", "origin:Z", "origin:XY", "origin:XZ", "origin:YZ"})
            if (m_browser && m_browser->isShown(k)) {
                updateOrigin();
                return;
            }
    });
    QMenu* displayMenu = buildDisplayMenu();
    // The browser's Show All Bodies (its header's eye, the Bodies row's menu) is the command's, Shift+V's.
    if (QAction* all = findChild<QAction*>(QStringLiteral("show_all_bodies")))
        connect(m_browser, &BrowserPanel::showAllBodiesRequested, all, &QAction::trigger);
    m_snapGrid = new QAction(tr("Snap to Grid"), this);
    m_snapGrid->setObjectName("snap_to_grid");
    m_snapGrid->setCheckable(true);
    m_snapGrid->setChecked(QSettings().value("sketch/snapGrid", true).toBool());
    m_snapGrid->setStatusTip(tr("Snap new sketch points to the visible sketch grid"));
    addAction(m_snapGrid);
    m_nav = new NavBar(m_viewport, displayMenu, m_layoutGrid, m_snapGrid);
    m_palette = new SketchPalette(m_viewport);
    m_palette->hide();
    m_prompt = new PromptLine(m_viewport);
    m_quickMeasure = new QuickMeasure(m_viewport);
    m_board = new ProgressBoard(m_viewport);
    connect(m_board, &ProgressBoard::disregardClicked, this, [this](const QString& key) {
        if (key.startsWith("feature:"))
            emit m_timeline->disregardWarning(key.mid(8).toStdString(), true);   // (as the timeline's menu does)
    });
    connect(m_board, &ProgressBoard::dismissed, this, [this](const QString& key) {
        // A warning's x: off the board while it reads the same (it still shows amber on the timeline).
        if (!key.startsWith("feature:") || !m_last || !m_last->definition)
            return;
        for (size_t i = 0; i < m_last->records.size() && i < m_last->definition->features.size(); ++i)
            if ("feature:" + m_last->definition->features[i]->id == key.toStdString() &&
                m_last->records[i].status == cc::doc::FeatureRecord::Status::Warning && !m_last->records[i].messages.empty())
                m_dismissedWarnings.insert(key + '\n' + tr("%1: %2").arg(QString::fromStdString(m_last->definition->features[i]->name),
                                                                       QString::fromStdString(m_last->records[i].messages.front())));
    });
    connect(m_board, &ProgressBoard::flagClicked, this, [this](const QString& key) {
        if (key.startsWith("feature:"))
            editFeature(key.mid(8).toStdString());   // (its dialog: put it right there)
        if (const auto it = m_changeFlags.find(key); it != m_changeFlags.end() && !key.startsWith("feature:")) {
            const std::string feature = it->second;
            m_board->unflag(key);   // (seen)
            m_changeFlags.erase(it);
            if (!feature.empty())
                editFeature(feature);
        }
    });

    connect(m_browser, &BrowserPanel::editSketch, this, [this](const std::string& id) { editSketch(id); });
    // A sketch clicked in the browser while Extrude is open (SolidCraft's): its profiles.
    connect(m_browser, &BrowserPanel::sketchClicked, this, [this](const std::string& id) {
        if (m_sketch && m_sketch->projectSketch(id))
            return;
        if (m_feature)
            m_feature->timelinePicked({id}, false);
    });
    connect(m_browser, &BrowserPanel::visibilityChanged, this, [this] {
        if (m_last)
            onResult(m_last);
    });
    connect(m_browser, &BrowserPanel::renameFeature, this,
            [this](const std::string& id, const QString& n) { op("feature.rename", {{"feature", id}, {"name", n.toStdString()}}); });
    connect(m_browser, &BrowserPanel::renameBody, this,
            [this](const std::string& id, const QString& n) { op("body.rename", {{"body", id}, {"name", n.toStdString()}}); });
    connect(m_browser, &BrowserPanel::renameDocument, this,
            [this](const QString& n) { op("doc.rename", {{"name", n.toStdString()}}); });
    connect(m_browser, &BrowserPanel::activateComponent, this, [this](const std::string& c) { op("component.activate", {{"component", c}}); });
    connect(m_browser, &BrowserPanel::newComponent, this, [this](const std::string& parent) {
        op("component.create", {{"parent", parent}, {"activate", true}});
    });
    connect(m_browser, &BrowserPanel::renameOccurrence, this,
            [this](const std::string& path, const QString& n) { op("occurrence.rename", {{"occurrence", path}, {"name", n.toStdString()}}); });
    connect(m_browser, &BrowserPanel::groundOccurrence, this,
            [this](const std::string& path, bool on) { op("occurrence.ground", {{"occurrence", path}, {"grounded", on}}); });
    connect(m_browser, &BrowserPanel::copyOccurrence, this,
            [this](const std::string& path) { op("occurrence.copy", {{"occurrence", path}}); });
    connect(m_browser, &BrowserPanel::deleteOccurrence, this,
            [this](const std::string& path) { op("occurrence.delete", {{"occurrence", path}}); });
    connect(m_browser, &BrowserPanel::replaceOccurrence, this, [this](const std::string& path) { replaceComponent(path); });
    connect(m_browser, &BrowserPanel::mirrorOccurrence, this, [this](const std::string& path) { mirrorComponent(path); });
    connect(m_browser, &BrowserPanel::activatePose, this, [this](const std::string& name) { activatePose(name); });
    connect(m_browser, &BrowserPanel::savePose, this, [this](const std::string& name) { savePose(name); });
    connect(m_browser, &BrowserPanel::renamePose, this, [this](const std::string& name, const QString& to) {
        if (to.toStdString() != name)
            op("pose.rename", {{"name", name}, {"to", to.toStdString()}});
    });
    connect(m_browser, &BrowserPanel::deletePose, this, [this](const std::string& name) {
        if (op("pose.delete", {{"name", name}}) != nullptr)
            showStatus(tr("Pose %1 deleted").arg(QString::fromStdString(name)), 4000);
    });
    connect(m_browser, &BrowserPanel::editSection, this, [this](const std::string& id) { startSection(id); });
    connect(m_browser, &BrowserPanel::editFeature, this, [this](const std::string& id) { editFeature(id); });
    connect(m_browser, &BrowserPanel::openDesign, this, [this](const QString& path) { openPath(path); });
    connect(m_browser, &BrowserPanel::updateReference, this, [this](const std::string& ref) { updateReferenceFromBrowser(ref); });
    connect(m_browser, &BrowserPanel::commandOnBody, this, [this](const QString& command, const std::string& body) {
        auto& scene = m_viewport->scene();
        if (command == QLatin1String("create_components_from_bodies")) {
            // Fusion's: the bodies selected, if the one clicked is among them, else that one; each
            // into a component of its own (named after it), in one undo step.
            std::vector<std::string> ids;
            bool among = false;
            for (const auto& it : scene.selection)
                if (it.kind == cc::render::PickKind::Body || it.kind == cc::render::PickKind::Face) {
                    const std::string plain = it.object.substr(0, it.object.find('@'));
                    if (std::find(ids.begin(), ids.end(), plain) == ids.end())
                        ids.push_back(plain);
                    among = among || it.object == body;
                }
            if (!among)
                ids = {body.substr(0, body.find('@'))};
            if (!op("component.from_bodies", {{"bodies", ids}}).is_null()) {
                scene.selection.clear();
                showStatus(tr("%n component(s) made from bodies  (Ctrl+Z undoes)", nullptr, int(ids.size())), 6000);
            }
            return;
        }
        // As if it were picked first: what a dialog was given selected, it takes.
        scene.selection = {cc::render::SelectionItem{body, cc::render::PickKind::Body, -1}};
        if (command == QLatin1String("surface_thicken") && m_last && m_last->finalState)
            if (const auto* source = m_last->finalState->body(body)) {
                scene.selection.clear();
                const auto topology = source->topology();
                for (int i = 0; i < topology->faces.Extent(); ++i)
                    scene.selection.push_back({body, cc::render::PickKind::Face, i});
            }
        m_viewport->view()->requestUpdate();
        if (command == QLatin1String("remove")) {
            const std::string plain = body.substr(0, body.find('@'));
            op("feature.add", {{"type", "remove"}, {"data", {{"bodies", cc::doc::Json::array({plain})}}}});
            scene.selection.clear();
            return;
        }
        for (QAction* a : findChildren<QAction*>(command))
            if (a->isEnabled() && !a->property("pending").toBool()) {
                a->trigger();
                return;
            }
        showStatus(tr("Nothing here does that yet"), 4000);
    });
    connect(m_browser, &BrowserPanel::isolate, this, [this](const std::string& body) {
        // Every other body hidden for now, as Fusion's Isolate; Exit Isolate shows them all again. (The view's, not the design's.)
        m_isolated = body;
        m_browser->setIsolated(body);
        if (m_last)
            m_viewport->setScene(sceneObjects(m_last), false);
        showStatus(body.empty() ? tr("Everything shown again") : tr("Isolated: right-click it again to exit"), 4000);
    });
    connect(m_browser, &BrowserPanel::deleteSection, this, [this](const std::string& id) { op("section.delete", {{"section", id}}); });
    connect(m_browser, &BrowserPanel::renameSection, this,
            [this](const std::string& id, const QString& n) { op("section.edit", {{"section", id}, {"name", n.toStdString()}}); });
    connect(m_browser, &BrowserPanel::deleteFeature, this, [this](const std::string& id) {
        if (m_sketch && m_sketch->featureId() == id)
            finishSketch();
        op("feature.delete", {{"feature", id}});
    });
    connect(m_browser, &BrowserPanel::bodyOpacity, this,
            [this](const std::string& id, double o) {
                const auto& known = m_doc->definition()->bodyOpacity;
                const auto was = known.find(id);
                if (std::abs((was == known.end() ? 1.0 : was->second) - o) > 1e-9)
                    op("body.opacity", {{"body", id}, {"opacity", o}});
            });
    connect(m_browser, &BrowserPanel::createFolder, this, [this](const QString& kind, const QString& parent) {
        cc::doc::Json args = {{"kind", kind.toStdString()}};
        if (!parent.isEmpty())
            args["parent"] = parent.toStdString();
        const cc::doc::Json r = op("folder.create", args);
        if (r.is_object() && r.contains("id")) {
            m_browser->renameWhenShown(r["id"].get<std::string>());
            refreshNow();
        }
    });
    connect(m_browser, &BrowserPanel::renameFolder, this, [this](const QString& id, const QString& name) {
        op("folder.rename", {{"folder", id.toStdString()}, {"name", name.toStdString()}});
    });
    connect(m_browser, &BrowserPanel::deleteFolder, this,
            [this](const QString& id) { op("folder.delete", {{"folder", id.toStdString()}}); });
    connect(m_browser, &BrowserPanel::moveToFolder, this, [this](const QStringList& keys, const QString& folder) {
        cc::doc::Json items = cc::doc::Json::array();
        for (const QString& k : keys)
            items.push_back(k.toStdString());
        op("folder.move", {{"items", items}, {"folder", folder.toStdString()}});
    });

    connect(m_nav, &NavBar::lookAt, this, [this] {
        if (m_sketch)
            m_sketch->lookAt();
        else
            m_viewport->setView("top");
    });
    connect(m_nav, &NavBar::hint, this, [this](const QString& m) { showStatus(m, 4000); });

    m_palette->setLinetypeActions(m_construction, m_centerline);
    connect(m_palette, &SketchPalette::centerline, this, [this] {
        if (m_sketch)
            m_sketch->toggleCenterline();
    });
    connect(m_palette, &SketchPalette::construction, this, [this] {
        if (m_sketch)
            m_sketch->toggleConstruction();
    });
    connect(m_palette, &SketchPalette::lookAt, this, [this] {
        if (m_sketch)
            m_sketch->lookAt();
    });
    connect(m_snapGrid, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue("sketch/snapGrid", on);
        if (!m_sketch)
            return;
        auto d = m_sketch->display();
        d.snap = on;
        m_sketch->setDisplay(d);
        m_palette->setValues(d.points, d.dimensions, d.constraints, d.projected, d.profiles, d.grid, d.snap);
    });
    connect(m_palette, &SketchPalette::displayChanged, this,
            [this](bool pts, bool dims, bool cons, bool proj, bool prof, bool grid, bool snap) {
                QSettings().setValue("sketch/snapGrid", snap);
                {
                    const QSignalBlocker block(m_snapGrid);
                    m_snapGrid->setChecked(snap);
                }
                if (m_sketch)
                    m_sketch->setDisplay({pts, dims, cons, proj, prof, grid, snap});
            });
    connect(m_palette, &SketchPalette::finish, this, [this] { finishSketch(); });
}

// ---- Documents ------------------------------------------------------------------------------

void MainWindow::saveNamedView(const std::string& name)
{
    if (!m_doc)
        return;
    const auto& camera = m_viewport->camera();
    const QVector3D t = camera.target();
    op("view.save", {{"name", name}, {"target", {double(t.x()), double(t.y()), double(t.z())}}, {"yaw", double(camera.yaw())}, {"pitch", double(camera.pitch())}, {"distance", double(camera.distance())}});
}

bool MainWindow::restoreNamedView(const std::string& name)
{
    if (!m_doc)
        return false;
    for (const cc::doc::NamedView& v : m_doc->definition()->namedViews)
        if (v.name == name) {
            cc::render::Camera goal = m_viewport->camera();
            goal.setPose(QVector3D(float(v.target[0]), float(v.target[1]), float(v.target[2])), float(v.distance), float(v.yaw), float(v.pitch));
            m_viewport->flyTo(goal);
            return true;
        }
    return false;
}

void MainWindow::buildDrawingTab()
{
    using Tool = DrawingPanel::Tool;
    m_drawingTab = m_ribbon->addTab(tr("Drawing"), true);
    const auto toolCommand = [this](const QString& text, const char* icon, Tool tool) {
        return command(text, icon, [this, tool] { m_drawing->setTool(tool); });
    };
    RibbonGroup* views = m_drawingTab->addGroup(tr("Views"));
    views->addBig(toolCommand(tr("Base View"), "drawing-base", Tool::Base));
    views->addBig(toolCommand(tr("Projected View"), "drawing-projected", Tool::Projected));
    views->addBig(toolCommand(tr("Section View"), "drawing-section", Tool::Section));
    views->addBig(toolCommand(tr("Detail View"), "drawing-detail", Tool::Detail));
    RibbonGroup* annotate = m_drawingTab->addGroup(tr("Annotate"));
    annotate->addBig(toolCommand(tr("Smart Dimension"), "drawing-dimension", Tool::Dimension));
    annotate->addBig(commandId("overall_dimensions", tr("Overall Dimensions"), "drawing-overall", [this] { m_drawing->overallDimensions(); }));
    annotate->addBig(toolCommand(tr("Note"), "drawing-note", Tool::Note));
    annotate->addBig(toolCommand(tr("Balloon"), "drawing-balloon", Tool::Balloon));
    annotate->addBig(commandId("bill_of_materials", tr("Bill of Materials"), "drawing-bom", [this] { m_drawing->toggleBom(); }));
    RibbonGroup* sheet = m_drawingTab->addGroup(tr("Sheet"));
    sheet->addBig(toolCommand(tr("Title Block"), "drawing-title", Tool::Title));
    sheet->addBig(toolCommand(tr("Sheet Settings"), "gear", Tool::Settings));
    RibbonGroup* out = m_drawingTab->addGroup(tr("Export"));
    out->addBig(commandId("export_pdf", tr("Export PDF"), "drawing-pdf", [this] { m_drawing->exportSheet("pdf"); }));
    out->addBig(commandId("export_dxf", tr("Export DXF"), "drawing-pdf", [this] { m_drawing->exportSheet("dxf"); }));
    out->addBig(commandId("export_svg", tr("Export SVG"), "drawing-pdf", [this] { m_drawing->exportSheet("svg"); }));
    RibbonGroup* finish = m_drawingTab->addGroup(tr("Finish"));
    finish->addBig(commandId("close_drawing", tr("Close Drawing"), "finish", [this] { closeDrawing(); }));
    m_drawingTab->finish();
}

void MainWindow::openDrawing(const std::string& sheet)
{
    if (!m_doc)
        newDocument();
    endFeature();
    finishSketch();
    endTool();
    m_viewport->hide();
    m_timeline->hide();
    m_drawing->show();
    m_ribbon->setContextual(m_drawingTab, true);
    m_drawing->open(sheet);
    updateJog();
}

void MainWindow::closeDrawing()
{
    if (!m_drawing->isVisible())
        return;
    m_drawing->hide();
    m_ribbon->setContextual(m_drawingTab, false);
    m_viewport->show();
    m_timeline->show();
    updateJog();
}

std::shared_ptr<cc::kernel::MeshDiskCache> MainWindow::meshDiskCache()
{
    static auto disk = std::make_shared<cc::kernel::MeshDiskCache>();
    return disk;
}

void MainWindow::registerDocument(const std::shared_ptr<cc::doc::Document>& doc)
{
    if (!doc)
        return;
    doc->setMainOwned();
    if (std::find(m_shown.begin(), m_shown.end(), doc) == m_shown.end()) {
        m_shown.push_back(doc);
        rememberRecentFile(QString::fromStdString(doc->path().string()));
    }
    // Tessellations are cached on disk too, shared by every document.
    doc->setMeshDiskCache(meshDiskCache());
    if (doc->journalPath().empty()) {
        // A journal of its own: not another tab's (the same file opened twice has the same uuid: one's discard couldn't
        // remove a file the other held open, and it came back every start), nor one left by a crash that's still to be
        // recovered (its unsaved work was overwritten when the session reopened that file first).
        const std::filesystem::path dir = cc::doc::Document::defaultRecoveryDir();
        const std::string uuid = doc->definition()->uuid;
        std::filesystem::path journal = dir / (uuid + ".journal");
        const auto taken = [&](const std::filesystem::path& p) {
            for (const auto& d : m_shown)
                if (d != doc && d->journalPath() == p)
                    return true;
            std::error_code ec;
            return std::filesystem::exists(p, ec);
        };
        for (int n = 2; taken(journal) && n < 1000; ++n)
            journal = dir / (uuid + "-" + std::to_string(n) + ".journal");
        doc->startJournal(journal);
    }
    persistSession();
}

void MainWindow::setDocument(std::shared_ptr<cc::doc::Document> doc, bool keepEmpty)
{
    if (m_spaceMouse) m_spaceMouse->cancel();
    if (!doc || doc == m_doc)
        return;
    if (auto* owner = documentPane(doc.get()); owner && owner != this) {
        owner->setDocument(doc, keepEmpty);
        return;
    }
    if (m_scriptViewDepth) {
        protectScriptDocument(doc);
        m_workspaceRoot->m_scriptDocument = doc;
    }
    doc->setMainOwned();   // (the window's from now on: a script's changes to it are carried to this thread)
    closeDrawing();
    endFeature();
    finishSketch();
    stopPlaying();
    endTool();
    const bool isNew = std::find(m_shown.begin(), m_shown.end(), doc) == m_shown.end();
    size_t insertAt = m_shown.size();
    if (m_doc) {
        // What's kept for when it's shown again.
        saveDocumentView();
        m_doc->setResultCallback(nullptr);
        m_doc->setAssemblyListener(nullptr);
        // A tab nobody touched gives way to what's opened next.
        const cc::doc::Definition& def = *m_doc->definition();
        const auto at = std::find(m_shown.begin(), m_shown.end(), m_doc);
        if (isNew && !keepEmpty && (!scriptProtects(m_doc.get()) || m_scriptViewDepth || m_workspaceRoot->m_scriptDocument == doc) &&
            at != m_shown.end() && !m_doc->modified() && m_doc->path().empty() && def.features.empty() && def.params.all().empty()) {
            insertAt = size_t(at - m_shown.begin());
            // Startup recovery can replace the untouched placeholder before an entry first accesses a document.
            if (!m_workspaceRoot->m_scriptDocument && m_workspaceRoot->m_scriptInitialDocument == m_doc)
                m_workspaceRoot->m_scriptInitialDocument = doc;
            m_doc->close();
            m_docViews.erase(m_doc.get());
            m_shown.erase(at);
        }
    }
    m_doc = std::move(doc);
    m_viewport->view()->resetPicking();
    if (const auto view = m_docViews.find(m_doc.get()); view != m_docViews.end()) {
        m_fittedUuid = m_doc->definition()->uuid;
        m_browser->setViewState(view->second.browser);
        m_viewport->view()->camera().setPose(view->second.target, view->second.distance, view->second.yaw, view->second.pitch);
        m_viewport->camera().setRoll(view->second.roll);
        m_viewport->camera().setProjection(view->second.projection);
    } else if (isNew) {
        m_browser->setViewState(BrowserPanel::defaultViewState());
    }
    m_doc->setAssemblyListener([this](cc::doc::LiveAssembly& live) { applyAssemblyMoves(live); });
    {   // Moves not captured, and something about to change the design: the question (each design its own).
        QPointer<MainWindow> self(this);
        const cc::doc::Document* which = m_doc.get();
        m_doc->setPositionPrompt([self, which](const std::string& why) {
            return self ? self->askPosition(*which, why) : std::string("capture");
        });
    }
    if (std::find(m_shown.begin(), m_shown.end(), m_doc) == m_shown.end())
        m_shown.insert(m_shown.begin() + std::ptrdiff_t(std::min(insertAt, m_shown.size())), m_doc);
    registerDocument(m_doc);
    m_shownGeneration = 0;

    // Results arrive on the document's worker thread (meshes and their pick data already built);
    // they are shown here.
    QPointer<MainWindow> self(this);
    std::weak_ptr<cc::doc::Document> weak = m_doc;
    m_doc->setResultCallback([self, weak](cc::doc::RegenResultPtr r) {
        QMetaObject::invokeMethod(qApp, [self, weak, r] {
            if (self && weak.lock() == self->m_doc)
                self->onResult(r);
        }, Qt::QueuedConnection);
    });
    if (m_params)
        m_params->setDocument(m_doc);
    if (auto r = m_doc->result(false)) {
        onResult(r);
    } else {
        // Not built yet: nothing of the last design left showing meanwhile.
        m_last = nullptr;
        m_viewport->setScene({}, false);
    }
    if (const auto view = m_docViews.find(m_doc.get()); view != m_docViews.end()) {
        m_viewport->scene().selection = view->second.selection;
        m_viewport->view()->setReferenceSelection(view->second.references);
        emit m_viewport->view()->selectionChanged();
        m_viewport->sceneChanged();
    }
    applyDocumentKind();
    updateTitle();
    applyBusy();
}

QString MainWindow::uniqueDocumentName(bool assembly) const
{
    const auto taken = [this](const QString& name) {
        for (const auto& d : documents())
            if (QString::fromStdString(d->definition()->name) == name)
                return true;
        return false;
    };
    const QString base = assembly ? tr("Assembly") : tr("Untitled");
    QString name = base;
    for (int n = 2; taken(name); ++n)
        name = QStringLiteral("%1 %2").arg(base).arg(n);
    return name;
}

QString MainWindow::documentLabel(const cc::doc::Document& doc) const
{
    QString name = QString::fromStdString(doc.definition()->name);
    // An old version, not the design itself.
    const std::filesystem::path p = doc.path();
    if (p.parent_path().parent_path().filename() == ".versions")
        name += QStringLiteral(" (%1)").arg(QString::fromStdString(p.stem().string()));
    return name;
}

void MainWindow::updateTabs()
{
    if (!m_docTabs)
        return;
    m_tabsUpdating = true;
    while (m_docTabs->count() > int(m_shown.size()))
        m_docTabs->removeTab(m_docTabs->count() - 1);
    while (m_docTabs->count() < int(m_shown.size())) {
        const int i = m_docTabs->addTab(theme::icon("document"), QString());
        // The x clear of the tab's edge: the tab bar puts its button flush against the border, so it sits in a holder with a margin.
        auto* holder = new QWidget(m_docTabs);
        holder->setAttribute(Qt::WA_TranslucentBackground);
        auto* row = new QHBoxLayout(holder);
        row->setContentsMargins(2, 0, 6, 0);
        row->setSpacing(3);
        auto* git = new QLabel(holder);
        git->setObjectName("gitTabBadge");
        git->setFixedSize(16, 16);
        git->hide();
        row->addWidget(git);
        auto* close = new QToolButton(holder);
        close->setIcon(theme::icon("close"));
        close->setIconSize(QSize(10, 10));
        close->setFixedSize(18, 18);
        close->setAutoRaise(true);
        close->setToolTip(tr("Close (Ctrl+W)"));
        close->setProperty("tabClose", true);
        close->setFocusPolicy(Qt::NoFocus);
        row->addWidget(close);
        holder->setFixedSize(26, 18);
        m_docTabs->setTabButton(i, QTabBar::RightSide, holder);
        connect(close, &QToolButton::clicked, this, [this, holder] {
            for (int k = 0; k < m_docTabs->count(); ++k)
                if (m_docTabs->tabButton(k, QTabBar::RightSide) == holder && size_t(k) < m_shown.size()) {
                    closeDocument(m_shown[size_t(k)]);
                    return;
                }
        });
    }
    for (int i = 0; i < m_docTabs->count(); ++i) {
        const cc::doc::Document& d = *m_shown[size_t(i)];
        QString label = documentLabel(d);
        label.replace(QLatin1Char('&'), QStringLiteral("&&"));
        m_docTabs->setTabText(i, label + (d.modified() ? QStringLiteral("  \u25CF") : QString()));
        const QString path = QString::fromStdString(d.path().string());
        // Keep the part/assembly (or agent) icon and the dirty dot independent
        // of project membership. Never start Git while refreshing tab titles.
        auto* holder = m_docTabs->tabButton(i, QTabBar::RightSide);
        auto* badge = holder->findChild<QLabel*>("gitTabBadge");
        const auto now = QDateTime::currentMSecsSinceEpoch();
        if (badge->property("sourcePath").toString() != path || now >= badge->property("recheck").toLongLong()) {
            QString project;
            if (!path.isEmpty()) {
                QDir dir = QFileInfo(path).absoluteDir();
                do {
                    if (QFileInfo::exists(dir.filePath("cleancad.project.json"))) {
                        project = tr("CleanCAD Git project · %1").arg(dir.dirName());
                        break;
                    }
                    if (QFileInfo::exists(dir.filePath(".git"))) {
                        project = tr("Git repository · %1").arg(dir.dirName());
                        break;
                    }
                } while (dir.cdUp());
            }
            badge->setProperty("sourcePath", path);
            badge->setProperty("recheck", now + 10000);
            badge->setToolTip(project);
            badge->setAccessibleName(project);
            holder->setFixedWidth(project.isEmpty() ? 26 : 45);
            badge->setVisible(!project.isEmpty());
        }
        if (!badge->isHidden()) badge->setPixmap(theme::icon("git-branch").pixmap(16, 16));
        const auto held = cc::doc::agentReservation(d);
        const QString owner = held.is_null() ? QString() : QString::fromStdString(held["agent"].get<std::string>());
        const QString reservation = held.is_null() ?
            (scriptProtects(&d) ? tr("\nAgent working here. Other documents remain editable.") : QString()) :
            tr("\nReserved by %1 (%2). Other documents remain editable.").arg(owner,
                held["running"].get<bool>() ? tr("working") : tr("between entries; right-click to release"));
        m_docTabs->setTabToolTip(i, (d.definition()->isAssembly() ? tr("Assembly: ") : tr("Part: ")) + (path.isEmpty() ? tr("Not saved yet") : path) +
                                        (badge->isHidden() ? QString() : "\n" + badge->toolTip()) +
                                        (d.modified() ? tr("\nUnsaved changes") : QString()) +
                                        reservation);
        m_docTabs->setTabData(i, owner);
        static_cast<AgentTabBar*>(m_docTabs)->setAgentActive(i, scriptProtects(&d));
        // Separate copies of a saved file can share its stored UUID. A tab drag follows this live document instance.
        static_cast<AgentTabBar*>(m_docTabs)->setDocumentId(i, QString::number(qulonglong(reinterpret_cast<quintptr>(&d)), 16));
        m_docTabs->setTabIcon(i, theme::icon(scriptProtects(&d) ? "agent" : d.definition()->isAssembly() ? "document-assembly" : "document"));
        if (QWidget* holder = m_docTabs->tabButton(i, QTabBar::RightSide))
            if (auto* close = holder->findChild<QToolButton*>())
                close->setObjectName(QStringLiteral("doc:tab_close:%1").arg(i));
    }
    const auto at = std::find(m_shown.begin(), m_shown.end(), m_doc);
    if (at != m_shown.end())
        m_docTabs->setCurrentIndex(int(at - m_shown.begin()));
    m_tabsUpdating = false;
}

bool MainWindow::closeDocument(std::shared_ptr<cc::doc::Document> doc, const QString& answerIn, bool script)
{
    if (!doc)
        return false;
    if (auto* owner = documentPane(doc.get()); owner && owner != this) return owner->closeDocument(doc, answerIn, script);
    const auto held = cc::doc::agentReservation(*doc);
    if (scriptProtects(doc.get()) && (held.is_null() || held["running"].get<bool>() || doc->inTransaction()) && !script && !m_scriptViewDepth) {
        showStatus(tr("An agent is working on this document. Close it when its step finishes."), 5000);
        return false;
    }
    const auto at = std::find(m_shown.begin(), m_shown.end(), doc);
    if (at == m_shown.end())
        return false;
    if (doc->modified() || doc->positionPending()) {   // (moves not captured: saving captures them)
        QString answer = answerIn;
        if (answer.isEmpty() && m_nextAnswer) {
            answer = *m_nextAnswer;
            m_nextAnswer.reset();
        }
        if (answer.isEmpty()) {
            setDocument(doc);
            QMessageBox box(QMessageBox::Question, tr("Close design"), tr("Save the changes to %1?").arg(QString::fromStdString(doc->definition()->name)),
                            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this);
            box.setDefaultButton(QMessageBox::Save);
            const int picked = box.exec();
            answer = picked == QMessageBox::Save ? QStringLiteral("save") : picked == QMessageBox::Discard ? QStringLiteral("discard") : QStringLiteral("cancel");
        }
        if (answer == QLatin1String("cancel"))
            return false;
        if (answer == QLatin1String("save")) {
            setDocument(doc);
            if (!saveDocument(false))
                return false;
        }
    }
    if (doc == m_doc) {
        // Its neighbour takes over; with none left, a fresh design: the window always has one.
        const size_t i = size_t(std::find(m_shown.begin(), m_shown.end(), doc) - m_shown.begin());
        if (i + 1 < m_shown.size())
            setDocument(m_shown[i + 1]);
        else if (i > 0)
            setDocument(m_shown[i - 1]);
        else
            newDocument();
    }
    // An agent's own close releases on its script thread once this call returns.
    if (!held.is_null() && !held["running"].get<bool>()) cc::doc::releaseAgentDocuments(held["owner"].get<std::string>(), doc.get());
    persistSession(); // Observe a background file saved by Python immediately before its tab closes.
    m_shown.erase(std::find(m_shown.begin(), m_shown.end(), doc));
    m_docViews.erase(doc.get());
    doc->setResultCallback(nullptr);
    doc->setPositionPrompt(nullptr);
    doc->close();
    updateTitle();
    return true;
}

bool MainWindow::openPath(const QString& path)
{
    std::error_code ec;
    const std::filesystem::path wanted = std::filesystem::weakly_canonical(path.toStdString(), ec);
    for (const auto& d : documents()) {
        if (!d->path().empty() && std::filesystem::weakly_canonical(d->path(), ec) == wanted) {
            auto* owner = documentPane(d.get());
            owner->setDocument(d);
            if (m_scriptViewDepth) m_workspaceRoot->m_scriptDocument = d;
            owner->activatePane();
            owner->window()->show();
            owner->window()->raise();
            rememberRecentFile(QString::fromStdString(d->path().string()));
            showStatus(tr("%1 is already open").arg(QString::fromStdString(d->definition()->name)), 4000);
            return true;
        }
    }
    try {
        setDocument(std::shared_ptr<cc::doc::Document>(cc::doc::Document::open(path.toStdString(), true)));   // (shown: meshed as built)
        m_viewport->fitAll();
        return true;
    } catch (const std::exception& e) {
        showStatus(QString::fromUtf8(e.what()), 8000);
        return false;
    }
}

void MainWindow::restoreSession()
{
    const auto layout = QSettings().value("session/workspace");
    QSettings settings;
    const QStringList files = settings.value("session/files").toStringList();
    for (const QString& f : files)
        if (QFileInfo::exists(f))
            openPath(f);
    const QString active = settings.value("session/active").toString();
    if (files.contains(active) && !active.isEmpty() && QFileInfo::exists(active))
        openPath(active);
    QSettings().setValue("session/workspace", layout);
    restoreWorkspace();
}

void MainWindow::persistSession()
{
    if (this != m_workspaceRoot) { m_workspaceRoot->persistSession(); return; }
    if (m_workspaceChanging || m_workspaceClosing) return;
    // Observe path changes once, including background Python saves. Ordinary title refreshes must not reorder history,
    // and clearing the history must not immediately repopulate it with every currently open file.
    const QStringList previous = property("recentDocumentPaths").toStringList();
    QStringList current;
    for (const auto& doc : documents()) {
        const QString path = QString::fromStdString(doc->path().string());
        if (path.isEmpty()) continue;
        current << path;
        if (!previous.contains(path)) rememberRecentFile(path);
    }
    if (current != previous) setProperty("recentDocumentPaths", current);
    if (!m_rememberSession) return;
    QStringList files;
    for (const auto& doc : documents())
        if (!doc->modified() && !doc->path().empty()) {
            const QString path = QString::fromStdString(doc->path().string());
            if (!files.contains(path)) files << path;
        }
    const auto currentDoc = activePane()->m_doc;
    const QString active = currentDoc && !currentDoc->modified() ? QString::fromStdString(currentDoc->path().string()) : QString();
    QSettings settings;
    if (settings.value("session/files").toStringList() != files) settings.setValue("session/files", files);
    if (settings.value("session/active").toString() != active) settings.setValue("session/active", active);
    persistWorkspace();
}

void MainWindow::showRecoveryManager(bool startup)
{
    if (this != m_workspaceRoot) { m_workspaceRoot->showRecoveryManager(startup); return; }
    if (!m_recovery) m_recovery = new RecoveryManager(this);
    m_recovery->scan(startup);
}

bool MainWindow::askText(const QString& title, const QString& label, QString& text)
{
    if (m_nextAnswer) {
        text = *m_nextAnswer;
        m_nextAnswer.reset();
        return !text.isEmpty();
    }
    bool ok = false;
    const QString got = QInputDialog::getText(this, title, label, QLineEdit::Normal, text, &ok);
    if (!ok || got.trimmed().isEmpty())
        return false;
    text = got.trimmed();
    return true;
}

bool MainWindow::confirm(const QString& title, const QString& text)
{
    if (m_nextAnswer) {
        const bool yes = *m_nextAnswer == QLatin1String("yes");
        m_nextAnswer.reset();
        return yes;
    }
    return QMessageBox::question(this, title, text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
}

void MainWindow::renameCurrentDocument()
{
    if (!m_doc)
        return;
    QString name = QString::fromStdString(m_doc->definition()->name);
    if (askText(tr("Rename design"), tr("Name"), name))
        op("doc.rename", {{"name", name.toStdString()}});
}

void MainWindow::showDocTabMenu(const QPoint& at)
{
    const int i = m_docTabs->tabAt(at);
    if (i < 0 || size_t(i) >= m_shown.size())
        return;
    const auto doc = m_shown[size_t(i)];
    if (scriptProtects(doc.get()) && !m_scriptViewDepth) {
        const auto held = cc::doc::agentReservation(*doc);
        if (held.is_null() || held["running"].get<bool>()) {
            showStatus(tr("An agent is working on this document. Other tabs remain editable."), 5000);
            return;
        }
        QMenu menu(this);
        menu.setObjectName("doc:tab_menu");
        auto* release = menu.addAction(tr("Release Agent Reservation"), this, [this, doc, owner = held["owner"].get<std::string>()] {
            try {
                cc::doc::releaseAgentDocuments(owner, doc.get());
                applyBusy();
                updateTabs();
            } catch (const std::exception& e) { showStatus(QString::fromUtf8(e.what()), 5000); }
        });
        release->setObjectName("doc:release_agent");
        release->setEnabled(!doc->inTransaction());
        addTabLayoutActions(menu, doc);
        execBindableMenu(menu, m_docTabs->mapToGlobal(at), "docTabs");
        return;
    }
    QMenu menu(this);
    menu.setObjectName("doc:tab_menu");
    menu.addAction(tr("Save"), this, [this, doc] { setDocument(doc); saveDocument(false); });
    menu.addAction(tr("Save As..."), this, [this, doc] { setDocument(doc); saveDocument(true); });
    menu.addAction(tr("Rename..."), this, [this, doc] { setDocument(doc); renameCurrentDocument(); });
    if (!doc->path().empty())
        menu.addAction(tr("Show in Folder"), this, [doc] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(doc->path().parent_path().string())));
        });
    menu.addSeparator();
    menu.addAction(tr("Close"), this, [this, doc] { closeDocument(doc); });
    QAction* others = menu.addAction(tr("Close Others"), this, [this, doc] {
        const auto all = m_shown;
        for (const auto& d : all)
            if (d != doc && !closeDocument(d))
                return;
    });
    others->setEnabled(m_shown.size() > 1);
    addTabLayoutActions(menu, doc);
    execBindableMenu(menu, m_docTabs->mapToGlobal(at), "docTabs");
}

void MainWindow::showCommandSearch()
{
    // Where each is on the toolbar: its group's dropdown, fly-outs and all.
    std::map<const QAction*, QString> where;
    std::function<void(const QMenu*, const QString&)> walk = [&](const QMenu* menu, const QString& path) {
        for (QAction* a : menu->actions()) {
            if (a->menu())
                walk(a->menu(), path);
            else if (!where.count(a))
                where[a] = path;
        }
    };
    for (const RibbonGroup* g : m_ribbon->findChildren<RibbonGroup*>()) {
        QStringList parts = g->key().split('/');
        for (QString& p : parts)
            if (!p.isEmpty())
                p[0] = p[0].toUpper();
        walk(g->menu(), parts.join(QStringLiteral(" > ")));
    }
    // What can run now, each once: a sketch's Fillet and the solid one are two; the same command
    // on two tabs is one.
    std::vector<CommandSearch::Entry> entries;
    std::set<std::pair<QString, bool>> seen;
    for (QAction* a : findChildren<QAction*>()) {
        const QString id = a->objectName();
        if (id.isEmpty() || id.startsWith('_') || id.startsWith(QStringLiteral("qt_")) || id == QStringLiteral("command_search") ||
            a->text().isEmpty() || a->menu() || a->isSeparator() || !a->isEnabled() || !a->isVisible() ||
            a->property("pending").toBool() || a->property("alias").toBool())
            continue;
        const bool sketch = std::find(m_sketchActions.begin(), m_sketchActions.end(), a) != m_sketchActions.end();
        if (!seen.insert({id, sketch}).second)
            continue;
        const auto it = where.find(a);
        entries.push_back({a, it != where.end() ? it->second : QString(), sketch});
    }
    if (!m_search)
        m_search = new CommandSearch(this);
    m_search->open(std::move(entries), m_sketch != nullptr, QCursor::pos());
}

void MainWindow::toggleDataPanel()
{
    if (!m_dataPanel) {
        ProjectPanel::Host host;
        host.document = [this] { return m_doc; };
        host.open = [this](const QString& path) { openPath(path); };
        host.isOpen = [this](const QString& path) {
            std::error_code ec;
            const auto wanted = std::filesystem::weakly_canonical(path.toStdString(), ec);
            for (const auto& d : m_shown)
                if (!d->path().empty() && std::filesystem::weakly_canonical(d->path(), ec) == wanted)
                    return true;
            return false;
        };
        host.confirm = [this](const QString& title, const QString& text) { return confirm(title, text); };
        host.askText = [this](const QString& title, const QString& label, QString& text) { return askText(title, label, text); };
        host.saved = [this] { updateTitle(); };
        host.openPaths = [this] {
            std::vector<std::filesystem::path> out;
            for (const auto& d : m_shown)
                if (!d->path().empty())
                    out.push_back(d->path());
            return out;
        };
        host.relink = [this](const QString& from, const QString& to) {
            int designs = 0;
            for (const auto& d : m_shown)
                try {
                    if (cc::doc::relinkReferences(*d, from.toStdString(), to.toStdString()) > 0) {
                        ++designs;
                        if (!d->path().empty() && !d->modified())
                            d->save(d->path());   // (it was saved before the rename: saved again after it, pointing the right way)
                    }
                } catch (const std::exception& e) {
                    showStatus(QString::fromUtf8(e.what()), 8000);
                }
            updateTitle();
            return designs;
        };
        host.insert = [this](const QString& path) { insertDesign(path); };
        host.thumbnail = [this](const QString& path) { saveThumbnail(path); };
        host.chooseFolder = [this](const QString& title) {
            if (m_nextFolder) {
                const QString answer = *m_nextFolder;
                m_nextFolder.reset();
                return answer;
            }
            return QFileDialog::getExistingDirectory(this, title);
        };
        m_dataPanel = new ProjectPanel(std::move(host), centralWidget());
        centralWidget()->installEventFilter(this);
        m_dataPanel->hide();
    }
    if (m_dataPanel->isVisible()) {
        m_dataPanel->hide();
        return;
    }
    m_dataPanel->refresh();
    placeDataPanel();
    m_dataPanel->show();
    m_dataPanel->raise();
}

void MainWindow::placeDataPanel()
{
    if (!m_dataPanel)
        return;
    // Below the tabs, which are still wanted with it open.
    const QRect r = centralWidget()->rect();
    const QWidget* bar = centralWidget()->findChild<QWidget*>("appBar");
    const int top = bar ? bar->mapTo(centralWidget(), QPoint(0, bar->height())).y() : r.top();
    m_dataPanel->setGeometry(r.left() + 4, top + 4, 330, std::max(320, r.bottom() - top - 8));
}

void MainWindow::insertDesign(const QString& path, const QString& mirror)
{
    if (!m_doc || m_importing)
        return;
    // Building the source can take a while: off the main thread, the window live meanwhile.
    const QString name = QFileInfo(path).fileName();
    const bool flexible = mirror.isEmpty() && path.endsWith(QLatin1String(".cca"), Qt::CaseInsensitive) && askFlexible(name);
    m_importing = true;
    showStatus(tr("Reading %1...").arg(name), 0);
    QApplication::setOverrideCursor(Qt::BusyCursor);
    auto doc = m_doc;
    QPointer<MainWindow> self(this);
    const std::string file = path.toStdString();
    const std::string mirrorPlane = mirror.toStdString();
    QThreadPool::globalInstance()->start([doc, self, file, name, flexible, mirrorPlane] {
        cc::doc::Json data;
        std::string error;
        try {
            data = cc::doc::prepareExternal(file);
        } catch (const std::exception& e) {
            error = e.what();
        } catch (...) {
            error = "that design couldn't be read";
        }
        if (!mirrorPlane.empty() && error.empty())
            data["mirror"] = mirrorPlane;   // (mirrored when built: an Update keeps it so, features/BaseFeature.cpp)
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, doc, data = std::move(data), error, name, flexible] {
            QApplication::restoreOverrideCursor();
            if (!self)
                return;
            self->m_importing = false;
            if (!error.empty()) {
                self->showStatus(QString::fromStdString(error), 8000);
                return;
            }
            try {
                // Beside what's there, not on top of it (Fusion shows a move gizmo for that; here it
                // comes in clear along X, and is dragged or jointed from there).
                cc::doc::Json options = cc::doc::Json::object();
                const auto there = self->m_viewport->scene().bounds();
                if (!there.empty() && data.contains("bbox")) {
                    const auto& nb = data["bbox"];
                    double lo = nb[0][0].get<double>(), hi = nb[1][0].get<double>();
                    if (data.contains("mirror") && data["mirror"] == "YZ") {   // (mirrored across YZ: its x the other way)
                        const double l = -hi;
                        hi = -lo;
                        lo = l;
                    }
                    const double gap = std::max(10.0, 0.25 * std::max(double(there.hi.x - there.lo.x), hi - lo));
                    options["transform"] = cc::doc::Json::array({1.0, 0.0, 0.0, double(there.hi.x) + gap - lo, 0.0, 1.0, 0.0, 0.0,
                                                                 0.0, 0.0, 1.0, 0.0});
                }
                if (flexible)
                    options["flexible"] = true;
                cc::doc::applyInsert(*doc, data, options);
                self->showStatus(flexible ? tr("Inserted %1, flexible: its joints move here").arg(name) : tr("Inserted %1").arg(name), 6000);
                self->m_viewport->fitAll();
            } catch (const std::exception& e) {
                self->showStatus(QString::fromUtf8(e.what()), 8000);
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::openReference(const std::string& feature)
{
    // An inserted design's file, in a tab of its own: saved there, Update brings it into this one.
    if (!m_doc)
        return;
    for (const cc::doc::Json& r : cc::doc::listReferences(*m_doc)) {
        if (r["id"].get<std::string>() != feature)
            continue;
        if (r["state"].get<std::string>() == "missing")
            showStatus(tr("Its file is missing"), 6000);
        else
            openPath(QString::fromStdString(r["path"].get<std::string>()));
        return;
    }
}

void MainWindow::updateReferenceFromBrowser(const std::string& ref)
{
    if (!m_doc)
        return;
    startUpdate(ref, [this](const cc::doc::Json& r, const QString& error) {
        if (!error.isEmpty()) {
            showStatus(error, 8000);
        } else {
            const auto updated = r.value("updated", cc::doc::Json::array());
            QStringList names;
            for (const cc::doc::Json& n : updated)
                if (n.is_string())
                    names << QString::fromStdString(n.get<std::string>());
            showStatus(names.isEmpty() ? tr("All up to date") : tr("Updated %1").arg(names.join(QStringLiteral(", "))), 6000);
            reportReferenceUpdate(r);   // (after: a change to the mates says so instead)
        }
        updateNotifications();   // (its mark and button go at once)
    });
}

void MainWindow::startUpdate(const std::string& ref, std::function<void(const cc::doc::Json&, const QString&)> done)
{
    if (!m_doc)
        return;
    if (m_updating) {
        showStatus(tr("An update is running already (see the progress board)"), 5000);
        return;
    }
    auto doc = m_doc;
    if (!cc::doc::hasMainRunner()) {   // (no Python, so nothing carries a worker's ops here: here and now, as before)
        cc::doc::Json r;
        QString error;
        try {
            r = cc::doc::updateReferences(*doc, ref);
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }
        done(r, error);
        return;
    }
    m_updating = true;
    ++m_updatesStarted;
    applyBusy();
    showStatus(tr("Updating... (the view stays yours; see the progress board)"), 4000);
    auto alive = m_alive;
    QPointer<MainWindow> self(this);
    std::thread([doc, ref, done = std::move(done), alive, self]() mutable {
        cc::doc::Json r;
        QString error;
        {
            cc::doc::ProgressTask task("Update " + doc->definition()->name);
            const auto stop = task.enableStop();
            try {
                r = cc::doc::updateReferences(*doc, ref, true, false, stop.get(),
                                              [&task](const std::string& what) { task.update(0, what); });
            } catch (const std::exception& e) {
                error = QString::fromUtf8(e.what());
            }
        }
        cc::doc::postOnMain([r = std::move(r), error, done = std::move(done), alive, self]() mutable {
            if (!alive->load() || !self)
                return;
            self->m_updating = false;
            self->applyBusy();
            done(r, error);
        });
    }).detach();
}

void MainWindow::updateNotifications()
{
    if (!m_notificationTimer) {
        m_notificationTimer = new QTimer(this);
        connect(m_notificationTimer, &QTimer::timeout, this, [this] { updateNotifications(); });
        m_notificationTimer->start(1000);
    }
    if (!m_doc) {
        applyNotifications(cc::doc::Json::array());
        return;
    }
    if (m_notifying) {
        m_notifyAgain = true;
        return;
    }
    m_notifying = true;
    auto doc = m_doc;
    auto alive = m_alive;
    QPointer<MainWindow> self(this);
    std::thread([doc, alive, self] {
        cc::doc::Json refs = cc::doc::Json::array();
        try {
            refs = cc::doc::listReferences(*doc);
        } catch (const std::exception& e) {
            spdlog::warn("reading the designs in {} failed: {}", doc->definition()->name, e.what());
        }
        QMetaObject::invokeMethod(qApp, [doc, alive, self, refs = std::move(refs)] {
            if (!alive->load() || !self)
                return;
            self->m_notifying = false;
            if (self->m_doc == doc)
                self->applyNotifications(refs);
            if (self->m_notifyAgain) {
                self->m_notifyAgain = false;
                self->updateNotifications();
            }
        }, Qt::QueuedConnection);
    }).detach();
}

void MainWindow::applyNotifications(const cc::doc::Json& refs)
{
    cc::doc::StallScope stall("notifications");
    QStringList now;
    if (m_browser)
        m_browser->setReferences(refs);   // (out of date: marked there, each with an Update button)
    if (m_doc) {
        for (const cc::doc::Json& r : refs) {
            const QString name = QString::fromStdString(r["name"].get<std::string>());
            const std::string state = r["state"].get<std::string>();
            if (state == "out_of_date")
                now.push_back(tr("%1 is out of date: click for the Reference Manager").arg(name));
            else if (state == "missing")
                now.push_back(tr("%1's file missing: click for the Reference Manager").arg(name));
        }
        if (m_last && m_last->definition)
            for (size_t i = 0; i < m_last->records.size() && i < m_last->definition->features.size(); ++i) {
                const auto& rec = m_last->records[i];
                if (rec.status == cc::doc::FeatureRecord::Status::Error && !rec.messages.empty())
                    now.push_back(QString::fromStdString(m_last->definition->features[i]->name) + ": " + QString::fromStdString(rec.messages.front()));
            }
    }
    // (Files change behind our back, and a save often replaces the file, which a watcher loses: read once a second, what's
    // read kept by each file's time and size.)
    if (now != m_notifications) {
        m_notifications = now;
        if (m_bell) {
            m_bell->setIcon(theme::icon(now.isEmpty() ? "bell" : "bell-active"));
            m_bell->setToolTip(now.isEmpty() ? tr("Notifications") : tr("Notifications (%1)").arg(now.size()));
        }
    }
}

bool MainWindow::setFeatureImage(const QString& path)
{
    if (path.isEmpty())
        return false;
    QFile file(path);
    QImage image;
    if (!file.open(QIODevice::ReadOnly) || !image.loadFromData(file.readAll())) {
        showStatus(tr("That isn't a picture: %1").arg(QFileInfo(path).fileName()), 6000);
        return false;
    }
    file.seek(0);
    setPendingFeatureImage(file.readAll().toBase64().toStdString(), image.width(), image.height());
    return true;
}


void MainWindow::addCommand(const std::string& id, const QString& label, const QString& icon, const QString& key, std::function<void()> run, const QString& group)
{
    auto* root = m_workspaceRoot;
    if (!root->m_syncCommands) {
        root->m_workspaceCommands[id] = {label, icon, key, group, run};
        root->m_syncCommands = true;
        for (const auto& pane : root->m_workspacePanes) if (pane) pane->addCommand(id, label, icon, key, run, group);
        root->m_syncCommands = false;
        return;
    }
    removeCommand(id);
    QAction* a = command(label, icon, std::move(run), key.isEmpty() ? QKeySequence() : QKeySequence(key));
    a->setObjectName(QString::fromStdString(id));
    if (m_keybindings) m_keybindings->addAction(a, group.isEmpty() ? tr("Add-ins") : group);
    RibbonGroup* target = m_addinsGroup;
    if (!group.isEmpty() && m_utilitiesTab) {
        auto& own = m_addinGroups[group];
        if (!own) own = m_utilitiesTab->addGroup(group);
        target = own;
    }
    if (target) {
        target->show();
        target->addBig(a);
        target->setPinned(a, true);
    }
}

void MainWindow::removeCommand(const std::string& id)
{
    auto* root = m_workspaceRoot;
    if (!root->m_syncCommands) {
        root->m_workspaceCommands.erase(id);
        root->m_syncCommands = true;
        for (const auto& pane : root->m_workspacePanes) if (pane) pane->removeCommand(id);
        root->m_syncCommands = false;
        return;
    }
    for (QAction* a : findChildren<QAction*>(QString::fromStdString(id))) {
        for (const auto& [name, group] : m_addinGroups) {
            group->removeCommand(a);
            if (group->menu()->actions().empty()) group->hide();
        }
        if (m_addinsGroup) {
            m_addinsGroup->removeCommand(a);
        }
        a->setParent(nullptr);
        a->deleteLater();
    }
}

// What a plugin calls (cc/ui/Plugin.h).
struct PluginGlue {
    static MainWindow* self(void* context) {
        if (auto* pane = MainWindow::currentPane()) return pane;
        return static_cast<MainWindow*>(context);
    }
    static void addCommand(void* c, const char* id, const char* label, const char* icon, void (*run)(void*), void* user)
    {
        self(c)->addCommand(id, QString::fromUtf8(label), QString::fromUtf8(icon), {}, [run, user] { run(user); });
    }
    static void status(void* c, const char* message) { self(c)->showStatus(QString::fromUtf8(message), 5000); }
    static const char* apply(void* c, const char* op, const char* args, int* ok)
    {
        MainWindow* w = self(c);
        try {
            if (!w->m_doc)
                throw std::runtime_error("no design");
            w->m_pluginText = w->m_doc->apply(op, nlohmann::json::parse(args)).dump();
            if (ok)
                *ok = 1;
        } catch (const std::exception& e) {
            w->m_pluginText = e.what();
            if (ok)
                *ok = 0;
        }
        return w->m_pluginText.c_str();
    }
    static const char* info(void* c)
    {
        MainWindow* w = self(c);
        const auto r = w->m_doc ? w->m_doc->result(true) : nullptr;
        w->m_pluginText = r ? cc::doc::describe(*r).dump() : "{}";
        return w->m_pluginText.c_str();
    }
};

void MainWindow::loadPlugin(const QString& path)
{
    if (this != m_workspaceRoot) { m_workspaceRoot->loadPlugin(path); return; }
    const std::string key = QFileInfo(path).absoluteFilePath().toStdString();
    if (m_plugins.count(key))
        return;
    auto* library = new QLibrary(path, this);
    if (!library->load()) {
        const std::string why = library->errorString().toStdString();
        delete library;
        throw std::runtime_error("it won't load: " + why);
    }
    using Version = int (*)();
    using Start = void (*)(CleanCADHost*);
    const auto version = reinterpret_cast<Version>(library->resolve("cleancad_plugin_version"));
    const auto start = reinterpret_cast<Start>(library->resolve("cleancad_plugin_start"));
    if (!version || !start) {
        library->unload();
        delete library;
        throw std::runtime_error("it isn't a CleanCAD plugin (no cleancad_plugin_start)");
    }
    if (version() != CLEANCAD_PLUGIN_VERSION) {
        const int v = version();
        library->unload();
        delete library;
        throw std::runtime_error("it was built for plugin version " + std::to_string(v) + ", and this is " + std::to_string(CLEANCAD_PLUGIN_VERSION));
    }
    if (!m_pluginHost)
        m_pluginHost = new CleanCADHost{CLEANCAD_PLUGIN_VERSION, this, PluginGlue::addCommand, PluginGlue::status, PluginGlue::apply, PluginGlue::info};
    start(m_pluginHost);
    m_plugins[key] = library;
}

bool MainWindow::pluginLoaded(const QString& path) const
{
    if (this != m_workspaceRoot) return m_workspaceRoot->pluginLoaded(path);
    return m_plugins.count(QFileInfo(path).absoluteFilePath().toStdString()) > 0;
}

void MainWindow::aliasTabCommands()
{
    // "surface_measure" and the like: on another tab, the same command as the Solid tab's.
    for (QAction* a : findChildren<QAction*>()) {
        if (!a->property("pending").toBool())
            continue;
        const QString id = a->objectName();
        for (const char* prefix : {"surface_", "mesh_", "sheet_metal_", "utilities_", "weldment_", "mold_"}) {
            const QString p = QString::fromLatin1(prefix);
            if (!id.startsWith(p))
                continue;
            for (QAction* real : findChildren<QAction*>(id.mid(p.size()))) {
                if (real == a || real->property("pending").toBool())
                    continue;
                a->setProperty("pending", false);
                a->setProperty("alias", true);
                disconnect(a, &QAction::triggered, this, nullptr);
                connect(a, &QAction::triggered, real, &QAction::trigger);
                break;
            }
        }
    }
}

std::string MainWindow::uiState() const
{
    nlohmann::json panels = nlohmann::json::array();
    for (const CommandPanel* p : findChildren<CommandPanel*>())
        if (p->isVisible())
            panels.push_back(p->objectName().toStdString());
    nlohmann::json tabs = nlohmann::json::array();
    for (const QString& t : m_ribbon->shownTabs())
        tabs.push_back(t.toStdString());
    nlohmann::json j{{"feature", m_feature != nullptr}, {"tool", m_tool != nullptr}, {"sketch", m_sketch != nullptr}, {"panels", panels},
                     {"kind", m_doc ? m_doc->definition()->kind : std::string()}, {"ribbon", tabs}, {"ribbon_tab", m_ribbon->currentName().toStdString()}};
    j["document"] = m_doc ? nlohmann::json{{"name", m_doc->definition()->name}, {"uuid", m_doc->definition()->uuid}} : nlohmann::json();
    j["workspace"] = workspaceState();
    j["markups"] = m_markupStore->state();
    if (m_markupDialog) j["markup_editor"] = m_markupDialog->state();
    if (m_appUpdate) j["app_update"] = nlohmann::json::parse(QJsonDocument(m_appUpdate->state()).toJson(QJsonDocument::Compact).toStdString());
    if (m_workspaceRoot->m_recovery) j["recovery"] = m_workspaceRoot->m_recovery->state();
    if (m_spaceMouse) j["spacemouse"] = {{"enabled", m_spaceMouse->enabled()}, {"active", m_spaceMouse->active()},
        {"logitech_ready", m_spaceMouse->nativeReady()}, {"logitech_status", m_spaceMouse->nativeStatus().toStdString()}};
    // The grids' minor spacing as last drawn (mm; 0: not drawn): the sketch's, the ground's.
    j["grid"] = {m_viewport->view()->gridSpacing(0).first, m_viewport->view()->gridSpacing(1).first};
    j["snap_to_grid"] = m_snapGrid && m_snapGrid->isChecked();
    j["component_colors"] = m_componentColors;
    static constexpr const char* visualNames[] = {"shaded", "hidden_edges", "visible_edges", "wireframe"};
    j["visual_style"] = visualNames[int(m_viewport->view()->visualStyle())];
    const char* navTools[] = {"select", "orbit", "pan", "zoom"};
    j["navigation_tool"] = navTools[int(m_viewport->view()->navigationTool())];
    const auto& uiOptions = theme::interfaceOptions();
    j["theme_profile"] = theme::currentTheme().profile.toStdString();
    j["interface"] = {{"icon_size", uiOptions.iconSize}, {"labels", uiOptions.labels}, {"properties_left", uiOptions.propertiesLeft},
                       {"cursor_badges", uiOptions.cursorBadges}, {"cursor_hint", m_viewport->view()->property("cursorHint").toString().toStdString()}};
    j["multiple_views"] = m_viewport->multipleViews();
    j["active_view"] = m_viewport->activePane();
    j["view_panes"] = nlohmann::json::array();
    for (int i = 0; i < (m_viewport->multipleViews() ? 4 : 1); ++i) {
        auto* pane = m_viewport->pane(i);
        const auto rect = m_viewport->paneRect(i);
        const auto& camera = pane->camera();
        j["view_panes"].push_back({{"index", i}, {"active", pane == m_viewport->view()},
                                   {"rect", {rect.x(), rect.y(), rect.width(), rect.height()}},
                                   {"yaw", camera.yaw()}, {"pitch", camera.pitch()}, {"distance", camera.distance()},
                                   {"frames", pane->framesRendered()}, {"objects", pane->stats().totalObjects}});
    }
    {   // An orbit by the mouse: going on now (its marker shown), and the world point it turns about (the last one, after).
        const auto* view = m_viewport->view();
        const QVector3D p = view->orbitPivot();
        {
            const auto& cam = view->camera();
            const QVector3D t = cam.target();
            j["camera"] = {{"yaw", cam.yaw()}, {"pitch", cam.pitch()}, {"distance", cam.distance()},
                           {"target", {t.x(), t.y(), t.z()}}, {"frames", view->framesRendered()},
                           {"slowest_frame_ms", view->slowestFrameMs()}};
        }
        {   // What the last frame drew (View > Frame Statistics): draw calls, objects, triangles, its recording time.
            const auto& fs = m_viewport->stats();
            j["frame_stats"] = {{"draw_calls", fs.drawCalls}, {"objects", fs.objects}, {"total_objects", fs.totalObjects},
                                {"triangles", fs.triangles}, {"cpu_ms", fs.cpuMs}, {"gpu_meshes", fs.gpuMeshes},
                                {"silhouettes", fs.silhouettes}, {"silhouettes_total", fs.silhouettesTotal},
                                {"batches", fs.batches}, {"batched_objects", fs.batchedObjects}, {"streaming", fs.streaming},
                                {"batch_uploads", fs.batchUploads}, {"batch_upload_mb", double(fs.batchUploadBytes) / 1048576.0},
                                {"batch_moves", fs.batchMoves},
                                {"own_draws", fs.ownDraws}, {"streaming_frames", fs.streamingFrames}};
        }
        j["orbit"] = {{"active", view->orbiting()}, {"pivot", view->hasOrbitPivot() ? nlohmann::json{p.x(), p.y(), p.z()} : nlohmann::json()}};
    }
    j["tendons"] = m_tendonReadout;
    j["deformations"] = m_deformationReadout;
    if (m_sketch)   // (what the sketch editor shows: its snap, guides, red and dimmed constraints)
        j["sketch_editor"] = nlohmann::json::parse(m_sketch->inspect().dump());
    if (m_feature)   // (what the dialog's handles and automatic choices are doing: a face stop, the latched operation, ...)
        j["feature_dialog"] = nlohmann::json::parse(m_feature->inspect().dump());
    // An Inspect tool's (Section Analysis: its method, planes, zones and their callouts); null when none says anything.
    j["view_tool"] = m_tool ? nlohmann::json::parse(m_tool->inspect().dump()) : nlohmann::json();
    // Ctrl held over a face while a joint's place is picked (Fusion's): its snap points and the lit one; null otherwise.
    j["joint_snaps"] = j.contains("feature_dialog") ? j["feature_dialog"]["joint_snaps"] : nlohmann::json();
    // The jog handles at the selected joint's origin, when shown: the joint and each handle's kind, axis, knob (px), value, limits.
    j["jog"] = m_jog ? nlohmann::json::parse(m_jog->inspect()) : nlohmann::json();
    // Every joint's glyph and joint origin's triad centre as the view draws them now (they ride live drags): key / id: [x, y, z].
    nlohmann::json glyphs = nlohmann::json::object(), triads = nlohmann::json::object(), locks = nlohmann::json::array();
    for (const auto& p : m_viewport->view()->reference().points) {
        if (p.id.rfind("joint:", 0) == 0 && !glyphs.contains(p.id.substr(6)))
            glyphs[p.id.substr(6)] = {p.p.x(), p.p.y(), p.p.z()};
        else if (p.id.rfind("jointorigin:", 0) == 0 && !triads.contains(p.id.substr(12)))
            triads[p.id.substr(12)] = {p.p.x(), p.p.y(), p.p.z()};
        if (p.padlock)
            locks.push_back(p.id.substr(6));
    }
    j["joint_glyphs"] = glyphs;
    if (m_keybindings && m_preferences && m_preferences->isVisible())
        j["keybindings"] = nlohmann::json::parse(QJsonDocument(m_keybindings->inspect()).toJson(QJsonDocument::Compact).toStdString());
    j["joint_locks"] = locks;
    j["tooltip"] = QToolTip::text().toStdString();
    // Whole-part clicks, including several selected with Shift / Ctrl; retain part_pick for a single part.
    j["part_picks"] = nlohmann::json::array();
    for (const auto& part : m_viewport->view()->selectedParts())
        j["part_picks"].push_back({{"key", part.key}, {"bodies", part.bodies.size()}});
    j["part_pick"] = j["part_picks"].size() == 1 ? j["part_picks"][0] : nlohmann::json();
    j["bodies_first"] = m_viewport->view()->bodiesFirst();
    {   // The rigid sub-assemblies' part trees the browser has (cc/doc/PartTree.h): insert feature id -> parts, or null (none)
        nlohmann::json trees = nlohmann::json::object();
        for (const auto& [id, t] : m_browser->partTrees())
            trees[id] = t ? nlohmann::json{{"nodes", t->nodes.size()}, {"roots", t->roots.size()}, {"bodies", t->nodeOf.size()}} : nlohmann::json();
        j["part_trees"] = {{"trees", trees}, {"pending", m_browser->partTreesPending()}};
    }
    j["on_result_ms"] = m_onResultMs;
    j["pictures"] = pictureStats();
    {
        const cc::doc::StallScope::Stats st = cc::doc::StallScope::stats();
        nlohmann::json recent = nlohmann::json::array();
        for (const auto& s : st.recent)
            recent.push_back({{"n", s.n}, {"ms", s.ms}, {"in", s.in}});
        j["stalls"] = {{"count", st.count}, {"longest_ms", st.longestMs}, {"longest_in", st.longestIn},
                       {"last_ms", st.lastMs}, {"last_in", st.lastIn}, {"recent", recent}};
    }
    j["updating"] = {{"running", m_updating}, {"started", m_updatesStarted}};   // (startUpdate: an Update off this thread)
    j["script_busy"] = {{"busy", m_scriptBusy}, {"entry", m_scriptEntry}, {"pumps", m_scriptBusyPumps}, {"waits", m_scriptBusyWaits},
                        {"blocked", m_busyBlocked}, {"navigation", m_viewport->view()->navigationEvents()},
                        {"beats", cc::doc::StallScope::beats()}, {"veil", m_busyVeil && m_busyVeil->isVisible()}};
    j["script_busy"]["documents"] = nlohmann::json::array();
    for (const auto& d : m_workspaceRoot->m_scriptDocuments)
        j["script_busy"]["documents"].push_back({{"name", d->definition()->name}, {"uuid", d->definition()->uuid}, {"active", d == m_doc}});
    j["script_busy"]["document"] = m_workspaceRoot->m_scriptDocument ? m_workspaceRoot->m_scriptDocument->definition()->uuid : std::string();
    j["agent_reservations"] = cc::doc::agentReservations();
    for (auto& lease : j["agent_reservations"])
        lease["active"] = m_doc && lease["uuid"] == m_doc->definition()->uuid;
    j["joint_origin_glyphs"] = triads;
    {   // Positions not captured (Fusion's): what's pending, and what the window shows of it.
        const bool pending = m_doc && m_doc->positionPending();
        QAction* capture = commandNamed(QStringLiteral("capture_position"));
        j["position"] = {{"pending", pending},
                         {"moved", pending ? m_doc->positionMoved() : std::vector<std::string>{}},
                         {"buttons", capture && capture->isEnabled()},
                         {"marked", m_positionMoved}};
    }
    return j.dump();
}

std::string MainWindow::commandSpecs() const
{
    nlohmann::ordered_json out = nlohmann::ordered_json::array();
    std::set<QString> seen;
    for (QAction* a : findChildren<QAction*>()) {
        const QString id = a->objectName();
        if (id.isEmpty() || a->text().isEmpty() || !seen.insert(id).second)
            continue;
        nlohmann::ordered_json row;
        row["id"] = id.toStdString();
        row["label"] = a->text().toStdString();
        row["pending"] = a->property("pending").toBool();
        row["enabled"] = a->isEnabled();
        row["sketch"] = std::find(m_sketchActions.begin(), m_sketchActions.end(), a) != m_sketchActions.end();
        {   // Its keys, and how many actions of that name carry them (more than one: Qt calls the key ambiguous and runs neither).
            nlohmann::ordered_json keys = nlohmann::ordered_json::array();
            int holders = 0;
            for (QAction* same : findChildren<QAction*>(id)) {
                if (same->shortcuts().isEmpty())
                    continue;
                ++holders;
                if (keys.empty())
                    for (const QKeySequence& k : same->shortcuts())
                        keys.push_back(k.toString(QKeySequence::PortableText).toStdString());
            }
            if (!keys.empty()) {
                row["shortcuts"] = std::move(keys);
                row["shortcut_holders"] = holders;
            }
            if (a->property("parkedShortcut").isValid())
                row["parked"] = a->property("parkedShortcut").toString().toStdString();
        }
        if (const FeatureSpec* spec = featureSpec(id.toStdString())) {
            row["feature_type"] = spec->type;
            nlohmann::ordered_json fields = nlohmann::ordered_json::array();
            for (const FieldSpec& f : spec->fields) {
                static const char* const kinds[] = {"select", "value", "choice", "check", "count", "table"};
                nlohmann::ordered_json field;
                field["key"] = f.key;
                field["label"] = f.label.toStdString();
                field["kind"] = kinds[int(f.kind)];
                if (f.kind == FieldSpec::Select) {
                    static const char* const picks[] = {"Profiles", "EdgesProfiles", "Faces", "Edges", "EdgesFaces", "Bodies", "Plane", "Axis", "Point", "Path", "SketchPoints", "SketchCurves", "Sketch", "Direction", "Target", "JointOrigin", "Features"};
                    field["pick"] = int(f.pick) < int(std::size(picks)) ? picks[int(f.pick)] : "";
                    field["multi"] = f.multi;
                    field["optional"] = f.optional;
                }
                if (f.kind == FieldSpec::Value)
                    field["unit"] = f.unit ? f.unit : "";
                if (f.kind == FieldSpec::Choice) {
                    nlohmann::ordered_json values = nlohmann::ordered_json::array();
                    for (const auto& c : f.choices)
                        values.push_back(c.second);
                    field["choices"] = values;
                }
                if (f.optional)
                    field["optional"] = true;
                fields.push_back(std::move(field));
            }
            row["fields"] = std::move(fields);
        }
        out.push_back(std::move(row));
    }
    return out.dump();
}

void MainWindow::setAnnotations(const std::string& uuid, const std::string& items)
{
    m_annotations[uuid] = items;
    showAnnotations(m_last);
}

void MainWindow::showAnnotations(const cc::doc::RegenResultPtr& r)
{
    cc::render::Overlay overlay;
    const auto it = r && r->definition ? m_annotations.find(r->definition->uuid) : m_annotations.end();
    if (it != m_annotations.end()) {
        for (const auto& a : nlohmann::json::parse(it->second)) {
            const QVector3D at(a["point"][0].get<float>(), a["point"][1].get<float>(), a["point"][2].get<float>());
            const QColor color(QString::fromStdString(a.value("color", theme::pal().annotation.name().toStdString())));
            cc::render::OverlayPoint p;
            p.p = at;
            p.color = color;
            p.size = 9.f;
            p.round = true;
            p.outline = theme::pal().pointFill;
            overlay.points.push_back(p);
            const std::string text = a.value("text", std::string());
            if (text.empty())
                continue;
            cc::render::OverlayText label;
            label.at = at;
            label.text = QString::fromStdString(text);
            label.color = theme::pal().labelText;
            label.background = theme::pal().labelChip;
            label.frame = color;
            label.offset = QPointF(14 + 3.2 * double(text.size()), -16);
            label.pad = 6;
            overlay.texts.push_back(std::move(label));
        }
    }
    m_viewport->view()->setAnnotations(std::move(overlay));
}

QStringList MainWindow::pendingCommands() const
{
    QStringList out;
    for (QAction* a : findChildren<QAction*>())
        if (a->property("pending").toBool())
            out.push_back(a->objectName());
    out.removeDuplicates();
    return out;
}

void MainWindow::makeCommandReal(const QString& id, std::function<void()> run)
{
    for (QAction* a : findChildren<QAction*>(id)) {
        a->setProperty("pending", false);
        disconnect(a, &QAction::triggered, this, nullptr);
        connect(a, &QAction::triggered, this, run);
    }
}

bool MainWindow::startOccurrenceDrag(QPointF logical)
{
    if (!m_doc || m_sketch || m_feature || m_tool || m_pickingSketchPlane)
        return false;
    auto* view = m_viewport->view();
    const cc::render::PickResult hit = view->pickAt(logical * view->devicePixelRatio());
    if (!hit.hit())
        return false;
    std::string body, path;
    cc::doc::splitObjectId(hit.item.object, body, path);
    if (path.empty() || !m_doc->assembly())
        return false;   // (a body of the root stays: a box-select from it, as ever)
    m_dragPath = path;
    m_dragGrab = hit.point;
    m_dragNormal = view->camera().forward();
    m_dragGrabbed = false;
    return true;
}

void MainWindow::moveOccurrenceDrag(QPointF logical)
{
    auto* view = m_viewport->view();
    cc::doc::LiveAssembly* live = m_doc ? m_doc->assembly() : nullptr;
    if (!live || m_dragPath.empty())
        return;
    // Under the cursor, on the plane through the grab that faces the view.
    QVector3D o, d;
    view->camera().rayAt(logical * view->devicePixelRatio(), o, d);
    const float denom = QVector3D::dotProduct(d, m_dragNormal);
    if (std::abs(denom) < 1e-5f)
        return;
    const QVector3D at = o + d * (QVector3D::dotProduct(m_dragGrab - o, m_dragNormal) / denom);
    try {
        // (The grab once, as it starts: from there it keeps hold of that spot.)
        const cc::doc::Json r = live->drag(m_dragPath, cc::doc::Json::array({at.x(), at.y(), at.z()}),
                                           m_dragGrabbed ? cc::doc::Json() : cc::doc::Json::array({m_dragGrab.x(), m_dragGrab.y(), m_dragGrab.z()}));
        m_dragGrabbed = true;
        if (!r.value("ok", true))
            showStatus(QString::fromStdString(r.value("message", std::string())));   // (a loop that can't go there, by name)
    } catch (const std::exception& e) {
        showStatus(QString::fromUtf8(e.what()));
    }
}

void MainWindow::endOccurrenceDrag()
{
    if (m_dragPath.empty())
        return;
    m_dragPath.clear();
    // Fusion's: where it was dragged to is pending, not stored (Capture Position keeps it, Revert or Ctrl+Z puts it back).
    if (cc::doc::LiveAssembly* live = m_doc ? m_doc->assembly() : nullptr)
        live->endDrag();
    updatePositionState();
}

void MainWindow::schedulePositionState()
{
    if (!m_positionTimer) {
        m_positionTimer = new QTimer(this);
        m_positionTimer->setSingleShot(true);
        m_positionTimer->setInterval(60);   // (a drag's moves come every frame: told once they settle)
        connect(m_positionTimer, &QTimer::timeout, this, [this] { updatePositionState(); });
    }
    if (!m_positionTimer->isActive())
        m_positionTimer->start();
}

void MainWindow::updatePositionState()
{
    const bool pending = m_doc && m_doc->positionPending();
    std::vector<std::string> moved = pending ? m_doc->positionMoved() : std::vector<std::string>{};
    for (const char* id : {"capture_position", "revert_position"})
        for (QAction* a : findChildren<QAction*>(QLatin1String(id)))
            a->setEnabled(pending);
    if (pending == m_positionShown && moved == m_positionMoved)
        return;
    m_positionShown = pending;
    m_positionMoved = moved;
    m_browser->setMoved(std::set<std::string>(moved.begin(), moved.end()));
    m_timeline->setPositionPending(pending);
}

std::shared_ptr<cc::doc::Document> MainWindow::openDesign(const std::filesystem::path& path) const
{
    for (const auto& d : documents()) {
        const std::filesystem::path p = d ? d->path() : std::filesystem::path();
        std::error_code ec;
        if (!p.empty() && std::filesystem::equivalent(p, path, ec) && !ec)
            return d;
    }
    return nullptr;
}

std::string MainWindow::askSaveUpdated(const QString& name)
{
    if (m_nextAnswer) {
        const QString answer = *m_nextAnswer;
        m_nextAnswer.reset();
        return answer == QLatin1String("save") || answer == QLatin1String("yes") ? "save" : "leave";
    }
    if (m_workspaceRoot->m_scriptEntry && m_workspaceRoot->m_scriptDocument != m_doc)
        return "leave";   // never interrupt another document, or silently save the user's unrelated changes
    QMessageBox box(QMessageBox::Question, tr("Update"),
                    tr("%1 is open with changes of its own. Update brought it up to date in its tab: save it now, with your "
                       "changes?").arg(name),
                    QMessageBox::Save | QMessageBox::No, this);
    box.setInformativeText(tr("Not saved, what uses it takes its file as it was until it's saved."));
    box.button(QMessageBox::No)->setText(tr("Leave Unsaved"));
    box.setDefaultButton(QMessageBox::Save);
    return box.exec() == QMessageBox::Save ? "save" : "leave";
}

bool MainWindow::askFlexible(const QString& name)
{
    QString answer;
    if (m_nextAnswer) {
        answer = *m_nextAnswer;
        m_nextAnswer.reset();
    } else {
        QMessageBox box(QMessageBox::Question, tr("Insert Assembly"), tr("Insert %1 rigid or flexible?").arg(name),
                        QMessageBox::NoButton, this);
        box.setInformativeText(tr("Rigid: one piece, its joints as it was saved (Update brings it as it is then). "
                                  "Flexible: its parts and joints become this design's own, so its joints move here."));
        QPushButton* rigid = box.addButton(tr("Rigid"), QMessageBox::AcceptRole);
        QPushButton* flexible = box.addButton(tr("Flexible"), QMessageBox::AcceptRole);
        rigid->setObjectName("insert:rigid");
        flexible->setObjectName("insert:flexible");
        box.setDefaultButton(rigid);
        box.setEscapeButton(rigid);
        box.exec();
        answer = box.clickedButton() == flexible ? QStringLiteral("flexible") : QStringLiteral("rigid");
    }
    return answer == QLatin1String("flexible") || answer == QLatin1String("yes");
}

QString MainWindow::askMirrorPlane(const QString& name)
{
    // Which plane of its own to mirror it across (it's placed beside what's here after). Scripts: cc.app.next_answer("YZ").
    QString answer;
    if (m_nextAnswer) {
        answer = m_nextAnswer->toUpper();
        m_nextAnswer.reset();
    } else {
        QMessageBox box(QMessageBox::Question, tr("Insert Mirrored"), tr("Mirror %1 across which of its planes?").arg(name),
                        QMessageBox::NoButton, this);
        box.setInformativeText(tr("Its mirror image comes in as a component of its own, linked to the file: an Update brings "
                                  "the part's changes, mirrored, and joints on it hold."));
        QPushButton* yz = box.addButton(tr("YZ (left / right)"), QMessageBox::AcceptRole);
        QPushButton* xz = box.addButton(tr("XZ (front / back)"), QMessageBox::AcceptRole);
        QPushButton* xy = box.addButton(tr("XY (top / bottom)"), QMessageBox::AcceptRole);
        QPushButton* cancel = box.addButton(QMessageBox::Cancel);
        yz->setObjectName("insert:mirror_yz");
        xz->setObjectName("insert:mirror_xz");
        xy->setObjectName("insert:mirror_xy");
        box.setDefaultButton(yz);
        box.setEscapeButton(cancel);
        box.exec();
        answer = box.clickedButton() == yz ? QStringLiteral("YZ") : box.clickedButton() == xz ? QStringLiteral("XZ")
               : box.clickedButton() == xy ? QStringLiteral("XY") : QString();
    }
    return answer == QLatin1String("YZ") || answer == QLatin1String("XZ") || answer == QLatin1String("XY") ? answer : QString();
}

bool MainWindow::askImportAssembly(const QString& name)
{
    QString answer;
    if (m_nextAnswer) {
        answer = *m_nextAnswer;
        m_nextAnswer.reset();
    } else {
        QMessageBox box(QMessageBox::Question, tr("Import"), tr("%1 is an assembly. Import it as one?").arg(name), QMessageBox::NoButton, this);
        box.setInformativeText(tr("As an assembly: a component for each of its parts and sub-assemblies, placed as the file has them "
                                  "(a part used several times is one component placed again). Flat: all its bodies in one base feature."));
        QPushButton* assembly = box.addButton(tr("As an Assembly"), QMessageBox::AcceptRole);
        QPushButton* flat = box.addButton(tr("Flat"), QMessageBox::AcceptRole);
        assembly->setObjectName("import:assembly");
        flat->setObjectName("import:flat");
        box.setDefaultButton(assembly);
        box.setEscapeButton(flat);
        box.exec();
        answer = box.clickedButton() == flat ? QStringLiteral("flat") : QStringLiteral("assembly");
    }
    return answer == QLatin1String("assembly") || answer == QLatin1String("yes");
}

std::string MainWindow::askPosition(const cc::doc::Document& doc, const std::string& why)
{
    if (&doc != m_doc.get() && scriptProtects(&doc))
        throw cc::doc::OpError("The background document has uncaptured positions: call capture_position() or revert_position() before editing it");
    // Fusion's question when what's next needs the positions settled. (Scripts: cc.app.next_answer("capture" | "revert").)
    QString answer;
    if (m_nextAnswer) {
        answer = *m_nextAnswer;
        m_nextAnswer.reset();
    } else {
        QMessageBox box(QMessageBox::Question, tr("Capture Position"),
                        tr("Components of %1 have been moved and their positions haven't been captured.")
                            .arg(QString::fromStdString(doc.definition()->name)),
                        QMessageBox::NoButton, this);
        box.setInformativeText(tr("Capture Position keeps them where they are now; Revert puts them back where they were."));
        QPushButton* capture = box.addButton(tr("Capture Position"), QMessageBox::AcceptRole);
        QPushButton* revert = box.addButton(tr("Revert"), QMessageBox::DestructiveRole);
        box.setProperty("keybindScope", QStringLiteral("window/capture_position"));
        box.setProperty("keybindTitle", tr("Capture Position"));
        capture->setObjectName("position:capture");
        revert->setObjectName("position:revert");
        box.setDefaultButton(capture);
        box.setEscapeButton(capture);
        box.exec();
        answer = box.clickedButton() == revert ? QStringLiteral("revert") : QStringLiteral("capture");
    }
    const bool back = answer == QLatin1String("revert") || answer == QLatin1String("no") || answer == QLatin1String("discard");
    spdlog::info("positions not captured, before {}: {}", why, back ? "reverted" : "captured");
    showStatus(back ? tr("Moved components put back (Revert)") : tr("Positions captured"), 4000);
    schedulePositionState();
    return back ? "revert" : "capture";
}

void MainWindow::capturePosition()
{
    if (!m_doc)
        return;
    stopPlaying();
    try {
        if (const std::string made = m_doc->capturePosition(); !made.empty())
            showStatus(tr("Position captured: %1 on the timeline").arg(QString::fromStdString(made)), 4000);
        else
            showStatus(tr("Nothing has moved since the positions were captured"), 4000);
    } catch (const std::exception& e) {
        showStatus(QString::fromUtf8(e.what()));
    }
    updatePositionState();
}

void MainWindow::revertPosition()
{
    if (!m_doc)
        return;
    stopPlaying();
    if (m_doc->revertPosition())
        showStatus(tr("Moved components put back where the design has them"), 4000);
    updatePositionState();
}

std::string MainWindow::selectedOccurrence() const
{
    // The browser's row, else a body of it picked in the view (the component it's deepest in).
    for (const QString& key : m_browser->selectedKeys())
        if (key.startsWith(QLatin1String("occurrence:")))
            return key.mid(11).toStdString();
    for (const cc::render::SelectionItem& s : m_viewport->scene().selection) {
        std::string body, path;
        cc::doc::splitObjectId(s.object, body, path);
        if (!path.empty())
            return path;
    }
    return {};
}

void MainWindow::replaceComponent(std::string path)
{
    if (!m_doc)
        return;
    if (m_importing) {
        showStatus(tr("Still reading the last design: try again in a moment"), 4000);
        return;
    }
    if (path.empty())
        path = selectedOccurrence();
    if (path.empty()) {
        showStatus(tr("Replace Component: select a component first (its row in the browser, or a body of it in the view)"), 6000);
        return;
    }
    const auto def = m_doc->definition();
    const std::string last = path.substr(path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1);
    const cc::doc::Occurrence* occ = def->occurrence(last);
    if (!occ) {
        showStatus(tr("Replace Component: no component there any more"), 6000);
        return;
    }
    const QString name = QString::fromStdString(occ->name);
    const long placed = std::count_if(def->occurrences.begin(), def->occurrences.end(),
                                      [&](const cc::doc::Occurrence& o) { return o.component == occ->component; });
    const QString file = askFile(false, tr("Replace %1 with").arg(name), tr("CleanCAD designs (*.ccd *.cca);;Parts (*.ccd);;Assemblies (*.cca)"));
    if (file.isEmpty())
        return;
    // Fusion's "Replace all": every placement of its component, or just this one.
    bool all = false;
    if (placed > 1) {
        QString answer;
        if (m_nextAnswer) {
            answer = *m_nextAnswer;
            m_nextAnswer.reset();
        } else {
            QMessageBox box(QMessageBox::Question, tr("Replace Component"),
                            tr("%1 is placed %2 times. Replace all of them, or just this one?").arg(name).arg(placed), QMessageBox::NoButton, this);
            QPushButton* every = box.addButton(tr("All %1").arg(placed), QMessageBox::AcceptRole);
            QPushButton* one = box.addButton(tr("Just This One"), QMessageBox::AcceptRole);
            every->setObjectName("replace:all");
            one->setObjectName("replace:one");
            box.setDefaultButton(one);
            box.setEscapeButton(one);
            box.exec();
            answer = box.clickedButton() == every ? QStringLiteral("all") : QStringLiteral("one");
        }
        all = answer == QLatin1String("all") || answer == QLatin1String("yes");
    }
    const std::string source = file.toStdString();
    bool read = true;
    try {
        read = cc::doc::replaceNeedsRead(*m_doc, source, "", all);
    } catch (const std::exception& e) {
        showStatus(QString::fromUtf8(e.what()), 8000);
        return;
    }
    const QString fileName = QFileInfo(file).fileName();
    m_importing = true;
    showStatus(tr("Reading %1...").arg(fileName), 0);
    QApplication::setOverrideCursor(Qt::BusyCursor);
    auto doc = m_doc;
    QPointer<MainWindow> self(this);
    // (The file built off the main thread, the window live meanwhile; the swap itself is one op here.)
    QThreadPool::globalInstance()->start([doc, self, source, read, path, all, name, fileName] {
        cc::doc::Json prepared;
        std::string error;
        if (read) {
            try {
                prepared = cc::doc::prepareExternal(source);
            } catch (const std::exception& e) {
                error = e.what();
            } catch (...) {
                error = "that design couldn't be read";
            }
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, doc, prepared = std::move(prepared), error, source, path, all, name, fileName] {
            QApplication::restoreOverrideCursor();
            if (!self)
                return;
            self->m_importing = false;
            if (!error.empty()) {
                self->showStatus(QString::fromStdString(error), 8000);
                return;
            }
            try {
                const cc::doc::Json r = cc::doc::replaceOccurrence(*doc, path, source, prepared, "", all);
                QString said = all ? tr("Replaced every %1 with %2").arg(name, fileName) : tr("Replaced %1 with %2").arg(name, fileName);
                int troubled = 0;
                for (const auto& j : r.value("joints", cc::doc::Json::array()))
                    troubled += j.is_object() && !j.value("changes", cc::doc::Json::array()).empty();
                if (troubled)
                    said += tr(" (%n joint(s) to look at: the Reference Manager says which)", nullptr, troubled);
                self->showStatus(said, 8000);
            } catch (const std::exception& e) {
                self->showStatus(QString::fromUtf8(e.what()), 8000);
            }
        }, Qt::QueuedConnection);
    });
}

cc::doc::Json MainWindow::askAssemblyMirrorPlane(const QString& name)
{
    // The plane: one of the origin's, or a construction plane selected in the view (Fusion's Mirror's Mirror Plane).
    // Scripts: cc.app.next_answer("YZ" | "XZ" | "XY" | "selected").
    cc::doc::Json selected;
    QString selectedName;
    if (const auto r = m_doc ? m_doc->result() : nullptr; r && r->finalState && r->definition)
        for (const std::string& ref : m_viewport->view()->referenceSelection()) {
            if (ref.rfind("origin:", 0) == 0 && (ref == "origin:XY" || ref == "origin:XZ" || ref == "origin:YZ")) {
                selected = ref.substr(7);
                selectedName = QString::fromStdString(ref.substr(7));
                break;
            }
            if (ref.rfind("plane:", 0) != 0)
                continue;
            const std::string id = ref.substr(6);
            const auto it = r->finalState->planes.find(id);
            if (it == r->finalState->planes.end())
                continue;
            const gp_Ax3& f = it->second.frame;
            selected = {{"origin", {f.Location().X(), f.Location().Y(), f.Location().Z()}},
                        {"normal", {f.Direction().X(), f.Direction().Y(), f.Direction().Z()}}};
            const auto feature = r->definition->feature(id);
            selectedName = feature ? QString::fromStdString(feature->name) : QString::fromStdString(id);
            break;
        }
    QString answer;
    if (m_nextAnswer) {
        answer = *m_nextAnswer;
        m_nextAnswer.reset();
    } else {
        QMessageBox box(QMessageBox::Question, tr("Mirror Component"), tr("Mirror %1 across which plane?").arg(name), QMessageBox::NoButton, this);
        box.setInformativeText(tr("Its mirror image comes in as a component of its own, linked to the part's file (an Update follows "
                                  "it). To mirror across another plane, select a construction plane in the view first."));
        QPushButton* chosen = nullptr;
        if (!selected.is_null()) {
            chosen = box.addButton(tr("Selected (%1)").arg(selectedName), QMessageBox::AcceptRole);
            chosen->setObjectName("mirror:selected");
        }
        QPushButton* yz = box.addButton(tr("YZ"), QMessageBox::AcceptRole);
        QPushButton* xz = box.addButton(tr("XZ"), QMessageBox::AcceptRole);
        QPushButton* xy = box.addButton(tr("XY"), QMessageBox::AcceptRole);
        QPushButton* cancel = box.addButton(QMessageBox::Cancel);
        yz->setObjectName("mirror:yz");
        xz->setObjectName("mirror:xz");
        xy->setObjectName("mirror:xy");
        box.setDefaultButton(chosen ? chosen : yz);
        box.setEscapeButton(cancel);
        box.exec();
        const QAbstractButton* b = box.clickedButton();
        answer = b == chosen && chosen ? QStringLiteral("selected") : b == yz ? QStringLiteral("YZ") : b == xz ? QStringLiteral("XZ")
               : b == xy ? QStringLiteral("XY") : QString();
    }
    if (answer.compare(QLatin1String("selected"), Qt::CaseInsensitive) == 0)
        return selected;
    const QString up = answer.toUpper();
    if (up == QLatin1String("YZ") || up == QLatin1String("XZ") || up == QLatin1String("XY"))
        return up.toStdString();
    return {};
}

void MainWindow::mirrorComponent(std::string path)
{
    if (!m_doc)
        return;
    if (m_importing) {
        showStatus(tr("Still reading the last design: try again in a moment"), 4000);
        return;
    }
    if (path.empty())
        path = selectedOccurrence();
    if (path.empty()) {
        showStatus(tr("Mirror Component: select a component first (its row in the browser, or a body of it in the view)"), 6000);
        return;
    }
    cc::doc::Json plan;
    try {
        const auto def = m_doc->definition();
        const std::string last = path.substr(path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1);
        const cc::doc::Occurrence* occ = def->occurrence(last);
        const QString name = occ ? QString::fromStdString(occ->name) : QString::fromStdString(path);
        const cc::doc::Json plane = askAssemblyMirrorPlane(name);
        if (plane.is_null())
            return;
        plan = cc::doc::planMirrorOccurrence(*m_doc, path, plane);
    } catch (const std::exception& e) {
        showStatus(QString::fromUtf8(e.what()), 8000);
        return;
    }
    const QString name = QString::fromStdString(plan.value("name", path));
    m_importing = true;
    QApplication::setOverrideCursor(Qt::BusyCursor);
    auto doc = m_doc;
    QPointer<MainWindow> self(this);
    // (The file read off the main thread when it must be; the insert itself is one undo step here.)
    QThreadPool::globalInstance()->start([doc, self, plan, name] {
        cc::doc::Json prepared;
        std::string error;
        if (plan.value("read", true)) {
            try {
                prepared = cc::doc::prepareExternal(plan.at("source").get<std::string>(), plan.value("configuration", std::string()));
            } catch (const std::exception& e) {
                error = e.what();
            } catch (...) {
                error = "that design couldn't be read";
            }
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, doc, plan, prepared = std::move(prepared), error, name] {
            QApplication::restoreOverrideCursor();
            if (!self)
                return;
            self->m_importing = false;
            if (!error.empty()) {
                self->showStatus(QString::fromStdString(error), 8000);
                return;
            }
            try {
                cc::doc::applyMirrorOccurrence(*doc, plan, prepared);
                self->showStatus(tr("Mirrored %1").arg(name), 6000);
            } catch (const std::exception& e) {
                self->showStatus(QString::fromUtf8(e.what()), 8000);
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::savePose(std::string name)
{
    if (!m_doc)
        return;
    if (name.empty()) {
        const auto def = m_doc->definition();
        QString suggested;
        for (int n = 1;; ++n) {
            suggested = tr("Pose %1").arg(n);
            if (std::none_of(def->namedPoses.begin(), def->namedPoses.end(),
                             [&](const cc::doc::NamedPose& p) { return p.name == suggested.toStdString(); }))
                break;
        }
        if (!askText(tr("Save Pose"), tr("Name"), suggested))
            return;
        name = suggested.toStdString();
    }
    // (Moves not captured go in as they're seen: the pose keeps them, nothing settled.)
    if (op("pose.save", {{"name", name}}) != nullptr)
        showStatus(tr("Pose %1 kept: double-click it in the browser's Poses to switch to it").arg(QString::fromStdString(name)), 5000);
}

void MainWindow::showPosition(const std::string& id)
{
    // Fusion's Position on the timeline: what it moves and the joints it sets, said (Delete or suppress it from the timeline; a
    // new capture after it has the last word).
    const auto def = m_doc ? m_doc->definition() : nullptr;
    const cc::doc::FeaturePtr f = def ? def->feature(id) : nullptr;
    if (!f)
        return;
    const auto occName = [&](const std::string& path) {
        QStringList names;
        size_t at = 0;
        while (at <= path.size()) {
            const size_t slash = path.find('/', at);
            const std::string step = path.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
            const cc::doc::Occurrence* o = def->occurrence(step);
            names << QString::fromStdString(o ? o->name : step);
            if (slash == std::string::npos)
                break;
            at = slash + 1;
        }
        return names.join(QStringLiteral(" / "));
    };
    QStringList lines;
    if (const auto p = f->data.find("poses"); p != f->data.end() && p->is_object())
        for (auto e = p->begin(); e != p->end(); ++e) {
            const auto& t = e.value();
            lines << (t.is_array() && t.size() == 12
                          ? tr("%1, at (%2, %3, %4) mm").arg(occName(e.key())).arg(t[3].get<double>(), 0, 'f', 2).arg(t[7].get<double>(), 0, 'f', 2)
                                .arg(t[11].get<double>(), 0, 'f', 2)
                          : occName(e.key()));
        }
    if (const auto v = f->data.find("values"); v != f->data.end() && v->is_object())
        for (auto e = v->begin(); e != v->end(); ++e) {
            const std::string key = e.key(), jid = key.substr(0, key.find('@'));
            const cc::doc::FeaturePtr j = def->feature(jid);
            const auto type = j ? cc::assembly::jointTypeFromName(j->data.value("type", std::string())) : std::nullopt;
            const std::vector<std::string> names = type ? cc::doc::jointValueNames(*type) : std::vector<std::string>{};
            QStringList parts;
            for (size_t k = 0; k < e.value().size() && e.value()[k].is_number(); ++k) {
                const std::string n = k < names.size() ? names[k] : "value";
                const bool length = n.rfind("slide", 0) == 0;
                const double x = e.value()[k].get<double>() * (length ? 1.0 : 180.0 / 3.14159265358979323846);
                parts << QStringLiteral("%1 %2 %3").arg(QString::fromStdString(n)).arg(x, 0, 'f', 2).arg(length ? QStringLiteral("mm") : QStringLiteral("deg"));
            }
            const std::string where = key.find('@') == std::string::npos ? std::string() : key.substr(key.find('@') + 1);
            lines << tr("%1%2: %3").arg(QString::fromStdString(j ? j->name : jid), where.empty() ? QString() : QStringLiteral(" (in %1)").arg(occName(where)),
                                       parts.join(QStringLiteral(", ")));
        }
    QMessageBox box(QMessageBox::Information, QString::fromStdString(f->name),
                    lines.isEmpty() ? tr("%1 moves nothing that's still here.").arg(QString::fromStdString(f->name))
                                    : tr("%1 puts these where they were captured:").arg(QString::fromStdString(f->name)),
                    QMessageBox::Ok, this);
    box.setObjectName("position:dialog");
    box.setInformativeText(lines.join(QLatin1Char('\n')) +
                           tr("\n\nRoll the marker back before it, suppress it or delete it from the timeline to have them stand as before it."));
    box.exec();
}

ToolHost MainWindow::toolHost()
{
    ToolHost host;
    host.viewport = m_viewport;
    host.last = [this] { return m_last; };
    host.document = [this] { return m_doc; };
    host.status = [this](const QString& m) { showStatus(m, 6000); };
    host.askFile = [this](bool save, const QString& title, const QString& filter, const QString& suggested) { return askFile(save, title, filter, suggested); };
    host.askFolder = [this](const QString& title) {
        if (m_nextFile) { const auto answer = *m_nextFile; m_nextFile.reset(); return answer; }
        return QFileDialog::getExistingDirectory(this, title);
    };
    host.sketchAt = [this](QPointF at) { return m_sketch ? m_sketch->referenceAt(at) : std::string(); };
    host.previewSection = [this](std::optional<cc::doc::SectionCells> cells, const std::string& editing) {
        m_sectionPreview = std::move(cells);
        m_sectionEditing = editing;
        if (m_last)
            m_viewport->setScene(sceneObjects(m_last), false);
    };
    host.play = [this](const std::string& spec) { play(spec); };
    host.stopPlaying = [this] { stopPlaying(); };
    host.update = [this](const std::string& ref, std::function<void(const cc::doc::Json&, const QString&)> done) {
        startUpdate(ref, std::move(done));
    };
    host.showExtra = [this](std::vector<cc::render::SceneObject> objects) {
        m_extraObjects = std::move(objects);
        if (m_last)
            m_viewport->setScene(sceneObjects(m_last), false);
    };
    host.showOriginPlanes = [this](bool on) {
        m_toolPlanes = on;
        updateOrigin();
    };
    return host;
}

void MainWindow::startSection(const std::string& editing)
{
    if (!m_doc)
        newDocument();
    endTool();
    endFeature();
    finishSketch();
    m_tool = std::make_unique<SectionTool>(toolHost(), editing);
    connect(m_tool.get(), &ViewTool::finished, this, [this] {
        QMetaObject::invokeMethod(this, [this] { endTool(); }, Qt::QueuedConnection);
    });
}

void MainWindow::applySections(std::vector<cc::render::SceneObject>& objects, const cc::doc::RegenResultPtr& r) const
{
    // Every section shown as one arrangement of planes, a cell kept where each of them keeps it: planar ones take their
    // planes' far sides, zonal ones their removed zones (cc/doc/Section.h).
    cc::doc::SectionCells cells;
    for (const cc::doc::SectionAnalysis& s : r->definition->sections) {
        if (s.id == m_sectionEditing || !m_browser->isShown("analysis:" + s.id))
            continue;
        if (const auto c = cc::doc::sectionCells(*r->finalState, s); c && !cells.add(*c))
            spdlog::warn("section: {} not shown: more planes than can be cut at once", s.name);
    }
    if (m_sectionPreview && !cells.add(*m_sectionPreview))
        spdlog::warn("section: the dialog's not shown: more planes than can be cut at once");
    if (cells.empty()) {
        m_sectionCuts.clear();
        return;
    }
    const std::vector<cc::doc::SectionPlane>& planes = cells.planes;
    std::string keptKey;
    for (char k : cells.kept)
        keptKey += k ? '1' : '0';
    // Each object's planes in its own coordinates (its mesh is its component's), and so its key.
    const auto localPlanes = [&planes](const cc::render::SceneObject& o) {
        std::vector<cc::kernel::SlicePlane> local;
        for (const cc::doc::SectionPlane& p : planes)
            local.push_back({p.point, p.normal});
        if (!o.transform.isIdentity()) {
            const QMatrix4x4 inv = o.transform.inverted();
            for (cc::kernel::SlicePlane& p : local) {
                const QVector3D at = inv.map(QVector3D(float(p.point[0]), float(p.point[1]), float(p.point[2])));
                const QVector3D n = inv.mapVector(QVector3D(float(p.normal[0]), float(p.normal[1]), float(p.normal[2])));
                p.point = {at.x(), at.y(), at.z()};
                p.normal = {n.x(), n.y(), n.z()};
            }
        }
        return local;
    };
    const auto keyOf = [&keptKey](const cc::render::SceneObject& o, const std::vector<cc::kernel::SlicePlane>& local) {
        std::string key = std::to_string(reinterpret_cast<std::uintptr_t>(o.mesh.get())) + "/";
        char text[256];
        for (const auto& p : local) {
            std::snprintf(text, sizeof text, "%.6f,%.6f,%.6f,%.6f,%.6f,%.6f;", p.point[0], p.point[1], p.point[2],
                          p.normal[0], p.normal[1], p.normal[2]);
            key += text;
        }
        return key + "|" + keptKey;
    };
    // Every body not cut already (in the cache), on as many threads as there are.
    const std::vector<char>& kept = cells.kept;
    const auto cut = [&kept](const std::shared_ptr<const cc::kernel::MeshData>& source, const std::vector<cc::kernel::SlicePlane>& planes) {
        SectionCut out;
        out.source = source;
        out.kept = source;
        const cc::kernel::SectionMesh s = cc::kernel::sectionMesh(*source, planes, kept);
        if (s.state == cc::kernel::SliceResult::State::Removed) {
            out.removed = true;
            out.kept = nullptr;
        } else if (s.state == cc::kernel::SliceResult::State::Cut) {
            out.kept = s.kept;
            out.caps = s.caps;
        }
        return out;
    };
    if (m_sectionCuts.size() > 512)
        m_sectionCuts.clear();
    struct Job {
        std::string key;
        std::shared_ptr<const cc::kernel::MeshData> mesh;
        std::vector<cc::kernel::SlicePlane> planes;
    };
    std::vector<Job> todo;
    std::vector<std::string> keys;
    keys.reserve(objects.size());
    std::set<std::string> queued;
    for (const auto& o : objects) {
        std::string key;
        if (o.mesh) {
            auto local = localPlanes(o);
            key = keyOf(o, local);
            if (!m_sectionCuts.count(key) && queued.insert(key).second)
                todo.push_back({key, o.mesh, std::move(local)});
        }
        keys.push_back(std::move(key));
    }
    std::vector<SectionCut> done(todo.size());
    {
        std::atomic<size_t> next{0};
        auto work = [&] {
            for (size_t i = next++; i < todo.size(); i = next++)
                done[i] = cut(todo[i].mesh, todo[i].planes);
        };
        const unsigned threads = std::min<unsigned>(std::max(1u, std::thread::hardware_concurrency()), unsigned(todo.size()));
        std::vector<std::thread> pool;
        for (unsigned i = 1; i < threads; ++i)
            pool.emplace_back(work);
        work();
        for (std::thread& t : pool)
            t.join();
    }
    for (size_t i = 0; i < todo.size(); ++i)
        m_sectionCuts[todo[i].key] = std::move(done[i]);

    std::vector<cc::render::SceneObject> caps;
    for (size_t index = 0; index < objects.size(); ++index) {
        cc::render::SceneObject& o = objects[index];
        if (!o.mesh)
            continue;
        const SectionCut& c = m_sectionCuts[keys[index]];
        if (c.removed) {
            o.visible = false;   // (it stays in the list: the browser's and the selection's)
            continue;
        }
        if (c.kept != o.mesh) {
            o.mesh = c.kept;
            o.shape = {};   // (no finer mesh of the whole body for close-ups)
        }
        int n = 0;
        for (const auto& mesh : c.caps) {
            cc::render::SceneObject cap;
            cap.id = "section:cap:" + o.id + ":" + std::to_string(n++);
            cap.mesh = mesh;
            cap.transform = o.transform;
            // The cut in the body's own colour (SolidWorks'): its appearance, material or component colour, so each part's
            // section reads apart from its neighbours'; a body with none of its own, the cut picked out in orange.
            const bool own = o.color.isValid() && o.color.rgb() != theme::pal().modelBody.rgb();
            cap.color = own ? o.color : theme::pal().sectionCap;
            cap.opacity = o.opacity;
            cap.visible = o.visible;
            cap.pickable = false;
            cap.occludes = true;
            caps.push_back(std::move(cap));
        }
    }
    objects.insert(objects.end(), std::make_move_iterator(caps.begin()), std::make_move_iterator(caps.end()));
}

template <class T>
void MainWindow::startTool(auto&&... args)
{
    if (!m_doc)
        newDocument();
    endTool();
    endFeature();
    if (m_dataPanel)
        m_dataPanel->hide();   // (a command started: the Data Panel's done with, not left over the view)
    m_tool = std::make_unique<T>(toolHost(), std::forward<decltype(args)>(args)...);
    connect(m_tool.get(), &ViewTool::finished, this, [this] {
        QMetaObject::invokeMethod(this, [this] { endTool(); }, Qt::QueuedConnection);
    });
    updateQuickMeasure();   // (off while a tool's on)
}

void MainWindow::endTool()
{
    m_tool.reset();
    updateQuickMeasure();
}

void MainWindow::showParameters()
{
    if (!m_params) {
        m_params = new ParametersDialog(this);
        m_params->setDocument(m_doc);
    }
    m_params->show();
    m_params->raise();
    m_params->activateWindow();
    m_params->refresh();
}

void MainWindow::onResult(cc::doc::RegenResultPtr r)
{
    if (!r || (m_shownGeneration && r->generation < m_shownGeneration))
        return;
    m_shownGeneration = r->generation;
    m_last = r;
    if (m_doc) rememberGitPreview(*m_doc);
    // Each part timed (ui_state()["on_result_ms"]; logged when it all takes more than 100 ms) and named for the stall
    // watchdog's log.
    cc::doc::StallScope stall("onResult");
    QElapsedTimer lapTimer;
    lapTimer.start();
    nlohmann::json laps = nlohmann::json::object();
    std::optional<cc::doc::StallScope> part;
    const auto lap = [&](const char* finished, const char* next) {
        laps[finished] = double(lapTimer.nsecsElapsed()) / 1e6;
        lapTimer.restart();
        part.reset();
        if (next)
            part.emplace(next);
    };
    part.emplace("pictures");
    showAnnotations(r);
    lap("pictures", "sceneObjects");
    std::vector<cc::render::SceneObject> objects = sceneObjects(r);
    lap("sceneObjects", "setScene");
    m_previewShown = false;
    // Fit when a design is first shown with something in it (one opened); afterwards the camera stays where the user put it.
    // A new design's first showing (empty) counts too: its first extrude doesn't refit the view the sketch was drawn in
    // (it zoomed, and the body looked another size than drawn).
    bool fit = false;
    if (m_fittedUuid != r->definition->uuid) {
        m_fittedUuid = r->definition->uuid;
        fit = !objects.empty() || !r->definition->features.empty();
    }
    // Placed parts this result moves (a joint made, edited or undone): where they were, to glide from.
    std::map<std::string, QMatrix4x4> wasAt;
    const bool sameDesign = m_glideUuid == r->definition->uuid;
    m_glideUuid = r->definition->uuid;
    if (sameDesign && !fit) {
        // (Mid-glide already: from where they are now, on to where this one puts them.)
        m_glide.reset();
        for (const cc::render::SceneObject& o : m_viewport->scene().objects())
            if (o.id.find('@') != std::string::npos)
                wasAt[o.id] = o.transform;
    }
    m_viewport->setScene(std::move(objects), fit);
    updatePictures(r);
    updateTendons(m_doc ? m_doc->liveFor(r->assembly.get()) : nullptr, false);
    lap("setScene", "flagErrors");
    flagErrors(r);
    glideFrom(wasAt);
    lap("flagErrors", "sketch");
    if (m_sketch)
        m_sketch->setResult(r);
    lap("sketch", "browser");
    m_browser->setDocumentPath(m_doc ? m_doc->path().string() : std::string());
    m_browser->setResult(r, m_sketch ? m_sketch->featureId() : std::string());
    lap("browser", "timeline");
    m_timeline->setResult(r);
    lap("timeline", "position");
    updatePositionState();
    lap("position", "params");
    if (m_params)
        m_params->refresh();
    if (m_sketchDrag && !m_sketchDrag->active && r->generation >= m_sketchDrag->waitGeneration)
        m_sketchDrag.reset();
    lap("params", "reference");
    updateReference();
    updateTitle();
    lap("reference", "dialogs");
    if (m_feature)
        m_feature->modelChanged();   // its preview, against the model as it is now
    if (m_tool)
        m_tool->modelChanged();
    if (m_drawing)
        m_drawing->modelChanged();
    lap("dialogs", nullptr);
    double total = 0;
    for (const auto& [k, v] : laps.items())
        total += v.get<double>();
    laps["total"] = total;
    m_onResultMs = laps;
    if (total > 100)
        spdlog::info("onResult {:.0f} ms ({} features): {}", total, r->records.size(), laps.dump());
    // Once it's been still a moment, what each design built is kept beside its journal, so a crash or a restart recovers it
    // without building it again: every design shown, not just this one (Document::keepStateForRecovery; written off this
    // thread). An agent's designs, worked on in tabs behind this one, had none kept, and replayed from nothing next start.
    if (!m_keepState) {
        m_keepState = new QTimer(this);
        m_keepState->setInterval(2000);
        connect(m_keepState, &QTimer::timeout, this, [this] {
            for (const auto& d : m_shown)
                d->keepStateForRecovery(true);
        });
        m_keepState->start();
    }
}

void MainWindow::glideFrom(const std::map<std::string, QMatrix4x4>& wasAt)
{
    // Placed parts the scene just set moved: from where they were, eased there (a joint made, edited, undone, or previewed).
    if (!wasAt.empty()) {
        Glide g;
        auto& scene = m_viewport->scene();
        for (size_t i = 0; i < scene.objects().size(); ++i) {
            const auto& o = scene.objects()[i];
            const auto it = wasAt.find(o.id);
            if (it == wasAt.end() || qFuzzyCompare(it->second, o.transform))
                continue;
            bool moved = false;
            for (int k = 0; k < 16 && !moved; ++k)
                moved = std::abs(it->second.constData()[k] - o.transform.constData()[k]) > 1e-4f;
            if (moved)
                g.moves.emplace_back(i, it->second, o.transform);
        }
        if (!g.moves.empty()) {
            for (const auto& [i, from, to] : g.moves)
                scene.setTransform(i, from);
            g.list = scene.listVersion();
            g.started = QDateTime::currentMSecsSinceEpoch();
            m_glide = std::move(g);
            if (!m_glideTimer) {
                m_glideTimer = new QTimer(this);
                m_glideTimer->setInterval(15);
                connect(m_glideTimer, &QTimer::timeout, this, &MainWindow::stepGlide);
            }
            m_glideTimer->start();
        }
    }
}

namespace {

QMatrix4x4 toMatrix(const cc::assembly::Xform& x)
{
    return QMatrix4x4(float(x.r(0, 0)), float(x.r(0, 1)), float(x.r(0, 2)), float(x.p[0]),
                      float(x.r(1, 0)), float(x.r(1, 1)), float(x.r(1, 2)), float(x.p[1]),
                      float(x.r(2, 0)), float(x.r(2, 1)), float(x.r(2, 2)), float(x.p[2]),
                      0.f, 0.f, 0.f, 1.f);
}

} // namespace

namespace {
// A rigid placement between two, eased: the rotation turned (slerp), the origin slid.
QMatrix4x4 between(const QMatrix4x4& a, const QMatrix4x4& b, float t)
{
    auto rot = [](const QMatrix4x4& m) {
        float r[9];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                r[i * 3 + j] = m(i, j);
        return QQuaternion::fromRotationMatrix(QMatrix3x3(r));
    };
    const QQuaternion q = QQuaternion::slerp(rot(a), rot(b), t);
    const QVector3D p = a.column(3).toVector3D() * (1 - t) + b.column(3).toVector3D() * t;
    QMatrix4x4 m;
    m.translate(p);
    m.rotate(q);
    return m;
}
} // namespace

void MainWindow::stepGlide()
{
    auto& scene = m_viewport->scene();
    if (!m_glide || m_glide->list != scene.listVersion()) {
        m_glide.reset();
        if (m_glideTimer)
            m_glideTimer->stop();
        return;
    }
    constexpr double kMs = 450;
    const double t = std::clamp(double(QDateTime::currentMSecsSinceEpoch() - m_glide->started) / kMs, 0.0, 1.0);
    const float e = float(1 - std::pow(1 - t, 3));   // ease out
    for (const auto& [i, from, to] : m_glide->moves)
        if (i < scene.objects().size())
            scene.setTransform(i, t >= 1 ? to : between(from, to, e));
    m_viewport->sceneChanged();
    if (t >= 1) {
        m_glide.reset();
        m_glideTimer->stop();
    }
}

void MainWindow::finishPendingOk()
{
    // (Scripts: OK pressed on a dialog whose check was still running commits in the background; they see it done.)
    QElapsedTimer t;
    t.start();
    const bool waited = m_feature && m_feature->okWaiting();
    while (m_feature && m_feature->okWaiting() && t.elapsed() < 30000)
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents | QEventLoop::WaitForMoreEvents, 20);
    if (waited)
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);   // (its end, queued)
}

void MainWindow::finishGlide()
{
    if (!m_glide)
        return;
    m_glide->started = 0;   // (its end)
    stepGlide();
}

void MainWindow::applyAssemblyMoves(cc::doc::LiveAssembly& live)
{
    // Seen in section: what moves is cut anew where it is now.
    if ((!m_sectionCuts.empty() || m_sectionPreview) && m_last) {
        live.clearChanged();
        m_viewport->setScene(sceneObjects(m_last), false);
        updateTendons(&live, false);
        followJoints(live);
        if (m_jog)
            m_jog->refresh();
        schedulePositionState();
        return;
    }
    auto& scene = m_viewport->scene();
    const cc::doc::Assembly& a = live.assembly();
    if (m_partObjectsList != scene.listVersion() || m_partObjectsOf != &a) {
        m_partObjects.assign(a.instances.size(), {});
        std::string body, path;
        for (size_t i = 0; i < scene.objects().size(); ++i) {
            cc::doc::splitObjectId(scene.objects()[i].id, body, path);
            if (path.empty())
                continue;
            if (const int part = a.instanceOf(path); part >= 0)
                m_partObjects[size_t(part)].push_back(i);
        }
        m_partObjectsList = scene.listVersion();
        m_partObjectsOf = &a;
    }
    for (const int part : live.changed()) {
        const QMatrix4x4 m = toMatrix(live.pose(part));
        for (const size_t i : m_partObjects[size_t(part)]) {
            scene.setTransform(i, m);
            ++m_transformsApplied;
            if (m_glide)   // (a drag or a drive takes it from here: it glides no more)
                std::erase_if(m_glide->moves, [i](const auto& mv) { return std::get<0>(mv) == i; });
        }
    }
    updateTendons(&live, true);
    live.clearChanged();
    m_viewport->sceneChanged();
    followJoints(live);
    if (m_jog)
        m_jog->refresh();   // (the jog's handles ride the joint's origin)
    schedulePositionState();
}

void MainWindow::updateDeformations(const cc::doc::LiveAssembly* live, bool deform)
{
    m_deformationReadout = cc::doc::Json::array();
    if (!m_last || !m_last->definition) return;
    if (m_deformationDocument != m_last->definition->uuid) {
        m_deformationCache.clear();
        m_deformationDocument = m_last->definition->uuid;
    }
    auto& scene = m_viewport->scene();
    std::set<std::string> kept;
    for (const auto& f : m_last->definition->features) {
        if (f->type != "deformation" || f->suppressed) continue;
        const int index = scene.indexOf(f->id + ".b0");
        if (index < 0) continue; // Rolled back, another branch or an unavailable attachment.
        kept.insert(f->id);
        auto& cache = m_deformationCache[f->id];
        try {
            const auto recipe = cc::doc::placedDeformation(f->data.at("recipe"), m_last->assembly.get(), live);
            if (!cache.mesh || cache.recipe != recipe) {
                const auto sample = cc::doc::sampleDeformation(recipe);
                cache.mesh = sample.mesh; cache.info = sample.info; cache.recipe = recipe;
                ++cache.updates;
            } else ++cache.hits;
            if (deform && scene.objects()[size_t(index)].mesh != cache.mesh)
                scene.setDeformedMesh(size_t(index), cache.mesh);
            auto row = cache.info;
            row["id"] = f->id; row["name"] = f->name;
            row["visible"] = scene.objects()[size_t(index)].visible;
            row["updates"] = cache.updates; row["cache_hits"] = cache.hits;
            m_deformationReadout.push_back(std::move(row));
        } catch (const std::exception& error) {
            cache.mesh.reset();
            if (deform) scene.setDeformedMesh(size_t(index), {});
            m_deformationReadout.push_back({{"id",f->id},{"name",f->name},{"error",error.what()},{"visible",false}});
        }
    }
    std::erase_if(m_deformationCache, [&](const auto& entry) { return !kept.count(entry.first); });
}

void MainWindow::updateTendons(const cc::doc::LiveAssembly* live, bool deform)
{
    updateDeformations(live, deform);
    m_tendonReadout = cc::doc::Json::array();
    auto& scene = m_viewport->scene();
    const auto settings = m_last && m_last->definition ? cc::doc::tendonDisplay(*m_last->definition) : cc::doc::Json::object();
    const bool enabled = settings.value("enabled", false);
    if (m_last && m_last->definition) {
        for (const auto& feature : m_last->definition->features) {
            if (feature->type != "tendon" || feature->suppressed) continue;
            const int index = scene.indexOf(feature->id + ".b0");
            try {
                const auto route = cc::doc::placedTendon(feature->data.at("route"), m_last->assembly.get(), live);
                auto row = cc::doc::tendonReadout(route, settings);
                if (index >= 0) {
                    if (deform) scene.setDeformedMesh(size_t(index), cc::doc::tendonMesh(route));
                    const auto& o = scene.objects()[size_t(index)];
                    const QColor color(QString::fromStdString(row.at("color").get<std::string>()));
                    if (enabled && o.color != color) scene.setAppearance(size_t(index), color, o.opacity);
                    row["visible"] = o.visible && o.mesh && !o.mesh->empty();
                    if (o.mesh) {
                        row["bounds_min_mm"] = o.mesh->boundsMin;
                        row["bounds_max_mm"] = o.mesh->boundsMax;
                        row["triangles"] = o.mesh->triangleCount();
                    }
                } else row["visible"] = false;
                m_tendonReadout.push_back(std::move(row));
            } catch (const std::exception& error) {
                if (index >= 0 && deform) scene.setDeformedMesh(size_t(index), {});
                m_tendonReadout.push_back({{"name", feature->name}, {"error", error.what()}, {"visible", false}});
                spdlog::warn("Tendon {}: {}", feature->name, error.what());
            }
        }
    }
    if (!enabled) {
        if (m_tendonDock) m_tendonDock->hide();
        return;
    }
    if (!m_tendonDock) {
        m_tendonDock = new QDockWidget(tr("Tendon length change"), this);
        m_tendonDock->setObjectName("tendon:readout");
        m_tendonDock->setMinimumWidth(440);
        m_tendonDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
        auto* panel = new QWidget(m_tendonDock);
        auto* layout = new QVBoxLayout(panel);
        m_tendonLegend = new QLabel(panel);
        m_tendonLegend->setWordWrap(true);
        m_tendonLegend->setObjectName("tendon:legend");
        layout->addWidget(m_tendonLegend);
        m_tendonTable = new QTableWidget(0, 4, panel);
        m_tendonTable->setObjectName("tendon:lengths");
        m_tendonTable->setHorizontalHeaderLabels({tr("Tendon"), tr("Length (mm)"), tr("Change (mm)"), tr("Capstan (turns)")});
        m_tendonTable->verticalHeader()->hide();
        m_tendonTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_tendonTable->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_tendonTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        layout->addWidget(m_tendonTable);
        m_tendonDock->setWidget(panel);
        addDockWidget(Qt::RightDockWidgetArea, m_tendonDock);
        resizeDocks({m_tendonDock}, {460}, Qt::Horizontal);
    }
    const double scale = settings.value("scale_mm", 10.0);
    m_tendonLegend->setText(tr("Reference: %1<br><span style='color:%3'>Shorter: −%2 mm</span> &nbsp; 0 mm &nbsp; "
                             "<span style='color:%4'>Longer: +%2 mm</span><br>Colours saturate at these limits. — means no reference or capstan radius.")
        .arg(QString::fromStdString(settings.value("reference", std::string("Current pose"))).toHtmlEscaped()).arg(scale, 0, 'g', 5)
        .arg(theme::kTendonShorter.name(), theme::kTendonLonger.name()));
    m_tendonTable->setRowCount(int(m_tendonReadout.size()));
    for (size_t i = 0; i < m_tendonReadout.size(); ++i) {
        const auto& row = m_tendonReadout[i];
        const char* keys[] = {"name", "length_mm", "change_mm", "capstan_turns"};
        for (int col = 0; col < 4; ++col) {
            auto* item = m_tendonTable->item(int(i), col);
            if (!item) { item = new QTableWidgetItem; m_tendonTable->setItem(int(i), col, item); }
            const auto it = row.find(keys[col]);
            item->setText(it == row.end() || it->is_null() ? QStringLiteral("—") : col == 0
                ? QString::fromStdString(it->get<std::string>()) : QString::number(it->get<double>(), 'f', 3));
            if (col == 0 && row.contains("color")) {
                QPixmap swatch(12, 12);
                swatch.fill(Qt::transparent);
                QPainter painter(&swatch);
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor(QString::fromStdString(row["color"])));
                painter.drawEllipse(1, 1, 10, 10);
                painter.end();
                item->setIcon(QIcon(swatch));   // neutral colours must not make table text unreadable
            }
            item->setToolTip(QString::fromStdString(row.value("error", std::string())));
        }
    }
    m_tendonDock->show();
}

void MainWindow::followJoints(const cc::doc::LiveAssembly& live)
{
    const auto r = m_last;
    if ((m_glyphDrawn.empty() && m_originDrawn.empty()) || !r || !r->assembly || &live.assembly() != r->assembly.get())
        return;
    // Where each is now; what hasn't moved is left alone (and with nothing moved, nothing's touched).
    std::map<std::string, QVector3D> glyphs;
    for (const auto& [key, at] : jointOrigins(*r, &live)) {
        const auto it = m_glyphDrawn.find("joint:" + key);
        if (it != m_glyphDrawn.end() && (it->second - at).lengthSquared() > 1e-12f)
            glyphs.emplace(it->first, at);
    }
    std::map<std::string, std::pair<QMatrix4x4, cc::assembly::Xform>> origins;   // id: (old to new, new)
    for (const auto& [id, was] : m_originDrawn) {
        const auto now = cc::doc::jointOriginWorld(*r, id.substr(12), &live);
        if (now && !now->near(was, 1e-9, 1e-12))
            origins.emplace(id, std::make_pair(toMatrix(*now) * toMatrix(was).inverted(), *now));
    }
    if (glyphs.empty() && origins.empty())
        return;
    auto patch = [&](cc::render::Reference& ref) {
        for (auto& p : ref.points) {
            if (p.id.size() < 7 || p.id[0] != 'j')
                continue;
            if (const auto g = glyphs.find(p.id); g != glyphs.end())
                p.p = g->second;
            else if (const auto o = origins.find(p.id); o != origins.end())
                p.p = o->second.first.map(p.p);
        }
        if (!origins.empty())
            for (auto& l : ref.lines)
                if (l.id.size() > 12 && l.id[0] == 'j')
                    if (const auto o = origins.find(l.id); o != origins.end()) {
                        l.a = o->second.first.map(l.a);
                        l.b = o->second.first.map(l.b);
                    }
    };
    patch(m_refBase);   // (what the origin's drawn over next time)
    m_viewport->view()->editReference(patch);
    for (const auto& [id, at] : glyphs)
        m_glyphDrawn[id] = at;
    for (const auto& [id, o] : origins)
        m_originDrawn[id] = o.second;
}

struct MainWindow::Playing {
    cc::doc::LiveAssembly::MotionPlan plan;
    std::string dragPath;
    cc::doc::Json grab;
    std::vector<std::pair<double, std::array<double, 3>>> track;
    double duration = 0;
    bool repeats = false;
    bool done = false;
    int frames = 0, stuck = 0, limited = 0;
    double solveTotal = 0, solveMax = 0, applyTotal = 0, applyMax = 0, lastAt = -1;
    std::vector<double> intervals;
    // A named pose gone to through the joints (activatePose): its plan, and the op that lands it once it's there.
    std::shared_ptr<cc::doc::LiveAssembly::PosePlan> pose;
    const cc::doc::Assembly* poseOf = nullptr;
    std::string poseName;
    std::function<void(double)> step;
    QElapsedTimer clock;
    QTimer* fallback = nullptr;   // steps it when no frames come (minimized, offscreen)
};

void MainWindow::play(const std::string& specText)
{
    using cc::doc::Json;
    stopPlaying();
    cc::doc::LiveAssembly* live = m_doc ? m_doc->assembly() : nullptr;
    if (!live)
        throw cc::doc::FeatureError("this design has no occurrences or joints");
    const Json spec = Json::parse(specText);
    auto p = std::make_shared<Playing>();
    if (spec.contains("drag")) {
        p->dragPath = spec["drag"].get<std::string>();
        p->grab = spec.value("grab", Json());
        for (const Json& k : spec.value("track", Json::array()))
            p->track.push_back({k.at(0).get<double>(), {k.at(1).at(0).get<double>(), k.at(1).at(1).get<double>(), k.at(1).at(2).get<double>()}});
        if (p->track.empty())
            throw cc::doc::FeatureError("'track': a list of [seconds, [x, y, z]]");
        p->duration = spec.value("duration", p->track.back().first);
    } else {
        p->plan = live->planMotion(*m_doc->definition(), spec);
        p->duration = p->plan.duration;
        p->repeats = p->plan.loop || p->plan.pingPong;
    }
    live->markStep();   // (where it ends is a pending move: Revert or Ctrl+Z puts it back)
    startPlaying(p);
}

void MainWindow::startPlaying(std::shared_ptr<Playing> p)
{
    m_playing = p;
    QPointer<MainWindow> self(this);
    p->clock.start();
    p->step = [self, p](double t) {
        if (!self || p->done || !self->m_doc)
            return;
        cc::doc::LiveAssembly* now = self->m_doc->assembly();
        if (!now)
            return;
        if (p->lastAt >= 0)
            p->intervals.push_back((t - p->lastAt) * 1000.0);
        p->lastAt = t;
        QElapsedTimer clock;
        clock.start();
        if (!p->dragPath.empty()) {
            const double at = std::min(t, p->duration);
            std::array<double, 3> to = p->track.back().second;
            for (size_t i = 1; i < p->track.size(); ++i)
                if (at <= p->track[i].first) {
                    const auto& [t0, a] = p->track[i - 1];
                    const auto& [t1, b] = p->track[i];
                    const double u = t1 > t0 ? (at - t0) / (t1 - t0) : 1.0;
                    for (int c = 0; c < 3; ++c)
                        to[size_t(c)] = a[size_t(c)] + (b[size_t(c)] - a[size_t(c)]) * u;
                    break;
                }
            // (A drag tells the listener itself: its time holds the applying too.)
            const cc::doc::Json r = now->drag(p->dragPath, cc::doc::Json::array({to[0], to[1], to[2]}), p->frames == 0 ? p->grab : cc::doc::Json());
            p->stuck += !r.value("ok", true);
            p->limited += r.value("limited", false);
            const double ms = double(clock.nsecsElapsed()) / 1e6;
            p->solveTotal += ms;
            p->solveMax = std::max(p->solveMax, ms);
        } else if (p->pose) {
            if (&now->assembly() != p->poseOf) {   // (the design changed under it: given up)
                p->done = true;
                QMetaObject::invokeMethod(self, [self] {
                    if (self)
                        self->m_viewport->setAnimation(nullptr);
                }, Qt::QueuedConnection);
                return;
            }
            const cc::assembly::StepResult r = now->stepPose(*p->pose, p->duration > 0 ? t / p->duration : 1.0);
            p->stuck += !r.ok;
            if (!r.ok && p->stuck == 1)
                self->showStatus(QString::fromStdString(r.message));
            p->limited += r.limited;
            const double ms = double(clock.nsecsElapsed()) / 1e6;
            p->solveTotal += ms;
            p->solveMax = std::max(p->solveMax, ms);
            clock.restart();
            now->notifyMoved();
            const double apply = double(clock.nsecsElapsed()) / 1e6;
            p->applyTotal += apply;
            p->applyMax = std::max(p->applyMax, apply);
        } else {
            const cc::assembly::StepResult r = now->stepMotion(p->plan, t);
            p->stuck += !r.ok;
            if (!r.ok && p->stuck == 1)
                self->showStatus(QString::fromStdString(r.message));   // (the loop that can't follow, by name: once)
            p->limited += r.limited;
            const double ms = double(clock.nsecsElapsed()) / 1e6;
            p->solveTotal += ms;
            p->solveMax = std::max(p->solveMax, ms);
            clock.restart();
            now->notifyMoved();
            const double apply = double(clock.nsecsElapsed()) / 1e6;
            p->applyTotal += apply;
            p->applyMax = std::max(p->applyMax, apply);
        }
        ++p->frames;
        if (!p->repeats && t >= p->duration) {
            p->done = true;
            QMetaObject::invokeMethod(self, [self, p] {
                if (!self)
                    return;
                self->m_viewport->setAnimation(nullptr);
                if (p->pose && !p->poseName.empty())
                    self->landPose(p->poseName);   // (there: the op keeps it, from where it stands, so nothing moves again)
            }, Qt::QueuedConnection);
        }
    };
    m_viewport->setAnimation([p](cc::render::Scene&, double) { p->step(double(p->clock.nsecsElapsed()) / 1e9); });
    // A window that draws no frames (minimized, offscreen) still gets to the end of it.
    p->fallback = new QTimer(this);
    p->fallback->setInterval(50);
    connect(p->fallback, &QTimer::timeout, this, [p] {
        if (p->done) {
            p->fallback->stop();
            p->fallback->deleteLater();
            p->fallback = nullptr;
            return;
        }
        const double t = double(p->clock.nsecsElapsed()) / 1e9;
        if (t - p->lastAt > 0.1)
            p->step(t);
    });
    p->fallback->start();
}

std::string MainWindow::playStats() const
{
    using cc::doc::Json;
    if (!m_playing)
        return Json{{"playing", false}, {"done", true}}.dump();
    const Playing& p = *m_playing;
    std::vector<double> v = p.intervals;
    std::sort(v.begin(), v.end());
    double sum = 0;
    for (double x : v)
        sum += x;
    const double mean = v.empty() ? 0 : sum / double(v.size());
    const double p99 = v.empty() ? 0 : v[std::min(v.size() - 1, size_t(double(v.size()) * 0.99))];
    const int n = std::max(1, p.frames);
    // Do the view's objects stand where the solver says? (Read off the scene, nothing refreshed.)
    bool matches = true;
    if (const cc::doc::LiveAssembly* live = m_doc ? m_doc->liveFor(m_partObjectsOf) : nullptr) {
        const auto& scene = m_viewport->scene();
        if (m_partObjectsList == scene.listVersion())
            for (size_t part = 0; part < m_partObjects.size(); ++part) {
                const QMatrix4x4 want = toMatrix(live->pose(int(part)));
                for (const size_t i : m_partObjects[part]) {
                    const QMatrix4x4& got = scene.objects()[i].transform;
                    for (int r = 0; r < 3; ++r)
                        for (int c = 0; c < 4; ++c)
                            matches = matches && std::abs(got(r, c) - want(r, c)) < 1e-2f;
                }
            }
    }
    return Json{{"scene_matches_solver", matches}, {"transforms_applied", m_transformsApplied},
                {"playing", !p.done}, {"done", p.done}, {"frames", p.frames}, {"stuck", p.stuck}, {"limited", p.limited},
                {"solve_ms_mean", p.solveTotal / n}, {"solve_ms_max", p.solveMax},
                {"apply_ms_mean", p.applyTotal / n}, {"apply_ms_max", p.applyMax},
                {"frame_ms_mean", mean}, {"frame_ms_p99", p99}, {"frame_ms_max", v.empty() ? 0.0 : v.back()},
                {"fps", mean > 0 ? 1000.0 / mean : 0.0}, {"objects", m_viewport->scene().objects().size()}}.dump();
}

void MainWindow::stopPlaying()
{
    if (!m_playing || m_playing->done)
        return;
    m_playing->done = true;
    m_viewport->setAnimation(nullptr);
}

void MainWindow::activatePose(const std::string& name)
{
    if (!m_doc)
        return;
    stopPlaying();
    // As the mechanism would move there (Fusion's poses hold joint values): the joints' values stepped from where they stand
    // to the pose's for a moment in the view, every frame solved (loops closed, limits kept), then the op lands it there.
    const auto def = m_doc->definition();
    const auto it = std::find_if(def->namedPoses.begin(), def->namedPoses.end(), [&](const cc::doc::NamedPose& p) { return p.name == name; });
    cc::doc::LiveAssembly* live = it != def->namedPoses.end() ? m_doc->assembly() : nullptr;
    if (!live || m_poseSeconds <= 0) {
        landPose(name);
        return;
    }
    auto p = std::make_shared<Playing>();
    p->pose = std::make_shared<cc::doc::LiveAssembly::PosePlan>(live->planPose(*it));
    p->poseOf = &live->assembly();
    p->poseName = name;
    // How far it goes sets how long it takes: a short hop quickly, a long way up to the full time.
    double way = 0;
    for (const auto& g : p->pose->to) {
        const auto& J = live->assembly().model.joints[size_t(g.joint)];
        const double now = live->solver().value(g.joint, g.dof);
        way = std::max(way, std::abs(g.value - now) / (cc::assembly::dofIsAngle(J.type, g.dof) ? 1.0 : 50.0));
    }
    for (const auto& f : p->pose->free)
        way = std::max(way, (live->pose(f.part).p - f.to.p).norm() / 50.0);
    if (way < 1e-9) {
        landPose(name);
        return;
    }
    p->duration = m_poseSeconds * std::clamp(way / 1.0, 0.4, 1.0);
    live->markStep();
    startPlaying(p);
}

void MainWindow::landPose(const std::string& name)
{
    const cc::doc::Json r = op("pose.activate", {{"name", name}});
    if (r == nullptr)
        return;
    const auto missing = r.value("missing", cc::doc::Json::array());
    if (!r.value("ok", true)) {
        showStatus(tr("Pose %1: %2").arg(QString::fromStdString(name), QString::fromStdString(r.value("message", std::string()))), 8000);
        return;
    }
    showStatus(missing.empty() ? tr("Pose %1").arg(QString::fromStdString(name))
                               : tr("Pose %1 (%n of what it placed isn't here any more)", nullptr, int(missing.size())).arg(QString::fromStdString(name)),
               5000);
}

std::vector<cc::render::SceneObject> MainWindow::sceneObjects(const cc::doc::RegenResultPtr& r) const
{
    // One scene object per body. Unchanged bodies keep their cached mesh, so the viewport keeps
    // their GPU buffers too: only what the edit changed is uploaded.
    std::vector<cc::render::SceneObject> objects;
    const std::vector<cc::doc::ThreadFace> threadFaces = r && r->finalState ? cc::doc::threadFaces(*r->finalState) : std::vector<cc::doc::ThreadFace>();
    if (!r || !r->finalState)
        return objects;
    // (Per instance of its component: they share the mesh, and move by their transforms.)
    for (const cc::doc::PlacedBody& placed : cc::doc::placedBodies(*r)) {
        const cc::doc::Body* b = r->finalState->body(placed.body);
        auto it = r->meshes.find(placed.body);
        if (!b || it == r->meshes.end() || !it->second)
            continue;
        cc::render::SceneObject o;
        o.id = placed.object;
        o.mesh = it->second;
        o.shape = b->shape;   // close-ups re-mesh it more finely
        // (Shown again while something's been moved and not committed: where it is now.)
        if (r->assembly && !placed.path.empty()) {
            const cc::doc::LiveAssembly* live = m_doc ? m_doc->liveFor(r->assembly.get()) : nullptr;
            o.transform = toMatrix(live ? live->pose(placed.part) : r->assembly->poses[size_t(placed.part)]);
        }
        auto op = r->definition->bodyOpacity.find(b->id);
        if (op != r->definition->bodyOpacity.end())
            o.opacity = float(op->second);
        // Isolated: that body, or (an occurrence's Isolate) every body placed by it and what's in it.
        bool isolatedIn = m_isolated.empty() || m_isolated == placed.object || m_isolated == b->id;
        if (!isolatedIn && m_isolated.rfind("part:", 0) == 0)   // (a part file of a rigid sub-assembly)
            isolatedIn = m_browser->holds(m_isolated, placed.object);
        if (!isolatedIn && m_isolated.rfind("occurrence:", 0) == 0) {
            const std::string want = m_isolated.substr(11);
            std::string plainId, at;
            cc::doc::splitObjectId(placed.object, plainId, at);
            isolatedIn = at == want || at.rfind(want + "/", 0) == 0;
        }
        o.visible = m_browser->isShown("body:" + placed.object) && isolatedIn;
        if (const auto f = r->definition->feature(b->createdBy); f && f->type == "deformation") {
            o.shape.Nullify();
            try {
                const auto* live = r->assembly && m_doc ? m_doc->liveFor(r->assembly.get()) : nullptr;
                o.mesh = cc::doc::sampleDeformation(cc::doc::placedDeformation(f->data.at("recipe"), r->assembly.get(), live)).mesh;
            } catch (const std::exception& error) {
                o.mesh.reset(); // Keep visibility intent; a valid later pose can restore this mesh.
                spdlog::warn("Deformation {}: {}", f->name, error.what());
            }
        }
        if (const auto f = r->definition->feature(b->id.substr(0, b->id.find('.'))); f && f->type == "tendon") {
            o.visible = o.visible && f->data.at("route").value("visible", true);
            // Sections and scene refreshes must use the current route too, including
            // pending joint moves. Never let close-up remeshing restore the old solid.
            {
                const auto* live = r->assembly && m_doc ? m_doc->liveFor(r->assembly.get()) : nullptr;
                o.shape.Nullify();
                try {
                    o.mesh = cc::doc::tendonMesh(cc::doc::placedTendon(f->data.at("route"), r->assembly.get(), live));
                } catch (const std::exception& error) {
                    o.mesh.reset(); o.visible = false;
                    spdlog::warn("Tendon {}: {}", f->name, error.what());
                }
            }
        }
        // Its look (Appearance); else its material's; else the theme's. Component Colors over all of them.
        // (An inserted design's body: how it looked in its own file, under this design's choices.)
        o.color = theme::pal().modelBody;
        if (!b->look.empty())
            o.color = QColor(QString::fromStdString(b->look));
        if (const auto mat = r->definition->bodyMaterial.find(b->id); mat != r->definition->bodyMaterial.end())
            if (const cc::doc::Material* m = cc::doc::findMaterial(*r->definition, mat->second))
                o.color = QColor(QString::fromStdString(m->color));
        if (const auto look = r->definition->bodyAppearance.find(b->id); look != r->definition->bodyAppearance.end())
            o.color = QColor(QString::fromStdString(look->second.color));
        if (!o.mesh) { objects.push_back(std::move(o)); continue; }
        for (const auto& [topo, color] : b->faceLooks)
            for (size_t i = 0; i < o.mesh->faces.size(); ++i)
                if (int(o.mesh->faces[i].topoIndex) == topo)
                    o.faceColors.emplace_back(uint32_t(i), QColor(QString::fromStdString(color)));
        for (const cc::doc::FaceAppearance& f : r->definition->faceAppearance) {
            const cc::doc::Resolved at = cc::doc::resolveReference(*r->finalState, f.face);
            if (at.body != b->id)
                continue;
            for (size_t i = 0; i < o.mesh->faces.size(); ++i)
                if (std::find(at.topo.begin(), at.topo.end(), int(o.mesh->faces[i].topoIndex)) != at.topo.end())
                    o.faceColors.emplace_back(uint32_t(i), QColor(QString::fromStdString(f.look.color)));
        }
        for (const cc::doc::ThreadFace& t : threadFaces) {
            if (t.body != b->id)
                continue;
            for (size_t i = 0; i < o.mesh->faces.size(); ++i)
                if (int(o.mesh->faces[i].topoIndex) == t.topo) {
                    cc::render::FaceThread th;
                    th.face = uint32_t(i);
                    th.topo = uint32_t(t.topo);
                    for (int k = 0; k < 3; ++k) {
                        th.origin[k] = float(t.origin[size_t(k)]);
                        th.direction[k] = float(t.direction[size_t(k)]);
                    }
                    th.pitch = float(t.pitch);
                    th.start = float(t.start);
                    th.end = float(t.end);
                    th.rightHanded = t.rightHanded;
                    th.internal = t.internal;
                    o.threads.push_back(th);
                }
        }
        if (m_componentColors && !b->owner.empty()) {
            // Each component its own, the same one every time for the same component.
            static const QColor kComponent[] = {{222, 96, 84}, {84, 168, 222}, {112, 196, 104}, {236, 178, 62}, {168, 124, 222}, {72, 196, 178}, {232, 124, 178}, {160, 164, 88}};
            size_t hash = 0;
            for (const char c : b->owner)
                hash = hash * 31 + size_t(static_cast<unsigned char>(c));
            o.color = kComponent[hash % std::size(kComponent)];
            o.faceColors.clear();
        }
        // A component being worked in: the rest stands back (Fusion's).
        if (const std::string& active = r->definition->activeComponent; !active.empty()) {
            bool inActive = b->owner == active;
            for (const cc::doc::Occurrence& occ : r->definition->occurrences)
                if (occ.component == active && (placed.path == occ.id || placed.path.find(occ.id) != std::string::npos))
                    inActive = true;
            if (!inActive)
                o.color = theme::mixed(o.color, theme::pal().canvasBottom, 2.0 / 3.0);
        }
        // A sketch being edited: the bodies 35% of the way to the canvas, so the sketch is the clearest thing on screen even
        // on a dark face (theme.md 6; View > Fade the Model While Sketching).
        if (m_sketch && QSettings().value("view/sketchFocus", true).toBool())
            o.color = theme::mixed(o.color, theme::canvasAt(0.5), 0.35);
        objects.push_back(std::move(o));
    }
    applySections(objects, r);
    objects.insert(objects.end(), m_extraObjects.begin(), m_extraObjects.end());
    return objects;
}

namespace {

// A body a preview stands in for: which of the preview's faces and edges each of its own became, by their persistent names
// (a face a feature changes keeps its name; one it splits, both pieces have it), so what's hovered or selected on the body
// is drawn on the shape that's seen.
void mapShownBy(cc::render::SceneObject& from, const cc::render::SceneObject& to, const cc::doc::RegenResult& was, const cc::doc::RegenResult& will)
{
    from.shownBy = to.id;
    from.facesShownBy.clear();
    from.edgesShownBy.clear();
    if (!from.mesh || !to.mesh || !was.finalState || !will.finalState)
        return;
    std::string bodyId, path;
    cc::doc::splitObjectId(from.id, bodyId, path);
    const cc::doc::Body* a = was.finalState->body(bodyId);
    const cc::doc::Body* b = will.finalState->body(bodyId);
    const auto ta = a ? a->topology() : nullptr;
    const auto tb = b ? b->topology() : nullptr;
    if (!ta || !tb)
        return;
    std::map<std::string, std::vector<uint32_t>> faces, edges;
    for (size_t j = 0; j < to.mesh->faces.size(); ++j) {
        const int k = int(to.mesh->faces[j].topoIndex);
        if (k < int(tb->faceNames.size()))
            faces[tb->primary(k)].push_back(uint32_t(j));
    }
    for (size_t j = 0; j < to.mesh->edges.size(); ++j) {
        const int k = int(to.mesh->edges[j].topoIndex);
        if (k < tb->edges.Extent())
            edges[tb->edgeKeyText(k)].push_back(uint32_t(j));
    }
    from.facesShownBy.resize(from.mesh->faces.size());
    for (size_t i = 0; i < from.mesh->faces.size(); ++i) {
        const int k = int(from.mesh->faces[i].topoIndex);
        if (k < int(ta->faceNames.size()))
            if (auto f = faces.find(ta->primary(k)); f != faces.end())
                from.facesShownBy[i] = f->second;
    }
    from.edgesShownBy.resize(from.mesh->edges.size());
    for (size_t i = 0; i < from.mesh->edges.size(); ++i) {
        const int k = int(from.mesh->edges[i].topoIndex);
        if (k < ta->edges.Extent())
            if (auto e = edges.find(ta->edgeKeyText(k)); e != edges.end())
                from.edgesShownBy[i] = e->second;
    }
}

} // namespace

void MainWindow::showPreview(cc::doc::RegenResultPtr p, const std::string& feature)
{
    // Preview geometry uses the same appearance as the finished feature.
    // Keep the originals for picking references while the dialog is open.
    if (!p || !p->finalState || !m_last)
        return;
    QElapsedTimer timing;
    timing.start();
    qint64 toolMs = 0;
    {
        // A construction feature: itself, drawn where it will be (planes, axes, points).
        const auto& fs = *p->finalState;
        const auto hx = fs.sketches.find(feature);   // (a Helix: its curve, as a datum's drawn)
        const bool helix = hx != fs.sketches.end() && hx->second && !hx->second->solved && !hx->second->edges.empty();
        const bool datum = fs.planes.count(feature) || fs.axes.count(feature) || fs.points.count(feature) || helix;
        if (datum || m_datumPreview) {
            m_datumPreview = datum ? p : nullptr;
            m_datumPreviewId = datum ? feature : std::string();
            updateReference();
        }
    }
    std::vector<cc::render::SceneObject> objects = sceneObjects(m_last);
    std::map<std::string, size_t> base;
    for (size_t i = 0; i < objects.size(); ++i)
        base[objects[i].id] = i;
    std::set<std::string> kept;
    std::vector<cc::render::SceneObject> added;
    const auto result = sceneObjects(p);
    for (const auto& o : result) {
        auto it = base.find(o.id);
        if (it != base.end())
            kept.insert(o.id);
        if (it != base.end() && objects[it->second].mesh == o.mesh && objects[it->second].transform == o.transform) {
            objects[it->second].threads = o.threads;   // (a cosmetic thread changes nothing else: this is its preview)
            continue;   // unchanged (a joint's preview: the same mesh, placed elsewhere)
        }
        cc::render::SceneObject v = o;
        v.id = "preview:" + o.id;
        v.pickable = false;
        v.shape = {};
        v.visible = true;
        if (it != base.end()) {
            if (objects[it->second].mesh == v.mesh && v.mesh && objects[it->second].transform != v.transform) {
                // Moved, the same shape (a joint's preview): the part itself put where it'd be, tinted, picked there (what a
                // mate takes is its faces, wherever it stands). A copy drawn there instead left it picked where it was,
                // unseen: it took the clicks meant for what was behind it, and clicks on it where it was seen missed.
                objects[it->second].transform = v.transform;
                objects[it->second].color = theme::mixed(theme::pal().bodySelected, theme::pal().modelBody, 0.5);
                objects[it->second].faceColors.clear();
                continue;
            }
            objects[it->second].opacity = 0.f;   // replaced by its preview (still picked), its highlights drawn on it
            if (objects[it->second].transform == v.transform)
                mapShownBy(objects[it->second], v, *m_last, *p);
        }
        added.push_back(std::move(v));
    }
    // Bodies the feature removes (a combine's tools): see-through.
    for (auto& o : objects)
        if (!kept.count(o.id))
            o.opacity = std::min(o.opacity, 0.25f);
    // Use the worker's tool mesh for fast drags. Additions share the model's
    // depth and lighting. Only removal volumes get the red overlay.
    auto tool = p->finalState->tools.find(feature);
    if (tool != p->finalState->tools.end() && !tool->second.shape.shape.IsNull()) {
        const std::string& op = tool->second.op;
        const bool removal = op == "cut" || op == "intersect";
        const void* key = tool->second.shape.shape.TShape().get();
        if (m_toolMesh.first != key || !m_toolMesh.second) {
            const auto mesh = toolPreviewMesh(tool->second.shape.shape);
            toolMs = timing.elapsed();
            m_toolMesh = {key, mesh};
        }
        if (!removal) {
            // The model unchanged (the result's bodies aren't shown); editing a feature already
            // in it, the model as it was before it (else its own result would show under the
            // preview, the two fighting where they coincide).
            objects = sceneObjects(m_last);
            added.clear();
            if (m_last->definition && m_last->finalState) {
                const auto& fs = m_last->definition->features;
                size_t i = 0;
                while (i < fs.size() && fs[i]->id != feature)
                    ++i;
                if (i < fs.size() && i < m_last->states.size()) {
                    const auto before = i > 0 ? m_last->states[i - 1] : nullptr;
                    std::map<std::string, const cc::doc::Body*> now;
                    for (const auto& b : m_last->finalState->bodies)
                        if (b)
                            now[b->id] = b.get();
                    std::map<std::string, cc::render::SceneObject> shown;
                    for (auto& o : objects)
                        shown[o.id] = std::move(o);
                    objects.clear();
                    std::map<const void*, std::shared_ptr<cc::kernel::MeshData>> meshes;
                    if (before)
                        for (const auto& b : before->bodies) {
                            if (!b || b->shape.IsNull())
                                continue;
                            const auto n = now.find(b->id);
                            auto s = shown.find(b->id);
                            if (n != now.end() && s != shown.end() && n->second->shape.IsSame(b->shape)) {
                                objects.push_back(std::move(s->second));   // unchanged by it
                                continue;
                            }
                            const void* key = b->shape.TShape().get();
                            auto cached = m_baseMeshes.find(key);
                            std::shared_ptr<cc::kernel::MeshData> mesh =
                                cached != m_baseMeshes.end() ? cached->second
                                                             : std::make_shared<cc::kernel::MeshData>(cc::kernel::tessellate(b->shape, {}));
                            meshes[key] = mesh;
                            cc::render::SceneObject o;
                            o.id = b->id;
                            o.mesh = mesh;
                            o.shape = b->shape;
                            o.color = s != shown.end() ? s->second.color : theme::pal().modelBody;
                            auto op = m_last->definition->bodyOpacity.find(b->id);
                            if (op != m_last->definition->bodyOpacity.end())
                                o.opacity = float(op->second);
                            o.visible = m_browser->isShown("body:" + b->id);
                            objects.push_back(std::move(o));
                        }
                    m_baseMeshes = std::move(meshes);   // (kept while this edit lasts)
                }
            }
        }
        cc::render::SceneObject t;
        t.id = "preview:tool";
        t.mesh = m_toolMesh.second;
        t.pickable = false;
        // Keep the model colour even on a cut. A drag can switch back to
        // Join before the worker returns a new mesh.
        t.color = theme::pal().modelBody;
        if (!tool->second.bodies.empty()) {
            const auto& id = tool->second.bodies.front();
            const auto body = std::find_if(result.begin(), result.end(), [&](const auto& o) { return o.id == id; });
            if (body != result.end()) {
                t.color = body->color;
                t.opacity = body->opacity;
            }
        }
        t.overlay = removal ? cc::render::SceneOverlay::Cut : cc::render::SceneOverlay::None;
        added.push_back(std::move(t));
    }
    for (auto& v : added)
        objects.push_back(std::move(v));
    m_previewShown = true;
    const qint64 builtMs = timing.elapsed();
    // A joint's preview (the Mate / Joint dialog, as soon as its picks are made): the part glides there, as it does once
    // made, from where it's shown now.
    std::map<std::string, QMatrix4x4> wasAt;
    m_glide.reset();
    for (const cc::render::SceneObject& o : m_viewport->scene().objects())
        if (o.id.find('@') != std::string::npos && o.id.rfind("preview:", 0) != 0)
            wasAt[o.id] = o.transform;
    m_viewport->setScene(std::move(objects), false);
    updatePictures(p);
    glideFrom(wasAt);
    if (qEnvironmentVariableIntValue("CLEANCAD_TIMING"))
        spdlog::info("TIMING showPreview: tool mesh {} ms, scene built {} ms, set {} ms", toolMs, builtMs,
                     timing.elapsed() - builtMs);
}

void MainWindow::highlightFeatures(const std::vector<std::string>& ids)
{
    if (m_feature || m_sketch)
        return;   // (a dialog's or the sketch's picks are the selection then)
    auto& scene = m_viewport->scene();
    if (ids.empty()) {
        // Ended: what it showed goes, unless something else was picked since.
        if (scene.selection == m_featureHighlight)
            scene.selection.clear();
        if (m_viewport->view()->referenceSelection() == m_featureHighlightRefs)
            m_viewport->view()->setReferenceSelection({});
        m_featureHighlight.clear();
        m_featureHighlightRefs.clear();
        m_viewport->sceneChanged();
        return;
    }
    std::vector<cc::render::SelectionItem> sel;
    std::vector<std::string> refs;
    const auto r = m_last;
    if (r && r->finalState && r->definition) {
        const auto& st = *r->finalState;
        for (const auto& id : ids) {
            if (st.planes.count(id))
                refs.push_back("plane:" + id);
            if (st.axes.count(id))
                refs.push_back("axis:" + id);
            if (st.points.count(id))
                refs.push_back("point:" + id);
            if (auto it = st.sketches.find(id); it != st.sketches.end() && it->second && it->second->solved)
                for (const auto& c : it->second->solved->curves)
                    if (!it->second->solved->isBuiltin(c.id))
                        refs.push_back("sketch:" + id + "/curve:" + c.id);
            // The faces it made (named after it), wherever they are now.
            const std::string prefix = id + ":";
            for (const auto& body : st.bodies) {
                if (!body)
                    continue;
                const int oi = scene.indexOf(body->id);
                const auto topo = body->topology();
                const auto* mesh = oi >= 0 ? scene.objects()[size_t(oi)].mesh.get() : nullptr;
                if (!topo || !mesh)
                    continue;
                std::set<int> mine;
                for (int i = 0; i < topo->faces.Extent() && size_t(i) < topo->faceNames.size(); ++i)
                    for (const auto& n : topo->faceNames[size_t(i)])
                        if (n.rfind(prefix, 0) == 0) {
                            mine.insert(i);
                            break;
                        }
                for (size_t mi = 0; mi < mesh->faces.size(); ++mi)
                    if (mine.count(int(mesh->faces[mi].topoIndex))) {
                        cc::render::SelectionItem item;
                        item.object = body->id;
                        item.kind = cc::render::PickKind::Face;
                        item.index = int(mi);
                        sel.push_back(std::move(item));
                    }
            }
        }
    }
    m_featureHighlight = sel;
    m_featureHighlightRefs = refs;
    scene.selection = std::move(sel);
    m_viewport->view()->setReferenceSelection(refs);
    m_viewport->sceneChanged();
}

void MainWindow::endPreview()
{
    if (m_datumPreview) {
        m_datumPreview = nullptr;
        m_datumPreviewId.clear();
        updateReference();
    }
    if (!m_previewShown)
        return;
    m_previewShown = false;
    m_viewport->setScene(sceneObjects(m_last), false);
}

bool MainWindow::routePressPull()
{
    const auto r = m_last;
    const auto def = m_doc ? m_doc->definition() : nullptr;
    if (!r || !r->finalState || !def)
        return false;
    const auto& scene = m_viewport->scene();
    if (scene.selection.empty())
        return false;
    // The first model pick: an edge or a face (a body, a vertex: Extrude's to say what it takes).
    const cc::render::SelectionItem it = scene.selection.front();
    const int oi = scene.indexOf(it.object);
    const auto* mesh = oi >= 0 ? scene.objects()[size_t(oi)].mesh.get() : nullptr;
    if (!mesh)
        return false;
    const bool edge = it.kind == cc::render::PickKind::Edge && it.index >= 0 && size_t(it.index) < mesh->edges.size();
    const bool face = it.kind == cc::render::PickKind::Face && it.index >= 0 && size_t(it.index) < mesh->faces.size();
    if (!edge && !face)
        return false;
    const int topo = int(edge ? mesh->edges[size_t(it.index)].topoIndex : mesh->faces[size_t(it.index)].topoIndex);
    std::string feature, command;
    const std::string route = cc::ui::pressPullRoute(*r->finalState, *def, it.object, edge, topo, &feature, &command);
    if (route == "fillet") {
        startFeature("fillet");   // (the edge taken, with its chain)
        return true;
    }
    if (route == "edit") {
        m_viewport->scene().selection.clear();
        m_viewport->sceneChanged();
        startFeature(command, feature);
        showStatus(tr("Press Pull on a %1's face: that %1 reopened").arg(QString::fromStdString(command)), 5000);
        return true;
    }
    if (route == "offset_face") {
        startFeature("offset_face");
        return true;
    }
    return false;
}

void MainWindow::startFeature(const std::string& command, const std::string& editing)
{
    // Q: routed on what's selected (SolidCraft's Press Pull); a flat face, a profile or nothing: Extrude, titled Press Pull.
    if (command == "press_pull" && editing.empty() && routePressPull())
        return;
    const FeatureSpec* spec = featureSpec(command);
    if (!spec)
        return;
    if (!m_doc)
        newDocument();
    if (m_dataPanel)
        m_dataPanel->hide();
    endTool();
    endFeature();
    const std::string fromSketch = m_sketch ? m_sketch->featureId() : std::string();
    finishSketch();   // (Fusion: a solid command ends the sketch, its profiles ready to pick)
    if (m_pickingSketchPlane)
        endSketchPlanePick();
    // Editing a feature: the model rolled back to just before it while its dialog's open (Fusion's and SolidWorks'), so
    // what's clicked is the model it's built on (picks add to what it has: edges the feature itself made, or later ones
    // changed, aren't there to be picked); its preview shows it, and nothing after it. Only the view: back on close.
    if (!editing.empty() && m_doc) {
        m_doc->setViewMarker(editing, false);
        if (const auto r = m_doc->result(true))
            onResult(r);
    }
    FeatureCommand::Host host;
    host.last = [this] { return m_last; };
    host.showPreview = [this](cc::doc::RegenResultPtr r, const std::string& f) { showPreview(std::move(r), f); };
    host.prepareTool = [this](const void* key, std::shared_ptr<cc::kernel::MeshData> mesh) { m_toolMesh = {key, std::move(mesh)}; };
    host.endPreview = [this] { endPreview(); };
    host.showOrigin = [this](int what) {
        if (what == m_dialogOrigin)
            return;
        m_dialogOrigin = what;
        updateOrigin();
    };
    host.status = [this](const QString& s) {
        if (!s.isEmpty())
            showStatus(s, 6000);
    };
    // Editing a feature: the sketches it uses shown while it's open (Fusion's), its profiles
    // there to see and to click (a sketch a feature used is hidden after it).
    m_featureSketches.clear();
    if (!editing.empty() && m_doc && m_doc->definition())
        if (const auto fd = m_doc->definition()->feature(editing)) {
            std::function<void(const cc::doc::Json&)> walk = [&](const cc::doc::Json& j) {
                if (j.is_object()) {
                    if (j.contains("sketch") && j["sketch"].is_string())
                        m_featureSketches.insert(j["sketch"].get<std::string>());
                    for (const auto& [k, x] : j.items())
                        walk(x);
                } else if (j.is_array()) {
                    for (const auto& x : j)
                        walk(x);
                }
            };
            walk(fd->data);
        }
    // Started from a sketch: that sketch stays shown while the dialog is open (its profiles to
    // see and to click, as Fusion's; it's hidden after, when the feature has used it).
    if (editing.empty() && !fromSketch.empty())
        m_featureSketches.insert(fromSketch);
    std::set<std::string> sourceVisibility;
    for (const auto& id : m_featureSketches)
        sourceVisibility.insert("sketch:" + id);
    m_browser->setTemporaryShown(std::move(sourceVisibility));
    if (!m_featureSketches.empty())
        updateReference();
    host.sketchShown = [this](const std::string& id) {
        return m_browser->isShown("sketch:" + id);
    };
    host.fromSketch = editing.empty() ? fromSketch : std::string();
    host.transformPreview = [this](const QMatrix4x4& m, bool removal) {
        auto& scene = m_viewport->scene();
        const int i = scene.indexOf("preview:tool");
        if (i < 0)
            return;
        scene.stretchTool(size_t(i), m, removal);
        m_viewport->sceneChanged();
    };
    host.askText = [this](const QString& title, const QString& label, QString& text) { return askText(title, label, text); };
    host.confirm = [this](const QString& title, const QString& text) { return confirm(title, text); };
    host.reroute = [this](const cc::render::SelectionItem& item) {
        // Press Pull's first click on an edge, a curved or blend face: that selected, and routed as Q routes it.
        endFeature();
        m_viewport->scene().selection = {item};
        m_viewport->sceneChanged();
        if (!routePressPull())
            startFeature("press_pull");
    };
    m_feature = std::make_unique<FeatureCommand>(*spec, m_doc, m_viewport, host, editing);
    updateQuickMeasure();   // (off while a dialog's open)
    // Features selected on the timeline first: a pattern of those.
    if (editing.empty() && !m_timelineSelection.empty())
        m_feature->timelinePicked(m_timelineSelection, true);
    connect(m_feature.get(), &FeatureCommand::finished, this, [this, which = QPointer<FeatureCommand>(m_feature.get())] {
        // (Queued: by then another dialog may have started in its place, which this mustn't close.)
        QMetaObject::invokeMethod(this, [this, which] {
            if (which && m_feature.get() == which.data())
                endFeature();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::endFeature()
{
    if (!m_feature)
        return;
    auto f = std::move(m_feature);
    f->disconnect(this);
    f.reset();
    if (m_doc && !m_sketch && !m_doc->viewMarker().empty())
        m_doc->setViewMarker({});   // (an edited feature's roll back: the whole model again)
    // Its picks were shown as the selection: they go with it, as on Cancel (another command
    // started over it would take them as its own: Shell opened over Chamfer took the face picked
    // there).
    m_viewport->scene().selection.clear();
    m_viewport->view()->setReferenceSelection({});
    m_viewport->sceneChanged();
    m_featureSketches.clear();
    m_browser->setTemporaryShown({});
    endPreview();
    updateReference();
    updateQuickMeasure();
}

void MainWindow::updateJog()
{
    if (!m_jog)
        return;
    // Not while a dialog, tool or sketch is open (theirs is the view), nor on a drawing's sheet.
    const bool on = m_doc && !m_feature && !m_sketch && !m_tool && !m_pickingSketchPlane && !(m_drawing && m_drawing->isVisible());
    // An assembly with nothing open: a face stands for its body, then a click expands it to its lowest-level part file.
    m_viewport->view()->setBodiesFirst(on && m_doc->definition()->isAssembly());
    std::string key;
    const auto& refs = m_viewport->view()->referenceSelection();
    for (auto it = refs.rbegin(); it != refs.rend() && key.empty(); ++it)
        if (it->rfind("joint:", 0) == 0)
            key = it->substr(6);
    if (key.empty())
        key = m_jogTimeline;
    m_jog->show(key, on);
}

void MainWindow::updateReference()
{
    using cc::render::OverlayLine;
    cc::render::Reference ref;
    const auto r = m_last;
    if (!r || !r->finalState) {
        m_refBase = {};
        updateOrigin();
        updateJog();
        return;
    }
    const auto& st = *r->finalState;
    const bool dk = theme::dark();
    // How big planes and axes are drawn: from the model (Fusion sizes them to the design).
    // (All bodies, shown or not: hiding one doesn't resize the planes.)
    cc::kernel::Aabb b;
    const auto& scene = m_viewport->scene();
    for (size_t i = 0; i < scene.objects().size(); ++i)
        b.add(scene.worldBox(i));
    float size = 40.f;
    if (!b.empty())
        size = std::max({20.f, (b.hi.x - b.lo.x), (b.hi.y - b.lo.y), (b.hi.z - b.lo.z)}) * 0.6f;
    auto V = [](const gp_Pnt& p) { return QVector3D(float(p.X()), float(p.Y()), float(p.Z())); };
    const auto& tk = theme::tokens();
    QColor planeFill = tk.datumFill, planeEdge = theme::withAlpha(tk.datum, 0.85);
    const QColor datum = tk.datum;
    // A plane is drawn over the model: the model's box seen in the plane, a little larger (as
    // Fusion sizes them); a square about its origin when there is no model.
    const std::string hovered = m_viewport->view()->referenceHover();
    const auto& selected = m_viewport->view()->referenceSelection();
    // A datum's handles show while it (or a handle of its) is hovered or selected, as Fusion's.
    auto active = [&](const std::string& key) {
        auto on = [&](const std::string& id) { return id == key || id.rfind("handle:" + key + ":", 0) == 0; };
        if (on(hovered) || (m_datumDrag && key.substr(key.find(':') + 1) == m_datumDrag->datum))
            return true;
        return std::any_of(selected.begin(), selected.end(), on);
    };
    // A datum's handle: a 9 px white square in a 1.5 px amber ring.
    auto handle = [&](const QVector3D& p, const std::string& id) {
        ref.points.push_back({p, tk.datum, 9.f, true, false, {}, id});
        ref.points.push_back({p, tk.pointFill, 6.f, true, false, {}, id});
    };
    auto planeAt = [&](const gp_Ax3& f, float half, const std::string& featureId = {}) {
        const gp_Pnt o = f.Location();
        const gp_Vec xd(f.XDirection()), yd(f.YDirection());
        const std::string key = featureId.empty() ? std::string() : "plane:" + featureId;
        double u0 = -half, u1 = half, v0 = -half, v1 = half;
        const auto pv = m_extentPreview.find(featureId);
        const auto st = r->definition->datumExtents.find(featureId);
        if (!featureId.empty() && pv != m_extentPreview.end() && pv->second.size() == 4) {
            u0 = pv->second[0], u1 = pv->second[1], v0 = pv->second[2], v1 = pv->second[3];
        } else if (!featureId.empty() && st != r->definition->datumExtents.end() && st->second.size() == 4) {
            u0 = st->second[0], u1 = st->second[1], v0 = st->second[2], v1 = st->second[3];
        } else if (!b.empty()) {
            u0 = v0 = 1e300;
            u1 = v1 = -1e300;
            for (int k = 0; k < 8; ++k) {
                const gp_Pnt q(k & 1 ? b.hi.x : b.lo.x, k & 2 ? b.hi.y : b.lo.y, k & 4 ? b.hi.z : b.lo.z);
                const gp_Vec d(o, q);
                u0 = std::min(u0, d.Dot(xd));
                u1 = std::max(u1, d.Dot(xd));
                v0 = std::min(v0, d.Dot(yd));
                v1 = std::max(v1, d.Dot(yd));
            }
            const double m = 0.08 * std::max(u1 - u0, v1 - v0) + 2.0;
            u0 -= m, u1 += m, v0 -= m, v1 += m;
        }
        auto at = [&](double u, double v) { return V(o.Translated(xd * u + yd * v)); };
        const QVector3D c[4] = {at(u0, v0), at(u1, v0), at(u1, v1), at(u0, v1)};
        ref.quads.push_back({{c[0], c[1], c[2], c[3]}, planeFill, key});
        for (int k = 0; k < 4; ++k)
            ref.lines.push_back({c[k], c[(k + 1) % 4], planeEdge, planeEdge == tk.datumPreview ? 2.f : 1.f, false, key});
        if (!key.empty()) {
            m_drawnExtent[featureId] = {u0, u1, v0, v1};
            if (active(key))
                for (int k = 0; k < 4; ++k)
                    handle(c[k], "handle:" + key + ":" + std::to_string(k));
        }
    };
    // Construction geometry (the origin: updateOrigin). One being edited: its preview instead.
    const std::string previewed = m_datumPreview ? m_datumPreviewId : std::string();
    for (const auto& [id, p] : st.planes)
        if (m_browser->isShown("plane:" + id) && id != previewed)
            planeAt(p.frame, size * 0.5f, id);
    for (const auto& [id, a] : st.axes)
        if (m_browser->isShown("axis:" + id) && id != previewed) {
            const std::string key = "axis:" + id;
            const gp_Pnt o = a.axis.Location();
            const gp_Vec dir(a.axis.Direction());
            double t0 = -size * 0.6, t1 = size * 0.6;
            const auto pv = m_extentPreview.find(id);
            const auto stored = r->definition->datumExtents.find(id);
            if (pv != m_extentPreview.end() && pv->second.size() == 2)
                t0 = pv->second[0], t1 = pv->second[1];
            else if (stored != r->definition->datumExtents.end() && stored->second.size() == 2)
                t0 = stored->second[0], t1 = stored->second[1];
            m_drawnExtent[id] = {t0, t1};
            const QVector3D e0 = V(o.Translated(dir * t0)), e1 = V(o.Translated(dir * t1));
            ref.lines.push_back({e0, e1, datum, 1.5f, true, key});   // dashed 6 / 4
            if (active(key)) {
                handle(e0, "handle:" + key + ":0");
                handle(e1, "handle:" + key + ":1");
            }
        }
    for (const auto& [id, p] : st.points)
        if (m_browser->isShown("point:" + id) && id != previewed)
            ref.points.push_back({V(p.point), datum, 6.f, true, true, {}, "point:" + id});   // 6 px, the amber
    // Joint origins: a small triad where each stands, in the axes' colours, picked as one.
    m_originDrawn.clear();
    for (const auto& [id, frame] : st.jointOrigins) {
        const std::string key = "jointorigin:" + id;
        if (!m_browser->isShown(key))
            continue;
        const auto w = cc::doc::jointOriginWorld(*r, id, m_doc ? m_doc->liveFor(r->assembly.get()) : nullptr);
        if (!w)
            continue;
        m_originDrawn[key] = *w;
        const QVector3D o(float(w->p.x()), float(w->p.y()), float(w->p.z()));
        const float len = std::max(4.f, size * 0.14f);
        const auto axis = [&](int k) { return QVector3D(float(w->r(0, k)), float(w->r(1, k)), float(w->r(2, k))); };
        for (int k = 0; k < 3; ++k)   // a dark rim under each axis: seen on any face
            ref.lines.push_back({o, o + axis(k) * len, tk.triadRim, 4.f, false, key});
        ref.lines.push_back({o, o + axis(0) * len, tk.axisX, 2.f, false, key});
        ref.lines.push_back({o, o + axis(1) * len, tk.axisY, 2.f, false, key});
        ref.lines.push_back({o, o + axis(2) * len, tk.axisZ, 2.f, false, key});
        ref.points.push_back({o, tk.originRing, 8.f, true, true, {}, key});
        ref.points.push_back({o, tk.originFill, 5.f, true, true, {}, key});
    }
    // Joints that move: a small glyph at each one's origin, picked as "joint:<key>" (selected, its jog handles show there instead).
    updateJog();   // (first: the joint it shows has no glyph)
    m_glyphDrawn.clear();
    if (r->assembly && !m_feature && !m_sketch) {
        const std::string jogged = m_jog && m_jog->shown() ? m_jog->joint() : std::string();
        std::set<std::string> locked;
        for (size_t i = 0; i < r->assembly->joints.size() && i < r->assembly->model.joints.size(); ++i)
            if (r->assembly->model.joints[i].locked)
                locked.insert(r->assembly->joints[i].key);
        for (const auto& [key, at] : jointOrigins(*r, m_doc ? m_doc->liveFor(r->assembly.get()) : nullptr)) {
            if (key == jogged || !m_browser->isShown("joint:" + key.substr(0, key.find_first_of("@#"))))
                continue;   // (its eye in the browser's Joints folder: hidden)
            const std::string id = "joint:" + key;
            m_glyphDrawn[id] = at;
            if (locked.count(key)) {
                ref.points.push_back({at, tk.manipulator, 16.f, true, false, {}, id, 1.1f, true, true});
                continue;
            }
            ref.points.push_back({at, tk.pointFill, 10.f, true, true, {}, id, 1.1f, true});
            ref.points.push_back({at, tk.manipulator, 7.f, true, true, {}, id, 1.1f, true});
            ref.points.push_back({at, tk.pointFill, 3.f, true, true, {}, id, 1.1f, true});
        }
    }
    // The command's plane / axis / point, where it will be: a stronger amber, not pickable.
    if (m_datumPreview && m_datumPreview->finalState) {
        const auto& ps = *m_datumPreview->finalState;
        const QColor fill0 = planeFill, edge0 = planeEdge;
        planeFill = tk.datumPreviewFill;
        planeEdge = tk.datumPreview;
        if (auto it = ps.planes.find(previewed); it != ps.planes.end())
            planeAt(it->second.frame, size * 0.5f);
        planeFill = fill0;
        planeEdge = edge0;
        if (auto it = ps.axes.find(previewed); it != ps.axes.end()) {
            const gp_Pnt o = it->second.axis.Location();
            const gp_Vec dir(it->second.axis.Direction());
            ref.lines.push_back({V(o.Translated(dir * (-size * 0.6))), V(o.Translated(dir * (size * 0.6))), tk.datumPreview,
                                 2.f, true});
        }
        if (auto it = ps.points.find(previewed); it != ps.points.end()) {
            ref.points.push_back({V(it->second.point), tk.datumPreview, 9.f, true, true});
            ref.points.push_back({V(it->second.point), tk.pointFill, 4.f, true, true});
        }
        if (auto it = ps.sketches.find(previewed); it != ps.sketches.end() && it->second && !it->second->solved) {
            gp_Trsf placement;
            if (const auto def = m_datumPreview->definition)
                if (const auto f = def->feature(previewed); f && !f->component.empty())
                    placement = cc::doc::componentPlacement(*def, m_datumPreview->assembly.get(), f->component);
            for (const TopoDS_Edge& e : it->second->edges)
                try {
                    BRepAdaptor_Curve cu(e);
                    GCPnts_TangentialDeflection pts(cu, 0.12, std::max(0.005, double(size) * 2e-4));
                    for (int i = 1; i < pts.NbPoints(); ++i)
                        ref.lines.push_back({V(pts.Value(i).Transformed(placement)), V(pts.Value(i + 1).Transformed(placement)), tk.datumPreview, 2.f, false});
                } catch (const Standard_Failure&) {
                }
        }
    }
    // Visible sketches (not the one being edited: its editor draws it).
    // In Fusion's sketch colours (cc/ui/SketchStyle.h): blue while free, black once fully
    // constrained, construction orange and dashed, closed profiles a pale blue wash.
    (void)dk;
    const std::string editing = m_sketch ? m_sketch->featureId() : std::string();
    auto addEdge = [&](const TopoDS_Edge& e, const QColor& c, float w, bool dashed) {
        try {
            BRepAdaptor_Curve cu(e);
            GCPnts_TangentialDeflection pts(cu, 0.12, std::max(0.005, double(size) * 2e-4));
            for (int i = 1; i < pts.NbPoints(); ++i)
                ref.lines.push_back({V(pts.Value(i)), V(pts.Value(i + 1)), c, w, dashed});
        } catch (const Standard_Failure&) {
        }
    };
    for (const auto& [id, g] : st.sketches) {
        const auto feature = r->definition ? r->definition->feature(id) : nullptr;
        const std::string prefix = feature && (feature->type == "helix" || (feature->type == "projected_curve" || feature->type == "curve")) ? feature->type + ":" : "sketch:";
        if (!g || id == editing || id == previewed || !m_browser->isShown(prefix + id))
            continue;
        const size_t firstLine = ref.lines.size(), firstPoint = ref.points.size(), firstQuad = ref.quads.size();
        for (size_t pi = 0; pi < g->profiles.size(); ++pi) {
            const auto& prof = g->profiles[pi];
            if (!prof.text.empty()) {
                // A text's letters: their outlines, as the sketch's lines (they were drawn only while it was edited).
                const size_t before = ref.lines.size();
                for (TopExp_Explorer ex(prof.face, TopAbs_EDGE); ex.More(); ex.Next())
                    addEdge(TopoDS::Edge(ex.Current()), sketchstyle::constrainedCurve(), sketchstyle::curveWidth(), false);
                for (size_t k = before; k < ref.lines.size(); ++k)
                    ref.lines[k].id = "sketch:" + id + "/text:" + prof.text;
            }
            // Each pickable (an extrude's profiles, a text's letters too): "profile:<sketch>:<index>".
            const std::string pid = "profile:" + id + ":" + std::to_string(pi);
            for (const auto& t : sketchstyle::profileTriangles(prof.face))
                ref.quads.push_back({{t[0], t[1], t[2], t[2]}, sketchstyle::profileFill(), pid});
        }
        const std::set<std::string> free(g->freeCurves.begin(), g->freeCurves.end());
        const std::set<std::string> freePts(g->freePoints.begin(), g->freePoints.end());
        const std::string base = "sketch:" + id + "/";
        const bool dragging = m_sketchDrag && m_sketchDrag->sketch == id && m_sketchDrag->preview;
        const cc::sketch::Sketch* solved = dragging ? m_sketchDrag->preview.get() : g->solved.get();
        auto toWorld = [&](double u, double v) {
            return V(g->frame.Location().Translated(gp_Vec(g->frame.XDirection()) * u + gp_Vec(g->frame.YDirection()) * v));
        };
        if (dragging) {
            // The drag in progress: the locally solved curves, not the last regeneration's.
            for (const auto& c : solved->curves) {
                if (solved->isBuiltin(c.id))
                    continue;
                try {
                    const auto pts = cc::sketch::sampleCurve(*solved, c, 64);
                    const QColor col = c.construction ? sketchstyle::construction()
                                       : free.count(c.id)  ? sketchstyle::freeCurve()
                                                           : sketchstyle::constrainedCurve();
                    for (size_t k = 1; k < pts.size(); ++k)
                        ref.lines.push_back({toWorld(pts[k - 1][0], pts[k - 1][1]), toWorld(pts[k][0], pts[k][1]), col,
                                             c.construction ? sketchstyle::constructionWidth() : sketchstyle::curveWidth(), c.construction,
                                             base + "curve:" + c.id});
                } catch (const std::exception&) {
                }
            }
        } else {
            const size_t first = ref.lines.size();
            for (size_t i = 0; i < g->edges.size(); ++i) {
                const bool isFree = i < g->edgeCurves.size() && free.count(g->edgeCurves[i]);
                const size_t before = ref.lines.size();
                addEdge(g->edges[i], isFree ? sketchstyle::freeCurve() : sketchstyle::constrainedCurve(),
                        sketchstyle::curveWidth(), false);
                if (i < g->edgeCurves.size())
                    for (size_t k = before; k < ref.lines.size(); ++k)
                        ref.lines[k].id = base + "curve:" + g->edgeCurves[i];
            }
            for (size_t i = 0; i < g->construction.size(); ++i) {
                const size_t before = ref.lines.size();
                addEdge(g->construction[i], sketchstyle::construction(), sketchstyle::constructionWidth(), true);
                if (i < g->constructionCurves.size())
                    for (size_t k = before; k < ref.lines.size(); ++k)
                        ref.lines[k].id = base + "curve:" + g->constructionCurves[i];
            }
            (void)first;
        }
        // Its points, as the editor draws them: none where curves join.
        if (solved) {
            std::map<std::string, int> uses;
            for (const auto& c : solved->curves)
                if (!solved->isBuiltin(c.id)) {
                    if (!c.a.empty())
                        ++uses[c.a];
                    if (!c.b.empty())
                        ++uses[c.b];
                }
            for (const auto& k : solved->constraints)
                if (k.type == cc::sketch::ConstraintType::Coincident && k.refs.size() == 2 && solved->point(k.refs[0]) &&
                    solved->point(k.refs[1])) {
                    uses[k.refs[0]] += 2;
                    uses[k.refs[1]] += 2;
                }
            for (const auto& p : solved->points) {
                if (solved->isBuiltin(p.id))
                    continue;
                const std::string pid = base + "point:" + p.id;
                if (uses[p.id] >= 2)   // where curves join: a small dot, there to hover and pick
                    ref.points.push_back({toWorld(p.x, p.y), freePts.count(p.id) ? sketchstyle::freeCurve()
                                                                                 : sketchstyle::constrainedCurve(),
                                          4.f, true, true, {}, pid});
                else if (freePts.count(p.id)) {
                    ref.points.push_back({toWorld(p.x, p.y), sketchstyle::pointRim(), sketchstyle::kPointSize, true, true, {}, pid});
                    ref.points.push_back({toWorld(p.x, p.y), sketchstyle::pointFill(), sketchstyle::kPointSize - 3, true, true, {}, pid});
                }
                else
                    ref.points.push_back({toWorld(p.x, p.y), sketchstyle::pointConstrained(),
                                          sketchstyle::kConstrainedPointSize, true, true, {}, pid});
            }
        }
        // A sketch the user explicitly shows is usable even inside a solid. Keep its
        // profile wash light, and give its edges the same pick priority as their drawing.
        if (prefix == "sketch:") {
            for (size_t i = firstLine; i < ref.lines.size(); ++i)
                ref.lines[i].through = true;
            for (size_t i = firstPoint; i < ref.points.size(); ++i)
                ref.points[i].through = true;
            for (size_t i = firstQuad; i < ref.quads.size(); ++i)
                ref.quads[i].through = true;
        }
        if (r->definition)
            if (const auto feature = r->definition->feature(id); feature && !feature->component.empty()) {
                const gp_Trsf placement = cc::doc::componentPlacement(*r->definition, r->assembly.get(), feature->component);
                const auto place = [&](QVector3D& p) { p = V(gp_Pnt(p.x(), p.y(), p.z()).Transformed(placement)); };
                for (size_t i = firstLine; i < ref.lines.size(); ++i) {
                    place(ref.lines[i].a);
                    place(ref.lines[i].b);
                }
                for (size_t i = firstPoint; i < ref.points.size(); ++i)
                    place(ref.points[i].p);
                for (size_t i = firstQuad; i < ref.quads.size(); ++i)
                    for (auto& p : ref.quads[i].p)
                        place(p);
            }
    }
    // Halos (sketchHalo, curve width + 3) under the visible sketches' lines and points: the editor's look outside it too.
    {
        std::vector<OverlayLine> halos;
        for (const OverlayLine& l : ref.lines)
            if (l.id.rfind("sketch:", 0) == 0) {
                OverlayLine h = l;
                h.color = tk.sketchHalo;
                h.width += tk.haloExtra;
                h.id.clear();   // (not picked: the line over it is)
                halos.push_back(h);
            }
        ref.lines.insert(ref.lines.begin(), halos.begin(), halos.end());
        std::vector<cc::render::OverlayPoint> rings;
        for (const cc::render::OverlayPoint& p : ref.points)
            if (p.id.rfind("sketch:", 0) == 0)
                rings.push_back({p.p, tk.sketchHalo, p.size + tk.haloExtra, true, true, {}, {}, 0.f, p.through});
        ref.points.insert(ref.points.begin(), rings.begin(), rings.end());
    }
    m_refBase = std::move(ref);
    updateOrigin();
}

void MainWindow::updateOrigin()
{
    m_viewport->view()->setReferencePlanePriority(m_pickingSketchPlane || m_toolPlanes || m_dialogOrigin == 1);
    cc::render::Reference ref = m_refBase;
    // Picking a sketch plane: the origin's planes show whatever their eyes say (as Fusion's).
    // A dialog's field that takes an axis (Revolve's) or a plane: those shown too, to be clicked.
    auto shown = [this](const char* k) {
        const bool plane = !strcmp(k, "origin:XY") || !strcmp(k, "origin:XZ") || !strcmp(k, "origin:YZ");
        const bool axis = !strcmp(k, "origin:X") || !strcmp(k, "origin:Y") || !strcmp(k, "origin:Z");
        return m_browser->isShown(k) || ((m_pickingSketchPlane || m_toolPlanes || (m_dialogOrigin & 1)) && plane) ||
               ((m_dialogOrigin & 2) && axis) || ((m_dialogOrigin & 4) && !strcmp(k, "origin:O"));
    };
    bool any = false;
    for (const char* k : {"origin:O", "origin:X", "origin:Y", "origin:Z", "origin:XY", "origin:XZ", "origin:YZ"})
        any = any || shown(k);
    // Shown for a command (a plane, an axis or its point to pick, a sketch's plane): its axes and point always come with
    // it, to see which way is which (picked only where the field takes them: the reference filter).
    const bool forCommand = m_pickingSketchPlane || m_toolPlanes || m_dialogOrigin;
    auto drawn = [&](const char* k) { return shown(k) || (forCommand && (!strcmp(k, "origin:O") || !strcmp(k, "origin:X") || !strcmp(k, "origin:Y") || !strcmp(k, "origin:Z"))); };
    if (any) {
        // Fusion's origin keeps its size on screen: world units per logical pixel at the origin.
        const auto& cam = m_viewport->camera();
        const auto [perPixel, perDepth] = cam.worldPerPixel();
        const float depth = std::max(QVector3D::dotProduct(-cam.eye(), cam.forward()), 1e-3f);
        const float unit = (perPixel + perDepth * depth) * float(m_viewport->view()->devicePixelRatio());
        const float plane = (m_pickingSketchPlane ? 148.f : 96.f) * unit, axis = plane * 1.13f;
        const auto& tk = theme::tokens();
        const QColor blue = theme::originPlaneColour();
        struct PlaneLabel {
            QString name;
            QVector3D corner[4];
            QPointF projected[4];
        };
        std::vector<PlaneLabel> planes;
        const auto* screen = m_viewport->view();
        auto originPlane = [&](const char* key, QVector3D u, QVector3D v, const QString& name) {
            if (!shown(key))
                return;
            u *= plane;
            v *= 0.82f * plane;
            PlaneLabel caption{name, {-u - v, u - v, u + v, -u + v}, {}};
            const auto& c = caption.corner;
            ref.quads.push_back({{c[0], c[1], c[2], c[3]}, theme::withAlpha(blue, 0.045), key, true});
            for (int k = 0; k < 4; ++k)
                ref.lines.push_back({c[k], c[(k + 1) % 4], theme::withAlpha(blue, 0.94), 1.35f, false, key, 0.f, true});
            for (int k = 0; k < 4; ++k)
                if (!screen->toPixels(c[k], caption.projected[k]))
                    return;
            planes.push_back(caption);
        };
        originPlane("origin:XY", {1,0,0}, {0,-1,0}, tr("Top Plane"));
        originPlane("origin:XZ", {1,0,0}, {0,0,1}, tr("Front Plane"));
        originPlane("origin:YZ", {0,-1,0}, {0,0,1}, tr("Right Plane"));
        // Typeset in the plane's own coordinates. Sample the font at twice
        // its displayed size so that oblique strokes stay smooth.
        QFont font(QStringLiteral("Segoe UI"));
        font.setPixelSize(32);
        font.setBold(true);
        const QFontMetricsF metrics(font);
        std::vector<QRectF> occupied;
        for (const auto& caption : planes) {
            const auto& c = caption.corner;
            const auto& p = caption.projected;
            const float width = float(metrics.horizontalAdvance(caption.name) + 2);
            const float height = float(metrics.height() + 2);
            const float margin = 7 * unit;
            double best = 1e30;
            cc::render::OverlayText label;
            label.text = caption.name;
            label.pixelSize = font.pixelSize();
            label.bold = font.bold();
            QRectF chosen;
            for (int k = 0; k < 4; ++k) {
                int end = (k + 1) % 4, opposite = (k + 3) % 4;
                const auto a = p[end] - p[k], b = p[opposite] - p[k];
                // On the reverse side exchange the two reading axes, so
                // glyphs never appear mirrored or upside down.
                const double area = a.x() * b.y() - a.y() * b.x();
                if (area < 0)
                    std::swap(end, opposite);
                const auto edge = p[end] - p[k];
                if (edge.x() < 0 || edge.manhattanLength() < 1)
                    continue;
                const auto across = c[end] - c[k], inward = c[opposite] - c[k];
                const auto x = across.normalized(), y = inward.normalized();
                const float scale = std::min(0.5f * unit, (across.length() - 2 * margin) / width);
                const auto half = x * (width * scale / 2);
                const auto down = y * (height * scale / 2);
                const double length = QLineF(p[k], p[end]).length();
                const double projectedHeight = std::abs(area) / length;
                const double opacity = std::clamp((projectedHeight / (inward.length() / unit) - .055) / .12, 0., 1.);
                for (bool right : {false, true}) {
                    const auto centre = (right ? c[end] - half - x * margin : c[k] + half + x * margin) + down + y * margin;
                    QPointF leftPx, rightPx;
                    if (!screen->toPixels(centre - half, leftPx) || !screen->toPixels(centre + half, rightPx))
                        continue;
                    const QLineF baseline(leftPx, rightPx);
                    const auto box = QRectF(leftPx, rightPx).normalized().adjusted(-7, -7, 7, 7);
                    double cost = 12 * std::abs(edge.y()) / length + (right ? 1 : 0) + 20 * (1 - opacity);
                    for (const auto& prior : occupied)
                        if (box.intersects(prior))
                            cost += 100;
                    for (const auto& other : planes)
                        if (&other != &caption)
                            for (int j = 0; j < 4; ++j)
                                if (baseline.intersects(QLineF(other.projected[j], other.projected[(j + 1) % 4]), nullptr) ==
                                    QLineF::BoundedIntersection)
                                    cost += 20;
                    if (cost < best) {
                        best = cost;
                        label.at = centre;
                        label.planeRight = x * scale;
                        label.planeDown = y * scale;
                        label.color = theme::withAlpha(blue, opacity);
                        chosen = box;
                    }
                }
            }
            if (!chosen.isEmpty()) {
                if (label.color.alpha() > 0)
                    occupied.push_back(chosen);
                ref.texts.push_back(std::move(label));
            }
        }
        const std::pair<const char*, QColor> axes[] = {{"origin:X", tk.axisX}, {"origin:Y", tk.axisY}, {"origin:Z", tk.axisZ}};
        for (int k = 0; k < 3; ++k)
            if (drawn(axes[k].first)) {
                const QVector3D tip = QVector3D(k == 0, k == 1, k == 2) * axis;
                ref.lines.push_back({{0, 0, 0}, tip, axes[k].second, 4.f, false, {}, 0.7f, true});
                ref.lines.push_back({{0, 0, 0}, tip, axes[k].second, 2.f, false, axes[k].first, 0.f, true});
                // Picking a plane, an axis or a point (theme.md 5.3): its name by the tip, 10 px bold in the axis' colour on
                // a knockout of the canvas (the axes' halo), a little past the tip the way the axis runs on screen.
                if (forCommand) {
                    QPointF o, e;
                    QPointF away(0.7071, -0.7071);
                    const auto* view = m_viewport->view();
                    if (view->toPixels({0, 0, 0}, o) && view->toPixels(tip, e) && std::hypot(e.x() - o.x(), e.y() - o.y()) > 12)
                        away = (e - o) / std::hypot(e.x() - o.x(), e.y() - o.y());
                    cc::render::OverlayText label;
                    label.at = tip;
                    label.text = QString(QChar('X' + k));
                    label.color = axes[k].second;
                    label.pixelSize = 10;
                    label.bold = true;
                    label.knockout = 0.85f;
                    label.pad = 3;
                    label.padY = 1;
                    label.offset = away * 11;
                    ref.texts.push_back(label);
                }
            }
        // The point: an 8 px fill in a 1.5 px neutral ring, seen through the model (it's where everything is measured from).
        if (drawn("origin:O")) {
            ref.points.push_back({{0, 0, 0}, tk.originRing, 8.f, true, true, {}, "origin:O", 1.1f, true});
            ref.points.push_back({{0, 0, 0}, tk.originFill, 5.f, true, true, {}, "origin:O", 1.1f, true});
        }
    }
    // The ground grid outside sketch mode: suppress the fine crosshatch, depth-tested under the
    // model, on the XY plane; the nav bar's Grid menu and View settings turn it off.
    {
        cc::render::ViewWindow::GridSpec g;
        g.on = !m_sketch && QSettings().value("view/layoutGrid", true).toBool();
        g.origin = {0, 0, 0};
        g.u = {1, 0, 0};
        g.v = {0, 1, 0};
        g.minor = theme::withAlpha(theme::tokens().gridMinor, 0.012);
        g.major = theme::tokens().gridMajor;
        g.strength = 0.5f;
        g.overModel = false;
        m_viewport->view()->setGrid(1, g);
        if (!m_sketch)
            m_viewport->view()->setGrid(0, {});
    }
    m_viewport->view()->setReference(std::move(ref));
}

// ---- Reference geometry under the mouse -------------------------------------------------------

bool MainWindow::rayAt(QMouseEvent* e, QVector3D& origin, QVector3D& dir) const
{
    m_viewport->camera().rayAt(e->position() * m_viewport->view()->devicePixelRatio(), origin, dir);
    return dir.lengthSquared() > 0;
}

bool MainWindow::referencePress(const std::string& id, const QVector3D& world, QMouseEvent* e)
{
    if (!m_last || !m_last->finalState || !m_doc)
        return false;
    (void)e;
    // A datum's handle: resize it.
    if (id.rfind("handle:", 0) == 0) {
        const std::string rest = id.substr(7);   // plane:<id>:<k> | axis:<id>:<end>
        const size_t a = rest.find(':'), b = rest.rfind(':');
        if (a == std::string::npos || b == a)
            return false;
        DatumDrag dd;
        dd.plane = rest.substr(0, a) == "plane";
        dd.datum = rest.substr(a + 1, b - a - 1);
        dd.handle = std::stoi(rest.substr(b + 1));
        if (!m_drawnExtent.count(dd.datum))
            return false;
        m_datumDrag = dd;
        m_extentPreview[dd.datum] = m_drawnExtent[dd.datum];
        return true;
    }
    // A sketch's free curve or point: drag it, its constraints holding (as in the editor).
    if (id.rfind("sketch:", 0) == 0) {
        const size_t slash = id.find('/');
        if (slash == std::string::npos)
            return false;
        const std::string sketch = id.substr(7, slash - 7), what = id.substr(slash + 1);
        auto it = m_last->finalState->sketches.find(sketch);
        if (it == m_last->finalState->sketches.end() || !it->second || !it->second->solved)
            return false;
        const auto& g = *it->second;
        const bool isCurve = what.rfind("curve:", 0) == 0;
        const std::string item = what.substr(what.find(':') + 1);
        const auto& freeList = isCurve ? g.freeCurves : g.freePoints;
        if (std::find(freeList.begin(), freeList.end(), item) == freeList.end())
            return false;   // fully constrained: it only selects
        SketchDrag sd;
        sd.sketch = sketch;
        sd.preview = std::make_shared<cc::sketch::Sketch>(*g.solved);
        const cc::sketch::Sketch& s = *sd.preview;
        std::set<std::string> ids;
        if (isCurve) {
            if (const auto* c = s.curve(item)) {
                for (const std::string* p : {&c->a, &c->b, &c->center, &c->handle0, &c->handle1, &c->apex})
                    if (!p->empty())
                        ids.insert(*p);
                ids.insert(c->poles.begin(), c->poles.end());
            }
        } else {
            ids.insert(item);
        }
        for (const std::string& pid : ids)
            if (const auto* p = s.point(pid); p && !p->fixed)
                sd.start.push_back({pid, {p->x, p->y}});
        if (sd.start.empty())
            return false;
        gp_Ax3 frame = g.frame;
        if (const auto feature = m_last->definition->feature(sketch))
            frame.Transform(cc::doc::componentPlacement(*m_last->definition, m_last->assembly.get(), feature->component));
        const gp_Vec rel(frame.Location(), gp_Pnt(world.x(), world.y(), world.z()));
        sd.u0 = rel.Dot(gp_Vec(frame.XDirection()));
        sd.v0 = rel.Dot(gp_Vec(frame.YDirection()));
        sd.active = true;
        m_sketchDrag = std::move(sd);
        return true;
    }
    return false;
}

void MainWindow::referenceDrag(QMouseEvent* e)
{
    QVector3D o, d;
    if (!rayAt(e, o, d) || !m_last || !m_last->finalState)
        return;
    const auto& st = *m_last->finalState;
    if (m_datumDrag) {
        auto& ext = m_extentPreview[m_datumDrag->datum];
        if (m_datumDrag->plane) {
            auto p = st.planes.find(m_datumDrag->datum);
            if (p == st.planes.end() || ext.size() != 4)
                return;
            const gp_Ax3& f = p->second.frame;
            const QVector3D n(float(f.Direction().X()), float(f.Direction().Y()), float(f.Direction().Z()));
            const QVector3D c(float(f.Location().X()), float(f.Location().Y()), float(f.Location().Z()));
            const float den = QVector3D::dotProduct(n, d);
            if (std::abs(den) < 1e-6f)
                return;
            const QVector3D hit = o + d * (QVector3D::dotProduct(c - o, n) / den);
            const QVector3D rel = hit - c;
            const double u = QVector3D::dotProduct(rel, QVector3D(float(f.XDirection().X()), float(f.XDirection().Y()), float(f.XDirection().Z())));
            const double v = QVector3D::dotProduct(rel, QVector3D(float(f.YDirection().X()), float(f.YDirection().Y()), float(f.YDirection().Z())));
            // Corners: 0 (u0, v0), 1 (u1, v0), 2 (u1, v1), 3 (u0, v1); at least 1 mm across.
            const int k = m_datumDrag->handle;
            if (k == 0 || k == 3)
                ext[0] = std::min(u, ext[1] - 1.0);
            else
                ext[1] = std::max(u, ext[0] + 1.0);
            if (k == 0 || k == 1)
                ext[2] = std::min(v, ext[3] - 1.0);
            else
                ext[3] = std::max(v, ext[2] + 1.0);
        } else {
            auto a = st.axes.find(m_datumDrag->datum);
            if (a == st.axes.end() || ext.size() != 2)
                return;
            // The point on the axis nearest the mouse ray.
            const gp_Ax1& ax = a->second.axis;
            const QVector3D p0(float(ax.Location().X()), float(ax.Location().Y()), float(ax.Location().Z()));
            const QVector3D u(float(ax.Direction().X()), float(ax.Direction().Y()), float(ax.Direction().Z()));
            const QVector3D w = p0 - o;
            const float b = QVector3D::dotProduct(u, d), dd = QVector3D::dotProduct(u, w), ee = QVector3D::dotProduct(d, w);
            const float den = 1 - b * b;
            if (std::abs(den) < 1e-6f)
                return;
            const double t = (b * ee - dd) / den;
            if (m_datumDrag->handle == 0)
                ext[0] = std::min(t, ext[1] - 1.0);
            else
                ext[1] = std::max(t, ext[0] + 1.0);
        }
        updateReference();
        return;
    }
    if (m_sketchDrag && m_sketchDrag->active) {
        auto it = st.sketches.find(m_sketchDrag->sketch);
        if (it == st.sketches.end() || !it->second)
            return;
        gp_Ax3 f = it->second->frame;
        if (const auto feature = m_last->definition->feature(m_sketchDrag->sketch))
            f.Transform(cc::doc::componentPlacement(*m_last->definition, m_last->assembly.get(), feature->component));
        const QVector3D n(float(f.Direction().X()), float(f.Direction().Y()), float(f.Direction().Z()));
        const QVector3D c(float(f.Location().X()), float(f.Location().Y()), float(f.Location().Z()));
        const float den = QVector3D::dotProduct(n, d);
        if (std::abs(den) < 1e-6f)
            return;
        const QVector3D rel = o + d * (QVector3D::dotProduct(c - o, n) / den) - c;
        const double u = QVector3D::dotProduct(rel, QVector3D(float(f.XDirection().X()), float(f.XDirection().Y()), float(f.XDirection().Z())));
        const double v = QVector3D::dotProduct(rel, QVector3D(float(f.YDirection().X()), float(f.YDirection().Y()), float(f.YDirection().Z())));
        cc::sketch::SolveOptions opt;
        opt.analyze = false;
        opt.maxIterations = 25;
        const double du = u - m_sketchDrag->u0, dv = v - m_sketchDrag->v0;
        const double travel = std::hypot(du - m_sketchDrag->lastDu, dv - m_sketchDrag->lastDv);
        m_sketchDrag->lastDu = du;
        m_sketchDrag->lastDv = dv;
        for (const auto& [pid, at] : m_sketchDrag->start)
            opt.drag.push_back({pid, at[0] + du, at[1] + dv});
        sketchdrag::advance(*m_sketchDrag->preview, std::move(opt), travel);
        updateReference();
    }
}

void MainWindow::referenceRelease(QMouseEvent*)
{
    if (m_datumDrag) {
        const std::string id = m_datumDrag->datum;
        const std::vector<double> ext = m_extentPreview[id];
        m_datumDrag.reset();
        m_extentPreview.erase(id);
        cc::doc::Json e = cc::doc::Json::array();
        for (double x : ext)
            e.push_back(x);
        op("datum.extent", {{"feature", id}, {"extent", e}});
        updateReference();
        return;
    }
    if (m_sketchDrag && m_sketchDrag->active) {
        const auto feature = m_doc->definition()->feature(m_sketchDrag->sketch);
        auto args = feature ? sketchdrag::edit(feature->data, *m_sketchDrag->preview) : cc::doc::Json::object();
        if (args.empty()) {
            m_sketchDrag.reset();
            updateReference();
            return;
        }
        args["feature"] = m_sketchDrag->sketch;
        args["label"] = "Drag";
        m_sketchDrag->active = false;
        try {
            m_doc->apply("sketch.edit", args);
            m_sketchDrag->waitGeneration = m_doc->generation();
        } catch (const cc::doc::OpError& err) {
            showStatus(QString::fromUtf8(err.what()), 8000);
            m_sketchDrag.reset();
        }
        updateReference();
    }
}

void MainWindow::referenceHoverChanged(const std::string& id)
{
    if (id.rfind("joint:", 0) == 0 && m_doc) {
        const auto f = m_doc->definition()->feature(id.substr(6, id.find_first_of("@#") - 6));
        if (f && f->data.value("locked", false))
            QToolTip::showText(QCursor::pos(), tr("%1 is locked: unlock it to move it").arg(QString::fromStdString(f->name)), m_viewport);
        else
            QToolTip::hideText();
    } else
        QToolTip::hideText();
    // Handles show on hover; the cursor says what a press will do.
    bool draggable = id.rfind("handle:", 0) == 0;
    if (!draggable && id.rfind("sketch:", 0) == 0 && m_last && m_last->finalState) {
        const size_t slash = id.find('/');
        auto it = slash == std::string::npos ? m_last->finalState->sketches.end()
                                             : m_last->finalState->sketches.find(id.substr(7, slash - 7));
        if (it != m_last->finalState->sketches.end() && it->second) {
            const std::string what = id.substr(slash + 1), item = what.substr(what.find(':') + 1);
            const auto& list = what.rfind("curve:", 0) == 0 ? it->second->freeCurves : it->second->freePoints;
            draggable = std::find(list.begin(), list.end(), item) != list.end();
        }
    }
    if (draggable)
        m_viewport->view()->setCursor(Qt::SizeAllCursor);
    else
        m_viewport->view()->unsetCursor();
    updateReference();
}

void MainWindow::referenceSelectionChanged()
{
    updateReference();
    if (m_pickingSketchPlane)
        sketchPlanePicked();
}

void MainWindow::toggleVisibilityUnderCursor()
{
    if (!m_browser)
        return;
    auto* view = m_viewport->view();
    auto& scene = m_viewport->scene();
    const auto r = m_last;
    std::unordered_set<std::string> bodies;
    if (r && r->finalState)
        for (const auto& b : r->finalState->bodies)
            if (b)
                bodies.insert(b->id);
    // What's a body of the design (not a preview's or a tool's object): its browser row's key.
    auto isBody = [&](const std::string& object) {
        return bodies.count(object.substr(0, object.find('@'))) > 0;
    };
    std::set<std::string> keys;
    std::unordered_set<std::string> hiddenObjects;
    QStringList names;
    int components = 0, bodyCount = 0;
    const auto hidePart = [&](const std::string& key, const std::vector<std::string>& objects) {
        if (keys.insert(key).second)
            ++components;
        hiddenObjects.insert(objects.begin(), objects.end());
    };
    const auto hideBody = [&](const std::string& object) {
        if (keys.insert("body:" + object).second && ++bodyCount <= 3)
            names << QString::fromStdString(r->bodyName(object.substr(0, object.find('@'))));
        hiddenObjects.insert(object);
    };
    const bool hovered = scene.hover && isBody(scene.hover->object);
    const bool hoverSelected = hovered && std::any_of(scene.selection.begin(), scene.selection.end(), [&](const auto& s) {
        return s.object == scene.hover->object;
    });
    if (view->partPickPending() && (!hovered || hoverSelected)) {
        showStatus(tr("Component information is still loading; press V again when it is ready"), 4000);
        return;
    }
    if (hovered && !hoverSelected) {
        const auto& object = scene.hover->object;
        if (view->bodiesFirst() && m_browser->partPending(object)) {
            showStatus(tr("Component information is still loading; press V again when it is ready"), 4000);
            return;
        }
        const auto part = view->bodiesFirst() ? m_browser->partOf(object) : std::pair<std::string, std::vector<std::string>>{};
        if (!part.first.empty())
            hidePart(part.first, part.second);
        else
            hideBody(object);
    } else {
        // A single click represents a component even though the renderer highlights all its bodies.
        // Keep that semantic pick instead of issuing a separate display refresh for every body.
        for (const auto& part : view->selectedParts())
            hidePart(part.key, part.bodies);
        for (const auto& s : scene.selection)
            if (!hiddenObjects.count(s.object) && isBody(s.object))
                hideBody(s.object);
    }
    if (keys.empty()) {
        showStatus(tr("Nothing to hide: hold the mouse over a component or body and press V"), 4000);
        return;
    }
    // Remove hidden picks once, then publish all visibility changes with one display refresh.
    std::erase_if(scene.selection, [&](const auto& s) { return hiddenObjects.count(s.object); });
    view->hoverNone();
    emit view->selectionChanged();
    m_browser->setShownMany(std::vector<std::string>(keys.begin(), keys.end()), false);
    if (bodyCount > 3)
        names = QStringList{tr("%n body(s)", nullptr, bodyCount)};
    if (components)
        names.prepend(tr("%n component(s)", nullptr, components));
    showStatus(tr("Hidden: %1  (Shift+V shows all bodies)").arg(names.join(QStringLiteral(", "))), 5000);
}

void MainWindow::showAllBodies()
{
    if (!m_browser)
        return;
    if (!m_isolated.empty()) {   // (an isolated body's others come back too)
        m_isolated.clear();
        m_browser->setIsolated({});
    }
    const int n = m_browser->showAllBodies();
    showStatus(n ? tr("%n hidden body(s) shown again", nullptr, n) : tr("Every body is shown"), 4000);
}

bool MainWindow::setVisibility(const std::string& key, int show)
{
    refreshNow();
    if (show >= 0)
        m_browser->setShown(key, show > 0);
    return m_browser->isShown(key);
}

void MainWindow::documentSettings()
{
    if (!m_doc)
        return;
    if (auto* existing = findChild<QDialog*>("document_settings:dialog")) {
        existing->raise();
        existing->activateWindow();
        return;
    }
    const auto doc = m_doc;
    auto* dlg = new QDialog(this, Qt::Tool);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setObjectName("document_settings:dialog");
    dlg->setWindowTitle(tr("Document Settings"));
    auto* form = new QFormLayout(dlg);
    auto* name = new QLineEdit(QString::fromStdString(doc->definition()->name), dlg);
    name->setObjectName("document_settings:name");
    form->addRow(tr("Name"), name);
    auto* lengthUnit = new QComboBox(dlg);
    lengthUnit->setObjectName("document_settings:units");
    for (const auto& [label, key] : {std::pair{tr("Millimeter (mm)"), "mm"}, {tr("Centimeter (cm)"), "cm"},
                                    {tr("Meter (m)"), "m"}, {tr("Inch (in)"), "in"}, {tr("Foot (ft)"), "ft"}})
        lengthUnit->addItem(label, key);
    lengthUnit->setCurrentIndex(lengthUnit->findData(units::length(*doc->definition())));
    lengthUnit->setToolTip(tr("Units for dimensions, measurements and numbers entered without a unit. Existing geometry keeps its size."));
    form->addRow(tr("Length Units"), lengthUnit);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dlg);
    buttons->button(QDialogButtonBox::Ok)->setObjectName("document_settings:ok");
    buttons->button(QDialogButtonBox::Cancel)->setObjectName("document_settings:cancel");
    connect(buttons, &QDialogButtonBox::accepted, dlg, [this, doc, dlg, name, lengthUnit] {
        const std::string title = name->text().trimmed().toStdString();
        if (title.empty()) {
            name->setFocus();
            return;
        }
        try {
            doc->beginTransaction("Document Settings");
            if (title != doc->definition()->name)
                doc->apply("doc.rename", {{"name", title}});
            const QString unit = lengthUnit->currentData().toString();
            if (unit != units::length(*doc->definition()))
                doc->apply("design.extra", {{"key", "display_units"}, {"value", unit.toStdString()}, {"label", "Change length units"}});
            doc->commitTransaction();
            dlg->accept();
        } catch (const std::exception& error) {
            doc->abortTransaction();
            showStatus(QString::fromUtf8(error.what()));
        }
    });
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    form->addRow(buttons);
    dlg->show();
}

void MainWindow::refreshNow(bool force)
{
    if (!m_doc)
        return;
    const auto result = m_doc->result(true);
    // Script reads/input only need the current immutable result shown once. Reapplying it rebuilt the browser and
    // redrew a large assembly before every mouse event. Explicit UI refreshes still handle theme/edit-state changes.
    if (force || result != m_last)
        onResult(result);
    if (m_feature)
        m_feature->previewNow(!m_previewShown);   // (a script's screenshot shows it)
}

bool MainWindow::screenshotNow(const QString& path)
{
    refreshNow();
    const QImage img = m_viewport->grabFramebuffer();
    return !img.isNull() && img.save(path);
}

void MainWindow::flagErrors(const cc::doc::RegenResultPtr& r)
{
    if (!m_board || !r || !r->definition)
        return;
    std::set<QString> now;
    for (size_t i = 0; i < r->records.size() && i < r->definition->features.size(); ++i) {
        const auto& rec = r->records[i];
        const auto& f = *r->definition->features[i];
        const QString key = QString::fromStdString("feature:" + f.id);
        if (rec.status == cc::doc::FeatureRecord::Status::Warning && !rec.messages.empty()) {
            // A warning: amber, with Disregard (set aside in the design) beside its x (off the board till it reads otherwise).
            const QString text = tr("%1: %2").arg(QString::fromStdString(f.name), QString::fromStdString(rec.messages.front()));
            if (m_dismissedWarnings.count(key + '\n' + text))
                continue;
            if (m_changeFlags.count(key))
                continue;   // (a mate an update changed: its flag says more, and stays till seen)
            now.insert(key);
            m_board->flag(key, text, true);
            continue;
        }
        if (rec.status != cc::doc::FeatureRecord::Status::Error)
            continue;
        now.insert(key);
        const QString why = rec.messages.empty() ? tr("it couldn't be built") : QString::fromStdString(rec.messages.front());
        m_board->flag(key, tr("%1 failed: %2").arg(QString::fromStdString(f.name), why));
    }
    // Put right (or another design shown): no longer flagged.
    for (const QString& key : m_flagKeys)
        if (!now.count(key))
            m_board->unflag(key);
    m_flagKeys = now;
}

void MainWindow::reportReferenceUpdate(const cc::doc::Json& r)
{
    if (!m_board)
        return;
    for (const auto& [key, feature] : m_changeFlags)
        m_board->unflag(key);   // (the last update's: this one says what stands now)
    m_changeFlags.clear();
    std::map<std::string, std::string> names;
    if (m_doc && m_doc->definition())
        for (const auto& f : m_doc->definition()->features)
            names[f->id] = f->name;
    int count = 0;
    for (const cc::doc::Json& j : r.value("joints", cc::doc::Json::array())) {
        const std::string id = j.value("feature", std::string());
        // One flag a mate, under the key a failure has (a mate that then fails: that flag says so, not a second one).
        const cc::doc::Json changes = j.value("changes", cc::doc::Json::array());
        if (changes.empty())
            continue;
        const QString key = QStringLiteral("feature:%1").arg(QString::fromStdString(id));
        m_changeFlags[key] = id;
        m_flagKeys.erase(key);   // (the board's row is this flag's now: a warning's going doesn't take it off)
        ++count;
        m_board->flag(key, tr("%1 after the update: %2 (click to fix)")
                               .arg(QString::fromStdString(j.value("name", std::string())), QString::fromStdString(changes[0].value("detail", std::string()))));
    }
    for (const cc::doc::Json& mv : r.value("moved", cc::doc::Json::array())) {
        const QString key = QStringLiteral("assembly_change:moved:%1").arg(QString::fromStdString(mv.value("occurrence", std::string())));
        std::string joint;
        if (mv.contains("joints") && mv["joints"].is_array() && !mv["joints"].empty())
            joint = mv["joints"][0].get<std::string>();
        m_changeFlags[key] = joint;
        QString how = tr("moved %1 mm").arg(mv.value("distance", 0.0), 0, 'f', 2);
        if (mv.value("angle", 0.0) > 0.01)
            how += tr(" and turned %1\u00b0").arg(mv.value("angle", 0.0), 0, 'f', 1);
        const QString name = QString::fromStdString(mv.value("name", std::string()));
        m_board->flag(key, joint.empty() ? tr("%1 %2 with the update").arg(name, how)
                                         : tr("%1 %2 with the update: click to check %3").arg(name, how, QString::fromStdString(names[joint])));
        ++count;
    }
    // A sub-assembly open in a tab with changes of its own: brought up to date there, not saved (what's above took its file).
    for (const cc::doc::Json& l : r.value("levels", cc::doc::Json::array()))
        if (l.value("unsaved", false)) {
            const QString key = QStringLiteral("assembly_change:unsaved:%1").arg(QString::fromStdString(l.value("file", std::string())));
            m_changeFlags[key] = std::string();
            m_board->flag(key, tr("%1 was brought up to date in its tab but not saved (it has changes of its own): save it, then Update")
                                   .arg(QString::fromStdString(l.value("name", std::string()))));
            ++count;
        }
    if (count)
        showStatus(tr("The update changed how the parts are held: see what, bottom right"), 8000);
}

void MainWindow::flagFailure(const QString& message)
{
    if (m_board)
        m_board->flag(QStringLiteral("failure:%1").arg(++m_failures), message);
    showStatus(message, 10000);
}

void MainWindow::showStatus(const QString& message, int ms)
{
    if (m_prompt)
        m_prompt->show(message, ms);
    static QString last;   // the log gets each message once, not on every redraw
    if (!message.isEmpty() && message != last)
        spdlog::info("status: {}", message.toStdString());
    last = message;
}

void MainWindow::updateTitle()
{
    QString name = tr("Untitled");
    bool modified = false;
    if (m_doc) {
        name = QString::fromStdString(m_doc->definition()->name);
        modified = m_doc->modified();
    }
    if (m_doc && m_doc->definition()->isAssembly())
        name += tr(" (Assembly)");
    setWindowTitle(QStringLiteral("%1%2 - CleanCAD").arg(name, modified ? QStringLiteral(" *") : QString()));
    updateTabs();
    persistSession();
}

void MainWindow::newDocument(const std::string& kind)
{
    const bool assembly = kind == "assembly";
    setDocument(std::make_shared<cc::doc::Document>(uniqueDocumentName(assembly).toStdString(), assembly ? "assembly" : "part"), true);
    updateTitle();
    showStatus(assembly ? tr("New assembly: insert the designs it's made of (Insert), then join them") : tr("New part"), assembly ? 6000 : 2500);
}

QString MainWindow::askFile(bool save, const QString& title, const QString& filter, const QString& suggested)
{
    if (m_nextFile) {
        const QString answer = *m_nextFile;
        m_nextFile.reset();
        return answer;
    }
    return save ? QFileDialog::getSaveFileName(this, title, suggested, filter) : QFileDialog::getOpenFileName(this, title, suggested, filter);
}

void MainWindow::importFile()
{
    const QString path = askFile(false, tr("Import"),
                                 tr("Models and meshes (*.step *.stp *.iges *.igs *.brep *.stl *.obj *.3mf);;STEP (*.step *.stp);;IGES (*.iges *.igs);;"
                                    "BREP (*.brep);;Meshes (*.stl *.obj *.3mf);;All files (*)"));
    if (!path.isEmpty())
        importPath(path, 1.0);
}

void MainWindow::importPath(const QString& path, double scale)
{
    if (!m_doc || m_importing)
        return;
    // A big file takes a while to read: off the main thread, the window live meanwhile. What it adds is one undo step.
    const QString name = QFileInfo(path).fileName();
    const std::string file = path.toStdString();
    // A STEP of an assembly: its product tree as components (an assembly holds no bodies: always so, its parts written as
    // part files beside it), or flat into a part if that's what's asked.
    const QString suffix = QFileInfo(path).suffix().toLower();
    bool asAssembly = false;
    if (suffix == QLatin1String("step") || suffix == QLatin1String("stp"))
        asAssembly = m_doc->definition()->isAssembly() || (cc::doc::stepHasAssembly(file) && askImportAssembly(name));
    std::filesystem::path parts;   // (an assembly's: where its part files go)
    if (asAssembly && m_doc->definition()->isAssembly()) {
        try {
            parts = cc::doc::importPartsFolder(*m_doc);
        } catch (const std::exception& e) {
            showStatus(QString::fromUtf8(e.what()), 8000);
            return;
        }
    }
    m_importing = true;
    showStatus(tr("Reading %1...").arg(name), 0);
    QApplication::setOverrideCursor(Qt::BusyCursor);
    auto doc = m_doc;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([doc, self, file, name, scale, asAssembly, parts] {
        cc::doc::Json data;
        std::string error;
        try {
            if (!asAssembly)
                data = cc::doc::prepareImport(file, scale);
            else if (parts.empty())
                data = cc::doc::prepareImportAssembly(file);
            else
                data = cc::doc::writeImportParts(cc::doc::prepareImportAssembly(file), parts);
        } catch (const std::exception& e) {
            error = e.what();
        } catch (...) {
            error = "the kernel couldn't read it";
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, doc, data = std::move(data), error, name, asAssembly] {
            QApplication::restoreOverrideCursor();
            if (!self)
                return;
            self->m_importing = false;
            if (!error.empty()) {
                self->showStatus(QString::fromStdString(error), 8000);
                return;
            }
            try {
                if (asAssembly) {
                    const cc::doc::Json r = cc::doc::applyImportAssembly(*doc, data);
                    self->showStatus(tr("Imported %1 as an assembly: %n products", nullptr, r.value("products", 0)).arg(name), 6000);
                    self->m_viewport->fitAll();
                    return;
                }
                const cc::doc::Json r = cc::doc::applyImport(*doc, data);
                self->showStatus(tr("Imported %1: %n bodies", nullptr, int(r["bodies"].size())).arg(name), 6000);
                self->m_viewport->fitAll();
            } catch (const std::exception& e) {
                self->showStatus(QString::fromUtf8(e.what()), 8000);
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::exportDesign(const QString& title, const QString& filter, const QString& suggested)
{
    if (!m_doc)
        return;
    QString path = askFile(true, title, filter, suggested.isEmpty() ? QString::fromStdString(m_doc->definition()->name) : suggested);
    if (path.isEmpty())
        return;
    if (QFileInfo(path).suffix().isEmpty())
        path += QStringLiteral(".step");
    const auto last = m_doc->result(false);
    if (!last) {
        showStatus(tr("The design is still building: try again in a moment"), 5000);
        return;
    }
    // Written off the main thread too (STEP and a fine mesh can take a while).
    showStatus(tr("Exporting %1...").arg(QFileInfo(path).fileName()), 0);
    QPointer<MainWindow> self(this);
    QApplication::setOverrideCursor(Qt::BusyCursor);
    const std::string file = path.toStdString();
    const QString name = QFileInfo(path).fileName();
    QThreadPool::globalInstance()->start([self, file, name, last] {
        std::string error;
        try {
            cc::kernel::exportFile(file, cc::doc::exportBodies(*last));
        } catch (const std::exception& e) {
            error = e.what();
        } catch (...) {
            error = "the kernel couldn't write it";
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, error, name] {
            QApplication::restoreOverrideCursor();
            if (self)
                self->showStatus(error.empty() ? tr("Exported %1").arg(name) : QString::fromStdString(error), error.empty() ? 5000 : 8000);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::insertDrawing()
{
    if (!m_doc)
        return;
    const QString path = askFile(false, tr("Insert DXF or SVG"), tr("Drawings (*.dxf *.svg);;DXF (*.dxf);;SVG (*.svg)"));
    if (path.isEmpty())
        return;
    try {
        const cc::doc::Json add = cc::doc::drawingAdd(cc::doc::readDrawing(path.toStdString()));
        // Into the sketch being edited; else a new one on the ground plane, named for the file.
        std::string feature = m_sketch ? m_sketch->featureId() : std::string();
        m_doc->beginTransaction("Insert " + QFileInfo(path).fileName().toStdString());
        try {
            if (feature.empty()) {
                cc::doc::Json data = {{"plane", "XY"}};
                const cc::doc::Json made = m_doc->apply("feature.add", {{"type", "sketch"}, {"name", QFileInfo(path).baseName().toStdString()}, {"data", data}});
                feature = made.at("id").get<std::string>();
            }
            m_doc->apply("sketch.edit", {{"feature", feature}, {"add", add}});
            m_doc->commitTransaction();
        } catch (...) {
            m_doc->abortTransaction();
            throw;
        }
        showStatus(tr("Inserted %1").arg(QFileInfo(path).fileName()), 5000);
        if (!m_sketch)
            m_viewport->fitAll();
    } catch (const std::exception& e) {
        showStatus(QString::fromUtf8(e.what()), 8000);
    }
}

void MainWindow::captureImage()
{
    const QString path = askFile(true, tr("Capture Image"), tr("PNG image (*.png);;JPEG image (*.jpg)"),
                                 m_doc ? QString::fromStdString(m_doc->definition()->name) + ".png" : QStringLiteral("capture.png"));
    if (path.isEmpty())
        return;
    if (m_viewport->grabFramebuffer().save(path))
        showStatus(tr("Saved %1").arg(QFileInfo(path).fileName()), 5000);
    else
        showStatus(tr("Couldn't save %1").arg(QFileInfo(path).fileName()), 8000);
}

void MainWindow::openDocument()
{
    QString path;
    if (m_nextFile) {
        path = *m_nextFile;
        m_nextFile.reset();
    } else {
        path = QFileDialog::getOpenFileName(this, tr("Open design"), QSettings().value("project/folder").toString(),
                                            tr("CleanCAD designs (*.ccd *.cca);;Parts (*.ccd);;Assemblies (*.cca)"));
    }
    if (!path.isEmpty())
        openPath(path);
}

void MainWindow::saveThumbnail(const QString& path)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    const QImage shot = m_viewport->grabFramebuffer();
    if (!shot.isNull())
        shot.scaled(256, 192, Qt::KeepAspectRatio, Qt::SmoothTransformation).save(path);
}

bool MainWindow::saveDocument(bool saveAs)
{
    if (!m_doc)
        return false;
    const std::filesystem::path current = m_doc->path();
    // In a project a save is a new version; and an old version opened and saved becomes the design's next version, it doesn't overwrite that one.
    std::filesystem::path projectFolder;
    std::string projectName;
    std::error_code ec;
    if (!saveAs && !current.empty()) {
        if (current.parent_path().parent_path().filename() == ".versions") {
            projectFolder = current.parent_path().parent_path().parent_path();
            projectName = current.parent_path().filename().string();
        } else if (std::filesystem::is_directory(current.parent_path() / ".versions" / current.stem(), ec)) {
            projectFolder = current.parent_path();
            projectName = current.stem().string();
        }
    }
    try {
        if (!projectName.empty()) {
            const int version = cc::doc::saveToProject(*m_doc, projectFolder, projectName);
            saveThumbnail(QString::fromStdString((projectFolder / ".thumbnails" / (projectName + ".png")).string()));
            showStatus(tr("Saved %1, version %2").arg(QString::fromStdString(projectName)).arg(version));
        } else {
            QString path = QString::fromStdString(current.string());
            if (saveAs || path.isEmpty()) {
                if (m_nextFile) {
                    path = *m_nextFile;
                    m_nextFile.reset();
                } else {
                    const QString folder = QSettings().value("project/folder").toString();
                    const bool assembly = m_doc->definition()->isAssembly();
                    const QString suggested = QString::fromStdString(m_doc->definition()->name) + QString::fromLatin1(cc::doc::designExtension(assembly));
                    path = QFileDialog::getSaveFileName(this, assembly ? tr("Save assembly") : tr("Save part"), folder.isEmpty() ? suggested : folder + "/" + suggested,
                                                        assembly ? tr("CleanCAD assemblies (*.cca)") : tr("CleanCAD parts (*.ccd)"));
                }
                if (path.isEmpty())
                    return false;
                // Its kind's extension, whatever was typed.
                const QString ext = QString::fromLatin1(cc::doc::designExtension(m_doc->definition()->isAssembly()));
                if (path.endsWith(".ccd") || path.endsWith(".cca"))
                    path.chop(4);
                path += ext;
            }
            // A design goes by the name of its file.
            const std::string stem = QFileInfo(path).completeBaseName().toStdString();
            if (m_doc->definition()->name != stem)
                m_doc->apply("doc.rename", {{"name", stem}});
            m_doc->save(path.toStdString());
            showStatus(tr("Saved %1").arg(path));
        }
        rememberRecentFile(QString::fromStdString(m_doc->path().string()));
        updateTitle();
        if (m_dataPanel && m_dataPanel->isVisible())
            m_dataPanel->refresh();
        return true;
    } catch (const std::exception& e) {
        showStatus(QString::fromUtf8(e.what()), 8000);
        return false;
    }
}

// ---- Sketch mode ----------------------------------------------------------------------------

void MainWindow::chooseSketchPlane()
{
    if (!m_doc)
        newDocument();
    finishSketch();
    if (m_pickingSketchPlane)
        return;
    m_pickingSketchPlane = true;
    // Only faces of bodies pick (with the planes); the origin's planes show meanwhile.
    m_filterBeforePick = m_viewport->selectionFilter();
    m_viewport->selectionFilter() = {false, true, false, false};   // planar faces only
    m_viewport->scene().selection.clear();
    m_viewport->view()->setReferenceSelection({});
    m_viewport->sceneChanged();
    if (!m_cancelPick) {
        m_cancelPick = new QAction(this);
        m_cancelPick->setShortcut(QKeySequence(Qt::Key_Escape));
        m_cancelPick->setShortcutContext(Qt::ApplicationShortcut);
        connect(m_cancelPick, &QAction::triggered, this, [this] {
            endSketchPlanePick();
            showStatus(tr("Create Sketch cancelled"), 2500);
        });
        addAction(m_cancelPick);
    }
    m_cancelPick->setEnabled(true);
    // Planes pick (the origin's, construction planes); the origin's axes and point are there to see which way is which.
    m_viewport->view()->setReferenceFilter([](const std::string& id) {
        return id == "origin:XY" || id == "origin:XZ" || id == "origin:YZ" || id.rfind("plane:", 0) == 0;
    });
    updateOrigin();
    showStatus(tr("Select a plane or planar face to sketch on (Esc to cancel)"), 600000);
}

void MainWindow::endSketchPlanePick()
{
    if (!m_pickingSketchPlane)
        return;
    m_pickingSketchPlane = false;
    if (m_cancelPick)
        m_cancelPick->setEnabled(false);
    if (!m_feature)
        m_viewport->view()->setReferenceFilter({});
    m_viewport->selectionFilter() = m_filterBeforePick;
    m_viewport->scene().selection.clear();
    m_viewport->view()->setReferenceSelection({});
    m_viewport->sceneChanged();
    updateOrigin();
}

void MainWindow::sketchPlanePicked()
{
    if (!m_pickingSketchPlane || !m_last || !m_last->finalState)
        return;
    // A plane of the origin or a construction plane.
    const auto& refs = m_viewport->view()->referenceSelection();
    if (refs.size() == 1) {
        const std::string& id = refs[0];
        cc::doc::Json plane;
        if (id == "origin:XY" || id == "origin:XZ" || id == "origin:YZ")
            plane = id.substr(7);
        else if (id.rfind("plane:", 0) == 0)
            plane = id.substr(6);
        if (!plane.is_null()) {
            endSketchPlanePick();
            createSketch(plane);
        } else {
            m_viewport->view()->setReferenceSelection({});
            showStatus(tr("That isn't a plane: select a plane or planar face (Esc to cancel)"), 600000);
        }
        return;
    }
    // A face of a body: only a flat one.
    const auto& sel = m_viewport->scene().selection;
    if (sel.size() != 1 || sel[0].kind != cc::render::PickKind::Face)
        return;
    const auto& scene = m_viewport->scene();
    const int oi = scene.indexOf(sel[0].object);
    if (oi < 0 || !scene.objects()[size_t(oi)].mesh)
        return;
    const auto& mesh = *scene.objects()[size_t(oi)].mesh;
    if (sel[0].index < 0 || size_t(sel[0].index) >= mesh.faces.size())
        return;
    const int topo = int(mesh.faces[size_t(sel[0].index)].topoIndex);
    const cc::doc::Body* body = m_last->finalState->body(sel[0].object);
    bool flat = false;
    if (body) {
        int k = 0;
        for (TopExp_Explorer ex(body->shape, TopAbs_FACE); ex.More(); ex.Next(), ++k)
            if (k == topo) {
                flat = BRepAdaptor_Surface(TopoDS::Face(ex.Current())).GetType() == GeomAbs_Plane;
                break;
            }
    }
    if (!flat) {
        m_viewport->scene().selection.clear();
        m_viewport->sceneChanged();
        showStatus(tr("That face isn't flat: select a plane or planar face (Esc to cancel)"), 600000);
        return;
    }
    const cc::doc::Json face = {{"body", sel[0].object}, {"face", topo}};
    endSketchPlanePick();
    createSketch(face);
}

void MainWindow::editFeature(const std::string& id)
{
    if (!m_doc)
        return;
    const auto f = m_doc->definition()->feature(id);
    if (!f)
        return;
    if (f->type == "sketch") {
        editSketch(id);
        return;
    }
    if (f->type == "position") {
        showPosition(id);
        return;
    }
    if (f->type == "base_feature") {
        if (auto* existing = findChild<QDialog*>("optimize:dialog"); existing && existing->isVisible()) {
            existing->raise();
            existing->activateWindow();
            return;
        }
        if (f->data.contains("surface_reduction")) {
            showStatus(tr("This base feature has already been optimized."), 8000);
            return;
        }
        const auto doc = m_doc;
        const auto definition = doc->definition();
        auto* dlg = new QDialog(this, Qt::Tool);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setObjectName("optimize:dialog");
        dlg->setWindowTitle(tr("Optimize surfaces · %1").arg(QString::fromStdString(f->name)));
        auto* layout = new QVBoxLayout(dlg);
        auto* summary = new QLabel(tr("Checking spline surfaces and validating the result…"), dlg);
        summary->setTextFormat(Qt::PlainText);
        summary->setObjectName("optimize:summary");
        summary->setMinimumWidth(370);
        summary->setWordWrap(true);
        layout->addWidget(summary);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dlg);
        auto* ok = buttons->button(QDialogButtonBox::Ok);
        ok->setObjectName("optimize:ok");
        ok->setEnabled(false);
        buttons->button(QDialogButtonBox::Cancel)->setObjectName("optimize:cancel");
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
        dlg->show();

        // Prepare the replacement bytes once on private shapes. Rebuild and
        // journal replay only read those bytes, just like the original import.
        QPointer<QDialog> dialog(dlg);
        QThreadPool::globalInstance()->start([this, dialog, summary, ok, buttons, doc, definition, f] {
            using cc::doc::Json;
            Json patch = Json::array();
            int before = 0, after = 0, count = 0;
            double bound = 0;
            QString error;
            try {
                const auto& bodies = f->data.at("bodies");
                for (size_t i = 0; i < bodies.size(); ++i) {
                    const auto& b = bodies[i];
                    auto result = cc::kernel::reduceSurfacePoles(b.at("shape").get_ref<const std::string&>());
                    if (result.blob.empty()) continue;
                    auto body = b;
                    body["shape"] = std::move(result.blob);
                    patch.push_back(Json::array({i, std::move(body)}));
                    count += result.surfaces;
                    before += result.before;
                    after += result.after;
                    bound = std::max(bound, result.maxDeviation);
                }
            } catch (...) {
                error = tr("Could not validate the replacement geometry. The original bodies are unchanged.");
            }
            QMetaObject::invokeMethod(qApp, [=, changes = std::move(patch)] {
                if (!dialog || !dialog->isVisible()) return;
                if (!error.isEmpty() || changes.empty()) {
                    summary->setText(error.isEmpty() ? tr("No spline surfaces could be reduced safely. The original geometry is unchanged.") : error);
                    buttons->button(QDialogButtonBox::Cancel)->setText(tr("Close"));
                    dialog->adjustSize();
                    return;
                }
                const QString result = count == 1 ? tr("%1 control points → %2 on one spline surface.").arg(before).arg(after) :
                    tr("%1 control points → %2 across %3 spline surfaces.").arg(before).arg(after).arg(count);
                summary->setText(result + tr("\n\nSurfaces can move up to 0.002 mm. The 3D edges stay in place. "
                                             "Check downstream features before saving. You can undo this edit."));
                dialog->adjustSize();
                ok->setEnabled(true);
                connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
                    if (m_doc != doc || doc->definition() != definition || m_feature || m_sketch || m_tool) {
                        dialog->reject();
                        showStatus(tr("The design changed. Double-click the base feature again to recheck it."), 8000);
                        return;
                    }
                    Json report{{"before", before}, {"after", after}, {"surfaces", count}, {"bound_mm", bound}};
                    dialog->accept();
                    op("feature.edit", {{"feature", f->id}, {"data", {{"bodies_patch", changes}, {"surface_reduction", report}}}});
                });
            }, Qt::QueuedConnection);
        });
        return;
    }
    const FeatureSpec* spec = featureSpecFor(f->type, f->data);
    for (QAction* a : findChildren<QAction*>())   // its command (by the spec it opens)
        if (spec && featureSpec(a->objectName().toStdString()) == spec) {
            startFeature(a->objectName().toStdString(), f->id);
            return;
        }
    showStatus(tr("%1 has no dialog yet").arg(QString::fromStdString(f->name)), 5000);
}

void MainWindow::createSketch(const cc::doc::Json& plane)
{
    if (!m_doc)
        newDocument();
    if (m_dataPanel)
        m_dataPanel->hide();
    try {
        cc::doc::Json data = {{"plane", plane}, {"points", cc::doc::Json::object()}, {"curves", cc::doc::Json::array()},
                              {"constraints", cc::doc::Json::array()}, {"dimensions", cc::doc::Json::array()}};
        if (m_doc->definition()->isAssembly())
            data["reference"] = true;   // (an assembly's sketches are to lay parts out by, and for them to take in)
        const cc::doc::Json r = m_doc->apply("feature.add", {{"type", "sketch"}, {"data", data}});
        editSketch(r["id"].get<std::string>());
    } catch (const cc::doc::OpError& e) {
        showStatus(QString::fromUtf8(e.what()));
    }
}

bool MainWindow::eventFilter(QObject* o, QEvent* e)
{
    if (o == this && e->type() == QEvent::WindowActivate && activePane()->window() != window()) activatePane();
    if (!ownsInput(o, e)) return false;
    if ((e->type() == QEvent::MouseButtonPress || e->type() == QEvent::FocusIn || e->type() == QEvent::KeyPress) &&
        cc::render::ViewWindow::userInput(e)) activatePane();
    // A panel with no hold on the view's keys (Parts List, Drive Joints, ...): Esc closes it wherever the focus is, as every other tool.
    if (e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape && m_tool && !m_tool->hasInput() &&
        !QApplication::activeModalWidget() && !QApplication::activePopupWidget()) {
        QMetaObject::invokeMethod(this, [this] { endTool(); }, Qt::QueuedConnection);
        return true;
    }
    // The Data Panel, nothing else open: Esc closes it wherever the focus is (it had to have it).
    if (e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape && m_dataPanel && m_dataPanel->isVisible() &&
        !m_tool && !m_feature && !m_sketch && !QApplication::activeModalWidget() && !QApplication::activePopupWidget()) {
        m_dataPanel->hide();
        return true;
    }
    if (e->type() == QEvent::Resize && o == centralWidget() && m_dataPanel && m_dataPanel->isVisible())
        placeDataPanel();
    // A sketch being edited (no dialog over it) takes the view's input: if anything has left the
    // view without it, a press gives it back (else the sketch can't be clicked or drawn on).
    if (o == m_viewport->view() && (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseMove) && m_sketch &&
        !m_feature && !m_tool && m_viewport->view()->inputHandler() != m_sketch.get()) {
        spdlog::warn("the sketch editor had lost the view's input: given back");
        m_viewport->view()->setInputHandler(m_sketch.get());
    }
    return QMainWindow::eventFilter(o, e);
}

void MainWindow::editSketch(const std::string& sketch)
{
    if (!m_doc)
        return;
    const auto def = m_doc->definition();
    auto i = def->indexOf(sketch);
    if (!i || def->features[*i]->type != "sketch") {
        showStatus(tr("No sketch '%1'").arg(QString::fromStdString(sketch)));
        return;
    }
    endTool();
    endFeature();   // (a solid command's dialog closes: the sketch is edited instead)
    finishSketch();
    QElapsedTimer timing;
    timing.start();
    // As Fusion: the model rolls back to the sketch while it's edited (the features after it
    // show rolled back), and comes back when the sketch is finished.
    m_doc->setViewMarker(def->features[*i]->id);
    m_sketch = std::make_unique<SketchEditor>(m_doc, def->features[*i]->id, m_viewport);
    updateJog();
    spdlog::info("edit sketch: editor ready after {} ms", timing.elapsed());
    if (QSettings().value("view/sketchFocus", true).toBool())
        refreshNow();   // the model stands back while it's edited
    if (m_construction)
        m_sketch->setConstructionKey(m_construction->shortcut());
    if (m_centerline)
        m_sketch->setCenterlineKey(m_centerline->shortcut());
    m_sketch->setArcModifier(arcModifier());
    m_sketch->setCommandRunner([this](const QKeySequence& k) {
        for (QAction* a : m_sketchActions)
            if (a->isEnabled() && a->shortcuts().contains(k)) {
                a->trigger();
                return true;
            }
        return false;
    });
    parkShortcuts(true);
    connect(m_sketch.get(), &SketchEditor::status, this, [this](const QString& m) { showStatus(m, 8000); });
    connect(m_sketch.get(), &SketchEditor::quickMeasureChanged, this, [this] { updateQuickMeasure(); });
    connect(m_sketch.get(), &SketchEditor::finished, this, [this] { finishSketch(); });
    // Esc twice on a sketch with nothing in it: finished, and the empty sketch deleted.
    connect(m_sketch.get(), &SketchEditor::blankFinished, this, [this] {
        const std::string id = m_sketch ? m_sketch->featureId() : std::string();
        finishSketch();
        if (m_doc && !id.empty())
            try {
                m_doc->apply("feature.delete", {{"feature", id}});
                showStatus(tr("Sketch finished: it was empty, so it's gone"));
            } catch (const std::exception& e) {
                spdlog::warn("deleting an empty sketch: {}", e.what());
            }
    });
    for (QAction* a : m_sketchActions)
        a->setEnabled(true);
    for (QAction* a : m_sketchTools->actions())
        if (a->text() == tr("Select"))
            a->setChecked(true);   // the editor starts in Select
    m_ribbon->setContextual(m_sketchTab, true);
    {
        auto shown = m_sketch->display();
        shown.snap = m_snapGrid->isChecked();
        m_sketch->setDisplay(shown);
    }
    const auto& d = m_sketch->display();
    m_palette->setValues(d.points, d.dimensions, d.constraints, d.projected, d.profiles, d.grid, d.snap);
    m_palette->show();
    m_palette->reposition();
    if (m_last)
        m_browser->setResult(m_last, m_sketch->featureId());
    updateReference();
    QApplication::processEvents();
    m_sketch->lookAt();
    spdlog::info("edit sketch: in sketch mode after {} ms", timing.elapsed());
    showStatus(tr("Editing %1").arg(QString::fromStdString(def->features[*i]->name)));
}

void MainWindow::finishSketch()
{
    if (!m_sketch)
        return;
    m_sketch->finishing();   // (a text placed but not OK'd is added; any dialog closes)
    m_sketch.reset();
    updateQuickMeasure();   // (the sketch's readout goes; updates the jog too)
    if (QSettings().value("view/sketchFocus", true).toBool())
        refreshNow();   // the model comes forward again
    parkShortcuts(false);
    if (m_doc)
        m_doc->setViewMarker({});
    for (QAction* a : m_sketchActions) {
        a->setChecked(false);
        a->setEnabled(false);
    }
    m_ribbon->setContextual(m_sketchTab, false);
    m_palette->hide();
    if (m_last)
        m_browser->setResult(m_last, {});
    updateReference();
    showStatus(tr("Sketch finished"));
}

} // namespace cc::ui
