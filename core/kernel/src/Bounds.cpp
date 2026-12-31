#include "cc/kernel/Bounds.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepTools.hxx>
#include <BRepTopAdaptor_FClass2d.hxx>
#include <BRep_Tool.hxx>
#include <BndLib_Add3dCurve.hxx>
#include <Bnd_Box.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_BezierSurface.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Pnt2d.hxx>

#include <algorithm>
#include <cmath>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace cc::kernel {

namespace {

// Surfaces straight along one of their parameters (planes, cylinders, cones, extrusions, a line revolved, a B-spline of
// degree 1 one way): along that line a coordinate changes linearly, so a face's furthest point any way is on its edges.
bool extremesOnEdges(const BRepAdaptor_Surface& s)
{
    switch (s.GetType()) {
    case GeomAbs_Plane:
    case GeomAbs_Cylinder:
    case GeomAbs_Cone:
    case GeomAbs_SurfaceOfExtrusion:
        return true;
    case GeomAbs_SurfaceOfRevolution:
        return s.BasisCurve()->GetType() == GeomAbs_Line;
    case GeomAbs_BSplineSurface: {
        const Handle(Geom_BSplineSurface) b = s.BSpline();
        return (b->UDegree() == 1 && b->NbUKnots() == 2) || (b->VDegree() == 1 && b->NbVKnots() == 2);
    }
    case GeomAbs_BezierSurface: {
        const Handle(Geom_BezierSurface) b = s.Bezier();
        return b->UDegree() == 1 || b->VDegree() == 1;
    }
    default:
        return false;
    }
}

// The furthest a face reaches along +-axis, on the surface and inside the face: the best of a grid of points in it,
// climbed by Newton's method (gradient steps where the surface curves the wrong way), never leaving the face.
struct FaceClimb {
    const TopoDS_Face& face;
    BRepAdaptor_Surface surf;
    double u0 = 0, u1 = 0, v0 = 0, v1 = 0;
    std::unique_ptr<BRepTopAdaptor_FClass2d> cls;
    std::vector<gp_Pnt2d> inside;   // the grid's points that are in the face

    explicit FaceClimb(const TopoDS_Face& f) : face(f), surf(f, true) { BRepTools::UVBounds(f, u0, u1, v0, v1); }

    bool finite() const
    {
        return !Precision::IsInfinite(u0) && !Precision::IsInfinite(u1) && !Precision::IsInfinite(v0) &&
               !Precision::IsInfinite(v1) && u1 > u0 && v1 > v0;
    }

    bool in(double u, double v)
    {
        if (u < u0 || u > u1 || v < v0 || v > v1)
            return false;
        const TopAbs_State st = cls->Perform(gp_Pnt2d(u, v), false);
        return st == TopAbs_IN || st == TopAbs_ON;
    }

    void sample()
    {
        if (cls)
            return;
        cls = std::make_unique<BRepTopAdaptor_FClass2d>(face, 1e-9);
        const int n = 16;
        for (int i = 0; i <= n; ++i)
            for (int j = 0; j <= n; ++j) {
                // (Just inside the bounds: the edges themselves are counted already.)
                const double u = u0 + (u1 - u0) * (0.002 + 0.996 * i / n), v = v0 + (v1 - v0) * (0.002 + 0.996 * j / n);
                if (in(u, v))
                    inside.emplace_back(u, v);
            }
    }

    // The point found furthest along sense * axis (0 x, 1 y, 2 z); nullopt if the grid has no point in the face.
    std::optional<gp_Pnt> furthest(int axis, double sense)
    {
        sample();
        if (inside.empty())
            return std::nullopt;
        const auto value = [&](const gp_Pnt& p) { return sense * p.Coord(axis + 1); };
        // The three best of the grid, each climbed.
        std::vector<std::pair<double, gp_Pnt2d>> seeds;
        for (const gp_Pnt2d& q : inside)
            seeds.emplace_back(value(surf.Value(q.X(), q.Y())), q);
        const size_t keep = std::min<size_t>(3, seeds.size());
        std::partial_sort(seeds.begin(), seeds.begin() + long(keep), seeds.end(),
                          [](const auto& a, const auto& b) { return a.first > b.first; });
        const double du = u1 - u0, dv = v1 - v0;
        gp_Pnt best = surf.Value(seeds[0].second.X(), seeds[0].second.Y());
        double bestValue = seeds[0].first;
        for (size_t k = 0; k < keep; ++k) {
            double u = seeds[k].second.X(), v = seeds[k].second.Y(), f = seeds[k].first;
            for (int it = 0; it < 60; ++it) {
                gp_Pnt p;
                gp_Vec su, sv, suu, svv, suv;
                surf.D2(u, v, p, su, sv, suu, svv, suv);
                const double gu = sense * su.Coord(axis + 1), gv = sense * sv.Coord(axis + 1);
                const double huu = sense * suu.Coord(axis + 1), hvv = sense * svv.Coord(axis + 1), huv = sense * suv.Coord(axis + 1);
                double su_ = 0, sv_ = 0;
                const double det = huu * hvv - huv * huv;
                if (huu < 0 && det > 0) {
                    // A maximum ahead: Newton's step to it.
                    su_ = -(hvv * gu - huv * gv) / det;
                    sv_ = -(huu * gv - huv * gu) / det;
                } else {
                    // Uphill, a tenth of the face at most.
                    const double g = std::hypot(gu * du, gv * dv);
                    if (g < 1e-300)
                        break;
                    su_ = 0.1 * gu * du * du / g;
                    sv_ = 0.1 * gv * dv * dv / g;
                }
                bool moved = false;
                for (int half = 0; half < 30 && !moved; ++half, su_ *= 0.5, sv_ *= 0.5) {
                    const double un = u + su_, vn = v + sv_;
                    if (un < u0 || un > u1 || vn < v0 || vn > v1)
                        continue;
                    const double fn = value(surf.Value(un, vn));
                    // Classifying points near a spline trim can be much more expensive
                    // than evaluating the surface. Only classify an improving step.
                    if (fn > f && in(un, vn)) {
                        const bool converged = half >= 4 && fn - f < 1e-10 && surf.GetType() == GeomAbs_BSplineSurface;
                        u = un;
                        v = vn;
                        f = fn;
                        // Retain a sub-picometre improvement after repeated halving
                        // and stop this seed instead of walking along the same trim.
                        if (converged) break;
                        moved = true;
                    }
                }
                if (!moved || (std::abs(su_) < 1e-13 * du && std::abs(sv_) < 1e-13 * dv))
                    break;
            }
            if (f > bestValue) {
                bestValue = f;
                best = surf.Value(u, v);
            }
        }
        return best;
    }
};

Box3 compute(const TopoDS_Shape& shape)
{
    Bnd_Box box;
    TopTools_IndexedMapOfShape edges, vertices, faces;
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    TopExp::MapShapes(shape, TopAbs_VERTEX, vertices);
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    for (int i = 1; i <= vertices.Extent(); ++i)
        box.Add(BRep_Tool::Pnt(TopoDS::Vertex(vertices(i))));
    for (int i = 1; i <= edges.Extent(); ++i) {
        const TopoDS_Edge& e = TopoDS::Edge(edges(i));
        if (BRep_Tool::Degenerated(e) || !BRep_Tool::IsGeometric(e))
            continue;
        try {
            Bnd_Box eb;
            BndLib_Add3dCurve::AddOptimal(BRepAdaptor_Curve(e), 0.0, eb);
            eb.SetGap(0.0);   // (a spline's comes with a margin of its own)
            box.Add(eb);
        } catch (const Standard_Failure&) {
            BRepBndLib::Add(e, box, false);
        }
    }
    // Faces that may bulge past their edges: where their quick box (poles, tolerances) reaches beyond what's found so far.
    std::vector<int> curved;
    for (int i = 1; i <= faces.Extent(); ++i) {
        const TopoDS_Face& f = TopoDS::Face(faces(i));
        if (BRep_Tool::Surface(f).IsNull()) {
            BRepBndLib::Add(f, box, true);   // a mesh's: only its triangles to go by
            continue;
        }
        if (!extremesOnEdges(BRepAdaptor_Surface(f, false)))
            curved.push_back(i);
    }
    for (int i : curved) {
        const TopoDS_Face& f = TopoDS::Face(faces(i));
        Bnd_Box quick;
        BRepBndLib::Add(f, quick, false);
        if (quick.IsVoid())
            continue;
        if (box.IsVoid()) {
            box = quick;
            continue;
        }
        double q[6], b[6];
        quick.Get(q[0], q[1], q[2], q[3], q[4], q[5]);
        try {
            // The quick box includes tolerances. Tighten the search limits to
            // the convex hull of the spline poles in model coordinates. A face
            // inside the current box then needs no point-in-trim tests at all.
            TopLoc_Location location;
            const auto spline = Handle(Geom_BSplineSurface)::DownCast(BRep_Tool::Surface(f, location));
            if (!spline.IsNull()) {
                Bnd_Box poles;
                for (int u = 1; u <= spline->NbUPoles(); ++u)
                    for (int v = 1; v <= spline->NbVPoles(); ++v)
                        poles.Add(spline->Pole(u, v).Transformed(location.Transformation()));
                double limits[6];
                poles.Get(limits[0], limits[1], limits[2], limits[3], limits[4], limits[5]);
                for (int j = 0; j < 3; ++j) {
                    q[j] = std::max(q[j], limits[j]);
                    q[j + 3] = std::min(q[j + 3], limits[j + 3]);
                }
            }
            FaceClimb climb(f);
            if (!climb.finite()) {
                box.Add(quick);
                continue;
            }
            for (int axis = 0; axis < 3; ++axis)
                for (const double sense : {-1.0, 1.0}) {
                    box.Get(b[0], b[1], b[2], b[3], b[4], b[5]);
                    const double reach = sense > 0 ? q[axis + 3] - b[axis + 3] : b[axis] - q[axis];
                    if (reach <= 1e-12)
                        continue;
                    if (const auto p = climb.furthest(axis, sense))
                        box.Add(*p);
                }
        } catch (const Standard_Failure&) {
            box.Add(quick);
        }
    }
    Box3 out;
    if (box.IsVoid())
        return out;
    out.empty = false;
    box.Get(out.lo[0], out.lo[1], out.lo[2], out.hi[0], out.hi[1], out.hi[2]);
    return out;
}

} // namespace

Box3 tightBox(const TopoDS_Shape& shape)
{
    // Bodies' shapes are kept as they are between rebuilds: the last few boxes, each held with its shape (so what it
    // points at can't be freed and come back as another).
    static std::mutex m;
    static std::deque<std::pair<TopoDS_Shape, Box3>> cache;
    if (shape.IsNull())
        return {};
    {
        std::lock_guard<std::mutex> lock(m);
        for (const auto& [s, b] : cache)
            if (s.IsEqual(shape))
                return b;
    }
    const Box3 b = compute(shape);
    std::lock_guard<std::mutex> lock(m);
    cache.emplace_front(shape, b);
    if (cache.size() > 64)
        cache.pop_back();
    return b;
}

} // namespace cc::kernel

namespace cc::kernel {

TopoDS_Wire outerWire(const TopoDS_Face& face)
{
    TopoDS_Wire best;
    double size = -1;
    bool tie = false;
    int wires = 0;
    for (TopExp_Explorer ex(face, TopAbs_WIRE); ex.More(); ex.Next()) {
        ++wires;
        Bnd_Box b;
        BRepBndLib::Add(ex.Current(), b);
        const double s = b.IsVoid() ? 0 : b.SquareExtent();
        if (s > size * (1 + 1e-9) + 1e-12) {
            size = s;
            best = TopoDS::Wire(ex.Current());
            tie = false;
        } else if (s > size * (1 - 1e-9) - 1e-12) {
            tie = true;
        }
    }
    // (Two of one size, a band round a cylinder's two rims: neither holds the other; OCCT's answer is as good as any.)
    if (wires > 1 && tie)
        return BRepTools::OuterWire(face);
    return best;
}

} // namespace cc::kernel
