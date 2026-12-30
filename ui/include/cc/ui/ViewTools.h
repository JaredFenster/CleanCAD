#pragma once

// The Inspect tools that sit over the model without being features of it: a dialog on the canvas
// and clicks in the view, one at a time. The window starts them, tells them when the model
// changes, and ends them when they say they've finished.

#include "cc/doc/Document.h"
#include "cc/doc/Regen.h"
#include "cc/doc/Section.h"
#include "cc/render/Overlay.h"
#include "cc/render/Scene.h"

#include <QObject>
#include <QPointer>

#include <atomic>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTimer;

namespace cc::render {
class Viewport;
}

namespace cc::ui {

class CommandPanel;

struct ToolHost {
    cc::render::Viewport* viewport = nullptr;
    std::function<cc::doc::RegenResultPtr()> last;      // the model shown
    std::function<std::shared_ptr<cc::doc::Document>()> document;
    std::function<void(const QString&)> status;         // to the prompt
    std::function<QString(bool save, const QString& title, const QString& filter, const QString& suggested)> askFile;   // a file dialog (scripts answer it)
    std::function<QString(const QString& title)> askFolder;
    std::function<std::string(QPointF)> sketchAt;       // the edited sketch's curve or point there, as a reference
    // The view cut by this section too (its planes and the cells it keeps), while a dialog sets it; `editing`: a section it
    // takes the place of.
    std::function<void(std::optional<cc::doc::SectionCells>, const std::string& editing)> previewSection;
    std::function<void(bool)> showOriginPlanes;         // shown for picking, whatever their eyes say
    // Drawn too, over the model, till replaced (Interference's overlaps).
    std::function<void(std::vector<cc::render::SceneObject>)> showExtra;
    // A motion in the window, frame by frame (cc.app.play's spec); and stopping it.
    std::function<void(const std::string&)> play;
    std::function<void()> stopPlaying;
    // Update (one reference, or all with ref empty) off the window's thread (MainWindow::startUpdate); `done` comes back here.
    std::function<void(const std::string& ref, std::function<void(const cc::doc::Json& result, const QString& error)> done)> update;
};

class ViewTool : public QObject, public cc::render::ViewInputHandler {
    Q_OBJECT
public:
    explicit ViewTool(ToolHost host);
    ~ViewTool() override;
    virtual void modelChanged() {}
    // What it's doing, for tests (cc.app.ui_state()["view_tool"]); null when it says nothing.
    virtual cc::doc::Json inspect() const { return nullptr; }
    bool hasInput() const { return m_took; }   // the view's keys and mouse come here

signals:
    void finished();

protected:
    // The view's input comes here till the tool ends; what had it gets it back (a sketch's editor).
    void takeInput();
    // It takes the model only: reference geometry isn't hovered (so the hover is what its click, modelCandidateAt, takes).
    void modelOnly();
    ToolHost m_host;

private:
    cc::render::ViewInputHandler* m_previous = nullptr;
    bool m_took = false;
    bool m_modelOnly = false;
};

// Inspect > Measure, as Fusion's: click one thing for its size, a second for the distance and
// angle between them, a third to start again. Reads core's cc/doc/Measure.h, so what it says is
// what d.measure says. Selection 1 / Selection 2 / Results are "measure:selection1", ...
class MeasureTool : public ViewTool {
    Q_OBJECT
public:
    explicit MeasureTool(ToolHost host);
    ~MeasureTool() override;
    void modelChanged() override;

    bool canBoxSelect() override { return m_pressed; }
    void cancelPress() override { m_pressed = false; }
    void selectBox(const cc::render::SelectionBox& box) override;
    bool mousePress(QMouseEvent*) override;
    bool mouseMove(QMouseEvent*) override;
    bool mouseRelease(QMouseEvent*) override;
    bool keyPress(QKeyEvent*) override;
    void cursorMoved(QPointF) override;

private:
    struct Picked {
        cc::doc::Json item;
        std::optional<cc::render::SelectionItem> selection;
        std::string reference;
    };
    void pick(QPointF logical);
    void takeHit(const cc::render::PickHit& hit);
    void restart();
    void update();
    void applyFilter();
    QString number(double v, const char* unit) const;

    CommandPanel* m_panel = nullptr;
    QComboBox* m_filter = nullptr;
    QComboBox* m_precision = nullptr;
    QLabel* m_first = nullptr;
    QLabel* m_second = nullptr;
    QLabel* m_results = nullptr;
    std::vector<Picked> m_picks;
    cc::render::SelectionFilter m_filterBefore;
    bool m_pressed = false;
    QPointF m_pressAt;
};

// Assemble > Drive Joints and Motion Study, as one dialog: a joint and its values (typed, Enter takes
// it there, and the mechanism follows), and playing it through a range. "drive:joint", "drive:value",
// "drive:from", "drive:to", "drive:seconds", "drive:play", "drive:stop", "drive:status".
class DriveTool : public ViewTool {
    Q_OBJECT
public:
    explicit DriveTool(ToolHost host);
    ~DriveTool() override;
    void modelChanged() override;
    bool keyPress(QKeyEvent*) override;

private:
    void listJoints();
    void showValue();
    void drive();
    void playIt();
    std::string jointId() const;
    bool sliding() const;

    CommandPanel* m_panel = nullptr;
    QComboBox* m_joint = nullptr;
    QComboBox* m_which = nullptr;
    QLineEdit* m_value = nullptr;
    QLineEdit* m_from = nullptr;
    QLineEdit* m_to = nullptr;
    QLineEdit* m_seconds = nullptr;
    QComboBox* m_mode = nullptr;
    QLabel* m_status = nullptr;
    uint64_t m_generation = 0;
};

// Assemble > Motion Link: one joint's motion drives another's. "link:a", "link:b", "link:ratio".
class MotionLinkTool : public ViewTool {
    Q_OBJECT
public:
    explicit MotionLinkTool(ToolHost host);
    ~MotionLinkTool() override;
    bool keyPress(QKeyEvent*) override;

private:
    void ok();
    CommandPanel* m_panel = nullptr;
    QComboBox* m_a = nullptr;
    QComboBox* m_b = nullptr;
    QLineEdit* m_ratio = nullptr;
};

// Modify > Appearance (A). There's always a current colour (the swatch last clicked, marked), and a click paints:
//   - a click on a body (Apply To: Bodies) or a face (Faces) paints it with the current colour at once, one undo step;
//   - clicking a swatch makes it current and paints what was last painted or picked, so colours can be tried in turn on it;
//   - with no colour chosen yet, clicks pick (as what was selected before it opened), and the first swatch paints them;
//   - with a colour, a left drag paints every body / face it passes over (one undo step for the stroke; Esc in it undoes it).
// The library: sixty colours ("appearance:swatch:<rrggbb>": twelve hues in four shades, twelve greys), the materials by name,
// "appearance:swatch:more" (any colour, the full picker).
// What's picked is shown by its outline, not covered, so the colour on it is always what's seen. "No Appearance" is a swatch too.
// "appearance:target:bodies" / ":faces", "appearance:swatch:<name>" (lower case, "_"; "appearance:swatch:none"), "appearance:hex"
// (+ Return: a colour of its own, made current), "appearance:choose", "appearance:status" (what was just done), "appearance:close".
class AppearanceTool : public ViewTool {
    Q_OBJECT
public:
    explicit AppearanceTool(ToolHost host);
    ~AppearanceTool() override;
    void modelChanged() override;

    bool canBoxSelect() override { return m_pressed && !m_brush; }
    void cancelPress() override { m_pressed = false; }
    void selectBox(const cc::render::SelectionBox& box) override;
    bool mousePress(QMouseEvent*) override;
    bool mouseMove(QMouseEvent*) override;
    bool mouseRelease(QMouseEvent*) override;
    bool keyPress(QKeyEvent*) override;
    void cursorMoved(QPointF) override;

private:
    // colour-data begin: material values written to the design, independent of the workspace.
    static constexpr const char* kDefaultPaint = "#b3b8bf";
    static constexpr const char* kSteelPaint = "#b8bdc3";
    static constexpr const char* kUntinted = "#ffffff";
    // colour-data end
    struct Brush {
        QString color, name;   // color empty: no appearance (back to the body's / the default)
        cc::doc::Json surface = cc::doc::Json::object();
    };
    Brush currentBrush() const;
    void finishChanged();
    void exportSkin();
    void importSkin();
    void choose(const Brush& b);                     // the current colour; paints the picks
    void paint(const std::vector<cc::render::SelectionItem>& items);
    void setFaces(bool faces);
    void showPicks();                                 // outlines in the view, the panel's text
    QString describe(const std::vector<cc::render::SelectionItem>& items) const;

    CommandPanel* m_panel = nullptr;
    QPushButton* m_bodies = nullptr;
    QPushButton* m_faces = nullptr;
    QLineEdit* m_hex = nullptr;
    QLineEdit* m_roughness = nullptr;
    QLineEdit* m_metallic = nullptr;
    QLineEdit* m_textureScale = nullptr;
    QLineEdit* m_textureRotation = nullptr;
    QLabel* m_status = nullptr;
    std::vector<std::pair<QPushButton*, Brush>> m_swatches;
    std::optional<Brush> m_brush;
    std::vector<cc::render::SelectionItem> m_picks;
    cc::render::SelectionFilter m_filterBefore;
    bool m_pressed = false;
    QPointF m_pressAt;
    // A paint stroke: the left button dragged with a colour chosen paints everything it passes over, all one undo step
    // (a transaction from its first paint to the release; Esc during it takes it all back).
    void strokeTo(QPointF logical);
    void endStroke(bool keep);
    bool m_stroking = false;
    bool m_strokeOpen = false;   // its transaction begun
    bool m_strokeCancelled = false;   // Esc took this press's stroke back: no other till the next press
    QPointF m_strokeLast;
    std::vector<cc::render::SelectionItem> m_stroke, m_strokeBefore;
};

// Inspect > Interference, as Fusion's: the bodies to look at (clicks; none picked: all of them),
// Compute on a worker thread, a list of what overlaps by how much, shown red in the view (a row
// shows just that one). "interference:compute" / ":results" / ":status".
// Inspect > Deviation Analysis: a scan coloured by how far it lies from the bodies modelled on it. Green is within tolerance; warm is
// the scan outside the body (material missing from the model), cool inside it (too much). Fields: "deviation:scan", "deviation:compare",
// "deviation:tolerance"; "deviation:status" says how it came out.
class DeviationTool : public ViewTool {
    Q_OBJECT
public:
    explicit DeviationTool(ToolHost host);
    ~DeviationTool() override;
    void modelChanged() override;

    bool canBoxSelect() override { return m_pressed; }
    void cancelPress() override { m_pressed = false; }
    void selectBox(const cc::render::SelectionBox& box) override;
    bool mousePress(QMouseEvent*) override;
    bool mouseMove(QMouseEvent*) override;
    bool mouseRelease(QMouseEvent*) override;
    bool keyPress(QKeyEvent*) override;
    void cursorMoved(QPointF) override;

private:
    bool eventFilter(QObject* watched, QEvent* e) override;
    struct Found {
        std::vector<float> vertices;   // triangles: x, y, z, distance
        std::vector<float> distances;
        QString error;
    };
    void compute();
    void finishCompute(Found found, unsigned run);
    void paint();
    void updatePicks();

    CommandPanel* m_panel = nullptr;
    QLineEdit* m_tolerance = nullptr;
    QLabel* m_status = nullptr;
    std::string m_scan;
    std::vector<std::string> m_compare;
    Found m_found;
    double m_paintedTolerance = 0;
    uint64_t m_generation = 0;
    unsigned m_run = 0;
    bool m_pressed = false;
    QPointF m_pressAt;
    cc::render::SelectionFilter m_filterBefore;
};

class InterferenceTool : public ViewTool {
    Q_OBJECT
public:
    explicit InterferenceTool(ToolHost host);
    ~InterferenceTool() override;
    void modelChanged() override;

    bool canBoxSelect() override { return m_pressed; }
    void cancelPress() override { m_pressed = false; }
    void selectBox(const cc::render::SelectionBox& box) override;
    bool mousePress(QMouseEvent*) override;
    bool mouseMove(QMouseEvent*) override;
    bool mouseRelease(QMouseEvent*) override;
    bool keyPress(QKeyEvent*) override;
    void cursorMoved(QPointF) override;

private:
    struct Found {
        std::string a, b;
        double volume = 0;
        std::shared_ptr<const cc::kernel::MeshData> mesh;
        std::string method;   // exact | contained | mesh
        bool allowed = false;
        std::string reason;   // allowed: why
        std::string failed;   // couldn't be checked: why
    };
    struct Summary {
        double seconds = 0;
        int cached = 0, allowedSkipped = 0, samePart = 0;
    };
    void compute();
    void finishCompute(std::vector<Found> found, unsigned run, Summary sum);
    void showOverlaps();
    void updatePicks();
    QString displayName(const std::string& object) const;

    CommandPanel* m_panel = nullptr;
    QPushButton* m_compute = nullptr;
    QListWidget* m_results = nullptr;
    QCheckBox* m_withinParts = nullptr;
    QCheckBox* m_showAllowed = nullptr;
    QCheckBox* m_exact = nullptr;
    QLabel* m_status = nullptr;
    std::vector<cc::render::SelectionItem> m_picks;
    cc::render::SelectionFilter m_filterBefore;
    std::vector<Found> m_found;
    bool m_pressed = false;
    QPointF m_pressAt;
    unsigned m_run = 0;      // a newer Compute (or a model change) makes older answers stale
    uint64_t m_computedGeneration = 0;
    std::shared_ptr<std::atomic<bool>> m_cancel;
    bool m_busy = false;
};

// Inspect > Section Analysis, as Fusion's: pick a plane or flat face, drag the arrow (or type the
// distance) and the model is cut there, live. OK keeps it in the browser's Analysis folder, whose
// eyes turn it on and off and where double-clicking edits it. "section:plane" / "section:distance" /
// "section:flip" / "section:arrow".
// Section Method (SolidWorks'): Planar, as above, or Zonal ("section:method"): several planes picked into "Section Planes"
// (a click on one listed takes it out again), which divide the model into zones; each zone has a numbered callout in the view
// at the middle of the model in it, and a click on a callout sections that zone (takes it away) or keeps it, previewed at
// once. The Distance is the offset of the plane chosen in "section:offset_plane" (the last picked), its arrow on it.
// "section:zones" says how many there are; ui_state()["view_tool"] has the planes, the zones with their callouts' pixels.
class SectionTool : public ViewTool {
    Q_OBJECT
public:
    SectionTool(ToolHost host, std::string editing);
    ~SectionTool() override;
    void modelChanged() override;
    cc::doc::Json inspect() const override;

    bool mousePress(QMouseEvent*) override;
    bool mouseMove(QMouseEvent*) override;
    bool mouseRelease(QMouseEvent*) override;
    bool keyPress(QKeyEvent*) override;
    void cursorMoved(QPointF) override;

private:
    void pick(QPointF logical);
    void update();           // the view: the cut, the arrow and the callouts
    void updateArrow();
    bool arrowFrame(QVector3D& base, QVector3D& dir) const;
    double offsetValue() const;
    cc::doc::Json planeOfFace(size_t object, int face) const;   // a plane from a scene object's flat face, or null
    void ok();
    void setOffset(double mm);
    bool zonal() const;
    void methodChanged();
    void listPlanes();       // the Section Planes rows and the offset's plane choice
    void choosePlane(int index);
    std::optional<std::vector<cc::doc::SectionPlane>> zonalPlanes() const;   // where they are now; nothing if one's lost
    void computeZones();     // the zones the model has anything in (again only when the planes or model changed)
    int calloutAt(QPointF logical) const;   // a callout there (its index), or -1
    void toggleZone(int index);

    CommandPanel* m_panel = nullptr;
    QComboBox* m_method = nullptr;
    QComboBox* m_which = nullptr;
    QLabel* m_zonesNote = nullptr;
    QLineEdit* m_distance = nullptr;
    QPushButton* m_flip = nullptr;
    QTimer* m_later = nullptr;
    int m_planeField = 0, m_planesField = 1;
    std::string m_editing;
    cc::doc::Json m_plane;   // what's picked (null: nothing yet)
    struct ZonePlane {
        cc::doc::Json plane;
        double offset = 0;
    };
    std::vector<ZonePlane> m_zonePlanes;   // zonal: its planes, in order
    std::vector<cc::doc::Json> m_preselected;   // planes selected when it opened
    int m_current = -1;                    // the one the Distance and arrow move
    std::vector<std::string> m_removed;    // zonal: the zones taken away
    std::vector<cc::doc::SectionZone> m_zones;   // as last worked out (their `removed` not kept up: m_removed is)
    std::string m_zonesKey;
    std::vector<QPointF> m_calloutPx;      // where each zone's callout is drawn now (NaN: not on screen)
    int m_hotCallout = -1;
    int m_pressedCallout = -1;
    QVector3D m_centre;
    bool m_pressed = false;
    QPointF m_pressAt;
    bool m_dragging = false;
    double m_dragStart = 0;
    QPointF m_dragFrom;
    QMetaObject::Connection m_camera;
};

} // namespace cc::ui
