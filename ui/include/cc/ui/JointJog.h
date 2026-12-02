#pragma once

// Jog handles at a joint's origin (SolidWorks' triad, kept to one tidy gizmo): shown for the one joint selected (its glyph
// clicked in the view, or its cell on the timeline), while no dialog, tool or sketch is open; a fixed size on screen,
// over the model and faint where the model hides it.
//
//   a rotation (revolute, cylindrical, pin slot, planar's, ball's three): a thin ring about its axis, a round knob on it at
//     the value. Dragging the knob or the ring spins it in 5 degree steps (Alt / Ctrl: free, tenths), as Revolve's arc.
//     A ball's rings are faintly tinted by their axes' colours.
//   a slide (slider, cylindrical, pin slot, planar's two): an arrow along it, the knob at its tip; dragged in the zoom's
//     round steps (dragStep), Alt / Ctrl free.
//   limits: the ring's allowed arc strong, the rest faint, a tick at each end; a slide's limits are bars on its line. The
//     knob stops there and its chip says "at limit".
//   the chip by the knob (hovered or dragged) says the value; a double-click on the knob (or a click on the chip) opens a
//     box to type one: Enter drives it there, Esc leaves it.
//
// Dragging goes through the live assembly (the rest follows: loops, motion links, contact sets); where a drag or a typed
// value leaves it is pending, Fusion's (Document::positionPending): Capture Position keeps it, Revert puts it back, Ctrl+Z
// takes back the last drag. Esc in a drag puts everything back as it was when the knob was pressed.

#include "cc/assembly/Solver.h"
#include "cc/doc/Document.h"
#include "cc/render/Overlay.h"

#include <QColor>
#include <QObject>
#include <QPointF>
#include <QVector3D>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class QLineEdit;

namespace cc::render {
class Viewport;
}

namespace cc::ui {

// Every moving joint's origin where it stands now (the live assembly's, when there is one): (key, world).
std::vector<std::pair<std::string, QVector3D>> jointOrigins(const cc::doc::RegenResult& r, const cc::doc::LiveAssembly* live);

class JointJog : public QObject, public cc::render::HudInput {
    Q_OBJECT
public:
    struct Host {
        cc::render::Viewport* viewport = nullptr;
        std::function<std::shared_ptr<cc::doc::Document>()> document;
        std::function<cc::doc::RegenResultPtr()> last;
        std::function<void(const QString&)> status;
    };
    explicit JointJog(Host host);
    ~JointJog() override;

    // The joint to show (its key: "<feature>", or "<feature>@<path>" in a sub-assembly; "" none) and whether anything may
    // show now (not while a dialog, tool or sketch is open).
    void show(const std::string& key, bool on);
    // Where everything is now (the assembly moved, the camera turned, the theme changed): drawn again.
    void refresh();
    const std::string& joint() const { return m_key; }
    bool shown() const { return !m_handles.empty(); }
    bool dragging() const { return m_drag.has_value(); }
    // {"joint", "feature", "name", "type", "origin", "origin_px", "dragging", "box", "handles": [...]} or null (JSON).
    std::string inspect() const;

    bool hudContains(QPointF logical) const override;
    void hudPress(QMouseEvent* e) override;
    void hudMove(QMouseEvent* e) override;
    void hudRelease(QMouseEvent* e) override;
    void hudLeave() override;
    bool hudDoubleClick(QMouseEvent* e) override;
    bool hudKey(QKeyEvent* e) override;

protected:
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    struct Handle {
        int dof = 0;
        bool angle = false;
        std::string name;           // the joint's value: rotation, slide, yaw, slide1, ...
        QVector3D centre, axis, u, v, zero;   // world; zero: a slide's value 0
        float size = 0;             // world mm: a ring's radius, an arrow's length
        double value = 0;           // radians / mm
        std::optional<double> min, max;
        bool atLimit = false;
        QColor tint;
        QPointF knobPx, centrePx;   // logical px
        std::vector<QPointF> path;  // the ring, or the arrow's shaft (logical px)
        bool knobSeen = true;       // not hidden by the model
        bool knobOnScreen = false;
    };
    enum class Part { None, Knob, Path, Chip };
    struct Hit {
        int handle = -1;
        Part part = Part::None;
    };
    struct Drag {
        int handle = -1;
        Handle frozen;               // the handle as it was pressed
        double start = 0;            // its value then
        double lastAngle = 0, swept = 0;
        double pressAlong = 0;
        QPointF pressPx;
        double sign = 1;             // linear fallback: px to value
        bool linear = false;
        QPointF linearDir;
        float linearScale = 1;
        std::unique_ptr<cc::assembly::Solver> saved;
        bool moved = false;
        bool limited = false;
    };

    Hit hitAt(QPointF logical) const;
    QRectF chipRect(int handle) const;
    QString valueText(const Handle& h) const;
    double angleAt(const Drag& d, QPointF logical) const;     // radians, on the frozen ring's plane
    double alongAt(const Drag& d, QPointF logical) const;     // mm, along the frozen arrow
    double halfViewHeight() const;
    double slideStep() const;
    void driveTo(double value);                               // the dragged handle's value (solver units)
    void draw();
    std::vector<double> signature() const;   // what the overlay drawn depends on (refresh: the same, not drawn again)
    void openBox(int handle);
    void closeBox();
    void applyBox();
    cc::doc::LiveAssembly* live() const;
    int jointIndex(const cc::doc::Assembly& a) const;
    std::string label() const;

    Host m_host;
    std::string m_key;
    bool m_on = false;
    std::vector<Handle> m_handles;
    QVector3D m_at;               // the joint's origin now
    QPointF m_atPx;
    std::string m_feature, m_name, m_type;
    Hit m_hover;
    std::optional<Drag> m_drag;
    QLineEdit* m_box = nullptr;
    int m_boxHandle = -1;
    bool m_refreshing = false;
    bool m_driving = false;       // (a drive's own move doesn't redraw: the drag does, once, after it)
    // The last draw: how long it took and how much of it was the fade (testing what the model hides), for scripts.
    double m_drawMs = 0, m_fadeMs = 0;
    int m_fadeSamples = 0, m_fadeHidden = 0;
    std::vector<double> m_drawnSig;   // as last drawn (empty: nothing standing)
    long long m_draws = 0;        // (how many: one per move of a drag)
};

} // namespace cc::ui
