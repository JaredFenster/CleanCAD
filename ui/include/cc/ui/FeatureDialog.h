#pragma once

// The solid commands' dialogs (Fusion's): a CommandPanel on the canvas with selection fields
// filled from picks in the view (profiles, faces, edges, bodies, planes, axes, points, sketch
// curves / points), values (expressions, as typed), choices and checks; a live preview of the
// feature as it would be; OK adds it (or, opened on one, edits it).
//
// Each command is a FeatureSpec: its fields (each with the feature.add data key it fills) and how
// they become the feature's data (core/doc/src/features/*.cpp give the schemas).

#include "cc/doc/Assembly.h"
#include "cc/doc/Document.h"
#include "cc/render/Overlay.h"
#include "cc/render/Scene.h"

#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>

#include <QMatrix4x4>
#include <QObject>
#include <QPointF>
#include <QVector3D>
#include <QString>

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

class QAbstractButton;
class QCheckBox;
class QComboBox;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTimer;
class QTableWidget;

class QLabel;
namespace cc::render {
class Viewport;
}

namespace cc::ui {

class CommandPanel;

// What a selection field takes.
// The picture the next Canvas / Decal dialog takes (the command asks for the file first).
void setPendingFeatureImage(std::string base64, int width, int height);

enum class PickKind {
    Profiles,      // sketch regions: {"sketch", "at": [[u, v], ...]}
    EdgesProfiles, // either (Flange): edges as references, regions as above
    Faces,         // face references
    Edges,         // edge references
    EdgesFaces,    // either (a fillet's: a face means all its edges)
    Bodies,        // body ids
    Plane,         // "XY" | construction plane | planar face
    Axis,          // "X" | construction axis | sketch line | straight edge
    Point,         // "O" | construction point | sketch point | vertex
    Path,          // sketch curves / edges (a sweep's path, a pattern's)
    SketchPoints,  // a sketch's points (a hole's centres)
    SketchCurves,  // a sketch's curves (a rib's, a web's)
    Sketch,        // a whole planar sketch: {"sketch": id}
    Direction,     // an axis or a plane normal
    Target,        // where an extrude starts / ends: a plane, a face, a vertex or a point
    JointOrigin,   // where a joint is: a face, an edge or a vertex
    Features,      // features: from the timeline, or a face of what they made
};

struct FieldSpec {
    enum Kind { Select, Value, Choice, Check, Count, Table };
    Kind kind = Value;
    std::string key;      // its value's place in the data (the builder may move it)
    QString label;
    // Select
    PickKind pick = PickKind::Faces;
    bool cylindersOnly = false;   // of the faces: only round ones can be picked (a thread's)
    bool linesOnly = false;       // of the edges: only straight ones can be picked (a hole's reference edges)
    bool multi = true;
    bool chain = false;   // (Path) a sketch curve brings its chain
    bool pathGroups = false; // Separate sections/guides, each containing selected connected segments.
    // Value: the default as typed, its unit ("mm", "deg", "" for plain numbers)
    QString text;
    const char* unit = "mm";
    bool rawText = false;
    std::vector<QString> tableHeaders;
    std::vector<std::string> tableUnits;
    cc::doc::Json tableDefault = cc::doc::Json::array();
    // Choice: (label, value) pairs; the first is the default unless `text` names another value
    std::vector<std::pair<QString, std::string>> choices;
    bool buttons = false;   // shown as a grid of buttons, one pressed (SolidWorks' mate types)
    int columns = 2;
    bool axisColours = false;   // (buttons X / Y / Z) each in its axis' colour, as the triads draw them (a joint's Normal Axis)
    // Check (a button, pressed in while on, when `text` is given)
    bool on = false;
    // Count
    int count = 2, lo = 1, hi = 500;
    // Shown only while this holds (other fields' values: key -> Json); always when empty.
    std::function<bool(const std::map<std::string, cc::doc::Json>&)> shown;
    // A selection that may stay empty as the values are (a joint's place between two faces: its own place), on top of `optional`.
    std::function<bool(const std::map<std::string, cc::doc::Json>&)> optionalWhen;
    bool optional = false;   // a selection that may stay empty
    int minPicks = 1;        // a selection that needs more than one (a loft's profiles: two)
    int maxPicks = 0;        // > 0: no more than this (full, the next field takes the clicks; one more: the first goes)
    bool advanced = false;   // in the dialog's Advanced section (folded away until opened)
};

struct FeatureSpec {
    std::string type;     // feature.add's
    QString title;        // the dialog's
    std::vector<FieldSpec> fields;
    // From the fields' values (Select: an array of picks, or the one; Value: expression string;
    // Choice: its value; Check: bool; Count: int) to the feature's data. Default: each value
    // under its key (empty selections and hidden fields left out).
    std::function<cc::doc::Json(const std::map<std::string, cc::doc::Json>&)> build;
    // Back from the feature's data to the fields' keys, to edit it, when `build` changes its shape.
    std::function<cc::doc::Json(const cc::doc::Json&)> load;
    // Data flags a new feature gets (true) that one made before them, edited, keeps without: what changed what a field
    // means (a circular pattern's "count_total", a thread's "resize").
    std::vector<std::string> newFlags;
    // The value the view's arrow drives (and its value box shows, typed straight away and kept
    // for the next time): "distance", "radius", "thickness", ... Empty: no arrow.
    std::string arrow;
    bool similar = false;   // a Select Similar button (Tab) for its edges (fillet, chamfer)
    bool dial = false;      // the arrow's value is an angle: Fusion's dial round an axis
    // SolidWorks' Mate: its "kind" chosen from what's picked (two flat faces: Coincident, two round ones: Concentric, a flat
    // and a round one: Tangent) until chosen by hand; and the joint it makes isn't Fusion's face-to-face one.
    bool solidworksMate = false;
    // SolidCraft's compact selection fields (CommandPanel::addSelection's compact): "N selected", an x, the picks folded out
    // on demand; a click a field doesn't take leaves a note saying what it's for. Every tool's but the assembly's (the
    // joints and the Mate keep SolidWorks' boxes).
    bool compact = false;
    // Its join / cut / intersect previewed as the tool alone over the bodies as they are (data "_preview_tool_only", read
    // by core's applyTool): the boolean runs once, for OK's check (SolidCraft's). Every tool that adds or removes material
    // with a tool of its own (extrude, revolve, sweep, loft, hole, thicken, rib, web, the primitives).
    bool toolPreview = false;
    // A second arrow and value box, for this value (Extrude's Two Sides "distance2", a rectangular pattern's "spacing2", a
    // two-distance chamfer's "distance2"; Revolve's Two Sides "angle2" on its arc).
    std::string arrow2;
    // A dial's steps (degrees) as it's dragged: Revolve's 5 (SolidCraft's), a draft's 1; Alt or Ctrl held, tenths.
    double dialStep = 5.0;
    // The arrow's value stays above zero as it's dragged, at least one step (a radius, a wall, a depth); else signed, through
    // zero to the other side (an offset plane, an offset face, a pattern's spacing).
    bool positive = false;
    // Extrude as Press Pull (Q, SolidCraft's): titled so, and its first pick an edge, a curved face or a fillet's / chamfer's
    // face goes where Q would send it (Host::reroute).
    bool pressPull = false;
};

// The specs for the solid tab's commands, by command id ("extrude", "fillet", ...); null if none.
const FeatureSpec* featureSpec(const std::string& command);
// The command for a feature (to edit it): its spec, by the feature's type and data.
const FeatureSpec* featureSpecFor(const std::string& type, const cc::doc::Json& data);
// That command's id ("circular_pattern", "midplane"): its ribbon button's icon is the feature's on the timeline. Empty if none.
std::string featureCommandFor(const std::string& type, const cc::doc::Json& data);
// A feature's tool as the see-through mesh a preview shows, right side out. Any thread.
std::shared_ptr<cc::kernel::MeshData> toolPreviewMesh(const TopoDS_Shape& tool);

// Press Pull's routing (SolidCraft's Q) on what's picked or selected: an edge, "fillet"; a face a fillet or chamfer made,
// "edit" (*feature its id, *command its dialog's: "fillet" | "chamfer"); another curved face, "offset_face"; else (a flat face,
// a profile, nothing) "press_pull" (Extrude, titled Press Pull). body: a body's id (no occurrence path), topo its face's or
// edge's index; an empty body: nothing picked.
std::string pressPullRoute(const cc::doc::ModelState& model, const cc::doc::Definition& def, const std::string& body, bool edge,
                           int topo, std::string* feature = nullptr, std::string* command = nullptr);

// The drag rules every dialog's handles share (SolidCraft's): a dragged length goes in round steps that follow the zoom,
// 1, 2 or 5 x 10^n near a fortieth of the view's half height (mm, at the camera's target); Alt or Ctrl held drags it freely
// (no steps, no face stops). An angle handle (a taper's) goes in whole degrees, tenths when free.
double dragStep(double halfHeight);
bool freeDrag(Qt::KeyboardModifiers modifiers);
// A dragged value as it's put in its field: as many decimals as the step needs (free: hundredths), no trailing zeros, the unit.
QString draggedText(double value, double step, const char* unit);

class FeatureCommand : public QObject, public cc::render::ViewInputHandler {
    Q_OBJECT
public:
    // What it needs of the window.
    struct Host {
        std::function<cc::doc::RegenResultPtr()> last;   // the model shown (profiles, meshes)
        // The preview's result, and the feature it previews (its tool is drawn see-through).
        std::function<void(cc::doc::RegenResultPtr, const std::string& feature)> showPreview;
        // A tool's see-through mesh, made ready off the main thread, so showing it needn't: by its shape.
        std::function<void(const void* key, std::shared_ptr<cc::kernel::MeshData>)> prepareTool;
        std::function<void()> endPreview;
        std::function<void(const QString&)> status;
        std::function<bool(const std::string&)> sketchShown;   // a sketch's eye in the browser
        // The sketch being edited when the command started (its profiles are taken), if any.
        std::string fromSketch;
        // The preview's tool moved / stretched at once (no regeneration): an extrude's arrow
        // dragged follows the mouse; the exact preview comes when it pauses.
        std::function<void(const QMatrix4x4&, bool removal)> transformPreview;
        // The origin's planes (1), axes (2), point (4) drawn, whatever their eyes say, while a
        // field takes them (Revolve's axis, a plane's base): there to be clicked. 0: as the eyes say.
        std::function<void(int)> showOrigin;
        // Press Pull: what the first click was on (an edge, a curved or blend face) selected, the dialog closed, and Q's
        // routing run on it (MainWindow::pressPull).
        std::function<void(const cc::render::SelectionItem&)> reroute;
        // A question (a hole preset's name; deleting one): what the user answered (scripts: cc.app.next_answer). False: none.
        std::function<bool(const QString& title, const QString& label, QString& text)> askText;
        std::function<bool(const QString& title, const QString& text)> confirm;
    };
    // editing: the feature's id (its values in the fields; OK edits it), else a new feature.
    FeatureCommand(const FeatureSpec& spec, std::shared_ptr<cc::doc::Document> doc, cc::render::Viewport* viewport,
                   Host host, const std::string& editing = {});
    ~FeatureCommand() override;

    bool mousePress(QMouseEvent* e) override;
    bool mouseMove(QMouseEvent* e) override;
    bool mouseRelease(QMouseEvent* e) override;
    bool keyPress(QKeyEvent* e) override;
    bool keyRelease(QKeyEvent* e) override;
    bool wantsKey(QKeyEvent* e) override;
    bool allowsSelectOther() override { return !m_dragging; }
    QString cursorHint() const override {
        if (m_dragging) return QStringLiteral("grabbing");
        if (m_arrowHover) return QStringLiteral("grab");
        return QStringLiteral("tool:") + QString::fromStdString(m_spec.type).replace('_', '-');
    }
    void cancelPress() override { m_pressed = false; }
    bool eventFilter(QObject* o, QEvent* e) override;
    // Select Other's row chosen: into the active field, as a click on it would put it. False: the field doesn't take it.
    bool pickHit(const cc::render::PickHit& hit);
    bool pickBody(const std::string& object);

    void ok();
    void cancel();
    void modelChanged() { schedulePreview(); }   // a new regeneration of the model
    void previewNow();                           // the pending preview, at once (scripts)
    // For scripts (cc.app.ui_state()["feature_dialog"]): the handles' state (dragging, the face stop it rests on, the
    // stops it has, the drag step), Extrude's automatic choices (the latched operation and its side, the direction
    // chosen by hand or not, a default profile taken), the note under the form.
    cc::doc::Json inspect() const;

signals:
    void finished();   // closed (OK or Cancel): delete it

private:
    struct Pick {
        cc::doc::Json value;                        // as the feature takes it
        std::optional<cc::render::SelectionItem> item;   // shown selected in the view (model picks)
        std::string ref;                            // ... or reference geometry's id
        // (Extrude's Profiles) not one more profile but where it goes up to: a face or vertex off the profiles' plane, a
        // plane parallel to it (SolidCraft's automatic To Object). `value` is then the Object field's.
        bool target = false;
        // Where on it it was clicked (a face's: an offset face's or shell's arrow stands there, on a curved face along its
        // normal there).
        std::optional<QVector3D> at;
    };
    struct Field {
        const FieldSpec* spec = nullptr;
        int select = -1;          // the panel's selection field
        QTableWidget* table = nullptr;
        QWidget* tableRow = nullptr;
        QWidget* tableActions = nullptr;
        QLineEdit* value = nullptr;
        QComboBox* choice = nullptr;
        QAbstractButton* check = nullptr;   // a check box, or a toggle button
        QSpinBox* count = nullptr;
        std::vector<Pick> picks;
        QWidget* list = nullptr;   // the picks, each with an x (multi selections)
        std::string listed;        // what it lists now
        cc::doc::Json stored;     // editing: what the feature had (kept unless picked anew)
        bool repicked = false;
        QComboBox* group = nullptr;
        QWidget* groupRow = nullptr;
        int groupTarget = -1; // -1 automatic connection, -2 start a new chain, otherwise append to this chain.
    };
    std::map<std::string, cc::doc::Json> values() const;
    cc::doc::Json data() const;
    Field* activeSelect();
    void pickAt(QPointF logical, bool add);
public:
    // Features clicked on the timeline: into a Features field, if there's one to take them. True: taken. (selecting: the type switches to Features for them.)
    bool timelinePicked(const std::vector<std::string>& ids, bool switchToFeatures = false);
private:
    std::vector<Pick> curveChain(const Pick& start) const;   // a picked sketch curve and those joined to it end to end
    std::vector<Pick> textLetters(const Pick& letter) const; // a picked letter of a sketch text and the text's other letters
    // What a field of this kind takes under the mouse: the first of the view's pick list it takes (pickFromHit).
    std::optional<Pick> pickFor(PickKind kind, QPointF logical, const FieldSpec* spec = nullptr) const;
    std::optional<Pick> pickFromHit(PickKind kind, const cc::render::PickHit& hit, const FieldSpec* spec = nullptr) const;
    void usePick(Field* f, std::optional<Pick> p);   // a pick into a field: added, toggled, replaced, chained ...
    void groupPick(Field& f, const Pick& p, bool toggle = true);
    std::vector<gp_Pnt> pathEnds(const cc::doc::Json& refs) const;
    void highlightPick(const Pick& p, std::vector<cc::render::SelectionItem>& items, std::vector<std::string>& refs) const;
    mutable QVector3D m_pickPoint;                    // where on it the last pick was (a hole's place on a face)
    std::optional<Pick> fromReference(PickKind kind, const std::string& ref) const;
    void refresh();            // the panel's texts and rows, the highlight
    void schedulePreview();
    void runPreview();
    void takePreselection();
    void loadEditing();
    void setFilter(PickKind kind);
    // Extrude's arrow (Fusion's manipulator): where its distance is measured from and which way;
    // drawn at the end, dragged along that line, with a value box by it.
    bool arrowFrame(QVector3D& base, QVector3D& dir) const;
    std::optional<double> distanceValue() const;
    void updateArrow();
    // The Joint dialog's triads (Fusion's): one on each pick (Component 1's until Component 2 is picked: then they
    // meet there), and a fainter one under the mouse, where a click would put it. In the overlay, over everything.
    void updateJointTriads();
    std::optional<cc::doc::Json> m_triadHover;   // the pick under the mouse, while a joint's place is being picked
    // Fusion's Ctrl held over a face while a joint's place is picked: locked onto that face, all its snap points shown
    // (cc::doc::jointFaceSnaps), the nearest the mouse highlighted ("hot"), a click takes it; Ctrl let go, back to the hover.
    struct SnapLock {
        Pick face;                                   // the face (its pick, shown hovered)
        std::vector<cc::doc::JointSnap> snaps;
        int hot = -1;
    };
    std::optional<SnapLock> m_snapLock;
    QPointF m_lastMouse;
    std::map<std::string, std::string> m_placeModes;   // each place's mode as last seen (turned: its faces / edges take the clicks)
    bool jointPlacePicking();              // a joint's / joint origin's place being picked just now
    bool lockSnaps(QPointF logical);             // onto the face under the mouse: false if none
    void hotSnap(QPointF logical);
    // The origin a side of the dialog comes to ("_b", "_a", "_at", "_origin": its pick, snap, mode, faces / edges), with
    // `snapPick` in place of the pick when given (a hovered one). Null while it isn't complete.
    cc::doc::Json sideOrigin(const std::string& key, const cc::doc::Json* snapPick = nullptr) const;
    double lineParam(QPointF logical, int side = 1) const;
    int arrowAt(QPointF logical) const;   // 1, 2 or 0
    bool onArrow(QPointF logical) const { return arrowAt(logical) != 0; }
    std::optional<double> distance2Value() const;   // the second arrow's value (FeatureSpec::arrow2)
    // The second arrow's line: Extrude's Two Sides (the other way), a rectangular pattern's Direction 2, a two-distance
    // chamfer's other face. False: none shown.
    bool arrow2Frame(QVector3D& base, QVector3D& dir) const;
    // A rectangular pattern's arrows: from the objects' centre along a direction (key "direction" | "direction2", its flip).
    bool patternFrame(const char* key, QVector3D& base, QVector3D& dir) const;
    // A two-distance chamfer's arrows: from the first edge's middle along the face distance 1 is on (side 1) or the other.
    bool chamferFaceFrame(int side, QVector3D& base, QVector3D& dir) const;
    // Revolve's arc (SolidCraft's): round the axis through the profile's centre, its handle at the angle's end (Symmetric: at
    // both ends, Two Sides: the second at -Angle 2). The arc's radius in the model (mm) and where its zero is.
    bool revolveArc(QVector3D& centre, QVector3D& axis, QVector3D& zero, double& radius) const;
    void updateRevolveArc();
    // The value the arrow being dragged sets: side 2's arrow2 (but a symmetric revolve's second handle sets the one angle).
    std::string dragKey() const;
    // Revolve: no angle yet (Full): the arc a whole turn; dragged, Angle.
    bool revolveFull() const;
    std::optional<double> toolReach(const QVector3D& base, const QVector3D& dir) const;   // the previewed tool's
    void updateLists();                   // the selections' pick lists
    // A profile pick's plane: a point on it (the region's sample / the face's centre) and its
    // normal (the sketch's / the face's outward).
    struct PickPlane {
        double p[3];
        double n[3];
    };
    std::optional<PickPlane> planeOf(const cc::doc::Json& pick) const;
    // The exact preview off the main thread while the arrow is dragged: one at a time, the
    // latest asked for next; each shown as it comes (the cut follows the mouse).
    void requestAsyncPreview();
    void previewArrived(const cc::doc::RegenResultPtr& r, const std::string& key, double dist);
    void waitForPreview();
    void showProblem(const QString& problem, const QString& warning = {});   // why it can't be built as it stands: in the dialog
    QLabel* m_problem = nullptr;
    // (compact dialogs) The note under the form: what the waiting field is for, after a click it doesn't take; plain
    // guidance ("pick a profile ...") while nothing is picked yet. "command:note".
    QLabel* m_note = nullptr;
    bool m_awaiting = true;   // a field waits for a pick (chosen, or the first): a click it doesn't take leaves the note
    void showNote(const QString& text);
    QString fieldTip(const FieldSpec& f) const;
    // A refusal in plain words: "'to': the object isn't in the extrude's way" as "Object: the object isn't in its way", the
    // kernel's "failed in the kernel" with what to change.
    QString plainProblem(const QString& problem) const;
    // The operation its preview's tool does: the "op" (a hole always cuts), or "" (no tool of its own).
    std::string toolOp(const cc::doc::Json& d) const;
    // Revolve (and the primitives), SolidCraft's: a tool that lies inside a body cuts it, unless the operation was chosen by
    // hand (from the preview: most of the tool's sample points inside one body shown).
    void autoCutFromPreview(const cc::doc::RegenResultPtr& r);
    // Press Pull: a first click on an edge, a curved face or a blend face goes where Q sends it (true: sent).
    bool pressPullReroute(QPointF logical);
    // Thread (SolidCraft's automatic size): a round face picked sets Size to what fits it (a shaft its major diameter, a hole
    // its nominal size or the size it's the tap drill of), unless Size was chosen by hand.
    void threadSizeFromPick(const Pick& p);
    bool m_sizeTouched = false;
    QString m_previewProblem;
    QString m_previewWarning;   // amber: it builds, but (said again on OK, in the status line)
    bool m_checkingForOk = false;
    bool m_okRunning = false;
    bool m_kindTouched = false;   // (Mate) its type chosen by hand: no more suggesting
    bool m_alignTouched = false;  // (Mate) its alignment chosen by hand
    bool m_suggesting = false;
    void suggestMate();
    // (Mate) SolidWorks' PropertyManager kept open: the mates added so far, each the data it builds, listed with an x
    // ("command:remove_mate_<i>"); OK makes one feature of them and the one being set up (the rest in its "more").
    struct MateRow {
        cc::doc::Json data;
        QString label;
    };
    std::vector<MateRow> m_mates;
    std::string m_matesListed;
    QWidget* m_mateList = nullptr;
    QLabel* m_mateDof = nullptr;     // how free the moving part still is, from the preview
    QPushButton* m_flip = nullptr;
    // F: the first flip shown (the Mate's alignment, else a "flip..." check) the other way, previewed and said. apply false:
    // only whether there's one. flipTarget: that one, or null; its tooltip says F (updateFlipTip, as the rows come and go).
    bool flipKey(bool apply);
    bool dialogKey(int key, bool apply);   // Extrude's keys (FeatureDialog.cpp)
    // A joint's / joint origin's X / Y / Z: the Normal Axis of the place being picked (the active field's side; none active:
    // the last side picked). Also with Ctrl held while it's locked on a face's snap points (before the click).
    bool normalKey(int key, bool apply);
    std::string normalKeyNow();            // that side's Normal Axis field ("" if the dialog has none)
    cc::doc::Json m_triadsShown = cc::doc::Json::array();   // the triads drawn just now (inspect's "triads")
    QAbstractButton* flipTarget() const;
    void updateFlipTip();
    // The pair set up, added to the mates (false: it isn't whole, or it would over-constrain: said; drop: its picks cleared then too).
    bool addMate(bool drop = false);
    void takeBackMate(size_t i);   // a listed mate back into the fields, to change it
    void updateMates();
    void updateMateDof();
    QString mateLabel(const cc::doc::Json& d) const;
    bool currentMateComplete(const std::map<std::string, cc::doc::Json>& v) const;
    std::string pickGeometry(const cc::doc::Json& pick) const;   // plane | cylinder | sphere | line | circle | point | other   // ok() is under way (it waits on events): a second one (Enter in a field reaching the
    bool m_committed = false;   // panel too, a double click) does nothing; once committed, nothing more is
    bool m_okWaiting = false;   // OK pressed while its check (the preview) was still running: it commits when that's done
    void commit();              // OK's second half: the check's answer, then the feature added (or changed)
public:
    bool okWaiting() const { return m_okWaiting; }
private:

    std::string m_refusedData;
    void asyncPreviewDone(cc::doc::RegenResultPtr r, double dist, std::string key, std::string error, const void* toolKey, std::shared_ptr<cc::kernel::MeshData> toolMesh);
    bool readyToPreview(const std::map<std::string, cc::doc::Json>& v) const;
    std::string featureOf(const cc::doc::RegenResultPtr& r) const;   // the one it previews
    bool m_asyncBusy = false, m_asyncPending = false;
    QString pickName(const Pick& p) const;
    // Fusion: an extrude going into a body cuts, one going out of it joins (until the operation
    // is chosen by hand).
    void autoOperation();
    // Worked out on a worker (the bodies can be big, and the drag mustn't wait for them): one at a time, the
    // latest asked for next.
    struct OperationProbe {
        std::string key;
        std::shared_ptr<const cc::doc::ModelState> before;
        TopoDS_Shape faces;
        double dx = 0, dy = 0, dz = 0, t0 = 0, t1 = 0, startOffset = 0;
        std::string context;   // the latch's, when it was asked
        int side = 0;
    };
    void startProbe(OperationProbe probe);
    void probeDone(const OperationProbe& probe, const std::string& want);
    // SolidCraft's Smart Extrude. The operation is latched per side: the first answer for the side the extrude goes to
    // stands however far it's dragged (a cut through the far side stays a cut, a join reaching another body stays a join);
    // through zero to the other side, it's decided afresh there. New picks, a new start, another direction or the bodies
    // shown decide afresh too (the context). A zero distance changes nothing.
    int extrudeSide() const;           // +1 along the profiles' normal, -1 against it, 0 none (symmetric / two: +1)
    std::string latchContext();
    std::string m_latchCtx;
    int m_latchSide = 0;               // the side m_latchOp was decided for (0: none yet)
    std::string m_latchOp;
    // The way it goes, from the side the first profile was picked from (a sketch profile looked at from behind extrudes
    // towards the eye; a body's face goes out), until it's set by hand (Flip, Direction).
    void smartAfterPicks();
    std::string m_firstPick;           // the first profile the direction was set for
    bool m_dirTouched = false;
    // No preselection: a lone profile of the last sketch that nothing builds from yet, taken (provisionally: a first click on
    // it keeps it, on another of its sketch's adds to it, on anything else starts again).
    std::string lastUnusedSketch() const;
    bool m_defaultTaken = false;
    // SolidCraft's automatic To Object: with profiles picked, a pick off their plane (a face, a vertex, a parallel plane) is
    // where it goes up to; the extent turns to Up To Object, the distance and the way to its height. Off while the Profiles
    // field has been clicked into (until another field is), or a thin feature.
    bool autoTargetOn() const;
    std::optional<PickPlane> profilePlane() const;   // the first profile's plane (picked, or as an edited feature has it)
    void takeTarget(const Pick& p);
    bool m_profilesChosen = false;
    // Even-depth profiles of a sketch (an extrude's meaning of its regions: a circle in a rectangle stays a hole).
    std::vector<Pick> sketchProfiles(const std::string& sketch) const;
    void applyOperation(const std::string& want);
    void waitForProbe();
    bool m_probeBusy = false;
    std::optional<OperationProbe> m_probeNext;
    Field* field(const std::string& key);

    const FeatureSpec& m_spec;
    std::shared_ptr<cc::doc::Document> m_doc;
    cc::render::Viewport* m_viewport;
    Host m_host;
    std::string m_editing;
    CommandPanel* m_panel = nullptr;
    std::vector<Field> m_fields;
    QTimer* m_previewTimer = nullptr;
    cc::render::SelectionFilter m_filterBefore;
    QPointF m_pressAt;
    bool m_pressed = false;
    bool m_previewing = false;
    cc::doc::RegenResultPtr m_lastPreview;
    std::string m_previewKey;
    cc::doc::DefinitionPtr m_previewDef;
    std::string m_previewFeature;
    QLineEdit* m_valueBox = nullptr;
    // From the active component's coordinates, where features are built, to where it's shown.
    void toPlaced(QVector3D* point, QVector3D* direction, QVector3D* direction2 = nullptr) const;
    QPointF m_arrowFrom, m_arrowTo;   // the arrow on screen (logical px)
    QPointF m_arrow2From, m_arrow2To; // side 2's (Two Sides)
    bool m_arrowShown = false, m_arrow2Shown = false, m_dragging = false;
    bool m_dragReach = false;
    std::optional<double> m_lastArrowDist;   // the last value the arrow could show (kept while one is mistyped)   // an Up To arrow held, not yet moved (a distance once it is)
    int m_arrowHover = 0;             // the arrow under the mouse: 1, 2 or none
    int m_dragSide = 1;
    QLineEdit* m_valueBox2 = nullptr; // side 2's distance
    double m_dragGrab = 0;
    // Extrude's arrow stops at faces (SolidCraft's): while it's dragged, a flat face parallel to the profiles, over their
    // footprint (seen along the arrow), takes the distance exactly once the tip comes within 8 px of its plane, and is
    // outlined. Worked out when a drag starts, for its side.
    struct FaceStop {
        double distance = 0;   // along the side's direction, from the arrow's base
        std::vector<std::pair<QVector3D, QVector3D>> outline;
    };
    std::vector<FaceStop> faceStops(const QVector3D& base, const QVector3D& dir) const;
    std::vector<FaceStop> m_stops;
    int m_stopAt = -1;            // the stop the drag rests on, or -1
    QString m_dragStartText;      // the dragged field's value before the drag (Esc puts it back)
    // The taper handle (drag side 3): where it's drawn from (placed coordinates), its line and lean, where it is on screen.
    QVector3D m_taperFoot, m_taperSpan, m_taperLean;
    QPointF m_taperAt;
    bool m_taperShown = false;
    double taperAngle(QPointF logical) const;   // degrees, where the mouse puts the handle
    // How far the taper handle may go (degrees, least and most) for these profiles extruded `height` (SolidCraft's): in, until
    // the sides would meet across the profile (its inradius); out, until they'd close its smallest hole. A typed angle isn't
    // limited. The radii are worked out once for a set of profiles.
    std::pair<double, double> taperLimits(double height) const;
    mutable std::string m_radiiKey;
    mutable std::pair<double, double> m_radii{0, 0};
    bool abortDrag();             // Esc in a drag: the value as it was, the drag over (false: no drag)
    double halfViewHeight() const;   // mm, at the camera's target (what the drag steps follow)
    double m_previewDist = 0;     // the extrude distance (one side) the shown preview was built with
    // Diagnostics for the shared GPU tool mesh. Hidden/visible preview surfaces and edges
    // now follow its transform together; no duplicate OCCT meshing or CPU overlay geometry.
    size_t m_toolEdgeCount = 0;
    bool m_previewStretchable = false;
    void stretchPreview();        // the shown preview's tool stretched to the distance now
    // The picked profiles' faces (a compound, unmoved by a start offset), for the auto
    // operation's test: their prism along the extrude, against the bodies.
    TopoDS_Shape profileFaces();
    // The picks' faces (the secondary profiles' too, or not), and the key they're cached by (the picks and the model).
    TopoDS_Shape picksFaces(bool secondary, std::string* key, bool keyOnly = false) const;
    // The primary profiles' centre of area, all together: where Extrude's arrow stands (SolidCraft's).
    std::optional<gp_Pnt> profilesCentroid() const;
    mutable std::string m_centroidKey;
    mutable std::optional<gp_Pnt> m_centroid;
    std::string m_probeKey;
    TopoDS_Shape m_probes;
    std::string m_autoKey, m_autoWant;   // the last test (same profiles, span and model: same answer)
    bool m_opTouched = false;
    // Mirror's operation left to itself (not chosen by hand): sent "auto" (the core joins when the copy touches the body),
    // the choice shown following what the preview took (autoMirrorFromPreview). Editing one stored "auto": kept so.
    bool m_mirrorAuto = false;
    void autoMirrorFromPreview(const cc::doc::RegenResultPtr& r);
    bool m_typing = false;        // keys typed in the view go on into the value box
    // A length field's value: a number, or an expression in the design's parameters (mm). None: not one (yet).
    std::optional<double> lengthOf(const QString& text) const;
    QString withUnit(const QString& text, const char* unit) const;

    // ---- Hole: reference edges (SolidCraft's). On a flat face, one place held at distances from up to two straight edges
    // (Reference 1 / 2, each with its Distance row); in the view a dimension line from each edge to the hole with its own
    // value box ("command:ref_box_1" / "_2", 10 px past the edge, away from the hole).
    struct HoleRefs {
        bool ok = false;        // a flat face and a place on it
        int places = 0;         // how many places are picked
        gp_Pnt at, place;       // the first place as picked; where the hole goes (held at the distances)
        gp_Pnt origin;
        gp_Dir normal;          // the face's plane
        struct Ref {
            bool has = false;   // an edge picked (a straight one)
            gp_Pnt p;           // a point of its line, and its direction
            gp_Dir d;
            std::optional<double> distance;
        };
        Ref refs[2];
    };
    HoleRefs holeRefs() const;
    // Reference k's distance from where the hole is now, into its field: shown rounded, sent exact unless edited.
    // fromPick: from the place as picked (it was moved), not as the other reference holds it.
    void measureHoleRef(int k, bool fromPick = false);
    void holeAfterPick(const Field* f);   // an edge picked: measured (the next click goes to Reference 2); a new place: again
    void addHoleRefs(cc::render::Overlay& o);
    QLineEdit* m_refBox[2] = {nullptr, nullptr};
    int m_refArmed = -1;          // right after reference k's pick: typing goes into its box (till the next click)
    bool m_refTyped = false;
    std::string m_holePlaceKey;   // the place the distances were measured from
    bool m_pickAdds = false;      // the click being taken held Shift or Ctrl (a hole's place: one more, not instead)

    // ---- Hole: personal presets (SolidCraft's), in the user's settings ("hole/presets"), never in the design: the type,
    // tapping, extents, drill point and sizes; never places, faces, sketches or the placement.
    void setupPresets();
    cc::doc::Json presetForm() const;   // the form as a preset holds it
    void applyPreset(const cc::doc::Json& form);
    void updatePresets();               // names ("* " before a modified one), Save enabled only when the form differs
    void savePreset(bool asNew);
    void renamePreset();
    void deletePreset();
    class QComboBox* m_preset = nullptr;
    QPushButton* m_presetSave = nullptr;
    QPushButton* m_presetNew = nullptr;
    QPushButton* m_presetRename = nullptr;
    QPushButton* m_presetDelete = nullptr;
    bool m_presetFilling = false;

    // ---- Fillet: Variable Radius (SolidCraft's). Mid radii [position 0..1][radius][x] under End Radius (up to 20; Add Mid
    // Radius: the first at 0.5, the next at (largest + 1) / 2, at most 0.99); in the view, on the first edge, a handle per mid
    // point that slides along it and a radius arrow per point (the start's and end's: the main arrow and arrow2).
    struct MidRow {
        QWidget* row = nullptr;
        QLineEdit* at = nullptr;
        QLineEdit* radius = nullptr;
    };
    std::vector<MidRow> m_mids;   // all 20 made; the first m_midCount shown
    int m_midCount = 0;
    QPushButton* m_addMid = nullptr;
    void addMidRadius();
    void removeMidRadius(int i);
    void updateMidRows();
    bool variableFillet() const;
    // Spline (SolidCraft's): Swap Ends, Control Radius 1..3 ("_c1".."_c3", the feature's "radii") and End Radius; a cubic of
    // two spans on [Radius, controls, End Radius]. Its handles in the view: one per control at its Greville place on the
    // first edge (1/6, 1/2, 5/6; swapped: from the far end), a radius arrow each as a mid point's (they don't slide), the
    // radius curve along the edge and the dashed control polygon.
    bool splineFillet() const;
    bool taperedFillet() const { return variableFillet() || splineFillet(); }   // (the start's and end's arrows)
    int handleCount() const;                         // mid points, or the spline's controls
    std::optional<double> handleAt(int i) const;     // where handle i is along the first edge (0..1)
    QLineEdit* handleRadius(int i) const;            // its radius's box
    std::optional<double> splineRadiusAt(double t) const;   // the spline's radius at t of the edge (swap ends applied)
    void seedSplineControls();                       // a new spline: its controls on the line from Radius to End Radius
    bool m_splineSeeded = false;
    // The first edge at fraction t of its parameter: the point, and the way out of the corner (the radius arrow's).
    bool filletFrameAt(double t, QVector3D& base, QVector3D& dir) const;
    std::optional<double> midAt(int i) const;
    void addFilletMids(cc::render::Overlay& o);
    struct MidHandle {
        QPointF slide;             // the dot on the edge
        QPointF arrowFrom, arrowTo;
        bool shown = false;
    };
    std::vector<MidHandle> m_midHandles;
    int midHandleAt(QPointF p, bool* slide) const;   // the mid point whose handle is there, or -1
    int m_midDrag = -1;           // dragging: the mid point
    bool m_midDragSlide = false;  // its slide handle (else its radius arrow)
    double midLineParam(QPointF logical, int i) const;   // along mid point i's radius arrow
    double edgeParamAt(QPointF logical) const;           // the first edge's fraction nearest the mouse (on screen)
    // The value box armed (its value shown selected: the next key replaces it), as a dimension's.
    void armValueBox();
    // Other tools' arrows: where their value is measured from and which way, from their picks.
    bool toolFrame(QVector3D& base, QVector3D& dir) const;
    void selectSimilar();   // the edges like the picked ones (same shape, length, corner)
    // Editing: what the feature had, in a field still showing it, made its picks (each face / edge / vertex where it lands
    // on the model now, shown selected), so a pick adds to them, or takes one out, instead of starting again.
    void adoptStored(Field& f);
    // An angle's dial: its centre, the axis it turns about and the direction of zero (unit,
    // across the axis), from the tool's picks.
    bool dialFrame(QVector3D& centre, QVector3D& axis, QVector3D& zero) const;
    // The model the feature is built on: editing, the state before it.
    std::shared_ptr<const cc::doc::ModelState> baseState() const;
    bool nextSelection(bool back);
    bool m_profilesPreselected = false;
    bool m_loading = false;   // an edited feature's values being filled in   // what was selected went into the profiles   // Tab: the next shown selection field (false: only one)
    double dialAngle(QPointF logical) const;   // degrees, where the mouse's ray meets its plane
    void updateDial();
    double m_dialPrev = 0;   // the last angle dragged to (unwrapped)
    // Hover: a pick's row (it alone shown), Select Similar (the edges it'd add, previewed).
    void showOnly(const Pick& p);
    QPushButton* m_similarButton = nullptr;
    std::vector<Pick> m_similarSaved;
    bool m_similarHover = false;
    std::string m_arrowKey;
};

} // namespace cc::ui
