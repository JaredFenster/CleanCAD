#pragma once

// Sketch mode: draws the active sketch over the model and edits it with the mouse, as Fusion's
// sketch environment does. Every completed action is one sketch.edit op (one undo step); while
// dragging, the sketch is solved here on each mouse move and committed on release.
//
// Colours follow Fusion: blue = can still move, black = fully constrained; construction curves
// dashed. Constraints that don't hold are red (with what they're on); redundant ones, which hold
// but add nothing, are dimmed. A constraint refused for a conflict shows what it conflicts with red.
//
// Every drawing click goes through one snap pipeline (snapAt), SolidCraft's, in its order: an
// existing point; then (Alt held: none of the rest) a crossing ("X"), a line's midpoint
// ("Mid"), the line tool's tangent ("T") and line through a centre ("Ctr"), on a curve ("On"), level
// or plumb with the last point ("H" / "V"), the line tool's parallel ("//"), perpendicular ("⊥") and
// extension ("Ext"); in line with another point; the grid. Shift: midpoints only. The click makes
// the constraint each stands for (sent "infer": the sketch leaves out the ones it already has or
// can't take). Shown as Fusion shows it: a small marker on what it lands on, inference lines
// dotted, and by the cursor the glyphs of the constraints the click makes (the marks the sketch
// draws for them). Tracking guides, dotted, run level and plumb from the last two centres /
// midpoints (and, while a point is wanted, points) the cursor went by.

#include "cc/doc/Document.h"
#include "cc/doc/Model.h"
#include "cc/render/Overlay.h"
#include "cc/render/Scene.h"
#include "cc/sketch/Sketch.h"

#include <QElapsedTimer>
#include <QKeySequence>
#include <QObject>
#include <QPointF>
#include <QVector3D>

#include <gp_Ax3.hxx>

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QMenu;
class QLineEdit;
class QSpinBox;
class QTimer;

namespace cc::render {
class Viewport;
}

namespace cc::ui {

class CommandPanel;

class SketchEditor : public QObject, public cc::render::ViewInputHandler {
    Q_OBJECT
public:
    enum class Tool {
        Select, Line, Rectangle, CenterRectangle, Circle, Arc3, Point, Dimension,
        // Tools that make or reshape several things (sketch.edit "make").
        Slot, Polygon, TangentArc, Fillet, Trim, Mirror, Offset,
        Ellipse, Spline, FitSpline, Conic, Extend, CircularPattern, RectangularPattern, Project,
        Break, Move, Copy, Rotate, Scale, Text,
        Rect3, Circle2, Circle3, ArcCenter, TangentCircle, Chamfer, Intersect,
        MidpointLine,   // from its midpoint out to an end, the other end mirrored
        CircumPolygon, EdgePolygon, TangentCircle2,
        SlotOverall, SlotCenter, SlotArc3, SlotArcCenter,   // Fusion's other slots
        PathLength,
        // Constraint tools: applied to the selection if it fits, else pick entities one by one.
        Coincident, HorizontalVertical, Parallel, Perpendicular, Tangent, Equal, Concentric,
        Midpoint, Collinear, Symmetric, Fix, Curvature, Pierce, EqualLength,
    };

    SketchEditor(std::shared_ptr<cc::doc::Document> doc, std::string featureId, cc::render::Viewport* viewport,
                 QObject* parent = nullptr);
    ~SketchEditor() override;

    const std::string& featureId() const { return m_featureId; }
    // The curve or point of this sketch under a view point, as a reference's id ("sketch:<id>/curve:<c>",
    // "sketch:<id>/point:<p>"; empty: none), for what picks over it (Measure).
    std::string referenceAt(QPointF logical) const;
    void setResult(cc::doc::RegenResultPtr result);   // every regeneration while editing
    void setTool(Tool tool);
    Tool tool() const { return m_tool; }
    // Project another sketch from its browser row or one of its visible curves/points.
    bool projectSketch(const std::string& sketch, const std::string& item = {}, bool point = false);
    // Construction: the selected curves toggle; with a drawing tool, what it draws next (before
    // or while placing) does, until toggled back (Fusion's X).
    void toggleConstruction();
    bool constructionMode() const { return m_constructionMode; }
    // The key that toggles it (so the value boxes while drawing leave it to the shortcut).
    void setConstructionKey(const QKeySequence& k) { m_constructionKey = k; }
    // Midline (Fusion's centerline, M): the selected lines toggle; with the line tool, the lines
    // it draws next are midlines. A distance from a midline with its value put across it is
    // doubled (a diameter), for revolved profiles.
    void toggleCenterline();
    void setCenterlineKey(const QKeySequence& k) { m_centerlineKey = k; }
    // Every sketch command's key: pressed with an empty value box they switch tools (Fusion),
    // they don't start a value.
    void setCommandKeys(QList<QKeySequence> keys) { m_commandKeys = std::move(keys); }
    // Runs the sketch command on a key, if there is one (true): for a key that reached the sketch
    // without its shortcut firing.
    void setCommandRunner(std::function<bool(const QKeySequence&)> f) { m_runCommand = std::move(f); }
    void deleteSelection();
    void lookAt();                                   // the view normal to the sketch, fitted
    // The sketch palette's Show options.
    struct Display {
        bool points = true, dimensions = true, constraints = true, projected = true, profiles = true;
        bool grid = true;
        bool snap = true;   // points snap to the grid's minor lines (with the grid shown)
    };
    void setDisplay(const Display& d);
    const Display& display() const { return m_display; }

    // ViewInputHandler
    bool mousePress(QMouseEvent* e) override;
    void cancelPress() override { m_pressed = false; }
    bool canBoxSelect() override;
    void selectBox(const cc::render::SelectionBox& box) override;
    bool mouseMove(QMouseEvent* e) override;
    QString cursorHint() const override { return m_tool == Tool::Select && !m_paste ? QString() : QStringLiteral("sketch"); }
    bool mouseRelease(QMouseEvent* e) override;
    bool mouseDoubleClick(QMouseEvent* e) override;
    bool keyPress(QKeyEvent* e) override;
    bool keyRelease(QKeyEvent* e) override;
    void cursorMoved(QPointF pos) override;
    // The line tool: holding this makes the next segment a tangent arc off the chain's end (Ctrl
    // by default; Preferences > Keyboard Shortcuts). NoModifier: off. Alt turns snapping off
    // (Ctrl does when Alt is the arc's).
    void setArcModifier(Qt::KeyboardModifier m) { m_arcModifier = m; }
    bool typingValue() const { return typing(); }
    bool wantsKey(QKeyEvent* e) override;
    // Leaving sketch mode with a dialog open: a text placed and typed is added (as OK would), whatever else is open
    // closes (its pane goes with the editor).
    void finishing();
    // The Line tool drawing infinite lines (SolidWorks'): a line through two clicks, construction, drawn on past them; one
    // a time. Choosing a tool turns it off.
    void setInfiniteLine(bool on);
    // Fusion's selection readout in sketch mode ("measure:quick"): what one or two selected points / curves measure, with
    // the Select tool and no dialog open (empty: nothing to say). quickMeasureChanged when it reads otherwise.
    QString quickMeasure() const;

signals:
    void status(const QString& message);     // for the status bar
    void quickMeasureChanged(const QString& text);
    void finished();                         // the user left sketch mode (Finish Sketch)
    // Esc twice with nothing to back out of, on a sketch with nothing in it: finished, and the
    // empty sketch deleted (SolidCraft's).
    void blankFinished();

private:
    enum class Kind { None, Point, Curve, Dimension, Text, Constraint };
    struct Hit {
        Kind kind = Kind::None;
        std::string id;
        double u = 0, v = 0;   // the point on it nearest the cursor (sketch coordinates)
    };
    struct Snap {
        double u = 0, v = 0;
        std::string point;     // an existing point to join, or empty
        std::string curve;     // a curve to put a new point on, or empty
        std::string mid;       // a line whose midpoint it is (a new point gets a midpoint constraint)
        std::string curve2;    // where `curve` crosses this one: on both
        bool grid = false;     // snapped to a grid intersection
        // Fusion's alignment inference: in line with these points (straight across / up), shown
        // dotted from them; no constraint.
        std::string alignX, alignY;
        // A line being drawn: perpendicular / parallel / tangent to inferRef, or through the centre
        // of the circle inferRef ("center"): made on the click.
        std::string infer, inferRef;
        std::string quadrantCenter;
        bool quadrantVertical = false;
        // Implicit references to the sketch support face, only materialised on commit.
        nlohmann::ordered_json support;
        std::string supportSuffix;
        QString label;          // what it snapped to, shown at the cursor: "X", "Mid", "On", "T", ...
        bool guide = false;     // the inference's dashed guide, from (g0) to (g1), sketch coordinates
        double g0u = 0, g0v = 0, g1u = 0, g1v = 0;
    };
    // Alt held: no snapping but to existing points (SolidCraft's suppress modifier; Ctrl is the
    // line tool's tangent arc, unless that's been put on Alt: then Ctrl suppresses).
    Qt::KeyboardModifier suppressModifier() const
    {
        return m_arcModifier == Qt::AltModifier ? Qt::ControlModifier : Qt::AltModifier;
    }
    bool snapSuppressed() const { return (m_mods & suppressModifier()) != 0; }
    bool midOnlyHeld() const { return (m_mods & Qt::ShiftModifier) && m_arcModifier != Qt::ShiftModifier; }
    Qt::KeyboardModifier m_arcModifier = Qt::ControlModifier;
    bool arcHeld() const { return m_arcModifier != Qt::NoModifier && (m_mods & m_arcModifier); }
    Qt::KeyboardModifiers m_mods;   // as the last mouse or key event had them
    void modifiersChanged(Qt::KeyboardModifiers mods);
    // Tracking: the two references the cursor went by last ("c:<curve>": a centre or midpoint,
    // "p:<point>"), newest first; guides run level and plumb from them to the cursor.
    std::vector<std::string> m_track;
    bool trackPosition(const std::string& ref, double& u, double& v) const;
    void updateTracking(QPointF logical);
    // The constraints and dimensions shown red: what doesn't hold, and what the last refused
    // edit conflicted with (until the next edit, tool or Esc).
    std::set<std::string> m_failed, m_redundant, m_conflicts;
    std::map<std::string, std::vector<std::string>> m_impliedBy;
    QString describeConstraint(const std::string& id) const;   // for the status line, hovering a mark
    QString m_labelShown;      // what the snap shown now is (its label, for scripts: "Mid", "On", "X", ...)
    std::vector<std::string> m_glyphsShown;   // the constraint glyphs drawn by the cursor now
    std::string m_lineGlyph;   // "H" / "V": the glyph by a line being drawn level / plumb
    int m_guidesShown = 0;     // tracking guides drawn now
    double gridStep() const;
    std::array<double, 2> gridOrigin() const;   // the model origin, where the grid lines up   // the grid's minor spacing in view now (sketch units), 0 if none
    bool placesPoints() const; // the tool clicks points (the cursor shows where they land)
    bool drawsCurves() const;  // ... and they make curves (construction / midline apply)

    // Coordinates
    bool toSketch(QPointF logical, double& u, double& v) const;
    QVector3D toWorld(double u, double v) const;
    double pixelSize(QPointF logical) const;         // sketch units per logical pixel there
    Hit hitTest(QPointF logical, const std::set<std::string>& ignore = {}) const;
    Hit hitGeometry(QPointF logical, const std::set<std::string>& ignore = {}) const;   // no constraint marks
    Snap rawSnapAt(QPointF logical, const std::set<std::string>& ignore) const;
    Snap snapAt(QPointF logical, const std::set<std::string>& ignore = {}) const;

    // Drawing
    void rebuildOverlay();
    const cc::sketch::Sketch* shown() const;         // the drag preview, or the solved sketch
    QString dimensionText(const cc::sketch::Dimension& d) const;
    QString num(double mm) const;
    QString withUnit(const QString& text, const char* unit) const;
    void dimensionAnchor(const cc::sketch::Sketch& s, const cc::sketch::Dimension& d, double& u, double& v) const;
    // What a dimension's value is placed in (its "off": along and across this frame), so it
    // keeps its place by the geometry as that moves and turns: the mean of the points it
    // measures (curves: their ends or centre), along what it measures.
    struct DimFrame {
        double u = 0, v = 0, ax = 1, ay = 0;
        nlohmann::ordered_json offset(double pu, double pv) const;   // [along, across]
        void place(const nlohmann::ordered_json& off, double& pu, double& pv) const;
    };
    bool dimensionFrame(const cc::sketch::Sketch& s, const cc::sketch::Dimension& d, DimFrame& f) const;

    // Edits
    bool apply(const nlohmann::ordered_json& args, const QString& label, nlohmann::ordered_json* result = nullptr);
    void constrainSnap(const Snap& s, const std::string& id, cc::doc::Json& add, int& tmp, cc::doc::Json& constraints);
    std::string pointRef(const Snap& s, nlohmann::ordered_json& add, int& tmp, nlohmann::ordered_json& constraints);
    // A centre (circle, arc, ellipse, a centred rectangle, a lone point): on an existing point it
    // is a new point held there by a coincident constraint, so it shows and can be deleted.
    std::string centerRef(const Snap& s, nlohmann::ordered_json& add, int& tmp, nlohmann::ordered_json& constraints);
    void finishClick(QPointF logical);
    // `dims`: dimensions typed while drawing (sketch.edit "add" form, refs to the new curves).
    void commitLine(const Snap& a, const Snap& b, const cc::doc::Json& dims = cc::doc::Json::array());
    void commitMidpointLine(const Snap& mid, const Snap& end, const cc::doc::Json& dims);
    void commitRectangle(const Snap& a, const Snap& b, bool centered, const cc::doc::Json& dims = cc::doc::Json::array());
    void commitCircle(const Snap& c, const Snap& rim, const cc::doc::Json& dims = cc::doc::Json::array());
    // Fusion's value boxes while drawing a line (length, angle), rectangle (width, height) or
    // circle (diameter): typed values set the shape (the cursor gives the rest), Tab moves
    // between them, Enter (or a click) places it, and each typed value becomes a dimension.
    bool typing() const;
    bool anyTyped() const { return !m_typed[0].isEmpty() || !m_typed[1].isEmpty(); }
    int typedFields() const;   // the value boxes the tool shows now (1 or 2)
    // Typed values of a tool's earlier clicks (a slot's length, an arc's radius): its dimensions
    // ("key": the make tool's field, or refs to "$c"), made with the rest at its last click.
    cc::doc::Json m_phaseDims = cc::doc::Json::array();
    cc::doc::Json phaseValue(const cc::doc::Json& dims, const char* key) const;
    int m_polygonSides = 6;       // the last typed (Fusion keeps it)
    static bool isSlotTool(Tool t)
    {
        return t == Tool::Slot || t == Tool::SlotOverall || t == Tool::SlotCenter || t == Tool::SlotArc3 || t == Tool::SlotArcCenter;
    }
    // A slot variant's middle (a line: centres a, b; an arc: centre, radius, start, sweep) from its
    // clicks so far and the cursor (false: not enough yet); width: from a last click.
    struct SlotPath {
        bool arc = false;
        double ax = 0, ay = 0, bx = 0, by = 0;            // a line's two end centres
        double cx = 0, cy = 0, r = 0, a0 = 0, sweep = 0;  // an arc's
        double width = 0;
        std::string contact;  // the side or end cap touched by the width pick
        bool roundCenter(double& x, double& y) const;
    };
    void commitSlot(const std::vector<Snap>& clicks, const Snap& width, const cc::doc::Json& dims);
    bool slotPath(const std::vector<Snap>& clicks, const Snap& cur, SlotPath& out) const;
    std::string m_chainStart;     // the line chain's first point: closing on it ends the chain
    void finishSpline(bool closed);
    double m_arcSweep = 0, m_arcLastAng = 0;   // a centre-point arc's sweep, as the cursor goes
    bool takesTypedChar(const QString& text) const;
    void clearTyped();
    Snap typedEnd(const Snap& cur) const;
    cc::doc::Json typedDimensions();   // makes the parameters named in them ("h = 4")
    // A value as typed into a box, ready for a dimension: "name = expression" makes (or sets) the
    // user parameter `name` and gives "name"; a plain number gets `unit`; else as typed.
    QString valueText(const QString& text, const char* unit, cc::doc::UnitKind kind);
    // The parameter a dimension drives ("d24"), for clicking it into a value box; "" if driven.
    QString parameterOf(const std::string& dimensionId) const;
    bool eventFilter(QObject* watched, QEvent* event) override;
    QString m_typed[2];
    int m_typedField = 0;
    // The dimension tool: what a click now would make (the preview follows the cursor).
    bool buildDimension(double u, double v, cc::doc::Json& dim, cc::sketch::Dimension& probe) const;
    std::optional<cc::sketch::Dimension> m_pendingDim;   // placed, its value being typed
    double m_pendingU = 0, m_pendingV = 0;
    double m_previewU = 0, m_previewV = 0;
    void commitArc3(const Snap& a, const Snap& b, const Snap& m);
    void commitPoint(const Snap& p);
    bool make(nlohmann::ordered_json tool, const QString& label, nlohmann::ordered_json* made = nullptr);
    void pickClick(const Hit& h, QPointF logical);   // fillet, trim, mirror, tangent arc's start
    bool drawing() const;                            // the tool places points (snaps) now
    double evaluate(const QString& expr, double fallback,
                    cc::doc::UnitKind unit = cc::doc::UnitKind::Length) const;   // with the parameters
    std::vector<std::string> selectedItems() const;  // selected curves, points and texts
    const cc::doc::SketchText* textOf(const std::string& id) const;
    void editText(const std::string& id, QPointF logical, bool height);
    std::string nearestAxis(QPointF logical) const;  // X or Y within reach, or empty
    void dimensionPick(const Hit& h, QPointF logical);
    void placeDimension(QPointF logical);
    void editDimension(const std::string& id, QPointF logical);
    // With no id, change the pending dimension without committing the picks.
    void dimensionMenu(const QMouseEvent& event, const std::string& id = {});
    // Fusion: the first dimension of a sketch nothing holds the size of yet scales it all.
    bool scalesAll() const;

public:
    // Where a dimension's value is drawn (logical px in the view), for scripts.
    bool labelCenter(const std::string& id, QPointF& at) const;
    // What the editor shows now, for scripts (cc.app.ui_state()["sketch_editor"]): the snap under
    // the cursor {"label", "u", "v", "point", "curve", "mid", "curve2", "infer", "infer_ref", "grid",
    // "guide"}, "label_shown", "suppressed" (Alt), "mid_only" (Shift), "tracking" (the
    // references), "guides" (tracking guides drawn), "failed", "redundant", "conflicts" (shown red),
    // "glyphs_shown", "line_glyph", "arc_mode", "tool_on", "clicks", "typing", "typed", "typed_field",
    // "typed_errors".
    nlohmann::ordered_json inspect() const;

private:
    // A value box at `logical`. Enter: done(text). Esc or a click away: cancel() (if any).
    // `error`: shown framed red, as a tooltip and in the status bar (a value that didn't take).
    void askValue(const QString& initial, QPointF logical, std::function<void(const QString&)> done,
                  std::function<void()> cancel = {}, const QString& error = {});
    std::function<void()> m_editorCancel;
    bool m_editorAccepted = false;
    // A typed value made ready for a field: a number written against a parameter multiplies it
    // ("0.5arc" is 0.5 * arc), and a unitless result takes the field's unit.
    QString fixExpression(const QString& expr, cc::doc::UnitKind kind) const;
    // Would this dimension over-constrain the sketch (the tool then makes it driven)? Cached
    // for the dimension being placed.
    bool overConstrains(const cc::sketch::Dimension& probe) const;
    mutable std::string m_overKey;
    mutable bool m_overValue = false;
    bool m_constructionMode = false;
    bool m_centerlineMode = false;
    // Mirror, Circular and Rectangular Pattern: Fusion's dialog (CommandPanel) beside the palette.
    // Its selection fields fill from clicks in the view; the copies are previewed until OK.
    bool isCommandTool(Tool t) const
    {
        return t == Tool::Mirror || t == Tool::CircularPattern || t == Tool::RectangularPattern || t == Tool::Offset ||
               isMoveTool(t) || t == Tool::Text || t == Tool::Chamfer || t == Tool::Project || t == Tool::Intersect;
    }
    // Project (Fusion's dialog): the edges / faces picked (shown selected in the view) and their
    // projections, made together on OK.
    std::vector<cc::doc::Json> m_projPicks;
    std::vector<cc::render::SelectionItem> m_projSel;
    QComboBox* m_cmdProjFilter = nullptr;   // Specified Entities / Edges / Faces / Bodies / Outline / Points
    QCheckBox* m_cmdProjLink = nullptr;     // Project / Intersect: Projection Link (off: "linked": false)
    QCheckBox* m_cmdProjConstruction = nullptr;   // ... Construction ("construction": true)
    QString projectFilter() const;          // its text ("Specified Entities" when there's none)
    void showProjectPicks();                // the picks shown selected, and what they'd give previewed
    // The model before this sketch (what projections see), and the picks' result in sketch coordinates.
    std::shared_ptr<const cc::doc::ModelState> stateBeforeSketch() const;
    std::vector<std::vector<std::array<double, 2>>> m_projPreview;
    // Adds a pick (or takes it out again); refused, said on the status line, if all it gives is in the sketch already.
    void toggleProjectPick(const cc::doc::Json& pj, const cc::render::SelectionItem& item, bool defer = false);
    void projectBox(const cc::render::SelectionBox& box);
    // Points that aren't on their curve (a projected spline's inner poles, a projected conic's apex): not drawn, not
    // snapped to, not picked.
    bool offCurve(const cc::sketch::Sketch& s, const std::string& id) const;
    mutable const cc::sketch::Sketch* m_offCurveOf = nullptr;
    mutable size_t m_offCurveCount = 0;
    mutable std::set<std::string> m_offCurve;
    QComboBox* m_cmdChamferType = nullptr;   // equal distance, two distances, distance and angle
    // A chamfer at a corner (its two cut points), as the dialog says; false: it doesn't fit.
    bool chamferAt(const std::string& corner, double& x1, double& y1, double& x2, double& y2) const;
    // Text (Fusion's dialog): its fields; editing an existing one (its id), else placed by a click.
    QLineEdit *m_cmdText = nullptr, *m_cmdHeight = nullptr;
    QComboBox* m_cmdFont = nullptr;
    QCheckBox *m_cmdBold = nullptr, *m_cmdItalic = nullptr;
    std::string m_cmdEditText;
    void editTextDialog(const std::string& id);
    // A selected fit spline's end with no tangent handle yet: where one would be (along its end
    // tangent, as long as the curve has it there, so making it leaves the shape as it is).
    bool virtualHandle(const cc::sketch::Sketch& s, const cc::sketch::Curve& c, int end, double& x, double& y) const;
    static bool isMoveTool(Tool t)
    {
        return t == Tool::Move || t == Tool::Copy || t == Tool::Rotate || t == Tool::Scale;
    }
    // Move/Copy (Free Move, Translate, Rotate, Point to Point; Create Copy) and Sketch Scale: the
    // transform the dialog says (false: not complete yet), and where it puts a point.
    bool commandTransform(cc::doc::Json& tool, std::function<std::array<double, 2>(double, double)>* f) const;
    bool commandPointAt(const cc::doc::Json& spec, double& u, double& v) const;
    bool selectionCentre(double& u, double& v) const;
    QComboBox* m_cmdMoveType = nullptr;
    QCheckBox* m_cmdCopy = nullptr;
    QLineEdit* m_cmdFactor = nullptr;
    int m_fOrigin = -1, m_fTarget = -1;
    cc::doc::Json m_cmdPivot, m_cmdOrigin, m_cmdTarget;   // a point id or [u, v]; null: not set
    bool m_cmdDragging = false;                           // Free Move: dragged in the view
    double m_cmdDragU = 0, m_cmdDragV = 0, m_cmdDragX0 = 0, m_cmdDragY0 = 0;
    enum class ChainMode { Connected, Tangent, Profile };
    std::vector<std::string> chainOf(const std::string& id, ChainMode mode) const;
    // Offset: chain selection and the preview.
    QCheckBox *m_cmdChain = nullptr, *m_cmdTangent = nullptr;
    void updateOffsetPreview();
    std::vector<std::pair<std::vector<std::array<double, 2>>, bool>> m_offsetPreview;   // polylines, construction
    void openCommand(Tool tool);
    void closeCommand();
    void commandPick(const Hit& h, QPointF logical);
    void commandOk();
    void updateCommandPanel();
    bool m_infiniteMode = false;
    CommandPanel* m_panel = nullptr;
    std::vector<std::string> m_cmdItems;
    std::string m_cmdLine, m_cmdLine2, m_cmdCenter, m_cmdDir;
    QCheckBox *m_cmdSecond = nullptr, *m_cmdTie = nullptr, *m_cmdFlip1 = nullptr, *m_cmdFlip2 = nullptr;
    QSpinBox *m_cmdN1 = nullptr, *m_cmdN2 = nullptr;
    QLineEdit *m_cmdA = nullptr, *m_cmdD1 = nullptr, *m_cmdD2 = nullptr;
    QComboBox* m_cmdDistType = nullptr;   // rectangular: spacing between copies, or the extent
    QString spacingOf(QLineEdit* distance, QCheckBox* flip, int count) const;   // what the pattern takes
    QString circularAngle() const;   // a circular pattern's total angle: Full, or the Angle (flipped)
    // A pattern (its id in the data's "patterns"): the curves and points of its copies.
    bool patternParts(const std::string& id, std::vector<std::string>& curves, std::vector<std::string>& points) const;
    int m_fItems = -1, m_fLine = -1, m_fLine2 = -1, m_fCenter = -1, m_fDir = -1;
    // The line tool's next segment is a tangent arc: the arc modifier (Ctrl) held, or pressed on the
    // chain's end and dragged off it (Fusion's gesture; the tangent arc tool besides).
    bool arcMode() const;
    std::string arcFrom() const;     // ... off this curve (the chain's, or the one ending there)
    void chainArcTo(QPointF logical);   // makes it, ending at the cursor's snap
    bool m_lookAtPending = false;   // asked before the sketch's plane was known: when it is
    // The fillet tool: the first of two lines picked; the corner being filleted and its radius
    // (the arc drawn while the value is typed, as Fusion).
    std::string m_filletFirst;
    struct FilletPreview {
        std::string point;
        double radius = 0;
        // SolidWorks' similar corners: the others in its shape with the same angle and the same
        // kind (outside / inside); those taken too (Tab: all or none; a click: one).
        std::vector<std::string> similar;
        std::set<std::string> on;
    };
    std::optional<FilletPreview> m_filletPreview;
    double filletGuess(const std::string& corner) const;   // Fusion's: a radius that fits
    std::vector<std::string> similarCorners(const std::string& corner) const;
    // A line-line corner: the unit directions along its two lines (false: not one).
    bool cornerDirs(const cc::sketch::Sketch& s, const std::string& corner, std::array<double, 2>& a,
                    std::array<double, 2>& b, double* shortest = nullptr) const;
    QKeySequence m_centerlineKey{Qt::Key_M};
    QList<QKeySequence> m_commandKeys;
    std::function<bool(const QKeySequence&)> m_runCommand;
    // Trim dragged across curves: the path (logical px) and the pieces it crosses (curve, at).
    bool m_trimming = false;
    std::vector<QPointF> m_trimPath;
    std::vector<std::tuple<std::string, double, double>> m_trimHits;
    QString m_lastError;   // the last sketch.edit that failed: why
    QKeySequence m_constructionKey{Qt::Key_X};
    // The tool machine (SolidCraft's): Esc and right-click back out one level at a time: a spline
    // being clicked out is made (two points or more), pending clicks and picks go (the tool stays),
    // then the tool ends, then (Esc) the selection. False: nothing to back out of.
    bool backOut(bool selectionToo);
    QElapsedTimer m_idleEsc;   // Esc at idle: a second within 0.4 s finishes the sketch
    bool isBlank() const;      // nothing drawn: no curves, points, texts, projections, constraints
    // Two-click shapes (rectangles, circles, polygons, a line) draw by press-drag-release too: the
    // press the first point, the release 24 px or more off the second (closer: the first only, its
    // value boxes open).
    bool twoClickShape() const;
    bool m_drawDragArmed = false, m_drawDragging = false;
    std::optional<Snap> m_pressSnap;
    // The point just placed clicked again: ignored (nothing degenerate made).
    bool repeatsLast(const Snap& s, QPointF logical) const;
    // A typed value that won't do (it stays in its box, framed red, the reason on the status line):
    // why, or empty.
    QString typedProblem(int field) const;
    QString m_typedError[2];
    void constraintPick(const Hit& h);
    bool tryConstraint(bool fromSelection = false);                            // applies the tool to the picks if they fit
    void resetTool();

    // Dragging
    void startDrag(const Hit& h, double u, double v);
    void updateDrag(double u, double v);
    void endDrag();

    std::shared_ptr<cc::doc::Document> m_doc;
    std::string m_featureId;
    cc::render::Viewport* m_viewport;
    cc::doc::RegenResultPtr m_result;
    struct SupportEdge {
        nlohmann::ordered_json ref;
        std::string id, kind;
        std::vector<std::array<double, 2>> path;
        bool circular = false;
        double cx = 0, cy = 0, radius = 0;
    };
    struct SupportVertex {
        nlohmann::ordered_json ref;
        Hit hit;
    };
    std::vector<SupportEdge> m_supportEdges;
    std::vector<SupportVertex> m_supportVertices;
    void refreshSupportGeometry();
    const SupportVertex* supportVertex(double u, double v, double reach) const;
    static Snap vertexSnap(const SupportVertex& vertex);
    Hit hitSupport(QPointF logical, bool verticesOnly) const;
    void stageSupport(const Hit& hit);
    void addPickedSupports(cc::doc::Json& add) const;
    // Fixed geometry for the in-progress dimension or relation only. Its
    // linked projection is committed together with the referencing edit.
    std::unique_ptr<cc::sketch::Sketch> m_pickGeometry;
    const cc::sketch::Sketch* pickGeometry() const { return m_pickGeometry ? m_pickGeometry.get() : shown(); }
    const cc::sketch::Curve* guideSource(const Snap& start) const;
    gp_Ax3 m_frame;       // displayed world frame (picking, drawing and camera)
    gp_Ax3 m_modelFrame;  // component-local frame (projection/rebuild geometry)
    std::shared_ptr<const cc::sketch::Sketch> m_solved;
    std::set<std::string> m_freePoints, m_freeCurves;
    std::vector<cc::doc::SketchText> m_texts;
    nlohmann::ordered_json m_data;                   // the feature's data (labels' positions)

    Tool m_tool = Tool::Select;
    Display m_display;
    std::vector<Snap> m_clicks;                      // a drawing tool's clicks so far
    std::optional<Snap> m_hoverSnap;
    QPointF m_cursor;
    bool m_haveCursor = false;
    std::set<std::string> m_selection;
    struct Paste {
        cc::doc::Json add;
        struct Stroke {
            std::vector<std::array<double, 2>> path;
            bool construction, centerline;
        };
        std::vector<Stroke> strokes;
        std::vector<std::array<double, 2>> points;
        double u = 0, v = 0;   // insertion point in the source sketch
    };
    std::optional<Paste> m_paste;
    void copySelection();
    void beginPaste();
    void placePaste();
    void cancelPaste();
    QString m_quickMeasure;   // what the readout was last told
    Hit m_hover;
    std::vector<Hit> m_picks;                        // dimension / constraint picks
    cc::doc::Json m_pierceSource;
    void piercePick(const Hit& h, QPointF logical);
    // The Dimension tool's magic angle (SolidWorks'): a line, then one of its ends, and four arrows stand at that end
    // (+X, +Y, -X, -Y of the sketch); the one clicked is what the line's angle is measured from, drawn at that end.
    std::string m_magicPoint;                        // the end the arrows stand at (m_picks holds the line), or empty
    int m_magicDir = -1;                             // the arrow taken: 0 +X, 1 +Y, 2 -X, 3 -Y; -1 none yet
    int magicArrowAt(QPointF logical) const;         // the arrow under the cursor, or -1
    std::string m_pendingDimension;                  // placing a dimension's label
    std::vector<std::string> m_chainIgnore;          // the line tool's last point (no self-snap)
    std::string m_chainCurve;                        // the line tool's last curve (tangent arcs)
    bool m_arcFromChain = false;                     // dragging a tangent arc off the chain end
    std::string m_tangentFrom, m_tangentAt;          // the tangent arc tool's curve and end

    void finishSpline();                             // ends a spline being clicked out

    // A drag in progress
    bool m_pressed = false;
    bool m_dragging = false;
    QTimer* m_dragFillTimer = nullptr;
    // A dimension being dragged (its value and line follow the cursor; committed on release).
    std::string m_dimDrag;
    double m_dimDragU = 0, m_dimDragV = 0;     // where its value is now
    double m_dimGrabU = 0, m_dimGrabV = 0;     // from the cursor to the value, at the press
    bool m_dimHeld = false;   // released and committed: held there until the result has it
    QPointF m_pressAt;
    Hit m_pressHit;
    double m_dragU0 = 0, m_dragV0 = 0;
    // Last pointer displacement from the press, including blocked moves.
    double m_dragLastDu = 0, m_dragLastDv = 0;
    int m_dragSteps = 0;
    bool m_dragGroup = false;
    std::vector<std::pair<std::string, std::pair<double, double>>> m_dragStart;   // point -> start
    // A circle whose centre can't move, dragged by its rim: its size follows the cursor.
    std::string m_dragRim;
    std::pair<std::string, std::pair<double, double>> m_dragRimCentre;   // its centre, where the drag began
    // Exact regions for a stationary drag, discarded as soon as the cursor moves.
    std::vector<cc::doc::Profile> m_dragProfiles;
    // What the drag snapped to (a point, a line's midpoint, a curve, the grid) and which dragged
    // point it holds there: on release it becomes a coincident / midpoint constraint.
    std::optional<Snap> m_dragSnap;
    std::string m_dragSnapped;
    std::shared_ptr<cc::sketch::Sketch> m_preview;   // solved locally while dragging
    uint64_t m_waitGeneration = 0;                   // keep the preview until this result

    QMenu* m_dimMenu = nullptr;
    struct DimensionOptions {
        std::optional<cc::sketch::Orientation> orientation;   // unset follows the cursor
        std::optional<cc::sketch::DimensionType> radial;
        enum class Edge { Center, Outer, Inner };
        std::optional<Edge> edge;   // unset defaults to Inner for concentric rounds, Center otherwise
        bool midpoint = false;
    } m_dimOptions;   // one placement, cleared on commit or cancel
    std::vector<std::pair<size_t, std::string>> m_labelOf;   // overlay text index -> dimension id
    std::vector<std::pair<size_t, std::string>> m_glyphOf;   // overlay text index -> constraint id
    QLineEdit* m_editor = nullptr;
    QString m_dofMessage;   // the status last said about the sketch's freedom
};

} // namespace cc::ui
