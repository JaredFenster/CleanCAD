#include "cc/ui/SketchStyle.h"

#include "cc/ui/Theme.h"

#include <BRepBuilderAPI_Copy.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Tool.hxx>
#include <Poly_Triangulation.hxx>
#include <Standard_Failure.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace cc::ui::sketchstyle {

// Every colour and width here is a token of the theme's (cc/ui/Theme.h): the sketch's states never follow the accent or the
// body colour, so a user can learn them.
namespace {
const theme::Palette& tk() { return theme::tokens(); }
} // namespace

QColor freeCurve() { return tk().sketchFree; }
QColor constrainedCurve() { return tk().sketchDone; }
QColor fixedCurve() { return tk().sketchFixed; }
QColor construction() { return tk().sketchConstruction; }
float curveWidth() { return tk().curveWidth; }
float constructionWidth() { return tk().constructionWidth; }
QColor projected() { return tk().sketchProjected; }
QColor profileFill() { return theme::withAlpha(tk().sketchFree, tk().profileAlpha); }
QColor profileHoverFill() { return theme::withAlpha(tk().sketchFree, tk().profileHoverAlpha); }
QColor pointRim() { return tk().sketchFree; }
QColor pointFill() { return tk().pointFill; }
QColor pointConstrained() { return tk().sketchDone; }
QColor dimText() { return tk().dimText; }
QColor dimLine() { return tk().dimLine; }
QColor dimArrow() { return tk().dimLine; }
QColor glyphIcon() { return tk().glyphInk; }
QColor glyphChip() { return tk().glyphChip; }
QColor glyphBorder() { return tk().glyphBorder; }
QColor glyphHalo() { return tk().sketchHalo; }
QColor halo() { return tk().sketchHalo; }
QColor axisX() { return theme::withAlpha(tk().axisX, 0.7); }
QColor axisY() { return theme::withAlpha(tk().axisY, 0.7); }
QColor originRing() { return tk().originRing; }

QImage glyph(cc::sketch::ConstraintType type, double dpr, bool halo)
{
    using T = cc::sketch::ConstraintType;
    static std::map<std::tuple<int, int, bool>, QImage> cache;
    const auto key = std::make_tuple(int(type), int(std::lround(dpr * 100)), halo);
    if (auto it = cache.find(key); it != cache.end())
        return it->second;
    // Plain line-art marks on a 20 px square, no box: the usual drafting symbols, drawn in grey
    // over a dark rim (halo) so they read on geometry, fills and the grid alike.
    const int n = int(std::ceil(kGlyphSize * dpr));
    QImage img(QSize(n, n), QImage::Format_RGBA8888_Premultiplied);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(dpr * kGlyphSize / 20.0, dpr * kGlyphSize / 20.0);   // (the marks are drawn on a 20 unit square)
        const double w = halo ? 4.4 : 1.7;
        QPen pen(theme::kCoverage, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        auto L = [&](double x0, double y0, double x1, double y1) { p.drawLine(QPointF(x0, y0), QPointF(x1, y1)); };
        switch (type) {
        case T::Horizontal:
            // A level bar between end stops: |—|
            L(4, 10, 16, 10);
            L(4, 6.5, 4, 13.5);
            L(16, 6.5, 16, 13.5);
            break;
        case T::Vertical:
            L(10, 4, 10, 16);
            L(6.5, 4, 13.5, 4);
            L(6.5, 16, 13.5, 16);
            break;
        case T::Parallel:
            L(4.5, 15.5, 10, 4.5);
            L(10, 15.5, 15.5, 4.5);
            break;
        case T::Perpendicular:
            L(3.5, 15, 16.5, 15);
            L(10, 15, 10, 4);
            break;
        case T::Tangent:
            p.drawEllipse(QPointF(10, 11.5), 4.5, 4.5);
            L(3, 7, 17, 7);
            break;
        case T::Equal:
            L(4, 7.5, 16, 7.5);
            L(4, 12.5, 16, 12.5);
            break;
        case T::Concentric:
            p.drawEllipse(QPointF(10, 10), 6.2, 6.2);
            p.drawEllipse(QPointF(10, 10), 2.6, 2.6);
            break;
        case T::Midpoint:
            p.drawPolygon(QPolygonF({QPointF(10, 4.5), QPointF(15.5, 14.5), QPointF(4.5, 14.5)}));
            break;
        case T::Collinear:
            L(3, 15, 8.5, 10.5);
            L(11.5, 9.5, 17, 5);
            if (!halo) {
                p.setBrush(theme::kCoverage);
                p.drawEllipse(QPointF(10, 10), 1.2, 1.2);
            }
            break;
        case T::Symmetric:
            L(4, 4.5, 4, 15.5);
            L(16, 4.5, 16, 15.5);
            if (!halo)
                pen.setDashPattern({1.4, 1.6});
            p.setPen(pen);
            L(10, 3, 10, 17);
            break;
        case T::Fix: {
            // A padlock.
            p.drawArc(QRectF(6.5, 3, 7, 8), 0, 180 * 16);
            L(6.5, 7, 6.5, 9);
            L(13.5, 7, 13.5, 9);
            p.drawRoundedRect(QRectF(4.5, 9, 11, 7.5), 1.2, 1.2);
            break;
        }
        case T::Rotated:
            // A circular pattern: six dots round a ring.
            for (int k = 0; k < 6; ++k) {
                const double a = k * 3.14159265358979 / 3;
                const QPointF c(10 + 5.6 * std::cos(a), 10 + 5.6 * std::sin(a));
                if (halo)
                    p.drawEllipse(c, 1.6, 1.6);
                else {
                    p.save();
                    p.setBrush(theme::kCoverage);
                    p.drawEllipse(c, 1.5, 1.5);
                    p.restore();
                }
            }
            break;
        case T::Translated:
            // A rectangular pattern: a 2 x 2 grid of squares.
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j)
                    p.drawRect(QRectF(4 + i * 7, 4 + j * 7, 5, 5));
            break;
        case T::Coincident:
            // Two points made one: a small ring around a dot.
            p.drawEllipse(QPointF(10, 10), 4.6, 4.6);
            if (!halo) {
                p.setBrush(theme::kCoverage);
                p.drawEllipse(QPointF(10, 10), 1.5, 1.5);
            }
            break;
        case T::Pierce:
            p.drawLine(QPointF(3, 14), QPointF(17, 14));
            p.drawLine(QPointF(10, 3), QPointF(10, 17));
            p.drawLine(QPointF(6, 7), QPointF(10, 3));
            p.drawLine(QPointF(14, 7), QPointF(10, 3));
            p.drawEllipse(QPointF(10, 14), 2.5, 2.5);
            break;
        case T::EqualLength:
            p.drawLine(QPointF(3, 7), QPointF(17, 7));
            p.drawLine(QPointF(3, 12), QPointF(17, 12));
            p.drawArc(QRectF(3, 3, 14, 14), 200 * 16, 130 * 16);
            break;
        case T::Curvature: {
            QPainterPath c(QPointF(3, 15));
            c.cubicTo(QPointF(10, 15), QPointF(10, 5), QPointF(17, 5));
            p.drawPath(c);
            break;
        }
        default: break;
        }
    }
    img.setDevicePixelRatio(dpr);
    cache[key] = img;
    return img;
}

const std::vector<std::array<QVector3D, 3>>& profileTriangles(const TopoDS_Face& face)
{
    // Meshed on a copy (the sketch's own face is shared with the regeneration); kept by the
    // face's identity, so an unchanged sketch is meshed once.
    static std::map<const void*, std::pair<TopoDS_Face, std::vector<std::array<QVector3D, 3>>>> cache;
    const void* key = face.TShape().get();
    if (auto it = cache.find(key); it != cache.end() && it->second.first.IsSame(face))
        return it->second.second;
    if (cache.size() > 2048)
        cache.clear();
    std::vector<std::array<QVector3D, 3>> tris;
    try {
        TopoDS_Face copy = TopoDS::Face(BRepBuilderAPI_Copy(face).Shape());
        BRepMesh_IncrementalMesh mesh(copy, 0.05, false, 0.3);
        TopLoc_Location loc;
        const Handle(Poly_Triangulation) t = BRep_Tool::Triangulation(copy, loc);
        if (!t.IsNull()) {
            const gp_Trsf tr = loc.Transformation();
            for (int i = 1; i <= t->NbTriangles(); ++i) {
                int a, b, c;
                t->Triangle(i).Get(a, b, c);
                std::array<QVector3D, 3> tri;
                const int n[3] = {a, b, c};
                for (int k = 0; k < 3; ++k) {
                    const gp_Pnt q = t->Node(n[k]).Transformed(tr);
                    tri[size_t(k)] = QVector3D(float(q.X()), float(q.Y()), float(q.Z()));
                }
                tris.push_back(tri);
            }
        }
    } catch (const Standard_Failure&) {
    }
    auto& slot = cache[key];
    slot = {face, std::move(tris)};
    return slot.second;
}

} // namespace cc::ui::sketchstyle
