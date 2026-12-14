#include "cc/ui/SketchEditor.h"
#include "SketchEditorUtils.h"
#include "cc/ui/Canvas.h"
#include "cc/render/Viewport.h"
#include "cc/sketch/Solver.h"
#include <QActionGroup>
#include <QComboBox>
#include <QApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QStringList>
#include <QTimer>
#include <algorithm>
#include <cmath>

namespace cc::ui {
namespace sk = cc::sketch;
using Json = nlohmann::ordered_json;
using namespace sketchdetail;

// ---- Input --------------------------------------------------------------------------------

bool SketchEditor::mousePress(QMouseEvent* e)
{
    if (e->button() == Qt::RightButton) {
        // Placing a distance from a circle / arc: from its centre or its edge.
        if (m_tool == Tool::Dimension && m_picks.size() == 2)
            if (const sk::Sketch* s = shown()) {
                Json dim;
                sk::Dimension probe;
                double u = 0, v = 0;
                toSketch(e->position(), u, v);
                if (buildDimension(u, v, dim, probe) && probe.edge != 0) {
                    if (m_dimMenu)
                        m_dimMenu->deleteLater();
                    auto* menu = new QMenu(m_viewport);
                    m_dimMenu = menu;
                    connect(menu, &QObject::destroyed, this, [this, menu] {
                        if (m_dimMenu == menu)
                            m_dimMenu = nullptr;
                    });
                    connect(this, &QObject::destroyed, menu, &QObject::deleteLater);
                    menu->setObjectName("sketch:dimension_menu");
                    auto* g = new QActionGroup(menu);
                    const QStringList labels{tr("&Center"), tr("Tangent C&lose"), tr("Tangent &Far")};
                    for (int mode = 1; mode <= 3; ++mode) {
                        QAction* act = menu->addAction(labels[mode - 1]);
                        act->setCheckable(true);
                        act->setChecked(mode == probe.edge);
                        g->addAction(act);
                        connect(act, &QAction::triggered, this, [this, mode] {
                            m_dimensionEdge = mode;
                            rebuildOverlay();
                        });
                    }
                    const QPoint global = e->globalPosition().toPoint();
                    QTimer::singleShot(0, menu, [menu, global] { menu->popup(global); });
                    return true;
                }
                (void)s;
            }
        // Placing a dimension on a circle / arc: radius or diameter (Fusion's right-click).
        if (m_tool == Tool::Dimension && m_picks.size() == 1 && m_picks[0].kind == Kind::Curve)
            if (const sk::Sketch* s = shown())
                if (const sk::Curve* c = s->curve(m_picks[0].id);
                    c && (c->type == sk::CurveType::Circle || c->type == sk::CurveType::Arc)) {
                    const bool circle = c->type == sk::CurveType::Circle;
                    const bool diameter = circle != m_radialSwap;
                    if (m_dimMenu)
                        m_dimMenu->deleteLater();
                    auto* menu = new QMenu(m_viewport);
                    m_dimMenu = menu;
                    connect(menu, &QObject::destroyed, this, [this, menu] {
                        if (m_dimMenu == menu)
                            m_dimMenu = nullptr;
                    });
                    connect(this, &QObject::destroyed, menu, &QObject::deleteLater);
                    menu->setObjectName("sketch:dimension_menu");
                    auto* g = new QActionGroup(menu);
                    for (const bool d : {false, true}) {
                        QAction* a = menu->addAction(d ? tr("&Diameter") : tr("&Radius"));
                        a->setCheckable(true);
                        a->setChecked(d == diameter);
                        g->addAction(a);
                        connect(a, &QAction::triggered, this, [this, d, circle] {
                            m_radialSwap = d != circle;
                            rebuildOverlay();
                        });
                    }
                    const QPoint global = e->globalPosition().toPoint();
                    QTimer::singleShot(0, menu, [menu, global] { menu->popup(global); });
                    return true;
                }
        // On a dimension (nothing being drawn): its options (Fusion's right-click menu).
        if (m_clicks.empty() && m_picks.empty()) {
            const Hit h = hitTest(e->position());
            if (h.kind == Kind::Dimension) {
                dimensionMenu(h.id, e->globalPosition().toPoint());
                return true;
            }
        }
        // Backs out a level, like Esc: a spline made, a line chain ended, the tool ended. (Nothing
        // to back out of: the marking menu's.)
        return backOut(false);
    }
    if (e->button() != Qt::LeftButton)
        return false;
    m_pressed = true;
    m_pressAt = e->position();
    m_pressHit = hitTest(e->position());
    // On a selected spline's handle that isn't there yet: made now (where it shows), then
    // dragged like any point.
    if (m_tool == Tool::Select && m_pressHit.kind != Kind::Point)
        if (const sk::Sketch* s = shown())
            for (const sk::Curve& c : s->curves) {
                if (c.type != sk::CurveType::FitSpline || !m_selection.count(c.id))
                    continue;
                for (int end = 0; end < 2; ++end) {
                    double hx, hy;
                    QPointF px;
                    if (!virtualHandle(*s, c, end, hx, hy) || !m_viewport->view()->toPixels(toWorld(hx, hy), px) ||
                        std::hypot(px.x() - e->position().x(), px.y() - e->position().y()) > 8)
                        continue;
                    const std::string cid = c.id;
                    m_doc->beginTransaction("Spline handle");
                    Json r;
                    bool ok = apply({{"add", {{"points", {{"$h", Json::array({hx, hy})}}}}}}, tr("Spline handle"), &r);
                    const std::string hid = ok ? r["ids"].value("$h", std::string()) : std::string();
                    ok = ok && !hid.empty() &&
                         apply({{"patch", {{cid, {{end == 0 ? "handle0" : "handle1", hid}}}}}}, tr("Spline handle"));
                    m_doc->commitTransaction();
                    if (ok) {
                        setResult(m_doc->result(true));   // the handle there now, to drag
                        m_pressHit = Hit{Kind::Point, hid, hx, hy};
                    }
                    return true;
                }
            }
    // Fusion: pressing on the line chain's end and dragging draws a tangent arc.
    m_arcFromChain = m_tool == Tool::Line && !m_clicks.empty() && !m_chainCurve.empty() &&
                     m_pressHit.kind == Kind::Point && m_pressHit.id == m_clicks[0].point;
    // A two-click shape may be drawn by press-drag-release (SolidCraft's): the press is its first
    // point (placed once the drag is 24 px long).
    m_drawDragging = false;
    m_drawDragArmed = !m_panel && m_clicks.empty() && twoClickShape() && drawing();
    if (m_drawDragArmed) {
        std::set<std::string> ignore(m_chainIgnore.begin(), m_chainIgnore.end());
        m_mods = e->modifiers();
        m_pressSnap = snapAt(e->position(), ignore);
    }
    return true;
}

std::string SketchEditor::arcFrom() const
{
    // The line or arc the segment being drawn starts from: the chain's last, or (a new line
    // started on an existing end) the line or arc that ends there.
    if (m_clicks.empty() || m_clicks[0].point.empty())
        return {};
    const sk::Sketch* s = shown();
    if (!s)
        return {};
    const std::string& at = m_clicks[0].point;
    auto endsHere = [&](const sk::Curve* c) {
        return c && (c->type == sk::CurveType::Line || c->type == sk::CurveType::Arc) && !s->isBuiltin(c->id) &&
               (c->a == at || c->b == at);
    };
    if (endsHere(s->curve(m_chainCurve)))
        return m_chainCurve;
    for (auto it = s->curves.rbegin(); it != s->curves.rend(); ++it)   // the latest first
        if (endsHere(&*it))
            return it->id;
    return {};
}

bool SketchEditor::arcMode() const
{
    if (m_tool != Tool::Line || m_clicks.empty())
        return false;
    const bool dragged = m_arcFromChain && m_pressed && (m_cursor - m_pressAt).manhattanLength() > 4;
    return (arcHeld() || dragged) && !arcFrom().empty();
}

void SketchEditor::chainArcTo(QPointF logical)
{
    Snap s = snapAt(logical, {m_clicks[0].point});
    const Json to = s.point.empty() ? Json::array({s.u, s.v}) : Json(s.point);
    Json made;
    if (make({{"type", "tangent_arc"}, {"from", arcFrom()}, {"at", m_clicks[0].point}, {"to", to}}, tr("Tangent arc"),
             &made)) {
        // The chain goes on from the arc's end.
        const std::string arc = made["curves"].empty() ? std::string() : made["curves"][0].get<std::string>();
        const std::string end =
            s.point.empty() && !made["points"].empty() ? made["points"].back().get<std::string>() : s.point;
        m_chainCurve = arc;
        m_clicks = {Snap{s.u, s.v, end, {}}};
        m_chainIgnore = {end};
    }
}

void SketchEditor::modifiersChanged(Qt::KeyboardModifiers mods)
{
    if (mods == m_mods)
        return;
    m_mods = mods;
    // Alt (snapping off), Ctrl (a tangent arc) or Shift (midpoints only) pressed or let go: the
    // snap at the cursor follows at once, without waiting for the mouse.
    if (m_haveCursor && drawing() && !m_dragging) {
        std::set<std::string> ignore(m_chainIgnore.begin(), m_chainIgnore.end());
        m_hoverSnap = snapAt(m_cursor, ignore);
        updateTracking(m_cursor);
    }
    rebuildOverlay();
}

bool SketchEditor::keyRelease(QKeyEvent* e)
{
    // (A modifier's own release still has it among the event's modifiers on some platforms.)
    Qt::KeyboardModifiers mods = e->modifiers();
    if (e->key() == Qt::Key_Control)
        mods &= ~Qt::ControlModifier;
    if (e->key() == Qt::Key_Alt)
        mods &= ~Qt::AltModifier;
    if (e->key() == Qt::Key_Shift)
        mods &= ~Qt::ShiftModifier;
    modifiersChanged(mods);
    return false;
}

bool SketchEditor::mouseMove(QMouseEvent* e)
{
    // Picking from the model (Project, Intersect): its faces and edges light up under the mouse.
    if (m_tool == Tool::Project || m_tool == Tool::Intersect) {
        if (!(e->buttons() & Qt::LeftButton))
            m_viewport->view()->hoverAt(e->position());
    } else if (m_viewport->scene().hover) {
        m_viewport->view()->hoverNone();
    }
    if ((m_tool == Tool::ArcCenter || m_tool == Tool::SlotArcCenter) && m_clicks.size() == 2) {
        double u, v;
        if (toSketch(e->position(), u, v)) {
            const double a = std::atan2(v - m_clicks[0].v, u - m_clicks[0].u);
            m_arcSweep += std::remainder(a - m_arcLastAng, 2 * kPi);
            m_arcSweep = std::clamp(m_arcSweep, -2 * kPi + 1e-6, 2 * kPi - 1e-6);
            m_arcLastAng = a;
        }
    }
    if (m_panel && m_cmdMoveType && m_pressed && (e->buttons() & Qt::LeftButton) && !m_cmdItems.empty() &&
        m_cmdMoveType->currentIndex() <= 1 && (m_cmdDragging || (e->position() - m_pressAt).manhattanLength() > 4)) {
        double u, v;
        if (!m_cmdDragging) {
            double u0, v0;
            if (!toSketch(m_pressAt, u0, v0))
                return true;
            m_cmdDragging = true;
            m_cmdDragU = u0;
            m_cmdDragV = v0;
            m_cmdDragX0 = evaluate(withUnit(m_cmdD1->text(), "mm"), 0, cc::doc::UnitKind::Length);
            m_cmdDragY0 = evaluate(withUnit(m_cmdD2->text(), "mm"), 0, cc::doc::UnitKind::Length);
        }
        if (toSketch(e->position(), u, v)) {
            const Snap sn = snapAt(e->position(), {});   // onto points, as a drag does
            const double x = m_cmdDragX0 + (sn.point.empty() && sn.curve.empty() ? u : sn.u) - m_cmdDragU;
            const double y = m_cmdDragY0 + (sn.point.empty() && sn.curve.empty() ? v : sn.v) - m_cmdDragV;
            m_cmdD1->setText(QString::number(x, 'f', 2) + " mm");
            m_cmdD2->setText(QString::number(y, 'f', 2) + " mm");
        }
        m_cursor = e->position();
        rebuildOverlay();
        return true;
    }
    // Trim, dragged: every curve the path crosses is trimmed on release (Fusion's drag trim).
    if (m_tool == Tool::Trim && m_pressed && (e->buttons() & Qt::LeftButton) &&
        (m_trimming || (e->position() - m_pressAt).manhattanLength() > 4)) {
        const QPointF from = m_trimming ? m_cursor : m_pressAt;
        m_trimming = true;
        m_cursor = e->position();
        m_haveCursor = true;
        m_trimPath.push_back(e->position());
        const sk::Sketch* s = shown();
        const double step = 3;   // px along the path between probes
        const QPointF d = e->position() - from;
        const int n = std::max(1, int(std::hypot(d.x(), d.y()) / step));
        for (int i = 0; i <= n && s; ++i) {
            const QPointF at = from + d * (double(i) / n);
            const Hit h = hitGeometry(at);
            if (h.kind != Kind::Curve || s->isBuiltin(h.id))
                continue;
            // Each piece once: a hit near one already taken on the same curve is the same piece.
            bool seen = false;
            const double near = 12 * pixelSize(at);
            for (const auto& [id, u, v] : m_trimHits)
                seen = seen || (id == h.id && std::hypot(u - h.u, v - h.v) < near);
            if (!seen)
                m_trimHits.emplace_back(h.id, h.u, h.v);
        }
        rebuildOverlay();
        return true;
    }
    m_cursor = e->position();
    m_haveCursor = true;
    m_mods = e->modifiers();
    if (m_drawDragArmed && !m_drawDragging && m_pressed && (e->buttons() & Qt::LeftButton) && m_clicks.empty() &&
        m_pressSnap && QLineF(e->position(), m_pressAt).length() >= kDrawDragPx) {
        // Dragged out from the press: its first point is where it was pressed; the release is the next.
        m_drawDragging = true;
        m_hoverSnap = m_pressSnap;
        finishClick(m_pressAt);
    }
    double u, v;
    const bool onPlane = toSketch(e->position(), u, v);
    if (m_dragging) {
        if (onPlane)
            updateDrag(u, v);
        return true;
    }
    if (!m_dimDrag.empty() && !m_dimHeld) {
        if (onPlane) {
            m_dimDragU = u + m_dimGrabU;
            m_dimDragV = v + m_dimGrabV;
            rebuildOverlay();
        }
        return true;
    }
    if (m_pressed && !(e->buttons() & Qt::LeftButton))
        m_pressed = false;   // its release went elsewhere (a value box): no drag from it
    if (m_pressed && (m_tool == Tool::Select || m_tool == Tool::Dimension) && m_pressHit.kind == Kind::Dimension &&
        (e->position() - m_pressAt).manhattanLength() > 4 && onPlane) {
        // As Fusion: a dimension drags by its value (its line follows).
        const sk::Sketch* s = shown();
        double u0, v0;
        if (s && toSketch(m_pressAt, u0, v0))
            for (const sk::Dimension& d : s->dimensions)
                if (d.id == m_pressHit.id) {
                    double au, av;
                    dimensionAnchor(*s, d, au, av);
                    m_dimDrag = d.id;
                    m_dimGrabU = au - u0;
                    m_dimGrabV = av - v0;
                    m_dimDragU = u + m_dimGrabU;
                    m_dimDragV = v + m_dimGrabV;
                    rebuildOverlay();
                    return true;
                }
    }
    if (m_pressed && m_tool == Tool::Select && (e->position() - m_pressAt).manhattanLength() > 4 && onPlane) {
        if (m_pressHit.kind == Kind::Point || m_pressHit.kind == Kind::Curve || m_pressHit.kind == Kind::Text) {
            double u0, v0;
            toSketch(m_pressAt, u0, v0);
            startDrag(m_pressHit, u0, v0);
            updateDrag(u, v);
            return true;
        }
        if (m_pressHit.kind == Kind::None) {
            m_boxing = true;
            rebuildOverlay();
            return true;
        }
    }
    if (m_boxing) {
        rebuildOverlay();
        return true;
    }
    if (!drawing() && !m_arcFromChain) {
        const Hit h = hitTest(e->position());
        // Any tool's cursor mark (and a dimension being placed) follows every move, not only
        // changes of what's under the cursor.
        const bool follows = m_tool != Tool::Select;
        updateTracking(e->position());
        if (h.id != m_hover.id || follows) {
            // A constraint's mark: what it is, and why it's dimmed or red.
            if (h.kind == Kind::Constraint && h.id != m_hover.id)
                emit status(describeConstraint(h.id));
            m_hover = h;
        }
        rebuildOverlay();
        return true;
    }
    // A drawing tool: where the click would land, through the snap pipeline.
    std::set<std::string> ignore(m_chainIgnore.begin(), m_chainIgnore.end());
    m_hoverSnap = snapAt(e->position(), ignore);
    updateTracking(e->position());
    rebuildOverlay();
    return true;
}

void SketchEditor::cursorMoved(QPointF pos)
{
    if (!m_haveCursor && m_tool == Tool::Select)
        return;
    // As a move of the mouse there (no button: the view has it): the hover, the snap and what
    // is being drawn follow it, and the tool's mark.
    QMouseEvent ev(QEvent::MouseMove, pos, m_viewport->view()->mapToGlobal(pos), Qt::NoButton, Qt::NoButton,
                   QGuiApplication::keyboardModifiers());
    if (!m_pressed)
        mouseMove(&ev);
    m_cursor = pos;
    m_haveCursor = true;
    rebuildOverlay();
}

bool SketchEditor::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return e->button() == Qt::RightButton;
    if (m_cmdDragging) {   // Free Move: the drag set the values; the dialog's OK makes it
        m_cmdDragging = false;
        m_pressed = false;
        rebuildOverlay();
        return true;
    }
    if (m_trimming) {
        m_trimming = false;
        m_pressed = false;
        Json makes = Json::array();
        const double reach = 6 * pixelSize(e->position());
        for (const auto& [id, u, v] : m_trimHits)
            makes.push_back({{"type", "trim"}, {"at", Json::array({u, v})}, {"reach", reach}});
        m_trimHits.clear();
        m_trimPath.clear();
        if (!makes.empty())
            apply({{"make", makes}}, tr("Trim"));   // all of them: one undo step
        rebuildOverlay();
        return true;
    }
    const bool wasPressed = m_pressed;
    m_pressed = false;
    if (!m_dimDrag.empty() && !m_dimHeld) {
        const std::string id = m_dimDrag;
        // Stored relative to what it measures (it follows the geometry), else where it is.
        Json place = {{"at", Json::array({m_dimDragU, m_dimDragV})}};
        if (const sk::Sketch* s = shown())
            for (const sk::Dimension& d : s->dimensions) {
                DimFrame f;
                if (d.id == id && dimensionFrame(*s, d, f))
                    place = {{"off", f.offset(m_dimDragU, m_dimDragV)}, {"at", nullptr}};
            }
        // Committed, and held where it was let go until the result that has it arrives (the
        // data drawn till then is the old one: the value would jump back for a few frames).
        if (apply({{"patch", {{id, place}}}}, tr("Move dimension")))
            m_dimHeld = true;
        else
            m_dimDrag.clear();
        rebuildOverlay();
        return true;
    }
    if (m_dragging) {
        endDrag();
        return true;
    }
    if (!wasPressed)
        return true;
    if (m_boxing) {
        m_boxing = false;
        // Left to right: entirely inside. Right to left: touching. (Fusion's rule.)
        const sk::Sketch* s = shown();
        double u0, v0, u1, v1;
        if (s && toSketch(m_pressAt, u0, v0) && toSketch(e->position(), u1, v1)) {
            const bool crossing = e->position().x() < m_pressAt.x();
            const double lo[2] = {std::min(u0, u1), std::min(v0, v1)}, hi[2] = {std::max(u0, u1), std::max(v0, v1)};
            auto inside = [&](double x, double y) { return x >= lo[0] && x <= hi[0] && y >= lo[1] && y <= hi[1]; };
            if (!(e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)))
                m_selection.clear();
            for (const sk::Point& p : s->points)
                if (!s->isBuiltin(p.id) && inside(p.x, p.y))
                    m_selection.insert(p.id);
            for (const sk::Curve& c : s->curves) {
                if (s->isBuiltin(c.id))
                    continue;
                // Sample it: all samples inside (window) or any (crossing).
                int in = 0, n = 0;
                auto sample = [&](double x, double y) {
                    ++n;
                    in += inside(x, y);
                };
                try {
                    const auto pts = sk::sampleCurve(*s, c, 48);
                    if (c.type == sk::CurveType::Line)
                        for (int k = 0; k <= 16; ++k)
                            sample(pts[0][0] + (pts[1][0] - pts[0][0]) * k / 16, pts[0][1] + (pts[1][1] - pts[0][1]) * k / 16);
                    else
                        for (const auto& p : pts)
                            sample(p[0], p[1]);
                } catch (const std::exception&) {
                }
                if (crossing ? in > 0 : in == n)
                    m_selection.insert(c.id);
            }
            for (const auto& t : m_texts) {
                const sk::Point* a = s->point(t.anchor);
                if (!a)
                    continue;
                const double x0 = a->x + t.lo[0], y0 = a->y + t.lo[1], x1 = a->x + t.hi[0], y1 = a->y + t.hi[1];
                const int in = inside(x0, y0) + inside(x1, y0) + inside(x1, y1) + inside(x0, y1);
                if (crossing ? in > 0 : in == 4)
                    m_selection.insert(t.id);
            }
        }
        rebuildOverlay();
        return true;
    }
    if (m_arcFromChain) {
        m_arcFromChain = false;
        if ((e->position() - m_pressAt).manhattanLength() > 4) {
            chainArcTo(e->position());
            return true;
        }
    }
    // A shape drawn by press-drag-release: let go 24 px or more from the press, its second point;
    // dragged back closer, the first point only (its value boxes open, as after a click).
    if (std::exchange(m_drawDragArmed, false) && std::exchange(m_drawDragging, false) &&
        (QLineF(e->position(), m_pressAt).length() < kDrawDragPx || m_clicks.size() != 1)) {
        rebuildOverlay();
        return true;
    }
    // Clicked with other modifiers than the cursor last moved with (Alt pressed, then a click):
    // where it lands by these.
    if (e->modifiers() != m_mods) {
        m_mods = e->modifiers();
        if (drawing()) {
            std::set<std::string> ignore(m_chainIgnore.begin(), m_chainIgnore.end());
            m_hoverSnap = snapAt(e->position(), ignore);
        }
    }
    // The line tool with the arc modifier (Ctrl) held: this segment is a tangent arc off the chain's end.
    if (arcMode() && arcHeld() && (e->position() - m_pressAt).manhattanLength() <= 4) {
        chainArcTo(e->position());
        rebuildOverlay();
        return true;
    }
    Hit h = hitTest(e->position());
    if (typing() && h.kind == Kind::Dimension) {
        const QString name = parameterOf(h.id);
        if (!name.isEmpty()) {
            m_typed[m_typedField] += name;   // "d24", then typed on: "d24*2"
            rebuildOverlay();
        }
        return true;
    }
    if ((m_tool == Tool::Trim || m_tool == Tool::Extend || m_tool == Tool::Break) && h.kind == Kind::Point) {
        // These take a curve: a click by its end (where extending is natural) means the curve.
        std::set<std::string> points;
        if (const sk::Sketch* s = shown())
            for (const sk::Point& p : s->points)
                points.insert(p.id);
        h = hitTest(e->position(), points);
    }
    switch (m_tool) {
    case Tool::Fillet:
    case Tool::Trim:
    case Tool::Mirror:
    case Tool::Extend:
    case Tool::Break:
    case Tool::CircularPattern:
    case Tool::RectangularPattern:
    case Tool::Offset:
    case Tool::Move:
    case Tool::Copy:
    case Tool::Rotate:
    case Tool::Scale:
    case Tool::Text:
    case Tool::Project:
    case Tool::TangentCircle:
    case Tool::TangentCircle2:
    case Tool::Chamfer:
    case Tool::Intersect:
        pickClick(h, e->position());
        rebuildOverlay();
        return true;
    case Tool::TangentArc:
        if (m_tangentFrom.empty()) {
            pickClick(h, e->position());
            rebuildOverlay();
            return true;
        }
        finishClick(e->position());
        return true;
    case Tool::Select:
        if (h.kind == Kind::None) {
            if (!(e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)))
                m_selection.clear();
        } else if (e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) {
            if (!m_selection.erase(h.id))
                m_selection.insert(h.id);
        } else {
            m_selection = {h.id};
        }
        rebuildOverlay();
        break;
    case Tool::Dimension:
        dimensionPick(h, e->position());
        break;
    case Tool::PathLength:
        if (h.kind == Kind::Curve) {
            auto it = std::find_if(m_picks.begin(), m_picks.end(), [&](const Hit& p) { return p.id == h.id; });
            if (it == m_picks.end())
                m_picks.push_back(h);
            else
                m_picks.erase(it);
            rebuildOverlay();
        } else if (h.kind == Kind::None && !m_picks.empty()) {
            placeDimension(e->position());
        }
        break;
    case Tool::Pierce:
        piercePick(h, e->position());
        rebuildOverlay();
        break;
    default:
        if (m_tool >= Tool::Coincident)
            constraintPick(h);
        else
            finishClick(e->position());
        break;
    }
    return true;
}

bool SketchEditor::mouseDoubleClick(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    const Hit h = hitTest(e->position());
    if (h.kind == Kind::Dimension) {
        editDimension(h.id, e->position());
        return true;
    }
    if (h.kind == Kind::Text && m_tool == Tool::Select) {
        editTextDialog(h.id);
        return true;
    }
    if (m_tool == Tool::Line) {   // a double-click ends the chain
        resetTool();
        return true;
    }
    if (m_tool == Tool::Spline || m_tool == Tool::FitSpline) {
        finishSpline();
        return true;
    }
    return true;
}

bool SketchEditor::keyPress(QKeyEvent* e)
{
    if (m_panel && e->key() == Qt::Key_Escape) {
        setTool(Tool::Select);
        return true;
    }
    // Tab: the dialog's next selection (Mirror: from the objects to the mirror line).
    if (m_panel && (e->key() == Qt::Key_Tab || e->key() == Qt::Key_Backtab)) {
        if (m_panel->nextSelection(e->key() == Qt::Key_Backtab || (e->modifiers() & Qt::ShiftModifier)))
            rebuildOverlay();
        return true;
    }
    if (m_panel && (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)) {
        commandOk();
        return true;
    }
    // Alt (snapping off), Ctrl (the line tool's tangent arc), Shift (midpoints only): the snap and
    // the preview follow at once.
    if (e->key() == Qt::Key_Control || e->key() == Qt::Key_Shift || e->key() == Qt::Key_Alt) {
        Qt::KeyboardModifiers mods = e->modifiers();
        mods |= e->key() == Qt::Key_Control ? Qt::ControlModifier : e->key() == Qt::Key_Alt ? Qt::AltModifier : Qt::ShiftModifier;
        modifiersChanged(mods);
        return drawing();
    }
    // Offset's dialog open: a number typed in the view goes to its distance (as Fusion's box).
    if (m_panel && m_tool == Tool::Offset && m_cmdD1 && !m_cmdD1->hasFocus() &&
        !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) && e->text().size() == 1 &&
        (e->text()[0].isDigit() || e->text()[0] == '.' || e->text()[0] == '-')) {
        m_cmdD1->setFocus();
        m_cmdD1->selectAll();
        m_cmdD1->insert(e->text());
        return true;
    }
    if (typing()) {
        const int k = e->key();
        if (k == Qt::Key_Tab || k == Qt::Key_Backtab) {
            if (typedFields() == 2)
                m_typedField = 1 - m_typedField;
            rebuildOverlay();
            return true;
        }
        if (k == Qt::Key_Backspace && !m_typed[m_typedField].isEmpty()) {
            m_typed[m_typedField].chop(1);
            m_typedError[m_typedField].clear();
            rebuildOverlay();
            return true;
        }
        if ((k == Qt::Key_Return || k == Qt::Key_Enter) && anyTyped()) {
            finishClick(m_cursor);   // placed by the typed values (the cursor gives the rest)
            rebuildOverlay();
            return true;
        }
        if (k == Qt::Key_Escape && anyTyped()) {
            clearTyped();
            rebuildOverlay();
            return true;
        }
        if (!(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) && takesTypedChar(e->text())) {
            m_typed[m_typedField] += e->text();
            m_typedError[m_typedField].clear();
            rebuildOverlay();
            return true;
        }
    }
    if (m_runCommand && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) && e->key() != Qt::Key_Shift &&
        e->key() != Qt::Key_Control && e->key() != Qt::Key_Alt && !e->text().isEmpty()) {
        const QKeySequence seq(int(e->modifiers() & Qt::ShiftModifier) | e->key());
        if (m_runCommand(seq))
            return true;   // (its shortcut didn't take the key: the command runs all the same)
    }
    switch (e->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (m_tool == Tool::Spline || m_tool == Tool::FitSpline) {
            finishSpline();
            return true;
        }
        return false;
    case Qt::Key_Escape:
        // A level at a time (backOut); with nothing left, a second Esc within 0.4 s finishes the
        // sketch (SolidCraft's), and an empty one is deleted.
        if (backOut(true)) {
            m_idleEsc.invalidate();
            return true;
        }
        if (m_idleEsc.isValid() && m_idleEsc.elapsed() < 400) {
            m_idleEsc.invalidate();
            const bool blank = isBlank();
            // (Queued: the editor goes with it.)
            QTimer::singleShot(0, this, [this, blank] {
                if (blank)
                    emit blankFinished();
                else
                    emit finished();
            });
            return true;
        }
        m_idleEsc.start();
        emit status(tr("Esc again to finish the sketch"));
        return true;
    case Qt::Key_Delete:
    case Qt::Key_Backspace:
        // A spline being clicked out: its last point taken back.
        if (e->key() == Qt::Key_Backspace && (m_tool == Tool::Spline || m_tool == Tool::FitSpline) && !m_clicks.empty()) {
            m_clicks.pop_back();
            rebuildOverlay();
            return true;
        }
        deleteSelection();
        return true;
    default: return false;
    }
}

} // namespace cc::ui
