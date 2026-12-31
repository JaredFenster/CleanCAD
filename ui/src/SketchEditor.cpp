#include "SketchEditorUtils.h"
#include "SketchDrag.h"
#include "cc/ui/SketchEditor.h"
#include "cc/ui/DocumentUnits.h"
#include "cc/ui/Canvas.h"
#include "cc/doc/Model.h"
#include "cc/doc/Naming.h"
#include <TopoDS_Face.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include "cc/doc/SketchTools.h"
#include "cc/doc/Assembly.h"
#include "cc/ui/SketchStyle.h"
#include "cc/ui/Theme.h"

#include "cc/render/Viewport.h"
#include "cc/sketch/Solver.h"

#include <QCheckBox>
#include <QComboBox>
#include <cstdio>
#include <QActionGroup>
#include <QGuiApplication>
#include <BRep_Tool.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Vertex.hxx>
#include <QApplication>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QMenu>
#include <QKeyEvent>
#include <QSpinBox>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QPointer>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QPainterPath>
#include <QRegularExpression>
#include <QTimer>
#include <QToolButton>

#include <limits>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <tuple>

namespace cc::ui {

namespace sk = cc::sketch;
using Json = nlohmann::ordered_json;

namespace {

using sketchdetail::kPi;
using sketchdetail::withUnit;

// Fusion's sketch look (cc/ui/SketchStyle.h): sky blue can still move, black (light on dark)
// is fully constrained; selection and pre-selection in Fusion's selection blues.
namespace style = cc::ui::sketchstyle;

// "name = expression": the name and the expression (else false).
bool splitAssignment(const QString& t, QString& name, QString& expr)
{
    static const QRegularExpression re(QStringLiteral("^\\s*([A-Za-z_][A-Za-z0-9_]*)\\s*=\\s*(.+?)\\s*$"));
    const auto m = re.match(t);
    if (!m.hasMatch())
        return false;
    name = m.captured(1);
    expr = m.captured(2);
    return true;
}

// What a typed value evaluates as: the right side of an assignment, or all of it.
QString valueExpr(const QString& t)
{
    QString name, expr;
    return splitAssignment(t, name, expr) ? expr : t;
}
bool darkUi() { return cc::ui::theme::dark(); }
QColor kFree() { return style::freeCurve(); }
QColor kFixed() { return style::constrainedCurve(); }
QColor kConstruction() { return style::construction(); }
// Selected and hovered sketch geometry: a cyan apart from the free curves' royal blue (and wider, the selection with a glow).
QColor kSelected() { return theme::tokens().sketchSelected; }
QColor kHover() { return theme::tokens().sketchSelected; }
// The rubber band: the free colour at 75%.
QColor kPreview() { return theme::withAlpha(theme::tokens().sketchFree, 0.75); }
QColor kDimText() { return style::dimText(); }
QColor kDimLine() { return style::dimLine(); }
// The magic angle's arrows (SolidWorks'): +X, +Y, -X, -Y of the sketch, from kMagicGap px off the line's end to kMagicLen px.
constexpr double kMagicGap = 9, kMagicLen = 46;
const double kMagicDirs[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};

constexpr double kPointPx = 7;     // hit radius of a point
constexpr int kDimPoints = 10;     // a value box's text (13 px: theme::tokens().dimFontPx is a dimension's)
constexpr double kCurvePx = 6;     // of a curve
// Snapping (SolidCraft's): an existing point within 10 px; the rest from a 7 px tolerance (a
// point on a curve within 0.8 of it, midpoints with Shift within 1.5).
constexpr double kSnapPointPx = 10;
constexpr double kSnapPx = 7;
constexpr double kSnapOnCurvePx = 10;   // "On" a curve (step 8 of snapAt)
// Tracking: a centre / midpoint (or point) wakes within 8 px; a guide shows within 6 px of its axis.
constexpr double kTrackWakePx = 8;
constexpr double kTrackAxisPx = 6;
// A two-click shape drawn by press-drag-release: the release counts when it's this far from the press.

// Snap feedback (Fusion's): where the click lands in the snap colour (the selection's cyan), inference lines and the
// glyphs by the cursor in the guides' grey-blue.
QColor kInfer() { return theme::tokens().snap; }
QColor kGuide() { return theme::tokens().guide; }
QColor kConflict() { return theme::tokens().sketchConflict; }

double distSeg(double px, double py, double ax, double ay, double bx, double by, double& t)
{
    const double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
    t = l2 > 0 ? std::clamp(((px - ax) * dx + (py - ay) * dy) / l2, 0.0, 1.0) : 0.0;
    return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
}

// A distance between two lines (parallel ones: a slot's width): from the first's middle
// straight across to the second.
bool lineLineSpan(const sk::Sketch& s, const sk::Curve* c0, const sk::Curve* c1, std::pair<double, double>& p,
                  std::pair<double, double>& q)
{
    if (!c0 || !c1 || c0->type != sk::CurveType::Line || c1->type != sk::CurveType::Line)
        return false;
    const sk::Point *a0 = s.point(c0->a), *b0 = s.point(c0->b), *a1 = s.point(c1->a), *b1 = s.point(c1->b);
    if (!a0 || !b0 || !a1 || !b1)
        return false;
    p = {(a0->x + b0->x) / 2, (a0->y + b0->y) / 2};
    const double dx = b1->x - a1->x, dy = b1->y - a1->y, l2 = dx * dx + dy * dy;
    const double t = l2 > 0 ? ((p.first - a1->x) * dx + (p.second - a1->y) * dy) / l2 : 0;
    q = {a1->x + t * dx, a1->y + t * dy};
    return true;
}

// Which side of a measured span lies outside its shape, as Fusion sets a new dimension: away
// from the middle of the curves joined to `seeds` (construction left out). +1 keeps the normal
// (nx, ny), -1 flips it, 0 when it can't tell.
double outwardSide(const sk::Sketch& s, const std::vector<std::string>& seeds, double mx, double my, double nx,
                   double ny)
{
    std::set<std::string> in;
    for (const std::string& id : seeds)
        if (!id.empty())
            in.insert(id);
    for (bool grew = true; grew;) {
        grew = false;
        for (const sk::Curve& c : s.curves) {
            if (c.construction || s.isBuiltin(c.id))
                continue;
            const std::string* ends[] = {&c.a, &c.b, &c.center};
            bool touches = false;
            for (const std::string* e : ends)
                touches = touches || (!e->empty() && !s.isBuiltin(*e) && in.count(*e));
            if (!touches)
                continue;
            for (const std::string* e : ends)
                if (!e->empty() && in.insert(*e).second)
                    grew = true;
        }
    }
    double cx = 0, cy = 0;
    int n = 0;
    for (const std::string& id : in)
        if (const sk::Point* p = s.point(id)) {
            cx += p->x;
            cy += p->y;
            ++n;
        }
    if (n == 0)
        return 0;
    const double side = (cx / n - mx) * nx + (cy / n - my) * ny;
    return std::abs(side) < 1e-6 ? 0 : side > 0 ? -1 : 1;
}

bool angleIn(double a, double start, double end)
{
    while (a < start)
        a += 2 * kPi;
    return a <= end + 1e-12;
}


// A round end offers only quadrants that lie on its actual arc. Use the
// same candidates for the markers and the snap so the missing half cannot win.
template<class Visit>
void visitQuadrants(const sk::Sketch& sketch, const sk::Curve& c, double u, double v, double reach, Visit visit)
{
    if (c.type != sk::CurveType::Circle && c.type != sk::CurveType::Arc)
        return;
    const auto* center = sketch.point(c.center);
    if (!center)
        return;
    const auto arc = c.type == sk::CurveType::Arc ? std::optional{sk::arcShape(sketch, c)} : std::nullopt;
    const double r = arc ? arc->r : c.radius;
    if (std::abs(std::hypot(u - center->x, v - center->y) - r) > reach)
        return;
    for (int k = 0; k < 4; ++k) {
        const double dx = k == 0 ? r : k == 2 ? -r : 0, dy = k == 1 ? r : k == 3 ? -r : 0;
        if (!arc || angleIn(std::atan2(dy, dx), arc->start, arc->end))
            visit(center->x + dx, center->y + dy, k % 2 != 0);
    }
}

// A round edge can touch a line or another round edge only along their
// common normal. Restrict the contact to the actual finite target near the pick.
bool tangentContact(const sk::Sketch& sketch, const sk::Curve& target, double cx, double cy,
                    double reach, double& x, double& y)
{
    double tx, ty;
    if (target.type == sk::CurveType::Line) {
        const auto *a = sketch.point(target.a), *b = sketch.point(target.b);
        if (!a || !b)
            return false;
        const double dx = b->x - a->x, dy = b->y - a->y, length2 = dx*dx + dy*dy;
        if (length2 < 1e-16)
            return false;
        const double t = ((cx - a->x)*dx + (cy - a->y)*dy) / length2;
        if (t < 0 || t > 1)
            return false;
        tx = a->x + t*dx;
        ty = a->y + t*dy;
    } else if (target.type == sk::CurveType::Circle || target.type == sk::CurveType::Arc) {
        const auto* c = sketch.point(target.center);
        if (!c)
            return false;
        const double dx = cx - c->x, dy = cy - c->y, dist = std::hypot(dx, dy);
        if (dist < 1e-8)
            return false;
        const auto arc = target.type == sk::CurveType::Arc ? std::optional{sk::arcShape(sketch, target)} : std::nullopt;
        const double scale = std::copysign((arc ? arc->r : target.radius) / dist, (x-c->x)*dx + (y-c->y)*dy);
        tx = c->x + scale*dx;
        ty = c->y + scale*dy;
        if (arc && !angleIn(std::atan2(ty-c->y, tx-c->x), arc->start, arc->end))
            return false;
    } else {
        return false;
    }
    if (std::hypot(tx-x, ty-y) > reach || std::hypot(tx-cx, ty-cy) < 1e-8)
        return false;
    x = tx;
    y = ty;
    return true;
}

// The mark beside the cursor for a tool: a small line drawing of what it makes (white on
// transparent, tinted when drawn; `halo`: widened strokes for the rim under it).
QImage toolMark(SketchEditor::Tool tool, double dpr, bool halo, int lineStyle = 0)
{
    using T = SketchEditor::Tool;
    // Constraint tools: their constraint's mark.
    static const std::map<T, sk::ConstraintType> cons = {
        {T::HorizontalVertical, sk::ConstraintType::Horizontal}, {T::Parallel, sk::ConstraintType::Parallel},
        {T::Perpendicular, sk::ConstraintType::Perpendicular}, {T::Tangent, sk::ConstraintType::Tangent},
        {T::Equal, sk::ConstraintType::Equal}, {T::EqualLength, sk::ConstraintType::EqualLength}, {T::Concentric, sk::ConstraintType::Concentric},
        {T::Midpoint, sk::ConstraintType::Midpoint}, {T::Collinear, sk::ConstraintType::Collinear},
        {T::Symmetric, sk::ConstraintType::Symmetric}, {T::Fix, sk::ConstraintType::Fix},
        {T::Curvature, sk::ConstraintType::Curvature}, {T::Pierce, sk::ConstraintType::Pierce}};
    if (auto c = cons.find(tool); c != cons.end())
        return style::glyph(c->second, dpr, halo);
    static std::map<std::tuple<int, int, bool, int>, QImage> cache;
    const auto key = std::make_tuple(int(tool), int(std::lround(dpr * 100)), halo, lineStyle);
    if (auto it = cache.find(key); it != cache.end())
        return it->second;
    const int n = int(std::ceil(18 * dpr));
    QImage img(QSize(n, n), QImage::Format_RGBA8888_Premultiplied);
    img.fill(Qt::transparent);
    bool drawn = true;
    {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(dpr, dpr);
        QPen pen(theme::kCoverage, halo ? 4.0 : 1.4, Qt::SolidLine, halo ? Qt::RoundCap : Qt::FlatCap, Qt::RoundJoin);
        // What it draws is construction (dashed) or a midline (dash-dot): so is its mark.
        if (!halo && lineStyle == 1)
            pen.setDashPattern({2.0, 1.6});
        else if (!halo && lineStyle == 2)
            pen.setDashPattern({3.4, 1.4, 0.9, 1.4});
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        auto L = [&](double x0, double y0, double x1, double y1) { p.drawLine(QPointF(x0, y0), QPointF(x1, y1)); };
        auto dot = [&](double x, double y) {
            p.save();
            p.setBrush(theme::kCoverage);
            p.drawEllipse(QPointF(x, y), halo ? 2.2 : 1.3, halo ? 2.2 : 1.3);
            p.restore();
        };
        switch (tool) {
        case T::Line: L(3, 15, 15, 3); dot(3, 15); dot(15, 3); break;
        case T::MidpointLine: L(3, 15, 15, 3); dot(9, 9); dot(15, 3); break;
        case T::Rectangle: p.drawRect(QRectF(3, 5, 12, 8)); break;
        case T::CenterRectangle: p.drawRect(QRectF(3, 5, 12, 8)); dot(9, 9); break;
        case T::Rect3: p.drawPolygon(QPolygonF({QPointF(2, 11), QPointF(9, 4), QPointF(16, 9), QPointF(9, 16)})); break;
        case T::Circle: p.drawEllipse(QPointF(9, 9), 6, 6); dot(9, 9); break;
        case T::Circle2: case T::Circle3: case T::TangentCircle: case T::TangentCircle2:
            p.drawEllipse(QPointF(9, 9), 6, 6);
            break;
        case T::Arc3: case T::ArcCenter: p.drawArc(QRectF(3, 4, 12, 12), 0, 180 * 16); break;
        case T::TangentArc: L(1, 13, 7, 13); p.drawArc(QRectF(3, 3, 10, 10), 270 * 16, 180 * 16); break;
        case T::Point: dot(9, 9); p.drawEllipse(QPointF(9, 9), 4, 4); break;
        case T::Slot: case T::SlotOverall: case T::SlotCenter: p.drawRoundedRect(QRectF(2, 6, 14, 6), 3, 3); break;
        case T::SlotArc3: case T::SlotArcCenter:
            p.drawArc(QRectF(2, 4, 14, 14), 20 * 16, 140 * 16);
            p.drawArc(QRectF(5, 7, 8, 8), 20 * 16, 140 * 16);
            break;
        case T::Polygon: case T::CircumPolygon: case T::EdgePolygon: {
            QPolygonF h;
            for (int k = 0; k < 6; ++k)
                h << QPointF(9 + 6.5 * std::cos(k * kPi / 3), 9 + 6.5 * std::sin(k * kPi / 3));
            p.drawPolygon(h);
            break;
        }
        case T::Ellipse: p.drawEllipse(QPointF(9, 9), 7, 4.2); break;
        case T::Spline: case T::FitSpline: case T::Conic: {
            QPainterPath c(QPointF(2, 13));
            c.cubicTo(QPointF(6, 1), QPointF(11, 17), QPointF(16, 4));
            p.drawPath(c);
            break;
        }
        case T::Text: L(4, 15, 9, 3); L(9, 3, 14, 15); L(6, 11, 12, 11); break;
        case T::Dimension: L(2, 9, 16, 9); L(2, 5, 2, 13); L(16, 5, 16, 13); L(2, 9, 5, 7); L(2, 9, 5, 11);
            L(16, 9, 13, 7); L(16, 9, 13, 11); break;
        case T::Fillet: L(3, 3, 3, 9); p.drawArc(QRectF(3, 3, 12, 12), 180 * 16, 90 * 16); L(9, 15, 15, 15); break;
        case T::Chamfer: L(3, 3, 3, 10); L(3, 10, 8, 15); L(8, 15, 15, 15); break;
        case T::Trim:   // a pair of scissors: two finger loops, the blades crossing above
            p.drawEllipse(QPointF(5, 13.6), 2.5, 2.5);
            p.drawEllipse(QPointF(13, 13.6), 2.5, 2.5);
            L(6.7, 11.8, 13.6, 2.2);
            L(11.3, 11.8, 4.4, 2.2);
            break;
        case T::Extend: L(2, 9, 11, 9); L(11, 9, 8, 6); L(11, 9, 8, 12); L(15, 3, 15, 15); break;
        case T::Break: L(2, 9, 7, 9); L(11, 9, 16, 9); L(9, 4, 9, 14); break;
        case T::Offset: p.drawArc(QRectF(2, 6, 14, 14), 30 * 16, 120 * 16); p.drawArc(QRectF(5, 9, 8, 8), 30 * 16, 120 * 16); break;
        case T::Mirror: L(9, 2, 9, 16); p.drawPolygon(QPolygonF({QPointF(7, 5), QPointF(7, 13), QPointF(2, 13)}));
            p.drawPolygon(QPolygonF({QPointF(11, 5), QPointF(11, 13), QPointF(16, 13)})); break;
        case T::Move: case T::Copy: L(9, 2, 9, 16); L(2, 9, 16, 9); L(9, 2, 7, 4); L(9, 2, 11, 4); L(9, 16, 7, 14);
            L(9, 16, 11, 14); L(2, 9, 4, 7); L(2, 9, 4, 11); L(16, 9, 14, 7); L(16, 9, 14, 11); break;
        case T::Rotate: p.drawArc(QRectF(3, 3, 12, 12), 30 * 16, 280 * 16); L(14, 5, 14, 9); L(14, 5, 10, 5); break;
        case T::Scale: p.drawRect(QRectF(2, 8, 8, 8)); L(7, 11, 16, 2); L(16, 2, 12, 2); L(16, 2, 16, 6); break;
        case T::CircularPattern: for (int k = 0; k < 6; ++k) dot(9 + 6 * std::cos(k * kPi / 3), 9 + 6 * std::sin(k * kPi / 3)); break;
        case T::RectangularPattern: for (int i = 0; i < 3; ++i) for (int j = 0; j < 2; ++j) p.drawRect(QRectF(2 + 5.5 * i, 4 + 6 * j, 3.5, 3.5)); break;
        case T::Project: case T::Intersect: p.drawRect(QRectF(4, 2, 10, 7)); L(9, 9, 9, 15); L(9, 15, 7, 13); L(9, 15, 11, 13); L(2, 16, 16, 16); break;
        case T::Coincident: dot(9, 9); p.drawEllipse(QPointF(9, 9), 5, 5); break;
        default: drawn = false; break;
        }
    }
    if (!drawn)
        img = QImage();
    else
        img.setDevicePixelRatio(dpr);
    cache[key] = img;
    return img;
}

const char* glyphFor(sk::ConstraintType t)
{
    switch (t) {
    case sk::ConstraintType::Horizontal: return "H";
    case sk::ConstraintType::Vertical: return "V";
    case sk::ConstraintType::Parallel: return "∥";
    case sk::ConstraintType::Perpendicular: return "⊥";
    case sk::ConstraintType::Tangent: return "T";
    case sk::ConstraintType::Equal: return "=";
    case sk::ConstraintType::EqualLength: return "L=";
    case sk::ConstraintType::Concentric: return "◎";
    case sk::ConstraintType::Midpoint: return "M";
    case sk::ConstraintType::Collinear: return "C";
    case sk::ConstraintType::Symmetric: return "S";
    case sk::ConstraintType::Fix: return "F";
    case sk::ConstraintType::Pierce: return "P";
    case sk::ConstraintType::Coincident: return "•";
    }
    return nullptr;
}

} // namespace

SketchEditor::SketchEditor(std::shared_ptr<cc::doc::Document> doc, std::string featureId,
                           cc::render::Viewport* viewport, QObject* parent)
    : QObject(parent), m_doc(std::move(doc)), m_featureId(std::move(featureId)), m_viewport(viewport)
{
    m_viewport->view()->setInputHandler(this);
    // Planar splitting and meshing are much slower than solving a mouse move.
    // Draw the live curves immediately, then fill only the settled position.
    m_dragFillTimer = new QTimer(this);
    m_dragFillTimer->setSingleShot(true);
    connect(m_dragFillTimer, &QTimer::timeout, this, [this] {
        if (!m_dragging || !m_preview || !m_display.profiles || !m_result || !m_result->finalState)
            return;
        const auto& sketches = m_result->finalState->sketches;
        const auto g = sketches.find(m_featureId);
        if (g == sketches.end() || !g->second)
            return;
        try {
            m_dragProfiles = cc::doc::sketchProfiles(*m_preview, g->second->frame);
        } catch (const std::exception&) {
            return;   // Intermediate curves can be coincident or degenerate.
        }
        rebuildOverlay();
    });
    // Dimensions, glyph spacing and the grid are sized in pixels: rebuilt for each new view, in
    // the frame that shows it (so they keep their size live while zooming).
    connect(m_viewport->view(), &cc::render::ViewWindow::cameraChanged, this, [this] { rebuildOverlay(); });
    // The latest result, not waiting for the one in the works (a long regeneration would freeze
    // the window): newer ones arrive through setResult.
    setResult(m_doc->result(false));
    if (!m_solved) {
        // Not built yet (just made, or the model still regenerating). A new, empty sketch on an
        // origin plane needs nothing from the model: it starts at once (grid, drawing).
        if (const auto def = m_doc->definition())
            if (const auto f = def->feature(m_featureId)) {
                m_data = f->data;
                const Json& plane = f->data.contains("plane") ? f->data["plane"] : Json();
                const bool empty = f->data.value("curves", Json::array()).empty() &&
                                   f->data.value("points", Json::object()).empty() &&
                                   f->data.value("texts", Json::array()).empty();
                gp_Ax3 frame;
                if (empty && plane.is_string() && cc::doc::standardPlane(plane.get<std::string>(), frame)) {
                    m_modelFrame = frame;
                    m_frame = frame.Transformed(cc::doc::componentPlacement(*def, m_result ? m_result->assembly.get() : nullptr,
                                                                           f->component));
                    m_solved = std::make_shared<sk::Sketch>();
                }
            }
        rebuildOverlay();
    }
}

SketchEditor::~SketchEditor()
{
    // (Only if the view's input is still this editor's: another, opened meanwhile, keeps it.)
    if (m_viewport->view()->inputHandler() == this) {
        m_viewport->view()->setInputHandler(nullptr);
        m_viewport->view()->setOverlay({});
        m_viewport->view()->setGrid(0, {});
    }
    if (m_editor)
        m_editor->deleteLater();
    // The command's pane is the view's child: it went on showing, stranded, after the sketch was finished.
    if (m_panel) {
        m_panel->hide();
        m_panel->deleteLater();
    }
}

void SketchEditor::finishing()
{
    // A text placed and typed, the sketch finished before OK: added, not lost.
    if (m_panel && m_tool == Tool::Text && m_cmdText && m_cmdEditText.empty() && !m_cmdPivot.is_null() &&
        !m_cmdText->text().trimmed().isEmpty())
        commandOk();
    closeCommand();
}

// ---- State --------------------------------------------------------------------------------

void SketchEditor::setResult(cc::doc::RegenResultPtr r)
{
    if (!r || !r->finalState)
        return;
    m_result = r;
    if (m_dimHeld && r->generation >= m_waitGeneration) {
        m_dimDrag.clear();   // the moved dimension's place is in the data now
        m_dimHeld = false;
    }
    auto it = r->finalState->sketches.find(m_featureId);
    if (it == r->finalState->sketches.end() || !it->second) {
        // The sketch failed to build (or is rolled back): keep what we had.
        if (r->definition)
            if (auto f = r->definition->feature(m_featureId))
                m_data = f->data;
        rebuildOverlay();
        return;
    }
    const auto& g = *it->second;
    m_modelFrame = g.frame;
    m_frame = g.frame;
    if (r->definition)
        if (const auto f = r->definition->feature(m_featureId))
            m_frame.Transform(cc::doc::componentPlacement(*r->definition, r->assembly.get(), f->component));
    m_solved = g.solved;
    if (std::exchange(m_lookAtPending, false))
        QTimer::singleShot(0, this, [this] { lookAt(); });
    m_freePoints = {g.freePoints.begin(), g.freePoints.end()};
    m_freeCurves = {g.freeCurves.begin(), g.freeCurves.end()};
    // What doesn't hold is drawn red; what holds but adds nothing, dimmed.
    m_failed = {g.failed.begin(), g.failed.end()};
    m_redundant = {g.redundant.begin(), g.redundant.end()};
    m_impliedBy = g.impliedBy;
    m_texts = g.texts;
    if (r->definition)
        if (auto f = r->definition->feature(m_featureId))
            m_data = f->data;
    if (m_preview && !m_dragging && r->generation >= m_waitGeneration)
        m_preview.reset();   // the committed drag has arrived (a drag in progress keeps its own)
    refreshSupportGeometry();
    m_pickGeometry.reset();
    for (const auto& hit : m_picks)
        stageSupport(hit);
    // Forget selected things that are gone.
    for (auto s = m_selection.begin(); s != m_selection.end();) {
        const bool exists = m_solved && (m_solved->point(*s) || m_solved->curve(*s) || textOf(*s) ||
                                         std::any_of(m_solved->dimensions.begin(), m_solved->dimensions.end(),
                                                     [&](const sk::Dimension& d) { return d.id == *s; }) ||
                                         std::any_of(m_solved->constraints.begin(), m_solved->constraints.end(),
                                                     [&](const sk::Constraint& k) { return k.id == *s; }));
        s = exists ? std::next(s) : m_selection.erase(s);
    }
    QString msg;
    const bool empty = !m_solved || std::none_of(m_solved->curves.begin(), m_solved->curves.end(),
                                                 [&](const sk::Curve& c) { return !m_solved->isBuiltin(c.id); });
    if (!g.solvedOk) {
        QStringList ids;
        for (const std::string& id : g.failed)
            ids << QString::fromStdString(id);
        msg = ids.isEmpty() ? tr("The sketch can't be solved")
                            : tr("The sketch can't be solved: the constraints in red can't all be met (%1)").arg(ids.join(", "));
    }
    else if (empty)
        msg = tr("Empty sketch: draw with Line (L), Rectangle (R), Circle (C)");
    else if (g.dof == 0)
        msg = tr("Fully constrained");
    else
        msg = tr("%n degree(s) of freedom", nullptr, g.dof);
    // Only when it changes: else it'd cover what was just said about the last thing done.
    if (msg != m_dofMessage) {
        m_dofMessage = msg;
        emit status(msg);
    }
    if (m_tool == Tool::Project && !m_projPicks.empty()) {
        showProjectPicks();
        return;
    }
    rebuildOverlay();
}

const sk::Sketch* SketchEditor::shown() const { return m_preview ? m_preview.get() : m_solved.get(); }

void SketchEditor::setDisplay(const Display& d)
{
    m_display = d;
    rebuildOverlay();
}

const cc::doc::SketchText* SketchEditor::textOf(const std::string& id) const
{
    for (const auto& t : m_texts)
        if (t.id == id)
            return &t;
    return nullptr;
}

std::vector<std::string> SketchEditor::selectedItems() const
{
    std::vector<std::string> out;
    const sk::Sketch* s = shown();
    for (const std::string& id : m_selection)
        if (id != sk::kOrigin && ((s && (s->point(id) || s->curve(id))) || textOf(id)))
            out.push_back(id);
    return out;
}

void SketchEditor::lookAt()
{
    if (!m_solved) {   // its plane isn't known yet: when the sketch arrives
        m_lookAtPending = true;
        return;
    }
    // Keep the side the user is looking at, and world Z up except on nearly horizontal planes.
    // A face's arbitrary local sketch axes must not roll a vertical sketch onto its side.
    const gp_Dir n = m_frame.Direction(), ys = m_frame.YDirection();
    cc::render::Camera goal = m_viewport->viewGoal();
    const cc::render::Camera from = goal;
    constexpr double kDegPerRad = 180.0 / kPi;
    goal.alignToPlane(QVector3D(float(n.X()), float(n.Y()), float(n.Z())),
                      QVector3D(float(ys.X()), float(ys.Y()), float(ys.Z())));
    // Frame the sketch (and the model, if any); an empty sketch on an empty design: 100 mm.
    QVector3D lo(1e30f, 1e30f, 1e30f), hi(-1e30f, -1e30f, -1e30f);
    auto grow = [&](const QVector3D& p) {
        lo = QVector3D(std::min(lo.x(), p.x()), std::min(lo.y(), p.y()), std::min(lo.z(), p.z()));
        hi = QVector3D(std::max(hi.x(), p.x()), std::max(hi.y(), p.y()), std::max(hi.z(), p.z()));
    };
    if (const sk::Sketch* s = shown())
        for (const sk::Point& p : s->points)
            if (!s->isBuiltin(p.id) || p.id == sk::kOrigin) {
                grow(toWorld(p.x, p.y));
                for (const sk::Curve& c : s->curves)
                    if (c.type == sk::CurveType::Circle && c.center == p.id) {
                        grow(toWorld(p.x - c.radius, p.y - c.radius));
                        grow(toWorld(p.x + c.radius, p.y + c.radius));
                    }
            }
    const auto& sceneBox = m_viewport->scene().bounds();
    if (!sceneBox.empty()) {
        grow(QVector3D(sceneBox.lo.x, sceneBox.lo.y, sceneBox.lo.z));
        grow(QVector3D(sceneBox.hi.x, sceneBox.hi.y, sceneBox.hi.z));
    }
    if ((hi - lo).length() < 1.f) {
        grow(toWorld(-50, -50));
        grow(toWorld(50, 50));
    }
    goal.fit(lo, hi);
    // Eased there in 0.5 s, up to 1 s for more than a quarter turn (SolidCraft's).
    const double trace = QVector3D::dotProduct(from.forward(), goal.forward()) +
                         QVector3D::dotProduct(from.up(), goal.up()) + QVector3D::dotProduct(from.right(), goal.right());
    const double turn = std::acos(std::clamp((trace - 1.0) * 0.5, -1.0, 1.0)) * kDegPerRad;
    m_viewport->view()->flyTo(goal, int(500 * std::clamp(turn / 90.0, 1.0, 2.0)), true);
}

Json SketchEditor::DimFrame::offset(double pu, double pv) const
{
    const double du = pu - u, dv = pv - v;
    return Json::array({du * ax + dv * ay, -du * ay + dv * ax});
}

void SketchEditor::DimFrame::place(const Json& off, double& pu, double& pv) const
{
    const double a = off.at(0).get<double>(), c = off.at(1).get<double>();
    pu = u + a * ax - c * ay;
    pv = v + a * ay + c * ax;
}

bool SketchEditor::dimensionFrame(const sk::Sketch& s, const sk::Dimension& d, DimFrame& f) const
{
    double su = 0, sv = 0;
    int n = 0;
    const sk::Point *first = nullptr, *last = nullptr;
    auto add = [&](const std::string& id) {
        if (const sk::Point* p = s.point(id)) {
            su += p->x;
            sv += p->y;
            ++n;
            if (!first)
                first = p;
            last = p;
        }
    };
    for (const std::string& r : d.refs) {
        if (s.point(r)) {
            add(r);
        } else if (const sk::Curve* c = s.curve(r)) {
            if (!c->center.empty()) {
                add(c->center);
            } else {
                add(c->a);
                add(c->b);
            }
        }
    }
    if (n == 0)
        return false;
    f = DimFrame{};
    f.u = su / n;
    f.v = sv / n;
    if (d.type == sk::DimensionType::Angle && !d.vertex.empty())
        if (const sk::Point* p = s.point(d.vertex)) {   // the magic angle's: its value kept about the end it's drawn at
            f.u = p->x;
            f.v = p->y;
            return true;
        }
    if (d.type == sk::DimensionType::Distance && d.midpoint && d.refs.size() == 2) {
        // To a line's middle: between the two ends measured.
        auto at = [&](const std::string& id, double& x, double& y) {
            if (const sk::Point* p = s.point(id)) {
                x = p->x, y = p->y;
                return true;
            }
            const sk::Curve* c = s.curve(id);
            const sk::Point *a = c ? s.point(c->a) : nullptr, *b = c ? s.point(c->b) : nullptr;
            if (!a || !b)
                return false;
            x = (a->x + b->x) / 2, y = (a->y + b->y) / 2;
            return true;
        };
        double x0, y0, x1, y1;
        if (at(d.refs[0], x0, y0) && at(d.refs[1], x1, y1)) {
            f.u = (x0 + x1) / 2;
            f.v = (y0 + y1) / 2;
            if (d.orient == sk::Orientation::Vertical) {
                f.ax = 0;
                f.ay = 1;
            } else if (d.orient == sk::Orientation::Aligned) {
                const double l = std::hypot(x1 - x0, y1 - y0);
                if (l > 1e-9) {
                    f.ax = (x1 - x0) / l;
                    f.ay = (y1 - y0) / l;
                }
            }
            return true;
        }
    }
    // A distance turns with what it measures (unless horizontal / vertical); the rest keep to
    // the sketch's axes.
    if (d.type == sk::DimensionType::Distance && d.orient == sk::Orientation::Vertical) {
        f.ax = 0;
        f.ay = 1;
    } else if (d.type == sk::DimensionType::Distance && d.orient != sk::Orientation::Horizontal && first && last) {
        const double dx = last->x - first->x, dy = last->y - first->y, l = std::hypot(dx, dy);
        if (l > 1e-9) {
            f.ax = dx / l;
            f.ay = dy / l;
        }
    }
    return true;
}

// ---- Coordinates --------------------------------------------------------------------------

bool SketchEditor::toSketch(QPointF logical, double& u, double& v) const
{
    auto* w = m_viewport->view();
    QVector3D o, d;
    w->camera().rayAt(logical * w->devicePixelRatio(), o, d);
    const gp_Pnt c = m_frame.Location();
    const gp_Dir n = m_frame.Direction();
    const QVector3D C(float(c.X()), float(c.Y()), float(c.Z())), N(float(n.X()), float(n.Y()), float(n.Z()));
    const float den = QVector3D::dotProduct(d, N);
    if (std::abs(den) < 1e-9f)
        return false;
    const float t = QVector3D::dotProduct(C - o, N) / den;
    const QVector3D p = o + d * t - C;
    const gp_Dir x = m_frame.XDirection(), y = m_frame.YDirection();
    u = p.x() * x.X() + p.y() * x.Y() + p.z() * x.Z();
    v = p.x() * y.X() + p.y() * y.Y() + p.z() * y.Z();
    return true;
}

QVector3D SketchEditor::toWorld(double u, double v) const
{
    const gp_Pnt p = m_frame.Location().Translated(gp_Vec(m_frame.XDirection()) * u + gp_Vec(m_frame.YDirection()) * v);
    return QVector3D(float(p.X()), float(p.Y()), float(p.Z()));
}

double SketchEditor::pixelSize(QPointF logical) const
{
    double u0, v0, u1, v1;
    if (!toSketch(logical, u0, v0) || !toSketch(logical + QPointF(1, 0), u1, v1))
        return 1.0;
    return std::max(std::hypot(u1 - u0, v1 - v0), 1e-9);
}

std::string SketchEditor::referenceAt(QPointF logical) const
{
    const Hit h = hitGeometry(logical);
    if (h.kind == Kind::Point)
        return "sketch:" + m_featureId + "/point:" + h.id;
    if (h.kind == Kind::Curve)
        return "sketch:" + m_featureId + "/curve:" + h.id;
    return {};
}

SketchEditor::Hit SketchEditor::hitTest(QPointF logical, const std::set<std::string>& ignore) const
{
    Hit h = hitGeometry(logical, ignore);
    // Prefer sketch geometry unless it is the operand already picked.
    // In particular, a coincident sketch curve must not mask its support.
    const bool labelOverEdge = m_tool == Tool::Dimension && h.kind == Kind::Dimension &&
                               !(m_editor && m_editor->isVisible());
    const bool preferSketch = h.kind != Kind::None && !labelOverEdge &&
                              (m_picks.empty() || h.id != m_picks.front().id);
    // A point can land at a corner even when a sketch line runs through it.
    const bool cornerOverCurve = h.kind == Kind::Curve && m_tool == Tool::Coincident &&
                                 !m_picks.empty() && m_picks.front().kind == Kind::Point;
    if ((!preferSketch || cornerOverCurve) && !(m_tool == Tool::Dimension && m_picks.size() >= 2)) {
        const auto support = hitSupport(logical, preferSketch);
        if (support.kind != Kind::None)
            return support;
    }
    // Constraint marks, where nothing else is (to select and delete; drawing tools look
    // through them).
    if (h.kind == Kind::None && m_tool == Tool::Select)
        for (const auto& [index, id] : m_glyphOf)
            if (m_viewport->view()->overlayTextRect(index).adjusted(-2, -2, 2, 2).contains(logical)) {
                h.kind = Kind::Constraint;
                h.id = id;
                break;
            }
    return h;
}

SketchEditor::Hit SketchEditor::hitGeometry(QPointF logical, const std::set<std::string>& ignore) const
{
    Hit best;
    const sk::Sketch* s = shown();
    if (!s)
        return best;
    // In Dimension mode a label can overlap the feature being measured.
    // Keep parameter insertion and ordinary editing label-first.
    auto* w = m_viewport->view();
    const bool entering = typing() || (m_editor && m_editor->isVisible());
    Hit label;
    if (m_tool == Tool::Select || m_tool == Tool::Dimension || entering) {
        for (const auto& [index, id] : m_labelOf)
            if (w->overlayTextRect(index).adjusted(-3, -3, 3, 3).contains(logical)) {
                label = {Kind::Dimension, id};
                if (m_tool != Tool::Dimension || entering)
                    return label;
                break;
            }
    }
    double u, v;
    if (!toSketch(logical, u, v))
        return best;
    best.u = u;
    best.v = v;
    const double px = pixelSize(logical);
    double bestD = kPointPx * px;
    const bool curvesOnly = m_tool == Tool::Parallel || m_tool == Tool::Perpendicular ||
                            m_tool == Tool::Tangent || m_tool == Tool::Collinear || m_tool == Tool::Equal ||
                            m_tool == Tool::EqualLength || m_tool == Tool::Curvature;
    for (const sk::Point& p : s->points) {
        if (curvesOnly)
            break;
        if (ignore.count(p.id) || (s->isBuiltin(p.id) && p.id != sk::kOrigin) || offCurve(*s, p.id))
            continue;
        if (m_tool == Tool::Concentric && p.id.starts_with("__support_") && !p.id.ends_with(".c"))
            continue;
        const double d = std::hypot(p.x - u, p.y - v);
        if (d < bestD) {
            bestD = d;
            best = {Kind::Point, p.id, p.x, p.y};
        }
    }
    // Preserve a small point target, but let short lines and small arcs
    // win when the cursor is directly on their stroke.
    if (best.kind == Kind::Point && (m_tool != Tool::Dimension || bestD <= 3 * px))
        return best;
    bestD = best.kind == Kind::Point ? bestD - 2 * px : (m_tool == Tool::Dimension ? 8 : kCurvePx) * px;
    for (const sk::Curve& c : s->curves) {
        if (ignore.count(c.id) || s->isBuiltin(c.id) || (c.projected && !m_display.projected) ||
            (m_tool == Tool::Concentric && c.type != sk::CurveType::Circle && c.type != sk::CurveType::Arc) ||
            ((m_tool == Tool::Parallel || m_tool == Tool::Collinear) && c.type != sk::CurveType::Line))
            continue;
        double d = 1e300, nu = u, nv = v;
        if (c.type != sk::CurveType::Line && c.type != sk::CurveType::Circle && c.type != sk::CurveType::Arc) {
            std::vector<std::array<double, 2>> pts;
            try {
                pts = sk::sampleCurve(*s, c, 48);
            } catch (const std::exception&) {
                continue;
            }
            for (size_t i = 1; i < pts.size(); ++i) {
                double t;
                const double dd = distSeg(u, v, pts[i - 1][0], pts[i - 1][1], pts[i][0], pts[i][1], t);
                if (dd < d) {
                    d = dd;
                    nu = pts[i - 1][0] + t * (pts[i][0] - pts[i - 1][0]);
                    nv = pts[i - 1][1] + t * (pts[i][1] - pts[i - 1][1]);
                }
            }
        } else if (c.type == sk::CurveType::Line) {
            const sk::Point *a = s->point(c.a), *b = s->point(c.b);
            double t;
            d = distSeg(u, v, a->x, a->y, b->x, b->y, t);
            nu = a->x + t * (b->x - a->x);
            nv = a->y + t * (b->y - a->y);
        } else {
            const sk::Point* ctr = s->point(c.center);
            const double r = c.type == sk::CurveType::Circle ? c.radius : sk::arcShape(*s, c).r;
            const double ang = std::atan2(v - ctr->y, u - ctr->x);
            if (c.type == sk::CurveType::Arc) {
                const sk::ArcShape a = sk::arcShape(*s, c);
                if (!angleIn(ang, a.start, a.end))
                    continue;
            }
            d = std::abs(std::hypot(u - ctr->x, v - ctr->y) - r);
            nu = ctr->x + r * std::cos(ang);
            nv = ctr->y + r * std::sin(ang);
        }
        if (d < bestD) {
            bestD = d;
            best = {Kind::Curve, c.id, nu, nv};
        }
    }
    if (best.kind == Kind::None && label.kind == Kind::Dimension)
        return label;
    if (best.kind == Kind::None)
        for (const auto& t : m_texts) {
            const sk::Point* a = s->point(t.anchor);
            if (!a || ignore.count(t.id))
                continue;
            const double pad = 3 * px;
            if (u >= a->x + t.lo[0] - pad && u <= a->x + t.hi[0] + pad && v >= a->y + t.lo[1] - pad &&
                v <= a->y + t.hi[1] + pad) {
                best = {Kind::Text, t.id, u, v};
                break;
            }
        }
    return best;
}

static std::string supportReference(const Json& data, const Json& ref)
{
    const char* key = ref.contains("vertices") ? "vertices" : "edges";
    if (data.contains("projections"))
        for (const auto& pj : data.at("projections"))
            if (pj.value("id", "").rfind("__support_", 0) == 0 &&
                pj.contains(key) && pj.at(key) == ref.at(key) &&
                pj.value("occurrence", Json()) == ref.value("occurrence", Json()))
                return pj.at("id").get<std::string>();
    return {};
}

void SketchEditor::refreshSupportGeometry()
{
    m_supportEdges.clear();
    m_supportVertices.clear();
    const auto state = stateBeforeSketch();
    const Json plane = m_data.value("plane", Json());
    if (!state || !plane.is_object() || !plane.contains("body") || !plane.contains("face"))
        return;
    try {
        const auto* body = state->body(plane.at("body").get<std::string>());
        if (!body)
            return;
        const auto topo = body->topology();
        const auto resolved = cc::doc::resolveReference(*state, plane);
        if (!topo || !resolved.ok() || resolved.topo.empty())
            return;
        const auto feature = m_result->definition->feature(m_featureId);
        auto prepare = [&](const char* key, int index) {
            Json ref = {{"body", body->id}, {key, Json::array({index})}, {"construction", true}};
            if (plane.contains("occurrence"))
                ref["occurrence"] = plane["occurrence"];
            return cc::doc::prepareProjection(*state, ref, *m_result->definition,
                feature ? feature->component : std::string(), m_result->assembly.get());
        };
        std::set<int> corners;
        for (TopExp_Explorer it(topo->faces(resolved.topo.front()+1), TopAbs_EDGE); it.More(); it.Next()) {
            const int index = topo->edges.FindIndex(it.Current()) - 1;
            if (index < 0)
                continue;
            // A closed circle's seam is not a corner. Shared endpoints of
            // open edges, including the ends of fillets, get one vertex each.
            TopoDS_Vertex a, b;
            TopExp::Vertices(TopoDS::Edge(it.Current()), a, b);
            if (!a.IsNull() && !b.IsNull() && !a.IsSame(b)) {
                corners.insert(topo->vertices.FindIndex(a) - 1);
                corners.insert(topo->vertices.FindIndex(b) - 1);
            }
            const Json prepared = prepare("edges", index);
            const Json pieces = cc::doc::previewProjection(*state, prepared, m_modelFrame);
            if (pieces.size() != 1)
                continue;
            const Json& piece = pieces.front();
            SupportEdge item;
            item.ref = prepared;
            item.kind = piece.at("kind").get<std::string>();
            if (item.kind == "line" || item.kind == "arc" || item.kind == "circle") {
                auto id = supportReference(m_data, prepared);
                if (id.empty())
                    id = "__support_" + std::to_string(m_data.value("nextId", 1)) + "_e" + std::to_string(index);
                item.id = id + ".0";
            }
            item.path = piece.at("samples").get<std::vector<std::array<double, 2>>>();
            if (piece.at("kind") == "circle" || piece.at("kind") == "arc") {
                item.circular = true;
                item.cx = piece["center"][0].get<double>();
                item.cy = piece["center"][1].get<double>();
                item.radius = piece["radius"].get<double>();
            }
            if (item.path.size() > 1)
                m_supportEdges.push_back(std::move(item));
        }
        for (int index : corners) {
            if (index < 0)
                continue;
            auto ref = prepare("vertices", index);
            const Json pieces = cc::doc::previewProjection(*state, ref, m_modelFrame);
            if (pieces.size() != 1 || pieces.front().at("kind") != "point")
                continue;
            const auto& p = pieces.front().at("points").front();
            auto id = supportReference(m_data, ref);
            if (id.empty())
                id = "__support_" + std::to_string(m_data.value("nextId", 1)) + "_v" + std::to_string(index);
            m_supportVertices.push_back({std::move(ref), {Kind::Point, id + ".0", p[0].get<double>(), p[1].get<double>()}});
        }
    } catch (const Standard_Failure&) {
        // An unresolved support should not block editing the rest of the sketch.
    } catch (const std::exception&) {
    }
}

const SketchEditor::SupportVertex* SketchEditor::supportVertex(double u, double v, double reach) const
{
    const SupportVertex* nearest = nullptr;
    for (const auto& vertex : m_supportVertices) {
        const double d = std::hypot(vertex.hit.u - u, vertex.hit.v - v);
        if (d < reach) {
            reach = d;
            nearest = &vertex;
        }
    }
    return nearest;
}

SketchEditor::Snap SketchEditor::vertexSnap(const SupportVertex& vertex)
{
    Snap sn{vertex.hit.u, vertex.hit.v};
    sn.support = vertex.ref;
    sn.label = QStringLiteral("Vertex");
    return sn;
}

// Screen reach and edge eligibility are shared by hover and click. Use the
// prepared sketch-plane geometry, including occurrence placement and arc trim.
SketchEditor::Hit SketchEditor::hitSupport(QPointF logical, bool verticesOnly) const
{
    Hit hit;
    if ((m_supportEdges.empty() && m_supportVertices.empty()) || m_panel)
        return hit;
    switch (m_tool) {
    case Tool::Dimension:
    case Tool::Coincident:
    case Tool::HorizontalVertical:
    case Tool::Tangent:
    case Tool::Concentric:
    case Tool::Parallel:
    case Tool::Perpendicular:
    case Tool::Midpoint:
    case Tool::Collinear:
    case Tool::Symmetric:
    case Tool::Equal:
    case Tool::EqualLength: break;
    default: return hit;
    }
    double u, v;
    if (!toSketch(logical, u, v))
        return hit;
    const double px = pixelSize(logical);
    if (m_tool == Tool::Coincident || m_tool == Tool::Dimension || m_tool == Tool::HorizontalVertical ||
        (m_tool == Tool::Midpoint && (m_picks.empty() || m_picks.front().kind == Kind::Curve)) ||
        (m_tool == Tool::Symmetric && m_picks.size() < 2)) {
        if (const auto* vertex = supportVertex(u, v, kSnapPointPx * px))
            return vertex->hit;
    }
    if (verticesOnly || m_tool == Tool::HorizontalVertical)
        return hit;
    double best = 8 * px;
    const auto* s = pickGeometry();
    const auto* first = m_picks.empty() || !s ? nullptr : s->curve(m_picks.front().id);
    for (const auto& edge : m_supportEdges) {
        if (edge.id.empty() || (first && first->id == edge.id))
            continue;
        if (m_tool == Tool::Concentric && !edge.circular)
            continue;
        if ((m_tool == Tool::Parallel || m_tool == Tool::Midpoint || m_tool == Tool::Collinear ||
             (m_tool == Tool::Symmetric && m_picks.size() == 2)) && edge.kind != "line")
            continue;
        if (first) {
            const bool line = first->type == sk::CurveType::Line;
            if (m_tool == Tool::Coincident || (m_tool == Tool::Tangent && line && !edge.circular) ||
                (m_tool == Tool::Equal && line != (edge.kind == "line")))
                continue;
        }
        const auto& a = edge.path.front();
        const auto& b = edge.path.back();
        double x, y;
        if (edge.circular) {
            double angle = std::atan2(v-edge.cy, u-edge.cx);
            if (edge.kind == "arc") {
                const double start = std::atan2(a[1]-edge.cy, a[0]-edge.cx);
                double end = std::atan2(b[1]-edge.cy, b[0]-edge.cx);
                if (end <= start)
                    end += 2*kPi;
                if (!angleIn(angle, start, end))
                    angle = std::hypot(u-a[0], v-a[1]) < std::hypot(u-b[0], v-b[1]) ? start : end;
            }
            x = edge.cx + edge.radius * std::cos(angle);
            y = edge.cy + edge.radius * std::sin(angle);
        } else {
            double t;
            distSeg(u, v, a[0], a[1], b[0], b[1], t);
            x = a[0] + t*(b[0]-a[0]);
            y = a[1] + t*(b[1]-a[1]);
        }
        const double distance = std::hypot(x-u, y-v);
        if (distance < best) {
            best = distance;
            hit = {Kind::Curve, edge.id, x, y};
        }
    }
    return hit;
}

// During picking, only the preview needs a fixed sketch counterpart. The
// normal projection path constructs the exact linked curve on commit.
void SketchEditor::stageSupport(const Hit& hit)
{
    const auto* s = pickGeometry();
    if (!s || !hit.id.starts_with("__support_") || s->curve(hit.id) || s->point(hit.id))
        return;
    if (hit.kind == Kind::Point) {
        if (!m_pickGeometry)
            m_pickGeometry = std::make_unique<sk::Sketch>(*s);
        m_pickGeometry->points.push_back({hit.id, hit.u, hit.v, true});
        m_pickGeometry->reindex();
        m_overKey.clear();
        return;
    }
    if (hit.kind != Kind::Curve)
        return;
    for (const auto& edge : m_supportEdges) {
        if (edge.id != hit.id || edge.id.empty())
            continue;
        if (!m_pickGeometry)
            m_pickGeometry = std::make_unique<sk::Sketch>(*s);
        sk::Curve curve;
        curve.id = edge.id;
        curve.projected = curve.construction = true;
        auto point = [&](const char* suffix, double x, double y) {
            const auto id = edge.id + suffix;
            m_pickGeometry->points.push_back({id, x, y, true});
            return id;
        };
        if (edge.circular) {
            curve.type = edge.kind == "arc" ? sk::CurveType::Arc : sk::CurveType::Circle;
            curve.center = point(".c", edge.cx, edge.cy);
            curve.radius = edge.radius;
            curve.fixedRadius = true;
        }
        if (curve.type != sk::CurveType::Circle) {
            curve.a = point(".0", edge.path.front()[0], edge.path.front()[1]);
            curve.b = point(".1", edge.path.back()[0], edge.path.back()[1]);
        }
        m_pickGeometry->curves.push_back(std::move(curve));
        m_pickGeometry->reindex();
        m_overKey.clear();
        return;
    }
}

void SketchEditor::addPickedSupports(Json& add) const
{
    if (!m_pickGeometry || !m_solved)
        return;
    std::set<std::string> used;
    for (const char* key : {"constraints", "dimensions"})
        if (add.contains(key))
            for (const auto& item : add.at(key))
                for (const auto& ref : item.value("refs", Json::array()))
                    if (ref.is_string()) {
                        const auto& id = ref.get_ref<const std::string&>();
                        if (id.starts_with("__support_"))
                            used.insert(id.substr(0, id.find('.')));
                    }
    auto include = [&](const std::string& entity, const Json& ref) {
        const auto id = entity.substr(0, entity.find('.'));
        if (used.erase(id)) {
            auto projection = ref;
            projection["id"] = id;
            add["projections"].push_back(std::move(projection));
        }
    };
    for (const auto& vertex : m_supportVertices)
        if (!m_solved->point(vertex.hit.id))
            include(vertex.hit.id, vertex.ref);
    for (const auto& edge : m_supportEdges)
        if (!edge.id.empty() && !m_solved->curve(edge.id))
            include(edge.id, edge.ref);
}

const sk::Curve* SketchEditor::guideSource(const Snap& start) const
{
    const auto* sh = shown();
    if (!sh)
        return nullptr;
    const sk::Curve* source = sh->curve(!start.mid.empty() ? start.mid : start.curve);
    if (source && source->type == sk::CurveType::Line)
        return source;
    if (start.point.empty())
        return nullptr;
    for (auto it = sh->curves.rbegin(); it != sh->curves.rend(); ++it)
        if (!sh->isBuiltin(it->id) && it->type == sk::CurveType::Line &&
            (it->a == start.point || it->b == start.point))
            return &*it;
    return nullptr;
}

SketchEditor::Snap SketchEditor::snapAt(QPointF logical, const std::set<std::string>& ignore) const
{
    Snap sn = rawSnapAt(logical, ignore);
    const bool arcSlot = m_tool == Tool::SlotArc3 || m_tool == Tool::SlotArcCenter;
    if (!m_dragging && isSlotTool(m_tool) && m_clicks.size() == (arcSlot ? 3u : 2u) &&
        !sn.curve.empty() && sn.curve2.empty() && sn.quadrantCenter.empty()) {
        // A width pick near tangency should land exactly there even when
        // the pointer is a few pixels off the normal.
        SlotPath path, adjusted;
        double cx, cy;
        const auto* target = shown() ? shown()->curve(sn.curve) : nullptr;
        Snap contact = sn;
        if (target && m_tool != Tool::SlotOverall && slotPath(m_clicks, sn, path) && path.roundCenter(cx, cy) &&
            tangentContact(*shown(), *target, cx, cy, kSnapPx * pixelSize(logical), contact.u, contact.v) &&
            slotPath(m_clicks, contact, adjusted) && adjusted.contact == path.contact) {
            contact.infer = "tangent";
            contact.inferRef = sn.curve;
            contact.label = QStringLiteral("T");
            return contact;
        }
    }
    if (m_tool != Tool::SlotArcCenter || m_clicks.size() != 2 || m_dragging)
        return sn;
    // A snapped start fixes the sweep radius. For a free start, allow
    // a nearby endpoint to refine the radius within the snap tolerance.
    const auto& c = m_clicks[0];
    const double r = std::hypot(m_clicks[1].u - c.u, m_clicks[1].v - c.v);
    const double d = std::hypot(sn.u - c.u, sn.v - c.v);
    if (r < 1e-9 || std::abs(d - r) < 1e-7)
        return sn;
    const auto& start = m_clicks[1];
    const bool freeStart = start.point.empty() && start.curve.empty() && start.mid.empty() && !start.support.is_object();
    if (freeStart && (!sn.point.empty() || !sn.supportSuffix.empty() || sn.support.contains("vertices")) && d > 1e-9 &&
        std::abs(d-r) < kSnapPx * pixelSize(logical))
        return sn;
    // A curve hit must land at an intersection with the sweep circle.
    double u, v;
    if (!toSketch(logical, u, v))
        return sn;
    const double angle = std::atan2(sn.v - c.v, sn.u - c.u);
    Snap result{c.u + r * std::cos(angle), c.v + r * std::sin(angle)};
    double best = kSnapOnCurvePx * pixelSize(logical);
    auto accept = [&](double x, double y) {
        const double dist = std::hypot(x-u, y-v);
        if (dist >= best)
            return;
        best = dist;
        result.u = x;
        result.v = y;
        result.curve = sn.curve.empty() ? sn.mid : sn.curve;
        result.support = sn.support;
        result.label = sn.support.is_object() ? QStringLiteral("Edge") : QStringLiteral("On");
    };
    auto segment = [&](double ax, double ay, double bx, double by) {
        const double dx = bx-ax, dy = by-ay, len2 = dx*dx + dy*dy;
        if (len2 < 1e-16)
            return;
        const double t = ((c.u-ax)*dx + (c.v-ay)*dy) / len2;
        const double x = ax + t*dx - c.u, y = ay + t*dy - c.v;
        const double h2 = (r*r - x*x - y*y) / len2;
        if (h2 < -1e-12)
            return;
        const double h = std::sqrt(std::max(0., h2));
        for (const double f : {t-h, t+h})
            if (f >= 0 && f <= 1)
                accept(ax + f*dx, ay + f*dy);
    };
    auto roundTarget = [&](double cx, double cy, double radius, auto onSpan) {
        const double dx = cx - c.u, dy = cy - c.v, l = std::hypot(dx, dy);
        if (l < 1e-9 || l > r + radius || l < std::abs(r - radius))
            return;
        const double a = (r*r - radius*radius + l*l) / (2*l);
        const double h = std::sqrt(std::max(0., r*r - a*a));
        for (const double off : {h, -h}) {
            const double x = c.u + (dx*a - dy*off)/l, y = c.v + (dy*a + dx*off)/l;
            if (onSpan(std::atan2(y-cy, x-cx)))
                accept(x, y);
        }
    };
    const auto* sh = shown();
    const auto* target = sh ? sh->curve(sn.curve.empty() ? sn.mid : sn.curve) : nullptr;
    if (target && target->type == sk::CurveType::Line) {
        const auto *a = sh->point(target->a), *b = sh->point(target->b);
        if (a && b)
            segment(a->x, a->y, b->x, b->y);
    } else if (target && (target->type == sk::CurveType::Circle || target->type == sk::CurveType::Arc)) {
        const auto* center = sh->point(target->center);
        if (!center)
            return result;
        const auto arc = target->type == sk::CurveType::Arc ? std::optional{sk::arcShape(*sh, *target)} : std::nullopt;
        roundTarget(center->x, center->y, arc ? arc->r : target->radius, [&](double a) {
            return !arc || angleIn(a, arc->start, arc->end);
        });
    } else if (sn.support.contains("edges") && sn.supportSuffix.empty()) {
        for (const auto& edge : m_supportEdges) {
            if (edge.ref != sn.support)
                continue;
            if (edge.circular) {
                // Use the samples only to clip the span. A chord intersection
                // would miss the true edge and shift the slot on regeneration.
                roundTarget(edge.cx, edge.cy, edge.radius, [&](double a) {
                    double last = std::atan2(edge.path.front()[1]-edge.cy, edge.path.front()[0]-edge.cx);
                    for (size_t i = 1; i < edge.path.size(); ++i) {
                        const double next = std::atan2(edge.path[i][1]-edge.cy, edge.path[i][0]-edge.cx);
                        const double span = std::remainder(next-last, 2*kPi);
                        if (std::abs(std::remainder(a-last-span/2, 2*kPi)) <= std::abs(span/2)+1e-10)
                            return true;
                        last = next;
                    }
                    return false;
                });
            } else {
                for (size_t i = 1; i < edge.path.size(); ++i)
                    segment(edge.path[i-1][0], edge.path[i-1][1], edge.path[i][0], edge.path[i][1]);
            }
            break;
        }
    }
    return result;
}

SketchEditor::Snap SketchEditor::rawSnapAt(QPointF logical, const std::set<std::string>& ignore) const
{
    // SolidCraft's pipeline (its sketch_point_at and refine_snap): the first kind that matches
    // wins, kinds aren't weighed against each other by distance.
    Snap s;
    if (!toSketch(logical, s.u, s.v))
        return s;
    const double lu = s.u, lv = s.v;   // the cursor on the plane
    // A connected snap target can move during a solve. Don't chase its
    // preview position on the next mouse event.
    const sk::Sketch* sh = m_dragging ? m_solved.get() : shown();
    if (!sh)
        return s;
    const double px = pixelSize(logical);
    const double tol = kSnapPx * px;
    auto skipPoint = [&](const sk::Point& p) {
        return ignore.count(p.id) || (sh->isBuiltin(p.id) && p.id != sk::kOrigin) || offCurve(*sh, p.id);
    };
    auto skipCurve = [&](const sk::Curve& c) { return ignore.count(c.id) || sh->isBuiltin(c.id); };

    // 1. An existing point under the cursor: always, snapping off or not.
    {
        double best = kSnapPointPx * px;
        for (const sk::Point& p : sh->points) {
            if (skipPoint(p))
                continue;
            const double d = std::hypot(p.x - lu, p.y - lv);
            if (d < best) {
                best = d;
                s.point = p.id;
                s.u = p.x;
                s.v = p.y;
            }
        }
        // Compare corners with real sketch points before testing curves,
        // alignment guides or midpoints. Keep an existing point on a tie.
        if (!snapSuppressed() && (!midOnlyHeld() || m_dragging) && (placesPoints() || m_dragging))
            if (const auto* vertex = supportVertex(lu, lv, best))
                return vertexSnap(*vertex);
        if (!s.point.empty())
            return s;
    }
    // 2. Alt held: where the cursor is.
    if (snapSuppressed())
        return s;
    const bool midOnly = midOnlyHeld() && !m_dragging;
    // The tool's last point, and whether it's the line tool drawing from it.
    const Snap* prev = !m_dragging && placesPoints() && !m_clicks.empty() ? &m_clicks.back() : nullptr;
    const bool slotAxis = (m_tool == Tool::Slot || m_tool == Tool::SlotCenter || m_tool == Tool::SlotOverall) &&
                          m_clicks.size() == 1;
    const bool lineTool = prev && ((m_tool == Tool::Line && !arcMode()) || slotAxis);
    auto lineEnds = [&](const sk::Curve& c, const sk::Point*& a, const sk::Point*& b) {
        a = c.type == sk::CurveType::Line ? sh->point(c.a) : nullptr;
        b = c.type == sk::CurveType::Line ? sh->point(c.b) : nullptr;
        return a && b && std::hypot(b->x - a->x, b->y - a->y) > 1e-12;
    };
    auto midpoint = [&](double reach) {
        double best = 1e300;
        for (const sk::Curve& c : sh->curves) {
            const sk::Point *a, *b;
            if (skipCurve(c) || ignore.count(c.a) || ignore.count(c.b) || !lineEnds(c, a, b))
                continue;
            const double mx = (a->x + b->x) / 2, my = (a->y + b->y) / 2, d = std::hypot(mx - lu, my - lv);
            // On the line itself (a construction line's as any other), its middle is reached from
            // further off (CleanCAD's, as Fusion's marker: there to find without hunting for it).
            double t;
            const bool onLine = distSeg(lu, lv, a->x, a->y, b->x, b->y, t) < tol;
            // An extended midpoint magnet must not steal a line's intended
            // perpendicular landing on a neighbouring span.
            const bool guiding = lineTool && !midOnly && guideSource(*prev);
            if (d < (onLine && !guiding ? 2.5 : 1.0) * reach && d < best) {
                best = d;
                s.mid = c.id;
                s.u = mx;
                s.v = my;
                s.label = QStringLiteral("Mid");
            }
        }
        return !s.mid.empty();
    };
    if (midOnly) {
        // Shift: midpoints only, from a little further off; nothing else but the grid.
        if (midpoint(1.5 * tol))
            return s;
    } else {
        // 3. Where two curves cross (lines, circles, arcs).
        {
            struct C {
                const sk::Curve* c;
                bool line;
                double ax, ay, bx, by;      // a line's ends
                double cx, cy, r, a0, a1;   // a circle / arc (a0 > a1: whole circle)
            };
            std::vector<C> near;
            for (const sk::Curve& c : sh->curves) {
                if (skipCurve(c))
                    continue;
                C k{&c, c.type == sk::CurveType::Line, 0, 0, 0, 0, 0, 0, 0, 1, 0};
                double d = 1e300;
                if (k.line) {
                    const sk::Point *a = sh->point(c.a), *b = sh->point(c.b);
                    if (!a || !b)
                        continue;
                    k.ax = a->x, k.ay = a->y, k.bx = b->x, k.by = b->y;
                    double t;
                    d = distSeg(lu, lv, k.ax, k.ay, k.bx, k.by, t);
                } else if (c.type == sk::CurveType::Circle || c.type == sk::CurveType::Arc) {
                    const sk::Point* ctr = sh->point(c.center);
                    if (!ctr)
                        continue;
                    k.cx = ctr->x, k.cy = ctr->y;
                    if (c.type == sk::CurveType::Circle) {
                        k.r = c.radius;
                    } else {
                        const sk::ArcShape a = sk::arcShape(*sh, c);
                        k.r = a.r, k.a0 = a.start, k.a1 = a.end;
                    }
                    d = std::abs(std::hypot(lu - k.cx, lv - k.cy) - k.r);
                } else {
                    continue;
                }
                if (d < 3 * tol)
                    near.push_back(k);
            }
            auto onArc = [&](const C& k, double x, double y) {
                return k.a0 > k.a1 || angleIn(std::atan2(y - k.cy, x - k.cx), k.a0, k.a1);
            };
            auto onSeg = [](const C& k, double x, double y) {
                const double dx = k.bx - k.ax, dy = k.by - k.ay, l2 = dx * dx + dy * dy;
                const double t = l2 > 0 ? ((x - k.ax) * dx + (y - k.ay) * dy) / l2 : -1;
                return t > 1e-6 && t < 1 - 1e-6;   // not at an end (ends are points)
            };
            double best = tol;
            auto consider = [&](const C& p, const C& q, double x, double y) {
                const double d = std::hypot(x - lu, y - lv);
                if (d < best) {
                    best = d;
                    s.u = x;
                    s.v = y;
                    s.curve = p.c->id;
                    s.curve2 = q.c->id;
                    s.label = QStringLiteral("X");
                }
            };
            for (size_t i = 0; i < near.size(); ++i)
                for (size_t j = i + 1; j < near.size(); ++j) {
                    const C &p = near[i], &q = near[j];
                    if (p.line && q.line) {
                        const double rx = p.bx - p.ax, ry = p.by - p.ay, qx = q.bx - q.ax, qy = q.by - q.ay;
                        const double den = rx * qy - ry * qx;
                        if (std::abs(den) < 1e-12)
                            continue;
                        const double t = ((q.ax - p.ax) * qy - (q.ay - p.ay) * qx) / den;
                        const double x = p.ax + t * rx, y = p.ay + t * ry;
                        if (onSeg(p, x, y) && onSeg(q, x, y))
                            consider(p, q, x, y);
                    } else if (p.line != q.line) {
                        const C& l = p.line ? p : q;
                        const C& c = p.line ? q : p;
                        const double dx = l.bx - l.ax, dy = l.by - l.ay;
                        const double fx = l.ax - c.cx, fy = l.ay - c.cy;
                        const double A = dx * dx + dy * dy, B = 2 * (fx * dx + fy * dy), Cc = fx * fx + fy * fy - c.r * c.r;
                        const double disc = B * B - 4 * A * Cc;
                        if (A < 1e-18 || disc < 0)
                            continue;
                        for (double sg : {-1.0, 1.0}) {
                            const double t = (-B + sg * std::sqrt(disc)) / (2 * A);
                            const double x = l.ax + t * dx, y = l.ay + t * dy;
                            if (onSeg(l, x, y) && onArc(c, x, y))
                                consider(p, q, x, y);
                        }
                    } else {
                        const double dx = q.cx - p.cx, dy = q.cy - p.cy, d = std::hypot(dx, dy);
                        if (d < 1e-12 || d > p.r + q.r || d < std::abs(p.r - q.r))
                            continue;
                        const double a = (p.r * p.r - q.r * q.r + d * d) / (2 * d);
                        const double h = std::sqrt(std::max(0.0, p.r * p.r - a * a));
                        const double mx = p.cx + a * dx / d, my = p.cy + a * dy / d;
                        for (double sg : {-1.0, 1.0}) {
                            const double x = mx - sg * h * dy / d, y = my + sg * h * dx / d;
                            if (onArc(p, x, y) && onArc(q, x, y))
                                consider(p, q, x, y);
                        }
                    }
                }
            if (!s.curve2.empty())
                return s;
        }
        // 4. A line's midpoint.
        if (midpoint(tol))
            return s;
        // Quadrants are point-on-circle plus alignment with the centre. Prefer
        // actual intersections and endpoints, including on very small circles.
        double quadrantDistance = 1.35 * tol;
        for (const auto& c : sh->curves) {
            if (skipCurve(c) || ignore.count(c.center))
                continue;
            visitQuadrants(*sh, c, lu, lv, quadrantDistance, [&](double x, double y, bool vertical) {
                const double d = std::hypot(x-lu, y-lv);
                if (d < quadrantDistance) {
                    quadrantDistance = d;
                    s.u = x;
                    s.v = y;
                    s.curve = c.id;
                    s.quadrantCenter = c.center;
                    s.quadrantVertical = vertical;
                    s.label = QStringLiteral("Quadrant");
                }
            });
        }
        if (!s.quadrantCenter.empty() && (!lineTool || slotAxis))
            return s;
        const Snap quadrant = s;
        if (!s.quadrantCenter.empty()) {
            s = Snap{};
            s.u = lu;
            s.v = lv;
        }
        // Circles and arcs, as the line tool's inferences see them.
        struct Round {
            const sk::Curve* c;
            double cx, cy, r, a0, a1;   // an arc: its span (counter-clockwise), else the full turn
        };
        auto roundOf = [&](const sk::Curve& c, Round& out) {
            if (skipCurve(c) || (c.type != sk::CurveType::Circle && c.type != sk::CurveType::Arc))
                return false;
            if (c.type == sk::CurveType::Circle) {
                const sk::Point* ctr = sh->point(c.center);
                if (!ctr || c.radius <= 1e-9)
                    return false;
                out = {&c, ctr->x, ctr->y, c.radius, 0, 2 * kPi};
                return true;
            }
            const sk::ArcShape as = sk::arcShape(*sh, c);
            if (as.r <= 1e-9)
                return false;
            out = {&c, as.cx, as.cy, as.r, as.start, as.end};
            return true;
        };
        auto onSpan = [](const Round& r, double ang) {
            double t = ang - r.a0;
            while (t < 0)
                t += 2 * kPi;
            while (t >= 2 * kPi)
                t -= 2 * kPi;
            return t <= r.a1 - r.a0 + 1e-9;
        };
        auto guide = [&](double au, double av, double bu, double bv) {
            s.guide = true;
            s.g0u = au, s.g0v = av, s.g1u = bu, s.g1v = bv;
        };
        Snap slotCue;
        if (lineTool) {
            const Snap& a = *prev;
            // Keep a real endpoint attachment even when a direction cue is
            // active. Intersect the cue with the finite destination segment.
            const auto* source = guideSource(a);
            const sk::Point *sa, *sb;
            Snap cue;
            double cueDistance = tol;
            if (source && lineEnds(*source, sa, sb) && std::hypot(lu-a.u, lv-a.v) > 2*tol) {
                const double len = std::hypot(sb->x-sa->x, sb->y-sa->y);
                for (int i = 0; i < 2; ++i) {
                    const double dx = (i == 0 ? sb->x-sa->x : sa->y-sb->y) / len;
                    const double dy = (i == 0 ? sb->y-sa->y : sb->x-sa->x) / len;
                    const double t = dx*(lu-a.u) + dy*(lv-a.v);
                    const double d = std::hypot(a.u+dx*t-lu, a.v+dy*t-lv);
                    if (d >= cueDistance)
                        continue;
                    cueDistance = d;
                    cue.u = a.u+dx*t;
                    cue.v = a.v+dy*t;
                    cue.infer = i == 0 ? "parallel" : "perpendicular";
                    cue.inferRef = source->id;
                    cue.label = i == 0 ? QStringLiteral("//") : QStringLiteral("\u22a5");
                    cue.guide = true;
                    cue.g0u = a.u;
                    cue.g0v = a.v;
                    cue.g1u = cue.u;
                    cue.g1v = cue.v;
                }
            }
            double closest = kSnapOnCurvePx * px;
            for (const auto& c : sh->curves) {
                const sk::Point *p, *q;
                if (skipCurve(c) || !lineEnds(c, p, q))
                    continue;
                double t;
                const double d = distSeg(lu, lv, p->x, p->y, q->x, q->y, t);
                if (d >= closest)
                    continue;
                closest = d;
                s.curve = c.id;
                s.u = p->x + t*(q->x-p->x);
                s.v = p->y + t*(q->y-p->y);
                s.label = QStringLiteral("On");
                s.infer.clear();
                s.inferRef.clear();
                s.guide = false;
                if (!cue.guide || &c == source)
                    continue;
                const double dx = cue.u-a.u, dy = cue.v-a.v;
                const double den = (q->x-p->x)*dy - (q->y-p->y)*dx;
                if (std::abs(den) < 1e-10)
                    continue;
                const double along = ((a.u-p->x)*dy - (a.v-p->y)*dx)/den;
                const double x = p->x + along*(q->x-p->x), y = p->y + along*(q->y-p->y);
                if (along >= 0 && along <= 1 && std::hypot(x-lu,y-lv) < 1.75*tol) {
                    s.u = x;
                    s.v = y;
                    s.infer = cue.infer;
                    s.inferRef = cue.inferRef;
                    guide(a.u,a.v,x,y);
                }
            }
            if (!s.curve.empty())
                return s;
            if (cue.guide && !slotAxis)
                return cue;
            // A guide must not mask a slot centre landing on a round edge
            // or a support face. Keep it as a fallback for empty space.
            slotCue = cue;
            // 6. Tangent ("T"): started on a circle / arc (or off an arc's end), along its tangent
            // there (within 3 degrees, CleanCAD's); else drawn towards one, its tangent point from
            // the start, near the cursor.
            for (const sk::Curve& c : sh->curves) {
                Round r;
                if (!roundOf(c, r))
                    continue;
                const bool startsOn = a.curve == c.id || (!a.point.empty() && (a.point == c.a || a.point == c.b));
                if (!startsOn)
                    continue;
                const double nx = a.u - r.cx, ny = a.v - r.cy, nl = std::hypot(nx, ny);
                const double wx = lu - a.u, wy = lv - a.v, wl = std::hypot(wx, wy);
                if (nl < 1e-9 || wl < 2 * tol)
                    continue;
                const double tx = -ny / nl, ty = nx / nl;
                if (std::abs(wx * ty - wy * tx) / wl < std::sin(3.0 * kPi / 180)) {
                    const double along = wx * tx + wy * ty;
                    s.u = a.u + tx * along;
                    s.v = a.v + ty * along;
                    s.infer = "tangent";
                    s.inferRef = c.id;
                    s.label = QStringLiteral("T");
                    guide(a.u, a.v, s.u, s.v);
                    return s;
                }
            }
            {
                double best = tol;
                Snap t;
                for (const sk::Curve& c : sh->curves) {
                    Round r;
                    if (!roundOf(c, r) || a.curve == c.id || (!a.point.empty() && (a.point == c.a || a.point == c.b)))
                        continue;
                    const double dx = a.u - r.cx, dy = a.v - r.cy, dd = std::hypot(dx, dy);
                    if (dd <= r.r * (1 + 1e-9))
                        continue;
                    const double base = std::atan2(dy, dx), alpha = std::acos(r.r / dd);
                    for (double sg : {1.0, -1.0}) {
                        const double ang = base + sg * alpha;
                        const double x = r.cx + r.r * std::cos(ang), y = r.cy + r.r * std::sin(ang);
                        const double dc = std::hypot(x - lu, y - lv);
                        if (dc < best && dc < quadrantDistance && onSpan(r, ang)) {
                            best = dc;
                            t = Snap{};
                            t.u = x;
                            t.v = y;
                            t.curve = c.id;   // on it there (a new point)
                            t.infer = "tangent";
                            t.inferRef = c.id;
                            t.label = QStringLiteral("T");
                        }
                    }
                }
                if (!t.infer.empty()) {
                    s = t;
                    guide(a.u, a.v, s.u, s.v);
                    return s;
                }
            }
            if (!quadrant.quadrantCenter.empty())
                return quadrant;
            // 7. Through a circle's / arc's centre ("Ctr"): on the centre, on the far rim, or on
            // the radial line past the centre (a chord that misses it, or stops short, is left alone).
            {
                double best = tol;
                Snap t;
                for (const sk::Curve& c : sh->curves) {
                    Round r;
                    if (!roundOf(c, r))
                        continue;
                    const double ox = r.cx - a.u, oy = r.cy - a.v, d = std::hypot(ox, oy);
                    if (d < 1e-9)
                        continue;   // standing on the centre: every way goes through it
                    const double dx = ox / d, dy = oy / d;
                    const double wx = lu - a.u, wy = lv - a.v;
                    const double off = std::abs(wx * dy - wy * dx), along = wx * dx + wy * dy;
                    if (off > tol || along < tol)
                        continue;
                    const bool past = along + tol >= d;
                    const double fx = a.u + dx * (d + r.r), fy = a.v + dy * (d + r.r);
                    const bool farOn = onSpan(r, std::atan2(fy - r.cy, fx - r.cx));
                    const bool nearRim = std::abs(std::hypot(lu - r.cx, lv - r.cy) - r.r) < 0.8 * tol;
                    const double toFar = std::hypot(fx - lu, fy - lv), toCtr = std::hypot(r.cx - lu, r.cy - lv);
                    const bool rim = nearRim && farOn && past && toFar <= tol;
                    Snap q;
                    q.infer = "center";
                    q.inferRef = c.id;
                    q.label = QStringLiteral("Ctr");
                    if (rim && (toCtr > tol || toFar <= toCtr)) {
                        q.u = fx;
                        q.v = fy;
                        q.curve = c.id;
                    } else if (toCtr <= tol || (past && std::hypot(a.u + dx * along - r.cx, a.v + dy * along - r.cy) <= tol)) {
                        q.u = r.cx;   // on the centre: that point, which the line then ends on
                        q.v = r.cy;
                        q.point = c.center;
                        q.infer.clear();
                    } else if (past) {
                        q.u = a.u + dx * along;
                        q.v = a.v + dy * along;
                    } else {
                        continue;
                    }
                    const double dist = std::hypot(q.u - lu, q.v - lv);
                    if (std::hypot(q.u - a.u, q.v - a.v) > 1e-6 && dist <= best) {
                        best = dist;
                        t = q;
                    }
                }
                if (!t.label.isEmpty()) {
                    s = t;
                    guide(a.u, a.v, s.u, s.v);
                    return s;
                }
            }
        }
        // 8. On a curve: exact for lines, circles and arcs; the drawn polyline of the rest.
        {
            const Hit h = hitGeometry(logical, ignore);
            // 10 px either side (Fusion's reach: a line ended "on" another one takes it without hunting for the pixel).
            double best = kSnapOnCurvePx * px;
            for (const sk::Curve& c : sh->curves) {
                if (skipCurve(c))
                    continue;
                double d = 1e300, nu = lu, nv = lv;
                if (c.type == sk::CurveType::Line) {
                    const sk::Point *a = sh->point(c.a), *b = sh->point(c.b);
                    if (!a || !b)
                        continue;
                    double t;
                    d = distSeg(lu, lv, a->x, a->y, b->x, b->y, t);
                    nu = a->x + t * (b->x - a->x);
                    nv = a->y + t * (b->y - a->y);
                } else if (c.type == sk::CurveType::Circle || c.type == sk::CurveType::Arc) {
                    const sk::Point* ctr = sh->point(c.center);
                    if (!ctr)
                        continue;
                    const double r = c.type == sk::CurveType::Circle ? c.radius : sk::arcShape(*sh, c).r;
                    const double ang = std::atan2(lv - ctr->y, lu - ctr->x);
                    if (c.type == sk::CurveType::Arc) {
                        const sk::ArcShape as = sk::arcShape(*sh, c);
                        if (!angleIn(ang, as.start, as.end))
                            continue;
                    }
                    d = std::abs(std::hypot(lu - ctr->x, lv - ctr->y) - r);
                    nu = ctr->x + r * std::cos(ang);
                    nv = ctr->y + r * std::sin(ang);
                } else if (h.kind == Kind::Curve && h.id == c.id) {
                    nu = h.u;
                    nv = h.v;
                    d = std::hypot(nu - lu, nv - lv);
                } else {
                    continue;
                }
                if (d < best) {
                    best = d;
                    s.curve = c.id;
                    s.u = nu;
                    s.v = nv;
                    s.label = QStringLiteral("On");
                }
            }
            if (!s.curve.empty())
                return s;
        }
        // Project only the supporting face edge used by the finished gesture.
        // No body curves are copied into the user's profile.
        if ((placesPoints() || m_dragging) && !m_supportEdges.empty()) {
            double best = kSnapOnCurvePx * px;
            int rank = 2;
            for (const auto& edge : m_supportEdges) {
                auto consider = [&](double x, double y, int priority, const char* suffix, const char* label) {
                    const double d = std::hypot(x-lu, y-lv);
                    if (d > kSnapOnCurvePx * px || priority > rank || (priority == rank && d >= best))
                        return;
                    rank = priority;
                    best = d;
                    s.u = x;
                    s.v = y;
                    s.support = edge.ref;
                    s.supportSuffix = suffix;
                    s.label = QString::fromLatin1(label);
                };
                const auto& a = edge.path.front();
                const auto& b = edge.path.back();
                if (edge.circular)
                    consider(edge.cx, edge.cy, 0, ".c", "Center");
                if (edge.path.size() == 2)
                    consider((a[0]+b[0])/2, (a[1]+b[1])/2, 1, "", "Mid");
                for (size_t k = 1; k < edge.path.size(); ++k) {
                    const auto &p = edge.path[k-1], &q = edge.path[k];
                    double t;
                    distSeg(lu, lv, p[0], p[1], q[0], q[1], t);
                    double x = p[0]+t*(q[0]-p[0]), y = p[1]+t*(q[1]-p[1]);
                    if (edge.circular) {
                        const double angle = std::atan2(y-edge.cy, x-edge.cx);
                        x = edge.cx + edge.radius * std::cos(angle);
                        y = edge.cy + edge.radius * std::sin(angle);
                    }
                    consider(x, y, 2, "", "Edge");
                }
            }
            if (!s.support.is_null())
                return s;
        }
        if (slotCue.guide)
            return slotCue;
        // The free coordinate still follows the grid.
        const bool gridOn = m_display.grid && m_display.snap && gridStep() > 0;
        const auto go = gridOrigin();
        auto onGrid = [&](double x, int axis) {
            const double g = gridStep();
            return gridOn ? go[size_t(axis)] + std::round((x - go[size_t(axis)]) / g) * g : x;
        };
        // 9. Level or plumb with the tool's last point ("H" / "V"); the line tool's within 2.5
        // degrees too. (Not for a rectangle's corner: it would be flat.)
        if (prev && m_tool != Tool::Rectangle && m_tool != Tool::CenterRectangle) {
            const double dx = std::abs(lu - prev->u), dy = std::abs(lv - prev->v);
            const double slope = std::tan(2.5 * kPi / 180);
            const bool line = m_tool == Tool::Line || m_tool == Tool::MidpointLine || slotAxis;
            if ((dy < tol && dx > tol) || (line && dx > tol && dy < dx * slope)) {
                s.u = onGrid(lu, 0);
                s.v = prev->v;
                s.label = QStringLiteral("H");
                return s;
            }
            if ((dx < tol && dy > tol) || (line && dy > tol && dx < dy * slope)) {
                s.u = prev->u;
                s.v = onGrid(lv, 1);
                s.label = QStringLiteral("V");
                return s;
            }
        }
        // 10. The line tool: parallel or perpendicular to a line, or on a line's extension.
        if (lineTool) {
            const Snap& a = *prev;
            const double vx = lu - a.u, vy = lv - a.v;
            if (std::hypot(vx, vy) >= 2 * tol) {
                double best = 1e300;
                Snap t;
                for (const sk::Curve& c : sh->curves) {
                    const sk::Point *pa, *pb;
                    if (skipCurve(c) || (c.construction && !c.projected) || !lineEnds(c, pa, pb))
                        continue;
                    const double len = std::hypot(pb->x - pa->x, pb->y - pa->y);
                    const double ux = (pb->x - pa->x) / len, uy = (pb->y - pa->y) / len;
                    // Axis-aligned directions are H / V's business.
                    const bool axis = std::abs(ux) < 1e-9 || std::abs(uy) < 1e-9;
                    const bool touches = std::hypot(pa->x - a.u, pa->y - a.v) < 1e-9 || std::hypot(pb->x - a.u, pb->y - a.v) < 1e-9 ||
                                         (!a.point.empty() && (a.point == c.a || a.point == c.b));
                    for (int kind = 0; kind < 2 && !axis; ++kind) {
                        if (kind == 0 && touches)
                            continue;   // parallel to the line it starts from: that's the line
                        const double dx = kind == 0 ? ux : -uy, dy = kind == 0 ? uy : ux;
                        const double along = vx * dx + vy * dy;
                        const double x = a.u + dx * along, y = a.v + dy * along, e = std::hypot(x - lu, y - lv);
                        if (e < tol && e < best) {
                            best = e;
                            t = Snap{};
                            t.u = x;
                            t.v = y;
                            t.infer = kind == 0 ? "parallel" : "perpendicular";
                            t.inferRef = c.id;
                            t.label = kind == 0 ? QStringLiteral("//") : QStringLiteral("⊥");
                            const double sg = along < 0 ? -1 : 1, run = 6 * tol;
                            t.guide = true;
                            t.g0u = a.u - dx * sg * run, t.g0v = a.v - dy * sg * run;
                            t.g1u = x + dx * sg * run, t.g1v = y + dy * sg * run;
                        }
                    }
                    // The extension: past its ends, on the line through it.
                    const double sAlong = (lu - pa->x) * ux + (lv - pa->y) * uy;
                    if ((sAlong < -tol || sAlong > len + tol) && !touches) {
                        const double x = pa->x + ux * sAlong, y = pa->y + uy * sAlong, e = std::hypot(x - lu, y - lv);
                        if (e < 0.8 * tol && e * 0.9 < best) {
                            best = e * 0.9;
                            t = Snap{};
                            t.u = x;
                            t.v = y;
                            t.curve = c.id;   // on the line (it reaches past its ends)
                            t.label = QStringLiteral("Ext");
                            t.guide = true;
                            const sk::Point* from = sAlong < 0 ? pa : pb;
                            t.g0u = from->x, t.g0v = from->y, t.g1u = x, t.g1v = y;
                        }
                    }
                }
                if (!t.label.isEmpty()) {
                    s = t;
                    return s;
                }
            }
        }
    }
    // 11. In line with another point, straight across or up (Fusion's, CleanCAD's: shown dotted,
    // no constraint); the grid for the rest.
    if (placesPoints() && !m_dragging && !midOnly) {
        const double reach = 6 * px;
        double bx = reach, by = reach;
        for (const sk::Point& p : sh->points) {
            if (skipPoint(p))
                continue;
            if (std::abs(p.x - lu) < bx && std::abs(p.y - lv) > reach) {
                bx = std::abs(p.x - lu);
                s.alignX = p.id;
            }
            if (std::abs(p.y - lv) < by && std::abs(p.x - lu) > reach) {
                by = std::abs(p.y - lv);
                s.alignY = p.id;
            }
        }
        if (const sk::Point* p = s.alignX.empty() ? nullptr : sh->point(s.alignX))
            s.u = p->x;
        if (const sk::Point* p = s.alignY.empty() ? nullptr : sh->point(s.alignY))
            s.v = p->y;
    }
    // 12. The grid (palette Snap off, or no grid: where the cursor is).
    if (placesPoints() && !m_dragging && m_display.grid && m_display.snap) {
        const double g = gridStep();
        if (g > 0) {
            const auto o = gridOrigin();   // (the model's origin: the grid lines up with it)
            if (s.alignX.empty())
                s.u = o[0] + std::round((s.u - o[0]) / g) * g;
            if (s.alignY.empty())
                s.v = o[1] + std::round((s.v - o[1]) / g) * g;
            s.grid = s.alignX.empty() && s.alignY.empty();
        }
    }
    return s;
}

bool SketchEditor::trackPosition(const std::string& ref, double& u, double& v) const
{
    const sk::Sketch* s = shown();
    if (!s || ref.size() < 3)
        return false;
    const std::string id = ref.substr(2);
    if (ref[0] == 'p') {
        const sk::Point* p = s->point(id);
        if (!p)
            return false;
        u = p->x;
        v = p->y;
        return true;
    }
    const sk::Curve* c = s->curve(id);
    if (!c || s->isBuiltin(c->id) || (c->projected && !m_display.projected))
        return false;
    if (c->type == sk::CurveType::Line) {
        const sk::Point *a = s->point(c->a), *b = s->point(c->b);
        if (!a || !b)
            return false;
        u = (a->x + b->x) / 2;
        v = (a->y + b->y) / 2;
        return true;
    }
    if (c->type == sk::CurveType::Circle || c->type == sk::CurveType::Arc)
        if (const sk::Point* p = s->point(c->center)) {
            u = p->x;
            v = p->y;
            return true;
        }
    return false;
}

void SketchEditor::updateTracking(QPointF logical)
{
    // SolidCraft's tracking: the two references the cursor went near last. Not while snapping is
    // off, or a drag is on.
    const sk::Sketch* s = shown();
    if (!s || snapSuppressed() || m_dragging) {
        m_track.clear();
        return;
    }
    // Points are references only while a drawing tool waits for one: else they're let go.
    const bool points = placesPoints();
    if (!points)
        m_track.erase(std::remove_if(m_track.begin(), m_track.end(), [](const std::string& r) { return r[0] == 'p'; }),
                      m_track.end());
    auto* view = m_viewport->view();
    auto screen = [&](double u, double v, QPointF& at) { return view->toPixels(toWorld(u, v), at); };
    double nearest = kTrackWakePx;
    std::string wake;
    // Centres and midpoints first, so a point on one of them names the curve.
    for (const sk::Curve& c : s->curves) {
        double u, v;
        QPointF at;
        if (!trackPosition("c:" + c.id, u, v) || !screen(u, v, at))
            continue;
        const double d = std::hypot(at.x() - logical.x(), at.y() - logical.y());
        if (d < nearest) {
            nearest = d;
            wake = "c:" + c.id;
        }
    }
    if (points)
        for (const sk::Point& p : s->points) {
            QPointF at;
            if (s->isBuiltin(p.id) || offCurve(*s, p.id) || !screen(p.x, p.y, at))
                continue;   // (not the origin: the axes run through it)
            const double d = std::hypot(at.x() - logical.x(), at.y() - logical.y());
            if (d < nearest) {
                nearest = d;
                wake = "p:" + p.id;
            }
        }
    if (!wake.empty()) {
        // The newest first; going back to the older one swaps them; a third drops the oldest.
        if (m_track.size() > 1 && m_track[1] == wake)
            std::swap(m_track[0], m_track[1]);
        else if (m_track.empty() || m_track[0] != wake)
            m_track.insert(m_track.begin(), wake);
        if (m_track.size() > 2)
            m_track.resize(2);
    }
    // What's gone (deleted, undone) goes.
    double u, v;
    m_track.erase(std::remove_if(m_track.begin(), m_track.end(), [&](const std::string& r) { return !trackPosition(r, u, v); }),
                  m_track.end());
}

QString SketchEditor::describeConstraint(const std::string& id) const
{
    const sk::Sketch* s = shown();
    if (!s)
        return {};
    QString what;
    std::vector<std::string> refs;
    for (const sk::Constraint& k : s->constraints)
        if (k.id == id) {
            what = QString::fromUtf8(sk::constraintTypeName(k.type));
            refs = k.refs;
            break;
        }
    if (what.isEmpty())
        for (const sk::Dimension& d : s->dimensions)
            if (d.id == id) {
                what = QString::fromUtf8(sk::dimensionTypeName(d.type));
                refs = d.refs;
                break;
            }
    if (what.isEmpty())
        return {};
    what[0] = what[0].toUpper();
    QStringList on;
    for (const std::string& r : refs)
        on << QString::fromStdString(r);
    QString text = tr("%1 (%2: %3)").arg(what, QString::fromStdString(id), on.join(QStringLiteral(", ")));
    if (m_conflicts.count(id))
        text += tr(": in conflict with what was just refused");
    else if (m_failed.count(id))
        text += tr(": doesn't hold (the constraints in red can't all be met)");
    else if (m_redundant.count(id)) {
        QStringList by;
        if (auto it = m_impliedBy.find(id); it != m_impliedBy.end())
            for (const std::string& b : it->second)
                by << QString::fromStdString(b);
        text += by.isEmpty() ? tr(", redundant: already implied by the fixed geometry")
                             : tr(", redundant: already implied by %1").arg(by.join(QStringLiteral(", ")));
    }
    return text;
}

std::array<double, 2> SketchEditor::gridOrigin() const
{
    // The model's origin in sketch coordinates (projected onto the plane).
    const gp_Vec d(m_frame.Location(), gp_Pnt(0, 0, 0));
    return {d.Dot(gp_Vec(m_frame.XDirection())), d.Dot(gp_Vec(m_frame.YDirection()))};
}

double SketchEditor::gridStep() const
{
    // An adaptive major spacing (1, 2, 5 x 10^n, at least ~70 px apart), 5 minor lines to it.
    const QPointF mid(m_viewport->view()->width() / 2.0, m_viewport->view()->height() / 2.0);
    const double px = pixelSize(mid);
    if (!(px > 0))
        return 0;
    const double want = 70 * px;
    const double e = std::pow(10.0, std::floor(std::log10(want)));
    double major = 10 * e;
    for (double m : {1.0, 2.0, 5.0, 10.0})
        if (m * e >= want) {
            major = m * e;
            break;
        }
    return major / 5;
}

bool SketchEditor::placesPoints() const
{
    if (m_paste)
        return true;
    switch (m_tool) {
    case Tool::Line: case Tool::MidpointLine: case Tool::Rectangle: case Tool::CenterRectangle: case Tool::Circle:
    case Tool::Arc3: case Tool::Point: case Tool::Slot: case Tool::Polygon: case Tool::TangentArc: case Tool::Ellipse:
    case Tool::Spline: case Tool::FitSpline: case Tool::Conic: case Tool::Rect3: case Tool::Circle2:
    case Tool::Circle3: case Tool::ArcCenter: case Tool::Text: case Tool::Move: case Tool::Copy:
    case Tool::CircumPolygon: case Tool::EdgePolygon: case Tool::SlotOverall: case Tool::SlotCenter:
    case Tool::SlotArc3: case Tool::SlotArcCenter:
    case Tool::Rotate: case Tool::Scale:
        return true;
    default:
        return false;
    }
}

// ---- Overlay ------------------------------------------------------------------------------

QString SketchEditor::num(double mm) const
{
    return units::format(mm, units::length(*m_doc->definition()), 1, 2, false);
}

QString SketchEditor::withUnit(const QString& text, const char* unit) const
{
    return units::input(text, unit, *m_doc->definition());
}

QString SketchEditor::dimensionText(const sk::Dimension& d) const
{
    const sk::Sketch* s = shown();
    double v = d.value;
    if (s)
        try {
            v = sk::measure(*s, d);
        } catch (const std::exception&) {
        }
    QString t;
    switch (d.type) {
    case sk::DimensionType::Angle: t = QString::number(v * 180 / kPi, 'f', 1) + QStringLiteral("°"); break;
    case sk::DimensionType::Radius: t = "R" + num(v); break;
    case sk::DimensionType::Diameter: t = QStringLiteral("⌀") + num(v); break;
    case sk::DimensionType::Distance: t = num(v); break;
    case sk::DimensionType::PathLength: t = "L " + num(v); break;
    case sk::DimensionType::MajorRadius: t = "R" + num(v); break;
    case sk::DimensionType::MinorRadius: t = "r" + num(v); break;
    case sk::DimensionType::Rho: t = QStringLiteral("ρ ") + QString::number(v, 'f', 2); break;
    }
    // An expression (other than a plain number) shows as fx:, as in Fusion.
    for (const Json& dd : m_data.value("dimensions", Json::array()))
        if (dd.value("id", "") == d.id && dd.contains("value") && m_result && m_result->definition) {
            const std::string param = dd["value"].is_string() ? dd["value"].get<std::string>() : std::string();
            if (const auto* p = m_result->definition->params.find(param)) {
                bool plain = false;
                QString(QString::fromStdString(p->expression)).remove(QRegularExpression("[a-z ]")).toDouble(&plain);
                if (!plain)
                    t = "fx: " + t;
            }
        }
    if (d.doubled)
        t = (t.startsWith("fx: ") ? QStringLiteral("fx: ⌀") + t.mid(4) : QStringLiteral("⌀") + t);
    return d.driven ? "(" + t + ")" : t;
}

void SketchEditor::dimensionAnchor(const sk::Sketch& s, const sk::Dimension& d, double& u, double& v) const
{
    if (!m_dimDrag.empty() && d.id == m_dimDrag) {
        u = m_dimDragU;
        v = m_dimDragV;
        return;
    }
    if (d.id == "$preview") {
        u = m_previewU;
        v = m_previewV;
        return;
    }
    for (const Json& dd : m_data.value("dimensions", Json::array())) {
        if (dd.value("id", "") != d.id)
            continue;
        DimFrame f, f0;
        const bool relative = dd.contains("off") && dd["off"].is_array() && dd["off"].size() == 2;
        const bool absolute = dd.contains("at") && dd["at"].is_array() && dd["at"].size() == 2;
        if (d.doubled && m_solved && &s == m_preview.get() && (relative || absolute)) {
            // A diameter label follows its axis. Stretching the measured
            // edge along that axis must not drag the label with its midpoint.
            for (const auto& ref : d.refs) {
                const auto* line = s.curve(ref);
                if (!line || !line->centerline)
                    continue;
                sk::Dimension axis;
                axis.refs = {ref};
                DimFrame oldAxis, newAxis;
                if (!dimensionFrame(*m_solved, axis, oldAxis) || !dimensionFrame(s, axis, newAxis) ||
                    !dimensionFrame(*m_solved, d, f0))
                    break;
                if (relative) {
                    f0.place(dd["off"], u, v);
                } else {
                    u = dd["at"][0].get<double>();
                    v = dd["at"][1].get<double>();
                }
                newAxis.place(oldAxis.offset(u, v), u, v);
                return;
            }
        }
        if (relative && dimensionFrame(s, d, f)) {
            // Relative to what it measures: it moves (and turns) with the geometry.
            f.place(dd["off"], u, v);
            return;
        }
        if (absolute) {
            u = dd["at"][0].get<double>();
            v = dd["at"][1].get<double>();
            // An older, absolute place: while dragging, it follows the geometry too (the drag
            // stores it relative).
            if (m_solved && &s == m_preview.get() && dimensionFrame(*m_solved, d, f0) &&
                dimensionFrame(s, d, f))
                f.place(f0.offset(u, v), u, v);
            return;
        }
    }
    // A default place: beside what it measures.
    const double off = 10 * pixelSize(m_cursor);
    if (d.type == sk::DimensionType::PathLength && !d.refs.empty()) {
        if (const auto* c = s.curve(d.refs.front())) {
            auto points = sk::sampleCurve(s, *c, 20);
            if (!points.empty()) {
                u = points[points.size() / 2][0] + off;
                v = points[points.size() / 2][1] + off;
                return;
            }
        }
    }
    auto P = [&](const std::string& id) {
        const sk::Point* p = s.point(id);
        return p ? std::pair<double, double>{p->x, p->y} : std::pair<double, double>{0, 0};
    };
    u = v = 0;
    try {
        if (d.type == sk::DimensionType::Radius || d.type == sk::DimensionType::Diameter) {
            const sk::Curve* c = s.curve(d.refs.at(0));
            const auto ctr = P(c->center);
            const double r = c->type == sk::CurveType::Circle ? c->radius : sk::arcShape(s, *c).r;
            u = ctr.first + (r + off) * std::cos(kPi / 4);
            v = ctr.second + (r + off) * std::sin(kPi / 4);
            return;
        }
        if (d.type == sk::DimensionType::MajorRadius || d.type == sk::DimensionType::MinorRadius) {
            const sk::EllipseShape e = sk::ellipseShape(s, *s.curve(d.refs.at(0)));
            const bool major = d.type == sk::DimensionType::MajorRadius;
            const double a = e.angle + (major ? 0 : kPi / 2), r = (major ? e.major : e.minor) / 2;
            u = e.cx + r * std::cos(a);
            v = e.cy + r * std::sin(a);
            return;
        }
        if (d.type == sk::DimensionType::Rho) {
            const sk::Curve* c = s.curve(d.refs.at(0));
            const auto m = P(c->apex), a = P(c->a), b = P(c->b);
            u = (2 * m.first + a.first + b.first) / 4;
            v = (2 * m.second + a.second + b.second) / 4;
            return;
        }
        if (d.type == sk::DimensionType::Angle) {
            const sk::Curve* a = s.curve(d.refs.at(0));
            const sk::Curve* b = s.curve(d.refs.at(1));
            const auto a0 = P(a->a), a1 = P(a->b), b0 = P(b->a), b1 = P(b->b);
            if (d.flip == -1 && b->id == sk::kAxisX && !d.vertex.empty() && s.point(d.vertex)) {
                const auto vertex = P(d.vertex);
                const double angle = std::atan2(a1.second - a0.second, a1.first - a0.first);
                u = vertex.first + 4 * off * std::cos(angle / 2);
                v = vertex.second + 4 * off * std::sin(angle / 2);
                return;
            }
            u = (a0.first + a1.first + b0.first + b1.first) / 4;
            v = (a0.second + a1.second + b0.second + b1.second) / 4;
            return;
        }
        std::pair<double, double> p, q;
        std::vector<std::string> seeds;
        const sk::Curve* c0 = s.curve(d.refs.at(0));
        const sk::Curve* c1 = d.refs.size() > 1 ? s.curve(d.refs[1]) : nullptr;
        bool twoLines = false;
        if (d.refs.size() == 1) {
            p = P(c0->a);
            q = P(c0->b);
            seeds = {c0->a, c0->b};
        } else {
            twoLines = lineLineSpan(s, c0, c1, p, q);
            if (!twoLines) {
                p = c0 ? (c0->type == sk::CurveType::Line ? P(c0->a) : P(c0->center)) : P(d.refs[0]);
                q = c1 ? (c1->type == sk::CurveType::Line ? P(c1->a) : P(c1->center)) : P(d.refs[1]);
            }
            for (const sk::Curve* c : {c0, c1})
                if (c)
                    seeds.insert(seeds.end(), {c->a, c->b, c->center});
            for (const std::string& r : d.refs)
                if (s.point(r))
                    seeds.push_back(r);
        }
        const double mx = (p.first + q.first) / 2, my = (p.second + q.second) / 2;
        if (twoLines) {
            // Across two lines (a slot's width): the value goes past the lines' ends, outside
            // the shape, where the dimension line runs clear of it.
            const sk::Point *a = s.point(c0->a), *b = s.point(c0->b);
            double tx = b->x - a->x, ty = b->y - a->y;
            const double tl = std::max(std::hypot(tx, ty), 1e-9);
            tx /= tl;
            ty /= tl;
            double out = outwardSide(s, seeds, mx, my, tx, ty);
            if (out == 0)
                out = 1;
            // Past the far end of the whole shape along the lines.
            double reach = tl / 2;
            std::set<std::string> in(seeds.begin(), seeds.end());
            for (const sk::Curve& c : s.curves)
                if (!c.construction && !s.isBuiltin(c.id) && (in.count(c.a) || in.count(c.b)))
                    for (const std::string* e : {&c.a, &c.b, &c.center})
                        if (const sk::Point* pt = s.point(*e)) {
                            double ext = ((pt->x - mx) * tx + (pt->y - my) * ty) * out;
                            if (c.type == sk::CurveType::Arc && e == &c.center)
                                ext += sk::arcShape(s, c).r;
                            reach = std::max(reach, ext);
                        }
            u = mx + tx * (reach + off * 2.2) * out;
            v = my + ty * (reach + off * 2.2) * out;
            return;
        }
        double dx = q.first - p.first, dy = q.second - p.second;
        if (d.orient == sk::Orientation::Horizontal)
            dy = 0;
        else if (d.orient == sk::Orientation::Vertical)
            dx = 0;
        const double l = std::max(std::hypot(dx, dy), 1e-9);
        const double nx = -dy / l, ny = dx / l;
        double side = outwardSide(s, seeds, mx, my, nx, ny);
        if (side == 0)
            side = 1;
        u = mx + nx * off * 2.2 * side;
        v = my + ny * off * 2.2 * side;
    } catch (const std::exception&) {
    }
}

Json SketchEditor::inspect() const
{
    Json j = Json::object();
    j["pierce_source"] = m_pierceSource;
    j["pierce_point"] = m_tool == Tool::Pierce && !m_picks.empty() ? m_picks.front().id : std::string();
    if (m_hoverSnap) {
        const Snap& s = *m_hoverSnap;
        j["snap"] = {{"label", s.label.toStdString()}, {"u", s.u}, {"v", s.v}, {"point", s.point}, {"curve", s.curve},
                     {"mid", s.mid}, {"curve2", s.curve2}, {"infer", s.infer}, {"infer_ref", s.inferRef}, {"grid", s.grid},
                     {"guide", s.guide}};
    } else {
        j["snap"] = nullptr;
    }
    j["label_shown"] = m_labelShown.toStdString();
    j["suppressed"] = snapSuppressed();
    j["mid_only"] = midOnlyHeld();
    j["support_edges"] = m_supportEdges.size();
    j["support_vertices"] = m_supportVertices.size();
    j["hover_id"] = m_hover.id;
    j["picked_ids"] = Json::array();
    for (const auto& h : m_picks)
        j["picked_ids"].push_back(h.id);
    j["tracking"] = m_track;
    j["guides"] = m_guidesShown;
    j["glyphs_shown"] = m_glyphsShown;   // the constraint glyphs by the cursor (Fusion's snap feedback)
    j["line_glyph"] = m_lineGlyph;       // "H" / "V" by a line being drawn level / plumb
    j["failed"] = std::vector<std::string>(m_failed.begin(), m_failed.end());
    j["redundant"] = std::vector<std::string>(m_redundant.begin(), m_redundant.end());
    j["conflicts"] = std::vector<std::string>(m_conflicts.begin(), m_conflicts.end());
    j["arc_mode"] = arcMode();
    // The tool machine: a drawing tool on (not Select), its clicks so far, the value boxes.
    j["tool_on"] = m_tool != Tool::Select || m_paste.has_value();
    j["selection"] = m_selection;
    if (m_paste)
        j["paste"] = {{"strokes", m_paste->strokes.size()}, {"points", m_paste->points.size()},
                      {"origin", {m_paste->u, m_paste->v}}};
    j["clicks"] = m_clicks.size();
    j["typing"] = typing();
    j["typed"] = {m_typed[0].toStdString(), m_typed[1].toStdString()};
    j["typed_field"] = m_typedField;
    j["typed_errors"] = {m_typedError[0].toStdString(), m_typedError[1].toStdString()};
    // The Dimension tool: what a click now would place ({"type", "orient", "refs"}), or null.
    j["drag_steps"] = m_dragSteps;
    j["group_drag"] = m_dragging && m_dragGroup;
    if (m_dragging && m_preview) {
        for (const auto& p : m_preview->points)
            if (!m_preview->isBuiltin(p.id))
                j["drag_points"][p.id] = {p.x, p.y};
        for (const auto& c : m_preview->curves)
            if (c.type == sk::CurveType::Circle)
                j["drag_radii"][c.id] = c.radius;
    }
    // The sketch's plane in the world: its origin, +X, +Y and normal.
    {
        const gp_Pnt o = m_frame.Location();
        const gp_Dir x = m_frame.XDirection(), y = m_frame.YDirection(), n = m_frame.Direction();
        j["frame"] = {{"origin", {o.X(), o.Y(), o.Z()}}, {"x", {x.X(), x.Y(), x.Z()}}, {"y", {y.X(), y.Y(), y.Z()}},
                      {"normal", {n.X(), n.Y(), n.Z()}}};
    }
    // The magic angle: the end its arrows stand at, each arrow's tip on screen (+X, +Y, -X, -Y), the one hovered, the one taken.
    j["magic_angle"] = nullptr;
    if (m_tool == Tool::Dimension && !m_magicPoint.empty())
        if (const sk::Sketch* s = shown())
            if (const sk::Point* p = s->point(m_magicPoint)) {
                Json tips = Json::array();
                const auto* view = m_viewport->view();
                QPointF c, e;
                if (view->toPixels(toWorld(p->x, p->y), c))
                    for (int k = 0; k < 4; ++k)
                        if (view->toPixels(toWorld(p->x + kMagicDirs[k][0], p->y + kMagicDirs[k][1]), e)) {
                            QPointF d = e - c;
                            d /= std::max(std::hypot(d.x(), d.y()), 1e-9);
                            const QPointF mid = c + d * ((kMagicGap + kMagicLen) / 2);
                            tips.push_back({mid.x(), mid.y()});
                        }
                j["magic_angle"] = {{"point", m_magicPoint}, {"arrows", tips}, {"dir", m_magicDir},
                                    {"hover", m_haveCursor ? magicArrowAt(m_cursor) : -1}};
            }
    if (m_filletPreview)
        j["fillet_preview"] = {{"point", m_filletPreview->point}, {"radius", m_filletPreview->radius},
                               {"similar", m_filletPreview->similar}, {"selected", m_filletPreview->on}};
    j["dimension_preview"] = nullptr;
    if (m_tool == Tool::Dimension && !m_picks.empty() && m_haveCursor) {
        double u, v;
        Json dim;
        sk::Dimension probe;
        if (toSketch(m_cursor, u, v) && buildDimension(u, v, dim, probe)) {
            j["dimension_preview"] = {{"type", dim.value("type", "")}, {"orient", dim.value("orient", "aligned")},
                                      {"refs", dim.value("refs", Json::array())}};
            if (probe.edge) {
                j["dimension_preview"]["edge"] = probe.edge == 1 ? "center" :
                    probe.side == sk::Dimension::OutsideSpan ? "outer" : "inner";
                j["dimension_preview"]["value"] = sk::measure(*pickGeometry(), probe);
            }
        }
    }
    // The Project tool: its picks, and the curves its preview shows (each as points along it).
    j["project_picks"] = m_projPicks;
    if (m_cmdProjLink && m_cmdProjConstruction) {   // (Project's / Intersect's options)
        j["project_linked"] = m_cmdProjLink->isChecked();
        j["project_construction"] = m_cmdProjConstruction->isChecked();
    }
    j["project_preview"] = m_projPreview.size();
    if (!m_projPreview.empty()) {
        QVector3D lo(1e30f, 1e30f, 1e30f), hi(-1e30f, -1e30f, -1e30f);
        for (const auto& curve : m_projPreview)
            for (const auto& p : curve) {
                const gp_Pnt w = m_frame.Location().Translated(gp_Vec(m_frame.XDirection()) * p[0] +
                                                              gp_Vec(m_frame.YDirection()) * p[1]);
                for (int i = 0; i < 3; ++i) {
                    lo[i] = std::min(lo[i], float(w.Coord(i + 1)));
                    hi[i] = std::max(hi[i], float(w.Coord(i + 1)));
                }
            }
        j["project_preview_bounds"] = {{lo.x(), lo.y(), lo.z()}, {hi.x(), hi.y(), hi.z()}};
    }
    return j;
}

void SketchEditor::rebuildOverlay()
{
    if (m_picks.empty() && !m_pendingDim)
        m_pickGeometry.reset();
    if (const QString q = quickMeasure(); q != m_quickMeasure) {
        m_quickMeasure = q;
        emit quickMeasureChanged(q);
    }
    cc::render::Overlay o;
    o.editingSketch = true;
    m_labelOf.clear();
    m_glyphOf.clear();
    m_labelShown.clear();
    m_guidesShown = 0;
    m_glyphsShown.clear();
    m_lineGlyph.clear();
    const sk::Sketch* s = shown();
    if (!s) {
        m_viewport->view()->setOverlay(std::move(o));
        return;
    }
    // A midline: long dashes and dots (Fusion's centerline), sized on screen.
    auto dashDot = [&](double u0, double v0, double u1, double v1, QColor c, float w) {
        const double l = std::hypot(u1 - u0, v1 - v0), ps = pixelSize(m_cursor);
        if (l < 1e-12 || !(ps > 0))
            return;
        const double dx = (u1 - u0) / l, dy = (v1 - v0) / l;
        const double dash = 12 * ps, gap = 3 * ps, dot = 2 * ps;
        for (double t = 0; t < l;) {
            const double e = std::min(l, t + dash);
            o.lines.push_back({toWorld(u0 + dx * t, v0 + dy * t), toWorld(u0 + dx * e, v0 + dy * e), c, w, false});
            t = e + gap;
            if (t >= l)
                break;
            const double f = std::min(l, t + dot);
            o.lines.push_back({toWorld(u0 + dx * t, v0 + dy * t), toWorld(u0 + dx * f, v0 + dy * f), c, w, false});
            t = f + gap;
        }
    };
    auto line = [&](double u0, double v0, double u1, double v1, QColor c, float w, bool dashed) {
        if (c == kPreview() && m_centerlineMode && (m_tool == Tool::Line || m_tool == Tool::MidpointLine)) {   // the line tool draws midlines
            dashDot(u0, v0, u1, v1, style::construction(), w);
            return;
        }
        if (m_constructionMode && c == kPreview()) {   // what the tool draws next is construction
            c = style::construction();
            dashed = true;
        }
        o.lines.push_back({toWorld(u0, v0), toWorld(u1, v1), c, w, dashed});
    };
    auto tri = [&](double u0, double v0, double u1, double v1, double u2, double v2, QColor c) {
        o.triangles.push_back({toWorld(u0, v0), toWorld(u1, v1), toWorld(u2, v2), c});
    };
    // A screen pixel in sketch units, at the middle of the view (where the eye is).
    const QPointF mid(m_viewport->view()->width() / 2.0, m_viewport->view()->height() / 2.0);
    const double px = pixelSize(mid);
    // Filled arrowheads, as Fusion's and SolidWorks' dimensions: tip at (x, y), pointing along (dx, dy); 8 px long, 5 wide.
    QColor arrowCol = style::dimArrow();
    const double arrowPx = theme::tokens().arrowLength;
    auto arrowHead = [&](double x, double y, double dx, double dy) {
        const double l = std::max(std::hypot(dx, dy), 1e-12), ux = dx / l, uy = dy / l;
        const double len = arrowPx * px, half = theme::tokens().arrowHalf * px;
        tri(x, y, x - ux * len - uy * half, y - uy * len + ux * half, x - ux * len + uy * half, y - uy * len - ux * half,
            arrowCol);
    };

    // The grid (theme.md 5.2): the view works it out each frame (decade spacing whose finer lines fade in with the zoom,
    // fading with distance and edge on), on the sketch's plane through the model's origin; the sketch's own X and Y over it
    // in the axes' colours.
    {
        cc::render::ViewWindow::GridSpec g;
        g.on = m_display.grid;
        const auto go = gridOrigin();
        g.origin = toWorld(go[0], go[1]);
        g.u = toWorld(1, 0) - toWorld(0, 0);
        g.v = toWorld(0, 1) - toWorld(0, 0);
        g.minor = theme::tokens().gridMinor;
        g.major = theme::tokens().gridMajor;
        m_viewport->view()->setGrid(0, g);
        const double reach = 4000 * px;
        line(-reach, 0, reach, 0, style::axisX(), 1.f, false);
        line(0, -reach, 0, reach, style::axisY(), 1.f, false);
    }
    if (m_result && m_result->finalState && m_display.profiles) {
        auto g = m_result->finalState->sketches.find(m_featureId);
        if (g != m_result->finalState->sketches.end() && g->second && (!m_preview || m_dragging))
            for (const auto& prof : m_dragging ? m_dragProfiles : g->second->profiles) {
                if (!prof.text.empty())
                    continue;
                for (const auto& t : style::profileTriangles(prof.face))
                    o.triangles.push_back({t[0], t[1], t[2], style::profileFill()});   // a very pale wash of the free blue
            }
    }
    // Fixed geometry is green (Fusion); points joined to other curves show no marker.
    std::set<std::string> fixedIds;
    std::map<std::string, int> endUses;
    for (const sk::Constraint& k : s->constraints) {
        if (k.type == sk::ConstraintType::Fix)
            fixedIds.insert(k.refs.begin(), k.refs.end());
        if (k.type == sk::ConstraintType::Coincident && k.refs.size() == 2 && s->point(k.refs[0]) && s->point(k.refs[1])) {
            endUses[k.refs[0]] += 2;
            endUses[k.refs[1]] += 2;
        }
    }
    for (const sk::Curve& c : s->curves) {
        if (s->isBuiltin(c.id))
            continue;
        if (!c.a.empty())
            ++endUses[c.a];
        if (!c.b.empty())
            ++endUses[c.b];
    }
    auto polyArc = [&](double cx, double cy, double r, double a0, double a1, QColor c, float w, bool dashed) {
        const int n = std::max(8, int(std::ceil((a1 - a0) / (2 * kPi) * 96)));
        for (int i = 0; i < n; ++i) {
            const double t0 = a0 + (a1 - a0) * i / n, t1 = a0 + (a1 - a0) * (i + 1) / n;
            line(cx + r * std::cos(t0), cy + r * std::sin(t0), cx + r * std::cos(t1), cy + r * std::sin(t1), c, w, dashed);
        }
    };
    const bool previewing = bool(m_preview);
    // What a constraint or dimension tool has picked so far: shown selected until it's applied.
    std::set<std::string> picked;
    for (const Hit& h : m_picks)
        picked.insert(h.id);
    for (const std::string& id : m_selection) {
        std::vector<std::string> pc, pp;
        if (patternParts(id, pc, pp))
            picked.insert(pc.begin(), pc.end());
    }
    if (m_panel) {
        picked.insert(m_cmdItems.begin(), m_cmdItems.end());
        for (const std::string* id : {&m_cmdLine, &m_cmdLine2, &m_cmdCenter, &m_cmdDir})
            if (!id->empty())
                picked.insert(*id);
    }
    // What the constraints that don't hold (or that a refused edit conflicted with) are on: red,
    // as SolidCraft draws it, so "the constraints in red" can be found.
    std::set<std::string> redGeom;
    auto redRefs = [&](const std::vector<std::string>& refs) {
        for (const std::string& r : refs) {
            redGeom.insert(r);
            if (const sk::Curve* c = s->curve(r))
                for (const std::string* p : {&c->a, &c->b, &c->center})
                    if (!p->empty())
                        redGeom.insert(*p);
        }
    };
    for (const sk::Constraint& k : s->constraints)
        if (m_failed.count(k.id) || m_conflicts.count(k.id))
            redRefs(k.refs);
    for (const sk::Dimension& d : s->dimensions)
        if (m_failed.count(d.id) || m_conflicts.count(d.id))
            redRefs(d.refs);
    auto colorOf = [&](const std::string& id, bool free, bool construction, float& width) {
        width = construction ? style::constructionWidth() : style::curveWidth();
        if (m_selection.count(id) || picked.count(id)) {
            width = theme::tokens().selectedWidth;
            return kSelected();
        }
        if (m_hover.id == id && m_tool != Tool::Trim) {   // (Trim shows just the piece it takes, red)
            width = theme::tokens().hoverWidth;
            return kHover();
        }
        if (redGeom.count(id))
            return kConflict();
        if (construction)
            return kConstruction();
        if (fixedIds.count(id))
            return style::fixedCurve();
        return free || (previewing && !m_dragging) ? kFree() : kFixed();
    };

    // Curves
    const size_t curvesFrom = o.lines.size();
    for (const sk::Curve& c : s->curves) {
        if (s->isBuiltin(c.id) || (c.projected && !m_display.projected))
            continue;
        float w;
        const QColor col = colorOf(c.id, m_freeCurves.count(c.id) > 0, c.construction, w);
        QColor cc2 = col;
        if (c.projected && !m_selection.count(c.id) && m_hover.id != c.id)
            cc2 = style::projected();   // projected: magenta, as Fusion
        if (c.type != sk::CurveType::Line && c.type != sk::CurveType::Circle && c.type != sk::CurveType::Arc) {
            try {
                const auto pts = sk::sampleCurve(*s, c, 48);
                for (size_t i = 1; i < pts.size(); ++i)
                    line(pts[i - 1][0], pts[i - 1][1], pts[i][0], pts[i][1], cc2, w, c.construction);
            } catch (const std::exception&) {
            }
            // Its control polygon / handles / apex lines, thin and dashed.
            auto P = [&](const std::string& id) {
                const sk::Point* p = s->point(id);
                return p ? std::array<double, 2>{p->x, p->y} : std::array<double, 2>{0, 0};
            };
            const QColor guide = kGuide();
            if (c.type == sk::CurveType::Spline && !c.projected)   // (a projected one's poles are the body's, not to drag)
                for (size_t i = 1; i < c.poles.size(); ++i) {
                    const auto a = P(c.poles[i - 1]), b = P(c.poles[i]);
                    line(a[0], a[1], b[0], b[1], guide, 0.8f, true);
                }
            if (c.type == sk::CurveType::Conic && !c.projected) {
                const auto a = P(c.a), m = P(c.apex), b = P(c.b);
                line(a[0], a[1], m[0], m[1], guide, 0.8f, true);
                line(m[0], m[1], b[0], b[1], guide, 0.8f, true);
            }
            if (c.type == sk::CurveType::FitSpline && m_selection.count(c.id) && m_tool == Tool::Select)
                for (int end = 0; end < 2; ++end) {
                    // Fusion's tangent handles: a selected spline's ends get one to drag.
                    double hx, hy;
                    if (!virtualHandle(*s, c, end, hx, hy))
                        continue;
                    const auto a = P(end == 0 ? c.a : c.b);
                    line(a[0], a[1], hx, hy, kSelected(), 1.f, true);
                    o.points.push_back({toWorld(hx, hy), style::pointFill(), style::kPointSize + 1, true, true, kSelected(), {}, 1.5f});
                }
            if (c.type == sk::CurveType::FitSpline) {
                if (!c.handle0.empty()) {
                    const auto a = P(c.a), h = P(c.handle0);
                    line(a[0], a[1], h[0], h[1], guide, 0.8f, true);
                }
                if (!c.handle1.empty()) {
                    const auto a = P(c.b), h = P(c.handle1);
                    line(a[0], a[1], h[0], h[1], guide, 0.8f, true);
                }
            }
        } else if (c.type == sk::CurveType::Line) {
            const sk::Point *a = s->point(c.a), *b = s->point(c.b);
            if (c.infinite) {
                // On past its points both ways, as far as anything's drawn (several times the sketch's extent).
                double reach = 1000;
                for (const sk::Point& p : s->points)
                    reach = std::max(reach, 4 * std::hypot(p.x, p.y));
                const double dx = b->x - a->x, dy = b->y - a->y, l = std::max(std::hypot(dx, dy), 1e-12);
                const double mx = (a->x + b->x) / 2, my = (a->y + b->y) / 2;
                line(mx - dx / l * reach, my - dy / l * reach, mx + dx / l * reach, my + dy / l * reach, cc2, w, true);
            } else if (c.centerline)
                dashDot(a->x, a->y, b->x, b->y, cc2, w);
            else
                line(a->x, a->y, b->x, b->y, cc2, w, c.construction);
        } else if (c.type == sk::CurveType::Circle) {
            const sk::Point* ctr = s->point(c.center);
            polyArc(ctr->x, ctr->y, c.radius, 0, 2 * kPi, cc2, w, c.construction);
        } else {
            const sk::ArcShape a = sk::arcShape(*s, c);
            polyArc(a.cx, a.cy, a.r, a.start, a.end, cc2, w, c.construction);
        }
    }
    // Draw the complete support edge in the sketch overlay, including
    // when Show Projected is off. Hovering and cancelling leave no geometry.
    for (const auto& edge : m_supportEdges) {
        if (edge.id.empty() || (edge.id != m_hover.id && !picked.count(edge.id)))
            continue;
        const bool selected = picked.count(edge.id);
        const QColor color = selected ? kSelected() : kHover();
        const float width = selected ? theme::tokens().selectedWidth : theme::tokens().hoverWidth;
        for (size_t i = 1; i < edge.path.size(); ++i) {
            const auto &a = edge.path[i-1], &b = edge.path[i];
            line(a[0], a[1], b[0], b[1], color, width, false);
        }
    }
    // A halo under every curve (light on the light theme, dark on the dark), so a line reads on a face of any colour, a grey
    // body's or the grid's, not only on the canvas; under a selected one, its glow too (theme.md 4.4: the selection told
    // from the free blue by hue, width and glow).
    {
        const QColor halo = style::halo();
        const QColor glow = theme::withAlpha(kSelected(), 0.25);
        std::vector<cc::render::OverlayLine> rims, glows;
        for (size_t i = curvesFrom; i < o.lines.size(); ++i)
            if (o.lines[i].width >= 1.f) {
                cc::render::OverlayLine r = o.lines[i];
                r.color = halo;
                r.width += theme::tokens().haloExtra;
                rims.push_back(r);
                if (o.lines[i].color == kSelected() && o.lines[i].width >= theme::tokens().selectedWidth) {
                    r.color = glow;
                    r.width = theme::tokens().glowWidth;
                    glows.push_back(r);
                }
            }
        rims.insert(rims.end(), glows.begin(), glows.end());
        o.lines.insert(o.lines.begin() + long(curvesFrom), rims.begin(), rims.end());
    }
    for (const auto& vertex : m_supportVertices) {
        const auto& h = vertex.hit;
        const bool selected = picked.count(h.id);
        if (!selected && h.id != m_hover.id)
            continue;
        o.points.push_back({toWorld(h.u, h.v), style::halo(), 14.f, false});
        o.points.push_back({toWorld(h.u, h.v), selected ? kSelected() : kHover(), 11.f, false});
    }
    // Points (not the hidden helpers of legacy curves)
    std::set<std::string> centres;
    for (const sk::Curve& c : s->curves)
        if ((c.type == sk::CurveType::Circle || c.type == sk::CurveType::Arc) && !c.center.empty())
            centres.insert(c.center);
    for (const sk::Point& p : s->points) {
        if ((s->isBuiltin(p.id) && p.id != sk::kOrigin) || offCurve(*s, p.id) ||
            (!m_display.points && !m_selection.count(p.id) && !picked.count(p.id) && m_hover.id != p.id))
            continue;
        const bool sel = m_selection.count(p.id) || picked.count(p.id);
        const bool hot = sel || m_hover.id == p.id;
        // Each on a halo (curve width + 3 across), so it reads on any face.
        auto dot = [&](const QColor& fill, float size, const QColor& ring = Qt::transparent, float ringWidth = 1.5f) {
            o.points.push_back({toWorld(p.x, p.y), style::halo(), size + theme::tokens().haloExtra, true, true});
            o.points.push_back({toWorld(p.x, p.y), fill, size, true, true, ring, {}, ringWidth});
        };
        if (p.id == sk::kOrigin) {
            // The origin: a neutral ringed point (an 8 px fill in a 1.5 px ring); hovered or selected, 10 px in the cyan.
            const QColor ring = hot ? kSelected() : style::originRing();
            dot(theme::tokens().originFill, hot ? 10.f : 8.f, ring);
            continue;
        }
        if (!hot && redGeom.count(p.id)) {   // on a constraint that doesn't hold: red, joined or not
            dot(kConflict(), style::kConstrainedPointSize + 1);
            continue;
        }
        if (!hot && endUses[p.id] >= 2 && !centres.count(p.id))
            continue;   // where curves join: no marker (a circle's centre keeps its own)
        if (hot) {
            dot(kSelected(), 9.f);
            continue;
        }
        if (fixedIds.count(p.id))
            dot(style::fixedCurve(), style::kConstrainedPointSize);
        else if (m_freePoints.count(p.id) || (previewing && !m_dragging))
            dot(style::pointFill(), style::kPointSize, style::pointRim());   // free: a ring on a fill
        else
            dot(style::pointConstrained(), style::kConstrainedPointSize);   // constrained: a small filled dot
    }
    // Constraint marks: where the constraint is, as Fusion's: a perpendicular, tangent or
    // curvature at the corner (or touching point) of its two curves, a parallel or equal on each
    // of its curves, the others beside the first curve or point they refer to. Each one picks
    // (Select tool), highlights and deletes as its constraint.
    std::set<size_t> haloAt;   // the marks' rims (each just before its mark)
    std::set<size_t> pinnedAt;   // glyphs that stay where they're put (the snap's, by the cursor)
    {
        const auto* view = m_viewport->view();
        const double dpr = view->devicePixelRatio();
        // A sketch direction at (x, y), on screen (unit).
        auto screenDir = [&](double x, double y, double dx, double dy, QPointF& out) {
            const double l = std::hypot(dx, dy);
            QPointF a, b;
            if (l < 1e-12 || !view->toPixels(toWorld(x, y), a) ||
                !view->toPixels(toWorld(x + dx / l * px, y + dy / l * px), b))
                return false;
            const QPointF d = b - a;
            const double dl = std::hypot(d.x(), d.y());
            if (dl < 1e-9)
                return false;
            out = d / dl;
            return true;
        };
        // Beside a curve: a little across a line from its middle (inside a closed shape), just
        // outside a circle's rim; at a point.
        auto besideCurve = [&](const std::string& ref, double& u, double& v, QPointF& off) {
            off = QPointF(12, 12);
            const sk::Curve* c = s->curve(ref);
            if (c) {
                if (s->isBuiltin(c->id))
                    return false;
                if (c->type == sk::CurveType::Line) {
                    const sk::Point *a = s->point(c->a), *b = s->point(c->b);
                    if (!a || !b)
                        return false;
                    u = (a->x + b->x) / 2;
                    v = (a->y + b->y) / 2;
                    QPointF pa, pb;
                    if (view->toPixels(toWorld(a->x, a->y), pa) && view->toPixels(toWorld(b->x, b->y), pb)) {
                        const QPointF dir = pb - pa;
                        const double l = std::hypot(dir.x(), dir.y());
                        if (l > 1e-6) {
                            QPointF n(-dir.y() / l, dir.x() / l);
                            if (n.y() < -1e-6 || (std::abs(n.y()) <= 1e-6 && n.x() < 0))
                                n = -n;
                            const double sx = -(b->y - a->y), sy = b->x - a->x, sl = std::hypot(sx, sy);
                            if (sl > 1e-12) {
                                const double side = outwardSide(*s, {c->a, c->b}, u, v, sx / sl, sy / sl);
                                QPointF in;
                                if (side != 0 && screenDir(u, v, -side * sx, -side * sy, in))
                                    n = in;
                            }
                            off = n * 13.0;
                        }
                    }
                } else if (!c->center.empty()) {
                    const sk::Point* ctr = s->point(c->center);
                    if (!ctr)
                        return false;
                    const double r = c->type == sk::CurveType::Circle ? c->radius : sk::arcShape(*s, *c).r;
                    u = ctr->x + r * std::cos(kPi / 3);
                    v = ctr->y + r * std::sin(kPi / 3);
                    QPointF d;
                    if (screenDir(u, v, u - ctr->x, v - ctr->y, d))
                        off = d * 13.0;
                } else {
                    const sk::Point* a = s->point(c->a);
                    if (!a)
                        return false;
                    u = a->x;
                    v = a->y;
                }
                return true;
            }
            if (const sk::Point* p = s->point(ref)) {
                u = p->x;
                v = p->y;
                return true;
            }
            return false;
        };
        auto radiusOf = [&](const sk::Curve& c) {
            return c.type == sk::CurveType::Circle ? c.radius : sk::arcShape(*s, c).r;
        };
        // Where two curves meet: their shared end, where two lines cross, where a line touches a
        // circle (the centre's foot on it), or between two circles; the mark set into the corner.
        auto corner = [&](const sk::Constraint& k, double& u, double& v, QPointF& off) {
            const sk::Curve* c0 = s->curve(k.refs[0]);
            const sk::Curve* c1 = s->curve(k.refs[1]);
            if (!c0 || !c1)
                return false;
            double dx = 0, dy = 0;
            bool found = false;
            for (const std::string* ea : {&c0->a, &c0->b})
                for (const std::string* eb : {&c1->a, &c1->b})
                    if (!found && !ea->empty() && *ea == *eb)
                        if (const sk::Point* p = s->point(*ea)) {
                            u = p->x;
                            v = p->y;
                            for (const sk::Curve* c : {c0, c1}) {
                                const std::string& other = c->a == *ea ? c->b : c->a;
                                if (const sk::Point* q = s->point(other)) {
                                    const double l = std::hypot(q->x - u, q->y - v);
                                    if (l > 1e-12) {
                                        dx += (q->x - u) / l;
                                        dy += (q->y - v) / l;
                                    }
                                }
                            }
                            found = true;
                        }
            const sk::Curve* ln = c0->type == sk::CurveType::Line ? c0 : c1->type == sk::CurveType::Line ? c1 : nullptr;
            const sk::Curve* rc = ln == c0 ? c1 : c0;
            if (!found && c0->type == sk::CurveType::Line && c1->type == sk::CurveType::Line) {
                const sk::Point *a0 = s->point(c0->a), *b0 = s->point(c0->b), *a1 = s->point(c1->a), *b1 = s->point(c1->b);
                if (!a0 || !b0 || !a1 || !b1)
                    return false;
                const double rx = b0->x - a0->x, ry = b0->y - a0->y, qx = b1->x - a1->x, qy = b1->y - a1->y;
                const double den = rx * qy - ry * qx;
                if (std::abs(den) < 1e-12)
                    return false;
                const double t = ((a1->x - a0->x) * qy - (a1->y - a0->y) * qx) / den;
                u = a0->x + t * rx;
                v = a0->y + t * ry;
                const double m0x = (a0->x + b0->x) / 2 - u, m0y = (a0->y + b0->y) / 2 - v;
                const double m1x = (a1->x + b1->x) / 2 - u, m1y = (a1->y + b1->y) / 2 - v;
                const double l0 = std::max(std::hypot(m0x, m0y), 1e-12), l1 = std::max(std::hypot(m1x, m1y), 1e-12);
                dx = m0x / l0 + m1x / l1;
                dy = m0y / l0 + m1y / l1;
                found = true;
            } else if (!found && ln && !rc->center.empty()) {
                const sk::Point *a = s->point(ln->a), *b = s->point(ln->b), *ctr = s->point(rc->center);
                if (!a || !b || !ctr)
                    return false;
                const double lx = b->x - a->x, ly = b->y - a->y, l2 = lx * lx + ly * ly;
                if (l2 < 1e-18)
                    return false;
                const double t = ((ctr->x - a->x) * lx + (ctr->y - a->y) * ly) / l2;
                u = a->x + t * lx;
                v = a->y + t * ly;
                dx = u - ctr->x;   // outside the circle
                dy = v - ctr->y;
                found = true;
            } else if (!found && !c0->center.empty() && !c1->center.empty()) {
                const sk::Point *p0 = s->point(c0->center), *p1 = s->point(c1->center);
                if (!p0 || !p1)
                    return false;
                const double ex = p1->x - p0->x, ey = p1->y - p0->y, el = std::hypot(ex, ey);
                if (el < 1e-12)
                    return false;
                const double r0 = radiusOf(*c0);
                u = p0->x + ex / el * r0;
                v = p0->y + ey / el * r0;
                dx = -ey;   // beside the touching point, off both curves
                dy = ex;
                found = true;
            }
            if (!found)
                return false;
            if (std::hypot(dx, dy) < 1e-9) {
                dx = 1;
                dy = 1;
            }
            QPointF d;
            off = screenDir(u, v, dx, dy, d) ? d * 16.0 : QPointF(12, 12);
            return true;
        };
        // One mark per curve for a chain of equal / parallel / collinear / concentric (a polygon's
        // sides: one each, not seven on the first); coincidents at one point spread round it; none
        // at a corner a fillet or chamfer took away (its virtual sharp, on its two lines).
        std::set<std::pair<std::string, int>> marked;
        std::map<std::string, int> coincidentsAt;
        std::set<std::string> curveEnds;
        for (const sk::Curve& c : s->curves)
            for (const std::string* e : {&c.a, &c.b, &c.center})
                if (!e->empty())
                    curveEnds.insert(*e);
        for (const sk::Constraint& k : s->constraints)
            if (k.type == sk::ConstraintType::Coincident && k.refs.size() == 2)
                for (const std::string& r : k.refs)
                    if (s->point(r))
                        ++coincidentsAt[r];
        std::map<std::string, int> coincidentDrawn;
        std::set<std::vector<std::string>> shownRelations;
        for (const sk::Constraint& k : s->constraints) {
            if (!m_display.constraints)
                break;
            const auto identity = sk::relationKey(k.type, k.refs, k.half);
            if (!identity.empty() && !shownRelations.insert(identity).second)
                continue;   // older documents can already contain duplicate marks
            const char* g = glyphFor(k.type);
            const QImage icon = style::glyph(k.type, dpr);
            if (!g || icon.isNull() || k.refs.empty())
                continue;
            std::vector<std::tuple<double, double, QPointF>> at;
            double u = 0, v = 0;
            QPointF off;
            const bool twoCurves = k.refs.size() >= 2 && s->curve(k.refs[0]) && s->curve(k.refs[1]);
            if ((k.type == sk::ConstraintType::Perpendicular || k.type == sk::ConstraintType::Tangent ||
                 k.type == sk::ConstraintType::Curvature) &&
                twoCurves && corner(k, u, v, off)) {
                at.emplace_back(u, v, off);
            } else if ((k.type == sk::ConstraintType::Parallel || k.type == sk::ConstraintType::Equal || k.type == sk::ConstraintType::EqualLength ||
                        k.type == sk::ConstraintType::Collinear || k.type == sk::ConstraintType::Concentric) &&
                       twoCurves) {
                // On each of its curves not marked for this kind already (at least one mark).
                std::vector<std::string> fresh;
                for (const std::string& r : k.refs)
                    if (!marked.count({r, int(k.type)}))
                        fresh.push_back(r);
                if (fresh.empty())
                    fresh.push_back(k.refs.back());
                for (const std::string& r : fresh) {
                    marked.insert({r, int(k.type)});
                    if (besideCurve(r, u, v, off))
                        at.emplace_back(u, v, off);
                }
            } else if (k.type == sk::ConstraintType::Pierce) {
                if (const auto* p = s->point(k.refs[0]))
                    at.emplace_back(p->x, p->y, QPointF(12, -12));
            } else if (k.type == sk::ConstraintType::Coincident) {
                // At its point (the one that isn't a curve), set off up and to the right; more
                // at one point round it. None at a virtual sharp (a point on two curves, the end
                // of none: a fillet's or chamfer's corner).
                const std::string& pt = s->point(k.refs[0]) || k.refs.size() < 2 ? k.refs[0] : k.refs[1];
                const bool sharp = !curveEnds.count(pt) && coincidentsAt[pt] >= 2 && k.refs.size() == 2 &&
                                   s->curve(k.refs[0] == pt ? k.refs[1] : k.refs[0]);
                if (const sk::Point* p = s->point(pt); p && !sharp) {
                    static const QPointF round[] = {{11, -11}, {-11, -11}, {11, 11}, {-11, 11}, {0, -15}, {15, 0}};
                    const int n = coincidentDrawn[pt]++;
                    at.emplace_back(p->x, p->y, round[n % 6]);
                }
            } else if (besideCurve(k.refs[0], u, v, off)) {
                at.emplace_back(u, v, off);
            }
            // Selected or hovered; red if it doesn't hold (or a refused edit conflicted with it), its chip framed red;
            // dimmed (45%, SolidCraft's) if it holds but adds nothing.
            const bool wrong = m_failed.count(k.id) || m_conflicts.count(k.id);
            QColor tint = m_selection.count(k.id) ? kSelected() : m_hover.id == k.id ? kHover()
                        : wrong ? kConflict() : style::glyphIcon();
            const bool dimmed = m_redundant.count(k.id) && !m_failed.count(k.id) && !m_conflicts.count(k.id) &&
                                !m_selection.count(k.id) && m_hover.id != k.id;
            if (dimmed)
                tint.setAlphaF(0.45f);
            if (k.type == sk::ConstraintType::Rotated || k.type == sk::ConstraintType::Translated)
                continue;   // a pattern's: one mark for the whole pattern (below)
            for (const auto& [x, y, of] : at) {
                cc::render::OverlayText t;
                t.at = toWorld(x, y);
                t.text = QString::fromUtf8(g);
                t.offset = of;
                t.pointSize = 8;
                // A badge: the mark on a chip with a 1 px border, so it reads over lines, fills and the grid.
                t.mask = icon;
                t.color = tint;
                t.background = style::glyphChip();
                t.frame = wrong ? kConflict() : m_selection.count(k.id) || m_hover.id == k.id ? kSelected() : style::glyphBorder();
                t.pad = 0;
                if (dimmed) {
                    t.background.setAlphaF(t.background.alphaF() * 0.45f);
                    t.frame.setAlphaF(t.frame.alphaF() * 0.45f);
                }
                m_glyphOf.push_back({o.texts.size(), k.id});
                o.texts.push_back(t);
            }
        }
    }
    // Patterns: a mark each (circular: by its centre; rectangular: among its originals), to select
    // it (its copies show) and delete it (with or without the copies).
    if (m_display.constraints) {
        const double dpr = m_viewport->view()->devicePixelRatio();
        for (const Json& pat : m_data.value("patterns", Json::array())) {
            const std::string id = pat.value("id", "");
            const bool circular = pat.value("type", "") == "circular";
            double u = 0, v = 0;
            int n = 0;
            if (circular) {
                if (const sk::Point* c = s->point(pat.value("center", ""))) {
                    u = c->x;
                    v = c->y;
                    n = 1;
                }
            } else if (!pat.value("copies", Json::array()).empty()) {
                for (auto it = pat["copies"][0]["points"].begin(); it != pat["copies"][0]["points"].end(); ++it)
                    if (const sk::Point* p = s->point(it.key())) {
                        u += p->x;
                        v += p->y;
                        ++n;
                    }
            }
            if (id.empty() || n == 0)
                continue;
            const auto type = circular ? sk::ConstraintType::Rotated : sk::ConstraintType::Translated;
            cc::render::OverlayText t;
            t.at = toWorld(u / n, v / n);
            t.text = QStringLiteral("pattern");
            t.offset = circular ? QPointF(16, -16) : QPointF(0, 0);
            t.mask = style::glyph(type, dpr);
            t.color = m_selection.count(id) ? kSelected() : m_hover.id == id ? kHover() : style::glyphIcon();
            t.background = style::glyphChip();
            t.frame = m_selection.count(id) || m_hover.id == id ? kSelected() : style::glyphBorder();
            t.pad = 0;
            m_glyphOf.push_back({o.texts.size(), id});
            o.texts.push_back(t);
        }
    }
    // Texts: their glyph outlines, at their anchor point (so they follow a drag).
    for (const auto& t : m_texts) {
        const sk::Point* a = s->point(t.anchor);
        if (!a)
            continue;
        float w;
        const QColor col = colorOf(t.id, m_freePoints.count(t.anchor) > 0, false, w);
        for (const auto& poly : t.outlines)
            for (size_t i = 1; i < poly.size(); ++i)
                line(a->x + poly[i - 1][0], a->y + poly[i - 1][1], a->x + poly[i][0], a->y + poly[i][1], col,
                     std::min(w, 1.4f), false);
        if (t.outlines.empty()) {   // an empty text: its place
            const double r = 4 * pixelSize(m_cursor);
            line(a->x - r, a->y, a->x + r, a->y, col, 1.f, true);
        }
    }

    const size_t dimensionLines = o.lines.size();
    s = pickGeometry();
    // Dimensions (theme.md 7, Fusion's and SolidWorks'): thin neutral lines, filled arrows, extension lines a little off the
    // geometry and a little past the dimension line; the value always level on screen, centred on its line, on a knockout of
    // the canvas that breaks the line under it (and keeps it off curves, the grid and other lines).
    QFont dimFont;
    dimFont.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Noto Sans"), QStringLiteral("DejaVu Sans")});
    dimFont.setPixelSize(theme::tokens().dimFontPx);
    const QFontMetricsF dimMetrics(dimFont);
    auto valueWidth = [&](const sk::Dimension& d) { return dimMetrics.horizontalAdvance(dimensionText(d)) + 6; };
    std::vector<sk::Dimension> drawnDims = s->dimensions;
    {
        const bool typingValue = m_editor && m_editor->isVisible();
        if (!typingValue)
            m_pendingDim.reset();
        double cu, cv;
        sk::Dimension probe;
        Json dim;
        if (m_pendingDim) {
            probe = *m_pendingDim;
            m_previewU = m_pendingU;
            m_previewV = m_pendingV;
            probe.id = "$preview";
            drawnDims.push_back(probe);
        } else if (m_tool == Tool::Dimension && !m_picks.empty() && m_haveCursor && toSketch(m_cursor, cu, cv) &&
                   buildDimension(cu, cv, dim, probe)) {
            m_previewU = cu;
            m_previewV = cv;
            probe.id = "$preview";
            drawnDims.push_back(probe);
        }
    }
    // The magic angle's four arrows (SolidWorks'), a cross at the line's end picked: the one under the cursor lit.
    if (m_tool == Tool::Dimension && m_magicDir < 0 && !m_magicPoint.empty())
        if (const sk::Point* p = s->point(m_magicPoint)) {
            const int hot = m_haveCursor ? magicArrowAt(m_cursor) : -1;
            const QColor keep = arrowCol;
            for (int k = 0; k < 4; ++k) {
                const double dx = kMagicDirs[k][0], dy = kMagicDirs[k][1];
                const QColor c = k == hot ? kSelected() : kDimLine();
                arrowCol = c;
                const double tip = kMagicLen * px;
                line(p->x + dx * kMagicGap * px, p->y + dy * kMagicGap * px, p->x + dx * (tip - arrowPx * px * 0.5),
                     p->y + dy * (tip - arrowPx * px * 0.5), c, k == hot ? 2.5f : 1.5f, false);
                arrowHead(p->x + dx * tip, p->y + dy * tip, dx, dy);
            }
            arrowCol = keep;
        }
    for (const sk::Dimension& d : drawnDims) {
        if ((!m_display.dimensions && d.id != "$preview") || d.hidden)
            continue;
        double u, v;
        dimensionAnchor(*s, d, u, v);
        const bool sel = m_selection.count(d.id) || m_hover.id == d.id;
        // Driven (reference) dimensions grey; the one being placed red if it would over-constrain
        // (it is then made driven).
        const bool overPreview = d.id == "$preview" && !m_pendingDim && overConstrains(d);
        const QColor drivenCol = theme::tokens().dimDriven;
        const QColor overCol = kConflict();
        // One that doesn't hold (or that a refused edit conflicted with): red; one that adds nothing: dimmed.
        const bool redDim = !sel && (m_failed.count(d.id) || m_conflicts.count(d.id));
        const bool dimDim = !sel && !redDim && m_redundant.count(d.id) && !d.driven;
        // Selected or hovered (theme.md 7): its text, lines and arrows in the selection's colour, its chip tinted with it.
        QColor dimCol = overPreview || redDim ? overCol : sel ? kSelected() : d.driven ? drivenCol : kDimLine();
        arrowCol = overPreview || redDim ? overCol : sel ? kSelected() : d.driven ? drivenCol : style::dimArrow();
        if (dimDim) {
            dimCol.setAlphaF(dimCol.alphaF() * 0.45f);
            arrowCol.setAlphaF(arrowCol.alphaF() * 0.45f);
        }
        QPointF textOff;                 // an angle's value: just outside its arc
        bool hasTextOff = false;
        double lineDx = 0, lineDy = 0;   // a linear dimension's line, to set its value beside it
        double outDx = 0, outDy = 0;     // from what it measures out to its line
        bool shoulder = false;           // an arc's radius: the value at the end of its leader's flat shoulder
        double shoulderSide = 1;
        try {
            if (d.type == sk::DimensionType::Radius || d.type == sk::DimensionType::Diameter) {
                const sk::Curve* c = s->curve(d.refs.at(0));
                const sk::Point* ctr = s->point(c->center);
                const double r = c->type == sk::CurveType::Circle ? c->radius : sk::arcShape(*s, *c).r;
                const double ang = std::atan2(v - ctr->y, u - ctr->x);
                const double dx = std::cos(ang), dy = std::sin(ang);
                const double ex = ctr->x + r * dx, ey = ctr->y + r * dy;
                const double reach = std::hypot(u - ctr->x, v - ctr->y);
                if (d.type == sk::DimensionType::Diameter || c->type == sk::CurveType::Circle) {
                    // A diameter (or a circle's radius): one line through the centre (from it),
                    // its arrows on the circle, the value written along it wherever it points;
                    // a value outside the circle has the line run on out to it.
                    const bool dia = d.type == sk::DimensionType::Diameter;
                    const double fx = dia ? ctr->x - r * dx : ctr->x, fy = dia ? ctr->y - r * dy : ctr->y;
                    line(fx, fy, ex, ey, dimCol, 1.f, false);
                    arrowHead(ex, ey, dx, dy);
                    if (dia)
                        arrowHead(fx, fy, -dx, -dy);
                    if (reach > r)   // out past the circle: the line runs on out to the value (its knockout ends it)
                        line(ex, ey, u, v, dimCol, 1.f, false);
                    lineDx = dx;
                    lineDy = dy;
                } else {
                    // An arc's radius: the arrow on the arc, a leader out to the value's place,
                    // then flat (across the screen, away from the centre) under the value: one
                    // continuous line, the value sitting on its flat part.
                    line(u, v, ex, ey, dimCol, 1.f, false);
                    arrowHead(ex, ey, ex - u, ey - v);
                    QPointF k, cp;
                    const auto* view = m_viewport->view();
                    QPointF tip;
                    if (view->toPixels(toWorld(u, v), k) && view->toPixels(toWorld(ctr->x, ctr->y), cp) &&
                        view->toPixels(toWorld(ex, ey), tip)) {
                        // On the way the leader goes from the arrow to the value (on the side
                        // away from the centre when it runs straight up or down): a "7" never.
                        const double lead = k.x() - tip.x();
                        const double side = std::abs(lead) > 2 ? (lead > 0 ? 1 : -1) : (k.x() >= cp.x() ? 1 : -1);
                        double su, sv;
                        if (toSketch(k + QPointF(side * 10, 0), su, sv)) {
                            line(u, v, su, sv, dimCol, 1.f, false);
                            shoulder = true;
                            shoulderSide = side;
                        }
                    }
                }
            } else if (d.type == sk::DimensionType::MajorRadius || d.type == sk::DimensionType::MinorRadius) {
                const sk::EllipseShape e = sk::ellipseShape(*s, *s->curve(d.refs.at(0)));
                const bool major = d.type == sk::DimensionType::MajorRadius;
                const double a = e.angle + (major ? 0 : kPi / 2), r = major ? e.major : e.minor;
                line(e.cx, e.cy, e.cx + r * std::cos(a), e.cy + r * std::sin(a), dimCol, 1.f, false);
            } else if (d.type == sk::DimensionType::Angle) {
                // Fusion's: an arc through the value between the two lines' rays (the reading the
                // dimension holds), arrows at its ends, and the lines carried on out to it.
                const sk::Curve* c0 = s->curve(d.refs.at(0));
                const sk::Curve* c1 = s->curve(d.refs.at(1));
                if (c0 && c1 && c0->type == sk::CurveType::Line && c1->type == sk::CurveType::Line) {
                    const sk::Point *a0 = s->point(c0->a), *b0 = s->point(c0->b);
                    const sk::Point *a1 = s->point(c1->a), *b1 = s->point(c1->b);
                    double ux = b0->x - a0->x, uy = b0->y - a0->y, wx = b1->x - a1->x, wy = b1->y - a1->y;
                    const double ul = std::hypot(ux, uy), wl = std::hypot(wx, wy);
                    const double den = (ux * wy - uy * wx) / std::max(ul * wl, 1e-12);
                    // The magic angle (to an axis' direction, drawn at the line's end): the corner is that end, the rays
                    // the line away from it and the arrow's direction it was measured from, wherever the value is put.
                    const sk::Point* vx = d.vertex.empty() || !s->isBuiltin(d.refs.at(1)) ? nullptr : s->point(d.vertex);
                    if (ul > 1e-9 && wl > 1e-9 && (vx || std::abs(den) > 1e-6)) {
                        ux /= ul, uy /= ul, wx /= wl, wy /= wl;
                        double xx, xy;
                        if (vx) {
                            xx = vx->x, xy = vx->y;
                            const double sr = std::hypot(a0->x - vx->x, a0->y - vx->y) <= std::hypot(b0->x - vx->x, b0->y - vx->y) ? 1 : -1;
                            const double sd = (std::abs(d.flip) == 2 ? -1 : 1) * sr;
                            ux *= sr, uy *= sr, wx *= sd, wy *= sd;
                            // The direction it's from: a dashed line out from the end to the arc (SolidWorks' virtual one).
                            const double reach = std::max(std::hypot(u - xx, v - xy), 1e-9) + 6 * px;
                            line(xx, xy, xx + wx * reach, xy + wy * reach, dimCol, 1.f, true);
                        } else {
                            const double t = ((a1->x - a0->x) * wy - (a1->y - a0->y) * wx) / (ux * wy - uy * wx);
                            xx = a0->x + t * ux, xy = a0->y + t * uy;
                            if (std::abs(d.flip) == 2)
                                wx = -wx, wy = -wy;
                        }
                        // The pair of rays on the value's side (the opposite pair reads the same).
                        const double qx = u - xx, qy = v - xy;
                        if (!vx && qx * (ux + wx) + qy * (uy + wy) < 0)
                            ux = -ux, uy = -uy, wx = -wx, wy = -wy;
                        const double R = std::max(std::hypot(qx, qy), 1e-9);
                        const double au = std::atan2(uy, ux), aw = std::atan2(wy, wx);
                        const double sweep = std::remainder(aw - au, 2 * kPi);
                        const double start = sweep >= 0 ? au : aw, end = start + std::abs(sweep);
                        polyArc(xx, xy, R, start, end, dimCol, 1.f, false);
                        arrowHead(xx + R * std::cos(start), xy + R * std::sin(start), std::sin(start), -std::cos(start));
                        arrowHead(xx + R * std::cos(end), xy + R * std::sin(end), -std::sin(end), std::cos(end));
                        auto carry = [&](const sk::Point* a, const sk::Point* b, double rx, double ry) {
                            const double ta = (a->x - xx) * rx + (a->y - xy) * ry, tb = (b->x - xx) * rx + (b->y - xy) * ry;
                            const double lo = std::min(ta, tb), hi = std::max(ta, tb), gap = 4 * px, over = 6 * px;
                            if (R > hi + gap)
                                line(xx + rx * (hi + gap), xy + ry * (hi + gap), xx + rx * (R + over), xy + ry * (R + over),
                                     dimCol, 1.f, false);
                            else if (R < lo - gap)
                                line(xx + rx * (R - over), xy + ry * (R - over), xx + rx * (lo - gap), xy + ry * (lo - gap),
                                     dimCol, 1.f, false);
                        };
                        carry(a0, b0, ux, uy);
                        if (!vx)
                            carry(a1, b1, wx, wy);
                        QPointF pc, pl;
                        const auto* view = m_viewport->view();
                        if (view->toPixels(toWorld(xx, xy), pc) && view->toPixels(toWorld(u, v), pl)) {
                            const QPointF r = pl - pc;
                            const double rl = std::hypot(r.x(), r.y());
                            if (rl > 1e-6) {
                                const QPointF n = r / rl;
                                // Out past the arc by the value's half size along that way.
                                const double half = std::abs(n.x()) * valueWidth(d) / 2 + std::abs(n.y()) * 9;
                                textOff = n * (half + 3);
                                hasTextOff = true;
                            }
                        }
                    }
                }
            } else if (d.type == sk::DimensionType::Distance) {
                std::pair<double, double> p, q;
                // A line measured across at an end (a drawing's convention): no extension line
                // drawn over it; only past its end, if the dimension line falls beyond it.
                const sk::Curve* lineAt[2] = {nullptr, nullptr};
                auto P = [&](const std::string& id) {
                    const sk::Point* pp = s->point(id);
                    return std::pair<double, double>{pp->x, pp->y};
                };
                bool ok = true;
                // A line's midpoint as an end.
                auto M = [&](const std::string& id) {
                    if (s->point(id))
                        return P(id);
                    const sk::Curve* c = s->curve(id);
                    const auto a = P(c->a), b = P(c->b);
                    return std::pair<double, double>{(a.first + b.first) / 2, (a.second + b.second) / 2};
                };
                if (d.edge != 0 && d.refs.size() == 2) {
                    // From a circle's centre, or its edge (tangent), to a point, circle or line.
                    auto roundOf = [&](const std::string& id) -> const sk::Curve* {
                        const sk::Curve* c = s->curve(id);
                        return c && (c->type == sk::CurveType::Circle || c->type == sk::CurveType::Arc) ? c : nullptr;
                    };
                    auto lineOf = [&](const std::string& id) -> const sk::Curve* {
                        const sk::Curve* c = s->curve(id);
                        return c && c->type == sk::CurveType::Line ? c : nullptr;
                    };
                    auto centre = [&](const std::string& id) {
                        const sk::Curve* c = roundOf(id);
                        return c ? P(c->center) : P(id);
                    };
                    auto rad = [&](const std::string& id) {
                        const sk::Curve* c = roundOf(id);
                        if (!c || d.edge != 2)
                            return 0.0;
                        return c->type == sk::CurveType::Circle ? c->radius : sk::arcShape(*s, *c).r;
                    };
                    const sk::Curve* ln = lineOf(d.refs[0]) ? lineOf(d.refs[0]) : lineOf(d.refs[1]);
                    if (ln) {
                        const std::string& other = lineOf(d.refs[0]) ? d.refs[1] : d.refs[0];
                        const auto c = centre(other), a = P(ln->a), b = P(ln->b);
                        const double lx = b.first - a.first, ly = b.second - a.second, ll = std::max(std::hypot(lx, ly), 1e-12);
                        const double t = ((c.first - a.first) * lx + (c.second - a.second) * ly) / (ll * ll);
                        q = {a.first + t * lx, a.second + t * ly};
                        const double dx = q.first - c.first, dy = q.second - c.second, dl = std::hypot(dx, dy);
                        const double r = d.side == sk::Dimension::OutsideSpan ? -rad(other) : rad(other);
                        // A line through the centre still has two well-defined tangent witnesses.
                        const double f = d.flip < 0 ? -1.0 : 1.0;
                        p = dl > 1e-12 ? std::pair<double, double>{c.first + dx / dl * r, c.second + dy / dl * r}
                                       : std::pair<double, double>{c.first + ly / ll * f * r, c.second - lx / ll * f * r};
                        lineAt[1] = ln;
                    } else {
                        const auto c0 = centre(d.refs[0]), c1 = centre(d.refs[1]);
                        double dx = c1.first - c0.first, dy = c1.second - c0.second;
                        // One circle in the other (concentric: no way from centre to centre): across
                        // the gap between their rims, on the side the value is.
                        const bool outside = d.edge == 2 && d.side == sk::Dimension::OutsideSpan;
                        const double radius0 = rad(d.refs[0]), radius1 = rad(d.refs[1]);
                        const double separation = std::hypot(dx, dy);
                        const bool nested = d.edge == 2 && !outside && (d.side == -2 ||
                            (!d.side && d.orient == sk::Orientation::Aligned && roundOf(d.refs[0]) &&
                             roundOf(d.refs[1]) && separation <= std::abs(radius0 - radius1)));
                        if (nested && radius1 > radius0)
                            dx = -dx, dy = -dy;
                        if ((nested || outside) && separation < 1e-9)
                            dx = u - c0.first, dy = v - c0.second;
                        if (d.orient == sk::Orientation::Horizontal)
                            dx = dx >= 0 ? 1 : -1, dy = 0;
                        else if (d.orient == sk::Orientation::Vertical)
                            dx = 0, dy = dy >= 0 ? 1 : -1;
                        const double dl = std::max(std::hypot(dx, dy), 1e-12);
                        dx /= dl, dy /= dl;
                        const double sign = outside ? -1.0 : 1.0;
                        const double r0 = sign * radius0, r1 = sign * radius1;
                        p = {c0.first + dx * r0, c0.second + dy * r0};
                        q = nested ? std::pair<double, double>{c1.first + dx * r1, c1.second + dy * r1}
                                   : std::pair<double, double>{c1.first - dx * r1, c1.second - dy * r1};
                    }
                } else if (d.midpoint && d.refs.size() == 2) {
                    p = M(d.refs[0]);
                    q = M(d.refs[1]);
                } else if (d.refs.size() == 1) {
                    const sk::Curve* c = s->curve(d.refs[0]);
                    p = P(c->a);
                    q = P(c->b);
                } else if (lineLineSpan(*s, s->curve(d.refs[0]), s->curve(d.refs[1]), p, q)) {
                    // two lines: across them (where the value is along them)
                    lineAt[0] = s->curve(d.refs[0]);
                    lineAt[1] = s->curve(d.refs[1]);
                } else if (s->point(d.refs[0]) && s->point(d.refs[1])) {
                    p = P(d.refs[0]);
                    q = P(d.refs[1]);
                } else {
                    // A point and a line: to where the measuring direction meets the line
                    // (across it when aligned; along x / y when horizontal / vertical).
                    const bool firstIsPoint = s->point(d.refs[0]) != nullptr;
                    const sk::Point* pt = s->point(d.refs[firstIsPoint ? 0 : 1]);
                    const sk::Curve* ln = s->curve(d.refs[firstIsPoint ? 1 : 0]);
                    ok = pt && ln && ln->type == sk::CurveType::Line;
                    if (ok) {
                        const auto a = P(ln->a), b = P(ln->b);
                        const double lx = b.first - a.first, ly = b.second - a.second;
                        double dx = -ly, dy = lx;   // across the line
                        if (d.orient == sk::Orientation::Horizontal)
                            dx = 1, dy = 0;
                        else if (d.orient == sk::Orientation::Vertical)
                            dx = 0, dy = 1;
                        // pt + t (dx, dy) on the line a + s (lx, ly).
                        const double den = dx * ly - dy * lx;
                        if (std::abs(den) < 1e-12) {
                            ok = false;
                        } else {
                            const double t = ((a.first - pt->x) * ly - (a.second - pt->y) * lx) / den;
                            p = {pt->x, pt->y};
                            q = {pt->x + t * dx, pt->y + t * dy};
                            lineAt[1] = ln;
                        }
                    }
                }
                if (ok && d.doubled) {
                    // Across a midline: from the other thing to its mirror image over the midline.
                    for (const std::string& r : d.refs)
                        if (const sk::Curve* cl = s->curve(r); cl && cl->centerline) {
                            const sk::Point *a = s->point(cl->a), *b = s->point(cl->b);
                            const double lx = b->x - a->x, ly = b->y - a->y, ll = std::max(std::hypot(lx, ly), 1e-12);
                            auto off = [&](const std::pair<double, double>& z) {
                                return std::abs((z.first - a->x) * ly - (z.second - a->y) * lx) / ll;
                            };
                            auto& on = off(p) < off(q) ? p : q;
                            const auto& other = &on == &p ? q : p;
                            on = {2 * on.first - other.first, 2 * on.second - other.second};
                            lineAt[&on == &p ? 0 : 1] = nullptr;   // (a mirror image: no line there)
                            break;
                        }
                }
                if (ok) {
                    // Extension lines to the dimension line through the label.
                    double dx = q.first - p.first, dy = q.second - p.second;
                    if (d.orient == sk::Orientation::Horizontal) {
                        dy = 0;
                    } else if (d.orient == sk::Orientation::Vertical) {
                        dx = 0;
                    }
                    const double l = std::hypot(dx, dy);
                    if (l > 1e-9) {
                        const double ux = dx / l, uy = dy / l, nx = -uy, ny = ux;
                        const double off = (u - p.first) * nx + (v - p.second) * ny;
                        const double qa = (q.first - p.first) * ux + (q.second - p.second) * uy;
                        const double qOff = off - ((q.first - p.first) * nx + (q.second - p.second) * ny);
                        const double e0x = p.first + nx * off, e0y = p.second + ny * off;
                        const double e1x = q.first + nx * qOff, e1y = q.second + ny * qOff;
                        // Extension lines from a hair off the geometry to a little past the
                        // dimension line; filled arrows at its ends, pointing out (Fusion).
                        const double gap = theme::tokens().extensionGap * px, over = theme::tokens().extensionOver * px;
                        const double s0 = off >= 0 ? 1 : -1, s1 = qOff >= 0 ? 1 : -1;
                        // An end on a line running along the extension lines' way: that line
                        // carried on past its nearer end to the dimension line (nothing drawn
                        // when the dimension line meets the line itself).
                        auto alongLine = [&](const sk::Curve* ln, const std::pair<double, double>& e, double eOff) {
                            const sk::Point *a = ln ? s->point(ln->a) : nullptr, *b = ln ? s->point(ln->b) : nullptr;
                            if (!a || !b)
                                return false;
                            const double lx = b->x - a->x, ly = b->y - a->y, ll = std::hypot(lx, ly);
                            if (ll < 1e-12 || std::abs(lx * ny - ly * nx) > 1e-6 * ll)
                                return false;   // (across the extension lines: drawn as usual)
                            const double ta = (a->x - e.first) * nx + (a->y - e.second) * ny;
                            const double tb = (b->x - e.first) * nx + (b->y - e.second) * ny;
                            const double lo = std::min(ta, tb), hi = std::max(ta, tb);
                            if (eOff > hi + gap)
                                line(e.first + nx * (hi + gap), e.second + ny * (hi + gap), e.first + nx * (eOff + over),
                                     e.second + ny * (eOff + over), dimCol, 1.f, false);
                            else if (eOff < lo - gap)
                                line(e.first + nx * (eOff - over), e.second + ny * (eOff - over), e.first + nx * (lo - gap),
                                     e.second + ny * (lo - gap), dimCol, 1.f, false);
                            return true;
                        };
                        if (!alongLine(lineAt[0], p, off) && std::abs(off) > gap)
                            line(p.first + nx * gap * s0, p.second + ny * gap * s0, e0x + nx * over * s0, e0y + ny * over * s0,
                                 dimCol, 1.f, false);
                        if (!alongLine(lineAt[1], q, qOff) && std::abs(qOff) > gap)
                            line(q.first + nx * gap * s1, q.second + ny * gap * s1, e1x + nx * over * s1, e1y + ny * over * s1,
                                 dimCol, 1.f, false);
                        line(e0x, e0y, e0x + ux * qa, e0y + uy * qa, dimCol, 1.f, false);
                        // The value dragged past an end: the dimension line runs on out to it (Fusion), so it still reads
                        // as this dimension's (the value's knockout ends it).
                        const double at = (u - p.first) * ux + (v - p.second) * uy;
                        const double lo = std::min(0.0, qa), hi = std::max(0.0, qa);
                        if (at > hi)
                            line(e0x + ux * hi, e0y + uy * hi, e0x + ux * at, e0y + uy * at, dimCol, 1.f, false);
                        else if (at < lo)
                            line(e0x + ux * lo, e0y + uy * lo, e0x + ux * at, e0y + uy * at, dimCol, 1.f, false);
                        lineDx = ux;
                        lineDy = uy;
                        outDx = nx * s0;
                        outDy = ny * s0;
                        const double sgn = qa >= 0 ? 1 : -1;
                        // No room between the extension lines for two arrows (and the value, when it's between them):
                        // the arrows go outside, pointing in, each with an 8 px tail (SolidWorks').
                        const double spanPx = std::abs(qa) / std::max(px, 1e-12);
                        const bool between = at > lo && at < hi;
                        const double room = 2 * arrowPx + 6 + (between ? valueWidth(d) : 0.0);
                        if (spanPx < room) {
                            const double tail = 2 * arrowPx * px;
                            const double bx = e0x + ux * qa, by = e0y + uy * qa;
                            arrowHead(e0x, e0y, ux * sgn, uy * sgn);
                            arrowHead(bx, by, -ux * sgn, -uy * sgn);
                            line(e0x, e0y, e0x - ux * sgn * tail, e0y - uy * sgn * tail, dimCol, 1.f, false);
                            line(bx, by, bx + ux * sgn * tail, by + uy * sgn * tail, dimCol, 1.f, false);
                        } else {
                            arrowHead(e0x, e0y, -ux * sgn, -uy * sgn);
                            arrowHead(e0x + ux * qa, e0y + uy * qa, ux * sgn, uy * sgn);
                        }
                    }
                }
            }
        } catch (const std::exception&) {
        }
        cc::render::OverlayText t;
        t.at = toWorld(u, v);
        t.text = dimensionText(d);
        t.color = sel ? kSelected() : redDim ? overCol : d.driven ? drivenCol : kDimText();
        if (dimDim)
            t.color.setAlphaF(t.color.alphaF() * 0.45f);
        t.pixelSize = theme::tokens().dimFontPx;
        t.knockout = theme::tokens().dimChipAlpha;   // the canvas behind it: the line breaks under the value
        t.pad = 3;
        t.padY = 1;
        if (d.id == "$preview")
            t.color = overPreview ? overCol : kSelected();
        if (sel && d.id != "$preview")
            t.knockoutTint = theme::withAlpha(kSelected(), 0.12);
        // Driven by an expression: "fx:" in the secondary ink, the value in the dimension's own (Fusion's two tones).
        if (!sel && !redDim && !d.driven && d.id != "$preview" && t.text.startsWith(QStringLiteral("fx:"))) {
            t.toneChars = 3;
            t.toneColor = theme::tokens().dimFx;
            if (dimDim)
                t.toneColor.setAlphaF(t.toneColor.alphaF() * 0.45f);
        }
        if (hasTextOff)
            t.offset = textOff;
        if (shoulder)   // after the shoulder's end
            t.offset = QPointF(shoulderSide * (10 + valueWidth(d) / 2), 0);
        // Stacked (theme.md 7): a value that would land on another's steps along its own line (a radius' shoulder, an angle's
        // arc where the value is), the view working it out from where the patches are drawn. The one being dragged or placed
        // stays under the cursor; the others keep off it.
        {
            QPointF dir(1, 0);
            if (shoulder) {
                dir = QPointF(shoulderSide, 0);
                t.stackLine = dimCol;
            } else if (hasTextOff) {
                dir = QPointF(-textOff.y(), textOff.x());
            } else if (lineDx != 0 || lineDy != 0) {
                QPointF a, b;
                const auto* view = m_viewport->view();
                if (view->toPixels(toWorld(u, v), a) && view->toPixels(toWorld(u + lineDx * 20 * px, v + lineDy * 20 * px), b) &&
                    std::hypot(b.x() - a.x(), b.y() - a.y()) > 1e-6)
                    dir = b - a;
                t.stackLine = dimCol;
            }
            const double dl = std::hypot(dir.x(), dir.y());
            t.stackDir = dl > 1e-9 ? dir / dl : QPointF(1, 0);
            t.stackPinned = d.id == "$preview" || d.id == m_dimDrag;
        }
        (void)outDx;
        (void)outDy;
        if (d.id == "$preview" && m_pendingDim)
            continue;   // its value is in the box being typed
        if (d.id != "$preview")
            m_labelOf.push_back({o.texts.size(), d.id});
        o.texts.push_back(t);
    }

    s = shown();
    // Draw dimension strokes and extension lines before the curve halos
    // and geometry. Text, handles and cursor feedback keep their layers.
    if (o.lines.size() > dimensionLines)
        std::rotate(o.lines.begin() + curvesFrom, o.lines.begin() + dimensionLines, o.lines.end());
    // Snap feedback, Fusion's: a small marker on what the point lands on (a square on a point or a
    // crossing, a triangle on a midpoint, a ring on a curve), inference lines dotted and thin, and by
    // the cursor the glyph of each constraint the click will make, the same marks the sketch shows
    // for its constraints once they're made (style::glyph), so it's one language.
    const double cpx = m_haveCursor ? pixelSize(m_cursor) : px;
    auto dotted = [&](double u0, double v0, double u1, double v1, QColor c) {
        const double l = std::hypot(u1 - u0, v1 - v0);
        if (l < 1e-12 || !(cpx > 0))
            return;
        const double dx = (u1 - u0) / l, dy = (v1 - v0) / l, dot = 1.6 * cpx, period = 4.5 * cpx;
        int n = 0;
        for (double t = 0; t < l && n < 2000; t += period, ++n) {
            const double e = std::min(l, t + dot);
            o.lines.push_back({toWorld(u0 + dx * t, v0 + dy * t), toWorld(u0 + dx * e, v0 + dy * e), c, 1.f, false});
        }
    };
    auto snapMarker = [&](const Snap& sn) {
        const QColor ink = kInfer();
        if (!sn.point.empty() || !sn.curve2.empty() || sn.support.is_object()) {
            o.points.push_back({toWorld(sn.u, sn.v), ink, 11.f, false});   // a square round it (Fusion's)
        } else if (!sn.mid.empty()) {
            // A small triangle (the midpoint constraint's mark), filled pale and outlined over the line.
            const double h = 7 * cpx;
            const double ax = sn.u, ay = sn.v + h, bx = sn.u - 0.9 * h, by = sn.v - 0.6 * h, cx = sn.u + 0.9 * h, cy = by;
            tri(ax, ay, bx, by, cx, cy, style::pointFill());
            for (const auto& [x0, y0, x1, y1] : {std::array<double, 4>{ax, ay, bx, by}, std::array<double, 4>{bx, by, cx, cy},
                                                 std::array<double, 4>{cx, cy, ax, ay}})
                o.lines.push_back({toWorld(x0, y0), toWorld(x1, y1), ink, 1.5f, false});
        } else if (!sn.curve.empty() || !sn.infer.empty()) {
            o.points.push_back({toWorld(sn.u, sn.v), style::pointFill(), 9.f, true, true, ink, {}, 1.5f});   // a ring on the curve
        }
    };
    // The constraints a snap makes, as glyphs. (Grid and in-line-with snaps make none.)
    auto snapGlyphs = [&](const Snap& sn) {
        using T = sk::ConstraintType;
        std::vector<T> g;
        if (!sn.mid.empty() || (sn.support.is_object() && sn.label == QStringLiteral("Mid")))
            g.push_back(T::Midpoint);
        else if (!sn.point.empty() || !sn.curve.empty() || sn.support.is_object() || sn.infer == "center")
            g.push_back(T::Coincident);
        if (sn.infer == "tangent")
            g.push_back(T::Tangent);
        else if (sn.infer == "parallel")
            g.push_back(T::Parallel);
        else if (sn.infer == "perpendicular")
            g.push_back(T::Perpendicular);
        if (sn.label == QStringLiteral("H"))
            g.push_back(T::Horizontal);
        else if (sn.label == QStringLiteral("V"))
            g.push_back(T::Vertical);
        return g;
    };
    const double gdpr = m_viewport->view()->devicePixelRatio();
    auto glyphRow = [&](const std::vector<sk::ConstraintType>& types) {
        double cu0, cv0;
        if (types.empty() || !toSketch(m_cursor, cu0, cv0))
            return;
        for (size_t i = 0; i < types.size(); ++i) {
            const QImage icon = style::glyph(types[i], gdpr);
            if (icon.isNull())
                continue;
            cc::render::OverlayText t;
            t.at = toWorld(cu0, cv0);
            t.text = QStringLiteral("snap");
            t.offset = QPointF(22 + 19 * double(i), -18);
            t.mask = icon;
            t.color = kGuide();
            t.background = style::glyphChip();
            t.frame = style::glyphBorder();
            t.pad = 0;
            pinnedAt.insert(o.texts.size());
            o.texts.push_back(t);
            m_glyphsShown.push_back(sk::constraintTypeName(types[i]));
        }
    };
    // What a drag snapped to
    if (m_dragging && m_dragSnap) {
        const Snap& sn = *m_dragSnap;
        snapMarker(sn);
        glyphRow(snapGlyphs(sn));
        m_labelShown = sn.label;
    }
    // Chamfer: the cut at each corner (red if it doesn't fit); the first of two lines picked.
    if (m_panel && m_tool == Tool::Chamfer) {
        if (const sk::Curve* c = s->curve(m_cmdLine))
            if (const sk::Point *a = s->point(c->a), *b = s->point(c->b); a && b)
                line(a->x, a->y, b->x, b->y, kSelected(), 2.4f, false);
        for (const std::string& corner : m_cmdItems) {
            double x1, y1, x2, y2;
            const sk::Point* p = s->point(corner);
            if (!p)
                continue;
            const bool fits = chamferAt(corner, x1, y1, x2, y2);
            const QColor col = fits ? kSelected() : kConflict();
            line(x1, y1, x2, y2, col, 2.2f, false);
            line(p->x, p->y, x1, y1, col, 1.f, true);
            line(p->x, p->y, x2, y2, col, 1.f, true);
        }
    }
    // Text: its letters as they'd be (at the cursor until placed).
    if (m_panel && m_tool == Tool::Text && m_cmdText && m_cmdEditText.empty()) {
        double pu = 0, pv = 0;
        bool have = !m_cmdPivot.is_null() && commandPointAt(m_cmdPivot, pu, pv);
        if (!have && m_haveCursor)
            have = toSketch(m_cursor, pu, pv);
        const double h = evaluate(withUnit(m_cmdHeight->text(), "mm"), 5, cc::doc::UnitKind::Length);
        if (have && h > 0 && !m_cmdText->text().isEmpty()) {
            QFont f(m_cmdFont->currentText());
            f.setPixelSize(100);
            f.setBold(m_cmdBold->isChecked());
            f.setItalic(m_cmdItalic->isChecked());
            QPainterPath path;
            path.addText(0, 0, f, m_cmdText->text());
            const QRectF box = path.boundingRect();
            const double k = h / 100.0;
            const double ang = evaluate(withUnit(m_cmdA->text(), "deg"), 0, cc::doc::UnitKind::Angle);
            const double ca = std::cos(ang), sa = std::sin(ang);
            auto place = [&](QPointF q) {
                const double x = (q.x() - box.left()) * k, y = (box.bottom() - q.y()) * k;
                return toWorld(pu + x * ca - y * sa, pv + x * sa + y * ca);
            };
            for (const QPolygonF& poly : path.toSubpathPolygons())
                for (int i = 1; i < poly.size(); ++i)
                    o.lines.push_back({place(poly[i - 1]), place(poly[i]), kPreview(), 1.2f, false});
        }
    }
    if (m_paste && m_hoverSnap) {
        const double dx = m_hoverSnap->u - m_paste->u, dy = m_hoverSnap->v - m_paste->v;
        for (const auto& stroke : m_paste->strokes) {
            for (size_t i = 1; i < stroke.path.size(); ++i) {
                const auto& a = stroke.path[i - 1];
                const auto& b = stroke.path[i];
                if (stroke.centerline)
                    dashDot(a[0]+dx, a[1]+dy, b[0]+dx, b[1]+dy, kSelected(), 1.8f);
                else
                    line(a[0]+dx, a[1]+dy, b[0]+dx, b[1]+dy, kSelected(), 1.8f, stroke.construction);
            }
        }
        for (const auto& p : m_paste->points)
            o.points.push_back({toWorld(p[0]+dx, p[1]+dy), kSelected(), 6.f, true, true});
    }
    // Move/Copy, Sketch Scale: the selection where it would go.
    if (m_panel && isMoveTool(m_tool) && !m_cmdItems.empty()) {
        Json tool;
        std::function<std::array<double, 2>(double, double)> f;
        if (commandTransform(tool, &f)) {
            for (const std::string& id : m_cmdItems) {
                if (const sk::Curve* c = s->curve(id)) {
                    try {
                        const auto pts = sk::sampleCurve(*s, *c, 48);
                        for (size_t i = 1; i < pts.size(); ++i) {
                            const auto a = f(pts[i - 1][0], pts[i - 1][1]), b = f(pts[i][0], pts[i][1]);
                            o.lines.push_back({toWorld(a[0], a[1]), toWorld(b[0], b[1]), kPreview(), 1.6f, c->construction});
                        }
                    } catch (const std::exception&) {
                    }
                } else if (const sk::Point* p = s->point(id)) {
                    const auto a = f(p->x, p->y);
                    o.points.push_back({toWorld(a[0], a[1]), kPreview(), 7.f, true, true});
                } else {
                    for (const auto& t : m_texts)
                        if (t.id == id)
                            if (const sk::Point* a = s->point(t.anchor)) {
                                const double x0 = a->x + t.lo[0], y0 = a->y + t.lo[1], x1 = a->x + t.hi[0],
                                             y1 = a->y + t.hi[1];
                                const std::array<std::array<double, 2>, 4> box{{{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}};
                                for (int k = 0; k < 4; ++k) {
                                    const auto p0 = f(box[k][0], box[k][1]), p1 = f(box[(k + 1) % 4][0], box[(k + 1) % 4][1]);
                                    o.lines.push_back({toWorld(p0[0], p0[1]), toWorld(p1[0], p1[1]), kPreview(), 1.2f, true});
                                }
                            }
                }
            }
            double cu, cv;
            if (tool.contains("center") && commandPointAt(tool["center"], cu, cv))
                o.points.push_back({toWorld(cu, cv), theme::tokens().hot, 9.f, false, false});   // the pivot
        }
    }
    // Project: what the picks would give, in the projected colour.
    for (const auto& pts : m_projPreview)
        for (size_t i = 1; i < pts.size(); ++i)
            o.lines.push_back({toWorld(pts[i - 1][0], pts[i - 1][1]), toWorld(pts[i][0], pts[i][1]), style::projected(), 2.f, false});
    // Offset: the curves it would make.
    for (const auto& [pts, construction] : m_offsetPreview)
        for (size_t i = 1; i < pts.size(); ++i)
            o.lines.push_back({toWorld(pts[i - 1][0], pts[i - 1][1]), toWorld(pts[i][0], pts[i][1]), kPreview(), 1.6f,
                               construction});
    // A command's copies, as they'd be made (mirrored, turned, shifted).
    if (m_panel && !m_cmdItems.empty()) {
        auto drawCopy = [&](const std::function<std::pair<double, double>(double, double)>& f) {
            for (const std::string& id : m_cmdItems) {
                const sk::Curve* c = s->curve(id);
                if (!c)
                    continue;
                std::vector<std::array<double, 2>> pts;
                try {
                    pts = sk::sampleCurve(*s, *c, 48);
                } catch (const std::exception&) {
                    continue;
                }
                for (size_t i = 1; i < pts.size(); ++i) {
                    const auto [x0, y0] = f(pts[i - 1][0], pts[i - 1][1]);
                    const auto [x1, y1] = f(pts[i][0], pts[i][1]);
                    o.lines.push_back({toWorld(x0, y0), toWorld(x1, y1), kPreview(), 1.4f, c->construction});
                }
            }
        };
        auto lineOf = [&](const std::string& id, double& ax, double& ay, double& ux, double& uy) {
            if (id == sk::kAxisX || id == sk::kAxisY) {
                ax = ay = 0;
                ux = id == sk::kAxisX ? 1 : 0;
                uy = id == sk::kAxisX ? 0 : 1;
                return true;
            }
            const sk::Curve* l = s->curve(id);
            const sk::Point *a = l ? s->point(l->a) : nullptr, *b = l ? s->point(l->b) : nullptr;
            if (!a || !b || std::hypot(b->x - a->x, b->y - a->y) < 1e-12)
                return false;
            const double len = std::hypot(b->x - a->x, b->y - a->y);
            ax = a->x, ay = a->y, ux = (b->x - a->x) / len, uy = (b->y - a->y) / len;
            return true;
        };
        auto reflect = [&](const std::string& id) -> std::function<std::pair<double, double>(double, double)> {
            double ax, ay, ux, uy;
            if (!lineOf(id, ax, ay, ux, uy))
                return {};
            return [=](double x, double y) {
                const double t = (x - ax) * ux + (y - ay) * uy;
                const double fx = ax + ux * t, fy = ay + uy * t;
                return std::pair<double, double>{2 * fx - x, 2 * fy - y};
            };
        };
        if (m_tool == Tool::Mirror && !m_cmdLine.empty()) {
            const auto r1 = reflect(m_cmdLine);
            if (r1)
                drawCopy(r1);
            if (m_cmdSecond && m_cmdSecond->isChecked() && !m_cmdLine2.empty())
                if (const auto r2 = reflect(m_cmdLine2)) {
                    drawCopy(r2);
                    if (r1)
                        drawCopy([&](double x, double y) {
                            const auto [a, b] = r1(x, y);
                            return r2(a, b);
                        });
                }
        } else if (m_tool == Tool::CircularPattern && !m_cmdCenter.empty() && m_cmdN1) {
            if (const sk::Point* c = s->point(m_cmdCenter)) {
                const int n = m_cmdN1->value();
                const double total = evaluate(circularAngle(), 2 * kPi, cc::doc::UnitKind::Angle);
                const bool full = std::abs(std::abs(total) - 2 * kPi) < 1e-9;
                const double step = total / std::max(1, full ? n : n - 1);
                for (int k = 1; k < n; ++k) {
                    const double ca = std::cos(step * k), sa = std::sin(step * k), cx = c->x, cy = c->y;
                    drawCopy([=](double x, double y) {
                        return std::pair<double, double>{cx + (x - cx) * ca - (y - cy) * sa, cy + (x - cx) * sa + (y - cy) * ca};
                    });
                }
            }
        } else if (m_tool == Tool::RectangularPattern && m_cmdN1) {
            double ax = 0, ay = 0, ux = 1, uy = 0;
            if (!m_cmdDir.empty())
                lineOf(m_cmdDir, ax, ay, ux, uy);
            const double nx = -uy, ny = ux;
            const double d1 = evaluate(spacingOf(m_cmdD1, m_cmdFlip1, m_cmdN1->value()), 10);
            const double d2 = evaluate(spacingOf(m_cmdD2, m_cmdFlip2, m_cmdN2->value()), 10);
            for (int i = 0; i < m_cmdN1->value(); ++i)
                for (int j = 0; j < m_cmdN2->value(); ++j)
                    if (i || j) {
                        const double dx = ux * d1 * i + nx * d2 * j, dy = uy * d1 * i + ny * d2 * j;
                        drawCopy([=](double x, double y) { return std::pair<double, double>{x + dx, y + dy}; });
                    }
        }
    }
    // The fillet tool: the first curve picked; the arc a corner would get (as the value is typed).
    if (m_tool == Tool::Fillet && !m_filletFirst.empty())
        if (const sk::Curve* c = s->curve(m_filletFirst))
            if (const sk::Point *a = s->point(c->a), *b = s->point(c->b); a && b && c->type == sk::CurveType::Line)
                line(a->x, a->y, b->x, b->y, kSelected(), 2.4f, false);
    if (m_filletPreview) {
        std::vector<std::string> corners{m_filletPreview->point};
        corners.insert(corners.end(), m_filletPreview->on.begin(), m_filletPreview->on.end());
        // Similar corners not taken: ringed, to click (or Tab for all).
        for (const std::string& q : m_filletPreview->similar)
            if (!m_filletPreview->on.count(q))
                if (const sk::Point* pt = s->point(q))
                    o.points.push_back({toWorld(pt->x, pt->y), theme::tokens().hot, 11.f, false, false});
        if (!m_filletPreview->similar.empty())
            if (const sk::Point* pt = s->point(m_filletPreview->point)) {
                const bool all = m_filletPreview->on.size() == m_filletPreview->similar.size();
                cc::render::OverlayText t;
                t.at = toWorld(pt->x, pt->y);
                t.text = all ? tr("Tab: this corner only") : tr("Tab: all %n similar corners", nullptr,
                                                                 int(m_filletPreview->similar.size()) + 1);
                t.offset = QPointF(0, 34);
                t.background = theme::tokens().labelChip;
                t.frame = theme::tokens().hot;
                t.color = theme::tokens().labelText;
                o.texts.push_back(t);
            }
        for (const std::string& cornerId : corners)
        if (const sk::Point* p = s->point(cornerId)) {
            std::array<double, 2> da, db;
            double shortest = 1e300;
            if (cornerDirs(*s, cornerId, da, db, &shortest)) {
                const double ax = da[0], ay = da[1], bx = db[0], by = db[1];
                const double cosA = std::clamp(ax * bx + ay * by, -1.0, 1.0), half = std::acos(cosA) / 2;
                const double r = m_filletPreview->radius;
                if (half > 1e-3 && half < kPi / 2 - 1e-3) {
                    const double t = r / std::tan(half);   // corner to the tangent points
                    const double mx = ax + bx, my = ay + by, ml = std::hypot(mx, my);
                    const double cx = p->x + mx / ml * r / std::sin(half), cy = p->y + my / ml * r / std::sin(half);
                    const double t0x = p->x + ax * t, t0y = p->y + ay * t, t1x = p->x + bx * t, t1y = p->y + by * t;
                    double a0 = std::atan2(t0y - cy, t0x - cx), a1 = std::atan2(t1y - cy, t1x - cx);
                    double sweep = std::remainder(a1 - a0, 2 * kPi);
                    const QColor col = t > shortest ? kConflict() : kSelected();   // too big: red
                    polyArc(cx, cy, r, sweep >= 0 ? a0 : a1, (sweep >= 0 ? a0 : a1) + std::abs(sweep), col, 2.2f, false);
                    // The corner it takes away: dashed.
                    line(p->x, p->y, t0x, t0y, col, 1.f, true);
                    line(p->x, p->y, t1x, t1y, col, 1.f, true);
                }
            }
        }
    }
    // Trim, hovering: the piece a click would take away, red (Fusion's).
    if (m_tool == Tool::Trim && !m_trimming && m_hover.kind == Kind::Curve && !s->isBuiltin(m_hover.id)) {
        const Json piece = cc::doc::trimPiece(m_data, m_hover.id, m_hover.u, m_hover.v,
                                              m_solved ? cc::doc::projectedContext(*m_solved) : Json());
        const QColor red = kConflict();
        if (piece.contains("line")) {
            const Json& l = piece["line"];
            line(l[0][0].get<double>(), l[0][1].get<double>(), l[1][0].get<double>(), l[1][1].get<double>(), red, 2.4f, false);
        } else if (piece.contains("arc")) {
            const Json& a = piece["arc"];
            polyArc(a["c"][0].get<double>(), a["c"][1].get<double>(), a["r"].get<double>(), a["a0"].get<double>(),
                    a["a1"].get<double>(), red, 2.4f, false);
        }
    }
    // A drag trim: its path, and what it will cut (red).
    if (m_trimming) {
        const QColor red = kConflict();
        for (size_t i = 1; i < m_trimPath.size(); ++i) {
            double u0, v0, u1, v1;
            if (toSketch(m_trimPath[i - 1], u0, v0) && toSketch(m_trimPath[i], u1, v1))
                line(u0, v0, u1, v1, red, 1.4f, false);
        }
        for (const auto& [id, u, v] : m_trimHits)
            o.points.push_back({toWorld(u, v), red, 7.f, true, true});
    }
    // Tracking guides (SolidCraft's, drawn as Fusion's inference lines): dotted, level or plumb from the last two references the
    // cursor went by (centres, midpoints; points while a point is wanted) to where the cursor is
    // across from them, within a few pixels; near where the two guides cross, both end there.
    // Only to see by: they don't move the cursor.
    if (m_haveCursor && !m_track.empty() && !snapSuppressed() && !m_dragging && !m_pressed) {
        auto* view = m_viewport->view();
        double cu, cv;
        std::vector<std::array<double, 2>> refs;
        for (const std::string& r : m_track) {
            double u, v;
            if (trackPosition(r, u, v))
                refs.push_back({u, v});
        }
        auto screen = [&](double u, double v, QPointF& at) { return view->toPixels(toWorld(u, v), at); };
        auto dist = [&](double u, double v, QPointF to) {
            QPointF at;
            return screen(u, v, at) ? std::hypot(at.x() - to.x(), at.y() - to.y()) : 1e300;
        };
        auto guideLine = [&](const std::array<double, 2>& from, double u, double v) {
            QPointF a, b;
            if (!screen(from[0], from[1], a) || !screen(u, v, b) || std::hypot(a.x() - b.x(), a.y() - b.y()) <= kTrackWakePx)
                return;   // (too short to be one)
            dotted(from[0], from[1], u, v, kGuide());
            o.points.push_back({toWorld(from[0], from[1]), style::pointFill(), 7.f, true, true, kGuide()});   // (the reference: a small ring)
            ++m_guidesShown;
        };
        if (!refs.empty() && toSketch(m_cursor, cu, cv)) {
            // Where the level through one meets the plumb through the other.
            bool met = false;
            if (refs.size() == 2 && std::hypot(refs[0][0] - refs[1][0], refs[0][1] - refs[1][1]) > 1e-6) {
                double best = kTrackWakePx;
                std::array<double, 2> meet{};
                for (const std::array<double, 2>& at :
                     {std::array<double, 2>{refs[0][0], refs[1][1]}, std::array<double, 2>{refs[1][0], refs[0][1]}}) {
                    const double d = dist(at[0], at[1], m_cursor);
                    if (d < best) {
                        best = d;
                        meet = at;
                        met = true;
                    }
                }
                if (met) {
                    guideLine(refs[0], meet[0], meet[1]);
                    guideLine(refs[1], meet[0], meet[1]);
                }
            }
            if (!met)
                for (const auto& ref : refs) {
                    // Across from it, or straight up / down: whichever the cursor is nearer.
                    const std::array<double, 2> level{cu, ref[1]}, plumb{ref[0], cv};
                    const double dl = dist(level[0], level[1], m_cursor), dp = dist(plumb[0], plumb[1], m_cursor);
                    const auto& end = dl <= dp ? level : plumb;
                    if (std::min(dl, dp) < kTrackAxisPx)
                        guideLine(ref, end[0], end[1]);
                }
        }
    }
    // The tool in progress
    if (m_haveCursor && (m_tool != Tool::Select || m_paste)) {
        const Snap cur = m_hoverSnap.value_or(Snap{});
        // Where the click lands (Fusion's): a marker on it, inference lines dotted, and the glyphs
        // of the constraints the click makes by the cursor.
        if (m_hoverSnap && placesPoints()) {
            if (!snapSuppressed() && !midOnlyHeld()) {
                for (const auto& c : s->curves) {
                    if (s->isBuiltin(c.id))
                        continue;
                    visitQuadrants(*s, c, cur.u, cur.v, 22*cpx, [&](double x, double y, bool) {
                        o.points.push_back({toWorld(x,y),style::pointFill(),7.f,true,true,kGuide()});
                    });
                }
                if ((m_tool == Tool::Line || m_tool == Tool::Slot || m_tool == Tool::SlotCenter ||
                     m_tool == Tool::SlotOverall) && m_clicks.size() == 1 && !arcMode()) {
                    const Snap& a = m_clicks.front();
                    if (const auto* source = guideSource(a)) {
                        const auto *p = s->point(source->a), *q = s->point(source->b);
                        if (p && q) {
                            const double angle = std::atan2(q->y-p->y,q->x-p->x);
                            const double reach = std::max(105*cpx, std::hypot(cur.u-a.u,cur.v-a.v)+40*cpx);
                            const double x = reach*std::cos(angle), y = reach*std::sin(angle);
                            const double along = std::max({reach, std::hypot(p->x-a.u,p->y-a.v)+48*cpx,
                                                          std::hypot(q->x-a.u,q->y-a.v)+48*cpx});
                            const double u = along*std::cos(angle), v = along*std::sin(angle);
                            line(a.u-u,a.v-v,a.u+u,a.v+v,kGuide(),1.25f,true);
                            line(a.u+y,a.v-x,a.u-y,a.v+x,kGuide(),1.25f,true);
                            m_guidesShown += 2;
                        }
                    }
                }
            }
            snapMarker(cur);
            // In line with a point: dotted from it (no constraint).
            for (const std::string* id : {&cur.alignX, &cur.alignY})
                if (const sk::Point* p = id->empty() ? nullptr : s->point(*id))
                    dotted(p->x, p->y, cur.u, cur.v, kGuide());
            // The inference's line (tangent, through a centre, parallel, perpendicular, extension).
            if (cur.guide)
                dotted(cur.g0u, cur.g0v, cur.g1u, cur.g1v, kGuide());
            glyphRow(snapGlyphs(cur));
            m_labelShown = cur.label;
        }
        // A line drawn exactly level or plumb: the Horizontal / Vertical glyph by its middle, as the
        // constraint will show there once it's made.
        if ((m_tool == Tool::Line || m_tool == Tool::MidpointLine) && m_clicks.size() == 1 && m_hoverSnap && !arcMode()) {
            const Snap& a = m_clicks[0];
            const double dx = cur.u - a.u, dy = cur.v - a.v;
            const bool h = std::abs(dy) < 1e-9 && std::abs(dx) > 1e-9, v = std::abs(dx) < 1e-9 && std::abs(dy) > 1e-9;
            if (h || v) {
                const auto type = h ? sk::ConstraintType::Horizontal : sk::ConstraintType::Vertical;
                cc::render::OverlayText t;
                t.at = toWorld((a.u + cur.u) / 2, (a.v + cur.v) / 2);
                t.text = h ? QStringLiteral("H") : QStringLiteral("V");
                t.offset = h ? QPointF(0, -16) : QPointF(16, 0);
                t.mask = style::glyph(type, gdpr);
                t.color = kGuide();
                t.background = style::glyphChip();
                t.frame = style::glyphBorder();
                t.pad = 0;
                pinnedAt.insert(o.texts.size());
                o.texts.push_back(t);
                m_lineGlyph = h ? "H" : "V";
            }
        }
        // The tangent arc being drawn: from a curve's end, along it, to the cursor.
        auto tangentArc = [&](const std::string& curveId, const std::string& pointId, double qx, double qy) {
            const sk::Curve* c = s->curve(curveId);
            const sk::Point* p = s->point(pointId);
            if (!c || !p)
                return;
            std::vector<std::array<double, 2>> pts;
            try {
                pts = sk::sampleCurve(*s, *c, 48);
            } catch (const std::exception&) {
                return;
            }
            if (pts.size() < 2)
                return;
            const size_t n = pts.size();
            const bool atStart = std::hypot(pts[0][0] - p->x, pts[0][1] - p->y) <=
                                 std::hypot(pts[n - 1][0] - p->x, pts[n - 1][1] - p->y);
            double tx = atStart ? pts[0][0] - pts[1][0] : pts[n - 1][0] - pts[n - 2][0];
            double ty = atStart ? pts[0][1] - pts[1][1] : pts[n - 1][1] - pts[n - 2][1];
            const double tl = std::hypot(tx, ty);
            if (tl < 1e-12)
                return;
            tx /= tl;
            ty /= tl;
            const double dx = qx - p->x, dy = qy - p->y, d2 = dx * dx + dy * dy;
            const double nx = -ty, ny = tx, dn = dx * nx + dy * ny;
            if (d2 < 1e-18)
                return;
            if (std::abs(dn) < 1e-9 * std::sqrt(d2)) {
                line(p->x, p->y, qx, qy, kPreview(), 1.6f, false);
                return;
            }
            const double r = d2 / (2 * dn);   // signed: > 0 turns left
            const double cx = p->x + nx * r, cy = p->y + ny * r;
            double a0 = std::atan2(p->y - cy, p->x - cx), a1 = std::atan2(qy - cy, qx - cx);
            if (r > 0) {
                while (a1 <= a0)
                    a1 += 2 * kPi;
                polyArc(cx, cy, std::abs(r), a0, a1, kPreview(), 1.6f, false);
            } else {
                while (a0 <= a1)
                    a0 += 2 * kPi;
                polyArc(cx, cy, std::abs(r), a1, a0, kPreview(), 1.6f, false);
            }
        };
        const bool chainArc = (m_arcFromChain && m_pressed && (m_cursor - m_pressAt).manhattanLength() > 4 &&
                               !m_clicks.empty()) ||
                              arcMode();
        if (chainArc)
            tangentArc(arcMode() ? arcFrom() : m_chainCurve, m_clicks[0].point, cur.u, cur.v);
        if (m_tool == Tool::TangentArc && !m_tangentFrom.empty())
            tangentArc(m_tangentFrom, m_tangentAt, cur.u, cur.v);
        // Fusion's value boxes: the typed value (with a caret in the active one) or the measured
        // one, in a box framed blue when it takes the keys.
        const QColor boxBg = theme::tokens().field;
        const QColor boxText = theme::tokens().text;
        auto valueBox = [&](double x, double y, QPointF off, int field, const QString& measured) {
            // As Fusion's input box: a clean box; the active one framed blue with its value
            // selected (typing replaces it), then what's typed with a caret; the other plain.
            const bool active = typing() && field == m_typedField;
            const QString typed = field >= 0 && field < 2 ? m_typed[field] : QString();
            cc::render::OverlayText t;
            t.at = toWorld(x, y);
            t.offset = off;
            // Kept inside the view, and off the pointer (SolidCraft's): pushed above or below it.
            if (QPointF c; m_viewport->view()->toPixels(t.at, c)) {
                const QString shown = field >= 0 && field < 2 && !m_typed[field].isEmpty() ? m_typed[field] : measured;
                const double hw = 3.8 * shown.size() + 12, hh = 12;
                const double vw = m_viewport->view()->width(), vh = m_viewport->view()->height();
                QPointF p = c + off;
                if (m_haveCursor && std::abs(p.x() - m_cursor.x()) < hw + 10 && std::abs(p.y() - m_cursor.y()) < hh + 10)
                    p.setY(m_cursor.y() + (p.y() >= m_cursor.y() ? 1 : -1) * (hh + 10));
                if (vw > 2 * hw + 8)
                    p.setX(std::clamp(p.x(), hw + 4, vw - hw - 4));
                if (vh > 2 * hh + 8)
                    p.setY(std::clamp(p.y(), hh + 4, vh - hh - 4));
                t.offset = p - c;
            }
            t.pixelSize = theme::tokens().dimFontPx;
            t.pad = 7;
            t.padY = 3;
            t.background = boxBg;
            t.frame = active ? theme::tokens().accent : theme::tokens().valueBorder;
            if (field >= 0 && field < 2 && !m_typedError[field].isEmpty())
                t.frame = kConflict();   // its value won't do (said on the status line)
            if (!typed.isEmpty()) {
                t.text = typed + (active ? QStringLiteral("|") : QString());
                t.color = boxText;
                o.texts.push_back(t);
                return;
            }
            t.text = measured;
            if (!active) {
                t.color = boxText;
                o.texts.push_back(t);
                return;
            }
            t.color = Qt::transparent;   // the box alone; the selected value over it
            o.texts.push_back(t);
            t.pad = 1.5f;
            t.padY = 0;
            t.frame = Qt::transparent;
            t.background = theme::withAlpha(theme::tokens().accentFill, 0.25);
            t.color = boxText;
            o.texts.push_back(t);
        };
        // A linear dimension beside a segment, on the side away from (cx, cy), its value boxed.
        auto previewDim = [&](double x0, double y0, double x1, double y1, double cx, double cy, int field) {
            const double dx = x1 - x0, dy = y1 - y0, l = std::hypot(dx, dy);
            if (l < 1e-12)
                return;
            double nx = -dy / l, ny = dx / l;
            if ((x0 + x1) / 2 - cx != 0 || (y0 + y1) / 2 - cy != 0)
                if (nx * ((x0 + x1) / 2 - cx) + ny * ((y0 + y1) / 2 - cy) < 0)
                    nx = -nx, ny = -ny;
            const double off = 26 * px, gap = 4 * px, over = 6 * px;
            line(x0 + nx * gap, y0 + ny * gap, x0 + nx * (off + over), y0 + ny * (off + over), kDimLine(), 1.f, false);
            line(x1 + nx * gap, y1 + ny * gap, x1 + nx * (off + over), y1 + ny * (off + over), kDimLine(), 1.f, false);
            const double ax = x0 + nx * off, ay = y0 + ny * off, bx = x1 + nx * off, by = y1 + ny * off;
            line(ax, ay, bx, by, kDimLine(), 1.f, false);
            arrowHead(ax, ay, -dx, -dy);
            arrowHead(bx, by, dx, dy);
            valueBox((ax + bx) / 2, (ay + by) / 2, QPointF(0, 0), field, num(l));
        };
        auto at = [](const Snap& sn) { return std::pair<double, double>{sn.u, sn.v}; };
        if (!m_clicks.empty()) {
            const auto [u0, v0] = at(m_clicks[0]);
            const auto [u1, v1] = at(typedEnd(cur));
            switch (m_tool) {
            case Tool::Line: {
                if (chainArc)
                    break;   // drawing a tangent arc off the chain's end instead
                line(u0, v0, u1, v1, kPreview(), 1.6f, false);
                const double l = std::hypot(u1 - u0, v1 - v0);
                if (l < 1e-12)
                    break;
                // Its length beside it (on its left), its angle from the sketch's X at its start.
                const double nx = -(v1 - v0) / l, ny = (u1 - u0) / l;
                previewDim(u0, v0, u1, v1, (u0 + u1) / 2 - nx, (v0 + v1) / 2 - ny, 0);
                const double a1 = std::atan2(v1 - v0, u1 - u0), rr = 34 * px;
                line(u0, v0, u0 + rr * 1.25, v0, kDimLine(), 1.f, true);
                if (std::abs(a1) > 1e-9)
                    polyArc(u0, v0, rr, std::min(0.0, a1), std::max(0.0, a1), kDimLine(), 1.f, false);
                valueBox(u0 + (rr + 18 * px) * std::cos(a1 / 2), v0 + (rr + 18 * px) * std::sin(a1 / 2), QPointF(0, 0), 1,
                         QString::number(a1 * 180 / kPi, 'f', 1) + QStringLiteral("°"));
                break;
            }
            case Tool::MidpointLine: {
                // Both ways from the midpoint: its length beside it, its angle at the midpoint.
                const double x0 = 2 * u0 - u1, y0 = 2 * v0 - v1;
                line(x0, y0, u1, v1, kPreview(), 1.6f, false);
                o.points.push_back({toWorld(u0, v0), kPreview(), 6.f, true, true});   // the midpoint
                const double l = std::hypot(u1 - x0, v1 - y0);
                if (l < 1e-12)
                    break;
                const double nx = -(v1 - y0) / l, ny = (u1 - x0) / l;
                previewDim(x0, y0, u1, v1, u0 - nx, v0 - ny, 0);
                const double a1 = std::atan2(v1 - v0, u1 - u0), rr = 34 * px;
                line(u0, v0, u0 + rr * 1.25, v0, kDimLine(), 1.f, true);
                if (std::abs(a1) > 1e-9)
                    polyArc(u0, v0, rr, std::min(0.0, a1), std::max(0.0, a1), kDimLine(), 1.f, false);
                valueBox(u0 + (rr + 18 * px) * std::cos(a1 / 2), v0 + (rr + 18 * px) * std::sin(a1 / 2), QPointF(0, 0), 1,
                         QString::number(a1 * 180 / kPi, 'f', 1) + QStringLiteral("°"));
                break;
            }
            case Tool::Rectangle:
            case Tool::CenterRectangle: {
                double x0 = u0, y0 = v0, x1 = u1, y1 = v1;
                if (m_tool == Tool::CenterRectangle) {
                    x0 = 2 * u0 - u1;
                    y0 = 2 * v0 - v1;
                }
                line(x0, y0, x1, y0, kPreview(), 1.6f, false);
                line(x1, y0, x1, y1, kPreview(), 1.6f, false);
                line(x1, y1, x0, y1, kPreview(), 1.6f, false);
                line(x0, y1, x0, y0, kPreview(), 1.6f, false);
                {
                    // Width along the top, height up the right side, outside it.
                    const double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
                    const double lx = std::min(x0, x1), hx = std::max(x0, x1), ly = std::min(y0, y1), hy = std::max(y0, y1);
                    previewDim(lx, hy, hx, hy, cx, cy, 0);
                    previewDim(hx, ly, hx, hy, cx, cy, 1);
                }
                break;
            }
            case Tool::Circle:
                {
                    // Its diameter through the centre towards the cursor, the value on it.
                    const double r = std::hypot(u1 - u0, v1 - v0);
                    polyArc(u0, v0, r, 0, 2 * kPi, kPreview(), 1.6f, false);
                    if (r > 1e-12) {
                        const double dx = (u1 - u0) / r, dy = (v1 - v0) / r;
                        line(u0 - dx * r, v0 - dy * r, u1, v1, kDimLine(), 1.f, false);
                        arrowHead(u1, v1, dx, dy);
                        arrowHead(u0 - dx * r, v0 - dy * r, -dx, -dy);
                        valueBox(u0 + dx * r * 0.5, v0 + dy * r * 0.5, QPointF(0, 0), 0,
                                 QStringLiteral("⌀") + num(2 * r));
                    }
                }
                break;
            case Tool::Polygon:
            case Tool::CircumPolygon:
            case Tool::EdgePolygon: {
                int n = m_polygonSides;
                if (!m_typed[1].isEmpty()) {
                    const int t = int(std::lround(evaluate(m_typed[1], n, cc::doc::UnitKind::Unitless)));
                    if (t >= 3 && t <= 200)
                        n = t;
                }
                double cx = u0, cy = v0, r = std::hypot(u1 - u0, v1 - v0), a0 = std::atan2(v1 - v0, u1 - u0);
                bool circum = m_tool == Tool::CircumPolygon;
                if (m_tool == Tool::EdgePolygon) {
                    // The edge (to the cursor, then the side it's on).
                    double bx = u1, by = v1, side = 1;
                    if (m_clicks.size() == 2) {
                        std::tie(bx, by) = at(m_clicks[1]);
                        side = ((bx - u0) * (v1 - v0) - (by - v0) * (u1 - u0)) >= 0 ? 1 : -1;
                    }
                    const double lx = bx - u0, ly = by - v0, l = std::hypot(lx, ly);
                    if (l < 1e-12)
                        break;
                    const double h = l / 2 / std::tan(kPi / n);
                    cx = (u0 + bx) / 2 - ly / l * h * side;
                    cy = (v0 + by) / 2 + lx / l * h * side;
                    r = std::hypot(u0 - cx, v0 - cy);
                    a0 = std::atan2(v0 - cy, u0 - cx);
                    circum = false;
                    if (m_clicks.size() == 1)
                        previewDim(u0, v0, bx, by, cx, cy, 0);
                } else {
                    line(u0, v0, u1, v1, kDimLine(), 1.f, true);
                    valueBox((u0 + u1) / 2, (v0 + v1) / 2, QPointF(0, -14), 0, QStringLiteral("R") + num(r));
                }
                const double vr = circum ? r / std::cos(kPi / n) : r, off = circum ? kPi / n : 0;
                for (int i = 0; i < n; ++i) {
                    const double a = a0 + off + 2 * kPi * i / n, b = a0 + off + 2 * kPi * (i + 1) / n;
                    line(cx + vr * std::cos(a), cy + vr * std::sin(a), cx + vr * std::cos(b), cy + vr * std::sin(b),
                         kPreview(), 1.6f, false);
                }
                if (circum)
                    polyArc(cx, cy, r, 0, 2 * kPi, kPreview(), 1.f, true);
                if (m_clicks.size() == 1)
                    valueBox(cx, cy, QPointF(0, 0), 1, QString::number(n));   // the sides (Tab)
                break;
            }
            case Tool::Slot:
            case Tool::SlotOverall:
            case Tool::SlotCenter:
            case Tool::SlotArc3:
            case Tool::SlotArcCenter: {
                SlotPath sp;
                if (!slotPath(m_clicks, cur, sp)) {
                    // Not enough for the middle yet: what's clicked joined to the cursor.
                    for (size_t i = 0; i < m_clicks.size(); ++i) {
                        const auto [xa, ya] = at(m_clicks[i]);
                        const auto [xb, yb] = i + 1 < m_clicks.size() ? at(m_clicks[i + 1]) : at(cur);
                        line(xa, ya, xb, yb, kPreview(), 1.f, true);
                    }
                    break;
                }
                if (sp.arc) {
                    const double lo = std::min(sp.a0, sp.a0 + sp.sweep), hi = std::max(sp.a0, sp.a0 + sp.sweep);
                    polyArc(sp.cx, sp.cy, sp.r, lo, hi, kPreview(), 1.f, true);
                    if (sp.width > 0) {
                        const double h = sp.width / 2;
                        polyArc(sp.cx, sp.cy, sp.r + h, lo, hi, kPreview(), 1.6f, false);
                        if (sp.r > h)
                            polyArc(sp.cx, sp.cy, sp.r - h, lo, hi, kPreview(), 1.6f, false);
                        polyArc(sp.cx + sp.r*std::cos(lo), sp.cy + sp.r*std::sin(lo), h, lo + kPi, lo + 2*kPi, kPreview(), 1.6f, false);
                        polyArc(sp.cx + sp.r*std::cos(hi), sp.cy + sp.r*std::sin(hi), h, hi, hi + kPi, kPreview(), 1.6f, false);
                    }
                } else {
                    line(sp.ax, sp.ay, sp.bx, sp.by, kPreview(), 1.f, true);
                    if (m_tool == Tool::Slot && m_clicks.size() == 1)
                        valueBox((sp.ax+sp.bx)/2, (sp.ay+sp.by)/2, QPointF(0, -14), 0, num(std::hypot(sp.bx-sp.ax, sp.by-sp.ay)));
                    if (sp.width > 0) {
                        const double l = std::max(std::hypot(sp.bx - sp.ax, sp.by - sp.ay), 1e-12), h = sp.width / 2;
                        const double nx = -(sp.by - sp.ay) / l * h, ny = (sp.bx - sp.ax) / l * h;
                        const double a = std::atan2(sp.by - sp.ay, sp.bx - sp.ax);
                        line(sp.ax + nx, sp.ay + ny, sp.bx + nx, sp.by + ny, kPreview(), 1.6f, false);
                        line(sp.ax - nx, sp.ay - ny, sp.bx - nx, sp.by - ny, kPreview(), 1.6f, false);
                        polyArc(sp.bx, sp.by, h, a - kPi / 2, a + kPi / 2, kPreview(), 1.6f, false);
                        polyArc(sp.ax, sp.ay, h, a + kPi / 2, a + 3 * kPi / 2, kPreview(), 1.6f, false);
                        if (m_tool == Tool::Slot) {
                            const double mx = (sp.ax+sp.bx)/2, my = (sp.ay+sp.by)/2;
                            line(mx-nx, my-ny, mx+nx, my+ny, kDimLine(), 1.f, false);
                            valueBox(mx, my, QPointF(0, 0), 0, num(sp.width));
                        }
                    }
                }
                break;
            }
            case Tool::Ellipse:
                if (m_clicks.size() == 1) {
                    line(u0, v0, u1, v1, kPreview(), 1.f, true);
                    valueBox((u0 + u1) / 2, (v0 + v1) / 2, QPointF(0, -14), 0, num(std::hypot(u1 - u0, v1 - v0)));
                } else {
                    const auto [ax, ay] = at(m_clicks[1]);
                    const double R = std::hypot(ax - u0, ay - v0), th = std::atan2(ay - v0, ax - u0);
                    const double r = R > 1e-12 ? std::abs(((ax - u0) * (v1 - v0) - (ay - v0) * (u1 - u0)) / R) : 0;
                    {
                        // The minor radius, across from the centre.
                        const double side = ((ax - u0) * (v1 - v0) - (ay - v0) * (u1 - u0)) >= 0 ? 1 : -1;
                        const double mx = u0 - std::sin(th) * r * side, my = v0 + std::cos(th) * r * side;
                        line(u0, v0, mx, my, kDimLine(), 1.f, true);
                        valueBox((u0 + mx) / 2, (v0 + my) / 2, QPointF(0, 0), 0, num(r));
                    }
                    for (int i = 0; i < 72; ++i) {
                        auto pt = [&](int k) {
                            const double a = 2 * kPi * k / 72;
                            const double x = R * std::cos(a), y = r * std::sin(a);
                            return std::pair<double, double>{u0 + x * std::cos(th) - y * std::sin(th),
                                                             v0 + x * std::sin(th) + y * std::cos(th)};
                        };
                        const auto [x0, y0] = pt(i);
                        const auto [x1, y1] = pt(i + 1);
                        line(x0, y0, x1, y1, kPreview(), 1.6f, false);
                    }
                }
                break;
            case Tool::Spline:
            case Tool::FitSpline: {
                // A spline shows its control polygon dashed; both show the curve they'd make.
                if (m_tool == Tool::Spline)
                    for (size_t i = 1; i <= m_clicks.size(); ++i) {
                        const auto [xa, ya] = at(m_clicks[i - 1]);
                        const auto [xb, yb] = i < m_clicks.size() ? at(m_clicks[i]) : at(cur);
                        line(xa, ya, xb, yb, kPreview(), 1.f, true);
                    }
                sk::Sketch tmp;
                sk::Curve c;
                c.id = "$preview";
                c.type = m_tool == Tool::Spline ? sk::CurveType::Spline : sk::CurveType::FitSpline;
                for (size_t i = 0; i <= m_clicks.size(); ++i) {
                    const auto [x, y] = i < m_clicks.size() ? at(m_clicks[i]) : at(cur);
                    sk::Point p;
                    p.id = "$q" + std::to_string(i);
                    p.x = x;
                    p.y = y;
                    tmp.points.push_back(p);
                    c.poles.push_back(p.id);
                }
                c.a = c.poles.front();
                c.b = c.poles.back();
                tmp.curves.push_back(c);
                tmp.reindex();
                try {
                    const auto pts = sk::sampleCurve(tmp, tmp.curves.back(), 96);
                    for (size_t i = 1; i < pts.size(); ++i)
                        line(pts[i - 1][0], pts[i - 1][1], pts[i][0], pts[i][1], kPreview(), 1.6f, false);
                } catch (const std::exception&) {
                    for (size_t i = 1; i <= m_clicks.size(); ++i) {
                        const auto [xa, ya] = at(m_clicks[i - 1]);
                        const auto [xb, yb] = i < m_clicks.size() ? at(m_clicks[i]) : at(cur);
                        line(xa, ya, xb, yb, kPreview(), 1.f, true);
                    }
                }
                break;
            }
            case Tool::Conic:
                if (m_clicks.size() == 1) {
                    line(u0, v0, u1, v1, kPreview(), 1.f, true);
                } else {
                    const auto [bx, by] = at(m_clicks[1]);
                    line(u0, v0, u1, v1, kPreview(), 1.f, true);
                    line(u1, v1, bx, by, kPreview(), 1.f, true);
                    double rho = 0.5;
                    if (!m_typed[0].isEmpty())
                        rho = std::clamp(evaluate(valueExpr(m_typed[0]), 0.5, cc::doc::UnitKind::Unitless), 0.01, 0.99);
                    const double wm = rho / (1 - rho);   // the apex's weight (a rational quadratic)
                    double px0 = u0, py0 = v0;
                    for (int i = 1; i <= 48; ++i) {
                        const double t = i / 48.0, w0 = (1 - t) * (1 - t), w1 = 2 * t * (1 - t) * wm, w2 = t * t;
                        const double ws = w0 + w1 + w2;
                        const double x = (w0 * u0 + w1 * u1 + w2 * bx) / ws, y = (w0 * v0 + w1 * v1 + w2 * by) / ws;
                        line(px0, py0, x, y, kPreview(), 1.6f, false);
                        px0 = x;
                        py0 = y;
                    }
                    valueBox(u1, v1, QPointF(0, -22), 0, QString::number(rho, 'g', 3));
                }
                break;
            case Tool::Rect3:
                if (m_clicks.size() == 1) {
                    line(u0, v0, u1, v1, kPreview(), 1.6f, false);
                    previewDim(u0, v0, u1, v1, (u0 + u1) / 2 + (v1 - v0), (v0 + v1) / 2 - (u1 - u0), 0);
                } else {
                    const auto [bx, by] = at(m_clicks[1]);
                    const double l = std::max(std::hypot(bx - u0, by - v0), 1e-12);
                    const double ux = (bx - u0) / l, uy = (by - v0) / l;
                    const double w = ux * (v1 - v0) - uy * (u1 - u0), nx = -uy * w, ny = ux * w;
                    line(u0, v0, bx, by, kPreview(), 1.6f, false);
                    line(bx, by, bx + nx, by + ny, kPreview(), 1.6f, false);
                    line(bx + nx, by + ny, u0 + nx, v0 + ny, kPreview(), 1.6f, false);
                    line(u0 + nx, v0 + ny, u0, v0, kPreview(), 1.6f, false);
                    previewDim(bx, by, bx + nx, by + ny, (u0 + bx) / 2 + nx / 2, (v0 + by) / 2 + ny / 2, 0);
                }
                break;
            case Tool::Circle2: {
                const double d = std::hypot(u1 - u0, v1 - v0);
                polyArc((u0 + u1) / 2, (v0 + v1) / 2, d / 2, 0, 2 * kPi, kPreview(), 1.6f, false);
                line(u0, v0, u1, v1, kDimLine(), 1.f, false);
                valueBox((u0 + u1) / 2, (v0 + v1) / 2, QPointF(0, -14), 0, QStringLiteral("⌀") + num(d));
                break;
            }
            case Tool::Circle3:
                if (m_clicks.size() == 1) {
                    line(u0, v0, u1, v1, kPreview(), 1.f, true);
                } else {
                    const auto [bx, by] = at(m_clicks[1]);
                    const double dd = 2 * (u0 * (by - v1) + bx * (v1 - v0) + u1 * (v0 - by));
                    if (std::abs(dd) > 1e-12) {
                        const double a2 = u0 * u0 + v0 * v0, b2 = bx * bx + by * by, c2 = u1 * u1 + v1 * v1;
                        const double cx = (a2 * (by - v1) + b2 * (v1 - v0) + c2 * (v0 - by)) / dd;
                        const double cy = (a2 * (u1 - bx) + b2 * (u0 - u1) + c2 * (bx - u0)) / dd;
                        polyArc(cx, cy, std::hypot(u0 - cx, v0 - cy), 0, 2 * kPi, kPreview(), 1.6f, false);
                    }
                }
                break;
            case Tool::ArcCenter:
                if (m_clicks.size() == 1) {
                    line(u0, v0, u1, v1, kPreview(), 1.f, true);
                } else {
                    const auto [sx, sy] = at(m_clicks[1]);
                    const double r = std::hypot(sx - u0, sy - v0);
                    const double a0 = std::atan2(sy - v0, sx - u0);
                    // Round the way the cursor went (past a half turn too), or the typed angle.
                    double sweep = std::abs(m_arcSweep) > 1e-9 ? m_arcSweep
                                                               : std::remainder(std::atan2(v1 - v0, u1 - u0) - a0, 2 * kPi);
                    if (!m_typed[0].isEmpty())
                        sweep = (m_arcSweep < 0 ? -1 : 1) *
                                std::min(std::abs(evaluate(withUnit(valueExpr(m_typed[0]), "deg"), 0, cc::doc::UnitKind::Angle)),
                                         2 * kPi - 1e-6);
                    line(u0, v0, sx, sy, kPreview(), 1.f, true);
                    line(u0, v0, u0 + r * std::cos(a0 + sweep), v0 + r * std::sin(a0 + sweep), kPreview(), 1.f, true);
                    polyArc(u0, v0, r, std::min(a0, a0 + sweep), std::max(a0, a0 + sweep), kPreview(), 1.6f, false);
                    const double am = a0 + sweep / 2, rr = r * 0.6;
                    valueBox(u0 + rr * std::cos(am), v0 + rr * std::sin(am), QPointF(0, 0), 0,
                             QString::number(std::abs(sweep) * 180 / kPi, 'f', 1) + QStringLiteral("°"));
                }
                break;
            case Tool::Move:
            case Tool::Copy: {
                // The selection where it would go.
                line(u0, v0, u1, v1, kPreview(), 1.f, true);
                const double dx = u1 - u0, dy = v1 - v0;
                for (const std::string& id : m_selection)
                    if (const sk::Curve* c = s->curve(id))
                        try {
                            const auto pts = sk::sampleCurve(*s, *c, 32);
                            for (size_t i = 1; i < pts.size(); ++i)
                                line(pts[i - 1][0] + dx, pts[i - 1][1] + dy, pts[i][0] + dx, pts[i][1] + dy, kPreview(),
                                     1.2f, true);
                        } catch (const std::exception&) {
                        }
                break;
            }
            case Tool::Arc3:
                if (m_clicks.size() == 1) {
                    line(u0, v0, u1, v1, kPreview(), 1.f, true);
                } else {
                    // Through start, the cursor and end.
                    const auto [ex, ey] = at(m_clicks[1]);
                    const double ax = u0, ay = v0, mx = u1, my = v1, bx = ex, by = ey;
                    const double dd = 2 * (ax * (my - by) + mx * (by - ay) + bx * (ay - my));
                    if (std::abs(dd) > 1e-12) {
                        const double a2 = ax * ax + ay * ay, m2 = mx * mx + my * my, b2 = bx * bx + by * by;
                        const double cx = (a2 * (my - by) + m2 * (by - ay) + b2 * (ay - my)) / dd;
                        const double cy = (a2 * (bx - mx) + m2 * (ax - bx) + b2 * (mx - ax)) / dd;
                        const bool ccw = (mx - ax) * (by - ay) - (my - ay) * (bx - ax) > 0;
                        double s0 = std::atan2((ccw ? ay : by) - cy, (ccw ? ax : bx) - cx);
                        double s1 = std::atan2((ccw ? by : ay) - cy, (ccw ? bx : ax) - cx);
                        while (s1 <= s0)
                            s1 += 2 * kPi;
                        polyArc(cx, cy, std::hypot(ax - cx, ay - cy), s0, s1, kPreview(), 1.6f, false);
                    }
                }
                break;
            default: break;
            }
        }
    }
    // Fusion keeps badges and values apart: a badge that would cover a value or another badge
    // moves along to the next free place beside its curve.
    {
        const auto* view = m_viewport->view();
        auto rectOf = [&](const cc::render::OverlayText& t, QRectF& r) {
            QPointF c;
            if (!view->toPixels(t.at, c))
                return false;
            c += t.offset;
            QSizeF sz = t.mask.isNull() ? QSizeF(7.4 * t.text.size() + 8, 18)
                                        : QSizeF(t.mask.size()) / t.mask.devicePixelRatio();
            if (t.angle != 0) {   // a turned value: its bounding box
                const double ca = std::abs(std::cos(t.angle)), sa = std::abs(std::sin(t.angle));
                sz = QSizeF(sz.width() * ca + sz.height() * sa, sz.width() * sa + sz.height() * ca);
            }
            r = QRectF(c - QPointF(sz.width() / 2, sz.height() / 2), sz);
            return true;
        };
        std::vector<QRectF> taken;
        for (const auto& t : o.texts) {
            QRectF r;
            if (t.mask.isNull() && rectOf(t, r))
                taken.push_back(r);
        }
        for (size_t i = 0; i < o.texts.size(); ++i) {
            auto& t = o.texts[i];
            QRectF r;
            if (t.mask.isNull() || haloAt.count(i) || pinnedAt.count(i) || !rectOf(t, r))
                continue;
            const QPointF base = t.offset;
            // Where it belongs, else the nearest free place round it (rings of 8 and 12, at most
            // ~30 px off); none free: where it belongs (overlapping beats wandering off).
            std::vector<QPointF> steps{{0, 0}};
            for (int k = 0; k < 8; ++k)
                steps.push_back(QPointF(std::cos(k * kPi / 4), std::sin(k * kPi / 4)) * 18.0);
            for (int k = 0; k < 12; ++k)
                steps.push_back(QPointF(std::cos(k * kPi / 6 + kPi / 12), std::sin(k * kPi / 6 + kPi / 12)) * 30.0);
            for (const QPointF& step : steps) {
                const QRectF tryR = r.translated(step);
                bool hit = false;
                for (const QRectF& q : taken)
                    hit = hit || q.intersects(tryR.adjusted(1, 1, -1, -1));
                if (!hit) {
                    t.offset = base + step;
                    if (i > 0 && haloAt.count(i - 1))
                        o.texts[i - 1].offset = t.offset;
                    r = tryR;
                    break;
                }
            }
            taken.push_back(r);
        }
    }
    // The cursor, as Fusion's: a yellow cross where a point would land (snapped), and the
    // tool's mark at its lower right.
    if (m_haveCursor && (m_tool != Tool::Select || m_paste) && !m_dragging && m_dimDrag.empty()) {
        const Snap cur = m_hoverSnap.value_or(Snap{});
        const double cp = pixelSize(m_cursor);
        if (placesPoints() && cp > 0 && m_hoverSnap) {
            const QColor cross = kInfer();
            const double arm = 7 * cp;
            line(cur.u - arm, cur.v, cur.u + arm, cur.v, cross, 1.f, false);
            line(cur.u, cur.v - arm, cur.u, cur.v + arm, cross, 1.f, false);
        }
        double mu, mv;
        const double dpr = m_viewport->view()->devicePixelRatio();
        const int lineStyle = m_centerlineMode && (m_tool == Tool::Line || m_tool == Tool::MidpointLine) ? 2 : m_constructionMode && drawsCurves() ? 1 : 0;
        const Tool markTool = m_paste ? Tool::Copy : arcMode() ? Tool::TangentArc : m_tool;
        const QImage mark = toolMark(markTool, dpr, false, lineStyle);
        if (!mark.isNull() && toSketch(m_cursor, mu, mv)) {
            cc::render::OverlayText t;
            t.at = toWorld(mu, mv);
            t.text = QStringLiteral("tool");
            t.offset = QPointF(20, 20);
            t.mask = toolMark(markTool, dpr, true, lineStyle);
            t.color = style::glyphHalo();
            o.texts.push_back(t);
            t.mask = mark;
            t.color = lineStyle ? style::construction() : theme::tokens().textDim;
            o.texts.push_back(t);
        }
    }
    m_viewport->view()->setOverlay(std::move(o));
}

// ---- Edits --------------------------------------------------------------------------------

bool SketchEditor::apply(const Json& argsIn, const QString& label, Json* out)
{
    Json args = argsIn;
    if (args.contains("add"))
        addPickedSupports(args["add"]);
    args["feature"] = m_featureId;
    args["label"] = label.toStdString();
    // Construction on (X while drawing): what is drawn is construction.
    if (m_centerlineMode && (m_tool == Tool::Line || m_tool == Tool::MidpointLine) && args.contains("add") && args["add"].contains("curves"))
        for (Json& c : args["add"]["curves"])
            if (c.value("type", "") == "line" && !c.contains("construction"))
                c["centerline"] = true;
    if (m_constructionMode && args.contains("add") && args["add"].contains("curves"))
        for (Json& c : args["add"]["curves"])
            if (!c.contains("construction") && !c.contains("centerline"))
                c["construction"] = true;
    // An infinite line: the line drawn is one, and the chain ends there (one at a time).
    const bool infinite = m_infiniteMode && m_tool == Tool::Line && args.contains("add") && args["add"].contains("curves");
    if (infinite)
        for (Json& c : args["add"]["curves"])
            if (c.value("type", "") == "line") {
                c["infinite"] = true;
                c["construction"] = true;
            }
    if (infinite)
        QTimer::singleShot(0, this, [this] {
            if (m_tool == Tool::Line && m_infiniteMode) {
                m_clicks.clear();   // (the next click starts another)
                rebuildOverlay();
            }
        });
    m_lastError.clear();
    try {
        Json r = m_doc->apply("sketch.edit", args);
        m_waitGeneration = m_doc->generation();
        m_conflicts.clear();
        // Added though it adds nothing (SolidCraft's: kept, dimmed): say what it follows from.
        if (r.contains("redundant") && !r["redundant"].empty()) {
            QStringList by;
            for (const Json& id : r["redundant"])
                for (const Json& b : r.value("implied_by", Json::object()).value(id.get<std::string>(), Json::array()))
                    if (!by.contains(QString::fromStdString(b.get<std::string>())))
                        by << QString::fromStdString(b.get<std::string>());
            emit status(by.isEmpty() ? tr("Added, though it's redundant: the sketch already holds it (it's shown dimmed)")
                                     : tr("Added, though it's redundant: already implied by %1 (it's shown dimmed)").arg(by.join(", ")));
        } else if (r.contains("made_driven") && !r["made_driven"].empty()) {
            emit status(tr("The sketch already determines that dimension, so it was added as a driven (reference) dimension"));
        }
        if (out)
            *out = std::move(r);
        return true;
    } catch (const cc::doc::OpError& e) {
        m_lastError = QString::fromUtf8(e.what());
        // Refused for a conflict: what it conflicts with, red in the view till the next edit.
        m_conflicts = {e.related.begin(), e.related.end()};
        emit status(m_conflicts.empty() ? m_lastError : m_lastError + tr(" (shown red)"));
        rebuildOverlay();
        return false;
    }
}

std::string SketchEditor::centerRef(const Snap& s, Json& add, int& tmp, Json& constraints)
{
    if (s.point.empty())
        return pointRef(s, add, tmp, constraints);
    const std::string id = "$p" + std::to_string(++tmp);
    add["points"][id] = Json::array({s.u, s.v});
    constraints.push_back({{"type", "coincident"}, {"refs", Json::array({id, s.point})}, {"infer", true}});
    return id;
}

// What a snap stands for becomes its constraint, sent "infer": the sketch leaves out what it
// already has or can't take (SolidCraft's if_redundant: refuse), one at a time, and keeps the rest.
std::string SketchEditor::pointRef(const Snap& s, Json& add, int& tmp, Json& constraints)
{
    if (!s.point.empty())
        return s.point;
    const std::string id = "$p" + std::to_string(++tmp);
    add["points"][id] = Json::array({s.u, s.v});
    constrainSnap(s, id, add, tmp, constraints);
    return id;
}

// Also used for points created inside a slot maker and for existing drag handles.
void SketchEditor::constrainSnap(const Snap& s, const std::string& id, Json& add, int& tmp, Json& constraints)
{
    if (!s.point.empty()) {
        if (s.point != id)
            constraints.push_back({{"type", "coincident"}, {"refs", Json::array({id, s.point})}, {"infer", true}});
        return;
    }
    if (s.support.is_object()) {
        std::string ref = supportReference(m_data, s.support);
        if (ref.empty())
            ref = supportReference(add, s.support);
        if (ref.empty()) {
            Json pj = s.support;
            ref = "__support_" + std::to_string(m_data.value("nextId", 1)) + "_" + std::to_string(++tmp);
            pj["id"] = ref;
            add["projections"].push_back(std::move(pj));
        }
        constraints.push_back({{"type", s.label == QStringLiteral("Mid") ? "midpoint" : "coincident"},
                               {"refs", Json::array({id, ref + ".0" + s.supportSuffix})}, {"infer", true}});
    }
    if (!s.curve.empty())   // "On", "Ext" (on the line past its end), a crossing's first
        constraints.push_back({{"type", "coincident"}, {"refs", Json::array({id, s.curve})}, {"infer", true}});
    if (!s.quadrantCenter.empty())
        constraints.push_back({{"type", s.quadrantVertical ? "vertical" : "horizontal"},
                               {"refs", Json::array({id, s.quadrantCenter})}, {"infer", true}});
    if (!s.mid.empty())     // "Mid"
        constraints.push_back({{"type", "midpoint"}, {"refs", Json::array({id, s.mid})}, {"infer", true}});
    if (!s.curve2.empty())  // "X": on both
        constraints.push_back({{"type", "coincident"}, {"refs", Json::array({id, s.curve2})}, {"infer", true}});
}

namespace {
// Without any constraints at all: the last resort, so a curve drawn is never lost.
Json withoutInferred(Json add)
{
    add.erase("constraints");
    return add;
}
Json inferred(Json c)
{
    c["infer"] = true;
    return c;
}
} // namespace

void SketchEditor::commitLine(const Snap& a, const Snap& b, const Json& dims)
{
    Json add = {{"points", Json::object()}, {"curves", Json::array()}};
    Json cons = Json::array();
    int tmp = 0;
    const std::string pa = pointRef(a, add, tmp, cons), pb = pointRef(b, add, tmp, cons);
    add["curves"].push_back({{"id", "$c"}, {"type", "line"}, {"p0", pa}, {"p1", pb}});
    Json inferredCons = cons;
    // What the end snapped by: perpendicular / parallel / tangent, as shown; through a centre
    // ("Ctr": the centre on the line).
    if (b.infer == "center") {
        if (const sk::Sketch* sh = shown())
            if (const sk::Curve* rc = sh->curve(b.inferRef); rc && !rc->center.empty())
                inferredCons.push_back(inferred({{"type", "coincident"}, {"refs", Json::array({rc->center, "$c"})}}));
    } else if (!b.infer.empty() && !b.inferRef.empty()) {
        inferredCons.push_back(inferred({{"type", b.infer}, {"refs", Json::array({"$c", b.inferRef})}}));
    }
    // Horizontal / vertical: as drawn, or (onto an existing point, which the cursor can't nudge
    // straight) within a degree and a half of it. (Last: if the snap's says so already, it goes.)
    const double ang = std::atan2(b.v - a.v, b.u - a.u), near = 1.5 * kPi / 180;
    const bool ontoPoint = !b.point.empty() || !a.point.empty();
    const double offH = std::abs(std::remainder(ang, kPi)), offV = std::abs(std::remainder(ang - kPi / 2, kPi));
    const bool angled = std::any_of(dims.begin(), dims.end(), [](const Json& d) { return d.value("type", "") == "angle"; });
    if (!angled && b.infer.empty() && (std::abs(a.v - b.v) < 1e-9 || (ontoPoint && offH < near)))
        inferredCons.push_back(inferred({{"type", "horizontal"}, {"refs", Json::array({"$c"})}}));
    else if (!angled && b.infer.empty() && (std::abs(a.u - b.u) < 1e-9 || (ontoPoint && offV < near)))
        inferredCons.push_back(inferred({{"type", "vertical"}, {"refs", Json::array({"$c"})}}));
    Json r;
    Json full = add;
    full["constraints"] = inferredCons;
    if (!dims.empty()) {
        full["dimensions"] = dims;
        for (auto& d : full["dimensions"])
            if (d.value("type", "") == "angle")
                d["vertex"] = pa;
    }
    bool ok = apply({{"add", full}}, tr("Line"), &r);
    if (!ok && angled)
        return;   // never silently discard an explicit direction
    if (!ok) {
        Json some = add;
        some["constraints"] = cons;
        ok = apply({{"add", some}}, tr("Line"), &r) || apply({{"add", withoutInferred(add)}}, tr("Line"), &r);
    }
    if (!ok)
        return;
    // The line tool chains: the next line starts where this one ended; closing the loop (back
    // on the chain's first point) ends it, as Fusion's.
    const std::string start = r["ids"].value(pa, pa);
    const std::string end = r["ids"].value(pb, pb);
    if (m_chainStart.empty())
        m_chainStart = start;
    if (!b.point.empty() && b.point == m_chainStart) {
        m_clicks.clear();
        m_chainStart.clear();
        m_chainCurve.clear();
        m_chainIgnore.clear();
        return;
    }
    m_clicks = {Snap{b.u, b.v, end, {}}};
    m_chainIgnore = {end};
    m_chainCurve = r["ids"].value("$c", std::string());
}

// A line from its midpoint: the end clicked and its mirror through the midpoint, the midpoint a
// point of its own (or the one snapped to) held at the line's middle.
void SketchEditor::commitMidpointLine(const Snap& mid, const Snap& end, const Json& dims)
{
    if (std::hypot(end.u - mid.u, end.v - mid.v) < 1e-9)
        return;
    Json add = {{"points", Json::object()}, {"curves", Json::array()}};
    Json cons = Json::array();
    int tmp = 0;
    const std::string pm = centerRef(mid, add, tmp, cons);
    const std::string pa = pointRef(Snap{2 * mid.u - end.u, 2 * mid.v - end.v, {}, {}}, add, tmp, cons);
    const std::string pb = pointRef(end, add, tmp, cons);
    add["curves"].push_back({{"id", "$c"}, {"type", "line"}, {"p0", pa}, {"p1", pb}});
    Json tie = cons;
    tie.push_back({{"type", "midpoint"}, {"refs", Json::array({pm, "$c"})}});
    Json withHV = tie;
    const bool angled = std::any_of(dims.begin(), dims.end(), [](const Json& d) { return d.value("type", "") == "angle"; });
    if (!angled && std::abs(mid.v - end.v) < 1e-9)
        withHV.push_back(inferred({{"type", "horizontal"}, {"refs", Json::array({"$c"})}}));
    else if (!angled && std::abs(mid.u - end.u) < 1e-9)
        withHV.push_back(inferred({{"type", "vertical"}, {"refs", Json::array({"$c"})}}));
    auto attempt = [&](const Json& constraints, bool withDims) {
        Json full = add;
        full["constraints"] = constraints;
        if (withDims && !dims.empty()) {
            full["dimensions"] = dims;
            for (auto& d : full["dimensions"])
                if (d.value("type", "") == "angle")
                    d["vertex"] = pm;
        }
        return apply({{"add", full}}, tr("Midpoint line"));
    };
    if (!dims.empty() && (attempt(withHV, true) || angled))
        return;
    if (attempt(withHV, false) || attempt(tie, false))
        return;
    Json bare = withoutInferred(add);
    Json mp = Json::array({{{"type", "midpoint"}, {"refs", Json::array({pm, "$c"})}}});
    bare["constraints"] = mp;
    if (!apply({{"add", bare}}, tr("Midpoint line")))
        apply({{"add", withoutInferred(add)}}, tr("Midpoint line"));
}

void SketchEditor::commitRectangle(const Snap& a, const Snap& b, bool centered, const Json& dims)
{
    Json add = {{"points", Json::object()}, {"curves", Json::array()}};
    Json cons = Json::array();
    int tmp = 0;
    double x0 = a.u, y0 = a.v, x1 = b.u, y1 = b.v;
    std::string corner[4];
    std::string center;
    if (centered) {
        center = centerRef(a, add, tmp, cons);
        x0 = 2 * a.u - b.u;
        y0 = 2 * a.v - b.v;
        corner[0] = pointRef(Snap{x0, y0, {}, {}}, add, tmp, cons);
        corner[2] = pointRef(b, add, tmp, cons);
    } else {
        corner[0] = pointRef(a, add, tmp, cons);
        corner[2] = pointRef(b, add, tmp, cons);
    }
    corner[1] = pointRef(Snap{x1, y0, {}, {}}, add, tmp, cons);
    corner[3] = pointRef(Snap{x0, y1, {}, {}}, add, tmp, cons);
    if (std::abs(x1 - x0) < 1e-9 || std::abs(y1 - y0) < 1e-9)
        return;
    // Its sides level and plumb, its centre on the diagonal: sent as inferred too, so a rectangle
    // drawn onto points that already hold some of that keeps only what's new.
    Json shape = cons;
    for (int i = 0; i < 4; ++i) {
        const std::string c = "$c" + std::to_string(i);
        add["curves"].push_back({{"id", c}, {"type", "line"}, {"p0", corner[i]}, {"p1", corner[(i + 1) % 4]}});
        shape.push_back(inferred({{"type", i % 2 ? "vertical" : "horizontal"}, {"refs", Json::array({c})}}));
    }
    if (centered) {
        add["curves"].push_back({{"id", "$d"}, {"type", "line"}, {"p0", corner[0]}, {"p1", corner[2]}, {"construction", true}});
        shape.push_back(inferred({{"type", "midpoint"}, {"refs", Json::array({center, "$d"})}}));
    }
    Json full = add;
    full["constraints"] = shape;
    if (!dims.empty()) {
        Json withDims = full;
        withDims["dimensions"] = dims;
        if (apply({{"add", withDims}}, centered ? tr("Center rectangle") : tr("Rectangle")))
            return;
    }
    if (!apply({{"add", full}}, centered ? tr("Center rectangle") : tr("Rectangle")))
        apply({{"add", withoutInferred(add)}}, tr("Rectangle"));
}

void SketchEditor::commitCircle(const Snap& c, const Snap& rim, const Json& dims)
{
    const double r = std::hypot(rim.u - c.u, rim.v - c.v);
    if (r < 1e-9)
        return;
    Json add = {{"points", Json::object()}, {"curves", Json::array()}};
    Json cons = Json::array();
    int tmp = 0;
    const std::string pc = centerRef(c, add, tmp, cons);
    add["curves"].push_back({{"id", "$c"}, {"type", "circle"}, {"center", pc}, {"radius", r}});
    // The rim snapped to something: through a point, or tangent to a curve it's on (a line, circle
    // or arc; the click on it said where).
    if (!rim.mid.empty() || !rim.curve2.empty() || !rim.quadrantCenter.empty() || rim.support.is_object()) {
        const std::string on = pointRef(rim, add, tmp, cons);
        cons.push_back(inferred({{"type", "coincident"}, {"refs", Json::array({on, "$c"})}}));
    } else if (!rim.point.empty()) {
        cons.push_back(inferred({{"type", "coincident"}, {"refs", Json::array({rim.point, "$c"})}}));
    } else if (!rim.curve.empty() && rim.curve2.empty() && rim.mid.empty()) {
        const sk::Sketch* sh = shown();
        if (const sk::Curve* on = sh ? sh->curve(rim.curve) : nullptr;
            on && (on->type == sk::CurveType::Line || on->type == sk::CurveType::Circle || on->type == sk::CurveType::Arc))
            cons.push_back(inferred({{"type", "tangent"}, {"refs", Json::array({"$c", rim.curve})}}));
    }
    Json full = add;
    full["constraints"] = cons;
    if (!dims.empty()) {
        Json withDims = full;
        withDims["dimensions"] = dims;
        if (apply({{"add", withDims}}, tr("Circle")))
            return;
    }
    if (!apply({{"add", full}}, tr("Circle")))
        apply({{"add", withoutInferred(add)}}, tr("Circle"));
}

void SketchEditor::commitArc3(const Snap& a, const Snap& b, const Snap& m)
{
    const double ax = a.u, ay = a.v, mx = m.u, my = m.v, bx = b.u, by = b.v;
    const double dd = 2 * (ax * (my - by) + mx * (by - ay) + bx * (ay - my));
    if (std::abs(dd) < 1e-12)
        return;
    const double a2 = ax * ax + ay * ay, m2 = mx * mx + my * my, b2 = bx * bx + by * by;
    const double cx = (a2 * (my - by) + m2 * (by - ay) + b2 * (ay - my)) / dd;
    const double cy = (a2 * (bx - mx) + m2 * (ax - bx) + b2 * (mx - ax)) / dd;
    const bool ccw = (mx - ax) * (by - ay) - (my - ay) * (bx - ax) > 0;
    Json add = {{"points", Json::object()}, {"curves", Json::array()}};
    Json cons = Json::array();
    int tmp = 0;
    const std::string pa = pointRef(a, add, tmp, cons), pb = pointRef(b, add, tmp, cons);
    const std::string pc = pointRef(Snap{cx, cy, {}, {}}, add, tmp, cons);
    add["curves"].push_back({{"id", "$c"}, {"type", "arc"}, {"center", pc}, {"start", ccw ? pa : pb}, {"end", ccw ? pb : pa}});
    Json full = add;
    full["constraints"] = cons;
    if (!apply({{"add", full}}, tr("Arc")))
        apply({{"add", withoutInferred(add)}}, tr("Arc"));
}

void SketchEditor::commitPoint(const Snap& p)
{
    // A projected endpoint is a reference. The Point tool still needs to
    // create the user's point and constrain it to that fixed location.
    if (!p.point.empty() && !p.point.starts_with("__support_"))
        return;
    Json add = {{"points", Json::object()}};
    Json cons = Json::array();
    int tmp = 0;
    centerRef(p, add, tmp, cons);
    add["constraints"] = cons;
    apply({{"add", add}}, tr("Point"));
}

void SketchEditor::finishClick(QPointF logical)
{
    std::set<std::string> ignore(m_chainIgnore.begin(), m_chainIgnore.end());
    Snap s = m_hoverSnap.value_or(snapAt(logical, ignore));
    // The point just placed clicked again (a double click, a shaky one): ignored, so nothing
    // degenerate is made and the tool waits as it was (SolidCraft's). The line tool and splines
    // have their own rules for it.
    if (!anyTyped() && repeatsLast(s, logical) && m_tool != Tool::Line && m_tool != Tool::Spline &&
        m_tool != Tool::FitSpline && m_tool != Tool::Move && m_tool != Tool::Copy && placesPoints())
        return;
    // A typed value that won't do stays in its box, framed red, the reason said (nothing is made).
    if (typing() && anyTyped()) {
        bool bad = false;
        for (int f = 0; f < 2; ++f) {
            m_typedError[f] = typedProblem(f);
            if (!m_typedError[f].isEmpty()) {
                if (!bad) {
                    emit status(m_typedError[f]);
                    m_typedField = f;
                }
                bad = true;
            }
        }
        if (bad) {
            rebuildOverlay();
            return;
        }
    }
    Json typedDims = Json::array();
    struct Step {   // the shape, its dimensions and the parameters they name: one undo step
        cc::doc::Document* doc = nullptr;
        ~Step()
        {
            if (doc)
                doc->commitTransaction();
        }
    } step;
    if (typing() && anyTyped()) {
        m_doc->beginTransaction(m_tool == Tool::Line || m_tool == Tool::MidpointLine ? "Line"
                                : m_tool == Tool::Circle                              ? "Circle"
                                                                                      : "Rectangle");
        step.doc = m_doc.get();
        s = typedEnd(s);
        typedDims = typedDimensions();
    }
    const QString typed0 = m_typed[0], typed1 = m_typed[1];
    clearTyped();
    // A click before the last: what was typed for it waits for the shape to be made.
    auto stash = [&] {
        for (const Json& d : typedDims)
            m_phaseDims.push_back(d);
    };
    auto withPhase = [&](Json dims) {
        for (const Json& d : m_phaseDims)
            dims.push_back(d);
        m_phaseDims = Json::array();
        return dims;
    };
    switch (m_tool) {
    case Tool::Point:
        commitPoint(s);
        return;
    case Tool::Slot:
    case Tool::SlotOverall:
    case Tool::SlotCenter:
    case Tool::SlotArc3:
    case Tool::SlotArcCenter: {
        const size_t need = m_tool == Tool::SlotArc3 || m_tool == Tool::SlotArcCenter ? 4 : 3;
        if (m_clicks.size() + 1 < need) {
            stash();
            m_clicks.push_back(s);
            if (m_tool == Tool::SlotArcCenter && m_clicks.size() == 2) {
                m_arcSweep = 0;
                m_arcLastAng = std::atan2(s.v - m_clicks[0].v, s.u - m_clicks[0].u);
            }
            return;
        }
        auto clicks = std::exchange(m_clicks, {});
        commitSlot(clicks, s, withPhase(typedDims));
        return;
    }
    case Tool::Polygon:
    case Tool::CircumPolygon:
    case Tool::EdgePolygon: {
        // The sides as typed (Tab), else the last; placed at once (Fusion), no question asked.
        if (!typed1.isEmpty()) {
            const int n = int(std::lround(evaluate(typed1, m_polygonSides, cc::doc::UnitKind::Unitless)));
            if (n >= 3 && n <= 200)
                m_polygonSides = n;
            else
                emit status(tr("A polygon has 3 to 200 sides"));
        }
        const size_t need = m_tool == Tool::EdgePolygon ? 3 : 2;
        if (m_clicks.size() + 1 < need) {
            stash();
            m_clicks.push_back(s);
            return;
        }
        const Json dims = withPhase(typedDims);
        Json tool = {{"type", "polygon"}, {"sides", m_polygonSides}, {"inscribed", m_tool != Tool::CircumPolygon}};
        if (m_tool == Tool::EdgePolygon) {
            // The edge's two ends, the polygon on the side clicked.
            const Snap a = m_clicks[0], b = m_clicks[1];
            const double lx = b.u - a.u, ly = b.v - a.v, l = std::hypot(lx, ly);
            if (l < 1e-9) {
                m_clicks.clear();
                return;
            }
            const double side = (lx * (s.v - a.v) - ly * (s.u - a.u)) >= 0 ? 1 : -1;
            const double h = l / 2 / std::tan(kPi / m_polygonSides);
            tool["center"] = Json::array({(a.u + b.u) / 2 - ly / l * h * side, (a.v + b.v) / 2 + lx / l * h * side});
            tool["vertex"] = Json::array({a.u, a.v});
        } else {
            const Snap c = m_clicks[0];
            tool["center"] = c.point.empty() ? Json::array({c.u, c.v}) : Json(c.point);
            tool["vertex"] = Json::array({s.u, s.v});
        }
        for (const char* k : {"radius", "edge"})
            for (const Json& d : dims)
                if (d.value("key", "") == k)
                    tool[k] = d["value"];
        m_clicks.clear();
        make(tool, tr("Polygon"));
        return;
    }
    case Tool::Ellipse:
        if (m_clicks.size() < 2) {
            stash();
            m_clicks.push_back(s);
        } else {
            // Centre, the end of the major axis, then a point the minor radius away from that axis.
            const Snap c = m_clicks[0], a = m_clicks[1];
            const double l = std::max(std::hypot(a.u - c.u, a.v - c.v), 1e-12);
            const double minor = std::abs(((a.u - c.u) * (s.v - c.v) - (a.v - c.v) * (s.u - c.u)) / l);
            m_clicks.clear();
            if (minor < 1e-9)
                return;
            Json add = {{"points", Json::object()}, {"curves", Json::array()}};
            Json cons = Json::array();
            int tmp = 0;
            const std::string pc = centerRef(c, add, tmp, cons), pa = pointRef(a, add, tmp, cons);
            add["curves"].push_back({{"id", "$c"}, {"type", "ellipse"}, {"center", pc}, {"major", pa}, {"minor", minor}});
            add["constraints"] = cons;
            Json withDims = add;
            const Json dims = withPhase(typedDims);
            if (!dims.empty())
                withDims["dimensions"] = dims;
            if (!apply({{"add", withDims}}, tr("Ellipse")) && !apply({{"add", add}}, tr("Ellipse")))
                apply({{"add", withoutInferred(add)}}, tr("Ellipse"));
        }
        return;
    case Tool::Spline:
    case Tool::FitSpline:
        // Click the points; Enter, a double-click or a click on the last point again finishes;
        // back on the first (a fit spline, three or more points) closes it, smooth all round.
        if (m_tool == Tool::FitSpline && m_clicks.size() >= 3 &&
            ((!s.point.empty() && s.point == m_clicks.front().point) ||
             std::hypot(s.u - m_clicks.front().u, s.v - m_clicks.front().v) < 1e-9 + 6 * pixelSize(logical))) {
            finishSpline(true);
            return;
        }
        if (!m_clicks.empty() && ((!s.point.empty() && s.point == m_clicks.back().point) ||
                                  std::hypot(s.u - m_clicks.back().u, s.v - m_clicks.back().v) < 1e-9 + 3 * pixelSize(logical))) {
            finishSpline();   // the last point again (or the double-click's second click)
            return;
        }
        m_clicks.push_back(s);
        m_chainIgnore.clear();
        return;
    case Tool::Conic:
        if (m_clicks.size() < 2) {
            m_clicks.push_back(s);
        } else {
            Json add = {{"points", Json::object()}, {"curves", Json::array()}};
            Json cons = Json::array();
            int tmp = 0;
            const std::string pa = pointRef(m_clicks[0], add, tmp, cons), pb = pointRef(m_clicks[1], add, tmp, cons),
                              pm = pointRef(s, add, tmp, cons);
            double rho = 0.5;
            if (!typed0.isEmpty())
                rho = std::clamp(evaluate(valueExpr(typed0), 0.5, cc::doc::UnitKind::Unitless), 0.01, 0.99);
            add["curves"].push_back({{"id", "$c"}, {"type", "conic"}, {"start", pa}, {"end", pb}, {"apex", pm}, {"rho", rho}});
            add["constraints"] = cons;
            m_clicks.clear();
            Json withDims = add;
            if (!typedDims.empty())
                withDims["dimensions"] = typedDims;
            if (!apply({{"add", withDims}}, tr("Conic")) && !apply({{"add", add}}, tr("Conic")))
                apply({{"add", withoutInferred(add)}}, tr("Conic"));
        }
        return;
    case Tool::Rect3:
    case Tool::Circle3:
    case Tool::Circle2:
    case Tool::ArcCenter: {
        const size_t need = m_tool == Tool::Circle2 ? 2 : 3;
        if (m_clicks.size() + 1 < need) {
            stash();
            m_clicks.push_back(s);
            if (m_tool == Tool::ArcCenter && m_clicks.size() == 2) {   // the sweep starts at the start
                m_arcSweep = 0;
                m_arcLastAng = std::atan2(s.v - m_clicks[0].v, s.u - m_clicks[0].u);
            }
            return;
        }
        auto spec = [](const Snap& sn) { return sn.point.empty() ? Json::array({sn.u, sn.v}) : Json(sn.point); };
        std::vector<Snap> c = m_clicks;
        c.push_back(s);
        m_clicks.clear();
        const Json dims = withPhase(typedDims);
        auto keyed = [&](Json tool, std::initializer_list<const char*> keys) {
            for (const char* k : keys)
                for (const Json& d : dims)
                    if (d.value("key", "") == k)
                        tool[k] = d["value"];
            return tool;
        };
        if (m_tool == Tool::Rect3) {
            make(keyed({{"type", "rect3"}, {"p0", spec(c[0])}, {"p1", spec(c[1])}, {"p2", Json::array({c[2].u, c[2].v})}},
                       {"width", "height"}),
                 tr("Rectangle"));
        } else if (m_tool == Tool::Circle2) {
            make(keyed({{"type", "circle_2pt"}, {"p0", spec(c[0])}, {"p1", spec(c[1])}}, {"diameter"}), tr("Circle"));
        } else if (m_tool == Tool::Circle3) {
            make({{"type", "circle_3pt"}, {"p0", spec(c[0])}, {"p1", spec(c[1])}, {"p2", spec(c[2])}}, tr("Circle"));
        } else {
            // Centre, start, then the end: round the way the cursor went (past a half turn too, as
            // Fusion's), at the start's radius; or the typed angle that way.
            const double r = std::hypot(c[1].u - c[0].u, c[1].v - c[0].v);
            const double a0 = std::atan2(c[1].v - c[0].v, c[1].u - c[0].u);
            if (r < 1e-9)
                return;
            double sweep = std::remainder(std::atan2(c[2].v - c[0].v, c[2].u - c[0].u) - a0, 2 * kPi);
            if (std::abs(m_arcSweep) > 1e-6 && std::abs(std::remainder(m_arcSweep - sweep, 2 * kPi)) < 1e-3)
                sweep = m_arcSweep;   // the same end, the way round it was swept
            if (!typed0.isEmpty()) {
                const double th = std::abs(evaluate(withUnit(valueExpr(typed0), "deg"), 0, cc::doc::UnitKind::Angle));
                sweep = (m_arcSweep < 0 ? -1 : 1) * std::min(th, 2 * kPi - 1e-6);
            }
            if (std::abs(sweep) < 1e-9)
                return;
            Snap end = c[2];
            if (end.point.empty() || !typed0.isEmpty()) {
                end.u = c[0].u + r * std::cos(a0 + sweep);
                end.v = c[0].v + r * std::sin(a0 + sweep);
                end.curve.clear();
                end.point.clear();
            }
            const bool ccw = sweep > 0;
            Json add = {{"points", Json::object()}, {"curves", Json::array()}};
            Json cons = Json::array();
            int tmp = 0;
            const std::string pc = centerRef(c[0], add, tmp, cons), ps = pointRef(c[1], add, tmp, cons),
                              pe = pointRef(end, add, tmp, cons);
            add["curves"].push_back({{"id", "$c"}, {"type", "arc"}, {"center", pc}, {"start", ccw ? ps : pe},
                                     {"end", ccw ? pe : ps}});
            add["constraints"] = cons;
            Json withDims = add;
            Json arcDims = Json::array();
            for (const Json& d : dims)
                if (d.contains("refs"))
                    arcDims.push_back(d);
            if (!arcDims.empty())
                withDims["dimensions"] = arcDims;
            if (!apply({{"add", withDims}}, tr("Arc")) && !apply({{"add", add}}, tr("Arc")))
                apply({{"add", withoutInferred(add)}}, tr("Arc"));
        }
        return;
    }
    case Tool::Move:
    case Tool::Copy:
        if (m_clicks.empty()) {
            m_clicks.push_back(s);
        } else {
            // From the base point to here.
            const double dx = s.u - m_clicks[0].u, dy = s.v - m_clicks[0].v;
            const bool copy = m_tool == Tool::Copy;
            m_clicks.clear();
            Json items = Json::array();
            for (const std::string& id : selectedItems())
                items.push_back(id);
            make({{"type", "transform"}, {"items", items}, {"move", Json::array({dx, dy})}, {"copy", copy}},
                 copy ? tr("Copy") : tr("Move"));
            setTool(Tool::Select);
        }
        return;
    case Tool::Rotate:
    case Tool::Scale: {
        // The centre (or base point), then the angle / factor typed in place.
        const Json centre = s.point.empty() ? Json::array({s.u, s.v}) : Json(s.point);
        Json items = Json::array();
        for (const std::string& id : selectedItems())
            items.push_back(id);
        const bool rotate = m_tool == Tool::Rotate;
        askValue(rotate ? "90 deg" : "2", logical, [this, centre, items, rotate](const QString& text) {
            Json tool = {{"type", "transform"}, {"items", items}, {"center", centre}};
            if (rotate) {
                tool["rotate"] = evaluate(text, 0, cc::doc::UnitKind::Angle);
            } else {
                const double k = evaluate(text, 0, cc::doc::UnitKind::Unitless);
                if (!(k > 0)) {
                    emit status(tr("Scale by a factor above 0"));
                    return;
                }
                tool["scale"] = k;
            }
            make(tool, rotate ? tr("Rotate") : tr("Scale"));
            setTool(Tool::Select);
        });
        return;
    }
    case Tool::Text: {
        // Its point, then the text and the height typed in place.
        Json add = {{"points", Json::object()}};
        Json cons = Json::array();
        int tmp = 0;
        const std::string at = pointRef(s, add, tmp, cons);
        askValue(tr("Text"), logical, [this, add, cons, at, logical](const QString& text) {
            QTimer::singleShot(0, this, [this, add, cons, at, logical, text] {
                askValue("5 mm", logical, [this, add, cons, at, text](const QString& height) mutable {
                    add["texts"] = Json::array({{{"id", "$t"}, {"text", text.toStdString()}, {"at", at},
                                                 {"height", height.toStdString()}, {"font", "Arial"}}});
                    if (!cons.empty())
                        add["constraints"] = cons;
                    if (!add["points"].empty() || add.contains("texts"))
                        apply({{"add", add}}, tr("Text"));
                });
            });
        });
        return;
    }
    case Tool::TangentArc:
        if (!m_tangentFrom.empty()) {
            const Json to = s.point.empty() ? Json::array({s.u, s.v}) : Json(s.point);
            make({{"type", "tangent_arc"}, {"from", m_tangentFrom}, {"at", m_tangentAt}, {"to", to}}, tr("Tangent arc"));
            m_tangentFrom.clear();
            m_tangentAt.clear();
            m_clicks.clear();
        }
        return;
    case Tool::Line:
        if (m_clicks.empty()) {
            m_chainStart.clear();   // a new chain
            m_clicks.push_back(s);
            m_chainIgnore = s.point.empty() ? std::vector<std::string>{} : std::vector<std::string>{s.point};
        } else {
            // A click on the point just placed (a double click, a shaky one): no line of no
            // length (it would leave the sketch with a collapsed curve).
            const Snap& a = m_clicks[0];
            const bool same = (!a.point.empty() && a.point == s.point) ||
                              std::hypot(a.u - s.u, a.v - s.v) < 2 * pixelSize(logical);
            if (same && typedDims.empty())
                return;
            commitLine(m_clicks[0], s, typedDims);
        }
        return;
    case Tool::MidpointLine:
        if (m_clicks.empty()) {
            m_clicks.push_back(s);   // the midpoint
        } else {
            commitMidpointLine(m_clicks[0], s, typedDims);
            m_clicks.clear();
        }
        return;
    case Tool::Rectangle:
    case Tool::CenterRectangle:
        if (m_clicks.empty()) {
            m_clicks.push_back(s);
        } else {
            commitRectangle(m_clicks[0], s, m_tool == Tool::CenterRectangle, typedDims);
            m_clicks.clear();
        }
        return;
    case Tool::Circle:
        if (m_clicks.empty()) {
            m_clicks.push_back(s);
        } else {
            commitCircle(m_clicks[0], s, typedDims);
            m_clicks.clear();
        }
        return;
    case Tool::Arc3:
        if (m_clicks.size() < 2) {
            m_clicks.push_back(s);
        } else {
            commitArc3(m_clicks[0], m_clicks[1], s);
            m_clicks.clear();
        }
        return;
    default: return;
    }
}

bool SketchEditor::make(Json tool, const QString& label, Json* made)
{
    // Tangent arcs are generated by the sketch maker, outside apply's add.curves path.
    if (m_constructionMode && tool.value("type", "") == "tangent_arc")
        tool["construction"] = true;
    Json r;
    if (!apply({{"make", Json::array({std::move(tool)})}}, label, &r))
        return false;
    if (made && r.contains("made") && !r["made"].empty())
        *made = r["made"][0];
    return true;
}

double SketchEditor::evaluate(const QString& expr, double fallback, cc::doc::UnitKind unit) const
{
    try {
        const auto def = m_doc->definition();
        return cc::doc::evaluateExpression(expr.toStdString(), unit, def->params, def->params.evaluate());
    } catch (const std::exception&) {
        return fallback;
    }
}

void SketchEditor::finishSpline()
{
    finishSpline(false);
}

void SketchEditor::finishSpline(bool closed)
{
    if (m_clicks.size() < 2) {
        m_clicks.clear();
        return;
    }
    Json add = {{"points", Json::object()}, {"curves", Json::array()}};
    Json cons = Json::array();
    int tmp = 0;
    Json pts = Json::array();
    const Snap* prev = nullptr;
    for (const Snap& sn : m_clicks) {
        if (prev && ((!sn.point.empty() && sn.point == prev->point) || std::hypot(sn.u - prev->u, sn.v - prev->v) < 1e-9))
            continue;   // a repeated point would make the spline singular
        pts.push_back(pointRef(sn, add, tmp, cons));
        prev = &sn;
    }
    if (pts.size() < 2) {
        m_clicks.clear();
        return;
    }
    if (closed && pts.size() >= 3)
        pts.push_back(pts[0]);   // it ends where it starts
    add["curves"].push_back({{"id", "$c"}, {"type", m_tool == Tool::Spline ? "spline" : "fit_spline"}, {"points", pts}});
    add["constraints"] = cons;
    m_clicks.clear();
    if (!apply({{"add", add}}, tr("Spline")))
        apply({{"add", withoutInferred(add)}}, tr("Spline"));
    rebuildOverlay();
}

bool SketchEditor::drawing() const
{
    if (m_paste)
        return true;
    switch (m_tool) {
    case Tool::Ellipse:
    case Tool::Spline:
    case Tool::FitSpline:
    case Tool::Conic:
    case Tool::Move:
    case Tool::Copy:
    case Tool::Rotate:
    case Tool::Scale:
    case Tool::Text:
    case Tool::Rect3:
    case Tool::Circle2:
    case Tool::Circle3:
    case Tool::ArcCenter:
        return true;
    case Tool::Line:
    case Tool::MidpointLine:
    case Tool::Rectangle:
    case Tool::CenterRectangle:
    case Tool::Circle:
    case Tool::Arc3:
    case Tool::Point:
    case Tool::Slot:
    case Tool::Polygon:
    case Tool::CircumPolygon:
    case Tool::EdgePolygon:
    case Tool::SlotOverall:
    case Tool::SlotCenter:
    case Tool::SlotArc3:
    case Tool::SlotArcCenter:
        return true;
    case Tool::TangentArc:
        return !m_tangentFrom.empty();
    default:
        return false;
    }
}

// ---- Mirror and patterns: Fusion's dialog ------------------------------------------------------

void SketchEditor::openCommand(Tool tool)
{
    closeCommand();
    const sk::Sketch* s = shown();
    // What was selected first is what it works on (Fusion's way round too).
    for (const std::string& id : m_selection)
        if (s && s->curve(id) && !s->isBuiltin(id))
            m_cmdItems.push_back(id);
    if (isMoveTool(tool)) {   // points and texts move too
        m_cmdItems.clear();
        for (const std::string& id : selectedItems())
            m_cmdItems.push_back(id);
    }
    if (tool == Tool::Chamfer) {   // the corners selected (points where two lines meet)
        std::vector<std::string> corners;
        if (s)
            for (const std::string& id : m_selection)
                if (std::array<double, 2> a, b; s->point(id) && cornerDirs(*s, id, a, b))
                    corners.push_back(id);
        m_cmdItems = corners;
    }
    m_selection.clear();
    const QString title = tool == Tool::Project          ? tr("Project")
                          : tool == Tool::Intersect        ? tr("Intersect")
                          : tool == Tool::Chamfer          ? tr("Chamfer")
                          : tool == Tool::Text             ? tr("Text")
                          : tool == Tool::Mirror           ? tr("Mirror")
                          : tool == Tool::CircularPattern ? tr("Circular Pattern")
                          : tool == Tool::Offset          ? tr("Offset")
                          : tool == Tool::Scale           ? tr("Sketch Scale")
                          : isMoveTool(tool)              ? tr("Move/Copy")
                                                          : tr("Rectangular Pattern");
    m_panel = new CommandPanel(m_viewport, title);
    if (tool == Tool::Intersect) {
        // Intersect, as Project (projection.md 4.10): bodies or faces picked (a compact chip), what they'd give drawn before
        // OK, made together on OK.
        m_fItems = m_panel->addSelection(tr("Geometry"), true);
        m_panel->addList()->setObjectName("command:intersect_rows");
        m_projPicks.clear();
        m_projSel.clear();
        m_cmdItems.clear();
        m_cmdProjFilter = m_panel->addChoice(tr("Selection Filter"), {tr("Bodies"), tr("Faces")});
        m_cmdProjFilter->setToolTip(tr("Bodies: where a whole body cuts the sketch's plane. Faces: only where the faces picked cut it"));
        connect(m_panel, &CommandPanel::cleared, this, [this](int field) {
            if (field != m_fItems)
                return;
            m_projPicks.clear();
            m_projSel.clear();
            showProjectPicks();
            updateCommandPanel();
        });
    } else {
        m_fItems = m_panel->addSelection(tool == Tool::Offset ? tr("Sketch Curves") : tool == Tool::Project ? tr("Geometry")
                                                                                                         : tr("Objects"));
    }
    if (tool == Tool::Project) {
        m_projPicks.clear();
        m_projSel.clear();
        m_cmdItems.clear();
        m_cmdProjFilter = m_panel->addChoice(tr("Selection Filter"), {tr("Specified Entities"), tr("Edges"), tr("Faces"), tr("Bodies"),
                                                                       tr("Outline"), tr("Points"), tr("Sketches")});
        m_cmdProjFilter->setToolTip(tr("Specified Entities: edges, faces and corners. Edges, Faces: only those. Bodies: a whole "
                                       "body's edges and its curved faces' silhouettes. Outline: only the body's outline. Points: "
                                       "just points, the corner nearest each click. Sketches: a whole sketch. Specified Entities "
                                       "also takes visible curves and points of other sketches"));
    }
    if (tool == Tool::Project || tool == Tool::Intersect) {
        // SolidCraft's options (projection.md 4.10), per projection.
        m_cmdProjLink = m_panel->addCheck(tr("Projection Link"), true);
        m_cmdProjLink->setObjectName("command:projection_link");
        m_cmdProjLink->setToolTip(tr("On: the curves follow the source when it changes. Off: taken once, as plain fixed curves"));
        m_cmdProjConstruction = m_panel->addCheck(tr("Construction"), false);
        m_cmdProjConstruction->setObjectName("command:construction");
        m_cmdProjConstruction->setToolTip(tr("The curves made as construction (no profiles from them)"));
    }
    m_cmdPivot = m_cmdOrigin = m_cmdTarget = nullptr;
    if (tool == Tool::Chamfer) {
        m_panel->setSelection(m_fItems, tr("Select"), false);
        m_cmdChamferType = m_panel->addChoice(tr("Chamfer Type"), {tr("Equal distance"), tr("Distance and distance"),
                                                                    tr("Distance and angle")});
        m_cmdD1 = m_panel->addValue(tr("Distance"), "2 mm");
        m_cmdD2 = m_panel->addValue(tr("Distance 2"), "2 mm");
        m_cmdA = m_panel->addValue(tr("Angle"), "45 deg");
    } else if (tool == Tool::Text) {
        m_panel->setFieldVisible(m_fItems, false);
        m_fCenter = m_panel->addSelection(tr("Position"));
        m_cmdText = m_panel->addValue(tr("Text"), tr("Text"));
        m_cmdText->setFixedWidth(160);
        m_cmdHeight = m_panel->addValue(tr("Height"), "5 mm");
        QStringList fonts = QFontDatabase::families();
        m_cmdFont = m_panel->addChoice(tr("Font"), fonts);
        m_cmdFont->setFixedWidth(160);
        // Arial (as Fusion's), else the app's own font: not the first in the list (Agency FB, cmex10).
        for (const QString& want : {QStringLiteral("Arial"), QApplication::font().family(), QStringLiteral("DejaVu Sans")})
            if (const int at = m_cmdFont->findText(want); at >= 0) {
                m_cmdFont->setCurrentIndex(at);
                break;
            }
        m_cmdBold = m_panel->addCheck(tr("Bold"), false);
        m_cmdItalic = m_panel->addCheck(tr("Italic"), false);
        m_cmdA = m_panel->addValue(tr("Angle"), "0 deg");
    } else if (tool == Tool::Scale) {
        m_fCenter = m_panel->addSelection(tr("Point"));
        m_cmdFactor = m_panel->addValue(tr("Scale Factor"), "2");
    } else if (isMoveTool(tool)) {
        m_cmdMoveType = m_panel->addChoice(tr("Move Type"), {tr("Free Move"), tr("Translate"), tr("Rotate"), tr("Point to Point")});
        m_cmdMoveType->setToolTip(tr("Free Move: drag in the view, or type the values"));
        m_cmdD1 = m_panel->addValue(tr("X Distance"), "0 mm");
        m_cmdD2 = m_panel->addValue(tr("Y Distance"), "0 mm");
        m_fCenter = m_panel->addSelection(tr("Pivot Point"));
        m_cmdA = m_panel->addValue(tr("Angle"), "0 deg");
        m_fOrigin = m_panel->addSelection(tr("Origin Point"));
        m_fTarget = m_panel->addSelection(tr("Target Point"));
        m_cmdCopy = m_panel->addCheck(tr("Create Copy"), tool == Tool::Copy);
        if (tool == Tool::Rotate) {
            m_cmdMoveType->setCurrentIndex(2);
            m_cmdA->setText("90 deg");
        }
    } else if (tool == Tool::Offset) {
        m_cmdChain = m_panel->addCheck(tr("Chain Selection"), true);
        m_cmdChain->setToolTip(tr("A click takes the curves joined to it end to end too"));
        m_cmdTangent = m_panel->addCheck(tr("Tangent Chain"), false);
        m_cmdTangent->setToolTip(tr("Only the curves that carry on tangentially"));
        m_cmdD1 = m_panel->addValue(tr("Offset Position"), "2 mm");
        m_cmdFlip1 = m_panel->addCheck(tr("Flip"), false);
        m_cmdFlip1->setToolTip(tr("Offset to the other side"));
        // What was selected first: with its chains.
        if (m_cmdChain->isChecked()) {
            std::vector<std::string> all;
            for (const std::string& id : m_cmdItems)
                for (const std::string& c : chainOf(id, ChainMode::Connected))
                    if (std::find(all.begin(), all.end(), c) == all.end())
                        all.push_back(c);
            m_cmdItems = all;
        }
    } else if (tool == Tool::Mirror) {
        m_fLine = m_panel->addSelection(tr("Mirror Line"));
        m_cmdSecond = m_panel->addCheck(tr("Second mirror line"), false);
        m_fLine2 = m_panel->addSelection(tr("Second Line"));
        m_cmdTie = m_panel->addCheck(tr("Join to the originals"), true);
        m_cmdTie->setToolTip(tr("Symmetric constraints from the copies to the originals: they follow them"));
    } else if (tool == Tool::CircularPattern) {
        m_fCenter = m_panel->addSelection(tr("Center Point"));
        m_cmdDistType = m_panel->addChoice(tr("Type"), {tr("Full"), tr("Angle")});
        m_cmdDistType->setToolTip(tr("Full: round the whole turn. Angle: over the total angle"));
        m_cmdN1 = m_panel->addCount(tr("Quantity"), 6, 2, 500);
        m_cmdA = m_panel->addValue(tr("Total Angle"), "180 deg");
        m_cmdFlip1 = m_panel->addCheck(tr("Flip"), false);
        m_cmdFlip1->setToolTip(tr("The other way round"));
    } else if (tool == Tool::RectangularPattern) {
        m_fDir = m_panel->addSelection(tr("Direction"));
        m_cmdDistType = m_panel->addChoice(tr("Distance type"), {tr("Spacing"), tr("Extent")});
        m_cmdDistType->setToolTip(tr("Spacing: from one copy to the next. Extent: from the first to the last"));
        m_cmdN1 = m_panel->addCount(tr("Quantity along"), 3, 1, 500);
        m_cmdD1 = m_panel->addValue(tr("Distance along"), "10 mm");
        m_cmdFlip1 = m_panel->addCheck(tr("Flip along"), false);
        m_cmdN2 = m_panel->addCount(tr("Quantity across"), 1, 1, 500);
        m_cmdD2 = m_panel->addValue(tr("Distance across"), "10 mm");
        m_cmdFlip2 = m_panel->addCheck(tr("Flip across"), false);
    }
    m_panel->addButtons();
    // F: the (first) flip, while it's shown, wherever the focus is but in a field typed in (Offset's value, focused and
    // selected when it opens, isn't yet).
    if (m_cmdFlip1) {
        m_cmdFlip1->setToolTip(m_cmdFlip1->toolTip().isEmpty() ? tr("F flips it") : tr("%1 (F)").arg(m_cmdFlip1->toolTip()));
        QPointer<SketchEditor> self(this);
        m_panel->setFlipKey(
            [self](bool apply) {
                if (!self || !self->m_panel || !self->m_cmdFlip1 || !self->m_cmdFlip1->isVisibleTo(self->m_panel))
                    return false;
                if (apply) {
                    self->m_cmdFlip1->toggle();   // (the panel's change: the preview again)
                    const QString name = self->m_tool == Tool::RectangularPattern ? tr("Flip along") : tr("Flip");
                    emit self->status(self->m_cmdFlip1->isChecked() ? tr("%1: on (F turns it back)").arg(name)
                                                                    : tr("%1: off (F flips it)").arg(name));
                }
                return true;
            },
            [self](QWidget* w) {
                return self && self->m_tool == Tool::Offset && self->m_cmdD1 && w == self->m_cmdD1 && !self->m_cmdD1->isModified() &&
                       self->m_cmdD1->selectedText() == self->m_cmdD1->text();
            });
    }
    // Tab in the dialog too (not only in the view): its next selection, not the next button.
    for (QWidget* w : m_panel->findChildren<QWidget*>())
        if (w->focusPolicy() & Qt::TabFocus)
            w->installEventFilter(this);
    m_panel->installEventFilter(this);
    {
        // ... and wherever else the focus is in the window (the view's container, the browser): the panel's next field.
        QPointer<SketchEditor> self(this);
        m_panel->setTabKey(
            [self](bool back) {
                if (!self || !self->m_panel || !self->m_panel->nextSelection(back))
                    return false;
                self->rebuildOverlay();
                return true;
            },
            [self](QObject* o) { return !self || o == self->m_editor; });   // (a value box's Tab is its own)
    }
    connect(m_panel, &CommandPanel::accepted, this, [this] { commandOk(); });
    connect(m_panel, &CommandPanel::cancelled, this, [this] { setTool(Tool::Select); });
    connect(m_panel, &CommandPanel::changed, this, [this] {
        updateCommandPanel();
        rebuildOverlay();
    });
    connect(m_panel, &CommandPanel::activated, this, [this](int) { rebuildOverlay(); });
    connect(m_panel, &CommandPanel::itemRemoved, this, [this](int field, int index) {
        if (field == m_fItems && index >= 0 && index < int(m_cmdItems.size()))
            m_cmdItems.erase(m_cmdItems.begin() + index);
        else if (field == m_fLine)
            m_cmdLine.clear();
        else if (field == m_fLine2)
            m_cmdLine2.clear();
        else if (field == m_fDir)
            m_cmdDir.clear();
        else if (field == m_fCenter)
            m_cmdCenter.clear();
        if (field >= 0) {
            m_panel->setActive(field);   // (to pick its replacement)
            emit status(tr("Pick what goes there instead"));
        }
        updateCommandPanel();
        rebuildOverlay();
    });
    bool lineGiven = false;
    if (tool == Tool::Mirror && m_cmdLine.empty())
        if (const sk::Sketch* s = shown()) {
            std::string only;
            int n = 0;
            for (const sk::Curve& c : s->curves)
                if (c.centerline && c.type == sk::CurveType::Line && !s->isBuiltin(c.id) && ++n == 1)
                    only = c.id;
            if (n == 1) {
                m_cmdLine = only;
                m_cmdItems.erase(std::remove(m_cmdItems.begin(), m_cmdItems.end(), only), m_cmdItems.end());
                lineGiven = true;
            }
        }
    m_panel->setActive(m_cmdItems.empty() || lineGiven                         ? m_fItems
                       : tool == Tool::Mirror                                   ? m_fLine
                       : tool == Tool::CircularPattern || tool == Tool::Scale   ? m_fCenter
                       : tool == Tool::Rotate                                   ? m_fCenter
                                                                                : m_fItems);
    if (tool == Tool::Text)
        m_panel->setActive(m_fCenter);
    updateCommandPanel();
    m_panel->show();
    m_panel->reposition();
    if (tool == Tool::Offset && !m_cmdItems.empty()) {   // the value, ready to type over
        m_cmdD1->setFocus();
        m_cmdD1->selectAll();
    }
    emit status(m_tool == Tool::Text      ? tr("Click where the text goes, type it in the dialog, then OK (Enter)")
                : m_cmdItems.empty()       ? tr("Select the curves, then the rest in the dialog")
                                           : tr("Pick what the dialog asks for"));
}

void SketchEditor::closeCommand()
{
    if (m_panel) {
        m_panel->hide();
        m_panel->deleteLater();
        m_panel = nullptr;
    }
    m_cmdItems.clear();
    m_cmdLine.clear();
    m_cmdLine2.clear();
    m_cmdCenter.clear();
    m_cmdDir.clear();
    m_cmdSecond = m_cmdTie = m_cmdFlip1 = m_cmdFlip2 = nullptr;
    m_cmdChain = m_cmdTangent = nullptr;
    m_offsetPreview.clear();
    m_cmdMoveType = nullptr;
    m_cmdCopy = nullptr;
    m_cmdText = m_cmdHeight = nullptr;
    m_cmdChamferType = nullptr;
    m_cmdProjFilter = nullptr;
    m_cmdProjLink = m_cmdProjConstruction = nullptr;
    if (!m_projSel.empty() || !m_projPreview.empty()) {
        m_projPicks.clear();
        m_projSel.clear();
        showProjectPicks();
    }
    m_cmdFont = nullptr;
    m_cmdBold = m_cmdItalic = nullptr;
    m_cmdEditText.clear();
    m_cmdFactor = nullptr;
    m_fOrigin = m_fTarget = -1;
    m_cmdPivot = m_cmdOrigin = m_cmdTarget = nullptr;
    m_cmdDragging = false;
    m_cmdN1 = m_cmdN2 = nullptr;
    m_cmdA = m_cmdD1 = m_cmdD2 = nullptr;
    m_cmdDistType = nullptr;
    m_fItems = m_fLine = m_fLine2 = m_fCenter = m_fDir = -1;
}

QString SketchEditor::circularAngle() const
{
    if (!m_cmdDistType || m_cmdDistType->currentIndex() == 0 || !m_cmdA)
        return QStringLiteral("360 deg");
    const QString a = withUnit(m_cmdA->text().trimmed().isEmpty() ? QStringLiteral("180") : m_cmdA->text(), "deg");
    return m_cmdFlip1 && m_cmdFlip1->isChecked() ? QStringLiteral("-(%1)").arg(a) : a;
}

QString SketchEditor::spacingOf(QLineEdit* distance, QCheckBox* flip, int count) const
{
    QString t = distance->text().trimmed().isEmpty() ? QStringLiteral("10 mm") : distance->text().trimmed();
    // Extent: the whole run, first copy to last.
    if (m_cmdDistType && m_cmdDistType->currentIndex() == 1 && count > 1)
        t = QStringLiteral("(%1) / %2").arg(t).arg(count - 1);
    return flip->isChecked() ? QStringLiteral("-(%1)").arg(t) : t;
}

bool SketchEditor::patternParts(const std::string& id, std::vector<std::string>& curves, std::vector<std::string>& points) const
{
    curves.clear();
    points.clear();
    for (const Json& pat : m_data.value("patterns", Json::array())) {
        if (pat.value("id", "") != id)
            continue;
        std::set<std::string> copyPts;
        for (const Json& copy : pat.value("copies", Json::array())) {
            const Json map = copy.value("points", Json::object());
            for (auto it = map.begin(); it != map.end(); ++it)
                if (it.value().is_string())
                    copyPts.insert(it.value().get<std::string>());
        }
        points.assign(copyPts.begin(), copyPts.end());
        // A copy's curves: those made of copy points only.
        if (const sk::Sketch* s = shown())
            for (const sk::Curve& c : s->curves) {
                std::vector<std::string> ends;
                for (const std::string* e : {&c.a, &c.b, &c.center, &c.apex, &c.handle0, &c.handle1})
                    if (!e->empty())
                        ends.push_back(*e);
                ends.insert(ends.end(), c.poles.begin(), c.poles.end());
                bool all = !ends.empty();
                for (const std::string& e : ends)
                    all = all && copyPts.count(e);
                if (all)
                    curves.push_back(c.id);
            }
        return true;
    }
    return false;
}

void SketchEditor::updateCommandPanel()
{
    if (!m_panel)
        return;
    auto name = [](const std::string& id) {
        return id == sk::kAxisX ? tr("Sketch X") : id == sk::kAxisY ? tr("Sketch Y") : tr("1 selected");
    };
    m_panel->setSelection(m_fItems, m_cmdItems.empty() ? tr("Select") : tr("%n selected", nullptr, int(m_cmdItems.size())),
                          !m_cmdItems.empty());
    if (m_fLine >= 0)
        m_panel->setSelection(m_fLine, m_cmdLine.empty() ? tr("Select") : name(m_cmdLine), !m_cmdLine.empty());
    if (m_fLine2 >= 0) {
        m_panel->setSelection(m_fLine2, m_cmdLine2.empty() ? tr("Select") : name(m_cmdLine2), !m_cmdLine2.empty());
        m_panel->setFieldVisible(m_fLine2, m_cmdSecond && m_cmdSecond->isChecked());
    }
    if (m_fCenter >= 0)
        m_panel->setSelection(m_fCenter, m_cmdCenter.empty() ? tr("Select") : tr("1 selected"), !m_cmdCenter.empty());
    if (m_fDir >= 0)
        m_panel->setSelection(m_fDir, m_cmdDir.empty() ? tr("Sketch X") : name(m_cmdDir), true);
    if (m_tool == Tool::CircularPattern && m_cmdDistType) {   // the angle and its flip with Angle
        m_panel->setRowVisible(m_cmdA, m_cmdDistType->currentIndex() == 1);
        m_panel->setRowVisible(m_cmdFlip1, m_cmdDistType->currentIndex() == 1);
    }
    if (m_cmdTangent)
        m_panel->setRowVisible(m_cmdTangent, m_cmdChain && m_cmdChain->isChecked());
    auto pointName = [](const Json& j) { return j.is_null() ? tr("Select") : tr("1 selected"); };
    if (m_cmdMoveType) {
        const int t = m_cmdMoveType->currentIndex();
        m_panel->setRowVisible(m_cmdD1, t <= 1);
        m_panel->setRowVisible(m_cmdD2, t <= 1);
        m_panel->setRowVisible(m_cmdA, t == 0 || t == 2);
        m_panel->setFieldVisible(m_fCenter, t == 2);
        m_panel->setFieldVisible(m_fOrigin, t == 3);
        m_panel->setFieldVisible(m_fTarget, t == 3);
        m_panel->setSelection(m_fCenter, m_cmdPivot.is_null() ? tr("Centre") : tr("1 selected"), true);
        m_panel->setSelection(m_fOrigin, pointName(m_cmdOrigin), !m_cmdOrigin.is_null());
        m_panel->setSelection(m_fTarget, pointName(m_cmdTarget), !m_cmdTarget.is_null());
    } else if (m_tool == Tool::Project || m_tool == Tool::Intersect) {
        m_panel->setSelection(m_fItems, m_projPicks.empty() ? tr("Select") : tr("%n selected", nullptr, int(m_projPicks.size())),
                              !m_projPicks.empty());
        // Intersect's picks folded out, each with an x.
        if (auto* list = m_tool == Tool::Intersect ? m_panel->findChild<QWidget*>("command:intersect_rows") : nullptr) {
            std::string sig;
            for (const Json& pj : m_projPicks)
                sig += pj.dump();
            if (list->property("sig").toString().toStdString() != sig) {
                list->setProperty("sig", QString::fromStdString(sig));
                for (QObject* c : list->children())
                    if (auto* w = qobject_cast<QWidget*>(c)) {
                        w->hide();
                        w->deleteLater();
                    }
                for (size_t i = 0; i < m_projPicks.size(); ++i) {
                    const Json& pj = m_projPicks[i];
                    std::string body = pj.value("body", std::string());
                    if (m_result && m_result->finalState)
                        if (const cc::doc::Body* b = m_result->finalState->body(body.substr(0, body.find('@'))))
                            body = b->name;
                    const QString name = pj.contains("faces") ? tr("Face of %1").arg(QString::fromStdString(body))
                                                              : tr("Body %1").arg(QString::fromStdString(body));
                    QToolButton* x = CommandPanel::addItemRow(list, name, QStringLiteral("command:remove_geometry_%1").arg(i));
                    connect(x, &QToolButton::clicked, this, [this, i] {
                        QTimer::singleShot(0, this, [this, i] {
                            if (i < m_projPicks.size()) {
                                m_projPicks.erase(m_projPicks.begin() + long(i));
                                m_projSel.erase(m_projSel.begin() + long(i));
                                showProjectPicks();
                                updateCommandPanel();
                            }
                        });
                    });
                }
            }
        }
    } else if (m_tool == Tool::Chamfer && m_cmdChamferType) {
        const int t = m_cmdChamferType->currentIndex();
        m_panel->setRowVisible(m_cmdD2, t == 1);
        m_panel->setRowVisible(m_cmdA, t == 2);
        m_panel->setSelection(m_fItems,
                              m_cmdItems.empty() ? tr("Corners") : tr("%n corner(s)", nullptr, int(m_cmdItems.size())),
                              !m_cmdItems.empty());
    } else if (m_tool == Tool::Text && m_fCenter >= 0) {
        m_panel->setSelection(m_fCenter, m_cmdPivot.is_null() ? tr("Click in the sketch") : tr("1 selected"),
                              !m_cmdPivot.is_null());
        m_panel->setFieldVisible(m_fCenter, m_cmdEditText.empty());
    } else if (m_tool == Tool::Scale && m_fCenter >= 0) {
        m_panel->setSelection(m_fCenter, m_cmdPivot.is_null() ? tr("Centre") : tr("1 selected"), true);
    }
    // What each field holds, a row each with an x (SolidWorks' boxes): a centre or a line picked by mistake comes out.
    {
        const sk::Sketch* sk0 = shown();
        auto itemName = [&](const std::string& id) -> QString {
            if (id == sk::kAxisX)
                return tr("Sketch X");
            if (id == sk::kAxisY)
                return tr("Sketch Y");
            if (sk0)
                if (const sk::Curve* c = sk0->curve(id)) {
                    const QString kind = c->type == sk::CurveType::Line ? tr("Line") : c->type == sk::CurveType::Circle ? tr("Circle")
                                       : c->type == sk::CurveType::Arc ? tr("Arc") : tr("Curve");
                    return QStringLiteral("%1 %2").arg(kind, QString::fromStdString(id));
                }
            if (sk0 && sk0->point(id))
                return sk0->isBuiltin(id) ? tr("Origin") : tr("Point %1").arg(QString::fromStdString(id));
            return QString::fromStdString(id);
        };
        auto one = [&](int field, const std::string& id) {
            if (field >= 0)
                m_panel->setSelectionItems(field, id.empty() ? QStringList() : QStringList{itemName(id)});
        };
        if (m_fItems >= 0 && m_tool != Tool::Project && m_tool != Tool::Intersect) {
            QStringList names;
            for (const std::string& id : m_cmdItems)
                names << itemName(id);
            m_panel->setSelectionItems(m_fItems, names);
        }
        one(m_fLine, m_cmdLine);
        one(m_fLine2, m_cmdLine2);
        one(m_fDir, m_cmdDir);
        if (m_fCenter >= 0 && !m_cmdMoveType && m_tool != Tool::Text && m_tool != Tool::Scale)
            one(m_fCenter, m_cmdCenter);
    }
    if (m_tool == Tool::Offset)
        updateOffsetPreview();
}

bool SketchEditor::slotPath(const std::vector<Snap>& clicks, const Snap& cur, SlotPath& out) const
{
    // The clicks so far, the cursor as the next one.
    std::vector<Snap> c = clicks;
    c.push_back(cur);
    const bool arc = m_tool == Tool::SlotArc3 || m_tool == Tool::SlotArcCenter;
    const size_t mid = arc ? 3 : 2;   // clicks that make the middle
    if (c.size() < mid)
        return false;
    out = SlotPath{};
    out.arc = arc;
    if (m_tool == Tool::SlotArc3) {
        // Start, end, then a point on it.
        const double ax = c[0].u, ay = c[0].v, bx = c[1].u, by = c[1].v, mx = c[2].u, my = c[2].v;
        const double dd = 2 * (ax * (my - by) + mx * (by - ay) + bx * (ay - my));
        if (std::abs(dd) < 1e-12)
            return false;
        const double a2 = ax * ax + ay * ay, m2 = mx * mx + my * my, b2 = bx * bx + by * by;
        out.cx = (a2 * (my - by) + m2 * (by - ay) + b2 * (ay - my)) / dd;
        out.cy = (a2 * (bx - mx) + m2 * (ax - bx) + b2 * (mx - ax)) / dd;
        out.r = std::hypot(ax - out.cx, ay - out.cy);
        out.a0 = std::atan2(ay - out.cy, ax - out.cx);
        const double ae = std::atan2(by - out.cy, bx - out.cx), am = std::atan2(my - out.cy, mx - out.cx);
        const double ccwEnd = std::fmod(ae - out.a0 + 4 * kPi, 2 * kPi), ccwMid = std::fmod(am - out.a0 + 4 * kPi, 2 * kPi);
        out.sweep = ccwMid < ccwEnd ? ccwEnd : ccwEnd - 2 * kPi;   // the way round through the middle point
    } else if (m_tool == Tool::SlotArcCenter) {
        out.cx = c[0].u;
        out.cy = c[0].v;
        // snapAt resolves the actual sweep point, including any adjustment
        // to a free radius. Use it for preview and commit alike.
        out.r = std::hypot(c[2].u - c[0].u, c[2].v - c[0].v);
        out.a0 = std::atan2(c[1].v - c[0].v, c[1].u - c[0].u);
        double sweep = std::remainder(std::atan2(c[2].v - c[0].v, c[2].u - c[0].u) - out.a0, 2 * kPi);
        // Follow the cursor around the long side, but keep the exact snapped angle.
        if (m_arcSweep * sweep < 0 && std::abs(sweep) > 1e-6 && std::abs(m_arcSweep - sweep) > kPi)
            sweep += std::copysign(2 * kPi, m_arcSweep);
        out.sweep = sweep;
    } else {
        const double ax = c[0].u, ay = c[0].v, bx = c[1].u, by = c[1].v;
        if (m_tool == Tool::SlotCenter) {   // the middle, then an end's centre
            out.ax = 2 * ax - bx;
            out.ay = 2 * ay - by;
            out.bx = bx;
            out.by = by;
        } else {   // overall: its two ends (the centres a half width in, once the width is known)
            out.ax = ax;
            out.ay = ay;
            out.bx = bx;
            out.by = by;
        }
    }
    if (arc ? out.r < 1e-9 || std::abs(out.sweep) < 1e-9 : std::hypot(out.bx - out.ax, out.by - out.ay) < 1e-9)
        return false;
    if (c.size() > mid) {
        const Snap& w = c[mid];
        const bool snapped = !w.point.empty() || !w.curve.empty() || !w.mid.empty() || w.support.is_object();
        if (arc) {
            const double radial = std::hypot(w.u - out.cx, w.v - out.cy) - out.r;
            out.width = 2 * std::abs(radial);
            out.contact = radial >= 0 ? "outer" : "inner";
            const double angle = std::atan2(w.v-out.cy, w.u-out.cx);
            const double lo = out.a0 + std::min(0., out.sweep);
            const double along = std::fmod(angle - lo + 6*kPi, 2*kPi);
            if (snapped && along > std::abs(out.sweep) + 1e-8) {
                auto distance = [&](double a) {
                    return std::hypot(w.u-out.cx-out.r*std::cos(a), w.v-out.cy-out.r*std::sin(a));
                };
                const double first = distance(out.a0), last = distance(out.a0 + out.sweep);
                out.contact = first < last ? "cap0" : "cap1";
                out.width = 2 * std::min(first, last);
            }
        } else {
            const double lx = out.bx - out.ax, ly = out.by - out.ay, l = std::hypot(lx, ly);
            const double along = (lx * (w.u-out.ax) + ly * (w.v-out.ay)) / l;
            const double across = (lx * (w.v-out.ay) - ly * (w.u-out.ax)) / l;
            out.width = 2 * std::abs(across);
            out.contact = across >= 0 ? "top" : "bottom";
            // A snap beyond a side lies on the round end. For Overall, the
            // centre is itself one radius in from the chosen extremity.
            const double x = std::min(along, l-along);
            if (snapped && m_tool == Tool::SlotOverall && x > 1e-9 && x < std::abs(across)) {
                out.width = (x*x + across*across) / x;
                out.contact = along < l/2 ? "cap0" : "cap1";
            } else if (snapped && m_tool != Tool::SlotOverall && x < 0) {
                out.width = 2 * std::hypot(x, across);
                out.contact = along < 0 ? "cap0" : "cap1";
            }
            if (m_tool == Tool::SlotOverall) {
                const double h = out.width / 2;
                if (l <= 2 * h + 1e-9)
                    return false;
                out.ax += lx / l * h;
                out.ay += ly / l * h;
                out.bx -= lx / l * h;
                out.by -= ly / l * h;
            }
        }
    }
    return true;
}

bool SketchEditor::SlotPath::roundCenter(double& x, double& y) const
{
    if (contact == "top" || contact == "bottom")
        return false;
    if (contact == "cap0" || contact == "cap1") {
        const bool first = contact == "cap0";
        const double angle = a0 + (first ? 0 : sweep);
        x = arc ? cx + r*std::cos(angle) : first ? ax : bx;
        y = arc ? cy + r*std::sin(angle) : first ? ay : by;
    } else {
        x = cx;
        y = cy;
    }
    return true;
}

void SketchEditor::commitSlot(const std::vector<Snap>& clicks, const Snap& width, const Json& dims)
{
    SlotPath sp;
    if (!slotPath(clicks, width, sp) || sp.width < 1e-9 || (sp.arc && sp.width >= 2*sp.r)) {
        emit status(tr("That slot doesn't fit"));
        return;
    }
    Json tool = {{"type", sp.arc ? "arc_slot" : "slot"}, {"bind", "$slot"}};
    Json add = Json::object(), cons = Json::array();
    int tmp = 0;
    auto relation = [&](const char* kind, const std::string& a, const std::string& b) {
        cons.push_back(inferred({{"type", kind}, {"refs", Json::array({a, b})}}));
    };
    auto attach = [&](const Snap& snap, const char* role) {
        // A centre supplied at (0,0) already uses the sketch origin. Arc
        // endpoints are generated independently, even at the origin.
        if (snap.point == sk::kOrigin && (!sp.arc || std::string_view(role) == "center"))
            return;
        constrainSnap(snap, std::string("$slot.") + role, add, tmp, cons);
    };
    auto snapped = [](const Snap& snap) {
        return !snap.point.empty() || !snap.curve.empty() || !snap.mid.empty() || snap.support.is_object();
    };
    if (sp.arc) {
        tool["center"] = Json::array({sp.cx, sp.cy});
        tool["radius"] = sp.r;
        tool["start"] = sp.a0;
        tool["sweep"] = sp.sweep;
        tool["width_guess"] = sp.width;
        if (m_tool == Tool::SlotArcCenter) {
            attach(clicks[0], "center");
            attach(clicks[1], "a");
            attach(clicks[2], "b");
        } else {
            attach(clicks[0], "a");
            attach(clicks[1], "b");
            if (snapped(clicks[2]))
                relation("coincident", pointRef(clicks[2], add, tmp, cons), "$slot.axis");
        }
    } else {
        tool["center0"] = Json::array({sp.ax, sp.ay});
        tool["center1"] = Json::array({sp.bx, sp.by});
        tool["radius_guess"] = sp.width / 2;
        for (const Json& d : dims)
            if (d.value("key", "") == "length" || d.value("key", "") == "width")
                tool[d["key"].get<std::string>()] = d["value"];
        if (m_tool == Tool::SlotOverall) {
            // The clicked tips lie on the axis and their respective caps.
            // Constraining the cap centres here would shorten the actual slot.
            for (int i = 0; i < 2; ++i)
                if (snapped(clicks[i])) {
                    const auto tip = pointRef(clicks[i], add, tmp, cons);
                    relation("coincident", tip, "$slot.axis");
                    relation("coincident", tip, i ? "$slot.cap1" : "$slot.cap0");
                }
        } else {
            if (m_tool == Tool::SlotCenter) {
                tool["center"] = Json::array({clicks[0].u, clicks[0].v});
                attach(clicks[0], "center");
            } else {
                attach(clicks[0], "a");
            }
            attach(clicks[1], "b");
        }
        const auto& end = clicks[1];
        if (end.infer == "center") {
            if (const auto* c = shown() ? shown()->curve(end.inferRef) : nullptr; c && !c->center.empty())
                relation("coincident", c->center, "$slot.axis");
        } else if (!end.infer.empty() && !end.inferRef.empty()) {
            relation(end.infer.c_str(), "$slot.axis", end.inferRef);
        } else if (end.label == QStringLiteral("H") || end.label == QStringLiteral("V")) {
            cons.push_back(inferred({{"type", end.label == QStringLiteral("H") ? "horizontal" : "vertical"},
                                     {"refs", Json::array({"$slot.axis"})}}));
        }
    }
    if (snapped(width) && !tool.contains("width")) {
        const std::string boundary = "$slot." + sp.contact;
        const auto* on = shown() && !width.curve.empty() ? shown()->curve(width.curve) : nullptr;
        bool matched = false;
        // A smooth landing on a line or round curve holds tangency. Only
        // infer it where the two normals already agree at the picked point.
        if (on && width.curve2.empty() && width.quadrantCenter.empty()) {
            double cx = 0, cy = 0;
            const bool straight = !sp.roundCenter(cx, cy);
            const double nx = straight ? sp.ay-sp.by : width.u-cx;
            const double ny = straight ? sp.bx-sp.ax : width.v-cy;
            auto aligned = [&](double x, double y) {
                const double scale = std::hypot(nx,ny) * std::hypot(x,y);
                return scale > 1e-12 && std::abs(nx*y-ny*x) < 1e-6*scale;
            };
            if (on->type == sk::CurveType::Line) {
                const auto *a = shown()->point(on->a), *b = shown()->point(on->b);
                matched = a && b && aligned(a->y-b->y, b->x-a->x);
                if (matched)
                    relation(straight ? "collinear" : "tangent", boundary, on->id);
            } else if (on->type == sk::CurveType::Circle || on->type == sk::CurveType::Arc) {
                const auto* c = shown()->point(on->center);
                matched = c && (straight || std::hypot(cx-c->x, cy-c->y) > 1e-6) && aligned(width.u-c->x, width.v-c->y);
                if (matched)
                    relation("tangent", boundary, on->id);
            }
        }
        if (!matched)
            relation("coincident", pointRef(width, add, tmp, cons), boundary);
    }
    add["constraints"] = std::move(cons);
    apply({{"make", Json::array({std::move(tool)})}, {"add", std::move(add)}}, tr("Slot"));
}

bool SketchEditor::chamferAt(const std::string& corner, double& x1, double& y1, double& x2, double& y2) const
{
    const sk::Sketch* s = shown();
    std::array<double, 2> a, b;
    double shortest = 0;
    const sk::Point* p = s ? s->point(corner) : nullptr;
    if (!p || !m_cmdChamferType || !cornerDirs(*s, corner, a, b, &shortest))
        return false;
    // The first line: the one cornerDirs gives first (the core's order too, curvesAt's).
    const double d1 = evaluate(withUnit(m_cmdD1->text(), "mm"), 2, cc::doc::UnitKind::Length);
    double d2 = d1;
    const int type = m_cmdChamferType->currentIndex();
    if (type == 1) {
        d2 = evaluate(withUnit(m_cmdD2->text(), "mm"), 2, cc::doc::UnitKind::Length);
    } else if (type == 2) {
        const double th = evaluate(withUnit(m_cmdA->text(), "deg"), kPi / 4, cc::doc::UnitKind::Angle);
        const double alpha = std::acos(std::clamp(a[0] * b[0] + a[1] * b[1], -1.0, 1.0));
        d2 = alpha + th < kPi && th > 0 ? d1 * std::sin(th) / std::sin(alpha + th) : -1;
    }
    x1 = p->x + a[0] * d1;
    y1 = p->y + a[1] * d1;
    x2 = p->x + b[0] * d2;
    y2 = p->y + b[1] * d2;
    return d1 > 0 && d2 > 0 && d1 < shortest && d2 < shortest;
}

QString SketchEditor::projectFilter() const
{
    return m_cmdProjFilter ? m_cmdProjFilter->currentText() : tr("Specified Entities");
}

std::shared_ptr<const cc::doc::ModelState> SketchEditor::stateBeforeSketch() const
{
    if (!m_result || !m_result->definition)
        return nullptr;
    const auto idx = m_result->definition->indexOf(m_featureId);
    if (!idx)
        return nullptr;
    if (*idx == 0)
        return std::make_shared<const cc::doc::ModelState>();
    if (*idx - 1 < m_result->states.size() && m_result->states[*idx - 1])
        return m_result->states[*idx - 1];
    // A saved final-state cache can omit intermediate states. At the sketch's view marker,
    // the final bodies are exactly its inputs: the sketch itself does not modify them.
    return m_result->definition->activeCount() == int(*idx + 1) ? m_result->finalState : nullptr;
}

void SketchEditor::showProjectPicks()
{
    m_viewport->scene().selection.clear();
    for (const auto& item : m_projSel)
        if (!item.object.empty())
            m_viewport->scene().selection.push_back(item);
    std::vector<std::string> references;
    for (const Json& pj : m_projPicks)
        if (pj.contains("sketch")) {
            const std::string id = pj["sketch"].get<std::string>();
            const std::string base = "sketch:" + id + "/";
            for (const auto& curve : pj.value("curve_ids", Json::array()))
                references.push_back(base + "curve:" + curve.get<std::string>());
            for (const auto& point : pj.value("point_ids", Json::array()))
                references.push_back(base + "point:" + point.get<std::string>());
            if (pj.value("whole", false) && m_result && m_result->finalState)
                if (const auto source = m_result->finalState->sketches.find(id); source != m_result->finalState->sketches.end()) {
                    for (const auto& curve : source->second->edgeCurves)
                        references.push_back(base + "curve:" + curve);
                    for (const auto& curve : source->second->constructionCurves)
                        references.push_back(base + "curve:" + curve);
                }
        }
    m_viewport->view()->setReferenceSelection(std::move(references));
    // What they'd give, drawn as projected curves are, before OK.
    m_projPreview.clear();
    if (const auto before = stateBeforeSketch())
        for (const Json& pj : m_projPicks)
            try {
                const auto feature = m_result->definition->feature(m_featureId);
                const Json prepared = cc::doc::prepareProjection(*before, pj, *m_result->definition,
                    feature ? feature->component : std::string(), m_result->assembly.get());
                for (const Json& c : cc::doc::previewProjection(*before, prepared, m_modelFrame)) {
                    std::vector<std::array<double, 2>> pts;
                    for (const Json& q : c.value("samples", Json::array()))
                        pts.push_back({q.at(0).get<double>(), q.at(1).get<double>()});
                    if (!pts.empty())
                        m_projPreview.push_back(std::move(pts));
                }
            } catch (const std::exception& e) {
                emit status(QString::fromUtf8(e.what()));
            }
    m_viewport->sceneChanged();
    rebuildOverlay();
}

void SketchEditor::toggleProjectPick(const Json& pj, const cc::render::SelectionItem& item, bool defer)
{
    auto it = std::find(m_projPicks.begin(), m_projPicks.end(), pj);
    if (it != m_projPicks.end()) {
        m_projSel.erase(m_projSel.begin() + (it - m_projPicks.begin()));
        m_projPicks.erase(it);
    } else {
        // Already there (a body or face projected before): refused, as SolidCraft's.
        const sk::Sketch* s = shown();
        const auto before = stateBeforeSketch();
        bool there = false;
        try {
            if (s && before) {
                const auto feature = m_result->definition->feature(m_featureId);
                const Json prepared = cc::doc::prepareProjection(*before, pj, *m_result->definition,
                    feature ? feature->component : std::string(), m_result->assembly.get());
                there = cc::doc::alreadyProjected(*before, prepared, m_modelFrame, *s);
            }
        } catch (const std::exception&) {
        }
        if (there) {
            emit status(tr("Already projected into this sketch"));
            return;
        }
        m_projPicks.push_back(pj);
        m_projSel.push_back(item);
    }
    if (!defer) {
        showProjectPicks();
        updateCommandPanel();
    }
}

void SketchEditor::projectBox(const cc::render::SelectionBox& box)
{
    auto* view = m_viewport->view();
    const QString filter = projectFilter();
    const bool intersect = m_tool == Tool::Intersect, faces = filter == tr("Faces");
    const bool bodies = intersect ? !faces : filter == tr("Bodies") || filter == tr("Outline");
    const bool points = filter == tr("Points"), sketches = filter == tr("Sketches");
    const bool toggle = box.modifiers.testFlag(Qt::ControlModifier);
    auto pick = [&](const Json& pj, const cc::render::SelectionItem& item) {
        if (toggle || std::find(m_projPicks.begin(), m_projPicks.end(), pj) == m_projPicks.end())
            toggleProjectPick(pj, item, true);
    };
    if (!bodies && !faces && m_result && m_result->definition) {
        const auto def = m_result->definition;
        const auto target = def->indexOf(m_featureId);
        std::set<std::string> whole;
        for (const auto& ref : view->boxReferences(box)) {
            const bool profile = ref.rfind("profile:", 0) == 0;
            if (profile ? !sketches : ref.rfind("sketch:", 0) != 0)
                continue;
            const size_t begin = profile ? 8 : 7, end = profile ? ref.rfind(':') : ref.find('/');
            if (end == std::string::npos || end <= begin)
                continue;
            const auto source = def->indexOf(ref.substr(begin, end - begin));
            if (!source || !target || *source >= *target)
                continue;
            const auto& id = def->features[*source]->id;
            const auto entity = ref.substr(end + 1);
            if (sketches) {
                if (whole.insert(id).second)
                    pick({{"sketch", id}, {"whole", true}}, {});
            } else if (!points && entity.rfind("curve:", 0) == 0) {
                pick({{"sketch", id}, {"curve_ids", Json::array({entity.substr(6)})}}, {});
            } else if (filter != tr("Edges") && entity.rfind("point:", 0) == 0) {
                pick({{"sketch", id}, {"point_ids", Json::array({entity.substr(6)})}}, {});
            }
        }
    }
    if (!sketches) {
        const cc::render::SelectionFilter kinds{bodies, faces, !bodies && !faces && !points, points};
        for (const auto& item : view->boxItems(box, kinds)) {
            Json pj{{"body", item.object}};
            if (intersect)
                pj["intersect"] = true;
            if (bodies) {
                if (!intersect)
                    pj[filter == tr("Outline") ? "outline" : "whole"] = true;
            } else if (points) {
                pj["vertices"] = Json::array({item.index});
            } else {
                const int oi = m_viewport->scene().indexOf(item.object);
                const auto& mesh = *m_viewport->scene().objects()[size_t(oi)].mesh;
                const size_t mi = size_t(item.index);
                if (!faces)
                    pj["edges"] = Json::array({int(mesh.edges[mi].topoIndex)});
                else if (intersect)
                    pj["faces"] = Json::array({int(mesh.faces[mi].topoIndex)});
                else
                    pj["face"] = int(mesh.faces[mi].topoIndex);
            }
            pick(pj, item);
        }
    }
    showProjectPicks();
    updateCommandPanel();
}

bool SketchEditor::projectSketch(const std::string& sketch, const std::string& item, bool point)
{
    if (m_tool != Tool::Project || !m_panel)
        return false;
    const auto def = m_result ? m_result->definition : nullptr;
    const auto source = def ? def->indexOf(sketch) : std::nullopt;
    const auto target = def ? def->indexOf(m_featureId) : std::nullopt;
    if (!source || !target || *source >= *target) {
        emit status(tr("Project from a sketch earlier in the timeline"));
        return true;
    }
    Json pj{{"sketch", def->features[*source]->id}};
    if (item.empty())
        pj["whole"] = true;
    else
        pj[point ? "point_ids" : "curve_ids"] = Json::array({item});
    toggleProjectPick(pj, {});
    return true;
}

bool SketchEditor::offCurve(const sk::Sketch& s, const std::string& id) const
{
    if (m_offCurveOf != &s || m_offCurveCount != s.points.size() + s.curves.size()) {
        m_offCurveOf = &s;
        m_offCurveCount = s.points.size() + s.curves.size();
        m_offCurve.clear();
        std::set<std::string> on;
        for (const sk::Curve& c : s.curves) {
            for (const std::string* p : {&c.a, &c.b, &c.center})
                if (!p->empty())
                    on.insert(*p);
            if (!c.projected)
                for (const std::string& p : c.poles)
                    on.insert(p);
            if (!c.projected && !c.apex.empty())
                on.insert(c.apex);
        }
        for (const sk::Curve& c : s.curves)
            if (c.projected) {
                if (c.type == sk::CurveType::Spline)
                    for (size_t i = 1; i + 1 < c.poles.size(); ++i)
                        if (!on.count(c.poles[i]))
                            m_offCurve.insert(c.poles[i]);
                if (c.type == sk::CurveType::Conic && !on.count(c.apex))
                    m_offCurve.insert(c.apex);
            }
    }
    return m_offCurve.count(id) > 0;
}

bool SketchEditor::virtualHandle(const sk::Sketch& s, const sk::Curve& c, int end, double& x, double& y) const
{
    if (c.type != sk::CurveType::FitSpline || c.poles.size() < 2 || c.poles.front() == c.poles.back())
        return false;   // (a closed one has no free ends)
    if (!(end == 0 ? c.handle0 : c.handle1).empty())
        return false;
    try {
        const sk::BSpline2 b = sk::splineShape(s, c);
        const double h = 1e-5;
        const auto p = b.at(end == 0 ? 0.0 : 1.0), q = b.at(end == 0 ? h : 1 - h);
        // The end's rate (per unit of the curve's parameter): a handle a third of it away.
        const double dx = (q[0] - p[0]) / h, dy = (q[1] - p[1]) / h;
        x = p[0] + dx / 3;
        y = p[1] + dy / 3;
        return std::hypot(dx, dy) > 1e-9;
    } catch (const std::exception&) {
        return false;
    }
}

bool SketchEditor::commandPointAt(const Json& spec, double& u, double& v) const
{
    const sk::Sketch* s = shown();
    if (spec.is_string() && s) {
        if (const sk::Point* p = s->point(spec.get<std::string>())) {
            u = p->x;
            v = p->y;
            return true;
        }
        return false;
    }
    if (spec.is_array() && spec.size() == 2) {
        u = spec[0].get<double>();
        v = spec[1].get<double>();
        return true;
    }
    return false;
}

bool SketchEditor::selectionCentre(double& u, double& v) const
{
    // The middle of what is chosen (its box): where Rotate / Scale turn about until a point is picked.
    const sk::Sketch* s = shown();
    if (!s)
        return false;
    double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    auto grow = [&](double x, double y) {
        lo[0] = std::min(lo[0], x), lo[1] = std::min(lo[1], y), hi[0] = std::max(hi[0], x), hi[1] = std::max(hi[1], y);
    };
    for (const std::string& id : m_cmdItems) {
        if (const sk::Curve* c = s->curve(id)) {
            try {
                for (const auto& p : sk::sampleCurve(*s, *c, 32))
                    grow(p[0], p[1]);
            } catch (const std::exception&) {
            }
        } else if (const sk::Point* p = s->point(id)) {
            grow(p->x, p->y);
        } else {
            for (const auto& t : m_texts)
                if (t.id == id)
                    if (const sk::Point* a = s->point(t.anchor)) {
                        grow(a->x + t.lo[0], a->y + t.lo[1]);
                        grow(a->x + t.hi[0], a->y + t.hi[1]);
                    }
        }
    }
    if (lo[0] > hi[0])
        return false;
    u = (lo[0] + hi[0]) / 2;
    v = (lo[1] + hi[1]) / 2;
    return true;
}

bool SketchEditor::commandTransform(Json& tool, std::function<std::array<double, 2>(double, double)>* f) const
{
    tool = {{"type", "transform"}, {"copy", m_cmdCopy && m_cmdCopy->isChecked()}};
    double dx = 0, dy = 0, angle = 0, k = 1, cu = 0, cv = 0;
    auto length = [&](QLineEdit* e) { return e ? evaluate(withUnit(e->text(), "mm"), 0, cc::doc::UnitKind::Length) : 0.0; };
    auto pivot = [&]() {
        if (!m_cmdPivot.is_null() && commandPointAt(m_cmdPivot, cu, cv)) {
            tool["center"] = m_cmdPivot;
            return true;
        }
        if (!selectionCentre(cu, cv))
            return false;
        tool["center"] = Json::array({cu, cv});
        return true;
    };
    if (m_tool == Tool::Scale) {
        k = m_cmdFactor ? evaluate(m_cmdFactor->text(), 0, cc::doc::UnitKind::Unitless) : 0;
        if (!(k > 0) || !pivot())
            return false;
        tool["scale"] = k;
    } else {
        const int type = m_cmdMoveType ? m_cmdMoveType->currentIndex() : 1;
        if (type <= 1) {
            dx = length(m_cmdD1);
            dy = length(m_cmdD2);
        }
        if (type == 0 || type == 2) {
            angle = m_cmdA ? evaluate(withUnit(m_cmdA->text(), "deg"), 0, cc::doc::UnitKind::Angle) : 0;
            if (std::abs(angle) > 1e-12) {
                if (!pivot())
                    return false;
                tool["rotate"] = angle;
            }
        }
        if (type == 3) {
            double ou, ov, tu, tv;
            if (!commandPointAt(m_cmdOrigin, ou, ov) || !commandPointAt(m_cmdTarget, tu, tv))
                return false;
            dx = tu - ou;
            dy = tv - ov;
        }
        tool["move"] = Json::array({dx, dy});
    }
    if (f) {
        const double ca = std::cos(angle), sa = std::sin(angle);
        *f = [=](double x, double y) {
            const double px = (x - cu) * k, py = (y - cv) * k;
            return std::array<double, 2>{cu + px * ca - py * sa + dx, cv + px * sa + py * ca + dy};
        };
    }
    return true;
}

std::vector<std::string> SketchEditor::chainOf(const std::string& id, ChainMode mode) const
{
    // Lines and arcs joined end to end (a shared point, or ends at one place), up to where three
    // or more meet. A profile ignores construction geometry before counting branches.
    const sk::Sketch* s = shown();
    std::vector<std::string> out{id};
    const sk::Curve* c0 = s ? s->curve(id) : nullptr;
    if (!c0 || (c0->type != sk::CurveType::Line && c0->type != sk::CurveType::Arc))
        return out;
    auto chainable = [&](const sk::Curve& c) {
        return (c.type == sk::CurveType::Line || c.type == sk::CurveType::Arc) && !s->isBuiltin(c.id) &&
               (mode != ChainMode::Profile || !c.construction);
    };
    auto pos = [&](const std::string& p) {
        const sk::Point* q = s->point(p);
        return q ? std::array<double, 2>{q->x, q->y} : std::array<double, 2>{1e300, 1e300};
    };
    auto same = [&](const std::string& p, const std::string& q) {
        const auto a = pos(p), b = pos(q);
        return p == q || std::hypot(a[0] - b[0], a[1] - b[1]) < 1e-7;
    };
    // The direction a curve leaves its end p by (into the curve).
    auto leaving = [&](const sk::Curve& c, const std::string& p) {
        if (c.type == sk::CurveType::Line) {
            const auto a = pos(p), b = pos(c.a == p ? c.b : c.a);
            const double l = std::max(std::hypot(b[0] - a[0], b[1] - a[1]), 1e-12);
            return std::array<double, 2>{(b[0] - a[0]) / l, (b[1] - a[1]) / l};
        }
        const auto a = pos(p), ce = pos(c.center);
        const double rx = a[0] - ce[0], ry = a[1] - ce[1], l = std::max(std::hypot(rx, ry), 1e-12);
        const double k = same(p, c.a) ? 1 : -1;   // an arc runs ccw from its start
        return std::array<double, 2>{-ry / l * k, rx / l * k};
    };
    std::set<std::string> in{id};
    std::vector<std::string> todo{id};
    while (!todo.empty()) {
        const sk::Curve* c = s->curve(todo.back());
        todo.pop_back();
        for (const std::string& end : {c->a, c->b}) {
            std::vector<const sk::Curve*> there;
            for (const sk::Curve& o : s->curves)
                if (o.id != c->id && chainable(o) && (same(o.a, end) || same(o.b, end)))
                    there.push_back(&o);
            if (there.size() != 1)
                continue;   // an open end, or a branch: the chain stops
            const sk::Curve* o = there[0];
            if (in.count(o->id))
                continue;
            if (mode == ChainMode::Tangent) {
                const std::string oe = same(o->a, end) ? o->a : o->b;
                const auto u = leaving(*c, end), w = leaving(*o, oe);
                if (std::abs(u[0] * w[1] - u[1] * w[0]) > 1e-6 || u[0] * w[0] + u[1] * w[1] > 0)
                    continue;   // not carrying straight on
            }
            in.insert(o->id);
            out.push_back(o->id);
            todo.push_back(o->id);
        }
    }
    return out;
}

void SketchEditor::updateOffsetPreview()
{
    m_offsetPreview.clear();
    if (!m_panel || m_cmdItems.empty() || !m_cmdD1)
        return;
    QString text = m_cmdD1->text().trimmed();
    const double v = evaluate(withUnit(text, "mm"), 0, cc::doc::UnitKind::Length);
    if (!(std::abs(v) > 1e-9))
        return;
    Json items = Json::array();
    for (const std::string& id : m_cmdItems)
        items.push_back(id);
    const bool flip = m_cmdFlip1->isChecked() != (v < 0);
    try {
        const Json r = cc::doc::previewSketchMake(
            m_data, {{"type", "offset"}, {"items", items}, {"distance", std::abs(v)}, {"flip", flip}},
            m_solved ? cc::doc::projectedContext(*m_solved) : Json());   // (projection lines offset too)
        const Json& d = r["data"];
        auto P = [&](const Json& id) -> std::array<double, 2> {
            const std::string k = id.get<std::string>();
            if (k == sk::kOrigin)
                return {0, 0};
            const Json& p = d["points"][k];
            return {p[0].get<double>(), p[1].get<double>()};
        };
        for (const Json& cid : r["made"].value("curves", Json::array()))
            for (const Json& c : d["curves"])
                if (c.value("id", "") == cid.get<std::string>()) {
                    std::vector<std::array<double, 2>> pts;
                    const std::string type = c.value("type", "");
                    if (type == "line") {
                        pts = {P(c["p0"]), P(c["p1"])};
                    } else if (type == "arc" || type == "circle") {
                        const auto ce = P(c["center"]);
                        double r0, a0, sweep;
                        if (type == "circle") {
                            r0 = c["radius"].get<double>();
                            a0 = 0;
                            sweep = 2 * kPi;
                        } else {
                            const auto st = P(c["start"]), en = P(c["end"]);
                            r0 = std::hypot(st[0] - ce[0], st[1] - ce[1]);
                            a0 = std::atan2(st[1] - ce[1], st[0] - ce[0]);
                            sweep = std::atan2(en[1] - ce[1], en[0] - ce[0]) - a0;
                            while (sweep <= 1e-12)
                                sweep += 2 * kPi;
                        }
                        for (int i = 0; i <= 64; ++i) {
                            const double a = a0 + sweep * i / 64;
                            pts.push_back({ce[0] + r0 * std::cos(a), ce[1] + r0 * std::sin(a)});
                        }
                    }
                    m_offsetPreview.push_back({pts, c.value("construction", false)});
                }
    } catch (const std::exception& e) {
        emit status(QString::fromUtf8(e.what()));
    }
}

void SketchEditor::commandPick(const Hit& h, QPointF logical)
{
    const sk::Sketch* s = shown();
    if (!m_panel || !s)
        return;
    const int f = m_panel->active();
    auto next = [&] {
        // On to the next field still empty.
        // (Objects stay the field until another is clicked: there are usually several.)
        if (f == m_fLine && m_cmdSecond && m_cmdSecond->isChecked() && m_cmdLine2.empty())
            m_panel->setActive(m_fLine2);
    };
    if (m_tool == Tool::Intersect) {
        // A body (Bodies) or a face of one (Faces) under the cursor: picked (or, again, unpicked).
        auto* w = m_viewport->view();
        const cc::render::PickResult r = w->pickAt(logical * w->devicePixelRatio());
        const bool faces = projectFilter() == tr("Faces");
        if (!r.hit() || (faces && r.item.kind != cc::render::PickKind::Face)) {
            emit status(faces ? tr("Click faces of a body") : tr("Click a body to intersect with the sketch plane"));
            return;
        }
        if (!faces) {
            toggleProjectPick({{"body", r.item.object}, {"intersect", true}},
                              cc::render::SelectionItem{r.item.object, cc::render::PickKind::Body, -1});
            return;
        }
        const int oi = m_viewport->scene().indexOf(r.item.object);
        const auto* mesh = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].mesh.get() : nullptr;
        if (!mesh || size_t(r.item.index) >= mesh->faces.size())
            return;
        const int topo = int(mesh->faces[size_t(r.item.index)].topoIndex);
        toggleProjectPick({{"body", r.item.object}, {"intersect", true}, {"faces", Json::array({topo})}}, r.item);
        return;
    }
    if (m_tool == Tool::Project) {
        // A body's edge or face under the cursor: picked (or, again, unpicked).
        auto* w = m_viewport->view();
        const cc::render::PickResult r = w->pickAt(logical * w->devicePixelRatio());
        const QString filter = projectFilter();
        if (filter == tr("Specified Entities") || filter == tr("Edges") || filter == tr("Points") || filter == tr("Sketches")) {
            for (const auto& hit : w->pickList(logical)) {
                if (hit.hidden)
                    continue;
                if (hit.ref.rfind("sketch:", 0) == 0) {
                    const size_t slash = hit.ref.find('/');
                    if (slash == std::string::npos)
                        continue;
                    const std::string source = hit.ref.substr(7, slash - 7), entity = hit.ref.substr(slash + 1);
                    const bool point = entity.rfind("point:", 0) == 0, curve = entity.rfind("curve:", 0) == 0;
                    if ((!point && !curve) || (point && filter == tr("Edges")) || (curve && filter == tr("Points")))
                        continue;
                    projectSketch(source, filter == tr("Sketches") ? std::string() : entity.substr(6), point);
                    return;
                }
                if (filter == tr("Sketches") && hit.ref.rfind("profile:", 0) == 0) {
                    projectSketch(hit.ref.substr(8, hit.ref.rfind(':') - 8));
                    return;
                }
            }
        }
        if (filter == tr("Sketches")) {
            emit status(tr("Click another sketch's curves or its browser row"));
            return;
        }
        if (filter == tr("Bodies") || filter == tr("Outline")) {
            // Bodies: the whole body clicked (its edges and silhouettes); Outline: only its outline.
            if (!r.hit()) {
                emit status(tr("Click a body"));
                return;
            }
            Json pj = {{"body", r.item.object}};
            pj[filter == tr("Outline") ? "outline" : "whole"] = true;
            toggleProjectPick(pj, cc::render::SelectionItem{r.item.object, cc::render::PickKind::Body, -1});
            return;
        }
        // A point alone: a corner of the body (Points: the one nearest the click, on whatever was hit).
        const bool pointsOnly = filter == tr("Points");
        if (r.hit() && (pointsOnly || (filter == tr("Specified Entities") && r.item.kind == cc::render::PickKind::Vertex))) {
            int vertex = r.item.kind == cc::render::PickKind::Vertex ? r.item.index : -1;
            std::string object = r.item.object;
            if (vertex < 0 && m_result && m_result->finalState) {
                const std::string bodyId = object.substr(0, object.find('@'));
                if (const cc::doc::Body* b = m_result->finalState->body(bodyId)) {
                    const auto topo = b->topology();
                    double best = 1e300;
                    for (int i = 1; i <= topo->vertices.Extent(); ++i) {
                        const gp_Pnt q = BRep_Tool::Pnt(TopoDS::Vertex(topo->vertices(i)));
                        const int oi = m_viewport->scene().indexOf(object);
                        const QVector3D local(float(q.X()), float(q.Y()), float(q.Z()));
                        const QVector3D world = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].transform.map(local) : local;
                        const double dd = double((world - r.point).lengthSquared());
                        if (dd < best) {
                            best = dd;
                            vertex = i - 1;
                        }
                    }
                }
            }
            if (vertex >= 0) {
                toggleProjectPick({{"body", object}, {"vertices", Json::array({vertex})}}, r.item);
                return;
            }
        }
        const bool edgesOnly = filter == tr("Edges"), facesOnly = filter == tr("Faces");
        const bool takes = r.hit() && ((r.item.kind == cc::render::PickKind::Edge && !facesOnly) ||
                                       (r.item.kind == cc::render::PickKind::Face && !edgesOnly));
        if (!takes) {
            emit status(edgesOnly ? tr("Click edges of a body") : facesOnly ? tr("Click faces of a body") : tr("Click edges or faces of a body"));
            return;
        }
        const int oi = m_viewport->scene().indexOf(r.item.object);
        const auto* mesh = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].mesh.get() : nullptr;
        const size_t mi = size_t(r.item.index);
        const bool edge = r.item.kind == cc::render::PickKind::Edge;
        if (!mesh || (edge ? mi >= mesh->edges.size() : mi >= mesh->faces.size()))
            return;
        const int topo = int(edge ? mesh->edges[mi].topoIndex : mesh->faces[mi].topoIndex);
        Json pj = {{"body", r.item.object}};
        if (edge)
            pj["edges"] = Json::array({topo});
        else
            pj["face"] = topo;
        toggleProjectPick(pj, r.item);
        return;
    }
    if (m_tool == Tool::Chamfer) {
        std::string corner;
        std::array<double, 2> da, db;
        if (h.kind == Kind::Point && cornerDirs(*s, h.id, da, db)) {
            corner = h.id;
        } else if (h.kind == Kind::Curve) {
            const sk::Curve* c = s->curve(h.id);
            if (!c || c->type != sk::CurveType::Line)
                return;
            if (m_cmdLine.empty() || m_cmdLine == h.id || !s->curve(m_cmdLine)) {
                m_cmdLine = h.id;   // the first of the two lines
                emit status(tr("Click the other line at the corner"));
                rebuildOverlay();
                return;
            }
            const sk::Curve* f = s->curve(m_cmdLine);
            m_cmdLine.clear();
            for (const std::string* ea : {&f->a, &f->b})
                for (const std::string* eb : {&c->a, &c->b})
                    if (corner.empty() && *ea == *eb)
                        corner = *ea;
            if (corner.empty() || !cornerDirs(*s, corner, da, db)) {
                emit status(tr("Those two don't meet at a corner"));
                rebuildOverlay();
                return;
            }
        } else {
            emit status(tr("Click a corner, or the two lines that meet there"));
            return;
        }
        auto it = std::find(m_cmdItems.begin(), m_cmdItems.end(), corner);
        if (it != m_cmdItems.end())
            m_cmdItems.erase(it);
        else
            m_cmdItems.push_back(corner);
        updateCommandPanel();
        rebuildOverlay();
        m_cmdD1->setFocus();   // the distance, ready to type
        m_cmdD1->selectAll();
        return;
    }
    if (m_tool == Tool::Text) {
        if (!m_cmdEditText.empty())
            return;
        const Snap sn = snapAt(logical, {});
        m_cmdPivot = sn.point.empty() ? Json::array({sn.u, sn.v}) : Json(sn.point);
        updateCommandPanel();
        rebuildOverlay();
        m_cmdText->setFocus();   // then what it says
        m_cmdText->selectAll();
        return;
    }
    if (isMoveTool(m_tool)) {
        if (f == m_fItems) {
            if ((h.kind != Kind::Curve && h.kind != Kind::Point && h.kind != Kind::Text) || s->isBuiltin(h.id) ||
                h.id == sk::kOrigin)
                return;
            auto it = std::find(m_cmdItems.begin(), m_cmdItems.end(), h.id);
            if (it != m_cmdItems.end())
                m_cmdItems.erase(it);
            else
                m_cmdItems.push_back(h.id);
        } else if (f == m_fCenter || f == m_fOrigin || f == m_fTarget) {
            // A point (snapped to), a circle's centre, or wherever is clicked.
            Json at;
            if (h.kind == Kind::Point) {
                at = h.id;
            } else if (const sk::Curve* c = h.kind == Kind::Curve ? s->curve(h.id) : nullptr; c && !c->center.empty()) {
                at = c->center;
            } else {
                const Snap sn = snapAt(logical, {});
                at = sn.point.empty() ? Json::array({sn.u, sn.v}) : Json(sn.point);
            }
            (f == m_fCenter ? m_cmdPivot : f == m_fOrigin ? m_cmdOrigin : m_cmdTarget) = at;
            if (f == m_fOrigin && m_cmdTarget.is_null())
                m_panel->setActive(m_fTarget);
        }
        updateCommandPanel();
        rebuildOverlay();
        return;
    }
    if (f == m_fItems) {
        if (h.kind != Kind::Curve || s->isBuiltin(h.id))
            return;
        const bool had = std::find(m_cmdItems.begin(), m_cmdItems.end(), h.id) != m_cmdItems.end();
        std::vector<std::string> these{h.id};
        if (m_tool == Tool::Offset && m_cmdChain && m_cmdChain->isChecked())
            these = chainOf(h.id, m_cmdTangent && m_cmdTangent->isChecked() ? ChainMode::Tangent : ChainMode::Connected);
        for (const std::string& id : these) {
            auto it = std::find(m_cmdItems.begin(), m_cmdItems.end(), id);
            if (had && it != m_cmdItems.end())
                m_cmdItems.erase(it);
            else if (!had && it == m_cmdItems.end())
                m_cmdItems.push_back(id);
        }
        if (m_tool == Tool::Offset && !m_cmdItems.empty() && m_cmdD1) {
            m_cmdD1->setFocus();   // the distance, ready to type
            m_cmdD1->selectAll();
        }
    } else if (f == m_fLine || f == m_fLine2 || f == m_fDir) {
        std::string line = h.kind == Kind::Curve ? h.id : nearestAxis(logical);
        const sk::Curve* c = line.empty() ? nullptr : s->curve(line);
        if (!c || c->type != sk::CurveType::Line) {
            emit status(tr("Click a line (or the sketch's X / Y axis)"));
            return;
        }
        if (std::find(m_cmdItems.begin(), m_cmdItems.end(), line) != m_cmdItems.end())
            m_cmdItems.erase(std::find(m_cmdItems.begin(), m_cmdItems.end(), line));
        (f == m_fLine ? m_cmdLine : f == m_fLine2 ? m_cmdLine2 : m_cmdDir) = line;
        next();
    } else if (f == m_fCenter) {
        std::string p;
        if (h.kind == Kind::Point)
            p = h.id;
        else if (h.kind == Kind::Curve)
            if (const sk::Curve* c = s->curve(h.id); c && !c->center.empty())
                p = c->center;   // a circle or arc: its centre
        if (p.empty()) {
            emit status(tr("Click a point, or a circle or arc for its centre"));
            return;
        }
        m_cmdCenter = p;
    }
    updateCommandPanel();
    rebuildOverlay();
}

void SketchEditor::commandOk()
{
    if (!m_panel)
        return;
    Json items = Json::array();
    for (const std::string& id : m_cmdItems)
        items.push_back(id);
    if (m_tool == Tool::Project || m_tool == Tool::Intersect) {
        const bool intersect = m_tool == Tool::Intersect;
        if (m_projPicks.empty()) {
            emit status(intersect ? tr("Click the bodies or faces to intersect with the sketch plane")
                                  : tr("Click the edges or faces to project"));
            return;
        }
        Json all = Json::array();
        for (Json pj : m_projPicks) {
            if (m_cmdProjLink && !m_cmdProjLink->isChecked())
                pj["linked"] = false;   // (taken once: plain fixed curves)
            if (m_cmdProjConstruction && m_cmdProjConstruction->isChecked())
                pj["construction"] = true;
            all.push_back(pj);
        }
        if (apply({{"add", {{"projections", all}}}}, intersect ? tr("Intersect") : tr("Project")))
            setTool(Tool::Select);
        return;
    }
    if (items.empty() && m_tool != Tool::Text) {   // (Text places itself)
        emit status(tr("Select the curves first"));
        m_panel->setActive(m_fItems);
        return;
    }
    bool ok = false;
    if (m_tool == Tool::Chamfer) {
        if (m_cmdItems.empty()) {
            emit status(tr("Click the corners to chamfer"));
            return;
        }
        const int type = m_cmdChamferType->currentIndex();
        const QString t1 = withUnit(m_cmdD1->text(), "mm"), t2 = withUnit(m_cmdD2->text(), "mm"),
                      ta = withUnit(m_cmdA->text(), "deg");
        Json makes = Json::array();
        for (const std::string& corner : m_cmdItems) {
            Json t = {{"type", "chamfer"}, {"point", corner}, {"distance", t1.toStdString()},
                      {"distance_guess", evaluate(t1, 2.0, cc::doc::UnitKind::Length)}};
            if (type == 1) {
                t["distance2"] = t2.toStdString();
                t["distance2_guess"] = evaluate(t2, 2.0, cc::doc::UnitKind::Length);
            } else if (type == 2) {
                t["angle"] = ta.toStdString();
                t["angle_guess"] = evaluate(ta, kPi / 4, cc::doc::UnitKind::Angle);
            }
            makes.push_back(t);
        }
        ok = apply({{"make", makes}}, tr("Chamfer"));
    } else if (m_tool == Tool::Text) {
        const QString text = m_cmdText->text();
        if (text.trimmed().isEmpty()) {
            emit status(tr("Type the text"));
            return;
        }
        Json item = {{"text", text.toStdString()},
                     {"height", valueText(m_cmdHeight->text().trimmed().isEmpty() ? "5 mm" : m_cmdHeight->text(), "mm",
                                          cc::doc::UnitKind::Length)
                                    .toStdString()},
                     {"font", m_cmdFont->currentText().toStdString()},
                     {"bold", m_cmdBold->isChecked()},
                     {"italic", m_cmdItalic->isChecked()}};
        const QString angle = withUnit(m_cmdA->text().trimmed().isEmpty() ? "0" : m_cmdA->text(), "deg");
        item["angle"] = angle.toStdString();
        if (!m_cmdEditText.empty()) {
            ok = apply({{"patch", {{m_cmdEditText, item}}}}, tr("Edit text"));
        } else {
            if (m_cmdPivot.is_null()) {
                emit status(tr("Click where the text goes"));
                return;
            }
            Json add = {{"points", Json::object()}};
            std::string at;
            if (m_cmdPivot.is_string()) {
                at = m_cmdPivot.get<std::string>();
            } else {
                at = "$p";
                add["points"]["$p"] = m_cmdPivot;
            }
            item["id"] = "$t";
            item["at"] = at;
            // Its construction box (Fusion's): four corners the solver holds to the letters, lines between them, to
            // dimension; it goes with the text.
            double au = 0, av = 0;
            if (commandPointAt(m_cmdPivot, au, av)) {
                Json corners = Json::array();
                add["curves"] = Json::array();
                for (int k = 0; k < 4; ++k) {
                    const std::string c = "$tb" + std::to_string(k);
                    add["points"][c] = Json::array({au + (k == 1 || k == 2 ? 10.0 : 0.0), av + (k >= 2 ? 5.0 : 0.0)});
                    corners.push_back(c);
                }
                for (int k = 0; k < 4; ++k)
                    add["curves"].push_back({{"id", "$tl" + std::to_string(k)}, {"type", "line"}, {"p0", corners[size_t(k)]},
                                             {"p1", corners[size_t((k + 1) % 4)]}, {"construction", true}});
                item["box_points"] = corners;
            }
            add["texts"] = Json::array({item});
            ok = apply({{"add", add}}, tr("Text"));
        }
    } else if (isMoveTool(m_tool)) {
        Json tool;
        if (!commandTransform(tool, nullptr)) {
            emit status(m_cmdMoveType && m_cmdMoveType->currentIndex() == 3 ? tr("Pick the origin and target points")
                                                                             : tr("Give the values"));
            return;
        }
        tool["items"] = items;
        const bool copy = m_cmdCopy && m_cmdCopy->isChecked();
        ok = make(tool, m_tool == Tool::Scale ? tr("Sketch scale") : copy ? tr("Copy") : tr("Move"));
    } else if (m_tool == Tool::Offset) {
        QString text = m_cmdD1->text().trimmed();
        if (text.isEmpty())
            text = QStringLiteral("2 mm");
        text = withUnit(text, "mm");
        const double v = evaluate(text, 0, cc::doc::UnitKind::Length);
        if (!(std::abs(v) > 1e-9)) {
            emit status(tr("Give the offset a distance"));
            return;
        }
        const bool flip = m_cmdFlip1->isChecked() != (v < 0);
        if (v < 0)
            text = QStringLiteral("-(%1)").arg(text);   // the parameter holds the distance; flip the side
        ok = make({{"type", "offset"}, {"items", items}, {"distance", text.toStdString()},
                   {"distance_guess", std::abs(v)}, {"flip", flip}},
                  tr("Offset"));
    } else if (m_tool == Tool::Mirror) {
        const bool second = m_cmdSecond->isChecked();
        if (m_cmdLine.empty() || (second && m_cmdLine2.empty())) {
            emit status(tr("Pick the mirror line"));
            m_panel->setActive(m_cmdLine.empty() ? m_fLine : m_fLine2);
            return;
        }
        const bool tie = m_cmdTie->isChecked();
        m_doc->beginTransaction("Mirror");   // both mirrors: one undo step
        Json made;
        ok = make({{"type", "mirror"}, {"items", items}, {"line", m_cmdLine}, {"constrain", tie}}, tr("Mirror"), &made);
        if (ok && second) {
            // About the second line too: the originals and their first mirror (four-fold).
            Json all = items;
            for (const Json& c : made.value("curves", Json::array()))
                all.push_back(c);
            ok = make({{"type", "mirror"}, {"items", all}, {"line", m_cmdLine2}, {"constrain", tie}}, tr("Mirror"));
        }
        m_doc->commitTransaction();
    } else if (m_tool == Tool::CircularPattern) {
        if (m_cmdCenter.empty()) {
            emit status(tr("Pick the centre point"));
            m_panel->setActive(m_fCenter);
            return;
        }
        const QString angle = circularAngle();
        ok = make({{"type", "circular_pattern"}, {"items", items}, {"center", m_cmdCenter}, {"count", m_cmdN1->value()},
                   {"angle", angle.toStdString()}, {"angle_guess", evaluate(angle, 2 * kPi, cc::doc::UnitKind::Angle)}},
                  tr("Circular pattern"));
    } else if (m_tool == Tool::RectangularPattern) {
        if (m_cmdN1->value() * m_cmdN2->value() < 2) {
            emit status(tr("A pattern needs 2 or more copies"));
            return;
        }
        QString s1 = spacingOf(m_cmdD1, m_cmdFlip1, m_cmdN1->value()), s2 = spacingOf(m_cmdD2, m_cmdFlip2, m_cmdN2->value());
        int n1 = m_cmdN1->value(), n2 = m_cmdN2->value();
        std::string dir = m_cmdDir.empty() || m_cmdDir == sk::kAxisX ? std::string("X") : m_cmdDir;
        if (m_cmdDir == sk::kAxisY) {
            // Along Y: the same grid laid out from X (across X is +Y; across Y is -X).
            dir = "X";
            std::swap(n1, n2);
            const QString a = s1;
            s1 = QStringLiteral("-(%1)").arg(s2);
            s2 = a;
        }
        ok = make({{"type", "rectangular_pattern"},
                   {"items", items},
                   {"count", Json::array({n1, n2})},
                   {"spacing", Json::array({s1.toStdString(), s2.toStdString()})},
                   {"spacing_guess", Json::array({evaluate(s1, 10), evaluate(s2, 10)})},
                   {"direction", dir}},
                  tr("Rectangular pattern"));
    }
    if (ok)
        setTool(Tool::Select);   // closes the dialog
}

bool SketchEditor::cornerDirs(const sk::Sketch& s, const std::string& corner, std::array<double, 2>& a,
                              std::array<double, 2>& b, double* shortest) const
{
    const sk::Point* p = s.point(corner);
    if (!p)
        return false;
    std::vector<std::array<double, 2>> dirs;
    double sh = 1e300;
    int curves = 0;
    for (const sk::Curve& c : s.curves) {
        if (s.isBuiltin(c.id) || c.construction)
            continue;
        const bool here = c.a == corner || c.b == corner;
        if (!here)
            continue;
        ++curves;
        if (c.type != sk::CurveType::Line)
            continue;
        const sk::Point* q = s.point(c.a == corner ? c.b : c.a);
        const double l = q ? std::hypot(q->x - p->x, q->y - p->y) : 0;
        if (l > 1e-9) {
            dirs.push_back({(q->x - p->x) / l, (q->y - p->y) / l});
            sh = std::min(sh, l);
        }
    }
    if (curves != 2 || dirs.size() != 2)
        return false;
    a = dirs[0];
    b = dirs[1];
    if (shortest)
        *shortest = sh;
    return true;
}

std::vector<std::string> SketchEditor::similarCorners(const std::string& corner) const
{
    // The other line-line corners of its shape (the curves joined to it) with the same angle and,
    // in a closed shape, the same kind: outside (the region inside the angle) or inside.
    std::vector<std::string> out;
    const sk::Sketch* s = shown();
    std::array<double, 2> a, b;
    if (!s || !cornerDirs(*s, corner, a, b))
        return out;
    const double angle = std::acos(std::clamp(a[0] * b[0] + a[1] * b[1], -1.0, 1.0));
    // Start on one of the same two sides used by cornerDirs, never a center rectangle's diagonal.
    std::string seed;
    for (const sk::Curve& c : s->curves)
        if (!c.construction && !s->isBuiltin(c.id) && (c.a == corner || c.b == corner)) {
            seed = c.id;
            break;
        }
    const auto shape = chainOf(seed, ChainMode::Profile);
    std::set<std::string> ids(shape.begin(), shape.end());
    // Inside the shape (even-odd, its curves sampled): for the kind of a corner.
    std::vector<std::array<double, 4>> segs;
    for (const std::string& id : shape)
        if (const sk::Curve* c = s->curve(id))
            try {
                const auto pts = sk::sampleCurve(*s, *c, 48);
                for (size_t i = 1; i < pts.size(); ++i)
                    segs.push_back({pts[i - 1][0], pts[i - 1][1], pts[i][0], pts[i][1]});
            } catch (const std::exception&) {
            }
    auto inside = [&](double x, double y) {
        bool in = false;
        for (const auto& g : segs)
            if ((g[1] > y) != (g[3] > y) && x < g[0] + (y - g[1]) * (g[2] - g[0]) / (g[3] - g[1]))
                in = !in;
        return in;
    };
    // Closed: every end of the shape's curves is shared.
    std::map<std::string, int> ends;
    for (const std::string& id : shape)
        if (const sk::Curve* c = s->curve(id)) {
            ++ends[c->a];
            ++ends[c->b];
        }
    bool closed = true;
    for (const auto& [k, n] : ends)
        closed = closed && n == 2;
    auto kind = [&](const std::string& q, const std::array<double, 2>& u, const std::array<double, 2>& w) {
        if (!closed)
            return 0;
        const sk::Point* pt = s->point(q);
        const double mx = u[0] + w[0], my = u[1] + w[1], ml = std::hypot(mx, my);
        if (!pt || ml < 1e-9)
            return 0;
        const double eps = 1e-3 * std::max(1.0, std::hypot(pt->x, pt->y));
        return inside(pt->x + mx / ml * eps, pt->y + my / ml * eps) ? 1 : -1;
    };
    const int k0 = kind(corner, a, b);
    std::set<std::string> seen{corner};
    for (const std::string& id : shape)
        if (const sk::Curve* c = s->curve(id))
            for (const std::string& q : {c->a, c->b}) {
                if (seen.count(q))
                    continue;
                seen.insert(q);
                std::array<double, 2> u, w;
                if (!cornerDirs(*s, q, u, w))
                    continue;
                bool inShape = true;
                for (const sk::Curve& o : s->curves)
                    if ((o.a == q || o.b == q) && !s->isBuiltin(o.id) && !o.construction)
                        inShape = inShape && ids.count(o.id);
                const double ang = std::acos(std::clamp(u[0] * w[0] + u[1] * w[1], -1.0, 1.0));
                if (inShape && std::abs(ang - angle) < 1e-4 && kind(q, u, w) == k0)
                    out.push_back(q);
            }
    return out;
}

double SketchEditor::filletGuess(const std::string& corner) const
{
    // A round number about a fifth of the shorter line at the corner, small enough to fit the
    // angle between them.
    const sk::Sketch* s = shown();
    std::array<double, 2> a, b;
    double shortest;
    if (!s || !cornerDirs(*s, corner, a, b, &shortest))
        return 2;
    const double cosA = std::clamp(a[0] * b[0] + a[1] * b[1], -1.0, 1.0);
    const double half = std::acos(cosA) / 2;
    // The arc's tangent points sit r / tan(half) from the corner: keep them within 40% of the line.
    double r = 0.2 * shortest;
    if (half > 1e-3)
        r = std::min(r, 0.4 * shortest * std::tan(half));
    if (!(r > 0))
        return 2;
    const double e = std::pow(10.0, std::floor(std::log10(r)));
    double nice = e;
    for (double m : {1.0, 2.0, 2.5, 5.0})
        if (m * e <= r)
            nice = m * e;
    return nice;
}

std::string SketchEditor::nearestAxis(QPointF logical) const
{
    double u, v;
    if (!toSketch(logical, u, v))
        return {};
    const double reach = kCurvePx * pixelSize(logical);
    if (std::abs(v) < reach && std::abs(v) <= std::abs(u))
        return sk::kAxisX;
    if (std::abs(u) < reach)
        return sk::kAxisY;
    return {};
}

void SketchEditor::pickClick(const Hit& h, QPointF logical)
{
    const sk::Sketch* s = shown();
    if (!s)
        return;
    double u, v;
    toSketch(logical, u, v);
    switch (m_tool) {
    case Tool::Fillet: {
        // The corner: clicked, or where the two lines clicked meet.
        std::string point;
        if (h.kind == Kind::Point) {
            point = h.id;
        } else if (h.kind == Kind::Curve) {
            const sk::Curve* c = s->curve(h.id);
            if (!c || c->a.empty() || c->b.empty()) {
                emit status(tr("Click the corner, or the two curves that meet there"));
                return;
            }
            if (m_filletFirst.empty() || m_filletFirst == h.id || !s->curve(m_filletFirst)) {
                m_filletFirst = h.id;
                emit status(tr("Click the other curve at the corner"));
                rebuildOverlay();
                return;
            }
            const sk::Curve* f = s->curve(m_filletFirst);
            m_filletFirst.clear();
            for (const std::string* ea : {&f->a, &f->b})
                for (const std::string* eb : {&c->a, &c->b})
                    if (point.empty() && *ea == *eb)
                        point = *ea;
            if (point.empty()) {
                emit status(tr("Those two don't meet at a corner"));
                rebuildOverlay();
                return;
            }
        } else {
            emit status(tr("Click the corner, or the two curves that meet there"));
            return;
        }
        // As Fusion: a radius that fits, drawn at once, its value selected to type over.
        const double r = filletGuess(point);
        m_filletPreview = FilletPreview{point, r, similarCorners(point), {}};
        rebuildOverlay();
        QPointF at = logical;
        if (const sk::Point* p = s->point(point)) {
            QPointF px;
            if (m_viewport->view()->toPixels(toWorld(p->x, p->y), px))
                at = px + QPointF(0, -30);
        }
        askValue(
            QString::number(r, 'g', 4) + " mm", at,
            [this, point](const QString& text) {
                Json points = Json::array({point});
                if (m_filletPreview)
                    for (const std::string& q : m_filletPreview->on)
                        points.push_back(q);
                m_filletPreview.reset();
                Json tool = {{"type", "fillet"}, {"radius", text.toStdString()}, {"radius_guess", evaluate(text, 1.0)}};
                if (points.size() > 1)
                    tool["points"] = points;   // one radius, the rest held equal
                else
                    tool["point"] = point;
                make(tool, points.size() > 1 ? tr("Fillet corners") : tr("Fillet"));
                rebuildOverlay();
            },
            [this] {
                m_filletPreview.reset();
                rebuildOverlay();
            });
        // The arc follows what is typed.
        QObject::connect(m_editor, &QLineEdit::textChanged, this, [this](const QString& text) {
            if (!m_filletPreview)
                return;
            const double r = evaluate(text, -1, cc::doc::UnitKind::Length);
            if (r > 0) {
                m_filletPreview->radius = r;
                rebuildOverlay();
            }
        });
        return;
    }
    case Tool::Trim:
        if (h.kind == Kind::Curve)
            make({{"type", "trim"}, {"curve", h.id}, {"at", Json::array({h.u, h.v})}}, tr("Trim"));
        return;
    case Tool::Extend:
        if (h.kind == Kind::Curve)
            make({{"type", "extend"}, {"curve", h.id}, {"at", Json::array({h.u, h.v})}}, tr("Extend"));
        return;
    case Tool::Break:
        if (h.kind == Kind::Curve)
            make({{"type", "break"}, {"curve", h.id}, {"at", Json::array({h.u, h.v})}}, tr("Break"));
        return;
    case Tool::TangentCircle2: {
        // Two lines, then its radius; it sits in the corner the second was picked towards.
        const sk::Curve* c = h.kind == Kind::Curve ? s->curve(h.id) : nullptr;
        if (!c || c->type != sk::CurveType::Line) {
            emit status(tr("Pick two lines for the circle to touch"));
            return;
        }
        m_picks.push_back(h);
        if (m_picks.size() < 2) {
            emit status(tr("Pick the other line"));
            return;
        }
        Json curves = Json::array({m_picks[0].id, m_picks[1].id});
        // In the corner the two picked pieces make: the picks' sum less where the lines cross.
        Json at = Json::array({(m_picks[0].u + u) / 2, (m_picks[0].v + v) / 2});
        {
            const sk::Curve* l0 = s->curve(m_picks[0].id);
            const sk::Point *a0 = s->point(l0->a), *b0 = s->point(l0->b), *a1 = s->point(c->a), *b1 = s->point(c->b);
            const double d1x = b0->x - a0->x, d1y = b0->y - a0->y, d2x = b1->x - a1->x, d2y = b1->y - a1->y;
            const double den = d1x * d2y - d1y * d2x;
            if (std::abs(den) > 1e-12) {
                const double t = ((a1->x - a0->x) * d2y - (a1->y - a0->y) * d2x) / den;
                const double xx = a0->x + d1x * t, xy = a0->y + d1y * t;
                at = Json::array({m_picks[0].u + u - xx, m_picks[0].v + v - xy});
            }
        }
        m_picks.clear();
        askValue("5 mm", logical, [this, curves, at](const QString& text) {
            make({{"type", "tangent_circle"}, {"curves", curves}, {"at", at}, {"radius", text.toStdString()},
                  {"radius_guess", evaluate(withUnit(text, "mm"), 5, cc::doc::UnitKind::Length)}},
                 tr("Tangent circle"));
        });
        return;
    }
    case Tool::TangentCircle: {
        // Three lines, circles or arcs, picked one by one (where they're picked says where it goes).
        const sk::Curve* c = h.kind == Kind::Curve ? s->curve(h.id) : nullptr;
        if (!c || (c->type != sk::CurveType::Line && c->type != sk::CurveType::Circle && c->type != sk::CurveType::Arc)) {
            emit status(tr("Pick three lines, circles or arcs for the circle to touch"));
            return;
        }
        m_picks.push_back(h);
        if (m_picks.size() < 3) {
            emit status(tr("Pick %n more line(s)", nullptr, int(3 - m_picks.size())));
            return;
        }
        Json curves = Json::array();
        bool lines = true;
        double ax = 0, ay = 0;
        for (const Hit& p : m_picks) {
            curves.push_back(p.id);
            const sk::Curve* pc = s->curve(p.id);
            lines = lines && pc && pc->type == sk::CurveType::Line;
            ax += p.u / 3;
            ay += p.v / 3;
        }
        m_picks.clear();
        Json tool = {{"type", "tangent_circle"}, {"curves", curves}};
        if (!lines)
            tool["at"] = Json::array({ax, ay});   // amid the picks: its side of each
        make(tool, tr("Tangent circle"));
        return;
    }
    case Tool::Chamfer:
        commandPick(h, logical);
        return;
    case Tool::Intersect:   // (its panel: bodies or faces, previewed, OK)
        commandPick(h, logical);
        return;
    case Tool::CircularPattern:
    case Tool::RectangularPattern:
    case Tool::Offset:
    case Tool::Move:
    case Tool::Copy:
    case Tool::Rotate:
    case Tool::Scale:
    case Tool::Text:
        commandPick(h, logical);
        return;
    case Tool::Project:
        commandPick(h, logical);
        return;
    case Tool::Mirror:
        commandPick(h, logical);
        return;
    case Tool::TangentArc: {
        // The end of a line or an arc to start from: clicked, or the end of the one clicked
        // nearer the click (Fusion's: from the curve's end).
        std::string endId;
        std::string fromCurve;
        if (h.kind == Kind::Point) {
            endId = h.id;
        } else if (const sk::Curve* c = h.kind == Kind::Curve ? s->curve(h.id) : nullptr;
                   c && (c->type == sk::CurveType::Line || c->type == sk::CurveType::Arc) && !s->isBuiltin(c->id)) {
            const sk::Point *a = s->point(c->a), *b = s->point(c->b);
            if (a && b) {
                endId = std::hypot(a->x - u, a->y - v) <= std::hypot(b->x - u, b->y - v) ? c->a : c->b;
                fromCurve = c->id;
            }
        }
        if (endId.empty()) {
            emit status(tr("Click the end of a line or arc"));
            return;
        }
        const sk::Point* ep = s->point(endId);
        for (const sk::Curve& c : s->curves)
            if ((c.type == sk::CurveType::Line || c.type == sk::CurveType::Arc) && (c.a == endId || c.b == endId) &&
                !s->isBuiltin(c.id) && (fromCurve.empty() || c.id == fromCurve)) {
                m_tangentFrom = c.id;
                m_tangentAt = endId;
                m_clicks = {Snap{ep ? ep->x : h.u, ep ? ep->y : h.v, endId, {}}};
                m_chainIgnore = {endId};
                emit status(tr("Click where the arc ends"));
                return;
            }
        emit status(tr("That point isn't the end of a line or arc"));
        return;
    }
    default: return;
    }
}

// ---- Dimensions ---------------------------------------------------------------------------

void SketchEditor::askValue(const QString& initial, QPointF logical, std::function<void(const QString&)> done,
                            std::function<void()> cancel, const QString& error)
{
    if (!m_editor) {
        // Parented to the window (a popup with no parent cannot be shown on Wayland).
        m_editor = new QLineEdit(m_viewport->window());
        m_editor->setWindowFlags(Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
        m_editor->setAlignment(Qt::AlignCenter);
        m_editor->installEventFilter(this);   // clicks on dimensions put their parameters in
        m_editor->setMouseTracking(true);     // (its moves: the cursor by what's under it)
    }
    // As Fusion's (theme.md 7): a small clean box framed in the accent, its value selected in the accent at 25% (typing
    // replaces it), the text in the text's own colour; red framed when its value won't do.
    const QColor sel = theme::withAlpha(theme::pal().accentFill, 0.25);
    m_editor->setStyleSheet(QStringLiteral(
        "QLineEdit { background: %1; color: %2; border: 1.5px solid %3; border-radius: 3px;"
        " padding: 3px 8px; font-size: %6px; selection-background-color: rgba(%4, %5); selection-color: %2; }")
                                .arg(theme::pal().field.name(), theme::pal().text.name(),
                                     error.isEmpty() ? theme::pal().accent.name() : theme::pal().danger.name(),
                                     QStringLiteral("%1, %2, %3").arg(sel.red()).arg(sel.green()).arg(sel.blue()),
                                     QString::number(sel.alpha()), QString::number(theme::pal().dimFontPx)));
    m_editor->setToolTip(error);
    if (!error.isEmpty())
        emit status(error);
    // What the last value box was connected to here (its Enter, what typing previews), and nothing else: a blanket
    // disconnect() took Qt's own link from its destroyed() to the style sheet cache too, so once the box was deleted the
    // cache kept it, and the next theme change (qApp->setStyleSheet repolishes the cache) crashed on it.
    QObject::disconnect(m_editor, nullptr, this, nullptr);
    // The box takes the mouse: the press that opened it (a double-click's) is over here, or
    // the next move would drag what it was on (the dimension stuck to the cursor).
    m_pressed = false;
    m_editorCancel = std::move(cancel);
    m_editorAccepted = false;
    m_editor->setText(initial);
    {
        QFont f = m_editor->font();
        f.setPointSize(10);
        const int w = std::max(64, QFontMetrics(f).horizontalAdvance(initial) + 34);
        m_editor->setFixedWidth(w);
        m_editor->adjustSize();
        m_editor->move(m_viewport->view()->mapToGlobal(logical.toPoint()) - QPoint(w / 2, m_editor->height() / 2));
    }
    m_editor->selectAll();
    QObject::connect(m_editor, &QLineEdit::returnPressed, this, [this, done] {
        const QString text = m_editor->text().trimmed();
        m_editorAccepted = true;
        m_editorCancel = {};
        m_editor->hide();
        if (!text.isEmpty())
            done(text);
    });
    m_editor->show();
    m_editor->setFocus();
}

// The magic angle's arrows (SolidWorks'): from the line's end along +X, +Y, -X, -Y of the sketch, kMagicGap px out to
// kMagicLen px; the one within 7 px of the cursor.
int SketchEditor::magicArrowAt(QPointF logical) const
{
    const sk::Sketch* s = shown();
    const sk::Point* p = s && !m_magicPoint.empty() && m_magicDir < 0 ? s->point(m_magicPoint) : nullptr;
    if (!p)
        return -1;
    const auto* view = m_viewport->view();
    QPointF c;
    if (!view->toPixels(toWorld(p->x, p->y), c))
        return -1;
    int best = -1;
    double bestD = 7.0;
    for (int k = 0; k < 4; ++k) {
        QPointF e;
        if (!view->toPixels(toWorld(p->x + kMagicDirs[k][0], p->y + kMagicDirs[k][1]), e))
            continue;
        QPointF d = e - c;
        const double l = std::hypot(d.x(), d.y());
        if (l < 1e-9)
            continue;
        d /= l;
        const QPointF q = logical - c;
        const double t = q.x() * d.x() + q.y() * d.y();
        if (t < kMagicGap - 4 || t > kMagicLen + 6)
            continue;
        const double off = std::abs(q.x() * d.y() - q.y() * d.x());
        if (off < bestD) {
            bestD = off;
            best = k;
        }
    }
    return best;
}

void SketchEditor::dimensionPick(const Hit& h, QPointF logical)
{
    if (!m_magicPoint.empty() && m_magicDir < 0) {
        // The magic angle's arrows are up: one clicked is the direction the line's angle is measured from (the label then
        // follows the cursor, a click places it); anything else and they go, the click starting afresh.
        const int k = magicArrowAt(logical);
        if (k >= 0 && !m_picks.empty()) {
            m_magicDir = k;
            m_picks.resize(1);
            m_picks.push_back(Hit{Kind::Curve, k % 2 == 0 ? sk::kAxisX : sk::kAxisY, 0, 0});
            emit status(tr("Click to place the angle"));
            rebuildOverlay();
            return;
        }
        m_magicPoint.clear();
        m_dimOptions = {};
        m_picks.clear();
    }
    if (!m_magicPoint.empty() && m_magicDir >= 0 && h.kind != Kind::Dimension) {
        placeDimension(logical);   // the magic angle's label: wherever it's clicked
        return;
    }
    if (m_picks.empty()) {
        m_magicPoint.clear();
        m_magicDir = -1;
    }
    if (m_picks.size() >= 2) {
        placeDimension(logical);
        return;
    }
    if (h.kind == Kind::Dimension) {
        editDimension(h.id, logical);
        return;
    }
    if (h.kind == Kind::None) {
        if (!m_picks.empty())
            placeDimension(logical);
        return;
    }
    if (h.kind == Kind::Text) {
        m_dimOptions = {};
        m_picks.clear();
        editText(h.id, logical, true);   // a text's dimension is its height
        return;
    }
    if (!m_picks.empty() && m_picks.front().id == h.id)
        return;
    stageSupport(h);
    m_picks.push_back(h);
    const sk::Sketch* s = pickGeometry();
    // A line and one of its own ends (either order): SolidWorks' magic angle, four arrows at that end.
    if (m_picks.size() == 2 && s) {
        for (int k = 0; k < 2; ++k) {
            const Hit &a = m_picks[size_t(k)], &b = m_picks[size_t(1 - k)];
            const sk::Curve* c = a.kind == Kind::Curve ? s->curve(a.id) : nullptr;
            if (c && c->type == sk::CurveType::Line && b.kind == Kind::Point && (b.id == c->a || b.id == c->b)) {
                const Hit line = a;
                m_magicPoint = b.id;
                m_magicDir = -1;
                m_picks = {line};
                emit status(tr("Click an arrow: the line's angle from that direction"));
                rebuildOverlay();
                return;
            }
        }
    }
    // One curve that measures by itself, or two things: now place the label.
    if (m_picks.size() == 1) {
        if (h.kind == Kind::Curve) {
            const sk::Curve* c = s->curve(h.id);
            const bool waits = c && (c->type == sk::CurveType::Line || c->type == sk::CurveType::Spline ||
                                     c->type == sk::CurveType::FitSpline);
            if (c && !waits) {
                emit status(tr("Click to place the dimension"));   // it follows the cursor
                rebuildOverlay();
                return;
            }
        }
        emit status(tr("Pick a second item, or click to place the dimension"));
        rebuildOverlay();
        return;
    }
    emit status(tr("Click to place the dimension"));
    rebuildOverlay();
}

void SketchEditor::placeDimension(QPointF logical)
{
    const sk::Sketch* s = pickGeometry();
    if (!s || m_picks.empty())
        return;
    double u, v;
    toSketch(logical, u, v);
    Json dim;
    sk::Dimension probe;
    if (!buildDimension(u, v, dim, probe)) {
        // A near miss while picking the second item must not discard
        // the first point (or a spline that also needs a second pick).
        m_picks.resize(1);
        emit status(tr("Pick a second item to dimension"));
        rebuildOverlay();
        return;
    }
    double value = 0;
    try {
        value = sk::measure(*s, probe);
    } catch (const std::exception&) {
        m_picks.resize(1);
        emit status(tr("Those items cannot be measured together. Pick a different target."));
        rebuildOverlay();
        return;
    }
    const bool angle = dim["type"] == "angle";
    const QString initial = angle ? QString::number(value * 180 / kPi, 'f', 2) + " deg"
                          : dim["type"] == "rho" ? QString::number(value, 'f', 3)
                                                 : units::format(value, units::length(*m_doc->definition()));
    const QString current = initial;
    m_dimOptions = {};
    m_picks.clear();
    m_magicPoint.clear();
    m_magicDir = -1;
    if (overConstrains(probe)) {
        // It would over-constrain: a driven (reference) dimension, placed at once (as it showed,
        // red, while placing it).
        dim["value"] = current.toStdString();
        apply({{"add", {{"dimensions", Json::array({dim})}}}, {"redundant", "driven"}}, tr("Dimension"));
        rebuildOverlay();
        // Said, or a value typed next goes nowhere and it looks broken.
        emit status(tr("The sketch already determines that size, so it was added as a driven (reference) dimension, in "
                       "brackets: it can't be typed. To change it, change the dimension or constraint that sets it"));
        return;
    }
    // Placed: it stays drawn where it was put while its value is typed.
    m_pendingDim = probe;
    m_pendingU = u;
    m_pendingV = v;
    const bool rho = dim["type"] == "rho";
    const char* unit = angle ? "deg" : rho ? "" : "mm";
    const cc::doc::UnitKind kind = angle ? cc::doc::UnitKind::Angle : rho ? cc::doc::UnitKind::Unitless
                                                                          : cc::doc::UnitKind::Length;
    // Enter: the typed value (a value that doesn't take keeps the box open, saying why). Esc or a
    // click away: the dimension as it measures now (nothing moves).
    auto commit = std::make_shared<std::function<void(const QString&)>>();
    auto keep = [this, dim, current] {
        m_pendingDim.reset();
        Json k = dim;
        k["value"] = current.toStdString();
        apply({{"add", {{"dimensions", Json::array({k})}}}, {"redundant", "driven"}}, tr("Dimension"));
        rebuildOverlay();
    };
    const bool scaleAll = !m_pickGeometry && kind == cc::doc::UnitKind::Length && value > 1e-9 && scalesAll();
    *commit = [this, dim, unit, kind, logical, commit, keep, probe, scaleAll, value](const QString& text) mutable {
        m_doc->beginTransaction("Dimension");   // with the parameter it names, one undo step
        Json k = dim;
        k["value"] = valueText(text, unit, kind).toStdString();
        // The sketch's first dimension (Fusion): everything scaled about the origin to it, the
        // view with it, so the drawing keeps its look and just gets its size.
        double factor = 1.0;
        if (scaleAll) {
            const double want = evaluate(QString::fromStdString(k["value"].get<std::string>()), -1, kind);
            if (want > 1e-9 && std::abs(want / value - 1) > 1e-9) {
                factor = want / value;
                Json items = Json::array();
                for (const Json& c : m_data.value("curves", Json::array()))
                    items.push_back(c["id"]);
                const Json pts = m_data.value("points", Json::object());
                for (auto it = pts.begin(); it != pts.end(); ++it)
                    items.push_back(it.key());
                for (const Json& tx : m_data.value("texts", Json::array()))
                    items.push_back(tx["id"]);
                if (!make({{"type", "transform"}, {"items", items}, {"scale", factor}, {"center", Json::array({0, 0})}},
                          tr("Dimension")))
                    factor = 1.0;
            }
        }
        // Determined dimensions are handled before opening the editor. Once
        // a value is entered, keep the editor open if it cannot drive.
        const bool ok = apply({{"add", {{"dimensions", Json::array({k})}}}, {"redundant", "error"}}, tr("Dimension"));
        // A refused value must undo its preparatory scale as well.
        if (ok)
            m_doc->commitTransaction();
        else
            m_doc->abortTransaction();
        if (ok && factor != 1.0) {
            cc::render::Camera goal = m_viewport->camera();
            goal.scaleAbout(toWorld(0, 0), float(factor));
            m_viewport->flyTo(goal);
        }
        if (ok) {
            m_pendingDim.reset();
            rebuildOverlay();
            return;
        }
        m_pendingDim = probe;
        askValue(text, logical, *commit, keep, m_lastError);
    };
    askValue(initial, logical, *commit, keep);
    rebuildOverlay();
}

// The solver can orient a length or a span between two positions. A
// perpendicular distance to a line only has that choice in midpoint mode.
static bool canOrientDistance(const sk::Sketch& s, const sk::Dimension& d)
{
    if (d.type != sk::DimensionType::Distance || d.doubled)
        return false;
    if (d.refs.size() == 1 || d.midpoint)
        return true;
    if (d.refs.size() != 2)
        return false;
    auto position = [&](const std::string& id) {
        const auto* c = s.curve(id);
        return c && d.edge && !c->center.empty() ? s.point(c->center) : s.point(id);
    };
    const auto *a = position(d.refs[0]), *b = position(d.refs[1]);
    // Concentric rims measure a radial gap.
    return a && b && (!d.edge || std::hypot(b->x - a->x, b->y - a->y) >= 1e-7);
}

bool SketchEditor::buildDimension(double u, double v, Json& dim, sk::Dimension& probe) const
{
    const sk::Sketch* s = pickGeometry();
    if (!s || m_picks.empty())
        return false;
    dim = {{"id", "$k"}, {"at", Json::array({u, v})}};
    const Hit& a = m_picks[0];
    probe = sk::Dimension{};
    if (m_tool == Tool::PathLength) {
        probe.type = sk::DimensionType::PathLength;
        for (const auto& pick : m_picks) {
            if (!s->curve(pick.id))
                return false;
            probe.refs.push_back(pick.id);
        }
        dim["type"] = "path_length";
        dim["refs"] = probe.refs;
        return true;
    }
    if (!m_magicPoint.empty()) {
        // The magic angle: the line's angle from the arrow's direction, read from the end the arrows stood at (the ray
        // along the line away from it), 0..180; the other ref the sketch's X or Y axis, the reading picked by the flip
        // (the solver's: from the line's own direction a -> b to the axis', reversed for |flip| 2, signed).
        const sk::Curve* c = s->curve(a.id);
        const sk::Point* at = s->point(m_magicPoint);
        if (m_magicDir < 0 || m_picks.size() != 2 || !c || c->type != sk::CurveType::Line || !at)
            return false;
        const sk::Point *pa = s->point(c->a), *pb = s->point(c->b);
        if (!pa || !pb)
            return false;
        const double lx = pb->x - pa->x, ly = pb->y - pa->y;
        const double sr = m_magicPoint == c->a ? 1 : -1;                 // the ray: +L from a, -L from b
        const double sd = m_magicDir < 2 ? 1 : -1;                       // the arrow: +axis or -axis
        const double ax = m_magicDir % 2 == 0 ? 1 : 0, ay = m_magicDir % 2 == 0 ? 0 : 1;
        const bool second = sr * sd < 0;
        const double wx = second ? -ax : ax, wy = second ? -ay : ay;
        const double ang = std::atan2(lx * wy - ly * wx, lx * wx + ly * wy);
        const int flip = (second ? 2 : 1) * (ang >= 0 ? 1 : -1);
        const std::string axis = m_magicDir % 2 == 0 ? sk::kAxisX : sk::kAxisY;
        dim["type"] = "angle";
        dim["refs"] = Json::array({a.id, axis});
        dim["flip"] = flip;
        dim["vertex"] = m_magicPoint;
        probe.type = sk::DimensionType::Angle;
        probe.refs = {a.id, axis};
        probe.flip = flip;
        probe.vertex = m_magicPoint;
    } else if (m_picks.size() == 1) {
        const sk::Curve* c = s->curve(a.id);
        std::string ref = a.id;
        if (a.kind == Kind::Point && !c) {
            // A circle's / arc's centre alone: that circle's size (as if its rim were clicked); a
            // second pick instead measures from the centre.
            for (const sk::Curve& k : s->curves)
                if ((k.type == sk::CurveType::Circle || k.type == sk::CurveType::Arc) && k.center == a.id &&
                    !s->isBuiltin(k.id) && (!c || (c->construction && !k.construction)))
                    c = &k;
            if (c)
                ref = c->id;
        }
        if (!c)
            return false;
        if (c->type == sk::CurveType::Line) {
            dim["type"] = "distance";
            dim["refs"] = Json::array({ref});
            probe.type = sk::DimensionType::Distance;
            // A slanted line (SolidCraft's): its length while the value is across from it (up to a tenth of its
            // length past either end); pulled further past an end, the horizontal distance if it's pulled more up
            // or down than sideways, else the vertical.
            const sk::Point *pa = s->point(c->a), *pb = s->point(c->b);
            if (pa && pb) {
                const double dx = pb->x - pa->x, dy = pb->y - pa->y, len = std::hypot(dx, dy);
                if (len > 1e-9 && std::abs(dx) > 1e-6 * len && std::abs(dy) > 1e-6 * len) {
                    const double along = ((u - pa->x) * dx + (v - pa->y) * dy) / len;
                    if (along < -0.1 * len || along > 1.1 * len) {
                        const sk::Point* end = along < 0 ? pa : pb;
                        const bool level = std::abs(v - end->y) >= std::abs(u - end->x);
                        dim["orient"] = level ? "horizontal" : "vertical";
                        probe.orient = level ? sk::Orientation::Horizontal : sk::Orientation::Vertical;
                    }
                }
            }
        } else if (c->type == sk::CurveType::Ellipse) {
            // The axis nearer where it was clicked: the major or the minor radius.
            const sk::EllipseShape e = sk::ellipseShape(*s, *c);
            const double ang = std::atan2(a.v - e.cy, a.u - e.cx) - e.angle;
            const bool major = std::abs(std::cos(ang)) >= std::abs(std::sin(ang));
            dim["type"] = major ? "major_radius" : "minor_radius";
            dim["refs"] = Json::array({ref});
            probe.type = major ? sk::DimensionType::MajorRadius : sk::DimensionType::MinorRadius;
        } else if (c->type == sk::CurveType::Conic) {
            dim["type"] = "rho";
            dim["refs"] = Json::array({ref});
            probe.type = sk::DimensionType::Rho;
        } else if (c->type == sk::CurveType::Spline || c->type == sk::CurveType::FitSpline) {
            return false;   // a spline alone has nothing to measure
        } else {
            // Fusion: circles get diameters, arcs radii (a right-click while placing it: the other).
            probe.type = m_dimOptions.radial.value_or(c->type == sk::CurveType::Circle
                                                         ? sk::DimensionType::Diameter : sk::DimensionType::Radius);
            dim["type"] = probe.type == sk::DimensionType::Diameter ? "diameter" : "radius";
            dim["refs"] = Json::array({ref});
        }
        probe.refs = {ref};
    } else {
        const Hit& b = m_picks[1];
        const sk::Curve* ca = s->curve(a.id);
        const sk::Curve* cb = s->curve(b.id);
        // Circles and arcs are measured at their centres.
        std::string ra = ca && ca->type != sk::CurveType::Line ? ca->center : a.id;
        std::string rb = cb && cb->type != sk::CurveType::Line ? cb->center : b.id;
        const bool lineA = ca && ca->type == sk::CurveType::Line, lineB = cb && cb->type == sk::CurveType::Line;
        auto bendy = [](const sk::Curve* c) {
            return c && (c->type == sk::CurveType::Spline || c->type == sk::CurveType::FitSpline ||
                         c->type == sk::CurveType::Conic);
        };
        if ((lineA && bendy(cb)) || (lineB && bendy(ca))) {
            // A line and a spline / conic: the angle to its tangent at the nearer end.
            ra = a.id;
            rb = b.id;
            dim["type"] = "angle";
            probe.type = sk::DimensionType::Angle;
        } else if (lineA && lineB) {
            // Two lines: an angle, or (parallel) the distance between them.
            const sk::Point *a0 = s->point(ca->a), *a1 = s->point(ca->b), *b0 = s->point(cb->a), *b1 = s->point(cb->b);
            const double ux = a1->x - a0->x, uy = a1->y - a0->y, wx = b1->x - b0->x, wy = b1->y - b0->y;
            const double cr = (ux * wy - uy * wx) / std::max(std::hypot(ux, uy) * std::hypot(wx, wy), 1e-12);
            if (std::abs(cr) < 1e-6) {
                dim["type"] = "distance";
                probe.type = sk::DimensionType::Distance;
            } else {
                dim["type"] = "angle";
                probe.type = sk::DimensionType::Angle;
            }
        } else {
            dim["type"] = "distance";
            probe.type = sk::DimensionType::Distance;
            // Two points: aligned, or horizontal / vertical by where the label goes (Fusion's rule).
            if (!lineA && !lineB) {
                const sk::Point* p = s->point(ra);
                const sk::Point* q = s->point(rb);
                if (p && q) {
                    const double minX = std::min(p->x, q->x), maxX = std::max(p->x, q->x);
                    const double minY = std::min(p->y, q->y), maxY = std::max(p->y, q->y);
                    const bool outX = u < minX || u > maxX, outY = v < minY || v > maxY;
                    if (outY && !outX) {
                        dim["orient"] = "horizontal";
                        probe.orient = sk::Orientation::Horizontal;
                    } else if (outX && !outY) {
                        dim["orient"] = "vertical";
                        probe.orient = sk::Orientation::Vertical;
                    }
                }
            }
        }
        // A circle / arc picked (not its centre point): it stays in the dimension, measured from
        // its centre or (right-click: Tangent) its edge; two on one centre keep the radial gap.
        auto round = [](const sk::Curve* c) {
            return c && (c->type == sk::CurveType::Circle || c->type == sk::CurveType::Arc);
        };
        // Two concentric (one centre, held concentric, or centres in one place): the gap between
        // their rims, tangent to both, at once.
        bool concentric = false;
        if (dim["type"] == "distance" && round(ca) && round(cb)) {
            concentric = ca->center == cb->center;
            for (const sk::Constraint& k : s->constraints)
                concentric = concentric || (k.type == sk::ConstraintType::Concentric && k.refs.size() == 2 &&
                                            ((k.refs[0] == ca->id && k.refs[1] == cb->id) || (k.refs[1] == ca->id && k.refs[0] == cb->id)));
            const sk::Point *c0 = s->point(ca->center), *c1 = s->point(cb->center);
            concentric = concentric || (c0 && c1 && std::hypot(c0->x - c1->x, c0->y - c1->y) < 1e-7);
        }
        if (dim["type"] == "distance" && (round(ca) || round(cb))) {
            if (concentric) {
                dim.erase("orient");
                probe.orient = sk::Orientation::Aligned;
            }
            if (round(ca))
                ra = a.id;
            if (round(cb))
                rb = b.id;
            using Edge = DimensionOptions::Edge;
            const bool tangent = m_dimOptions.edge.value_or(concentric ? Edge::Inner : Edge::Center) != Edge::Center;
            dim["edge"] = tangent ? "tangent" : "center";
            probe.edge = tangent ? 2 : 1;
        }
        if (probe.edge == 2 && m_dimOptions.edge == DimensionOptions::Edge::Outer) {
            probe.side = sk::Dimension::OutsideSpan;
            dim["side"] = probe.side;
        }
        dim["refs"] = Json::array({ra, rb});
        probe.refs = {ra, rb};
        if (m_dimOptions.midpoint && probe.type == sk::DimensionType::Distance && !probe.edge && (lineA || lineB)) {
            dim["midpoint"] = true;
            probe.midpoint = true;
        } else if (dim["type"] == "distance")
            for (int k = 0; k < 2; ++k) {
                const sk::Curve* cl = s->curve(probe.refs[size_t(k)]);
                if (!cl || !cl->centerline || cl->type != sk::CurveType::Line)
                    continue;
                const std::string& otherId = probe.refs[size_t(1 - k)];
                const sk::Curve* oc = s->curve(otherId);
                const sk::Point* op = oc ? s->point(oc->a) : s->point(otherId);
                const sk::Point *a = s->point(cl->a), *b = s->point(cl->b);
                if (!op || !a || !b)
                    break;
                auto side = [&](double x, double y) { return (b->x - a->x) * (y - a->y) - (b->y - a->y) * (x - a->x); };
                if (side(u, v) * side(op->x, op->y) < 0) {   // the value across the midline: a diameter
                    dim["doubled"] = true;
                    probe.doubled = true;
                }
                break;
            }
    }
    // Override the automatic proposal before computing the value, solver
    // preview and label offset. Explicit Aligned must also clear an axis.
    if (m_dimOptions.orientation && canOrientDistance(*s, probe)) {
        probe.orient = *m_dimOptions.orientation;
        if (probe.orient == sk::Orientation::Aligned)
            dim.erase("orient");
        else
            dim["orient"] = probe.orient == sk::Orientation::Horizontal ? "horizontal" : "vertical";
    }
    if (dim["type"] == "angle" && !dim.contains("vertex")) {
        // Which of the four angles between two lines: the one the value is put in (Fusion). The
        // solver's reading: from the first line's direction to the second's (flip 2: reversed),
        // signed by the flip's sign.
        dim["flip"] = 0;
        const sk::Curve* c0 = s->curve(probe.refs.at(0));
        const sk::Curve* c1 = s->curve(probe.refs.at(1));
        if (c0 && c1 && c0->type == sk::CurveType::Line && c1->type == sk::CurveType::Line) {
            const sk::Point *a0 = s->point(c0->a), *b0 = s->point(c0->b), *a1 = s->point(c1->a), *b1 = s->point(c1->b);
            const double ux = b0->x - a0->x, uy = b0->y - a0->y, wx = b1->x - a1->x, wy = b1->y - a1->y;
            const double den = ux * wy - uy * wx;
            if (std::abs(den) > 1e-12) {
                const double t = ((a1->x - a0->x) * wy - (a1->y - a0->y) * wx) / den;
                const double xx = a0->x + t * ux, xy = a0->y + t * uy;
                // The value's place as alpha * u + beta * w from the corner.
                const double qx = u - xx, qy = v - xy;
                const double alpha = (qx * wy - qy * wx) / den, beta = (ux * qy - uy * qx) / den;
                const bool second = (alpha >= 0) != (beta >= 0);
                const double sx = second ? -wx : wx, sy = second ? -wy : wy;
                const double a = std::atan2(ux * sy - uy * sx, ux * sx + uy * sy);
                const int flip = (second ? 2 : 1) * (a >= 0 ? 1 : -1);
                dim["flip"] = flip;
                probe.flip = flip;
            }
        }
    }
    try {
        sk::measure(*s, probe);
    } catch (const std::exception&) {
        return false;
    }
    // Its value's place, relative to what it measures (so it follows the geometry).
    DimFrame f;
    if (dimensionFrame(*s, probe, f)) {
        dim.erase("at");
        dim["off"] = f.offset(u, v);
    }
    return true;
}

// ---- Typed values while drawing -------------------------------------------------------------

bool SketchEditor::typing() const
{
    switch (m_tool) {
    case Tool::Line:
    case Tool::MidpointLine:
    case Tool::Rectangle:
    case Tool::CenterRectangle:
    case Tool::Circle:
        return m_clicks.size() == 1 && !m_arcFromChain && !arcMode();
    case Tool::Circle2:
    case Tool::Polygon:
    case Tool::CircumPolygon:
    case Tool::EdgePolygon:
        return m_clicks.size() == 1;
    case Tool::Slot:
    case Tool::ArcCenter:
    case Tool::Ellipse:
    case Tool::Rect3:
        return m_clicks.size() == 1 || m_clicks.size() == 2;
    case Tool::Conic:
        return m_clicks.size() == 2;
    default:
        return false;
    }
}

int SketchEditor::typedFields() const
{
    switch (m_tool) {
    case Tool::Line:
    case Tool::MidpointLine:
    case Tool::Rectangle:
    case Tool::CenterRectangle:
    case Tool::Polygon:
    case Tool::CircumPolygon:
    case Tool::EdgePolygon:
        return 2;
    default:
        return 1;
    }
}

Json SketchEditor::phaseValue(const Json& dims, const char* key) const
{
    for (const Json& d : dims)
        if (d.value("key", "") == key)
            return d["value"];
    for (const Json& d : m_phaseDims)
        if (d.value("key", "") == key)
            return d["value"];
    return nullptr;
}

bool SketchEditor::takesTypedChar(const QString& text) const
{
    if (text.size() != 1 || !text[0].isPrint())
        return false;
    const QChar c = text[0];
    if (!m_typed[m_typedField].isEmpty())
        return true;   // once begun, anything goes in (units, parameters, operators)
    if (!m_constructionKey.isEmpty() && QKeySequence(text.toUpper()) == m_constructionKey)
        return false;  // the construction toggle (X), not the start of a value
    if (!m_centerlineKey.isEmpty() && QKeySequence(text.toUpper()) == m_centerlineKey)
        return false;  // the midline toggle (M)
    // A sketch command's key, with the box untouched: the command (Fusion's, SolidCraft's), not
    // the start of a value. (Once a value's begun, letters go in: units, parameters.)
    if (c.isLetter() && m_commandKeys.contains(QKeySequence(text.toUpper())))
        return false;
    return c.isLetterOrNumber() || c == '.' || c == '-' || c == '(' || c == '_';
}

void SketchEditor::clearTyped()
{
    m_typed[0].clear();
    m_typed[1].clear();
    m_typedError[0].clear();
    m_typedError[1].clear();
    m_typedField = 0;
}

QString SketchEditor::typedProblem(int field) const
{
    // SolidCraft's checks: a length above zero (and not absurd), an angle that reads, a sweep that
    // isn't nothing or a whole turn, 3 to 200 sides, rho between 0 and 1.
    if (field < 0 || field > 1 || field >= typedFields() || m_typed[field].trimmed().isEmpty())
        return {};
    enum class F { Length, Angle, Sweep, Sides, Rho } f = F::Length;
    switch (m_tool) {
    case Tool::Line:
    case Tool::MidpointLine: f = field == 1 ? F::Angle : F::Length; break;
    case Tool::Polygon:
    case Tool::CircumPolygon:
    case Tool::EdgePolygon: f = field == 1 ? F::Sides : F::Length; break;
    case Tool::ArcCenter: f = m_clicks.size() == 2 ? F::Sweep : F::Length; break;
    case Tool::Conic: f = F::Rho; break;
    default: break;
    }
    const QString text = m_typed[field].trimmed(), expr = valueExpr(text);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    using K = cc::doc::UnitKind;
    switch (f) {
    case F::Length: {
        const double v = evaluate(fixExpression(withUnit(expr, "mm"), K::Length), nan, K::Length);
        if (!std::isfinite(v))
            return tr("'%1' isn't a length that reads (a number, a unit, parameters)").arg(text);
        if (!(std::abs(v) > 1e-9))
            return tr("Enter a length greater than zero");
        if (std::abs(v) > 1e9)
            return tr("'%1' is too big for a length").arg(text);
        return {};
    }
    case F::Angle:
    case F::Sweep: {
        const double v = evaluate(fixExpression(withUnit(expr, "deg"), K::Angle), nan, K::Angle);
        if (!std::isfinite(v))
            return tr("'%1' isn't an angle that reads").arg(text);
        if (f == F::Sweep && (std::abs(v) < 1e-9 || std::abs(v) >= 2 * kPi - 1e-9))
            return tr("An arc's sweep is more than 0 and less than 360 deg");
        return {};
    }
    case F::Sides: {
        const double v = evaluate(fixExpression(expr, K::Unitless), nan, K::Unitless);
        if (!std::isfinite(v) || std::abs(v - std::round(v)) > 1e-9 || v < 3 || v > 200)
            return tr("A polygon has 3 to 200 sides (a whole number)");
        return {};
    }
    case F::Rho: {
        const double v = evaluate(fixExpression(expr, K::Unitless), nan, K::Unitless);
        if (!std::isfinite(v) || v <= 0 || v >= 1)
            return tr("Rho is between 0 and 1");
        return {};
    }
    }
    return {};
}



QString SketchEditor::valueText(const QString& text, const char* unit, cc::doc::UnitKind kind)
{
    QString name, expr;
    if (!splitAssignment(text, name, expr))
        return fixExpression(*unit ? withUnit(text, unit) : text.trimmed(), kind);
    const std::string n = name.toStdString(),
                      e = fixExpression(*unit ? withUnit(expr, unit) : expr.trimmed(), kind).toStdString();
    try {
        if (m_doc->definition()->params.find(n))
            m_doc->apply("param.set", {{"name", n}, {"expression", e}});
        else
            m_doc->apply("param.add", {{"name", n},
                                       {"expression", e},
                                       {"unit", kind == cc::doc::UnitKind::Angle    ? "angle"
                                                : kind == cc::doc::UnitKind::Length ? "length"
                                                                                    : "unitless"}});
        emit status(tr("Parameter %1 = %2").arg(name, QString::fromStdString(e)));
    } catch (const std::exception& err) {
        emit status(QString::fromUtf8(err.what()));
        return *unit ? withUnit(expr, unit) : expr.trimmed();
    }
    return name;
}

QString SketchEditor::fixExpression(const QString& exprIn, cc::doc::UnitKind kind) const
{
    QString expr = exprIn;
    const auto def = m_doc->definition();
    if (!def)
        return expr;
    // "0.5arc", "2 w", "(a + b)c": a number (or a bracket) right before a parameter multiplies it.
    static const QRegularExpression juxt(QStringLiteral("([0-9.)])\\s*([A-Za-z_][A-Za-z0-9_]*)"));
    for (int from = 0;;) {
        const auto m = juxt.match(expr, from);
        if (!m.hasMatch())
            break;
        // Not inside a name ("x2y"): the digits before must not follow a letter.
        int k = m.capturedStart(1);
        while (k > 0 && (expr[k - 1].isLetterOrNumber() || expr[k - 1] == '_' || expr[k - 1] == '.'))
            --k;
        const bool inName = m.captured(1) != ")" && k < m.capturedStart(1) + 1 && k < expr.size() &&
                            (expr[k].isLetter() || expr[k] == '_');
        if (!inName && def->params.find(m.captured(2).toStdString())) {
            expr.replace(m.capturedStart(0), m.capturedLength(0), m.captured(1) + " * " + m.captured(2));
            from = m.capturedStart(0) + m.captured(1).size() + 3;
        } else {
            from = m.capturedEnd(1);
        }
    }
    // A unitless value (a count parameter times a number) in a length or angle field: in its unit.
    if (kind != cc::doc::UnitKind::Unitless) {
        const auto values = def->params.evaluate();
        try {
            cc::doc::evaluateExpression(expr.toStdString(), kind, def->params, values);
        } catch (const std::exception&) {
            try {
                cc::doc::evaluateExpression(expr.toStdString(), cc::doc::UnitKind::Unitless, def->params, values);
                expr = "(" + expr + ") * 1 " + (kind == cc::doc::UnitKind::Angle ? QStringLiteral("deg") : units::length(*def));
            } catch (const std::exception&) {
            }
        }
    }
    return expr;
}

bool SketchEditor::overConstrains(const sk::Dimension& probe) const
{
    if (!m_solved)
        return false;
    std::string key = std::to_string(reinterpret_cast<uintptr_t>(m_solved.get())) + "|" + std::to_string(int(probe.type)) +
                      "|" + std::to_string(int(probe.orient)) + "|" + std::to_string(probe.flip) +
                      "|" + std::to_string(probe.edge) + "|" + std::to_string(probe.side) +
                      "|" + std::to_string(probe.midpoint) + "|" + std::to_string(probe.doubled);
    for (const std::string& r : probe.refs)
        key += "|" + r;
    if (key == m_overKey)
        return m_overValue;
    m_overKey = key;
    m_overValue = false;
    try {
        sk::Sketch t = *pickGeometry();
        sk::Dimension d = probe;
        d.id = "$overconstrains";
        d.driven = false;
        d.value = sk::measure(t, d);
        t.dimensions.push_back(d);
        sk::SolveOptions o;
        o.checkLast = {d.id};
        const sk::SolveResult r = sk::solve(t, o);
        m_overValue = std::find(r.redundant.begin(), r.redundant.end(), d.id) != r.redundant.end() ||
                      std::find(r.failed.begin(), r.failed.end(), d.id) != r.failed.end();
    } catch (const std::exception&) {
    }
    return m_overValue;
}

QString SketchEditor::parameterOf(const std::string& dimensionId) const
{
    for (const Json& dd : m_data.value("dimensions", Json::array()))
        if (dd.value("id", "") == dimensionId && !dd.value("driven", false) && dd.contains("value") &&
            dd["value"].is_string())
            return QString::fromStdString(dd["value"].get<std::string>());
    return {};
}

bool SketchEditor::eventFilter(QObject* watched, QEvent* event)
{
    if (m_panel && watched != m_editor && event->type() == QEvent::KeyPress &&
        (static_cast<QKeyEvent*>(event)->key() == Qt::Key_Tab || static_cast<QKeyEvent*>(event)->key() == Qt::Key_Backtab)) {
        auto* w = qobject_cast<QWidget*>(watched);
        if (w && (w == m_panel || m_panel->isAncestorOf(w))) {
            const auto* k = static_cast<QKeyEvent*>(event);
            if (m_panel->nextSelection(k->key() == Qt::Key_Backtab || (k->modifiers() & Qt::ShiftModifier))) {
                rebuildOverlay();
                return true;
            }
        }
    }
    // Esc in the value box: closed, the value left as it was.
    if (watched == m_editor && event->type() == QEvent::KeyPress &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        m_editor->hide();
        return true;
    }
    // The fillet's radius box: Tab takes all the similar corners (or back to the one).
    if (watched == m_editor && m_filletPreview && !m_filletPreview->similar.empty() &&
        (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride) &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Tab) {
        if (event->type() == QEvent::KeyPress) {
            if (m_filletPreview->on.size() == m_filletPreview->similar.size())
                m_filletPreview->on.clear();
            else
                m_filletPreview->on = std::set<std::string>(m_filletPreview->similar.begin(), m_filletPreview->similar.end());
            rebuildOverlay();
        }
        event->accept();
        return true;
    }
    // ... and a click on a similar corner takes it (or leaves it).
    if (watched == m_editor && m_filletPreview && !m_filletPreview->similar.empty() &&
        event->type() == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(event);
        if (!m_editor->rect().contains(me->position().toPoint())) {
            const QPointF logical = m_viewport->mapFromGlobal(me->globalPosition().toPoint());
            std::string best;
            double bestD = 12;
            if (const sk::Sketch* s = shown())
                for (const std::string& q : m_filletPreview->similar)
                    if (const sk::Point* pt = s->point(q)) {
                        QPointF px;
                        if (m_viewport->view()->toPixels(toWorld(pt->x, pt->y), px)) {
                            const double dd = std::hypot(px.x() - logical.x(), px.y() - logical.y());
                            if (dd < bestD) {
                                bestD = dd;
                                best = q;
                            }
                        }
                    }
            if (!best.empty()) {
                if (!m_filletPreview->on.erase(best))
                    m_filletPreview->on.insert(best);
                rebuildOverlay();
                return true;
            }
        }
    }
    // Closed without Enter (Esc, a click away): its cancel, once.
    if (watched == m_editor && event->type() == QEvent::Hide && !m_editorAccepted) {
        m_editorAccepted = true;
        if (auto cancel = std::exchange(m_editorCancel, {}))
            QTimer::singleShot(0, this, cancel);
        else
            QTimer::singleShot(0, this, [this] {
                m_pendingDim.reset();
                rebuildOverlay();
            });
    }
    // The value box (a popup: it has the mouse): a click on a dimension in the view puts that
    // dimension's parameter in, where the box's selection or cursor is, as Fusion; any other
    // click outside closes it as before.
    // (It has the mouse, so its cursor is the one shown everywhere: the text cursor over itself,
    // a hand over a dimension it would take, else the arrow.)
    if (watched == m_editor && event->type() == QEvent::MouseMove) {
        auto* me = static_cast<QMouseEvent*>(event);
        Qt::CursorShape shape = Qt::IBeamCursor;
        if (!m_editor->rect().contains(me->position().toPoint())) {
            const QPointF logical = m_viewport->mapFromGlobal(me->globalPosition().toPoint());
            const Hit h = hitTest(logical);
            shape = h.kind == Kind::Dimension && !parameterOf(h.id).isEmpty() ? Qt::PointingHandCursor : Qt::ArrowCursor;
        }
        if (m_editor->cursor().shape() != shape)
            m_editor->setCursor(shape);
    }
    if (watched == m_editor && event->type() == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(event);
        if (!m_editor->rect().contains(me->position().toPoint())) {
            const QPointF logical = m_viewport->mapFromGlobal(me->globalPosition().toPoint());
            const Hit h = hitTest(logical);
            if (h.kind == Kind::Dimension) {
                const QString name = parameterOf(h.id);
                if (!name.isEmpty()) {
                    m_editor->insert(name);
                    return true;
                }
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

SketchEditor::Snap SketchEditor::typedEnd(const Snap& cur) const
{
    if (!typing() || !anyTyped())
        return cur;
    const Snap& a = m_clicks[0];
    const double dx = cur.u - a.u, dy = cur.v - a.v;
    auto length = [&](int field, double fallback) {
        return m_typed[field].isEmpty()
                   ? fallback
                   : std::abs(evaluate(fixExpression(withUnit(valueExpr(m_typed[field]), "mm"), cc::doc::UnitKind::Length),
                                       fallback, cc::doc::UnitKind::Length));
    };
    Snap e;
    switch (m_tool) {
    case Tool::Line: {
        const double l = length(0, std::hypot(dx, dy));
        double th = std::atan2(dy, dx);
        if (!m_typed[1].isEmpty())
            th = evaluate(fixExpression(withUnit(valueExpr(m_typed[1]), "deg"), cc::doc::UnitKind::Angle),
                          th, cc::doc::UnitKind::Angle);
        e.u = a.u + l * std::cos(th);
        e.v = a.v + l * std::sin(th);
        break;
    }
    case Tool::MidpointLine: {
        const double l = length(0, 2 * std::hypot(dx, dy)) / 2;
        double th = std::atan2(dy, dx);
        if (!m_typed[1].isEmpty())
            th = evaluate(fixExpression(withUnit(valueExpr(m_typed[1]), "deg"), cc::doc::UnitKind::Angle),
                          th, cc::doc::UnitKind::Angle);
        e.u = a.u + l * std::cos(th);
        e.v = a.v + l * std::sin(th);
        break;
    }
    case Tool::Rectangle:
    case Tool::CenterRectangle: {
        const double k = m_tool == Tool::CenterRectangle ? 0.5 : 1.0;
        const double w = length(0, std::abs(dx) / k) * k, h = length(1, std::abs(dy) / k) * k;
        e.u = a.u + (dx < 0 ? -w : w);
        e.v = a.v + (dy < 0 ? -h : h);
        break;
    }
    case Tool::Circle: {
        const double r0 = std::hypot(dx, dy), r = length(0, 2 * r0) / 2;
        const double ux = r0 > 1e-12 ? dx / r0 : 1, uy = r0 > 1e-12 ? dy / r0 : 0;
        e.u = a.u + ux * r;
        e.v = a.v + uy * r;
        break;
    }
    case Tool::Circle2:
    case Tool::Polygon:
    case Tool::CircumPolygon:
    case Tool::EdgePolygon:
    case Tool::Slot:
    case Tool::ArcCenter:
    case Tool::Ellipse:
    case Tool::Rect3: {
        if (m_clicks.size() == 1) {
            // Along the cursor's direction from the first click, the typed distance out (a
            // diameter, a radius, a slot's or a side's length).
            const double l0 = std::hypot(dx, dy);
            if (m_typed[0].isEmpty() || l0 < 1e-12)
                return cur;
            const double l = length(0, l0);
            e.u = a.u + dx / l0 * l;
            e.v = a.v + dy / l0 * l;
            break;
        }
        const Snap& b = m_clicks[1];
        if (m_tool == Tool::ArcCenter) {
            // The sweep: the typed angle, the way the cursor has gone round.
            if (m_typed[0].isEmpty())
                return cur;
            const double r = std::hypot(b.u - a.u, b.v - a.v);
            const double th = std::abs(evaluate(withUnit(valueExpr(m_typed[0]), "deg"), 0, cc::doc::UnitKind::Angle));
            const double a0 = std::atan2(b.v - a.v, b.u - a.u) + (m_arcSweep < 0 ? -th : th);
            e.u = a.u + r * std::cos(a0);
            e.v = a.v + r * std::sin(a0);
            break;
        }
        // Across the first two clicks' line, on the cursor's side, the typed distance off it (a
        // slot's half width, an ellipse's minor radius, a rectangle's height).
        if (m_typed[0].isEmpty())
            return cur;
        const double bu = a.u, bv = a.v;
        const double lx = b.u - bu, ly = b.v - bv, ll = std::max(std::hypot(lx, ly), 1e-12);
        const double nx = -ly / ll, ny = lx / ll;
        const double side = ((cur.u - bu) * nx + (cur.v - bv) * ny) >= 0 ? 1 : -1;
        const double t = ((cur.u - bu) * lx + (cur.v - bv) * ly) / (ll * ll);
        double off = length(0, 0);
        if (m_tool == Tool::Slot)
            off /= 2;   // the width typed: half each side
        e.u = bu + lx * t + nx * side * off;
        e.v = bv + ly * t + ny * side * off;
        break;
    }
    default: return cur;
    }
    return e;
}

Json SketchEditor::typedDimensions()
{
    Json dims = Json::array();
    auto add = [&](int field, const char* type, const char* curve, const char* unit) {
        if (!m_typed[field].isEmpty())
            dims.push_back({{"id", "$k" + std::to_string(field)},
                            {"type", type},
                            {"refs", Json::array({curve})},
                            {"value", valueText(m_typed[field], unit, cc::doc::UnitKind::Length).toStdString()}});
    };
    switch (m_tool) {
    case Tool::Line:
    case Tool::MidpointLine:
        add(0, "distance", "$c", "mm");
        // Preview uses atan2(dy, dx), i.e. the directed turn from +X
        // to the line. With the line first in refs this is branch -1.
        // Choosing the nearest unsigned wedge can mirror a clockwise line.
        if (!m_typed[1].isEmpty())
            dims.push_back({{"id", "$k1"},
                            {"type", "angle"}, {"flip", -1},
                            {"refs", Json::array({"$c", sk::kAxisX})},
                            {"value", valueText(m_typed[1], "deg", cc::doc::UnitKind::Angle).toStdString()}});
        break;
    case Tool::Rectangle:
    case Tool::CenterRectangle:
        add(0, "distance", "$c0", "mm");
        add(1, "distance", "$c1", "mm");
        break;
    case Tool::Circle: add(0, "diameter", "$c", "mm"); break;
    default: break;
    }
    // Make tools: the value under its field's name; the others as dimensions on "$c".
    auto key = [&](const char* k, const char* unit, cc::doc::UnitKind kind) {
        if (!m_typed[0].isEmpty())
            dims.push_back({{"key", k}, {"value", valueText(m_typed[0], unit, kind).toStdString()}});
    };
    const bool first = m_clicks.size() == 1;
    switch (m_tool) {
    case Tool::Circle2: key("diameter", "mm", cc::doc::UnitKind::Length); break;
    case Tool::Polygon:
    case Tool::CircumPolygon: key("radius", "mm", cc::doc::UnitKind::Length); break;
    case Tool::EdgePolygon: key("edge", "mm", cc::doc::UnitKind::Length); break;
    case Tool::Slot: key(first ? "length" : "width", "mm", cc::doc::UnitKind::Length); break;
    case Tool::Rect3: key(first ? "width" : "height", "mm", cc::doc::UnitKind::Length); break;
    case Tool::ArcCenter:
        if (first)
            add(0, "radius", "$c", "mm");
        else if (!m_typed[0].isEmpty())
            valueText(m_typed[0], "deg", cc::doc::UnitKind::Angle);   // places it (a named one is made)
        break;
    case Tool::Ellipse: add(0, first ? "major_radius" : "minor_radius", "$c", "mm"); break;
    case Tool::Conic:
        if (!m_typed[0].isEmpty())
            dims.push_back({{"id", "$k0"},
                            {"type", "rho"},
                            {"refs", Json::array({"$c"})},
                            {"value", valueText(m_typed[0], "", cc::doc::UnitKind::Unitless).toStdString()}});
        break;
    default: break;
    }
    return dims;
}

bool SketchEditor::wantsKey(QKeyEvent* e)
{
    if (!typing())
        return false;
    switch (e->key()) {
    case Qt::Key_Tab:
    case Qt::Key_Backtab: return true;
    case Qt::Key_Backspace: return !m_typed[m_typedField].isEmpty();
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Escape: return anyTyped();
    default: return !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) && takesTypedChar(e->text());
    }
}

void SketchEditor::editTextDialog(const std::string& id)
{
    // Fusion's Text dialog, filled from the text: OK changes it.
    Json tx;
    for (const Json& t : m_data.value("texts", Json::array()))
        if (t.value("id", "") == id)
            tx = t;
    if (tx.is_null())
        return;
    setTool(Tool::Text);
    if (!m_panel)
        return;
    m_cmdEditText = id;
    auto expr = [&](const Json& v, const char* unit) {
        if (v.is_number())
            return QString::number(v.get<double>()) + " " + unit;
        QString s = QString::fromStdString(v.is_string() ? v.get<std::string>() : "");
        if (m_result && m_result->definition)
            if (const auto* p = m_result->definition->params.find(s.toStdString()))
                s = QString::fromStdString(p->expression);
        return s;
    };
    m_cmdText->setText(QString::fromStdString(tx.value("text", "")));
    if (tx.contains("height"))
        m_cmdHeight->setText(expr(tx["height"], "mm"));
    m_cmdFont->setCurrentText(QString::fromStdString(tx.value("font", "Arial")));
    m_cmdBold->setChecked(tx.value("bold", false));
    m_cmdItalic->setChecked(tx.value("italic", false));
    if (tx.contains("angle"))
        m_cmdA->setText(expr(tx["angle"], "deg"));
    updateCommandPanel();
    m_cmdText->setFocus();
    m_cmdText->selectAll();
}

void SketchEditor::editText(const std::string& id, QPointF logical, bool height)
{
    QString initial;
    for (const Json& tx : m_data.value("texts", Json::array()))
        if (tx.value("id", "") == id) {
            if (!height) {
                initial = QString::fromStdString(tx.value("text", ""));
            } else {
                const std::string param = tx.contains("height") && tx["height"].is_string() ? tx["height"].get<std::string>() : "";
                initial = QString::fromStdString(param);
                if (m_result && m_result->definition)
                    if (const auto* p = m_result->definition->params.find(param))
                        initial = QString::fromStdString(p->expression);
            }
        }
    askValue(initial, logical, [this, id, height](const QString& text) {
        apply({{"patch", {{id, {{height ? "height" : "text", text.toStdString()}}}}}}, height ? tr("Text height") : tr("Edit text"));
    });
}

bool SketchEditor::scalesAll() const
{
    // Nothing sets its size yet: no driving dimension, nothing fixed, nothing projected (or
    // tied to the model), no text (its height is its own).
    for (const Json& d : m_data.value("dimensions", Json::array()))
        if (!d.value("driven", false))
            return false;
    for (const Json& c : m_data.value("constraints", Json::array()))
        if (c.value("type", "") == "fix")
            return false;
    if (!m_data.value("projections", Json::array()).empty() || !m_data.value("texts", Json::array()).empty())
        return false;
    return !m_data.value("curves", Json::array()).empty();
}

bool SketchEditor::labelCenter(const std::string& id, QPointF& at) const
{
    for (const auto& [index, lid] : m_labelOf)
        if (lid == id) {
            const QRectF r = m_viewport->view()->overlayTextRect(index);
            if (r.isEmpty())
                return false;
            at = r.center();
            return true;
        }
    return false;
}

void SketchEditor::dimensionMenu(const QMouseEvent& event, const std::string& id)
{
    const bool placing = id.empty();
    const auto* s = placing ? pickGeometry() : shown();
    if (!s)
        return;
    const QPoint global = event.globalPosition().toPoint();
    sk::Dimension preview;
    const sk::Dimension* dim = nullptr;
    bool awaitingPoint = false;
    if (placing) {
        m_cursor = event.position();
        m_haveCursor = true;
        double u, v;
        Json data;
        if (toSketch(m_cursor, u, v) && buildDimension(u, v, data, preview)) {
            dim = &preview;
        } else {
            // The user may choose a direction before picking either point.
            awaitingPoint = m_picks.empty() || (m_picks.size() == 1 && m_picks.front().kind == Kind::Point);
            preview = {};
            dim = &preview;
        }
    } else {
        for (const auto& d : s->dimensions)
            if (d.id == id)
                dim = &d;
        if (!dim)
            return;
    }
    using DT = sk::DimensionType;
    using OR = sk::Orientation;
    auto isLine = [&](const std::string& r) {
        const sk::Curve* c = s->curve(r);
        return c && c->type == sk::CurveType::Line;
    };
    const auto& r = dim->refs;
    const bool distance = dim->type == DT::Distance && !dim->doubled;
    const bool withLine = distance && r.size() == 2 && (isLine(r[0]) || isLine(r[1])) &&
                          (isLine(r[0]) || s->point(r[0])) && (isLine(r[1]) || s->point(r[1]));
    const bool oriented = awaitingPoint || canOrientDistance(*s, *dim);
    const bool radial = dim->type == DT::Radius || dim->type == DT::Diameter;
    const bool edged = dim->type == DT::Distance && dim->edge != 0;
    if (!placing && !oriented && !withLine && !radial && !edged)
        return;
    // A change: the dimension patched, its value what the sketch measures now that way (the
    // geometry stays put, as in Fusion); a radius <-> diameter keeps its expression.
    auto change = [this, id](std::function<void(sk::Dimension&, Json&)> how, const QString& label) {
        const sk::Sketch* sk = shown();
        if (!sk)
            return;
        sk::Dimension d;
        bool found = false;
        for (const sk::Dimension& x : sk->dimensions)
            if (x.id == id)
                d = x, found = true;
        if (!found)
            return;
        const DT before = d.type;
        Json p = Json::object();
        how(d, p);
        p["flip"] = nullptr;   // the sign branch again, for the new way of measuring
        // An orientation change can turn a gap into an overlap. Re-evaluate
        // the inner branch, but keep an explicit outside span.
        if (d.edge != 2 || d.side != sk::Dimension::OutsideSpan)
            d.side = 0;
        p["side"] = d.side ? Json(d.side) : Json();
        Json args = {{"patch", {{id, p}}}};
        if (!d.driven) {
            QString value = QString::number(sk::measure(*sk, d), 'g', 12) + " mm";
            if (before != d.type) {
                const QString expr = parameterOf(id);
                QString text = expr;
                if (m_result && m_result->definition)
                    if (const auto* prm = m_result->definition->params.find(expr.toStdString()))
                        text = QString::fromStdString(prm->expression);
                static const QRegularExpression plain(QStringLiteral("^\\s*[-+]?(\\d+\\.?\\d*|\\.\\d+)\\s*(mm)?\\s*$"));
                if (!text.trimmed().isEmpty() && !plain.match(text).hasMatch())
                    value = d.type == DT::Diameter ? "(" + text + ") * 2" : "(" + text + ") / 2";
            }
            args["values"] = {{id, value.toStdString()}};
        }
        apply(args, label);
        rebuildOverlay();
    };
    if (m_dimMenu)
        m_dimMenu->deleteLater();
    auto* menu = new QMenu(m_viewport);
    m_dimMenu = menu;
    connect(menu, &QObject::destroyed, this, [this, menu] {
        if (m_dimMenu == menu)
            m_dimMenu = nullptr;
    });
    connect(this, &QObject::destroyed, menu, &QObject::deleteLater);   // (it lives on the view: goes with this editor)
    menu->setObjectName("sketch:dimension_menu");
    auto radio = [&](QActionGroup* g, const QString& text, bool on, std::function<void()> fn) {
        QAction* a = menu->addAction(text);
        a->setCheckable(true);
        a->setChecked(on);
        g->addAction(a);
        connect(a, &QAction::triggered, this, [on, fn] {
            if (!on)
                fn();
        });
    };
    if (oriented) {
        auto* g = new QActionGroup(menu);
        // Automatic remains distinct from the proposed axis so selecting
        // that same axis pins it while the cursor moves to place the label.
        const auto selected = placing ? m_dimOptions.orientation : std::optional<OR>(dim->orient);
        if (placing)
            radio(g, tr("A&utomatic"), !selected, [this] {
                m_dimOptions.orientation.reset();
                rebuildOverlay();
            });
        auto orient = [&](OR o, const char* name) {
            return [this, placing, change, o, name] {
                if (placing) {
                    m_dimOptions.orientation = o;
                    rebuildOverlay();
                    return;
                }
                change([o, name](sk::Dimension& d, Json& p) {
                    d.orient = o;
                    p["orient"] = o == OR::Aligned ? Json() : Json(name);
                }, tr("Dimension orientation"));
            };
        };
        radio(g, tr("&Aligned"), selected == OR::Aligned, orient(OR::Aligned, "aligned"));
        radio(g, tr("&Horizontal"), selected == OR::Horizontal, orient(OR::Horizontal, "horizontal"));
        radio(g, tr("&Vertical"), selected == OR::Vertical, orient(OR::Vertical, "vertical"));
    }
    if (withLine) {
        if (oriented)
            menu->addSeparator();
        QAction* a = menu->addAction(tr("&Midpoint"));
        a->setCheckable(true);
        a->setChecked(dim->midpoint);
        const bool was = dim->midpoint;
        connect(a, &QAction::triggered, this, [this, placing, change, was] {
            if (placing) {
                m_dimOptions.midpoint = !was;
                if (was)
                    m_dimOptions.orientation.reset();
                rebuildOverlay();
                return;
            }
            change([was](sk::Dimension& d, Json& p) {
                d.midpoint = !was;
                p["midpoint"] = was ? Json() : Json(true);
                if (was) {   // across the line again: no orientation there
                    d.orient = OR::Aligned;
                    p["orient"] = nullptr;
                }
            }, tr("Dimension to midpoint"));
        });
    }
    if (edged) {
        if (!menu->actions().isEmpty())
            menu->addSeparator();
        auto* g = new QActionGroup(menu);
        using Edge = DimensionOptions::Edge;
        auto edge = [&](Edge choice) {
            return [this, placing, change, choice] {
                if (placing) {
                    m_dimOptions.edge = choice;
                    rebuildOverlay();
                    return;
                }
                change([choice](sk::Dimension& d, Json& p) {
                    d.edge = choice == Edge::Center ? 1 : 2;
                    d.side = choice == Edge::Outer ? sk::Dimension::OutsideSpan : 0;
                    p["edge"] = d.edge == 1 ? "center" : "tangent";
                }, tr("Dimension from centre / edge"));
            };
        };
        const bool outer = dim->side == sk::Dimension::OutsideSpan;
        radio(g, tr("&Center"), dim->edge == 1, edge(Edge::Center));
        radio(g, tr("Tangent &Outer"), dim->edge == 2 && outer, edge(Edge::Outer));
        radio(g, tr("Tangent &Inner"), dim->edge == 2 && !outer, edge(Edge::Inner));
    }
    if (radial) {
        auto* g = new QActionGroup(menu);
        auto type = [&](DT t, const char* name) {
            return [this, placing, change, t, name] {
                if (placing) {
                    m_dimOptions.radial = t;
                    rebuildOverlay();
                    return;
                }
                change([t, name](sk::Dimension& d, Json& p) {
                    d.type = t;
                    p["type"] = name;
                }, tr("Radius / diameter"));
            };
        };
        radio(g, tr("&Radius"), dim->type == DT::Radius, type(DT::Radius, "radius"));
        radio(g, tr("&Diameter"), dim->type == DT::Diameter, type(DT::Diameter, "diameter"));
    }
    if (placing && !m_picks.empty()) {
        if (!menu->actions().isEmpty())
            menu->addSeparator();
        menu->addAction(tr("Cancel dimension"), this, &SketchEditor::resetTool);
    }
    // (Not exec: a script's input goes on reaching it. After this press is done with: opened
    // during it, Windows closes it again at once.)
    QTimer::singleShot(0, menu, [menu, global] { menu->popup(global); });
}

void SketchEditor::editDimension(const std::string& id, QPointF logical)
{
    QString initial;
    for (const Json& dd : m_data.value("dimensions", Json::array()))
        if (dd.value("id", "") == id) {
            if (dd.value("driven", false))
                return;   // a reference dimension has no value to set
            const std::string param = dd.value("value", "");
            initial = QString::fromStdString(param);
            if (m_result && m_result->definition)
                if (const auto* p = m_result->definition->params.find(param))
                    initial = QString::fromStdString(p->expression);
        }
    std::string type;
    for (const Json& dd : m_data.value("dimensions", Json::array()))
        if (dd.value("id", "") == id)
            type = dd.value("type", "");
    auto commit = std::make_shared<std::function<void(const QString&)>>();
    *commit = [this, id, type, logical, commit](const QString& text) {
        const bool angle = type == "angle", rho = type == "rho";
        m_doc->beginTransaction("Change dimension");
        const QString value = valueText(text, angle ? "deg" : rho ? "" : "mm",
                                        angle ? cc::doc::UnitKind::Angle
                                              : rho ? cc::doc::UnitKind::Unitless : cc::doc::UnitKind::Length);
        const bool ok = apply({{"values", {{id, value.toStdString()}}}}, tr("Change dimension"));
        m_doc->commitTransaction();
        if (!ok) {
            askValue(text, logical, *commit, {}, m_lastError);
        }
    };
    // Esc (or a click away) leaves it as it was.
    askValue(initial, logical, *commit);
}

// ---- Constraints --------------------------------------------------------------------------

void SketchEditor::piercePick(const Hit& h, QPointF logical)
{
    if (h.kind == Kind::Point && (m_picks.empty() || !m_pierceSource.is_null())) {
        m_picks = {h};
    } else {
        Json source;
        for (const auto& hit : m_viewport->view()->pickList(logical)) {
            if (hit.hidden)
                continue;
            if (hit.ref.rfind("sketch:", 0) == 0) {
                const size_t slash = hit.ref.find("/curve:");
                if (slash == std::string::npos)
                    continue;
                const auto sketch = hit.ref.substr(7, slash - 7);
                if (sketch.substr(0, sketch.find('@')) == m_featureId)
                    continue;
                source = {{"sketch", sketch}, {"curve", hit.ref.substr(slash + 7)}};
            } else if (hit.ref.rfind("axis:", 0) == 0) {
                source = {{"axis", hit.ref.substr(5)}};
            } else if (hit.ref == "origin:X" || hit.ref == "origin:Y" || hit.ref == "origin:Z") {
                source = {{"axis", hit.ref.substr(7)}};
            } else if (hit.model() && hit.item.kind == cc::render::PickKind::Edge) {
                const int oi = hit.objectIndex;
                const auto* mesh = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].mesh.get() : nullptr;
                if (!mesh || hit.item.index < 0 || size_t(hit.item.index) >= mesh->edges.size())
                    continue;
                source = {{"body", hit.item.object}, {"edges", Json::array({int(mesh->edges[size_t(hit.item.index)].topoIndex)})}};
            } else {
                continue;
            }
            break;
        }
        if (source.is_null()) {
            emit status(tr("Pierce: pick a sketch point and an external curve, model edge or axis"));
            return;
        }
        m_pierceSource = std::move(source);
    }
    if (m_picks.empty() || m_pierceSource.is_null()) {
        emit status(m_picks.empty() ? tr("Pierce: now pick a point in this sketch")
                                  : tr("Pierce: now pick the external curve, model edge or axis"));
        return;
    }
    Json source = m_pierceSource;
    source["pierce"] = true;
    const Json relation = {{"type", "pierce"}, {"refs", Json::array({m_picks.front().id})}, {"source", source}};
    if (apply({{"add", {{"constraints", Json::array({relation})}}}}, tr("Pierce"))) {
        m_picks.clear();
        m_pierceSource = nullptr;
        emit status(tr("Pierce added. Pick another sketch point and external curve"));
    } else {
        m_pierceSource = nullptr; // Keep the point ready for a different source.
    }
}

bool SketchEditor::canBoxSelect()
{
    if (!m_pressed || m_dragging || m_cmdDragging || m_filletPreview || m_paste)
        return false;
    if (m_tool == Tool::Select)
        return m_pressHit.kind == Kind::None;
    if (m_tool == Tool::Dimension)
        return m_pressHit.kind == Kind::None && m_magicPoint.empty() && m_picks.size() < 2;
    if (m_tool >= Tool::Coincident && m_pressHit.kind != Kind::None)
        return false;
    if (m_panel && m_tool != Tool::Text) {
        // Free Move can still be dragged by its geometry.
        return !isMoveTool(m_tool) || m_cmdItems.empty() || m_pressHit.kind == Kind::None;
    }
    return m_tool >= Tool::Coincident || m_tool == Tool::PathLength || m_tool == Tool::Fillet;
}

void SketchEditor::selectBox(const cc::render::SelectionBox& box)
{
    const auto* s = shown();
    if (!s)
        return;
    if (m_tool == Tool::Project || m_tool == Tool::Intersect) {
        projectBox(box);
        return;
    }
    const auto* view = m_viewport->view();
    const bool toggle = box.modifiers.testFlag(Qt::ControlModifier);
    std::vector<Hit> hits;
    QPointF px;
    for (const auto& p : s->points)
        if (!s->isBuiltin(p.id) && !offCurve(*s, p.id) && view->toPixels(toWorld(p.x, p.y), px) && box.rect.contains(px))
            hits.push_back({Kind::Point, p.id, p.x, p.y});

    // Test the drawn segments in screen space. A thin crossing box can cut a
    // long line between any two samples, including on an oblique sketch.
    for (const auto& c : s->curves) {
        if (s->isBuiltin(c.id))
            continue;
        try {
            const auto points = sk::sampleCurve(*s, c, 96);
            if (points.size() < 2)
                continue;
            bool hit = !box.crossing, valid = false;
            QPointF prev;
            for (size_t i = 0; i < points.size(); ++i) {
                const bool ok = view->toPixels(toWorld(points[i][0], points[i][1]), px);
                if (i && (ok && valid && box.segment(prev, px)) == box.crossing) {
                    hit = box.crossing;
                    break;
                }
                valid = ok;
                prev = px;
            }
            if (hit)
                hits.push_back({Kind::Curve, c.id, points.front()[0], points.front()[1]});
        } catch (const std::exception&) {
            // An incomplete curve has no selectable span.
        }
    }
    if (m_tool == Tool::Select || isMoveTool(m_tool)) {
        for (const auto& t : m_texts) {
            const auto* a = s->point(t.anchor);
            if (!a)
                continue;
            const auto x = a->x + t.lo[0], y = a->y + t.lo[1], x1 = a->x + t.hi[0], y1 = a->y + t.hi[1];
            QPointF p, q, r, u;
            if (view->toPixels(toWorld(x,y), p) && view->toPixels(toWorld(x1,y), q) &&
                view->toPixels(toWorld(x1,y1), r) && view->toPixels(toWorld(x,y1), u)) {
                const bool first = box.triangle(p, q, r), last = box.triangle(p, r, u);
                if (box.crossing ? first || last : first && last)
                    hits.push_back({Kind::Text, t.id, x, y});
            }
        }
    }
    if (m_tool == Tool::Select) {
        if (!toggle && !(box.modifiers & Qt::ShiftModifier))
            m_selection.clear();
        for (const auto& h : hits)
            if (!toggle || !m_selection.erase(h.id))
                m_selection.insert(h.id);
        rebuildOverlay();
        return;
    }
    if (hits.empty())
        return;
    auto isPoint = [](const Hit& h) { return h.kind == Kind::Point; };
    auto isLine = [&](const Hit& h) {
        const auto* c = s->curve(h.id);
        return c && c->type == sk::CurveType::Line;
    };
    if (m_tool == Tool::Fillet || m_tool == Tool::Chamfer) {
        std::erase_if(hits, [&](const Hit& h) {
            std::array<double, 2> a, b;
            return !isPoint(h) || !cornerDirs(*s, h.id, a, b);
        });
        if (hits.empty()) {
            emit status(tr("Enclose the corners where two lines meet"));
            return;
        }
        if (m_tool == Tool::Fillet) {
            pickClick(hits.front(), box.rect.center());
            if (m_filletPreview)
                for (size_t i = 1; i < hits.size(); ++i)
                    m_filletPreview->on.insert(hits[i].id);
            rebuildOverlay();
            return;
        }
    }
    if (m_panel) {
        const int field = m_panel->active();
        if (field != m_fItems && m_tool != Tool::Chamfer) {
            const bool axis = field == m_fLine || field == m_fLine2 || field == m_fDir;
            std::erase_if(hits, [&](const Hit& h) { return axis ? !isLine(h) : !isPoint(h); });
            if (hits.size() == 1)
                commandPick(hits.front(), box.rect.center());
            else
                emit status(tr("Select just one reference for this field"));
            return;
        }
        std::set<std::string> added;
        auto include = [&](const std::string& id) {
            if (!added.insert(id).second)
                return;
            auto it = std::find(m_cmdItems.begin(), m_cmdItems.end(), id);
            if (it == m_cmdItems.end())
                m_cmdItems.push_back(id);
            else if (toggle)
                m_cmdItems.erase(it);
        };
        for (const auto& h : hits) {
            if (h.kind != Kind::Curve && !isMoveTool(m_tool) && m_tool != Tool::Chamfer)
                continue;
            if (m_tool == Tool::Offset && m_cmdChain && m_cmdChain->isChecked()) {
                if (!added.count(h.id))
                    for (const auto& id : chainOf(h.id, m_cmdTangent && m_cmdTangent->isChecked() ? ChainMode::Tangent : ChainMode::Connected))
                        include(id);
            } else {
                include(h.id);
            }
        }
        updateCommandPanel();
        rebuildOverlay();
        return;
    }
    if (m_tool == Tool::Pierce) {
        std::erase_if(hits, [&](const Hit& h) { return !isPoint(h); });
        if (hits.size() == 1 && m_picks.empty())
            piercePick(hits.front(), box.rect.center());
        else
            emit status(tr("Choose one sketch point and click its piercing curve"));
        rebuildOverlay();
        return;
    }
    if (m_tool == Tool::PathLength)
        std::erase_if(hits, isPoint);
    if (m_tool == Tool::Dimension) {
        if (std::any_of(hits.begin(), hits.end(), [](const Hit& h) { return h.kind == Kind::Curve; }))
            std::erase_if(hits, isPoint);
        if (hits.size() + m_picks.size() > 2) {
            emit status(tr("Select up to two items to dimension"));
            return;
        }
        for (const auto& h : hits)
            dimensionPick(h, box.rect.center());
        return;
    }
    // A crossing over ends of several long lines is a point alignment.
    if (m_tool == Tool::HorizontalVertical && box.crossing &&
        std::count_if(hits.begin(), hits.end(), isPoint) >= 2)
        std::erase_if(hits, [&](const Hit& h) { return !isPoint(h); });
    const auto prior = m_picks;
    for (const auto& h : hits) {
        auto it = std::find_if(m_picks.begin(), m_picks.end(), [&](const Hit& p) { return h.id == p.id; });
        if (it == m_picks.end())
            m_picks.push_back(h);
        else if (toggle)
            m_picks.erase(it);
    }
    if (m_tool >= Tool::Coincident && !m_picks.empty() && !tryConstraint(true)) {
        const size_t need = m_tool == Tool::Symmetric ? 3 : 2;
        if (m_picks.size() >= need) {
            m_picks = prior;
            emit status(tr("That selection cannot take this constraint"));
        } else {
            emit status(tr("Pick the remaining items to constrain"));
        }
    }
    rebuildOverlay();
}

void SketchEditor::constraintPick(const Hit& h)
{
    if (h.kind == Kind::None || h.kind == Kind::Dimension)
        return;
    if (std::any_of(m_picks.begin(), m_picks.end(), [&](const Hit& p) { return h.id == p.id; }))
        return;
    stageSupport(h);
    m_picks.push_back(h);
    if (!tryConstraint() && m_picks.size() >= (m_tool == Tool::Symmetric ? 3u : 2u)) {
        m_picks.pop_back();
        m_pickGeometry.reset();
        for (const auto& pick : m_picks)
            stageSupport(pick);
        emit status(tr("Those can't take that constraint. Pick another target."));
    }
    rebuildOverlay();
}

// A failed parallel solve can implicate an entire chain of driving dimensions.
// Offer a single, local replacement only if it solves on a private copy. Never
// guess between two perpendiculars or relax a dimension to make the lines fit.
static std::string replaceablePerpendicular(const sk::Sketch& sketch, const std::vector<std::string>& lines,
                                            const std::set<std::string>& conflicts)
{
    std::string id;
    for (const auto& k : sketch.constraints) {
        if (k.type != sk::ConstraintType::Perpendicular || !conflicts.count(k.id) || k.refs.size() != 2)
            continue;
        if (std::none_of(k.refs.begin(), k.refs.end(), [&](const auto& ref) {
                return ref == lines[0] || ref == lines[1];
            }))
            continue;
        if (!id.empty())
            return {};
        id = k.id;
    }
    if (id.empty())
        return {};
    sk::Sketch trial = sketch;
    std::erase_if(trial.constraints, [&](const auto& k) { return k.id == id; });
    trial.constraints.push_back({"$parallel", sk::ConstraintType::Parallel, lines});
    sk::SolveOptions opt;
    opt.continuation = true;
    opt.checkLast = {"$parallel"};
    const auto result = sk::solve(trial, opt);
    if (!result.ok || result.flipped || !result.collapsed.empty() || sk::changesTangent(sketch, trial) ||
        std::find(result.redundant.begin(), result.redundant.end(), "$parallel") != result.redundant.end())
        return {};
    return id;
}

bool SketchEditor::tryConstraint(bool fromSelection)
{
    const sk::Sketch* s = pickGeometry();
    if (!s)
        return false;
    std::vector<std::string> ids;
    for (const Hit& h : m_picks)
        ids.push_back(h.id);
    auto isLine = [&](const std::string& id) {
        const sk::Curve* c = s->curve(id);
        return c && c->type == sk::CurveType::Line;
    };
    auto isCirc = [&](const std::string& id) {
        const sk::Curve* c = s->curve(id);
        return c && c->type != sk::CurveType::Line;
    };
    auto isPoint = [&](const std::string& id) { return s->point(id) != nullptr; };
    auto isRound = [&](const std::string& id) {
        const sk::Curve* c = s->curve(id);
        return c && (c->type == sk::CurveType::Circle || c->type == sk::CurveType::Arc);
    };
    if (fromSelection) {
        // A box around a whole curve includes its endpoints and centre. Do
        // not treat those as additional operands of a curve constraint.
        std::set<std::string> owned;
        for (const auto& id : ids)
            if (const auto* c = s->curve(id)) {
                owned.insert({c->a, c->b, c->center, c->apex});
                owned.insert(c->poles.begin(), c->poles.end());
            }
        const bool alignPoints = m_tool == Tool::HorizontalVertical &&
            std::count_if(ids.begin(), ids.end(), [&](const auto& id) { return isPoint(id) && !owned.count(id); }) >= 2;
        std::erase_if(m_picks, [&](const Hit& h) {
            if (alignPoints)
                return !isPoint(h.id) || owned.count(h.id);
            if (isPoint(h.id) && owned.count(h.id))
                return true;
            switch (m_tool) {
            case Tool::HorizontalVertical: return !isPoint(h.id) && !isLine(h.id);
            case Tool::Parallel:
            case Tool::Collinear: return !isLine(h.id);
            case Tool::Equal: return !isLine(h.id) && !isRound(h.id);
            case Tool::Concentric: return !isPoint(h.id) && !isRound(h.id);
            case Tool::Perpendicular:
            case Tool::Tangent:
            case Tool::Curvature:
            case Tool::EqualLength: return !s->curve(h.id);
            default: return false;
            }
        });
        ids.clear();
        for (const auto& h : m_picks)
            ids.push_back(h.id);
        if (ids.empty())
            return false;
    }
    // Fix / Unfix (Fusion's one toggle): what is fixed already comes loose; the rest is fixed.
    if (m_tool == Tool::Fix && !ids.empty()) {
        std::set<std::string> fixed;
        std::vector<std::string> fixes;
        for (const Json& k : m_data.value("constraints", Json::array()))
            if (k.value("type", "") == "fix")
                for (const Json& r : k.value("refs", Json::array()))
                    if (r.is_string() && std::find(ids.begin(), ids.end(), r.get<std::string>()) != ids.end()) {
                        fixed.insert(r.get<std::string>());
                        fixes.push_back(k.value("id", ""));
                    }
        std::vector<std::string> loose;
        for (const std::string& id : ids)
            if (!fixed.count(id))
                loose.push_back(id);
        if (loose.empty()) {
            // Unfix: those fixes go (a fix holding others too keeps them).
            Json edit = {{"remove", Json::array()}};
            Json add = Json::array();
            for (const Json& k : m_data.value("constraints", Json::array()))
                if (std::find(fixes.begin(), fixes.end(), k.value("id", "")) != fixes.end()) {
                    edit["remove"].push_back(k["id"]);
                    Json rest = Json::array();
                    for (const Json& r : k.value("refs", Json::array()))
                        if (!(r.is_string() && fixed.count(r.get<std::string>())))
                            rest.push_back(r);
                    if (!rest.empty())
                        add.push_back({{"type", "fix"}, {"refs", rest}});
                }
            if (!add.empty())
                edit["add"] = {{"constraints", add}};
            apply(edit, tr("Unfix"));
        } else {
            apply({{"add", {{"constraints", Json::array({{{"type", "fix"}, {"refs", loose}}})}}}}, tr("Fix"));
        }
        m_picks.clear();
        return true;
    }
    // Several chosen first (Fusion): horizontal / vertical on each line; equal, parallel,
    // collinear, concentric across them all (each to the first).
    if (ids.size() > 2 || (m_tool == Tool::HorizontalVertical && ids.size() > 1 &&
                           std::all_of(ids.begin(), ids.end(), isLine))) {
        Json cons = Json::array();
        const bool lines = std::all_of(ids.begin(), ids.end(), isLine);
        const bool rounds = std::all_of(ids.begin(), ids.end(), isRound);
        if (m_tool == Tool::HorizontalVertical && std::all_of(ids.begin(), ids.end(), isPoint)) {
            const auto* first = s->point(ids.front());
            double xmin = first->x, xmax = xmin, ymin = first->y, ymax = ymin;
            for (const auto& id : ids) {
                const auto* p = s->point(id);
                xmin = std::min(xmin, p->x);
                xmax = std::max(xmax, p->x);
                ymin = std::min(ymin, p->y);
                ymax = std::max(ymax, p->y);
            }
            const char* type = xmax - xmin >= ymax - ymin ? "horizontal" : "vertical";
            for (size_t i = 1; i < ids.size(); ++i)
                cons.push_back({{"type", type}, {"refs", Json::array({ids.front(), ids[i]})}});
        } else if (fromSelection && m_tool == Tool::Coincident &&
                   std::count_if(ids.begin(), ids.end(), isPoint) >= int(ids.size()) - 1) {
            // One curve is the common reference for all enclosed points.
            const auto curve = std::find_if(ids.begin(), ids.end(), [&](const auto& id) { return s->curve(id); });
            const auto& anchor = curve == ids.end() ? ids.front() : *curve;
            for (const auto& id : ids)
                if (id != anchor)
                    cons.push_back({{"type", "coincident"}, {"refs", Json::array({anchor, id})}});
        } else if (fromSelection && ((m_tool == Tool::Perpendicular && lines) ||
                                     (m_tool == Tool::Tangent && isCirc(ids.front())))) {
            const char* type = m_tool == Tool::Tangent ? "tangent" : "perpendicular";
            for (size_t i = 1; i < ids.size(); ++i)
                cons.push_back({{"type", type}, {"refs", Json::array({ids.front(), ids[i]})}});
        } else if (m_tool == Tool::HorizontalVertical && lines) {
            for (const std::string& id : ids) {
                const sk::Curve* c = s->curve(id);
                const sk::Point *a = s->point(c->a), *b = s->point(c->b);
                cons.push_back({{"type", std::abs(b->x - a->x) >= std::abs(b->y - a->y) ? "horizontal" : "vertical"},
                                {"refs", Json::array({id})}});
            }
        } else if (m_tool == Tool::EqualLength && std::all_of(ids.begin(), ids.end(), [&](const std::string& id) { return s->curve(id); })) {
            for (size_t i = 1; i < ids.size(); ++i)
                cons.push_back({{"type", "equal_length"}, {"refs", Json::array({ids[0], ids[i]})}});
        } else if (((m_tool == Tool::Equal || m_tool == Tool::Parallel || m_tool == Tool::Collinear) && lines) ||
                   ((m_tool == Tool::Equal || m_tool == Tool::Concentric) && rounds)) {
            const char* t = m_tool == Tool::Equal ? "equal" : m_tool == Tool::Parallel ? "parallel"
                          : m_tool == Tool::Collinear ? "collinear" : "concentric";
            for (size_t i = 1; i < ids.size(); ++i)
                cons.push_back({{"type", t}, {"refs", Json::array({ids[0], ids[i]})}});
        }
        if (!cons.empty()) {
            apply({{"add", {{"constraints", cons}}}}, tr("Constraint"));
            m_picks.clear();
            return true;
        }
    }
    std::string type;
    std::vector<std::string> refs = ids;
    switch (m_tool) {
    case Tool::Coincident:
        if (ids.size() == 2 && (isPoint(ids[0]) || isPoint(ids[1])))
            type = "coincident";
        break;
    case Tool::HorizontalVertical:
        // A line: whichever it is nearer to. Two points: likewise.
        if (ids.size() == 1 && isLine(ids[0])) {
            const sk::Curve* c = s->curve(ids[0]);
            const sk::Point *a = s->point(c->a), *b = s->point(c->b);
            type = std::abs(b->x - a->x) >= std::abs(b->y - a->y) ? "horizontal" : "vertical";
        } else if (ids.size() == 2 && isPoint(ids[0]) && isPoint(ids[1])) {
            const sk::Point *a = s->point(ids[0]), *b = s->point(ids[1]);
            type = std::abs(b->x - a->x) >= std::abs(b->y - a->y) ? "horizontal" : "vertical";
        }
        break;
    case Tool::Parallel:
    case Tool::Perpendicular:
    case Tool::Collinear:
        if (ids.size() == 2 && isLine(ids[0]) && isLine(ids[1]))
            type = m_tool == Tool::Parallel ? "parallel" : m_tool == Tool::Perpendicular ? "perpendicular" : "collinear";
        else if (m_tool == Tool::Perpendicular && ids.size() == 2 &&
                 ((isLine(ids[0]) && isCirc(ids[1])) || (isCirc(ids[0]) && isLine(ids[1]))))
            type = "perpendicular";   // a line through a circle's centre; square to an arc's end on it
        break;
    case Tool::Tangent:
        if (ids.size() == 2 && (isCirc(ids[0]) || isCirc(ids[1])) && !isPoint(ids[0]) && !isPoint(ids[1]))
            type = "tangent";
        break;
    case Tool::Equal:
        if (ids.size() == 2 && ((isLine(ids[0]) && isLine(ids[1])) || (isRound(ids[0]) && isRound(ids[1]))))
            type = "equal";
        break;
    case Tool::EqualLength:
        if (ids.size() == 2 && s->curve(ids[0]) && s->curve(ids[1]))
            type = "equal_length";
        break;
    case Tool::Concentric:
        if (ids.size() == 2 && ((isRound(ids[0]) && isRound(ids[1])) || (isPoint(ids[0]) && isRound(ids[1])) ||
                                (isRound(ids[0]) && isPoint(ids[1]))))
            type = "concentric";
        break;
    case Tool::Midpoint:
        if (ids.size() == 2 && ((isPoint(ids[0]) && isLine(ids[1])) || (isLine(ids[0]) && isPoint(ids[1])) ||
                                (isLine(ids[0]) && isLine(ids[1]))))
            type = "midpoint";   // a point to a line's middle, or two lines' middles together
        break;
    case Tool::Symmetric:
        if (ids.size() == 3 && isLine(ids[2]))
            type = "symmetric";
        break;
    case Tool::Curvature:
        if (ids.size() == 2 && !isPoint(ids[0]) && !isPoint(ids[1]))
            type = "curvature";
        break;
    default: break;
    }
    if (type.empty())
        return false;
    if (const auto kind = sk::constraintTypeFromName(type); kind && s) {
        const auto key = sk::relationKey(*kind, ids);
        if (!key.empty())
            for (const auto& existing : s->constraints)
                if (existing.type == *kind && sk::relationKey(existing.type, existing.refs, existing.half) == key) {
                    emit status(tr("These items already have that constraint"));
                    m_picks.clear();
                    return true;
                }
    }
    Json edit = {{"add", {{"constraints", Json::array({{{"type", type}, {"refs", refs}}})}}}};
    if (type == "coincident" && !m_pickGeometry) {
        // The first picked holds where it is (its points, a curve's all), the second moves to it.
        Json hold = Json::array();
        auto holdPoint = [&](const std::string& id) {
            if (const sk::Point* p = s->point(id); p && id != sk::kOrigin)
                hold.push_back({{"point", id}, {"to", Json::array({p->x, p->y})}});
        };
        if (isPoint(ids[0]))
            holdPoint(ids[0]);
        else if (const sk::Curve* c = s->curve(ids[0]))
            for (const std::string* e : {&c->a, &c->b, &c->center})
                if (!e->empty())
                    holdPoint(*e);
        if (!hold.empty())
            edit["drag"] = hold;
    }
    const bool accepted = apply(edit, tr("Constraint"));
    if (!accepted && edit.contains("drag")) {
        edit.erase("drag");
        apply(edit, tr("Constraint"));
    } else if (!accepted && type == "parallel" && !m_pickGeometry && !m_conflicts.empty() && m_failed.empty()) {
        const auto id = replaceablePerpendicular(*s, refs, m_conflicts);
        if (!id.empty()) {
            m_conflicts = {id};
            emit status(tr("The perpendicular constraint shown in red prevents these lines from being parallel."));
            auto* menu = new QMenu(m_viewport);
            menu->setObjectName("sketch:parallel_conflict");
            menu->setAttribute(Qt::WA_DeleteOnClose);
            connect(this, &QObject::destroyed, menu, &QObject::deleteLater);
            edit["remove"] = Json::array({id});
            menu->addAction(tr("Replace Perpendicular with Parallel"), this,
                            [this, edit, id, generation = m_doc->generation()] {
                if (generation != m_doc->generation() || !m_conflicts.count(id))
                    return;
                if (apply(edit, tr("Replace Perpendicular with Parallel")))
                    emit status(tr("Replaced Perpendicular with Parallel. Undo restores the previous constraint."));
                rebuildOverlay();
            });
            menu->addAction(tr("Cancel"), menu, &QMenu::close);
            const auto at = m_viewport->view()->mapToGlobal(m_cursor.toPoint() + QPoint(12, 12));
            QTimer::singleShot(0, menu, [menu, at] { menu->popup(at); });
        }
    }
    m_picks.clear();
    return true;
}

void SketchEditor::setInfiniteLine(bool on)
{
    setTool(Tool::Line);
    m_infiniteMode = on;
    if (on)
        emit status(tr("Infinite line: click two points it goes through"));
}

void SketchEditor::setTool(Tool tool)
{
    // A tool taken up or put down (a dialog's Esc among them) is something done: the next Esc isn't the second of a
    // pair that finishes the sketch.
    m_idleEsc.invalidate();
    m_infiniteMode = false;
    m_conflicts.clear();
    m_track.clear();
    if (m_tool == Tool::Line && !m_clicks.empty())
        m_clicks.clear();
    if (m_panel)
        closeCommand();
    if (tool == Tool::Trim || tool == Tool::Extend || tool == Tool::Break)
        m_selection.clear();   // they work on what's clicked, not on a selection
    m_trimming = false;
    m_trimHits.clear();
    m_trimPath.clear();
    m_paste.reset();
    m_tool = tool;
    m_dimOptions = {};
    m_hover = {};
    m_pickGeometry.reset();
    m_clicks.clear();
    m_picks.clear();
    m_phaseDims = Json::array();
    m_chainIgnore.clear();
    m_hoverSnap.reset();
    if (isCommandTool(tool)) {
        openCommand(tool);
        rebuildOverlay();
        return;
    }
    if (tool == Tool::Move || tool == Tool::Copy || tool == Tool::Rotate || tool == Tool::Scale) {
        if (selectedItems().empty()) {
            emit status(tr("Select what to move first"));
            m_tool = Tool::Select;
        } else {
            emit status(tool == Tool::Rotate  ? tr("Click the point to rotate about")
                        : tool == Tool::Scale ? tr("Click the point to scale from")
                                              : tr("Click the base point, then where it goes"));
        }
        rebuildOverlay();
        return;
    }
    m_pierceSource = nullptr;
    if (tool == Tool::PathLength) {
        const auto* s = shown();
        for (const auto& id : m_selection)
            if (s && s->curve(id))
                m_picks.push_back({Kind::Curve, id, 0, 0});
        m_selection.clear();
        emit status(tr("Path Length: select curves, then click empty space to place the total length"));
        rebuildOverlay();
        return;
    }
    if (tool == Tool::Pierce) {
        const auto* s = shown();
        for (const auto& id : m_selection)
            if (s && s->point(id)) {
                m_picks.push_back({Kind::Point, id, 0, 0});
                break;
            }
        emit status(m_picks.empty() ? tr("Pierce: pick a sketch point and an external curve, model edge or axis")
                                  : tr("Pierce: pick the external curve, model edge or axis"));
        rebuildOverlay();
        return;
    }
    if (tool == Tool::Dimension) {
        const auto* s = shown();
        std::vector<Hit> selected;
        for (const auto& id : m_selection)
            if (s && (s->point(id) || s->curve(id)))
                selected.push_back({s->point(id) ? Kind::Point : Kind::Curve, id});
        m_selection.clear();
        m_magicPoint.clear();
        m_magicDir = -1;
        if (selected.size() <= 2)
            for (const auto& hit : selected)
                dimensionPick(hit, m_cursor);
    }
    // A constraint tool applies straight away to a selection that fits.
    if (tool >= Tool::Coincident) {
        const sk::Sketch* s = shown();
        for (const std::string& id : m_selection)
            if (s && (s->point(id) || s->curve(id)))
                m_picks.push_back({s->point(id) ? Kind::Point : Kind::Curve, id, 0, 0});
        if (!m_picks.empty() && tryConstraint(true)) {
            m_selection.clear();
            m_tool = Tool::Select;
        } else if (!m_picks.empty() && m_picks.size() < (tool == Tool::Symmetric ? 3u : 2u)) {
            m_selection.clear();
            emit status(tr("Pick the remaining items to constrain"));
        } else {
            m_picks.clear();
            emit status(tr("Pick the items to constrain"));
        }
    }
    rebuildOverlay();
}

void SketchEditor::resetTool()
{
    m_dimOptions = {};
    m_pickGeometry.reset();
    m_pierceSource = nullptr;
    clearTyped();
    m_phaseDims = Json::array();
    m_clicks.clear();
    m_picks.clear();
    m_magicPoint.clear();
    m_magicDir = -1;
    m_filletFirst.clear();
    m_tangentFrom.clear();
    m_tangentAt.clear();
    m_chainIgnore.clear();
    m_drawDragArmed = m_drawDragging = false;
    rebuildOverlay();
}

bool SketchEditor::backOut(bool selectionToo)
{
    if (m_dragging) {
        m_dragging = m_pressed = m_dragGroup = false;
        m_preview.reset();
        m_dragProfiles.clear();
        m_dragSnap.reset();
        m_dragSnapped.clear();
        rebuildOverlay();
        return true;
    }
    m_track.clear();       // (the tracking guides go, till the cursor wakes others)
    m_conflicts.clear();   // ... and what a refused edit showed red
    // A spline being clicked out: made, with the points it has (two or more); the tool stays.
    if ((m_tool == Tool::Spline || m_tool == Tool::FitSpline) && m_clicks.size() >= 2) {
        finishSpline();
        return true;
    }
    // Clicks or picks pending: they go, the tool stays (a line chain ends).
    if (!m_clicks.empty() || !m_picks.empty() || !m_filletFirst.empty() || !m_tangentFrom.empty() || anyTyped()) {
        resetTool();
        return true;
    }
    if (m_tool != Tool::Select) {
        setTool(Tool::Select);
        return true;
    }
    if (selectionToo && !m_selection.empty()) {
        m_selection.clear();
        rebuildOverlay();
        return true;
    }
    return false;
}

bool SketchEditor::isBlank() const
{
    for (const char* key : {"curves", "texts", "projections", "constraints", "dimensions", "patterns"})
        if (!m_data.value(key, Json::array()).empty())
            return false;
    return m_data.value("points", Json::object()).empty();
}

bool SketchEditor::twoClickShape() const
{
    switch (m_tool) {
    case Tool::Line:
    case Tool::MidpointLine:
    case Tool::Rectangle:
    case Tool::CenterRectangle:
    case Tool::Circle:
    case Tool::Circle2:
    case Tool::Polygon:
    case Tool::CircumPolygon: return true;
    default: return false;
    }
}

bool SketchEditor::repeatsLast(const Snap& s, QPointF logical) const
{
    if (m_clicks.empty())
        return false;
    const Snap& a = m_clicks.back();
    return (!a.point.empty() && a.point == s.point) || std::hypot(a.u - s.u, a.v - s.v) < 2 * pixelSize(logical);
}

bool SketchEditor::drawsCurves() const
{
    return placesPoints() && m_tool != Tool::Point && m_tool != Tool::Text && m_tool != Tool::Move &&
           m_tool != Tool::Copy && m_tool != Tool::Rotate && m_tool != Tool::Scale;
}

void SketchEditor::toggleCenterline()
{
    const sk::Sketch* s = shown();
    if (!s)
        return;
    if (m_tool == Tool::Line || m_tool == Tool::MidpointLine) {
        // One linetype at a time (Fusion's): midline on puts construction off, so off is always
        // back to normal lines, never to construction.
        m_centerlineMode = !m_centerlineMode;
        m_constructionMode = false;
        emit status(m_centerlineMode ? tr("Midline on: new lines are midlines") : tr("Midline off: new lines are normal"));
        rebuildOverlay();
        return;
    }
    if (drawsCurves()) {
        emit status(tr("Midlines are lines: use the line tool"));
        return;
    }
    Json patch = Json::object();
    for (const std::string& id : m_selection)
        if (const sk::Curve* c = s->curve(id); c && c->type == sk::CurveType::Line)
            patch[id] = c->centerline ? Json{{"centerline", nullptr}, {"construction", nullptr}}
                                      : Json{{"centerline", true}, {"construction", nullptr}};
    if (!patch.empty())
        apply({{"patch", patch}}, tr("Midline"));
    else
        emit status(tr("Select lines to make midlines, or press it with the line tool"));
}

void SketchEditor::toggleConstruction()
{
    const sk::Sketch* s = shown();
    if (!s)
        return;
    if (drawsCurves()) {
        // A drawing tool: what it draws next (and the curve being placed) is construction.
        m_constructionMode = !m_constructionMode;
        m_centerlineMode = false;   // (one linetype at a time)
        emit status(m_constructionMode ? tr("Construction on: new curves are construction")
                                       : tr("Construction off: new curves are normal"));
        rebuildOverlay();
        return;
    }
    Json patch = Json::object();
    for (const std::string& id : m_selection)
        if (const sk::Curve* c = s->curve(id))
            patch[id] = c->centerline ? Json{{"centerline", nullptr}, {"construction", nullptr}}
                                      : Json{{"construction", !c->construction}};
    if (!patch.empty())
        apply({{"patch", patch}}, tr("Construction"));
}

void SketchEditor::deleteSelection()
{
    if (m_selection.empty())
        return;
    Json ids = Json::array();
    std::vector<std::string> patterns;
    for (const std::string& id : m_selection) {
        if (id == sk::kOrigin)
            continue;
        ids.push_back(id);
        std::vector<std::string> pc, pp;
        if (patternParts(id, pc, pp))
            patterns.push_back(id);
    }
    if (!patterns.empty()) {
        // As Fusion: the pattern's relationship only (its copies stay, free), or its copies too.
        QMessageBox box(QMessageBox::Question, tr("Delete Pattern"),
                        tr("Delete only the pattern (its copies stay, no longer tied to the originals), or the "
                           "pattern and its copies?"),
                        QMessageBox::NoButton, m_viewport->window());
        QPushButton* keep = box.addButton(tr("Keep Copies"), QMessageBox::AcceptRole);
        QPushButton* both = box.addButton(tr("Delete Copies Too"), QMessageBox::DestructiveRole);
        box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(keep);
        box.exec();
        if (box.clickedButton() != keep && box.clickedButton() != both)
            return;
        if (box.clickedButton() == both)
            for (const std::string& id : patterns) {
                std::vector<std::string> pc, pp;
                patternParts(id, pc, pp);
                for (const auto& c : pc)
                    ids.push_back(c);
                for (const auto& p : pp)
                    ids.push_back(p);
            }
    }
    m_selection.clear();
    if (!ids.empty())
        apply({{"remove", ids}}, tr("Delete"));
}

// ---- Dragging -----------------------------------------------------------------------------

void SketchEditor::startDrag(const Hit& h, double u, double v)
{
    // A second press may arrive before the preceding edit has regenerated.
    if (m_preview && !m_dragging)
        setResult(m_doc->result(true));
    const sk::Sketch* s = m_solved.get();
    if (!s)
        return;
    m_dragStart.clear();
    m_dragRim.clear();
    m_dragProfiles.clear();
    m_dragFillTimer->stop();
    auto collect = [&](const sk::Curve& curve, std::set<std::string>& ids) {
        for (const auto* id : {&curve.a, &curve.b, &curve.center, &curve.handle0, &curve.handle1, &curve.apex})
            if (!id->empty())
                ids.insert(*id);
        ids.insert(curve.poles.begin(), curve.poles.end());
    };

    // A box can contain both a curve and its endpoints. Collect each handle
    // once, including points outside a crossing box on a selected curve.
    m_dragGroup = false;
    if (m_selection.size() > 1) {
        std::set<std::string> ids;
        size_t members = 0;
        for (const auto& id : m_selection) {
            if (s->isBuiltin(id))
                continue;
            if (const auto* c = s->curve(id); c && !c->projected)
                collect(*c, ids);
            else if (const auto* t = textOf(id))
                ids.insert(t->anchor);
            else if (s->point(id) && m_data.contains("points") && m_data["points"].contains(id))
                ids.insert(id);
            else
                continue;   // dimensions, constraints and read-only references
            ++members;
        }
        if (members > 1 && (m_selection.count(h.id) || (h.kind == Kind::Point && ids.count(h.id)))) {
            for (const auto& id : ids)
                if (const auto* p = s->point(id))
                    m_dragStart.push_back({id, {p->x, p->y}});
            m_dragGroup = !m_dragStart.empty();
        }
    }

    if (!m_dragGroup && h.kind == Kind::Curve) {
        const auto* c = s->curve(h.id);
        if (!c || c->projected)
            return;
        if (c->type == sk::CurveType::Circle) {
            // A single unconstrained rim resizes the circle. In a group it
            // is a grab handle for the same translation as every other member.
            const auto* ctr = s->point(c->center);
            bool sized = false;
            for (const sk::Dimension& dm : s->dimensions)
                sized = sized || (!dm.driven && dm.refs.size() == 1 && dm.refs[0] == c->id &&
                                  (dm.type == sk::DimensionType::Radius || dm.type == sk::DimensionType::Diameter));
            if (ctr && (!sized || ctr->fixed || !m_freePoints.count(c->center))) {
                m_dragRim = c->id;
                m_dragRimCentre = {c->center, {ctr->x, ctr->y}};
            }
        }
        if (m_dragRim.empty()) {
            std::set<std::string> ids;
            collect(*c, ids);
            for (const auto& id : ids)
                if (const auto* p = s->point(id); p && !p->fixed &&
                    (c->type != sk::CurveType::Line || m_freePoints.count(id)))
                    m_dragStart.push_back({id, {p->x, p->y}});
        }
    } else if (!m_dragGroup && h.kind == Kind::Point) {
        if (const auto* p = s->point(h.id); p && !p->fixed)
            m_dragStart.push_back({h.id, {p->x, p->y}});
    } else if (!m_dragGroup && h.kind == Kind::Text) {
        if (const auto* t = textOf(h.id))
            if (const auto* p = s->point(t->anchor); p && !p->fixed)
                m_dragStart.push_back({t->anchor, {p->x, p->y}});
    }
    if (m_dragStart.empty() && m_dragRim.empty())
        return;
    m_dragging = true;
    m_dragU0 = u;
    m_dragV0 = v;
    m_dragLastDu = m_dragLastDv = 0;
    m_dragSteps = 0;
    m_dragSnap.reset();
    m_dragSnapped.clear();
    m_preview = std::make_shared<sk::Sketch>(*s);
}

void SketchEditor::updateDrag(double u, double v)
{
    if (!m_dragging || !m_preview)
        return;
    m_dragProfiles.clear();
    if (m_display.profiles)
        m_dragFillTimer->start(100);
    sk::SolveOptions o;
    o.analyze = false;
    o.maxIterations = 25;
    if (m_dragGroup) {
        o.translateTogether = true;
        for (const auto& id : m_selection)
            if (const auto* c = m_solved->curve(id); c &&
                (c->type == sk::CurveType::Circle || c->type == sk::CurveType::Ellipse))
                o.fixedRadii.push_back(id);
    }
    if (!m_dragRim.empty()) {
        const auto& [id, center] = m_dragRimCentre;
        const auto [cx, cy] = center;
        const double travel = std::hypot(u - m_dragU0 - m_dragLastDu, v - m_dragV0 - m_dragLastDv);
        m_dragLastDu = u - m_dragU0;
        m_dragLastDv = v - m_dragV0;
        // Preserve the small offset between the press and the actual rim.
        const auto* circle = m_solved->curve(m_dragRim);
        if (!circle)
            return;
        const double radius = std::max(1e-4, circle->radius + std::hypot(u - cx, v - cy) -
                                               std::hypot(m_dragU0 - cx, m_dragV0 - cy));
        o.drag.push_back({id, cx, cy});
        o.drag.push_back({m_dragRim, cx + radius, cy});
        m_dragSteps = sketchdrag::advance(*m_preview, o, travel) ? 1 : 0;
        rebuildOverlay();
        return;
    }
    double du = u - m_dragU0, dv = v - m_dragV0;
    m_dragSnap.reset();
    m_dragSnapped.clear();
    const sk::Sketch* base = m_solved.get();
    // Pulling the middle of an anchored line moves its free end twice as
    // far. Preserve the grabbed location, capping leverage close to the pin.
    double leverage = 1;
    if (!m_dragGroup && base && m_pressHit.kind == Kind::Curve && m_dragStart.size() == 1) {
        const auto* c = base->curve(m_pressHit.id);
        if (c && c->type == sk::CurveType::Line) {
            const auto& [id, at] = m_dragStart.front();
            if (const auto* pivot = base->point(id == c->a ? c->b : c->a)) {
                const double dx = at.first - pivot->x, dy = at.second - pivot->y;
                const double length2 = dx*dx + dy*dy;
                if (length2 > 1e-12) {
                    const double grab = ((m_dragU0 - pivot->x)*dx + (m_dragV0 - pivot->y)*dy) / length2;
                    leverage = 1 / std::clamp(grab, 1. / 3., 1.);
                    du *= leverage;
                    dv *= leverage;
                }
            }
        }
    }
    if (base && m_haveCursor && !snapSuppressed()) {   // (Alt: no snapping at all)
        // What the dragged points must not snap to: themselves, their curves, and the other
        // ends of those curves.
        std::set<std::string> dragged, ignore;
        for (const auto& [id, at] : m_dragStart)
            dragged.insert(id);
        ignore = dragged;
        for (const sk::Curve& c : base->curves)
            for (const std::string* e : {&c.a, &c.b, &c.center})
                if (dragged.count(*e)) {
                    ignore.insert(c.id);
                    for (const std::string* f : {&c.a, &c.b, &c.center})
                        if (!f->empty())
                            ignore.insert(*f);
                }
        if (m_dragStart.size() == 1) {
            // Test the moving point, which can be well away from the press
            // when dragging a dimensioned circle by its rim or a line by its middle.
            const auto& at = m_dragStart[0].second;
            QPointF pick = m_cursor;
            if (m_pressHit.kind == Kind::Curve)
                m_viewport->view()->toPixels(toWorld(at.first + du, at.second + dv), pick);
            Snap sn = snapAt(pick, ignore);
            if (!sn.point.empty() || !sn.mid.empty() || !sn.curve.empty() || sn.support.is_object() || sn.grid) {
                du = sn.u - at.first;
                dv = sn.v - at.second;
                m_dragSnap = sn;
                m_dragSnapped = m_dragStart[0].first;
            }
        } else {
            // A curve (several points): the one of its points that lands nearest another point or
            // a line's midpoint, within reach, pulls the lot onto it.
            const double reach = kPointPx * pixelSize(m_cursor);
            double best = reach;
            for (const auto& [id, at] : m_dragStart) {
                const sk::Point* dp = base->point(id);
                if (!dp)
                    continue;
                const double x = at.first + du, y = at.second + dv;
                for (const sk::Point& q : base->points) {
                    if (ignore.count(q.id) || (base->isBuiltin(q.id) && q.id != sk::kOrigin))
                        continue;
                    const double d = std::hypot(q.x - x, q.y - y);
                    if (d < best) {
                        best = d;
                        Snap sn;
                        sn.point = q.id;
                        sn.u = q.x;
                        sn.v = q.y;
                        m_dragSnap = sn;
                        m_dragSnapped = id;
                    }
                }
                if (const auto* vertex = supportVertex(x, y, best)) {
                    best = std::hypot(vertex->hit.u - x, vertex->hit.v - y);
                    m_dragSnap = vertexSnap(*vertex);
                    m_dragSnapped = id;
                }
                for (const sk::Curve& c : base->curves) {
                    if (c.type != sk::CurveType::Line || ignore.count(c.id) || base->isBuiltin(c.id))
                        continue;
                    const sk::Point *a = base->point(c.a), *b = base->point(c.b);
                    if (!a || !b)
                        continue;
                    const double mx = (a->x + b->x) / 2, my = (a->y + b->y) / 2;
                    const double d = std::hypot(mx - x, my - y);
                    if (d < best) {
                        best = d;
                        Snap sn;
                        sn.mid = c.id;
                        sn.u = mx;
                        sn.v = my;
                        m_dragSnap = sn;
                        m_dragSnapped = id;
                    }
                }
            }
            // Arc centres and ends can also land on a curve or support edge.
            // Keep the point and midpoint priorities used for other curves.
            const auto* arc = !m_dragGroup && m_pressHit.kind == Kind::Curve ? base->curve(m_pressHit.id) : nullptr;
            if (!m_dragSnap && arc && arc->type == sk::CurveType::Arc) {
                double closest = kSnapOnCurvePx * pixelSize(m_cursor);
                for (const auto* id : {&arc->center, &arc->a, &arc->b}) {
                    if (!dragged.count(*id))
                        continue;
                    const auto* at = base->point(*id);
                    QPointF pick;
                    if (!at || !m_viewport->view()->toPixels(toWorld(at->x+du, at->y+dv), pick))
                        continue;
                    const Snap sn = snapAt(pick, ignore);
                    if (sn.point.empty() && sn.mid.empty() && sn.curve.empty() && !sn.support.is_object())
                        continue;
                    const double distance = std::hypot(at->x+du-sn.u, at->y+dv-sn.v);
                    if (distance + 1e-9 < closest) {
                        closest = distance;
                        m_dragSnap = sn;
                        m_dragSnapped = *id;
                    }
                }
            }
            // When the grabbed rim itself lands on a point or runs up
            // against a curve, move the arc only by the remaining radial gap.
            if (!m_dragSnap && arc && arc->type == sk::CurveType::Arc && dragged.count(arc->center)) {
                const auto shape = sk::arcShape(*base, *arc);
                const double cx = shape.cx + du, cy = shape.cy + dv;
                const double rimReach = kSnapPx * pixelSize(m_cursor);
                Snap sn = snapAt(m_cursor, ignore);
                const auto* target = base->curve(sn.curve.empty() ? sn.mid : sn.curve);
                if (target && tangentContact(*base, *target, cx, cy, rimReach, sn.u, sn.v)) {
                    sn = Snap{sn.u, sn.v};
                    sn.infer = "tangent";
                    sn.inferRef = target->id;
                    sn.label = QStringLiteral("T");
                }
                const double dx = sn.u - cx, dy = sn.v - cy, dist = std::hypot(dx, dy);
                if ((!sn.point.empty() || sn.infer == "tangent") && dist > 1e-9 &&
                    std::abs(dist - shape.r) < rimReach && angleIn(std::atan2(dy, dx), shape.start, shape.end)) {
                    du += dx * (dist - shape.r) / dist;
                    dv += dy * (dist - shape.r) / dist;
                    m_dragSnap = sn;
                    m_dragSnapped = arc->id;
                }
            }
            if (m_dragSnap)
                for (const auto& [id, at] : m_dragStart)
                    if (id == m_dragSnapped) {
                        du = m_dragSnap->u - at.first;
                        dv = m_dragSnap->v - at.second;
                    }
        }
    }
    // Subdivide sparse pointer events near small dimensions and tangencies.
    double smallest = 1e300;
    for (const sk::Dimension& dm : m_preview->dimensions)
        if (!dm.driven && dm.type != sk::DimensionType::Angle && dm.type != sk::DimensionType::Rho && std::abs(dm.value) > 1e-9)
            smallest = std::min(smallest, std::abs(dm.value));
    for (const auto& relation : m_preview->constraints)
        if (relation.type == sk::ConstraintType::Tangent)
            for (const auto& ref : relation.refs)
                if (const auto* c = m_preview->curve(ref); c && c->type == sk::CurveType::Line) {
                    const auto *a = m_preview->point(c->a), *b = m_preview->point(c->b);
                    if (a && b)
                        smallest = std::min(smallest, std::hypot(b->x-a->x, b->y-a->y));
                }
    const double stepLen = std::max(0.25 * smallest, 1e-3);
    const double far = std::hypot(du - m_dragLastDu, dv - m_dragLastDv);
    const int n = smallest < 1e299 ? std::clamp(int(std::ceil(far / stepLen)), 1, 16) : 1;
    m_dragSteps = 0;
    double startU = m_dragLastDu, startV = m_dragLastDv;
    // After a blocked pull, resume from the actual handle. Interpolating
    // through the forbidden region again can trap the handle at the limit.
    if (m_dragGroup || m_dragStart.size() == 1) {
        const auto& [id, at] = m_dragStart.front();
        if (const auto* p = m_preview->point(id)) {
            startU = p->x - at.first;
            startV = p->y - at.second;
        }
    }
    for (int k = 1; k <= n; ++k) {
        const double t = double(k) / n;
        const double su = startU + (du - startU) * t, sv = startV + (dv - startV) * t;
        sk::SolveOptions so = o;
        for (const auto& [id, at] : m_dragStart)
            so.drag.push_back({id, at.first + su, at.second + sv});
        if (!sketchdrag::advance(*m_preview, std::move(so), far / n / leverage, leverage))
            break;
        ++m_dragSteps;
    }
    // Consume the input even at a constraint limit. Repeated mouse events
    // must not build up more movement while the pointer stands still.
    m_dragLastDu = du;
    m_dragLastDv = dv;
    // Held off it by its constraints (it can't reach that grid point, point or curve): no snap
    // mark, and nothing joined on release.
    if (m_dragSnap) {
        const auto& snap = *m_dragSnap;
        double error = 1e300;
        if (const auto* p = m_preview->point(m_dragSnapped)) {
            error = std::hypot(p->x - snap.u, p->y - snap.v);
        } else if (const auto* arc = m_preview->curve(m_dragSnapped)) {
            const auto shape = sk::arcShape(*m_preview, *arc);
            const double dx = snap.u - shape.cx, dy = snap.v - shape.cy;
            if (angleIn(std::atan2(dy, dx), shape.start, shape.end))
                error = std::abs(std::hypot(dx, dy) - shape.r);
        }
        if (error > 0.5 * pixelSize(m_cursor)) {
            m_dragSnap.reset();
            m_dragSnapped.clear();
        }
    }
    rebuildOverlay();
}

void SketchEditor::endDrag()
{
    if (!m_dragging)
        return;
    m_dragging = false;
    if (!m_preview)
        return;
    if (m_dragGroup) {
        m_dragGroup = false;
        const auto& [id, at] = m_dragStart.front();
        const auto* p = m_preview->point(id);
        if (!p || std::hypot(p->x - at.first, p->y - at.second) < 1e-7) {
            m_preview.reset();
            m_dragProfiles.clear();
            m_dragSnap.reset();
            m_dragSnapped.clear();
            if (std::hypot(m_dragLastDu, m_dragLastDv) > 1e-6)
                emit status(tr("Constraints prevent moving this selection together"));
            rebuildOverlay();
            return;
        }
    }
    Json args = sketchdrag::edit(m_data, *m_preview);
    m_dragRim.clear();
    m_dragProfiles.clear();
    // Keep the displayed diameter positions in the file's usual relative
    // coordinates. Convert older absolute positions to relative ones too.
    Json patch = Json::object();
    if (m_solved)
        for (const Json& dd : m_data.value("dimensions", Json::array())) {
            const bool relative = dd.contains("off") && dd["off"].is_array() && dd["off"].size() == 2;
            if (relative ? !dd.value("doubled", false)
                         : !dd.contains("at") || !dd["at"].is_array() || dd["at"].size() != 2)
                continue;
            const std::string id = dd.value("id", "");
            for (const sk::Dimension& d : m_preview->dimensions) {
                DimFrame f;
                if (d.id != id || !dimensionFrame(*m_preview, d, f))
                    continue;
                double u, v;
                dimensionAnchor(*m_preview, d, u, v);
                const Json off = f.offset(u, v);
                if (!relative || std::hypot(off[0].get<double>() - dd["off"][0].get<double>(),
                                            off[1].get<double>() - dd["off"][1].get<double>()) > 1e-8)
                    patch[id] = {{"off", off}, {"at", nullptr}};
                break;
            }
        }
    if (!patch.empty())
        args["patch"].update(patch);
    // Dropped on a point, a midpoint or a curve: joined to it (as Fusion), if the sketch takes it.
    const std::optional<Snap> snap = std::exchange(m_dragSnap, std::nullopt);
    const std::string who = std::exchange(m_dragSnapped, std::string());
    // (Inferred: one the sketch can't take is dropped, and the drag still lands.)
    Json add = Json::object(), cons = Json::array();
    int tmp = 0;
    if (snap && !who.empty()) {
        if (snap->infer == "tangent")
            cons.push_back(inferred({{"type", "tangent"}, {"refs", Json::array({who, snap->inferRef})}}));
        else if (m_preview->curve(who))
            cons.push_back(inferred({{"type", "coincident"}, {"refs", Json::array({snap->point, who})}}));
        else
            constrainSnap(*snap, who, add, tmp, cons);
    }
    bool ok = false;
    if (!cons.empty()) {
        Json withCons = args;
        add["constraints"] = std::move(cons);
        withCons["add"] = std::move(add);
        // A snap target might itself have moved during the drag. Only keep
        // the inference if it already holds on the geometry being released.
        sk::Sketch check = *m_preview;
        for (const auto& c : withCons["add"]["constraints"]) {
            sk::Constraint extra;
            extra.id = "drag-snap-" + std::to_string(check.constraints.size());
            // A new support projection is materialised by sketch.edit.
            // Its fixed landing was checked against the displayed point above.
            if (snap->support.is_object())
                continue;
            extra.type = c["type"] == "tangent" ? sk::ConstraintType::Tangent :
                         c["type"] == "midpoint" ? sk::ConstraintType::Midpoint :
                         c["type"] == "horizontal" ? sk::ConstraintType::Horizontal :
                         c["type"] == "vertical" ? sk::ConstraintType::Vertical : sk::ConstraintType::Coincident;
            extra.refs = c["refs"].get<std::vector<std::string>>();
            check.constraints.push_back(std::move(extra));
        }
        sk::SolveOptions options;
        options.analyze = false;
        options.continuation = true;
        const auto result = sk::solve(check, options);
        bool holds = result.ok && result.moved < 1e-6;
        for (const auto& c : check.curves)
            if (const auto* was = m_preview->curve(c.id); was && std::abs(c.radius - was->radius) > 1e-6)
                holds = false;
        if (holds)
            ok = apply(withCons, tr("Drag"));
    }
    if (!ok && (args.empty() || !apply(args, tr("Drag"))))
        m_preview.reset();
    rebuildOverlay();
}

} // namespace cc::ui
