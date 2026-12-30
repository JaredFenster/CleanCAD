#pragma once

// The application window, laid out as Fusion's Design workspace: the application bar (data,
// file, save, undo / redo, document tabs), the toolbar (workspace, tabs, command groups), the
// canvas with the browser, ViewCube, navigation bar and sketch palette floating on it, and the
// timeline along the bottom.

#include "cc/doc/Document.h"
#include "cc/kernel/Mesh.h"
#include "cc/render/ViewWindow.h"

#include <QMatrix4x4>
#include <atomic>
#include <QVector3D>
#include <QLibrary>
#include <QTimer>
#include <QToolButton>
#include <optional>
#include <QMainWindow>

#include "cc/sketch/Sketch.h"

#include <array>
#include <tuple>
#include <functional>
#include <map>
#include <set>
#include "cc/doc/Section.h"
#include "cc/kernel/Slice.h"

#include <QPointer>

#include <memory>
#include <optional>
#include <vector>

#include "cc/ui/Browser.h"
#include "cc/ui/Theme.h"

class QAction;
class QActionGroup;
class QLabel;
class QMenu;
class QDockWidget;
class QTableWidget;
class QSplitter;

namespace cc::render {
class Viewport;
}

struct CleanCADHost;

namespace cc::ui {
class AgentMarkupStore;
class AgentMarkupDialog;
struct PictureState;

class SketchEditor;
class FeatureCommand;
class Ribbon;
class RibbonTab;
class BrowserPanel;
class TimelineBar;
class ViewCube;
class NavBar;
class SketchPalette;
class PromptLine;
class ParametersDialog;
class CommandSearch;
class ViewTool;
class JointJog;
struct ToolHost;
class MarkingMenu;
class DrawingPanel;
class RibbonGroup;
class ActivityPanel;
class AppUpdate;
class RecoveryManager;

class SpaceMouse;
class PreferencesDialog;

class MainWindow : public QMainWindow, public cc::render::ReferenceInput {
    Q_OBJECT
public:
    // Ribbon commands that do nothing yet (tests make sure none are left).
    QStringList pendingCommands() const;
    // Every command the window has, as JSON: id, label, and for those with a dialog the feature type and its fields.
    std::string commandSpecs() const;
    // What's open just now, as JSON: {"feature", "tool", "sketch", "panels": [names]}. (Scripts: did that leave anything behind?)
    std::string uiState() const;
    // A design's call-outs from a script (JSON [{"point", "text", "color"}]): shown while it's the design in the window.
    void setAnnotations(const std::string& uuid, const std::string& items);
    // Views saved with the design. restore: false if it has none of that name.
    void saveNamedView(const std::string& name);
    bool restoreNamedView(const std::string& name);
    // The embedded Python, for Scripts and Add-ins (the app links it; this library doesn't).
    void setPython(std::function<bool(const std::string&)> run, std::function<std::string(const std::string&)> eval)
    {
        m_pythonRun = std::move(run);
        m_pythonEval = std::move(eval);
        if (this == m_workspaceRoot)
            for (const auto& pane : m_workspacePanes) if (pane && pane != this) pane->setPython(m_pythonRun, m_pythonEval);
    }
    // Add-ins' commands, on the Utilities tab. `run` happens on the main thread.
    void addCommand(const std::string& id, const QString& label, const QString& icon, const QString& key, std::function<void()> run, const QString& group = {});
    void removeCommand(const std::string& id);
    // A C++ plugin. Throws saying why it won't load.
    void loadPlugin(const QString& path);
    bool pluginLoaded(const QString& path) const;
    // What the bell says now.
    QStringList notifications() const { return m_notifications; }
    // What the next folder dialog answers, for scripts.
    void setNextFolder(const QString& folder) { m_nextFolder = folder; }
    explicit MainWindow(cc::render::GraphicsApi api, QWidget* parent = nullptr, MainWindow* workspace = nullptr);
    ~MainWindow() override;

    cc::render::Viewport* viewport() const { return m_viewport; }
    bool picturesPending() const;
    nlohmann::json pictureStats() const;
    void finishPictures();

    // The design shown in the window. Showing a document starts its crash journal.
    std::shared_ptr<cc::doc::Document> document() const { return m_doc; }
    // Shows a design: its tab, or a new one. A new one takes the place of a tab nobody has touched, unless keepEmpty.
    void setDocument(std::shared_ptr<cc::doc::Document> doc, bool keepEmpty = false);
    // Closes its tab. If it's modified, answer: "save" | "discard" | "cancel"; "": asks. False: it stayed open.
    bool closeDocument(std::shared_ptr<cc::doc::Document> doc, const QString& answer = {}, bool script = false);
    std::shared_ptr<cc::doc::Document> scriptDocument();
    std::shared_ptr<cc::doc::Document> scriptDocumentContext(std::shared_ptr<cc::doc::Document> doc, bool bind);
    void protectScriptDocument(std::shared_ptr<cc::doc::Document> doc);
    void showScriptDocument(std::shared_ptr<cc::doc::Document> doc);
    void withScriptView(const std::function<void()>& call);
    std::vector<std::shared_ptr<cc::doc::Document>> documents() const;
    MainWindow* workspaceRoot() const { return m_workspaceRoot; }
    MainWindow* scriptWindow() const;
    MainWindow* activePane() const;
    MainWindow* paneById(int id) const;
    MainWindow* documentPane(const cc::doc::Document* document) const;
    static MainWindow* paneForObject(QObject* object);
    static MainWindow* currentPane();
    // An embedded editor is a peer, not part of this editor's command/widget catalogue.
    template<class T, class... Args> QList<T> findChildren(Args&&... args) const {
        auto found = QMainWindow::findChildren<T>(std::forward<Args>(args)...);
        found.removeIf([this](T child) { return paneForObject(child) != this; });
        return found;
    }
    template<class T, class... Args> T findChild(Args&&... args) const {
        const auto found = findChildren<T>(std::forward<Args>(args)...);
        return found.isEmpty() ? nullptr : found.first();
    }
    bool ownsInput(QObject* object, QEvent* event) const;
    void activatePane();
    bool moveDocument(std::shared_ptr<cc::doc::Document> doc, const QString& destination,
                      MainWindow* target = nullptr, QPoint position = {});
    nlohmann::json workspaceState() const;
    void showAgentMarkup();
    nlohmann::json agentMarkup(const nlohmann::json& request);
    QPixmap grabWorkspace();
    void setPaneInitializer(std::function<void(MainWindow*)> initialize) {
        m_workspaceRoot->m_initializePane = std::move(initialize);
        for (const auto& pane : m_workspaceRoot->m_workspacePanes) if (pane) m_workspaceRoot->m_initializePane(pane);
    }
    // The tessellations cached on disk, shared by every document (a design recovered off the main thread gets it first).
    static std::shared_ptr<cc::kernel::MeshDiskCache> meshDiskCache();
    void setNextAnswer(const QString& answer) { m_nextAnswer = answer; }   // (scripts: a question's answer)
    void restoreSession();                                                 // the saved designs that were open
    void setRememberSession(bool on) { m_workspaceRoot->m_rememberSession = on; persistSession(); }
    void showRecoveryManager(bool startup = false);

    // Plays a motion study or a drag in the view, a step per frame, nothing regenerated or
    // committed (the header of core/doc/src/AssemblyOps.cpp has the motion spec; a drag is
    // {"drag": path, "grab"?: [x, y, z], "track": [[seconds, [x, y, z]], ...], "duration"}).
    // Throws cc::doc::FeatureError naming the field.
    void play(const std::string& spec);
    std::string playStats() const;   // JSON: frames, solve / apply / frame times, stuck, limited, done
    void stopPlaying();

    // Waits for the active document's current result, shows it, and saves the viewport as PNG.
    bool screenshotNow(const QString& path);
    void showScreenshot();
    // A review sheet: every icon large, every dropdown, the bars (light and dark) as PNGs in dir.
    void writeUiSheet(const QString& dir);
    // Shows the active document's current result right away (waits for it).
    void refreshNow(bool force = true);
    // Placed parts gliding to where a change put them (a joint made, edited, undone): at their end at once (scripts).
    void finishGlide();
    // A dialog's OK still waiting on its check: done (scripts see what they asked for).
    void finishPendingOk();

    void showStatus(const QString& message, int ms = 5000);
    // A script's entry runs (on the script thread: the window works on meanwhile), or this thread waits on long work
    // (cc::doc::Regenerator::setWaitHook, runPumping): the view navigates (wheel, middle drag, hover:
    // ViewWindow::setNavigationOnly), the panels, the progress board and the rest live, but nothing else of the user's input
    // is taken (an application event filter drops it: clicks, keys, shortcuts, menus, drops; a dialog that comes up
    // meanwhile takes its own; the script's own input goes through), and the window isn't closed under it (asked to, it says
    // so and stays; a script's cc.app.quit() closes it: allowCloseWhileBusy).
    void setScriptBusy(bool on);
    // (an entry runs: what ui_state()["script_busy"]["entry"] says). Once one has run 0.4 s the ribbon is veiled ("busy:veil"):
    // a padlock and why the modelling tools don't answer, what does meanwhile.
    void setScriptEntry(bool on);
    void allowCloseWhileBusy() { m_closeWhileBusy = true; }
    void noteScriptBusyPump() { ++m_scriptBusyPumps; }   // (counted for ui_state()["script_busy"]: tests)
    bool scriptBusy() const { return m_scriptBusy; }
    // Something that went wrong outside any feature (a failure caught at the event loop): flagged on the progress board.
    void flagFailure(const QString& message);
    // What a reference update did to the joints and where the parts stand: flagged on the progress board ("assembly_change:..."),
    // each opening the joint to fix when clicked.
    void reportReferenceUpdate(const cc::doc::Json& report);
    std::map<QString, std::string> m_changeFlags;   // flag -> the joint it opens

    // Sketch mode: a new sketch on a plane ("XY", "XZ", "YZ" or a construction plane), or an
    // existing sketch (id or name). finishSketch leaves sketch mode.
    // A new sketch on "XY" / "XZ" / "YZ", a construction plane's id, or a planar face
    // ({"body": id, "face": topo index}: the sketch follows the face), then edited.
    void createSketch(const cc::doc::Json& plane);
    void editSketch(const std::string& sketch);
    void finishSketch();
    SketchEditor* sketchEditor() const { return m_sketch.get(); }
    // The Python worker activity panel (cc/ui/ActivityPanel.h).
    ActivityPanel* activityPanel() const { return m_activity; }

    // Light or dark (Fusion's two themes); remembered between sessions.
    void setDarkTheme(bool dark);
    void applyTheme(const theme::ThemeChoice& choice);   // everything follows; remembered
    void showPreferences(const QString& tab = {});
    void setNextFile(const QString& path) { m_nextFile = path; }   // (scripts: a dialog's answer)
    void importFile();                                             // any format the design can take
    void importPath(const QString& path, double scale);
    void exportDesign(const QString& title, const QString& filter, const QString& suggested);
    void insertDrawing();                                          // DXF / SVG into a sketch
    void captureImage();
    // The browser's eye of `key` (show 1 / hide 0 / -1 ask); whether it is shown now.
    bool setVisibility(const std::string& key, int show);
    // V: the body under the cursor (else the selected bodies) hidden, as its browser eye hides it. Shift+V: every body shown.
    void toggleVisibilityUnderCursor();
    void showAllBodies();

protected:
    void closeEvent(QCloseEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    cc::render::GraphicsApi m_graphicsApi;
    MainWindow* m_workspaceRoot = nullptr;
    AgentMarkupStore* m_markupStore = nullptr;
    QPointer<AgentMarkupDialog> m_markupDialog;
    QPointer<MainWindow> m_activePane;
    QPointer<MainWindow> m_scriptPane;
    std::vector<QPointer<MainWindow>> m_workspacePanes;
    int m_paneId = 0, m_nextPaneId = 1;
    QWidget* m_paneContent = nullptr;
    QSplitter* m_workspaceSplit = nullptr;
    QPointer<MainWindow> m_splitPeer, m_splitHost;
    bool m_workspaceChanging = false, m_workspaceClosing = false;
    std::function<void(MainWindow*)> m_initializePane;
    struct WorkspaceCommand { QString label, icon, key, group; std::function<void()> run; };
    std::map<std::string, WorkspaceCommand> m_workspaceCommands;
    bool m_syncCommands = false;
    QPointer<QWidget> m_tabDropGuide;
    QPointer<MainWindow> m_tabDragSource;
    QString m_tabDragDocument, m_tabDropMode;
    QPointer<MainWindow> m_tabDropTarget;
    MainWindow* createPane(MainWindow* host, const QString& mode, QPoint position);
    void tabDrag(const QString& document, const QPoint& global, int phase);
    void removeEmptyPane(MainWindow* pane);
    bool returnPaneDocuments();
    bool canMoveDocument(const std::shared_ptr<cc::doc::Document>& doc);
    void addTabLayoutActions(QMenu& menu, const std::shared_ptr<cc::doc::Document>& doc);
    void restoreWorkspace();
    void persistWorkspace();
    void saveDocumentView();
    QString workspaceRestartGuard() const;
    friend class RecoveryManager;
    RecoveryManager* m_recovery = nullptr;
    void persistSession();
    QWidget* buildAppBar();
    AppUpdate* m_appUpdate = nullptr;
    void buildRibbon();
    void buildSolidTab();
    void buildSketchTab();
    void buildOtherTabs();
    // An assembly's own tab: what places, joins, moves and inspects designs (the same commands as the Solid tab's).
    void buildAssembleTab();
    // The toolbar for the current document's kind: an assembly's tab and no modelling, or a part's, everything.
    void applyDocumentKind();
    void buildCanvas();
    QMenu* buildDisplayMenu();
    QMenu* buildThemeMenu();
    QActionGroup* m_themeGroup = nullptr;
    PreferencesDialog* m_preferences = nullptr;
    QString askFile(bool save, const QString& title, const QString& filter, const QString& suggested = {});
    std::optional<QString> m_nextFile;
    void aliasTabCommands();
    // Scripts, add-ins and C++ plugins (cc/ui/Plugin.h; py/cleancad/addins.py).
    RibbonGroup* m_addinsGroup = nullptr;
    RibbonTab* m_utilitiesTab = nullptr;
    std::map<QString, RibbonGroup*> m_addinGroups;
    std::function<bool(const std::string&)> m_pythonRun;
    std::function<std::string(const std::string&)> m_pythonEval;
    std::map<std::string, std::string> m_annotations;
    DrawingPanel* m_drawing = nullptr;
    RibbonTab* m_drawingTab = nullptr;
    void buildDrawingTab();
    void openDrawing(const std::string& sheet = {});
    void closeDrawing();
    void showAnnotations(const cc::doc::RegenResultPtr& r);
    std::map<std::string, QLibrary*> m_plugins;
    ::CleanCADHost* m_pluginHost = nullptr;
    std::string m_pluginText;
    friend struct PluginGlue;
    bool setFeatureImage(const QString& path);
    // Canvases and decals of a result, to the view.
    void updatePictures(const cc::doc::RegenResultPtr& r);
    void startPictureBuild();
    std::shared_ptr<PictureState> m_pictureState;
    // Designs in designs (cc/doc/Project.h).
    void toggleDataPanel();
    void insertDesign(const QString& path, const QString& mirror = {});   // mirror: "YZ" | "XZ" | "XY" (its mirror image)
    QString askMirrorPlane(const QString& name);   // "YZ" | "XZ" | "XY", empty if cancelled (cc.app.next_answer)
    void openReference(const std::string& feature);
    // The browser's Update (an occurrence's row, its menu) or Update All (ref empty): brought in again, what it did to the
    // mates flagged as the Reference Manager's Update does.
    void updateReferenceFromBrowser(const std::string& ref);
    // Update off the window's thread: the files below read, brought up to date and saved on a worker (a card on the progress
    // board, Stop-able), only the ops on the shown design carried here one at a time; meanwhile the window is busy as for a
    // script's entry (the view navigates, the browser looks). `done` here when it's over. No main-thread runner (no Python):
    // here and now, as before.
    void startUpdate(const std::string& ref, std::function<void(const cc::doc::Json& result, const QString& error)> done);
    void applyBusy();
    void updateNotifications();
    void applyNotifications(const cc::doc::Json& refs);   // (updateNotifications' files read off this thread, then this)
    void placeDataPanel();
    class ProjectPanel* m_dataPanel = nullptr;
    QToolButton* m_bell = nullptr;
    QMenu* m_bellMenu = nullptr;
    QTimer* m_notificationTimer = nullptr;
    std::optional<QString> m_nextFolder;
    QStringList m_notifications;
    bool m_notifying = false, m_notifyAgain = false;   // (the files being read for updateNotifications; asked again meanwhile)
    bool m_componentColors = false;
    QAction* m_filterActions[4] = {};              // Selection Filters: bodies, faces, edges, vertices
    bool m_importing = false;
    // Keyboard shortcuts: every command's can be set (Preferences > Keyboard Shortcuts), kept in
    // the settings ("shortcuts/<command id>") over the defaults.
    void showShortcuts();
    class KeyBindings* m_keybindings = nullptr;
    void applyShortcuts();
    void setShortcut(const QString& id, const QKeySequence& key);
    Qt::KeyboardModifier arcModifier() const;   // held with the line tool: a tangent arc
    // Sketch mode: the sketch commands' keys are theirs (a solid command with the same key gives
    // it up until the sketch is finished; two on one key would run neither).
    void parkShortcuts(bool sketchMode);
    QAction* m_construction = nullptr;
    QAction* m_centerline = nullptr;
    QAction* commandId(const char* id, const QString& text, const QString& icon, std::function<void()> run = {},
                       const QKeySequence& key = {}, const QString& tip = {});
    QAction* sketchToolId(const char* id, const QString& text, const QString& icon, int tool, const QKeySequence& key = {});
    QAction* command(const QString& text, const QString& icon, std::function<void()> run = {},
                     const QKeySequence& key = {}, const QString& tip = {});
    QAction* sketchTool(const QString& text, const QString& icon, int tool, const QKeySequence& key = {});
    // A document op; errors to the prompt (and a null result).
    cc::doc::Json op(const char* name, const cc::doc::Json& args);
    // Visible sketches, the origin and construction geometry, drawn in the view.
    void updateReference();
    // The origin's point, axes and planes, sized to the view (a constant size on screen, as
    // Fusion's): redrawn as the camera moves, over the rest of the reference.
    void updateOrigin();
    void documentSettings();
    // Change Parameters: one window, beside the model (not modal).
    void showParameters();
    ParametersDialog* m_params = nullptr;
    ActivityPanel* m_activity = nullptr;
    cc::render::SelectionFilter m_filterBeforeAsk;
    bool m_askFilter = false;   // a question has the view's filter
    // The S key: what can run now, by name, at the cursor.
    void showCommandSearch();
    CommandSearch* m_search = nullptr;
    // An Inspect tool over the model (Measure, ...): one at a time; a command ends it.
    template <class T>
    void startTool(auto&&... args);
    void endTool();
    std::unique_ptr<ViewTool> m_tool;
    // An occurrence dragged with the mouse: through the solver, committed as one undo step on release.
    bool startOccurrenceDrag(QPointF logical);
    void moveOccurrenceDrag(QPointF logical);
    void endOccurrenceDrag();
    std::string m_dragPath;
    QVector3D m_dragGrab, m_dragNormal;
    bool m_dragGrabbed = false;
    void makeCommandReal(const QString& id, std::function<void()> run);
    ToolHost toolHost();
    // The section analyses shown (and a dialog's, being set): the view's meshes cut by them. A
    // body's cut is kept while its mesh and the planes stay the same.
    void applySections(std::vector<cc::render::SceneObject>& objects, const cc::doc::RegenResultPtr& r) const;
    void startSection(const std::string& editing);
    std::optional<cc::doc::SectionCells> m_sectionPreview;
    std::string m_sectionEditing;
    std::vector<cc::render::SceneObject> m_extraObjects;   // a tool's, over the model
    bool m_toolPlanes = false;   // a tool wants the origin's planes showing, to pick
    int m_dialogOrigin = 0;      // a feature dialog's field wants the origin's planes (1), axes (2), point (4)
    struct SectionCut {
        std::shared_ptr<const cc::kernel::MeshData> source;   // (keeps the key alive)
        std::shared_ptr<const cc::kernel::MeshData> kept;     // nullptr with removed: nothing left
        std::vector<std::shared_ptr<const cc::kernel::MeshData>> caps;
        bool removed = false;
    };
    mutable std::map<std::string, SectionCut> m_sectionCuts;
    // The marking menu (right-click in the view): what's around it and in its list suit what's
    // going on (a command, a sketch, the model) and what's selected.
    void showMarkingMenu(const QPoint& global, QPointF logical);
    // Select Other (SolidCraft's): what's under a view point listed at the cursor ("select:other", a row each); hovering a
    // row shows it, choosing one selects it (Shift / Ctrl as held) or puts it in the open dialog's field. Esc closes it.
    void showSelectOther(const QPoint& global, QPointF logical);
    QString pickName(const cc::render::PickHit& hit) const;
    QPointer<QWidget> m_selectOther;
    QAction* commandNamed(const QString& id) const;
    void deleteSelection();
    QPointer<MarkingMenu> m_marking;
    QPointer<QAction> m_lastCommand;   // what Repeat runs: the last feature or sketch command
    QObject* m_commandLog = new QObject(this);   // (the receiver that notes it)
    // Create Sketch, as Fusion's: the origin planes show, and clicking one, a construction plane or
    // a planar face makes the sketch there (Esc cancels).
    void chooseSketchPlane();
    void endSketchPlanePick();
    void sketchPlanePicked();
    bool m_pickingSketchPlane = false;
    cc::render::SelectionFilter m_filterBeforePick;
    QAction* m_cancelPick = nullptr;
    // Snap to Grid (the sketch palette's Snap), one setting for every sketch; "snap_to_grid"
    // for cc.app.command.
    QAction* m_snapGrid = nullptr;
    QAction* m_layoutGrid = nullptr;   // the ground grid outside sketch mode ("layout_grid"; the nav bar's Grid menu)
    void editFeature(const std::string& id);
    // The timeline's selected features shown on the model (Fusion's): the faces each made, its
    // sketch's curves, its plane / axis / point.
    void highlightFeatures(const std::vector<std::string>& ids);
    std::vector<cc::render::SelectionItem> m_featureHighlight;
    std::vector<std::string> m_featureHighlightRefs;
    // A solid command's dialog (cc/ui/FeatureDialog.h): new, or opened on a feature to edit it.
    void startFeature(const std::string& command, const std::string& editing = {});
    void endFeature();
    // Press Pull (Q), SolidCraft's: on what's selected, an edge to Fillet, a fillet's / chamfer's face to that feature reopened,
    // another curved face to Offset Face; true if it went there (else Extrude, titled Press Pull).
    bool routePressPull();
    std::vector<cc::render::SceneObject> sceneObjects(const cc::doc::RegenResultPtr& r) const;
    // An assembly moved: its objects' transforms, and nothing else (no setScene, no upload).
    void applyAssemblyMoves(cc::doc::LiveAssembly& live);
    void updateTendons(const cc::doc::LiveAssembly* live, bool deform);
    QDockWidget* m_tendonDock = nullptr;
    QTableWidget* m_tendonTable = nullptr;
    QLabel* m_tendonLegend = nullptr;
    cc::doc::Json m_tendonReadout = cc::doc::Json::array();
    void updateDeformations(const cc::doc::LiveAssembly* live, bool deform);
    struct DeformationDisplay {
        cc::doc::Json recipe, info;
        std::shared_ptr<const cc::kernel::MeshData> mesh;
        uint64_t updates = 0, hits = 0;
    };
    std::map<std::string, DeformationDisplay> m_deformationCache;
    std::string m_deformationDocument;
    cc::doc::Json m_deformationReadout = cc::doc::Json::array();
    // Positions not captured (Fusion's): the Position group's buttons, the browser's marks and the timeline's marker
    // follow them (soon after a move: schedulePositionState); the question when something needs them settled.
    void schedulePositionState();
    void updatePositionState();
    std::string askPosition(const cc::doc::Document& doc, const std::string& why);
    // An assembly being inserted: Rigid (a snapshot of it, its joints as saved) or Flexible (its parts and joints as this
    // design's own, moving here). Scripts: cc.app.next_answer("rigid" | "flexible").
    bool askFlexible(const QString& name);
    // A tab's design for that file (an Update brings it up to date there: cc::doc::setOpenDesigns), and whether to save one that
    // has changes of its own with the update ("save" | "leave"; cc.app.next_answer answers it).
    std::shared_ptr<cc::doc::Document> openDesign(const std::filesystem::path& path) const;
    std::string askSaveUpdated(const QString& name);
    // A STEP of an assembly into a part: its product tree as components, or flattened into one base feature?
    // ("import:assembly" / "import:flat"; cc.app.next_answer("assembly" | "flat"))
    bool askImportAssembly(const QString& name);
    void capturePosition();
    void revertPosition();
    // Fusion's Replace Component on an occurrence ("" : the one selected, in the browser or a body of it in the view): asks
    // for the design's file (cc.app.next_file) and, when its component is placed more than once, whether all of them
    // (cc.app.next_answer "all" | "one"); the file read off this thread.
    void replaceComponent(std::string path);
    // Fusion's assembly Mirror on an occurrence of an inserted design ("": the one selected): asks the plane (the origin's, or a
    // construction plane selected in the view), then its mirror image as a component of its own (cc::doc::planMirrorOccurrence).
    void mirrorComponent(std::string path);
    cc::doc::Json askAssemblyMirrorPlane(const QString& name);
    std::string selectedOccurrence() const;
    // Named poses: kept from where everything stands now (name "": asked, cc.app.next_answer), switched to: the joints moved
    // there in the view for a moment (up to m_poseSeconds, a play through LiveAssembly::stepPose), then landed by the op
    // (landPose: pose.activate from where it stands).
    void savePose(std::string name);
    void activatePose(const std::string& name);
    void landPose(const std::string& name);
    double m_poseSeconds = 0.8;
    // A Position feature (Capture Position's), opened from the timeline: what it moves, said.
    void showPosition(const std::string& id);
    class QTimer* m_positionTimer = nullptr;
    bool m_positionShown = false;
    std::vector<std::string> m_positionMoved;
    // The joints' glyphs and the joint origins' triads ride the live pose (a jog, a drag, a drive, a motion played): each
    // frame they're moved where they are now, in place in the reference (m_glyphDrawn / m_originDrawn: where they were drawn).
    void followJoints(const cc::doc::LiveAssembly& live);
    std::map<std::string, QVector3D> m_glyphDrawn;               // "joint:<key>": its origin as drawn
    std::map<std::string, cc::assembly::Xform> m_originDrawn;    // "jointorigin:<id>": its frame as drawn
    // The feature as it would be, in the view: what it adds or removes (its tool) see-through
    // over the model, as SolidWorks shows it; features without a tool, their result.
    void showPreview(cc::doc::RegenResultPtr r, const std::string& feature);
    std::pair<const void*, std::shared_ptr<cc::kernel::MeshData>> m_toolMesh;
    std::map<const void*, std::shared_ptr<cc::kernel::MeshData>> m_baseMeshes;
    std::set<std::string> m_featureSketches;   // shown while the feature being edited is open   // an edited feature's model before it
    void endPreview();                             // back to the model
    void onResult(cc::doc::RegenResultPtr result);
    void updateTitle();
    void newDocument(const std::string& kind = "part");
    void openDocument();
    bool saveDocument(bool saveAs);

    cc::render::Viewport* m_viewport = nullptr;
    SpaceMouse* m_spaceMouse = nullptr;
    Ribbon* m_ribbon = nullptr;
    RibbonTab* m_solidTab = nullptr;
    RibbonTab* m_assembleTab = nullptr;
    std::vector<RibbonTab*> m_modelTabs;          // what an assembly hasn't: Solid, Surface, Mesh, Sheet Metal, Weldment, Mold
    QList<QAction*> m_partOnly;                   // greyed out in an assembly (their keys too)
    bool m_assemblyMode = false;
    RibbonTab* m_sketchTab = nullptr;
    BrowserPanel* m_browser = nullptr;
    TimelineBar* m_timeline = nullptr;
    ViewCube* m_cube = nullptr;
    // The jog handles at the selected joint's origin (cc/ui/JointJog.h); m_jogTimeline: a joint selected on the timeline
    // (until the view's selection changes), its key.
    JointJog* m_jog = nullptr;
    std::string m_jogTimeline;
    void updateJog();
    cc::render::Reference m_refBase;   // the reference without the origin

    // Reference geometry under the mouse (cc::render::ReferenceInput): sketches shown outside
    // their editor dragged where free; construction planes / axes resized by their handles.
    bool referencePress(const std::string& id, const QVector3D& world, QMouseEvent* e) override;
    void referenceDrag(QMouseEvent* e) override;
    void referenceRelease(QMouseEvent* e) override;
    void referenceHoverChanged(const std::string& id) override;
    void referenceSelectionChanged() override;
    bool rayAt(QMouseEvent* e, QVector3D& origin, QVector3D& dir) const;
    std::map<std::string, std::vector<double>> m_drawnExtent;    // as last drawn, per datum
    std::map<std::string, std::vector<double>> m_extentPreview;  // while a handle is dragged
    struct DatumDrag {
        std::string datum;   // feature id
        bool plane = true;
        int handle = 0;      // plane: corner 0..3; axis: end 0 / 1
    };
    std::optional<DatumDrag> m_datumDrag;
    struct SketchDrag {
        std::string sketch;  // feature id
        std::shared_ptr<cc::sketch::Sketch> preview;
        std::vector<std::pair<std::string, std::array<double, 2>>> start;   // dragged points
        double u0 = 0, v0 = 0, lastDu = 0, lastDv = 0;
        uint64_t waitGeneration = 0;   // the committed drag's result (the preview shows till then)
        bool active = false;
    };
    std::optional<SketchDrag> m_sketchDrag;
    NavBar* m_nav = nullptr;
    SketchPalette* m_palette = nullptr;
    PromptLine* m_prompt = nullptr;
    QuickMeasure* m_quickMeasure = nullptr;
    unsigned long long m_quickGen = 0;   // only the latest selection's asynchronous measure may update the readout
    bool m_quickBusy = false;           // one worker at a time; intermediate selections are coalesced
    void updateQuickMeasure();   // the selection's measure, bottom right (none while a command, tool or sketch is on)
    // Its text for one or two items (Measure's form): any thread, reading the state only.
    static QString quickMeasureText(const cc::doc::ModelState& st, const std::vector<cc::doc::Json>& items, const QString& unit);
    class ProgressBoard* m_board = nullptr;
    std::set<QString> m_flagKeys;   // features flagged on the board now
    std::set<QString> m_dismissedWarnings;   // warnings taken off the board by their x ("feature:<id>\n<text>")
    int m_failures = 0;
    void flagErrors(const cc::doc::RegenResultPtr& r);   // a result's failed features on the board
    class QTabBar* m_docTabs = nullptr;
    bool m_tabsUpdating = false;
    bool m_rememberSession = false;
    bool m_scriptBusy = false;
    bool m_busyRequested = false;   // (setScriptBusy's; busy is that or an Update running)
    bool m_updating = false;        // (startUpdate: an Update runs on a worker)
    int m_updatesStarted = 0;
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);   // (for what a worker posts back)
    bool m_scriptEntry = false;
    std::shared_ptr<cc::doc::Document> m_scriptDocument, m_scriptInitialDocument;
    std::vector<std::shared_ptr<cc::doc::Document>> m_scriptDocuments;
    bool scriptProtects(const cc::doc::Document* doc) const;
    int m_scriptViewDepth = 0;
    bool m_entryMature = false;
    void updateBusyVeil();
    void registerDocument(const std::shared_ptr<cc::doc::Document>& doc);
    QWidget* m_busyVeil = nullptr;
    int m_entrySerial = 0;
    bool m_closeWhileBusy = false;
    int m_scriptBusyWaits = 0, m_scriptBusyPumps = 0;
    class BusyInputFilter* m_busyFilter = nullptr;
    nlohmann::json m_onResultMs;   // the last onResult's parts, ms
    int m_busyBlocked = 0;   // input dropped while busy (tests)
    std::vector<std::string> m_timelineSelection;
    std::string m_isolated;
    std::optional<QString> m_nextAnswer;
    // What goes with a design but isn't in it: where the camera was, what the browser had hidden.
    struct DocView {
        BrowserPanel::ViewState browser;
        QVector3D target;
        float distance = 0, yaw = 0, pitch = 0;
        float roll = 0;
        cc::render::Camera::Projection projection = cc::render::Camera::Projection::Perspective;
        std::vector<cc::render::SelectionItem> selection;
        std::vector<std::string> references;
    };
    std::map<const cc::doc::Document*, DocView> m_docViews;
    void updateTabs();
    void showDocTabMenu(const QPoint& at);
    bool openPath(const QString& path);       // its tab if it's open, else a new one
    QString uniqueDocumentName(bool assembly = false) const;
    QString documentLabel(const cc::doc::Document& doc) const;
    bool askText(const QString& title, const QString& label, QString& text);
    bool confirm(const QString& title, const QString& text);
    void renameCurrentDocument();
    void saveThumbnail(const QString& path);
    QActionGroup* m_sketchTools = nullptr;
    std::vector<QAction*> m_sketchActions;   // enabled only in sketch mode

    std::shared_ptr<cc::doc::Document> m_doc;
    QTimer* m_keepState = nullptr;   // every 2 s: each design shown, its latest state kept beside its journal once it's still
    std::vector<std::shared_ptr<cc::doc::Document>> m_shown;   // every document shown (journals to close)
    uint64_t m_shownGeneration = 0;
    // Placed parts moving between one result and the next glide there (Fusion's joint): scene index, from, to.
    struct Glide {
        std::vector<std::tuple<size_t, QMatrix4x4, QMatrix4x4>> moves;
        uint64_t list = 0;   // the scene's object list it's for
        qint64 started = 0;
    };
    std::optional<Glide> m_glide;
    QTimer* m_glideTimer = nullptr;
    std::string m_glideUuid;   // the design the scene showed last
    void stepGlide();
    void glideFrom(const std::map<std::string, QMatrix4x4>& wasAt);   // what the scene just set moved, eased from there
    // Per solver part (instance): its scene objects. Made again when the scene's list changes.
    std::vector<std::vector<size_t>> m_partObjects;
    uint64_t m_partObjectsList = ~uint64_t(0);
    uint64_t m_transformsApplied = 0;
    const cc::doc::Assembly* m_partObjectsOf = nullptr;
    struct Playing;
    std::shared_ptr<Playing> m_playing;
    void startPlaying(std::shared_ptr<Playing> p);
    std::string m_fittedUuid;
    cc::doc::RegenResultPtr m_last;

    std::unique_ptr<SketchEditor> m_sketch;
    std::unique_ptr<FeatureCommand> m_feature;
    bool m_previewShown = false;
    // A plane / axis / point command's result, drawn as it will be (amber) while its dialog is up.
    cc::doc::RegenResultPtr m_datumPreview;
    std::string m_datumPreviewId;
};

} // namespace cc::ui
