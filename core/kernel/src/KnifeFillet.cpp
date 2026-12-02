// A round on a knife edge that OCCT's fillet can't build: two faces meeting at a few degrees (a helical groove's wall running
// out through a drum's flat end), where the ball has to roll far back along the wedge before it touches both faces. OCCT's
// rolling ball solves in planes square to the edge; on a wedge that curves away (round a drum) the ball's place is nowhere near
// those planes, and the faces at the edge's ends (the groove's bottom) stop short of where the round must cut. Fusion builds it,
// and what it builds is plain: everything of the wedge thinner than the ball goes, and the ball's sweep stays as its rounded end.
//
// So, by construction:
//  1. The ball's centre line C: where the two faces' surfaces, each moved the radius into the material, meet (GeomAPI_IntSS of
//     the offset surfaces, faces smoothly joined to each taken too), the stretch whose feet fall on both faces, nearest the edge.
//     When IntSS finds nothing (it misses the capstan's lower knife edge, its mirror image found fine), marched for: along each
//     iso-line of the second face, where the point the radius in from it is the radius from the first face too (a coarse grid
//     first says which faces and which way).
//  2. Its contact lines A (on the first face) and B (on the second): the feet of C's points.
//  3. D, the ruled surface from A to B (each ruling the chord between the ball's two contacts), run a little past both faces.
//     Where the faces at the edge's ends stop short (the groove's bottom, only there above the wall), the band beyond them of
//     their own surface, extended: the material on both sides of it there is what has to be cut apart. (A groove's bottom
//     that's a true cylinder, an exact coil's: the helical strip carried on past it, helixStripBand.)
//  4. The body split by D and those bands: the piece holding the knife edge is the tip, cut away.
//  5. The tube of the radius along C, clipped to the tip: the round end, joined on. Its faces are generated from the edge.
//
// Checked before it's taken: a valid solid, the tip a small piece holding the edge, the volume what the pieces add up to.
// Plain constant radii only (Ops.cpp `fillet`'s last try, an edge at a time). CLEANCAD_KNIFE_DEBUG=1: each step on stderr.
// The capstan (tests/python/test_knife_edge.py): 4 s for both ends, Fusion's volume to 1e-4.

#include "cc/kernel/Ops.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepTools.hxx>
#include <BRepTools_History.hxx>
#include <BRepLib.hxx>
#include <Geom2d_Line.hxx>
#include <gp_Vec2d.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <GProp_GProps.hxx>
#include <GeomAPI_IntSS.hxx>
#include <GeomAPI_Interpolate.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <GeomFill.hxx>
#include <GeomLProp_SLProps.hxx>
#include <GeomLib.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_BoundedSurface.hxx>
#include <Geom_Curve.hxx>
#include <Geom_OffsetSurface.hxx>
#include <Geom_Plane.hxx>
#include <gp_Pln.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <Precision.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <Standard_Failure.hxx>
#include <TColStd_HArray1OfReal.hxx>
#include <TColgp_HArray1OfPnt.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_MapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Ax2.hxx>
#include <gp_Circ.hxx>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <vector>

namespace cc::kernel {

namespace {

bool knifeDebug()
{
    static const bool on = std::getenv("CLEANCAD_KNIFE_DEBUG") != nullptr;
    return on;
}

double knifeClock()
{
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

#define KNIFE_LOG(...) \
    do { \
        if (knifeDebug()) { \
            std::fprintf(stderr, "knife fillet %.2fs: ", knifeClock()); \
            std::fprintf(stderr, __VA_ARGS__); \
            std::fputc('\n', stderr); \
        } \
    } while (0)

double volumeOf(const TopoDS_Shape& s)
{
    GProp_GProps p;
    BRepGProp::VolumeProperties(s, p);
    return p.Mass();
}

struct Foot {
    gp_Pnt p;
    gp_Dir n;          // the face's outward normal there
    double u = 0, v = 0;
    double dist = 1e100;
    bool inside = false;   // the foot falls on the face (not just its surface)
};

// The nearest point of a face's surface to x: where, its outward normal, whether it's on the face.
Foot footOn(const TopoDS_Face& f, const gp_Pnt& x)
{
    Foot out;
    const Handle(Geom_Surface) s = BRep_Tool::Surface(f);
    GeomAPI_ProjectPointOnSurf pr(x, s);
    if (!pr.IsDone() || pr.NbPoints() == 0)
        return out;
    pr.LowerDistanceParameters(out.u, out.v);
    out.p = pr.NearestPoint();
    out.dist = pr.LowerDistance();
    GeomLProp_SLProps props(s, out.u, out.v, 1, 1e-9);
    if (!props.IsNormalDefined())
        return out;
    gp_Dir n = props.Normal();
    if (f.Orientation() == TopAbs_REVERSED)
        n.Reverse();
    out.n = n;
    BRepClass_FaceClassifier fc(f, gp_Pnt2d(out.u, out.v), 1e-7);
    out.inside = fc.State() == TopAbs_IN || fc.State() == TopAbs_ON;
    return out;
}

// A helical strip on a cylinder (two of its edges straight and parallel in its parameters, slanting: helices) carried on
// `length` past the face where (uq, vq) lies beyond it: along the helix past an end (the strip's width), or across past a
// side (within `reach` of the point along it): the band an end face's surface needs past it (a B-spline strip's own
// parameters run along it; a cylinder's don't). Null if it isn't one, or the point isn't beyond it.
TopoDS_Face helixStripBand(const TopoDS_Face& face, double uq, double vq, double length, double reach)
{
    BRepAdaptor_Surface as(face, false);
    if (as.GetType() != GeomAbs_Cylinder)
        return {};
    const double R = as.Cylinder().Radius();
    const Handle(Geom_Surface) surf = BRep_Tool::Surface(face);
    std::vector<gp_Pnt2d> pts;
    std::optional<gp_Dir2d> dir;
    std::vector<double> across;
    for (TopExp_Explorer ex(face, TopAbs_EDGE); ex.More(); ex.Next()) {
        const TopoDS_Edge& e = TopoDS::Edge(ex.Current());
        double a, b;
        const Handle(Geom2d_Curve) c = BRep_Tool::CurveOnSurface(e, face, a, b);
        if (c.IsNull())
            continue;
        for (int k = 0; k <= 8; ++k)
            pts.push_back(c->Value(a + (b - a) * k / 8));
        const gp_Pnt2d p0 = c->Value(a), p1 = c->Value(b), pm = c->Value(0.5 * (a + b));
        const gp_Vec2d d(p0, p1);
        const double len = d.Magnitude();
        if (len < 1e-9 || std::abs(d.Crossed(gp_Vec2d(p0, pm))) > 1e-7 * len * len)
            continue;   // (not straight)
        if (std::abs(d.X()) < 1e-7 * len || std::abs(d.Y()) < 1e-7 * len)
            continue;   // (along the axis or round it: not a helix)
        const gp_Dir2d dd(d);
        if (!dir)
            dir = dd;
        else if (std::abs(dir->Crossed(dd)) > 1e-6)
            continue;
        across.push_back(p0.XY().Dot(gp_XY(-dir->Y(), dir->X())));
    }
    if (!dir || across.size() < 2) {
        KNIFE_LOG("not a helical strip: %d slanting straight edges of %d points", int(across.size()), int(pts.size()) / 9);
        return {};
    }
    const gp_XY D = dir->XY(), N(-dir->Y(), dir->X());
    const double w0 = *std::min_element(across.begin(), across.end()), w1 = *std::max_element(across.begin(), across.end());
    if (w1 - w0 < 1e-9)
        return {};
    double s0 = 1e300, s1 = -1e300, umid = 0;
    for (const gp_Pnt2d& p : pts) {
        s0 = std::min(s0, p.XY().Dot(D));
        s1 = std::max(s1, p.XY().Dot(D));
        umid += p.X();
    }
    umid /= double(pts.size());
    uq += 2 * M_PI * std::round((umid - uq) / (2 * M_PI));   // (the point in the face's turn)
    const gp_XY q(uq, vq);
    const double sq = q.Dot(D), wq = q.Dot(N);
    KNIFE_LOG("helical strip: %d helices, across %.6f..%.6f (the point %.6f), along %.6f..%.6f (the point %.6f)", int(across.size()),
              w0, w1, wq, s0, s1, sq);
    // Past an end along it, the strip's width; past a side (under the wall beside it), the face's run near the point.
    const double alongSpeed = std::hypot(R * dir->X(), dir->Y()), acrossSpeed = std::hypot(R * N.X(), N.Y());
    const double ds = length / alongSpeed, dw = length / acrossSpeed;
    double a0 = s0, a1 = s1, b0 = w0, b1 = w1;
    if (wq > w1 + 1e-9 || wq < w0 - 1e-9) {
        b0 = wq > w1 ? w1 : w0 - dw;
        b1 = wq > w1 ? w1 + dw : w0;
        a0 = std::max(s0, sq - reach / alongSpeed);
        a1 = std::min(s1, sq + reach / alongSpeed);
        if (a1 - a0 < 1e-9)
            return {};
    } else if (sq > s1 + 1e-9) {
        a0 = s1;
        a1 = s1 + ds;
    } else if (sq < s0 - 1e-9) {
        a0 = s0 - ds;
        a1 = s0;
    } else {
        return {};
    }
    const auto at = [&](double s, double w) { return gp_Pnt2d(D * s + N * w); };
    const gp_Pnt2d c[4] = {at(a0, b0), at(a1, b0), at(a1, b1), at(a0, b1)};
    BRepBuilderAPI_MakeWire mw;
    for (int i = 0; i < 4; ++i) {
        const gp_Pnt2d &p = c[i], &p2 = c[(i + 1) % 4];
        TopoDS_Edge e = BRepBuilderAPI_MakeEdge(new Geom2d_Line(p, gp_Dir2d(gp_Vec2d(p, p2))), surf, 0, p.Distance(p2)).Edge();
        BRepLib::BuildCurves3d(e);
        mw.Add(e);
    }
    if (!mw.IsDone())
        return {};
    BRepBuilderAPI_MakeFace mf(surf, mw.Wire(), true);
    return mf.IsDone() ? mf.Face() : TopoDS_Face();
}

// The faces joined smoothly (tangent across their shared edge) to `start`, within `reach` of `centre`; never `other`.
std::vector<TopoDS_Face> smoothChain(const TopTools_IndexedDataMapOfShapeListOfShape& ef, const TopoDS_Face& start,
                                     const TopoDS_Face& other, const gp_Pnt& centre, double reach)
{
    std::vector<TopoDS_Face> out{start};
    TopTools_MapOfShape seen;
    seen.Add(start);
    seen.Add(other);
    Bnd_Box at;
    at.Add(centre);
    for (size_t i = 0; i < out.size() && out.size() < 64; ++i) {
        for (TopExp_Explorer ex(out[i], TopAbs_EDGE); ex.More(); ex.Next()) {
            const TopoDS_Edge& e = TopoDS::Edge(ex.Current());
            if (BRep_Tool::Degenerated(e) || !ef.Contains(e))
                continue;
            for (const TopoDS_Shape& g : ef.FindFromKey(e)) {
                if (seen.Contains(g))
                    continue;
                const TopoDS_Face nf = TopoDS::Face(g);
                Bnd_Box bb;
                BRepBndLib::Add(nf, bb);
                if (bb.Distance(at) > reach)
                    continue;
                BRepAdaptor_Curve ce(e);
                const gp_Pnt m = ce.Value(0.5 * (ce.FirstParameter() + ce.LastParameter()));
                const Foot a = footOn(out[i], m), b = footOn(nf, m);
                if (a.dist > 1e-4 || b.dist > 1e-4 || a.n.Angle(b.n) > 1.0 * M_PI / 180)
                    continue;
                seen.Add(nf);
                out.push_back(nf);
            }
        }
    }
    return out;
}

// A face's surface moved `r` into the material (against its outward normal), bounded to the face's parameters.
Handle(Geom_Surface) offsetInwards(const TopoDS_Face& f, double r)
{
    const Handle(Geom_Surface) s = BRep_Tool::Surface(f);
    double u0, u1, v0, v1, U0, U1, V0, V1;
    BRepTools::UVBounds(f, u0, u1, v0, v1);
    s->Bounds(U0, U1, V0, V1);
    if (!s->IsUPeriodic()) {
        u0 = std::max(u0, U0);
        u1 = std::min(u1, U1);
    }
    if (!s->IsVPeriodic()) {
        v0 = std::max(v0, V0);
        v1 = std::min(v1, V1);
    }
    if (Handle(Geom_Plane) pl = Handle(Geom_Plane)::DownCast(s); !pl.IsNull()) {
        gp_Pln moved = pl->Pln();
        gp_Dir n = moved.Axis().Direction();
        if (f.Orientation() == TopAbs_REVERSED)
            n.Reverse();
        moved.Translate(gp_Vec(n) * -r);
        return new Geom_Plane(moved);
    }
    Handle(Geom_RectangularTrimmedSurface) t = new Geom_RectangularTrimmedSurface(s, u0, u1, v0, v1);
    return new Geom_OffsetSurface(t, f.Orientation() == TopAbs_REVERSED ? r : -r);
}

Handle(Geom_BSplineCurve) through(const std::vector<gp_Pnt>& pts, const Handle(TColStd_HArray1OfReal)& params)
{
    Handle(TColgp_HArray1OfPnt) a = new TColgp_HArray1OfPnt(1, int(pts.size()));
    for (size_t i = 0; i < pts.size(); ++i)
        a->SetValue(int(i) + 1, pts[i]);
    GeomAPI_Interpolate in(a, params, false, 1e-9);
    in.Perform();
    if (!in.IsDone())
        return nullptr;
    return in.Curve();
}

TopAbs_State stateIn(const TopoDS_Shape& solid, const gp_Pnt& p, double tol = 1e-7)
{
    BRepClass3d_SolidClassifier c(solid, p, tol);
    return c.State();
}

struct CentreRun {
    Handle(Geom_Curve) curve;
    double t0 = 0, t1 = 0;
    double near = 1e100;
    TopoDS_Face a, b;
};

} // namespace

// One knife edge rounded by construction (above). False when it doesn't apply or what it makes doesn't check out.
bool knifeFillet(const TopoDS_Shape& shape, const TopoDS_Edge& E, double r, OpResult& out)
{
    try {
        if (!(r > 0) || BRep_Tool::Degenerated(E))
            return false;
        TopTools_IndexedDataMapOfShapeListOfShape ef, vf;
        TopExp::MapShapesAndUniqueAncestors(shape, TopAbs_EDGE, TopAbs_FACE, ef);
        TopExp::MapShapesAndUniqueAncestors(shape, TopAbs_VERTEX, TopAbs_FACE, vf);
        if (!ef.Contains(E) || ef.FindFromKey(E).Size() != 2)
            return false;
        TopoDS_Face F1 = TopoDS::Face(ef.FindFromKey(E).First());
        TopoDS_Face F2 = TopoDS::Face(ef.FindFromKey(E).Last());
        if (F1.IsSame(F2))
            return false;
        // A flat face first: the march below goes along the second face's iso-lines, which a plane's don't follow the
        // wedge (whichever way round the edge happens to list them).
        if (BRepAdaptor_Surface(F2, false).GetType() == GeomAbs_Plane && BRepAdaptor_Surface(F1, false).GetType() != GeomAbs_Plane)
            std::swap(F1, F2);

        BRepAdaptor_Curve ec(E);
        const double ef0 = ec.FirstParameter(), ef1 = ec.LastParameter(), em = 0.5 * (ef0 + ef1);
        gp_Pnt Pm;
        gp_Vec tE;
        ec.D1(em, Pm, tE);
        if (tE.Magnitude() < 1e-12)
            return false;
        tE.Normalize();
        const double len = GCPnts_AbscissaPoint::Length(ec);
        const Foot n1 = footOn(F1, Pm), n2 = footOn(F2, Pm);
        if (n1.dist > 1e-4 || n2.dist > 1e-4)
            return false;
        // The wedge's angle inside the material: a knife edge only (a few degrees up to 30).
        const double wedge = M_PI - n1.n.Angle(n2.n);
        if (!(wedge > 1e-3 && wedge < 30 * M_PI / 180)) {
            KNIFE_LOG("not a knife edge (%.2f deg)", wedge * 180 / M_PI);
            return false;
        }
        const double setback = r / std::tan(0.5 * wedge);
        const double reach = 1.5 * setback + len + 6 * r;
        KNIFE_LOG("wedge %.3f deg, setback %.4f, reach %.4f", wedge * 180 / M_PI, setback, reach);

        const std::vector<TopoDS_Face> chain1 = smoothChain(ef, F1, F2, Pm, reach);
        const std::vector<TopoDS_Face> chain2 = smoothChain(ef, F2, F1, Pm, reach);
        KNIFE_LOG("chains %zu and %zu faces", chain1.size(), chain2.size());

        // 1. The ball's centre line.
        const double rtol = 1e-5 + 1e-4 * r;
        std::optional<CentreRun> best;
        Bnd_Box at;
        at.Add(Pm);
        for (const TopoDS_Face& fa : chain1) {
            Bnd_Box ba;
            BRepBndLib::Add(fa, ba);
            ba.Enlarge(2 * r);
            const Handle(Geom_Surface) oa = offsetInwards(fa, r);
            for (const TopoDS_Face& fb : chain2) {
                Bnd_Box bb;
                BRepBndLib::Add(fb, bb);
                bb.Enlarge(2 * r);
                if (ba.IsOut(bb))
                    continue;
                const Handle(Geom_Surface) ob = offsetInwards(fb, r);
                GeomAPI_IntSS ss(oa, ob, 1e-7);
                if (ss.IsDone() && ss.NbLines() == 0)
                    ss.Perform(ob, oa, 1e-7);
                if (knifeDebug()) {
                    double x0, y0, z0, x1, y1, z1;
                    bb.Get(x0, y0, z0, x1, y1, z1);
                    KNIFE_LOG(" pair: done %d, %d lines; b box z %.3f..%.3f", int(ss.IsDone()), ss.IsDone() ? ss.NbLines() : -1, z0, z1);
                }
                if (!ss.IsDone())
                    continue;
                for (int i = 1; i <= ss.NbLines(); ++i) {
                    const Handle(Geom_Curve) c = ss.Line(i);
                    double t0 = c->FirstParameter(), t1 = c->LastParameter();
                    if (Precision::IsInfinite(t0) || Precision::IsInfinite(t1)) {
                        t0 = std::max(t0, -1e4);
                        t1 = std::min(t1, 1e4);
                    }
                    auto valid = [&](double t) {
                        const gp_Pnt X = c->Value(t);
                        if (X.Distance(Pm) > reach)
                            return false;
                        const Foot A = footOn(fa, X), B = footOn(fb, X);
                        return std::abs(A.dist - r) < rtol && std::abs(B.dist - r) < rtol && A.inside && B.inside;
                    };
                    const int N = 600;
                    std::vector<char> ok(N + 1);
                    int nOk = 0;
                    for (int k = 0; k <= N; ++k)
                        nOk += ok[k] = valid(t0 + (t1 - t0) * k / N);
                    if (knifeDebug()) {
                        const gp_Pnt X = c->Value(0.5 * (t0 + t1));
                        const Foot A = footOn(fa, X), B = footOn(fb, X);
                        KNIFE_LOG("  line %d: [%g, %g], %d valid; middle (%.3f %.3f %.3f) feet %.5f %d / %.5f %d", i, t0, t1, nOk,
                                  X.X(), X.Y(), X.Z(), A.dist, int(A.inside), B.dist, int(B.inside));
                    }
                    for (int k = 0; k <= N;) {
                        if (!ok[k]) {
                            ++k;
                            continue;
                        }
                        int j = k;
                        while (j < N && ok[j + 1])
                            ++j;
                        // The run's ends found closely.
                        auto edgeOf = [&](double in, double outside) {
                            for (int it = 0; it < 40; ++it) {
                                const double m = 0.5 * (in + outside);
                                (valid(m) ? in : outside) = m;
                            }
                            return in;
                        };
                        const double h = (t1 - t0) / N;
                        const double a0 = k > 0 ? edgeOf(t0 + h * k, t0 + h * (k - 1)) : t0;
                        const double a1 = j < N ? edgeOf(t0 + h * j, t0 + h * (j + 1)) : t1;
                        double near = 1e100;
                        for (int q = 0; q <= 8; ++q)
                            near = std::min(near, c->Value(a0 + (a1 - a0) * q / 8).Distance(Pm));
                        if (a1 > a0 && (!best || near < best->near))
                            best = CentreRun{c, a0, a1, near, fa, fb};
                        k = j + 1;
                    }
                }
            }
        }
        // Else marched for: along each iso-line of a face of the second chain, where the point the radius in from it is
        // the radius from the first face too (both ways round the face's parameters; the way giving more is taken).
        if (!best) {
            for (const TopoDS_Face& fb : chain2) {
                const Handle(Geom_Surface) sb = BRep_Tool::Surface(fb);
                double u0, u1, v0, v1;
                BRepTools::UVBounds(fb, u0, u1, v0, v1);
                for (const TopoDS_Face& fa : chain1) {
                    // A coarse look first: the fit's sign over a grid of the face. Marched only along the way it changes.
                    auto fitAt = [&](double uu, double vv, bool& ok) {
                        ok = false;
                        GeomLProp_SLProps pr(sb, uu, vv, 1, 1e-9);
                        if (!pr.IsNormalDefined())
                            return 0.0;
                        gp_Dir n = pr.Normal();
                        if (fb.Orientation() == TopAbs_REVERSED)
                            n.Reverse();
                        const gp_Pnt X = pr.Value().Translated(gp_Vec(n) * -r);
                        if (X.Distance(Pm) > reach)
                            return 0.0;
                        const Foot A = footOn(fa, X);
                        ok = A.inside && A.dist < 1e99;
                        return (gp_Vec(A.p, X).Dot(gp_Vec(A.n)) < 0 ? 1.0 : -1.0) * A.dist - r;
                    };
                    const int G = 12;
                    std::vector<double> grid((G + 1) * (G + 1));
                    std::vector<char> gridOk((G + 1) * (G + 1));
                    for (int i = 0; i <= G; ++i)
                        for (int j = 0; j <= G; ++j) {
                            bool ok;
                            grid[i * (G + 1) + j] = fitAt(u0 + (u1 - u0) * i / G, v0 + (v1 - v0) * j / G, ok);
                            gridOk[i * (G + 1) + j] = ok;
                        }
                    auto changes = [&](bool alongV) {
                        int n = 0;
                        for (int i = 0; i <= G; ++i)
                            for (int j = 0; j < G; ++j) {
                                const int a = alongV ? i * (G + 1) + j : j * (G + 1) + i;
                                const int b = alongV ? a + 1 : a + (G + 1);
                                n += gridOk[a] && gridOk[b] && (grid[a] > 0) != (grid[b] > 0);
                            }
                        return n;
                    };
                    std::vector<gp_Pnt> bestRoots;
                    for (const bool alongV : {true, false}) {
                        if (changes(alongV) == 0)
                            continue;
                        const int K = 32, Nv = 96;
                        std::vector<gp_Pnt> roots;
                        for (int k = 0; k <= K; ++k) {
                            const double iso = alongV ? u0 + (u1 - u0) * k / K : v0 + (v1 - v0) * k / K;
                            // The centre candidate at w along the iso-line, and how far off fitting it is (signed).
                            auto centre = [&](double w, gp_Pnt& X, bool& ok) {
                                const double uu = alongV ? iso : w, vv = alongV ? w : iso;
                                ok = false;
                                GeomLProp_SLProps pr(sb, uu, vv, 1, 1e-9);
                                if (!pr.IsNormalDefined())
                                    return 0.0;
                                gp_Dir n = pr.Normal();
                                if (fb.Orientation() == TopAbs_REVERSED)
                                    n.Reverse();
                                X = pr.Value().Translated(gp_Vec(n) * -r);
                                if (X.Distance(Pm) > reach)
                                    return 0.0;
                                BRepClass_FaceClassifier fc(fb, gp_Pnt2d(uu, vv), 1e-7);
                                if (fc.State() == TopAbs_OUT)
                                    return 0.0;
                                const Foot A = footOn(fa, X);
                                ok = A.inside && A.dist < 1e99;
                                // On the material side of the first face: positive distance; past it: negative.
                                const double side = gp_Vec(A.p, X).Dot(gp_Vec(A.n)) < 0 ? 1.0 : -1.0;
                                return side * A.dist - r;
                            };
                            const double w0 = alongV ? v0 : u0, w1 = alongV ? v1 : u1;
                            double prevW = 0, prevG = 0;
                            bool prevOk = false;
                            double bestNear = 1e100;
                            gp_Pnt bestX;
                            for (int q = 0; q <= Nv; ++q) {
                                const double w = w0 + (w1 - w0) * q / Nv;
                                gp_Pnt X;
                                bool ok;
                                const double g = centre(w, X, ok);
                                if (ok && prevOk && (g > 0) != (prevG > 0)) {
                                    double lo = prevW, hi = w, glo = prevG;
                                    gp_Pnt Y = X;
                                    bool good = true;
                                    for (int it = 0; it < 50; ++it) {
                                        const double m = 0.5 * (lo + hi);
                                        bool okm;
                                        const double gm = centre(m, Y, okm);
                                        if (!okm) {
                                            good = false;
                                            break;
                                        }
                                        if ((gm > 0) == (glo > 0)) {
                                            lo = m;
                                            glo = gm;
                                        } else {
                                            hi = m;
                                        }
                                    }
                                    if (good) {
                                        bool okm;
                                        const double gm = centre(0.5 * (lo + hi), Y, okm);
                                        if (okm && std::abs(gm) < rtol && Y.Distance(Pm) < bestNear) {
                                            bestNear = Y.Distance(Pm);
                                            bestX = Y;
                                        }
                                    }
                                }
                                prevW = w;
                                prevG = g;
                                prevOk = ok;
                            }
                            if (bestNear < 1e99)
                                roots.push_back(bestX);
                        }
                        KNIFE_LOG("  marched (%s): %zu of %d iso-lines", alongV ? "along v" : "along u", roots.size(), K + 1);
                        if (roots.size() > bestRoots.size())
                            bestRoots = roots;
                    }
                    if (bestRoots.size() < 4)
                        continue;
                    // A curve through them, in the iso-lines' order.
                    std::vector<gp_Pnt> pts{bestRoots.front()};
                    for (size_t i = 1; i < bestRoots.size(); ++i)
                        if (bestRoots[i].Distance(pts.back()) > 1e-7)
                            pts.push_back(bestRoots[i]);
                    if (pts.size() < 4)
                        continue;
                    Handle(TColStd_HArray1OfReal) pp = new TColStd_HArray1OfReal(1, int(pts.size()));
                    double s0 = 0;
                    pp->SetValue(1, 0);
                    for (size_t i = 1; i < pts.size(); ++i) {
                        s0 += pts[i].Distance(pts[i - 1]);
                        pp->SetValue(int(i) + 1, s0);
                    }
                    const Handle(Geom_BSplineCurve) c = through(pts, pp);
                    if (c.IsNull())
                        continue;
                    double near = 1e100;
                    for (const gp_Pnt& q : pts)
                        near = std::min(near, q.Distance(Pm));
                    if (!best || near < best->near)
                        best = CentreRun{Handle(Geom_Curve)(c), c->FirstParameter(), c->LastParameter(), near, fa, fb};
                }
            }
        }
        if (!best) {
            KNIFE_LOG("no centre line found");
            return false;
        }
        const CentreRun& run = *best;

        // 2. Stations along it: the centre, and its feet on the two faces.
        const int M = 24;
        std::vector<gp_Pnt> C, A, B;
        for (int k = 0; k <= M; ++k) {
            const gp_Pnt X = run.curve->Value(run.t0 + (run.t1 - run.t0) * k / M);
            const Foot fa = footOn(run.a, X), fb = footOn(run.b, X);
            if (std::abs(fa.dist - r) > 10 * rtol || std::abs(fb.dist - r) > 10 * rtol)
                return false;
            C.push_back(X);
            A.push_back(fa.p);
            B.push_back(fb.p);
        }
        double runLength = 0;
        for (int k = 1; k <= M; ++k)
            runLength += C[k].Distance(C[k - 1]);
        if (runLength < 1e-6)
            return false;
        KNIFE_LOG("centre line %.4f long, %.4f from the edge's middle", runLength, run.near);

        // Each line run on past its ends, straight, so what's cut and added reaches past the faces it stops at.
        const double ext = std::max(3 * r, 0.25 * runLength);
        const gp_Vec T0 = gp_Vec(C[1], C[0]).Normalized(), T1 = gp_Vec(C[M - 1], C[M]).Normalized();
        // (Points spaced as the stations are: an interpolation through uneven gaps wiggles.)
        const int nExt = std::clamp(int(std::ceil(ext / (runLength / M))), 1, 4 * M);
        auto extended = [&](const std::vector<gp_Pnt>& P) {
            std::vector<gp_Pnt> e;
            for (int i = nExt; i >= 1; --i)
                e.push_back(P.front().Translated(T0 * (ext * i / nExt)));
            e.insert(e.end(), P.begin(), P.end());
            for (int i = 1; i <= nExt; ++i)
                e.push_back(P.back().Translated(T1 * (ext * i / nExt)));
            return e;
        };
        const std::vector<gp_Pnt> Ce = extended(C), Ae = extended(A), Be = extended(B);
        Handle(TColStd_HArray1OfReal) params = new TColStd_HArray1OfReal(1, int(Ce.size()));
        double acc = 0;
        params->SetValue(1, 0);
        for (size_t i = 1; i < Ce.size(); ++i) {
            acc += Ce[i].Distance(Ce[i - 1]);
            params->SetValue(int(i) + 1, acc);
        }

        // 3. D: the chords from A to B, run past both faces.
        std::vector<gp_Pnt> Ad, Bd;
        double chord = 0;
        for (size_t i = 0; i < Ce.size(); ++i) {
            gp_Vec u(Ae[i], Be[i]);
            chord = std::max(chord, u.Magnitude());
            if (u.Magnitude() < 1e-9)
                return false;
            u.Normalize();
            Ad.push_back(Ae[i].Translated(-u * r));
            Bd.push_back(Be[i].Translated(u * r));
        }
        const Handle(Geom_BSplineCurve) cA = through(Ad, params), cB = through(Bd, params), cC = through(Ce, params);
        if (cA.IsNull() || cB.IsNull() || cC.IsNull())
            return false;
        const Handle(Geom_Surface) dSurf = GeomFill::Surface(cA, cB);
        if (dSurf.IsNull())
            return false;
        const TopoDS_Face Dface = BRepBuilderAPI_MakeFace(dSurf, Precision::Confusion()).Face();

        TopTools_ListOfShape tools;
        tools.Append(Dface);

        // The faces at the edge's ends that stop short of the cut: a band of their surface beyond them.
        const double bandLength = 4 * r + 2 * chord;
        TopoDS_Vertex V0, V1;
        TopExp::Vertices(E, V0, V1);
        TopTools_MapOfShape endFaces;
        for (const TopoDS_Vertex& V : {V0, V1}) {
            if (V.IsNull() || !vf.Contains(V))
                continue;
            for (const TopoDS_Shape& g : vf.FindFromKey(V)) {
                const TopoDS_Face F0 = TopoDS::Face(g);
                if (F0.IsSame(F1) || F0.IsSame(F2) || !endFaces.Add(F0))
                    continue;
                Handle(Geom_Surface) s0 = BRep_Tool::Surface(F0);
                double ou0, ou1, ov0, ov1;
                Handle(Geom_Surface) ext0;
                Handle(Geom_BSplineSurface) bs = Handle(Geom_BSplineSurface)::DownCast(s0);
                if (!bs.IsNull()) {
                    bs->Bounds(ou0, ou1, ov0, ov1);
                    Handle(Geom_BoundedSurface) grown = Handle(Geom_BSplineSurface)::DownCast(bs->Copy());
                    for (const bool inU : {true, false})
                        for (const bool after : {false, true})
                            GeomLib::ExtendSurfByLength(grown, bandLength, 1, inU, after);
                    // The original keeps its parameters in the grown surface (checked).
                    if (grown->Value(ou0, ov0).Distance(bs->Value(ou0, ov0)) > 1e-7 ||
                        grown->Value(ou1, ov1).Distance(bs->Value(ou1, ov1)) > 1e-7) {
                        KNIFE_LOG("an end face's extension moved its parameters");
                        continue;
                    }
                    ext0 = grown;
                } else {
                    // An analytic surface: the face's own parameter box is where it stops.
                    BRepTools::UVBounds(F0, ou0, ou1, ov0, ov1);
                    Handle(Geom_RectangularTrimmedSurface) tr = Handle(Geom_RectangularTrimmedSurface)::DownCast(s0);
                    ext0 = tr.IsNull() ? s0 : tr->BasisSurface();
                }
                // Which end of the run it's at: the chord's middle there lies on its surface.
                double bestDist = 1e100, uq = 0, vq = 0;
                gp_Pnt Q;
                for (const int k : {0, M}) {
                    const gp_Pnt q((A[k].XYZ() + B[k].XYZ()) * 0.5);
                    GeomAPI_ProjectPointOnSurf pr(q, ext0);
                    if (!pr.IsDone() || pr.NbPoints() == 0)
                        continue;
                    if (pr.LowerDistance() < bestDist) {
                        bestDist = pr.LowerDistance();
                        pr.LowerDistanceParameters(uq, vq);
                        Q = q;
                    }
                }
                if (bestDist > 0.05 * r)
                    continue;
                // Material on both sides of it there: it stops short, and the cut must go on along its surface.
                GeomLProp_SLProps props(ext0, uq, vq, 1, 1e-9);
                if (!props.IsNormalDefined())
                    continue;
                const gp_Vec nq(props.Normal());
                const double probe = 0.25 * std::min(r, chord);
                if (stateIn(shape, Q.Translated(nq * probe)) != TopAbs_IN || stateIn(shape, Q.Translated(-nq * probe)) != TopAbs_IN)
                    continue;
                // A helical strip on a cylinder (an exact coil's groove bottom: Primitive.cpp screwedPolygon): its own
                // parameters don't run along it, so the band is the strip carried on along the helix past the face.
                if (const auto strip = helixStripBand(F0, uq, vq, bandLength, reach); !strip.IsNull()) {
                    tools.Append(strip);
                    KNIFE_LOG("end face: a helical strip's band beyond it");
                    continue;
                }
                double eu0, eu1, ev0, ev1;
                ext0->Bounds(eu0, eu1, ev0, ev1);
                const double eps = 1e-9;
                // Each band on the surface grown that way only (grown all round, a B-spline's band came out a surface Offset
                // Face's slab couldn't follow: a third of the band's slab went missing).
                auto grownOn = [&](bool inU, bool after) -> Handle(Geom_Surface) {
                    if (bs.IsNull())
                        return ext0;
                    Handle(Geom_BoundedSurface) g = Handle(Geom_BSplineSurface)::DownCast(bs->Copy());
                    GeomLib::ExtendSurfByLength(g, bandLength, 1, inU, after);
                    if (g->Value(ou0, ov0).Distance(bs->Value(ou0, ov0)) > 1e-7 || g->Value(ou1, ov1).Distance(bs->Value(ou1, ov1)) > 1e-7)
                        return ext0;
                    return g;
                };
                auto band = [&](const Handle(Geom_Surface)& on, double bu0, double bu1, double bv0, double bv1) {
                    tools.Append(BRepBuilderAPI_MakeFace(on, bu0, bu1, bv0, bv1, Precision::Confusion()).Face());
                };
                // Past which side of it (a parameter step the band's length, roughly, from the surface's speed).
                GeomLProp_SLProps d1(ext0, uq, vq, 1, 1e-9);
                const double su = std::max(d1.D1U().Magnitude(), 1e-12), sv = std::max(d1.D1V().Magnitude(), 1e-12);
                const double du = bandLength / su, dv = bandLength / sv;
                auto clampU = [&](double u) { return ext0->IsUPeriodic() ? u : std::clamp(u, eu0, eu1); };
                auto clampV = [&](double v) { return ext0->IsVPeriodic() ? v : std::clamp(v, ev0, ev1); };
                int added = 0;
                if (vq < ov0 - eps) {
                    band(grownOn(false, false), ou0, ou1, clampV(ov0 - dv), ov0);
                    ++added;
                }
                if (vq > ov1 + eps) {
                    band(grownOn(false, true), ou0, ou1, ov1, clampV(ov1 + dv));
                    ++added;
                }
                if (uq < ou0 - eps) {
                    band(grownOn(true, false), clampU(ou0 - du), ou0, ov0, ov1);
                    ++added;
                }
                if (uq > ou1 + eps) {
                    band(grownOn(true, true), ou1, clampU(ou1 + du), ov0, ov1);
                    ++added;
                }
                KNIFE_LOG("end face: %d band(s) beyond it", added);
            }
        }

        // A point in the wedge near the edge: a step along the first face towards the ball, halfway up to the second.
        gp_Vec d1 = gp_Vec(n1.n).Crossed(tE);
        if (d1.Magnitude() < 1e-12)
            return false;
        d1.Normalize();
        const gp_Pnt Cm = C[M / 2];
        if (d1.Dot(gp_Vec(Pm, Cm)) < 0)
            d1.Reverse();
        gp_Pnt tipPoint;
        bool tipFound = false;
        for (double step = 0.1 * setback; step > 1e-3 * setback && !tipFound; step *= 0.5) {
            const Foot on1 = footOn(F1, Pm.Translated(d1 * step));
            const Foot on2 = footOn(F2, on1.p);
            if (!on1.inside || !on2.inside)
                continue;
            tipPoint = gp_Pnt((on1.p.XYZ() + on2.p.XYZ()) * 0.5);
            tipFound = on1.p.Distance(on2.p) > 1e-6 && stateIn(shape, tipPoint) == TopAbs_IN;
        }
        if (!tipFound) {
            KNIFE_LOG("no point found inside the wedge");
            return false;
        }

        // 4. The tip: the piece the cuts make that holds the edge.
        BRepAlgoAPI_Splitter split;
        TopTools_ListOfShape args;
        args.Append(shape);
        split.SetArguments(args);
        split.SetTools(tools);
        split.SetRunParallel(true);
        split.Build();
        if (!split.IsDone()) {
            KNIFE_LOG("the split failed");
            return false;
        }
        TopoDS_Shape tip;
        for (TopExp_Explorer ex(split.Shape(), TopAbs_SOLID); ex.More(); ex.Next())
            if (stateIn(ex.Current(), tipPoint) == TopAbs_IN) {
                tip = ex.Current();
                break;
            }
        const double v0 = volumeOf(shape);
        const double vTip = tip.IsNull() ? 0 : volumeOf(tip);
        KNIFE_LOG("tip %.6f of %.4f", vTip, v0);
        if (tip.IsNull() || !(vTip > 0) || vTip > 0.2 * v0 || stateIn(tip, Pm, 1e-5) == TopAbs_OUT) {
            KNIFE_LOG("no tip piece cut apart");
            return false;
        }

        // 5. The ball's sweep along C, clipped to the tip: the round end, joined on.
        const TopoDS_Edge spineEdge = BRepBuilderAPI_MakeEdge(cC).Edge();
        const TopoDS_Wire spine = BRepBuilderAPI_MakeWire(spineEdge).Wire();
        gp_Pnt c0;
        gp_Vec t0;
        cC->D1(cC->FirstParameter(), c0, t0);
        const gp_Circ circ(gp_Ax2(c0, gp_Dir(t0)), r);
        const TopoDS_Wire ring = BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(circ).Edge()).Wire();
        // Swept with a fixed binormal (the first face's normal, square to the centre line): a nearly straight spine leaves
        // Frenet's frame to noise.
        TopoDS_Shape tube;
        for (const int mode : {0, 1}) {
            BRepOffsetAPI_MakePipeShell pipe(spine);
            if (mode == 0)
                pipe.SetMode(gp_Dir(n1.n));
            else
                pipe.SetMode(false);
            pipe.Add(ring, false, false);
            pipe.Build();
            if (!pipe.IsDone() || !pipe.MakeSolid())
                continue;
            const TopoDS_Shape s = pipe.Shape();
            const double want = M_PI * r * r * cC->LastParameter() * 1.0;
            const double got = volumeOf(s);
            KNIFE_LOG("tube (mode %d): %.6f of %.6f, valid %d", mode, got, want, int(BRepCheck_Analyzer(s).IsValid()));
            if (std::abs(std::abs(got) - want) < 0.02 * want && BRepCheck_Analyzer(s).IsValid()) {
                tube = s;
                if (got < 0)
                    tube.Reverse();
                break;
            }
        }
        if (tube.IsNull())
            return false;
        // The tube cut along D first: its part on the edge's side, whose faces meet the two faces only along its own edges
        // (the contact lines), not in the middle of the tube's face (a tangency booleans can't follow).
        BRepAlgoAPI_Splitter halve;
        TopTools_ListOfShape tubeArgs, dTools;
        tubeArgs.Append(tube);
        dTools.Append(Dface);
        halve.SetArguments(tubeArgs);
        halve.SetTools(dTools);
        halve.SetRunParallel(true);
        halve.Build();
        if (!halve.IsDone())
            return false;
        gp_Vec toEdge(Cm, Pm);
        {
            gp_Pnt p;
            gp_Vec t;
            cC->D1(params->Value(nExt + M / 2 + 1), p, t);
            if (t.Magnitude() > 1e-12) {
                t.Normalize();
                toEdge -= t * toEdge.Dot(t);
            }
        }
        if (toEdge.Magnitude() < 1e-12)
            return false;
        toEdge.Normalize();
        const gp_Pnt noseProbe = Cm.Translated(toEdge * (0.6 * r));
        TopoDS_Shape halfTube;
        for (TopExp_Explorer ex(halve.Shape(), TopAbs_SOLID); ex.More(); ex.Next())
            if (stateIn(ex.Current(), noseProbe) == TopAbs_IN) {
                halfTube = ex.Current();
                break;
            }
        if (halfTube.IsNull()) {
            KNIFE_LOG("the tube didn't halve");
            return false;
        }

        BRepAlgoAPI_Cut cut(shape, tip);
        cut.SetRunParallel(true);
        cut.Build();
        if (!cut.IsDone())
            return false;
        BRepAlgoAPI_Common nose(halfTube, tip);
        nose.SetRunParallel(true);
        nose.Build();
        if (!nose.IsDone())
            return false;
        const double vNose = volumeOf(nose.Shape());
        KNIFE_LOG("nose %.6f (half a tube %.6f)", vNose, 0.5 * M_PI * r * r * runLength);
        if (!(vNose > 0.25 * M_PI * r * r * runLength) || vNose > 0.75 * M_PI * r * r * runLength)
            return false;
        BRepAlgoAPI_Fuse fuse(cut.Shape(), nose.Shape());
        fuse.SetRunParallel(true);
        fuse.Build();
        if (!fuse.IsDone())
            return false;
        Handle(BRepTools_History) h = cut.History();
        h->Merge(fuse.History());
        ShapeUpgrade_UnifySameDomain unify(fuse.Shape(), true, true, false);
        unify.Build();
        TopoDS_Shape result = unify.Shape();
        h->Merge(unify.History());

        const double v1 = volumeOf(result), expect = v0 - vTip + vNose;
        KNIFE_LOG("result %.6f, expected %.6f", v1, expect);
        if (!BRepCheck_Analyzer(result).IsValid()) {
            KNIFE_LOG("the result isn't valid");
            return false;
        }
        if (std::abs(v1 - expect) > 1e-6 * std::max(1.0, v0) + 1e-3 * vTip)
            return false;

        // Faces nothing of the body became: the round (and the cut's new faces), generated by the edge.
        TopTools_MapOfShape images;
        for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
            if (h->IsRemoved(ex.Current()))
                continue;
            const TopTools_ListOfShape& m = h->Modified(ex.Current());
            if (m.IsEmpty())
                images.Add(ex.Current());
            for (const TopoDS_Shape& s : m)
                images.Add(s);
        }
        for (TopExp_Explorer ex(result, TopAbs_FACE); ex.More(); ex.Next())
            if (!images.Contains(ex.Current()))
                h->AddGenerated(E, ex.Current());
        out.shape = result;
        out.history = h;
        return true;
    } catch (const Standard_Failure& e) {
        KNIFE_LOG("OCCT: %s", e.GetMessageString());
        return false;
    }
}

} // namespace cc::kernel
