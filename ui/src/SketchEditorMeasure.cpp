#include "cc/ui/SketchEditor.h"
#include "cc/ui/DocumentUnits.h"
#include "SketchEditorUtils.h"
#include "cc/ui/Canvas.h"
#include "cc/render/Viewport.h"
#include "cc/sketch/Solver.h"
#include <QActionGroup>
#include <QApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QTimer>
#include <algorithm>
#include <cmath>

namespace cc::ui {
namespace sk = cc::sketch;
using Json = nlohmann::ordered_json;
using namespace sketchdetail;

QString SketchEditor::quickMeasure() const
{
    // Fusion's selection readout, in sketch mode: what one or two picked points / curves measure (sketch units, mm).
    if (m_tool != Tool::Select || m_panel || m_dragging)
        return {};
    const sk::Sketch* s = shown();
    if (!s)
        return {};
    std::vector<const sk::Point*> pts;
    std::vector<const sk::Curve*> crv;
    for (const std::string& id : m_selection) {
        if (const sk::Curve* c = s->curve(id))
            crv.push_back(c);
        else if (const sk::Point* p = s->point(id))
            pts.push_back(p);
    }
    if (pts.size() + crv.size() == 0 || pts.size() + crv.size() > 2)
        return {};
    const QString unit = units::length(*m_doc->definition());
    auto mm = [&](double v) { return units::format(v, unit); };
    auto deg = [](double rad) { return QString::number(rad * 180.0 / kPi, 'f', 2) + QStringLiteral("°"); };
    auto P = [&](const std::string& id, double& x, double& y) {
        const sk::Point* p = s->point(id);
        if (!p)
            return false;
        x = p->x;
        y = p->y;
        return true;
    };
    auto isRound = [](const sk::Curve* c) { return c->type == sk::CurveType::Circle || c->type == sk::CurveType::Arc; };
    // A circle's / arc's centre and radius.
    auto circleOf = [&](const sk::Curve* c, double& cx, double& cy, double& r) {
        if (c->type == sk::CurveType::Arc) {
            const sk::ArcShape a = sk::arcShape(*s, *c);
            cx = a.cx;
            cy = a.cy;
            r = a.r;
            return true;
        }
        r = c->radius;
        return P(c->center, cx, cy);
    };
    // A line's ends.
    auto lineOf = [&](const sk::Curve* c, double& x0, double& y0, double& x1, double& y1) {
        return c->type == sk::CurveType::Line && P(c->a, x0, y0) && P(c->b, x1, y1) && std::hypot(x1 - x0, y1 - y0) > 1e-12;
    };
    // From a point to the (unbounded) line.
    auto toLine = [&](double px, double py, const sk::Curve* l) {
        double x0, y0, x1, y1;
        lineOf(l, x0, y0, x1, y1);
        return std::abs((x1 - x0) * (py - y0) - (y1 - y0) * (px - x0)) / std::hypot(x1 - x0, y1 - y0);
    };
    auto samples = [&](const sk::Curve* c) {
        try {
            return sk::sampleCurve(*s, *c, 128);
        } catch (const std::exception&) {
            return std::vector<std::array<double, 2>>{};
        }
    };
    auto pathLength = [](const std::vector<std::array<double, 2>>& q) {
        double L = 0;
        for (size_t i = 1; i < q.size(); ++i)
            L += std::hypot(q[i][0] - q[i - 1][0], q[i][1] - q[i - 1][1]);
        return L;
    };
    QStringList parts;
    double x0, y0, x1, y1, ax, ay, bx, by;
    if (pts.size() == 1 && crv.empty()) {
        parts << tr("X %1  Y %2").arg(pts[0]->x, 0, 'f', 3).arg(pts[0]->y, 0, 'f', 3);
    } else if (crv.size() == 1 && pts.empty()) {
        const sk::Curve* c = crv[0];
        if (c->type == sk::CurveType::Line && lineOf(c, x0, y0, x1, y1)) {
            if (!c->infinite)
                parts << tr("Length %1").arg(mm(std::hypot(x1 - x0, y1 - y0)));
        } else if (c->type == sk::CurveType::Circle) {
            parts << tr("Radius %1").arg(mm(c->radius)) << tr("Ø %1").arg(mm(2 * c->radius));
        } else if (c->type == sk::CurveType::Arc) {
            const sk::ArcShape a = sk::arcShape(*s, *c);
            parts << tr("Radius %1").arg(mm(a.r)) << tr("Ø %1").arg(mm(2 * a.r)) << tr("Angle %1").arg(deg(a.end - a.start))
                  << tr("Length %1").arg(mm(a.r * (a.end - a.start)));
        } else if (c->type == sk::CurveType::Ellipse) {
            const sk::EllipseShape e = sk::ellipseShape(*s, *c);
            parts << tr("Major radius %1").arg(mm(e.major)) << tr("Minor radius %1").arg(mm(e.minor));
        } else if (const auto q = samples(c); q.size() > 1) {
            parts << tr("Length %1").arg(mm(pathLength(q)));
        }
    } else if (pts.size() == 2) {
        parts << tr("Distance %1").arg(mm(std::hypot(pts[1]->x - pts[0]->x, pts[1]->y - pts[0]->y)))
              << tr("ΔX %1  ΔY %2").arg(mm(pts[1]->x - pts[0]->x), mm(pts[1]->y - pts[0]->y));
    } else if (pts.size() == 1) {
        const sk::Point* p = pts[0];
        const sk::Curve* c = crv[0];
        if (lineOf(c, x0, y0, x1, y1)) {
            parts << tr("Distance %1 (to the line)").arg(mm(toLine(p->x, p->y, c)));
        } else if (isRound(c) && circleOf(c, ax, ay, x1)) {
            const double d = std::hypot(p->x - ax, p->y - ay);
            parts << tr("Center distance %1").arg(mm(d)) << tr("Minimum distance %1").arg(mm(std::abs(d - x1)));
        } else if (const auto q = samples(c); !q.empty()) {
            double best = 1e300;
            for (const auto& v : q)
                best = std::min(best, std::hypot(v[0] - p->x, v[1] - p->y));
            parts << tr("Minimum distance %1").arg(mm(best));
        }
    } else {
        const sk::Curve* a = crv[0];
        const sk::Curve* b = crv[1];
        if (isRound(b) && !isRound(a))
            std::swap(a, b);   // (a round one first)
        double ar = 0, br = 0;
        if (lineOf(a, x0, y0, x1, y1) && lineOf(b, ax, ay, bx, by)) {
            const double ua = std::atan2(y1 - y0, x1 - x0), ub = std::atan2(by - ay, bx - ax);
            double ang = std::fmod(std::abs(ua - ub), kPi);
            if (ang > kPi / 2)
                ang = kPi - ang;
            if (ang < 1e-6)
                parts << tr("Distance %1 (parallel)").arg(mm(toLine(ax, ay, a)));
            else
                parts << tr("Angle %1").arg(deg(ang));
        } else if (isRound(a) && isRound(b) && circleOf(a, ax, ay, ar) && circleOf(b, bx, by, br)) {
            const double d = std::hypot(bx - ax, by - ay);
            const double gap = d >= ar + br ? d - ar - br : d <= std::abs(ar - br) ? std::abs(ar - br) - d : 0.0;
            parts << tr("Center distance %1").arg(mm(d)) << tr("Minimum distance %1").arg(mm(gap));
        } else if (isRound(a) && b->type == sk::CurveType::Line && circleOf(a, ax, ay, ar)) {
            const double d = toLine(ax, ay, b);
            parts << tr("Center distance %1 (to the line)").arg(mm(d)) << tr("Minimum distance %1").arg(mm(std::max(0.0, d - ar)));
        } else {
            const auto qa = samples(a), qb = samples(b);
            double best = 1e300;
            for (const auto& u : qa)
                for (const auto& v : qb)
                    best = std::min(best, std::hypot(u[0] - v[0], u[1] - v[1]));
            if (!qa.empty() && !qb.empty())
                parts << tr("Minimum distance %1").arg(mm(best));
        }
    }
    return parts.join(QStringLiteral("   ·   "));
}

} // namespace cc::ui
