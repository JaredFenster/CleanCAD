#include "cc/ui/JointJog.h"
#include "cc/ui/DocumentUnits.h"

#include "cc/doc/Assembly.h"
#include "cc/render/ViewWindow.h"
#include "cc/render/Viewport.h"
#include "cc/ui/FeatureDialog.h"
#include "cc/ui/KeyBindings.h"
#include "cc/ui/Theme.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFont>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QTimer>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>

namespace cc::ui {

namespace as = cc::assembly;
using cc::doc::Json;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr float kRingPx = 35.f;     // a ring's radius on screen (70 px across)
constexpr float kArrowPx = 62.f;    // an arrow's length on screen
constexpr int kRingSegments = 64;
constexpr float kInnerRing = 0.7f;  // a second rotation's ring, inside the first
constexpr double kAngleStep = 5.0 * kPi / 180.0, kAngleFree = 0.1 * kPi / 180.0;

QVector3D q3(const as::Vec3& v)
{
    return QVector3D(float(v.x()), float(v.y()), float(v.z()));
}

double distToSegment(QPointF p, QPointF a, QPointF b)
{
    const QPointF ab = b - a;
    const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
    double t = len2 > 0 ? ((p.x() - a.x()) * ab.x() + (p.y() - a.y()) * ab.y()) / len2 : 0;
    t = std::clamp(t, 0.0, 1.0);
    const QPointF q = a + ab * t;
    return std::hypot(q.x() - p.x(), q.y() - p.y());
}

// The joint's pose inputs as they stand now: the live solver's if there is one for this assembly, else as solved.
struct Now {
    as::Xform poseA;
    std::array<double, as::kMaxDof> q{};
};
Now nowOf(const cc::doc::Assembly& a, const cc::doc::LiveAssembly* live, int j)
{
    const as::Joint& J = a.model.joints[size_t(j)];
    Now n;
    if (live) {
        n.poseA = live->pose(J.a);
        for (int k = 0; k < as::dofCount(J.type); ++k)
            n.q[size_t(k)] = live->solver().value(j, k);
    } else {
        n.poseA = J.a >= 0 && size_t(J.a) < a.poses.size() ? a.poses[size_t(J.a)] : as::Xform();
        if (size_t(j) < a.values.size())
            n.q = a.values[size_t(j)];
    }
    return n;
}

bool inLimits(double t, const std::optional<double>& lo, const std::optional<double>& hi)
{
    // t on the ring (any turn of it): within the limits at some whole turn.
    if (!lo && !hi)
        return true;
    if (lo && hi && *hi - *lo >= 2 * kPi - 1e-9)
        return true;
    for (int k = -3; k <= 3; ++k) {
        const double v = t + 2 * kPi * k;
        if ((!lo || v >= *lo - 1e-9) && (!hi || v <= *hi + 1e-9))
            return true;
    }
    return false;
}

} // namespace

std::vector<std::pair<std::string, QVector3D>> jointOrigins(const cc::doc::RegenResult& r, const cc::doc::LiveAssembly* live)
{
    std::vector<std::pair<std::string, QVector3D>> out;
    if (!r.assembly)
        return out;
    const cc::doc::Assembly& a = *r.assembly;
    for (size_t j = 0; j < a.joints.size() && j < a.model.joints.size(); ++j) {
        const as::Joint& J = a.model.joints[j];
        if (J.type == as::JointType::Rigid)
            continue;
        const Now n = nowOf(a, live, int(j));
        const as::Xform placed = n.poseA * J.frameA * as::jointMotion(J.type, n.q.data(), J.middle);
        out.emplace_back(a.joints[j].key, q3(placed.p));
    }
    return out;
}

JointJog::JointJog(Host host) : QObject(host.viewport), m_host(std::move(host))
{
    m_host.viewport->view()->addHudInput(this);
    m_host.viewport->view()->installEventFilter(this);
}

bool JointJog::eventFilter(QObject* watched, QEvent* e)
{
    if (!m_box || !m_box->isVisible() || watched != m_host.viewport->view())
        return false;
    // While a value's being typed, the view's keys are the box's (the view may have the focus: the click that opened it),
    // and a press anywhere in the view leaves it.
    switch (e->type()) {
    case QEvent::ShortcutOverride:
        e->accept();
        return true;
    case QEvent::KeyPress:
    case QEvent::KeyRelease:
        m_box->setFocus();
        QCoreApplication::sendEvent(m_box, e);
        return true;
    case QEvent::MouseButtonPress:
        closeBox();
        return false;
    default:
        return false;
    }
}

JointJog::~JointJog()
{
    if (m_host.viewport && m_host.viewport->view()) {
        m_host.viewport->view()->removeHudInput(this);
        m_host.viewport->view()->setJogOverlay({});
    }
}

cc::doc::LiveAssembly* JointJog::live() const
{
    const auto doc = m_host.document();
    return doc ? doc->assembly() : nullptr;
}

int JointJog::jointIndex(const cc::doc::Assembly& a) const
{
    for (size_t j = 0; j < a.joints.size(); ++j)
        if (a.joints[j].key == m_key)
            return int(j);
    return -1;
}

std::string JointJog::label() const
{
    return "Jog " + (m_name.empty() ? m_key : m_name);
}

void JointJog::show(const std::string& key, bool on)
{
    if (key == m_key && on == m_on)
        return refresh();   // (a drag goes on: its hover kept)
    if (m_drag && (key != m_key || !on))
        m_drag.reset();   // (what's shown changed under a drag: it stays where it got to, pending as any move)
    if (key != m_key || !on)
        closeBox();
    m_key = key;
    m_on = on;
    m_hover = {};
    refresh();
}

double JointJog::halfViewHeight() const
{
    const cc::render::Camera& cam = m_host.viewport->camera();
    const auto [constant, perDepth] = cam.worldPerPixel();
    const double perPixel = double(constant) + double(perDepth) * double(cam.distance());
    return std::max(1e-3, perPixel * double(cam.viewport().height()) / 2);
}

double JointJog::slideStep() const
{
    return dragStep(halfViewHeight());
}

void JointJog::refresh()
{
    if (m_refreshing || m_driving)
        return;
    m_refreshing = true;
    struct Done {
        bool& f;
        ~Done() { f = false; }
    } done{m_refreshing};
    auto* view = m_host.viewport->view();
    const auto r = m_host.last ? m_host.last() : nullptr;
    const auto doc = m_host.document ? m_host.document() : nullptr;
    const bool wasShown = !m_handles.empty();
    std::vector<bool> wasSeen;
    for (const Handle& h : m_handles)
        wasSeen.push_back(h.knobSeen);
    m_handles.clear();
    std::vector<double> drawnSig = std::move(m_drawnSig);
    m_drawnSig.clear();   // (kept only when it's drawn again below, or found the same)
    if (!m_on || m_key.empty() || !r || !r->assembly || !doc) {
        if (wasShown || !m_on)
            view->setJogOverlay({});
        if (m_box && m_box->isVisible())
            closeBox();
        if (wasShown)
            view->unsetCursor();
        return;
    }
    const cc::doc::Assembly& a = *r->assembly;
    const int j = jointIndex(a);
    if (j < 0 || size_t(j) >= a.model.joints.size() || a.model.joints[size_t(j)].type == as::JointType::Rigid || a.model.joints[size_t(j)].locked) {
        view->setJogOverlay({});
        closeBox();
        m_drag.reset();
        if (wasShown)
            view->unsetCursor();
        return;
    }
    const as::Joint& J = a.model.joints[size_t(j)];
    const cc::doc::LiveAssembly* lv = doc->liveFor(r->assembly.get());
    const Now n = nowOf(a, lv, j);
    const as::Xform placed = n.poseA * J.frameA;
    const auto axes = as::jointAxes(J.type, placed, n.q.data(), J.middle);
    const auto names = cc::doc::jointValueNames(J.type);
    m_feature = a.joints[size_t(j)].feature;
    m_type = as::jointTypeName(J.type);
    m_name.clear();
    if (const auto f = r->definition ? r->definition->feature(m_feature) : nullptr)
        m_name = f->name;
    m_at = q3((placed * as::jointMotion(J.type, n.q.data(), J.middle)).p);
    if (!view->toPixels(m_at, m_atPx)) {
        view->setJogOverlay({});
        return;
    }
    // World mm per logical px at the origin, from the screen's own sideways direction there.
    const cc::render::Camera& cam = m_host.viewport->camera();
    const QVector3D fwd = cam.forward();
    QVector3D side = QVector3D::crossProduct(fwd, cam.up());
    if (side.lengthSquared() < 1e-12f)
        side = QVector3D(1, 0, 0);
    side.normalize();
    QPointF ps;
    view->toPixels(m_at + side, ps);
    const double pxPerMm = std::hypot(ps.x() - m_atPx.x(), ps.y() - m_atPx.y());
    if (pxPerMm <= 1e-9)
        return;
    const auto& tk = theme::pal();
    const bool ball = J.type == as::JointType::Ball;
    const as::JointState state = lv ? lv->solver().jointState(j) : (size_t(j) < a.states.size() ? a.states[size_t(j)] : as::JointState{});
    for (const as::DofAxis& d : axes) {
        Handle h;
        h.dof = d.dof;
        h.angle = d.angle;
        h.name = size_t(d.dof) < names.size() ? names[size_t(d.dof)] : std::string();
        h.axis = q3(d.axis).normalized();
        h.u = q3(d.u).normalized();
        h.v = q3(d.v).normalized();
        h.zero = q3(d.origin);
        h.centre = d.angle ? q3(d.origin) : m_at;
        h.value = n.q[size_t(d.dof)];
        h.min = J.limits[size_t(d.dof)].min;
        h.max = J.limits[size_t(d.dof)].max;
        h.atLimit = state.atLimit[size_t(d.dof)] || (h.min && h.value <= *h.min + 1e-9) || (h.max && h.value >= *h.max - 1e-9);
        // A second rotation (an angle or tangent mate's, about the tilted / round face's axis) a smaller ring inside the
        // first: the two stand at one centre and would cross knob on knob.
        const bool inner = d.angle && h.name == "rotation2";
        h.size = float((d.angle ? kRingPx * (inner ? kInnerRing : 1.f) : kArrowPx) / pxPerMm);
        h.tint = tk.manipulator;
        if (ball) {
            // Each ring faintly in its axis' colour: yaw about z, pitch about y, roll about x.
            const QColor ax = d.dof == 0 ? tk.axisZ : d.dof == 1 ? tk.axisY : tk.axisX;
            h.tint = theme::mixed(tk.manipulator, ax, 0.35);
        } else if (!d.angle && h.name.size() == 6 && h.name.rfind("slide", 0) == 0) {
            // Several slides (planar's two, a mate's three) from one point: each arrow faintly in its axis' colour (slide1
            // along the joint's x, slide2 its y, slide3 its z), told apart as a triad's.
            const QColor ax = h.name[5] == '1' ? tk.axisX : h.name[5] == '2' ? tk.axisY : tk.axisZ;
            h.tint = theme::mixed(tk.manipulator, ax, 0.45);
        }
        view->toPixels(h.centre, h.centrePx);
        if (d.angle) {
            const float c = float(std::cos(h.value)), s = float(std::sin(h.value));
            const QVector3D knob = h.centre + (h.u * c + h.v * s) * h.size;
            h.knobOnScreen = view->toPixels(knob, h.knobPx);
            h.path.reserve(kRingSegments + 1);
            for (int k = 0; k <= kRingSegments; ++k) {
                const double t = 2 * kPi * k / kRingSegments;
                QPointF p;
                view->toPixels(h.centre + (h.u * float(std::cos(t)) + h.v * float(std::sin(t))) * h.size, p);
                h.path.push_back(p);
            }
        } else {
            const QVector3D tip = h.centre + h.axis * h.size;
            h.knobOnScreen = view->toPixels(tip, h.knobPx);
            h.path = {h.centrePx, h.knobPx};
        }
        m_handles.push_back(std::move(h));
    }
    // Keyboard equivalents of the handles target the joint selected now. The same drive path enforces locks, limits,
    // links and closed loops, and leaves the result pending until Capture Position, just like a mouse jog.
    if (auto* bindings = KeyBindings::instance(this))
        for (const auto& handle : m_handles)
            for (int step : {-1, 0, 1}) {
                const QString name = QString::fromStdString(handle.name);
                const QString id = "jog/" + name + (step < 0 ? "/decrease" : step > 0 ? "/increase" : "/value");
                if (const auto* registered = bindings->entry(id); registered && registered->run) continue;
                const QPointer<JointJog> self(this);
                const std::string dof = handle.name;
                const auto index = [self, dof] {
                    if (!self || self->m_drag) return -1;
                    for (size_t i = 0; i < self->m_handles.size(); ++i)
                        if (self->m_handles[i].name == dof) return int(i);
                    return -1;
                };
                KeyBindings::Entry e;
                e.id = id; e.category = tr("Selected joint jog"); e.context = "context"; e.takesValue = true;
                e.label = (step < 0 ? tr("Decrease joint %1") : step > 0 ? tr("Increase joint %1") : tr("Focus / set joint %1")).arg(name);
                e.available = [index] { return index() >= 0; };
                e.run = [self, index, step](const QString& value) {
                    const int i = index();
                    if (i < 0) return;
                    const auto h = self->m_handles[size_t(i)];
                    QString target = value;
                    if (step) {
                        bool ok = false;
                        double amount = value.toDouble(&ok);
                        if (value.isEmpty()) { amount = h.angle ? 5 : self->slideStep(); ok = true; }
                        if (!ok || !std::isfinite(amount) || amount <= 0) {
                            if (self->m_host.status) self->m_host.status(tr("Use a positive jog step in degrees or mm."));
                            return;
                        }
                        target = QString::number((h.angle ? h.value * 180 / kPi : h.value) + step * amount, 'g', 15);
                    }
                    self->openBox(i);
                    if (!target.isEmpty()) { self->m_box->setText(target); self->applyBox(); }
                };
                bindings->add(std::move(e));
            }
    // Nothing that shows has changed since it was last drawn (the same pose, camera, scene, hover): the overlay stands as
    // it is. (Many callers refresh on every event; the fade's raycasts are then done once a change, not once a call.)
    if (!drawnSig.empty() && wasSeen.size() == m_handles.size() && signature() == drawnSig) {
        for (size_t i = 0; i < m_handles.size(); ++i)
            m_handles[i].knobSeen = wasSeen[i];
        m_drawnSig = std::move(drawnSig);
        return;
    }
    draw();
}

std::vector<double> JointJog::signature() const
{
    std::vector<double> s;
    s.reserve(64 + 24 * m_handles.size());
    auto v = [&](const QVector3D& p) { s.insert(s.end(), {p.x(), p.y(), p.z()}); };
    const cc::render::Camera& cam = m_host.viewport->camera();
    const QMatrix4x4 view = cam.view(), proj = cam.projectionMatrix(1.f);
    for (int i = 0; i < 16; ++i)
        s.insert(s.end(), {view.constData()[i], proj.constData()[i]});
    const auto vp = cam.viewport();
    s.insert(s.end(), {double(vp.width()), double(vp.height())});
    // What can hide it: each object's mesh, place and visibility (the scene's version bumps on much else, every frame).
    uint64_t hash = 1469598103934665603ull;
    auto mix = [&](const void* data, size_t n) {
        for (size_t i = 0; i < n; ++i)
            hash = (hash ^ static_cast<const unsigned char*>(data)[i]) * 1099511628211ull;
    };
    for (const auto& obj : m_host.viewport->scene().objects()) {
        const void* mesh = obj.mesh.get();
        const unsigned char flags = (obj.visible ? 1 : 0) | (obj.pickable ? 2 : 0) | (obj.occludes ? 4 : 0);
        mix(&mesh, sizeof mesh);
        mix(&flags, 1);
        mix(obj.transform.constData(), 16 * sizeof(float));
    }
    s.insert(s.end(), {double(hash >> 32), double(hash & 0xffffffffu)});
    const auto& tk = theme::pal();
    for (const QColor& c : {tk.manipulator, tk.hot, tk.sketchHalo, tk.labelChip, tk.labelText, tk.pointFill})
        s.push_back(double(c.rgba()));
    s.insert(s.end(), {double(m_hover.handle), double(int(m_hover.part)), m_drag ? double(m_drag->handle) : -2.0,
                       m_drag && m_drag->limited ? 1.0 : 0.0, m_box && m_box->isVisible() ? double(m_boxHandle) : -2.0});
    v(m_at);
    for (const Handle& h : m_handles) {
        v(h.centre);
        v(h.axis);
        v(h.u);
        s.insert(s.end(), {double(h.size), h.value, h.atLimit ? 1.0 : 0.0, h.min ? *h.min : 1e300, h.max ? *h.max : 1e300,
                           double(h.tint.rgba())});
    }
    return s;
}

void JointJog::draw()
{
    auto* view = m_host.viewport->view();
    if (m_handles.empty()) {
        view->setJogOverlay({});
        return;
    }
    const auto& tk = theme::pal();
    const auto& scene = m_host.viewport->scene();
    const auto& cam = m_host.viewport->camera();
    cc::render::Overlay o;
    QElapsedTimer clock;
    clock.start();
    qint64 fadeNs = 0;
    m_fadeSamples = m_fadeHidden = 0;
    ++m_draws;
    const float slack = 0.5f + 0.04f * m_handles.front().size;
    auto seen = [&](const QVector3D& p) {
        const qint64 t0 = clock.nsecsElapsed();
        const bool s = scene.seen(cam, p, slack);
        fadeNs += clock.nsecsElapsed() - t0;
        ++m_fadeSamples;
        m_fadeHidden += s ? 0 : 1;
        return s;
    };
    const QColor halo = tk.sketchHalo;
    // A line of the gizmo: a thin core on a halo; where the model hides it faint (45 %) and thinner, as highlights are.
    // Every halo goes under every core (a crossing ring isn't cut by another's halo), the faint extras between.
    std::vector<cc::render::OverlayLine> halos, extras, cores;
    auto stroke = [&](const QVector3D& a, const QVector3D& b, const QColor& core, float width, double strength, bool hidden) {
        const double alpha = strength * (hidden ? 0.45 : 1.0);
        const float w = hidden ? std::max(1.f, 0.7f * width) : width;
        halos.push_back({a, b, theme::withAlpha(halo, halo.alphaF() * alpha), w + 2.f});
        cores.push_back({a, b, theme::withAlpha(core, core.alphaF() * alpha), w});
    };
    for (size_t i = 0; i < m_handles.size(); ++i) {
        const Handle& h = m_handles[i];
        const bool hot = (m_hover.handle == int(i) && m_hover.part != Part::None) || (m_drag && m_drag->handle == int(i));
        const QColor core = h.tint;
        const QColor knobColour = hot ? tk.hot : tk.manipulator;
        if (h.angle) {
            const bool limited = h.min || h.max;
            for (int k = 0; k < kRingSegments; ++k) {
                const double t0 = 2 * kPi * k / kRingSegments, t1 = 2 * kPi * (k + 1) / kRingSegments, tm = (t0 + t1) / 2;
                const QVector3D a = h.centre + (h.u * float(std::cos(t0)) + h.v * float(std::sin(t0))) * h.size;
                const QVector3D b = h.centre + (h.u * float(std::cos(t1)) + h.v * float(std::sin(t1))) * h.size;
                const QVector3D m = h.centre + (h.u * float(std::cos(tm)) + h.v * float(std::sin(tm))) * h.size;
                const bool allowed = !limited || inLimits(tm, h.min, h.max);
                stroke(a, b, hot ? theme::mixed(core, tk.hot, 0.35) : core, 1.5f, allowed ? 1.0 : 0.3, !seen(m));
            }
            // A tick across the ring at each limit.
            for (const auto& lim : {h.min, h.max})
                if (lim && !(h.min && h.max && *h.max - *h.min >= 2 * kPi - 1e-9)) {
                    const QVector3D dir = h.u * float(std::cos(*lim)) + h.v * float(std::sin(*lim));
                    const QVector3D p = h.centre + dir * h.size;
                    stroke(p - dir * (h.size * 0.16f), p + dir * (h.size * 0.16f), core, 2.f, 1.0, !seen(p));
                }
            if (hot) {   // the spoke to the knob while it's held or hovered
                const QVector3D knob = h.centre + (h.u * float(std::cos(h.value)) + h.v * float(std::sin(h.value))) * h.size;
                extras.push_back({h.centre, knob, theme::withAlpha(knobColour, 0.55), 1.f, true});
            }
        } else {
            const QVector3D tip = h.centre + h.axis * h.size;
            const bool hidden = !seen(h.centre + h.axis * (h.size * 0.5f));
            stroke(h.centre, tip, hot ? theme::mixed(core, tk.hot, 0.35) : core, 1.5f, 1.0, hidden);
            // Its limits: a faint track along the line between them, a bar at each.
            const QVector3D across = [&] {
                QVector3D s = QVector3D::crossProduct(h.axis, cam.forward());
                if (s.lengthSquared() < 1e-10f)
                    s = h.u;
                return s.normalized();
            }();
            if (h.min || h.max) {
                const QVector3D lo = h.min ? h.zero + h.axis * float(*h.min) : h.centre;
                const QVector3D hi = h.max ? h.zero + h.axis * float(*h.max) : h.centre;
                extras.push_back({lo, hi, theme::withAlpha(core, 0.35), 1.f, true});
                for (const auto& lim : {h.min, h.max})
                    if (lim) {
                        const QVector3D p = h.zero + h.axis * float(*lim);
                        stroke(p - across * (h.size * 0.1f), p + across * (h.size * 0.1f), core, 2.f, 1.0, !seen(p));
                    }
            }
            // A small arrowhead past the knob: which way is +.
            const float head = h.size * 0.16f;
            o.triangles.push_back({tip + h.axis * (head * 1.6f), tip + h.axis * (head * 0.5f) + across * (head * 0.5f),
                                   tip + h.axis * (head * 0.5f) - across * (head * 0.5f), theme::withAlpha(core, hidden ? 0.45 : 1.0)});
        }
    }
    o.lines = std::move(halos);
    o.lines.insert(o.lines.end(), extras.begin(), extras.end());
    o.lines.insert(o.lines.end(), cores.begin(), cores.end());
    // The origin (a small dot), then the knobs on top: filled, rimmed, the hot colour (and larger) hovered or held, as Revolve's.
    o.points.push_back({m_at, tk.originRing, 7.f, true, true});
    o.points.push_back({m_at, tk.originFill, 4.f, true, true});
    for (size_t i = 0; i < m_handles.size(); ++i) {
        Handle& h = m_handles[i];
        const bool hot = (m_hover.handle == int(i) && m_hover.part != Part::None) || (m_drag && m_drag->handle == int(i));
        const QVector3D knob = h.angle ? h.centre + (h.u * float(std::cos(h.value)) + h.v * float(std::sin(h.value))) * h.size
                                       : h.centre + h.axis * h.size;
        h.knobSeen = seen(knob);
        const QColor col = theme::withAlpha(hot ? tk.hot : tk.manipulator, h.knobSeen || hot ? 1.0 : 0.6);
        o.points.push_back({knob, col, hot ? 14.f : 11.f, true, true, tk.pointFill, {}, 1.5f});
        // The chip: its value, hovered or dragged ("at limit" under it, in the warning colour).
        if (hot && !(m_box && m_box->isVisible() && m_boxHandle == int(i))) {
            cc::render::OverlayText t;
            t.at = knob;
            t.text = valueText(h);
            t.color = tk.labelText;
            t.background = tk.labelChip;
            t.frame = tk.cardBorder;
            t.offset = QPointF(18, -16);
            t.pad = 6;
            t.padY = 3;
            o.texts.push_back(t);
            if (h.atLimit || (m_drag && m_drag->handle == int(i) && m_drag->limited)) {
                cc::render::OverlayText w = t;
                w.text = tr("at limit");
                w.color = tk.warning;
                w.offset = QPointF(18, 4);
                o.texts.push_back(w);
            }
        }
    }
    view->setJogOverlay(std::move(o));
    m_drawnSig = signature();
    m_drawMs = double(clock.nsecsElapsed()) * 1e-6;
    m_fadeMs = double(fadeNs) * 1e-6;
}

QString JointJog::valueText(const Handle& h) const
{
    if (h.angle)
        return QString::number(h.value * 180.0 / kPi, 'f', 1) + QChar(0x00b0);
    const auto doc = m_host.document();
    const QString unit = doc ? units::length(*doc->definition()) : QStringLiteral("mm");
    const double step = slideStep() / units::factor(unit);
    const int decimals = std::clamp(int(std::ceil(-std::log10(step) - 1e-9)), 1, 6);
    return units::format(h.value, unit, 1, decimals);
}

QRectF JointJog::chipRect(int i) const
{
    if (i < 0 || size_t(i) >= m_handles.size())
        return {};
    QFont f = QApplication::font();
    f.setPointSize(9);
    const QFontMetricsF fm(f);
    const QString text = valueText(m_handles[size_t(i)]);
    const double w = fm.horizontalAdvance(text) + 12, hgt = fm.height() + 6;
    const QPointF c = m_handles[size_t(i)].knobPx + QPointF(18, -16);
    return QRectF(c.x() - w / 2, c.y() - hgt / 2, w, hgt);
}

JointJog::Hit JointJog::hitAt(QPointF p) const
{
    Hit best;
    double bestD = 1e9;
    for (size_t i = 0; i < m_handles.size(); ++i) {
        const Handle& h = m_handles[i];
        if (!h.knobOnScreen)
            continue;
        const double d = std::hypot(p.x() - h.knobPx.x(), p.y() - h.knobPx.y());
        if (d <= 9 && d < bestD)
            bestD = d, best = {int(i), Part::Knob};
    }
    if (best.handle >= 0)
        return best;
    // The chip shown (hovered or dragged) clicks to type a value.
    if (m_hover.handle >= 0 && m_hover.part != Part::None && chipRect(m_hover.handle).contains(p))
        return {m_hover.handle, Part::Chip};
    for (size_t i = 0; i < m_handles.size(); ++i) {
        const Handle& h = m_handles[i];
        for (size_t k = 1; k < h.path.size(); ++k) {
            const double d = distToSegment(p, h.path[k - 1], h.path[k]);
            if (d <= (h.angle ? 5 : 6) && d < bestD)
                bestD = d, best = {int(i), Part::Path};
        }
    }
    return best;
}

bool JointJog::hudContains(QPointF logical) const
{
    if (m_handles.empty() || !m_on)
        return false;
    if (m_drag)
        return true;
    return hitAt(logical).handle >= 0;
}

double JointJog::angleAt(const Drag& d, QPointF logical) const
{
    const Handle& h = d.frozen;
    auto* view = m_host.viewport->view();
    if (d.linear) {
        const QPointF m = logical - d.pressPx;
        return d.lastAngle + (m.x() * d.linearDir.x() + m.y() * d.linearDir.y()) * d.linearScale;   // (lastAngle: at the press)
    }
    QVector3D o, dir;
    m_host.viewport->camera().rayAt(logical * view->devicePixelRatio(), o, dir);
    const float denom = QVector3D::dotProduct(dir, h.axis);
    if (std::abs(denom) > 0.25f) {
        const QVector3D x = o + dir * (QVector3D::dotProduct(h.centre - o, h.axis) / denom) - h.centre;
        return std::atan2(double(QVector3D::dotProduct(x, h.v)), double(QVector3D::dotProduct(x, h.u)));
    }
    // Nearly edge-on: on the ring as it's drawn (the screen's ellipse).
    QPointF pc, pu, pv;
    view->toPixels(h.centre, pc);
    view->toPixels(h.centre + h.u * h.size, pu);
    view->toPixels(h.centre + h.v * h.size, pv);
    const QPointF eu = pu - pc, ev = pv - pc, m = logical - pc;
    const double det = eu.x() * ev.y() - eu.y() * ev.x();
    const double a = (m.x() * ev.y() - m.y() * ev.x()) / det, b = (eu.x() * m.y() - eu.y() * m.x()) / det;
    return std::atan2(b, a);
}

double JointJog::alongAt(const Drag& d, QPointF logical) const
{
    const Handle& h = d.frozen;
    auto* view = m_host.viewport->view();
    if (d.linear) {
        const QPointF m = logical - d.pressPx;
        return (m.x() * d.linearDir.x() + m.y() * d.linearDir.y()) * d.linearScale;
    }
    QVector3D o, dir;
    m_host.viewport->camera().rayAt(logical * view->devicePixelRatio(), o, dir);
    // The point of the arrow's line nearest the ray under the cursor.
    const QVector3D w0 = h.centre - o;
    const double b = QVector3D::dotProduct(h.axis, dir), dd = QVector3D::dotProduct(h.axis, w0), e = QVector3D::dotProduct(dir, w0);
    const double c = QVector3D::dotProduct(dir, dir);
    const double den = c - b * b;
    if (std::abs(den) < 1e-6)
        return 0;
    return (b * e - c * dd) / den;
}

void JointJog::hudPress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return;
    if (m_box && m_box->isVisible())
        closeBox();
    const Hit hit = hitAt(e->position());
    if (hit.handle < 0)
        return;
    if (hit.part == Part::Chip) {
        openBox(hit.handle);
        return;
    }
    cc::doc::LiveAssembly* lv = live();
    if (!lv)
        return;
    refresh();   // (as it stands in the live assembly just now)
    if (size_t(hit.handle) >= m_handles.size())
        return;
    Drag d;
    d.handle = hit.handle;
    d.frozen = m_handles[size_t(hit.handle)];
    d.start = d.frozen.value;
    d.pressPx = e->position();
    d.saved = std::make_unique<as::Solver>(lv->solver());
    lv->markStep();   // (the drag is one pending move: Ctrl+Z takes it back, Capture Position keeps it)
    auto* view = m_host.viewport->view();
    const Handle& h = d.frozen;
    QVector3D o, dir;
    m_host.viewport->camera().rayAt(e->position() * view->devicePixelRatio(), o, dir);
    if (h.angle) {
        // Edge-on so that the ring is a line: along its tangent at the knob, a ring's radius in px a radian.
        QPointF pc, pu, pv;
        view->toPixels(h.centre, pc);
        view->toPixels(h.centre + h.u * h.size, pu);
        view->toPixels(h.centre + h.v * h.size, pv);
        const QPointF eu = pu - pc, ev = pv - pc;
        const double det = eu.x() * ev.y() - eu.y() * ev.x();
        const double scale = std::max(std::hypot(eu.x(), eu.y()), std::hypot(ev.x(), ev.y()));
        if (std::abs(QVector3D::dotProduct(dir, h.axis)) <= 0.25f && std::abs(det) < 0.15 * scale * scale) {
            d.linear = true;
            const QPointF t = eu * -std::sin(h.value) + ev * std::cos(h.value);
            const double len = std::hypot(t.x(), t.y());
            d.linearDir = len > 1e-6 ? t / len : QPointF(1, 0);
            d.linearScale = float(1.0 / std::max(1.0, scale));
            d.lastAngle = h.value;
        } else {
            d.lastAngle = angleAt(d, e->position());
        }
    } else {
        QPointF pt;
        view->toPixels(h.centre + h.axis * h.size, pt);
        const QPointF ad = pt - h.centrePx;
        const double len = std::hypot(ad.x(), ad.y());
        if (len < 8) {   // the arrow points at the eye: up the screen is +
            d.linear = true;
            d.linearDir = QPointF(0, -1);
            d.linearScale = float(h.size / kArrowPx);
        } else {
            d.pressAlong = alongAt(d, e->position());
        }
    }
    m_drag = std::move(d);
    m_hover = hit;
    view->setCursor(Qt::ClosedHandCursor);
    draw();
}

void JointJog::driveTo(double value)
{
    cc::doc::LiveAssembly* lv = live();
    const auto doc = m_host.document();
    if (!lv || !doc || !m_drag)
        return;
    const Handle& h = m_drag->frozen;
    m_driving = true;
    struct Done {
        bool& f;
        ~Done() { f = false; }
    } done{m_driving};
    try {
        const Json r = lv->drive(*doc->definition(), m_key, Json{{h.name, h.angle ? value * 180.0 / kPi : value}});
        m_drag->limited = r.value("limited", false);
        m_drag->moved = true;
        if (!r.value("ok", true) && m_host.status)
            m_host.status(QString::fromStdString(r.value("message", std::string())));   // (a loop that can't follow)
    } catch (const std::exception& ex) {
        if (m_host.status)
            m_host.status(QString::fromUtf8(ex.what()));
    }
}

void JointJog::hudMove(QMouseEvent* e)
{
    auto* view = m_host.viewport->view();
    if (!m_drag) {
        const Hit hit = hitAt(e->position());
        if (hit.handle != m_hover.handle || hit.part != m_hover.part) {
            m_hover = hit;
            if (hit.handle >= 0)
                view->setCursor(Qt::OpenHandCursor);
            else
                view->unsetCursor();
            draw();
        }
        return;
    }
    if (!(e->buttons() & Qt::LeftButton))
        return;
    Drag& d = *m_drag;
    const bool free = freeDrag(e->modifiers());
    double target = d.start;
    if (d.frozen.angle) {
        if (d.linear) {
            target = angleAt(d, e->position());
        } else {
            const double a = angleAt(d, e->position());
            double delta = a - d.lastAngle;
            while (delta > kPi)
                delta -= 2 * kPi;
            while (delta < -kPi)
                delta += 2 * kPi;
            d.swept += delta;
            d.lastAngle = a;
            target = d.start + d.swept;
        }
        const double step = free ? kAngleFree : kAngleStep;
        target = std::round(target / step) * step;
    } else {
        target = d.start + (alongAt(d, e->position()) - d.pressAlong);
        const double step = free ? 0.01 : slideStep();
        target = std::round(target / step) * step;
    }
    // The limits hold it (the solver would too): "at limit" while it's there.
    const Handle& h = d.frozen;
    bool clamped = false;
    if (h.min && target < *h.min)
        target = *h.min, clamped = true;
    if (h.max && target > *h.max)
        target = *h.max, clamped = true;
    driveTo(target);
    if (clamped && m_drag)
        m_drag->limited = true;
    refresh();
}

void JointJog::hudRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_drag)
        return;
    m_drag.reset();
    auto* view = m_host.viewport->view();
    // (Where it got to is pending, Fusion's: Capture Position keeps it, Revert or Ctrl+Z puts it back.)
    m_hover = hitAt(e->position());
    if (m_hover.handle >= 0)
        view->setCursor(Qt::OpenHandCursor);
    else
        view->unsetCursor();
    refresh();
}

void JointJog::hudLeave()
{
    if (m_drag)
        return;
    m_hover = {};
    m_host.viewport->view()->unsetCursor();
    draw();
}

bool JointJog::hudDoubleClick(QMouseEvent* e)
{
    const Hit hit = hitAt(e->position());
    if (hit.handle < 0)
        return false;
    if (m_drag)
        m_drag.reset();
    openBox(hit.handle);
    return true;
}

bool JointJog::hudKey(QKeyEvent* e)
{
    if (e->key() != Qt::Key_Escape || !m_drag)
        return false;
    // Given up: everything back where it was when the knob was pressed.
    std::unique_ptr<as::Solver> saved = std::move(m_drag->saved);
    m_drag.reset();
    if (cc::doc::LiveAssembly* lv = live(); lv && saved)
        lv->restore(std::move(*saved));
    if (m_host.status)
        m_host.status(tr("Jog cancelled"));
    m_host.viewport->view()->setCursor(Qt::OpenHandCursor);
    refresh();
    return true;
}

// ---- Typing a value -----------------------------------------------------------------------------

namespace {

class BoxKeys : public QObject {
public:
    BoxKeys(QObject* parent, std::function<void()> esc) : QObject(parent), m_esc(std::move(esc)) {}
    bool eventFilter(QObject*, QEvent* e) override
    {
        if (e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
            m_esc();
            return true;
        }
        if (e->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
            e->accept();
            return true;
        }
        return false;
    }

private:
    std::function<void()> m_esc;
};

QString boxStyle()
{
    const auto& tk = theme::pal();
    const QColor sel = theme::withAlpha(tk.accentFill, 0.25);
    return QStringLiteral("QLineEdit { background: %1; color: %2; border: 1.5px solid %3; border-radius: 3px;"
                          " padding: 2px 6px; selection-background-color: rgba(%4, %5, %6, %7); selection-color: %2; }")
        .arg(tk.field.name(), tk.text.name(), tk.accent.name())
        .arg(sel.red())
        .arg(sel.green())
        .arg(sel.blue())
        .arg(sel.alpha());
}

} // namespace

void JointJog::openBox(int i)
{
    if (i < 0 || size_t(i) >= m_handles.size())
        return;
    if (!m_box) {
        m_box = new QLineEdit(m_host.viewport);
        m_box->setAttribute(Qt::WA_NativeWindow);
        m_box->setAttribute(Qt::WA_DontCreateNativeAncestors);
        m_box->setObjectName("jog:value");
        m_box->setFixedWidth(96);
        m_box->setAlignment(Qt::AlignCenter);
        m_box->installEventFilter(new BoxKeys(m_box, [this] { QMetaObject::invokeMethod(this, [this] { closeBox(); }, Qt::QueuedConnection); }));
        connect(m_box, &QLineEdit::returnPressed, this, [this] { applyBox(); });
    }
    m_box->setStyleSheet(boxStyle());
    const Handle& h = m_handles[size_t(i)];
    m_boxHandle = i;
    m_box->setText(h.angle ? QString::number(h.value * 180.0 / kPi, 'f', 1) + QStringLiteral(" deg")
                           : units::format(h.value, units::length(*m_host.document()->definition()), 1, 2));
    const QRectF chip = chipRect(i);
    const QPoint at(int(chip.center().x() - m_box->width() / 2.0), int(chip.center().y() - m_box->sizeHint().height() / 2.0));
    const QRect pane = m_host.viewport->activeRect();
    m_box->move(pane.topLeft() + QPoint(std::clamp(at.x(), 0, std::max(0, pane.width() - m_box->width())),
                                      std::clamp(at.y(), 0, std::max(0, pane.height() - m_box->sizeHint().height()))));
    m_box->show();
    m_box->raise();
    m_box->setFocus();
    m_box->selectAll();
    // (The click that opened it activates the view a moment later: the box takes the focus back then.)
    QTimer::singleShot(0, this, [this] {
        if (m_box && m_box->isVisible())
            m_box->setFocus();
    });
    draw();
}

void JointJog::closeBox()
{
    if (!m_box || !m_box->isVisible())
        return;
    m_box->hide();
    m_boxHandle = -1;
    m_host.viewport->view()->requestActivate();
    draw();
}

void JointJog::applyBox()
{
    if (!m_box || m_boxHandle < 0 || size_t(m_boxHandle) >= m_handles.size())
        return closeBox();
    const Handle h = m_handles[size_t(m_boxHandle)];
    QString text = m_box->text().trimmed();
    // A plain number is degrees or mm; anything else an expression ("45 deg", "w / 2", "1 in").
    Json value;
    bool ok = false;
    QString bare = text;
    bare.remove(QChar(0x00b0));
    const double number = bare.trimmed().toDouble(&ok);
    if (ok)
        value = number;
    else
        value = text.toStdString();
    closeBox();
    cc::doc::LiveAssembly* lv = live();
    const auto doc = m_host.document();
    if (!lv || !doc)
        return;
    if (!h.angle)
        value = units::input(text, "mm", *doc->definition()).toStdString();
    try {
        lv->markStep();   // (pending, as a drag of the jog is)
        const Json r = lv->drive(*doc->definition(), m_key, Json{{h.name, value}});
        // (A loop that couldn't follow, or the limit that held it, by name.)
        const QString said = QString::fromStdString(r.value("message", std::string()));
        if ((!r.value("ok", true) || r.value("limited", false)) && m_host.status)
            m_host.status(said.isEmpty() ? tr("Held at its limit") : said);
    } catch (const std::exception& ex) {
        if (m_host.status)
            m_host.status(QString::fromUtf8(ex.what()));
    }
    refresh();
}

// ---- Scripts ------------------------------------------------------------------------------------

std::string JointJog::inspect() const
{
    if (m_handles.empty())
        return "null";
    auto v3 = [](const QVector3D& v) { return Json::array({v.x(), v.y(), v.z()}); };
    auto p2 = [](const QPointF& p) { return Json::array({p.x(), p.y()}); };
    Json handles = Json::array();
    for (size_t i = 0; i < m_handles.size(); ++i) {
        const Handle& h = m_handles[i];
        const double k = h.angle ? 180.0 / kPi : 1.0;
        Json j{{"kind", h.angle ? "ring" : "arrow"},
               {"value_name", h.name},
               {"dof", h.dof},
               {"axis", v3(h.axis)},
               {"center", v3(h.centre)},
               {"u", v3(h.u)},
               {"v", v3(h.v)},
               {h.angle ? "radius" : "length", h.size},
               {"knob", p2(h.knobPx)},
               {"center_px", p2(h.centrePx)},
               {"knob_seen", h.knobSeen},
               {"value", h.value * k},
               {"min", h.min ? Json(*h.min * k) : Json()},
               {"max", h.max ? Json(*h.max * k) : Json()},
               {"at_limit", h.atLimit || (m_drag && m_drag->handle == int(i) && m_drag->limited)},
               {"hot", (m_hover.handle == int(i) && m_hover.part != Part::None) || (m_drag && m_drag->handle == int(i))},
               {"text", valueText(h).toStdString()},
               {"tint", h.tint.name().toStdString()}};
        if (!h.angle)
            j["zero"] = v3(h.zero);
        handles.push_back(std::move(j));
    }
    Json out{{"joint", m_key},
             {"feature", m_feature},
             {"name", m_name},
             {"type", m_type},
             {"origin", v3(m_at)},
             {"origin_px", p2(m_atPx)},
             {"dragging", m_drag.has_value()},
             {"drag_handle", m_drag ? m_drag->handle : -1},
             {"box", m_box && m_box->isVisible()},
             {"box_handle", m_box && m_box->isVisible() ? m_boxHandle : -1},
             {"step", slideStep()},
             {"draw_ms", m_drawMs},
             {"fade_ms", m_fadeMs},
             {"fade_samples", m_fadeSamples},
             {"fade_hidden", m_fadeHidden},
             {"draws", m_draws},
             {"handles", handles}};
    return out.dump();
}

} // namespace cc::ui
