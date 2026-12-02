// Exact projection onto a sketch plane: edges, silhouettes, the clean pass (see ProjectCurves.h and
// docs/solidcraft/projection.md 4.2-4.5).

#include "ProjectCurves.h"

#include "cc/sketch/Sketch.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepLib.hxx>
#include <BRepTools.hxx>
#include <BRepTopAdaptor_FClass2d.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <BndLib_Add2dCurve.hxx>
#include <Bnd_Box.hxx>
#include <Bnd_Box2d.hxx>
#include <ElSLib.hxx>
#include <Geom2dAPI_InterCurveCurve.hxx>
#include <Geom2dInt_GInter.hxx>
#include <IntRes2d_IntersectionPoint.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <Geom2d_Circle.hxx>
#include <Geom2d_Ellipse.hxx>
#include <Geom2d_Line.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <GeomConvert.hxx>
#include <GeomConvert_ApproxCurve.hxx>
#include <GeomConvert_CurveToAnaCurve.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BezierCurve.hxx>
#include <TopLoc_Location.hxx>
#include <gp_Ax3.hxx>
#include <Geom_Circle.hxx>
#include <Geom_Conic.hxx>
#include <Geom_Ellipse.hxx>
#include <Geom_Line.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <HLRAlgo_Projector.hxx>
#include <HLRBRep_Algo.hxx>
#include <HLRBRep_HLRToShape.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <Standard_Failure.hxx>
#include <TColStd_Array1OfInteger.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TColgp_Array1OfPnt.hxx>
#include <TColgp_Array1OfPnt2d.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Ax22d.hxx>
#include <gp_Cone.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Lin.hxx>
#include <gp_Sphere.hxx>
#include <gp_Torus.hxx>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <numeric>
#include <tuple>
#include <unordered_map>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2 * kPi;
constexpr double kOn = 1e-9;   // cosines: parallel, seen edge on

using P2 = std::array<double, 2>;
P2 add(P2 a, P2 b) { return {a[0] + b[0], a[1] + b[1]}; }
P2 sub(P2 a, P2 b) { return {a[0] - b[0], a[1] - b[1]}; }
P2 mul(P2 a, double k) { return {a[0] * k, a[1] * k}; }
double dot(P2 a, P2 b) { return a[0] * b[0] + a[1] * b[1]; }
double cross(P2 a, P2 b) { return a[0] * b[1] - a[1] * b[0]; }
double len(P2 a) { return std::hypot(a[0], a[1]); }
double dist(P2 a, P2 b) { return len(sub(a, b)); }
P2 rot90(P2 a) { return {-a[1], a[0]}; }
P2 unit(P2 a)
{
    const double l = len(a);
    return l > 0 ? mul(a, 1 / l) : P2{1, 0};
}
double angleOf(P2 v) { return std::atan2(v[1], v[0]); }
double wrap2pi(double a)
{
    a = std::fmod(a, kTwoPi);
    return a < 0 ? a + kTwoPi : a;
}

// The sketch plane: world <-> (u, v), projecting along its normal.
struct Frame2 {
    gp_Pnt o;
    gp_Vec x, y, n;
    explicit Frame2(const gp_Pln& p)
        : o(p.Location()), x(p.XAxis().Direction()), y(p.YAxis().Direction()), n(p.Axis().Direction())
    {
    }
    P2 at(const gp_Pnt& p) const
    {
        const gp_Vec v(o, p);
        return {v.Dot(x), v.Dot(y)};
    }
    P2 vec(const gp_Vec& v) const { return {v.Dot(x), v.Dot(y)}; }
    gp_Pnt world(P2 q) const { return o.Translated(x * q[0] + y * q[1]); }
};

ProjectedCurve makeLine(P2 a, P2 b, const std::string& tag)
{
    ProjectedCurve c;
    c.kind = "line";
    c.points = {a, b};
    c.tag = tag;
    return c;
}
ProjectedCurve makePoint(P2 a, const std::string& tag)
{
    ProjectedCurve c;
    c.kind = "point";
    c.points = {a};
    c.tag = tag;
    return c;
}
ProjectedCurve makeCircle(P2 ctr, double r, const std::string& tag)
{
    ProjectedCurve c;
    c.kind = "circle";
    c.center = ctr;
    c.radius = r;
    c.tag = tag;
    return c;
}
// Counter-clockwise from angle a0 to a1 (a1 > a0).
ProjectedCurve makeArc(P2 ctr, double r, double a0, double a1, const std::string& tag)
{
    if (a1 - a0 >= kTwoPi - 1e-12)
        return makeCircle(ctr, r, tag);
    ProjectedCurve c;
    c.kind = "arc";
    c.center = ctr;
    c.radius = r;
    c.points = {add(ctr, {r * std::cos(a0), r * std::sin(a0)}), add(ctr, {r * std::cos(a1), r * std::sin(a1)})};
    c.tag = tag;
    return c;
}
// An ellipse's piece: centre, major axis (a vector), minor radius, counter-clockwise from t0 to t1.
ProjectedCurve makeEarc(P2 ctr, P2 majorVec, double minor, double t0, double t1, const std::string& tag)
{
    ProjectedCurve c;
    c.kind = "earc";
    c.center = ctr;
    c.major = add(ctr, majorVec);
    c.radius = minor;
    const double base = wrap2pi(t0);
    c.t0 = base;
    c.t1 = base + std::min(t1 - t0, kTwoPi);
    c.tag = tag;
    return c;
}
P2 earcAt(const ProjectedCurve& c, double t)
{
    const P2 M = sub(c.major, c.center);
    const P2 m = mul(rot90(unit(M)), c.radius);
    return add(c.center, add(mul(M, std::cos(t)), mul(m, std::sin(t))));
}
bool fullEarc(const ProjectedCurve& c) { return c.t1 - c.t0 >= kTwoPi - 1e-12; }
// An arc's centre onto its ends' bisector (nearest where it was), so both ends are as far from it.
void recenter(ProjectedCurve& c)
{
    if (c.kind != "arc" || c.points.size() != 2)
        return;
    const P2 m = mul(add(c.points[0], c.points[1]), 0.5), d = unit(rot90(sub(c.points[1], c.points[0])));
    c.center = add(m, mul(d, dot(sub(c.center, m), d)));
    c.radius = dist(c.points[0], c.center);
}

// Where an arc of q0 + a cos t + b sin t (t from f to l) reaches along w: [smin, smax].
void conicExtent(P2 a, P2 b, P2 w, double f, double l, double& smin, double& smax)
{
    const double A = dot(a, w), B = dot(b, w);
    auto s = [&](double t) { return A * std::cos(t) + B * std::sin(t); };
    smin = std::min(s(f), s(l));
    smax = std::max(s(f), s(l));
    const double phi = std::atan2(B, A);
    for (int k = -4; k <= 4; ++k) {
        const double t = phi + k * kPi;
        if (t > f && t < l) {
            smin = std::min(smin, s(t));
            smax = std::max(smax, s(t));
        }
    }
}

// The segment covered by q0 + a cos t + b sin t, t in [f, l], when a and b are parallel (a circle seen edge on).
void edgeOnConic(P2 q0, P2 a, P2 b, double f, double l, const ProjectTolerance& tol, const std::string& tag,
                 std::vector<ProjectedCurve>& out, bool keepPoint)
{
    const P2 w = len(a) >= len(b) ? unit(a) : unit(b);
    double smin, smax;
    conicExtent(a, b, w, f, l, smin, smax);
    if (smax - smin < tol.same) {
        if (keepPoint)
            out.push_back(makePoint(add(q0, mul(w, 0.5 * (smin + smax))), tag));
        return;
    }
    out.push_back(makeLine(add(q0, mul(w, smin)), add(q0, mul(w, smax)), tag));
}

// q0 + a cos t + b sin t (t from f to l, closed if the whole of it): a circle, an arc, an ellipse or its piece, or
// the segment it's seen as edge on.
void conic2d(P2 q0, P2 a, P2 b, double f, double l, bool closed, P2 e0, P2 e1, const ProjectTolerance& tol,
             const std::string& tag, std::vector<ProjectedCurve>& out, bool keepPoint)
{
    const double ab = std::abs(cross(a, b)), la = len(a), lb = len(b);
    if (la * lb == 0 || ab <= kOn * la * lb) {
        edgeOnConic(q0, a, b, f, l, tol, tag, out, keepPoint);
        return;
    }
    if (closed)
        l = f + kTwoPi;
    // A circle: a and b at right angles, as long.
    if (std::abs(la - lb) <= 1e-12 * std::max(la, lb) && std::abs(dot(a, b)) <= 1e-12 * la * lb) {
        const double r = 0.5 * (la + lb);
        if (closed || l - f >= kTwoPi - 1e-12) {
            out.push_back(makeCircle(q0, r, tag));
            return;
        }
        // Counter-clockwise in the sketch: increasing t if a x b > 0.
        const double a0 = angleOf(a);
        const bool ccw = cross(a, b) > 0;
        const double s0 = ccw ? a0 + f : a0 - l, s1 = ccw ? a0 + l : a0 - f;
        ProjectedCurve c = makeArc(q0, r, s0, s1, tag);
        if (c.kind == "arc") {   // its ends where the edge's vertices are
            if (dist(c.points[0], ccw ? e0 : e1) < tol.snap * 100)
                c.points[0] = ccw ? e0 : e1;
            if (dist(c.points[1], ccw ? e1 : e0) < tol.snap * 100)
                c.points[1] = ccw ? e1 : e0;
            recenter(c);
        }
        out.push_back(c);
        return;
    }
    // An ellipse: its axes from the conjugate pair (a, b).
    double t0 = 0.5 * std::atan2(2 * dot(a, b), dot(a, a) - dot(b, b));
    P2 M = add(mul(a, std::cos(t0)), mul(b, std::sin(t0)));
    P2 m = add(mul(a, -std::sin(t0)), mul(b, std::cos(t0)));
    if (len(m) > len(M)) {
        t0 += kPi / 2;
        const P2 M2 = m;
        m = mul(M, -1);
        M = M2;
    }
    // q(t) = q0 + M cos(t - t0) + m sin(t - t0); counter-clockwise parameter s = +-(t - t0).
    const bool ccw = cross(M, m) > 0;
    const double s0 = ccw ? f - t0 : -(l - t0), s1 = ccw ? l - t0 : -(f - t0);
    out.push_back(makeEarc(q0, M, len(m), s0, s1, tag));
}

// A B-spline in sketch coordinates (poles, weights, flat knots any range): exact, or what it is (a line seen edge on,
// a circle, an ellipse, a conic) if it follows one.
void bspline2d(std::vector<P2> poles, std::vector<double> weights, std::vector<double> knots, int degree, bool closed,
               const ProjectTolerance& tol, const std::string& tag, std::vector<ProjectedCurve>& out, bool keepPoint)
{
    if (poles.size() < 2 || knots.size() != poles.size() + size_t(degree) + 1)
        return;
    {   // knots 0..1
        const double k0 = knots.front(), k1 = knots.back();
        if (!(k1 > k0))
            return;
        for (double& k : knots)
            k = (k - k0) / (k1 - k0);
    }
    if (!weights.empty()) {
        bool same = true;
        for (double w : weights)
            same = same && std::abs(w - weights[0]) <= 1e-12 * std::abs(weights[0]);
        if (same)
            weights.clear();
    }
    cc::sketch::BSpline2 shape;
    shape.degree = degree;
    shape.knots = knots;
    shape.poles = poles;
    shape.weights = weights;
    // Seen edge on (its poles on one line, so it is too): the segment it covers.
    size_t far = 0;
    for (size_t i = 1; i < poles.size(); ++i)
        if (dist(poles[i], poles[0]) > dist(poles[far], poles[0]))
            far = i;
    const double spread = dist(poles[far], poles[0]);
    bool straight = spread > 0;
    const P2 w = unit(sub(poles[far], poles[0]));
    for (const P2& p : poles)
        straight = straight && std::abs(cross(w, sub(p, poles[0]))) <= tol.same;
    if (spread == 0 || straight) {
        const int n = std::max(64, int(poles.size()) * 8);
        double smin = 1e300, smax = -1e300, tmin = 0, tmax = 0;
        for (int i = 0; i <= n; ++i) {
            const double t = double(i) / n, s = dot(sub(shape.at(t), poles[0]), w);
            if (s < smin) {
                smin = s;
                tmin = t;
            }
            if (s > smax) {
                smax = s;
                tmax = t;
            }
        }
        // Each extreme refined (golden section about the best sample).
        auto refine = [&](double t, double sign) {
            double lo = std::max(0.0, t - 1.0 / n), hi = std::min(1.0, t + 1.0 / n);
            const double g = 0.6180339887498949;
            for (int it = 0; it < 60; ++it) {
                const double x1 = hi - g * (hi - lo), x2 = lo + g * (hi - lo);
                const double f1 = sign * dot(sub(shape.at(x1), poles[0]), w), f2 = sign * dot(sub(shape.at(x2), poles[0]), w);
                (f1 > f2 ? hi : lo) = f1 > f2 ? x2 : x1;
            }
            return sign * dot(sub(shape.at(0.5 * (lo + hi)), poles[0]), w);
        };
        smin = std::min(smin, refine(tmin, -1));
        smax = std::max(smax, refine(tmax, 1));
        if (smax - smin < tol.same) {
            if (keepPoint)
                out.push_back(makePoint(poles[0], tag));
            return;
        }
        out.push_back(makeLine(add(poles[0], mul(w, smin)), add(poles[0], mul(w, smax)), tag));
        return;
    }
    // A free-form curve that follows a circle or an ellipse (a fillet's rim): that.
    TColgp_Array1OfPnt P(1, int(poles.size()));
    for (size_t i = 0; i < poles.size(); ++i)
        P.SetValue(int(i) + 1, gp_Pnt(poles[i][0], poles[i][1], 0));
    std::vector<double> uk;
    std::vector<int> mk;
    for (double k : knots) {
        if (!uk.empty() && std::abs(k - uk.back()) < 1e-12)
            ++mk.back();
        else {
            uk.push_back(k);
            mk.push_back(1);
        }
    }
    TColStd_Array1OfReal K(1, int(uk.size()));
    TColStd_Array1OfInteger Mu(1, int(mk.size()));
    for (size_t i = 0; i < uk.size(); ++i) {
        K.SetValue(int(i) + 1, uk[i]);
        Mu.SetValue(int(i) + 1, mk[i]);
    }
    Handle(Geom_BSplineCurve) c3;
    try {
        if (weights.empty()) {
            c3 = new Geom_BSplineCurve(P, K, Mu, degree);
        } else {
            TColStd_Array1OfReal W(1, int(weights.size()));
            for (size_t i = 0; i < weights.size(); ++i)
                W.SetValue(int(i) + 1, weights[i]);
            c3 = new Geom_BSplineCurve(P, W, K, Mu, degree);
        }
    } catch (const Standard_Failure&) {
        return;
    }
    const P2 e0 = shape.at(0), e1 = shape.at(1), mid = shape.at(0.5);
    const bool isConic = degree == 2 && poles.size() == 3;
    // (A single conic span too: a circle's quarter is better as the arc it is.)
        try {
            double cf = 0, cl = 0, dev = 1e300;
            Handle(Geom_Curve) circ = GeomConvert_CurveToAnaCurve::ComputeCircle(c3, tol.fit, 0, 1, cf, cl, dev);
            if (!circ.IsNull() && dev <= tol.fit) {
                const gp_Circ g = Handle(Geom_Circle)::DownCast(circ)->Circ();
                const P2 ctr{g.Location().X(), g.Location().Y()};
                const double r = g.Radius();
                if (closed || dist(e0, e1) < tol.same) {
                    out.push_back(makeCircle(ctr, r, tag));
                    return;
                }
                const double as = angleOf(sub(e0, ctr)), am = angleOf(sub(mid, ctr)), ae = angleOf(sub(e1, ctr));
                const bool forward = wrap2pi(am - as) < wrap2pi(ae - as);
                const double a0 = forward ? as : ae, a1 = a0 + wrap2pi(forward ? ae - as : as - ae);
                ProjectedCurve c = makeArc(ctr, r, a0, a1, tag);
                if (c.kind == "arc") {
                    c.points = forward ? std::vector<P2>{e0, e1} : std::vector<P2>{e1, e0};
                    recenter(c);
                }
                out.push_back(c);
                return;
            }
            Handle(Geom_Curve) el = GeomConvert_CurveToAnaCurve::ComputeEllipse(c3, tol.fit, 0, 1, cf, cl, dev);
            if (!el.IsNull() && dev <= tol.fit) {
                const gp_Elips g = Handle(Geom_Ellipse)::DownCast(el)->Elips();
                const P2 ctr{g.Location().X(), g.Location().Y()};
                const P2 M = mul(P2{g.XAxis().Direction().X(), g.XAxis().Direction().Y()}, g.MajorRadius());
                const double r2 = g.MinorRadius();
                const P2 Mu1 = unit(M), mu1 = rot90(Mu1);
                auto param = [&](P2 q) {
                    const P2 d = sub(q, ctr);
                    return std::atan2(dot(d, mu1) / r2, dot(d, Mu1) / len(M));
                };
                if (closed || dist(e0, e1) < tol.same) {
                    out.push_back(makeEarc(ctr, M, r2, 0, kTwoPi, tag));
                    return;
                }
                const double ts = param(e0), tm = param(mid), te = param(e1);
                const bool forward = wrap2pi(tm - ts) < wrap2pi(te - ts);
                const double a0 = forward ? ts : te, a1 = a0 + wrap2pi(forward ? te - ts : ts - te);
                out.push_back(makeEarc(ctr, M, r2, a0, a1, tag));
                return;
            }
        } catch (const Standard_Failure&) {
        }
    if (isConic) {
        const double w0 = weights.empty() ? 1 : weights[0], w1 = weights.empty() ? 1 : weights[1],
                     w2 = weights.empty() ? 1 : weights[2];
        const double wn = w1 / std::sqrt(w0 * w2);
        if (wn > 0 && std::isfinite(wn)) {
            ProjectedCurve c;
            c.kind = "conic";
            c.points = {poles[0], poles[2]};
            c.apex = poles[1];
            c.rho = wn / (1 + wn);
            c.tag = tag;
            out.push_back(c);
            return;
        }
    }
    ProjectedCurve c;
    c.kind = "bspline";
    c.points = poles;
    c.degree = degree;
    c.knots = knots;
    c.weights = weights;
    c.tag = tag;
    out.push_back(c);
}

// A 3D curve from f to l, projected: e0 / e1 where its ends are (the edge's vertices).
void curve3d(Handle(Geom_Curve) C, double f, double l, bool closed, P2 e0, P2 e1, const Frame2& F, const ProjectTolerance& tol,
             const std::string& tag, std::vector<ProjectedCurve>& out, bool keepPoint)
{
    while (true) {
        Handle(Geom_TrimmedCurve) t = Handle(Geom_TrimmedCurve)::DownCast(C);
        if (t.IsNull())
            break;
        C = t->BasisCurve();
    }
    if (Handle(Geom_Line) ln = Handle(Geom_Line)::DownCast(C); !ln.IsNull()) {
        if (dist(e0, e1) < tol.same) {
            if (keepPoint)
                out.push_back(makePoint(e0, tag));
            return;
        }
        out.push_back(makeLine(e0, e1, tag));
        return;
    }
    if (Handle(Geom_Conic) cn = Handle(Geom_Conic)::DownCast(C);
        !cn.IsNull() && (C->IsKind(STANDARD_TYPE(Geom_Circle)) || C->IsKind(STANDARD_TYPE(Geom_Ellipse)))) {
        const gp_Ax2 ax = cn->Position();
        double r1, r2;
        if (Handle(Geom_Circle) ci = Handle(Geom_Circle)::DownCast(C); !ci.IsNull())
            r1 = r2 = ci->Radius();
        else {
            Handle(Geom_Ellipse) el = Handle(Geom_Ellipse)::DownCast(C);
            r1 = el->MajorRadius();
            r2 = el->MinorRadius();
        }
        const P2 q0 = F.at(ax.Location());
        const P2 a = F.vec(gp_Vec(ax.XDirection()) * r1), b = F.vec(gp_Vec(ax.YDirection()) * r2);
        conic2d(q0, a, b, f, l, closed || l - f >= kTwoPi - 1e-9, e0, e1, tol, tag, out, keepPoint);
        return;
    }
    // Anything else as a B-spline: exactly (a Bezier, a parabola, a hyperbola, a B-spline), or, for offset and other
    // curves, approximated to the fit tolerance first.
    Handle(Geom_BSplineCurve) bs;
    try {
        if (Handle(Geom_BSplineCurve) b = Handle(Geom_BSplineCurve)::DownCast(C); !b.IsNull()) {
            bs = Handle(Geom_BSplineCurve)::DownCast(b->Copy());
            if (bs->IsPeriodic())
                bs->SetNotPeriodic();
            if (f > bs->FirstParameter() + 1e-12 || l < bs->LastParameter() - 1e-12)
                bs->Segment(f, l);
        } else if (C->IsKind(STANDARD_TYPE(Geom_BezierCurve)) || C->IsKind(STANDARD_TYPE(Geom_Conic))) {
            bs = GeomConvert::CurveToBSplineCurve(new Geom_TrimmedCurve(C, f, l));
        } else {
            GeomConvert_ApproxCurve approx(new Geom_TrimmedCurve(C, f, l), tol.fit, GeomAbs_C2, 200, 8);
            if (approx.HasResult())
                bs = approx.Curve();
        }
    } catch (const Standard_Failure&) {
        bs.Nullify();
    }
    if (bs.IsNull())
        return;
    std::vector<P2> poles;
    std::vector<double> weights, knots;
    for (int i = 1; i <= bs->NbPoles(); ++i) {
        poles.push_back(F.at(bs->Pole(i)));
        if (bs->IsRational())
            weights.push_back(bs->Weight(i));
    }
    for (int i = 1; i <= bs->NbKnots(); ++i)
        for (int m = 0; m < bs->Multiplicity(i); ++m)
            knots.push_back(bs->Knot(i));
    // Its ends exactly where the edge's vertices are (a hair's difference, at most).
    if (dist(poles.front(), e0) < tol.snap * 100)
        poles.front() = e0;
    if (dist(poles.back(), e1) < tol.snap * 100)
        poles.back() = e1;
    bspline2d(poles, weights, knots, bs->Degree(), closed, tol, tag, out, keepPoint);
}

// The ranges of t in [t0, t1] where uv(t) is on the face (inside or on its boundary): samples, then bisection.
std::vector<std::pair<double, double>> insideRanges(BRepTopAdaptor_FClass2d& cls, const std::function<gp_Pnt2d(double)>& uv,
                                                    double t0, double t1)
{
    auto in = [&](double t) {
        const TopAbs_State s = cls.Perform(uv(t));
        return s == TopAbs_IN || s == TopAbs_ON;
    };
    const int n = 128;
    std::vector<std::pair<double, double>> out;
    bool was = in(t0);
    double start = t0;
    double prev = t0;
    for (int i = 1; i <= n; ++i) {
        const double t = t0 + (t1 - t0) * i / n;
        const bool now = in(t);
        if (now != was) {
            double lo = prev, hi = t;   // in(lo) == was
            for (int it = 0; it < 50; ++it) {
                const double m = 0.5 * (lo + hi);
                (in(m) == was ? lo : hi) = m;
            }
            const double edge = was ? lo : hi;
            if (was)
                out.emplace_back(start, edge);
            else
                start = edge;
            was = now;
        }
        prev = t;
    }
    if (was)
        out.emplace_back(start, t1);
    std::vector<std::pair<double, double>> kept;
    for (const auto& r : out)
        if (r.second - r.first > (t1 - t0) * 1e-9)
            kept.push_back(r);
    return kept;
}

// Ranges round a full turn: one that ends where the first starts is joined to it.
void joinAround(std::vector<std::pair<double, double>>& r, double t0, double t1)
{
    if (r.size() >= 2 && std::abs(r.front().first - t0) < 1e-12 && std::abs(r.back().second - t1) < 1e-12) {
        r.front().first = r.back().first - (t1 - t0);
        r.pop_back();
    }
}

// Shifts a periodic parameter by whole turns into [lo, hi] (with a hair to spare); false if it doesn't fit.
bool into(double& t, double lo, double hi)
{
    for (int k = -3; k <= 3; ++k) {
        const double s = t + k * kTwoPi;
        if (s >= lo - 1e-9 && s <= hi + 1e-9) {
            t = s;
            return true;
        }
    }
    return false;
}

} // namespace

ProjectTolerance projectTolerance(const TopoDS_Shape& shape)
{
    ProjectTolerance t;
    Bnd_Box box;
    if (!shape.IsNull())
        BRepBndLib::Add(shape, box, false);
    const double D = box.IsVoid() ? 100.0 : std::sqrt(box.SquareExtent());
    double edgeTol = 0;
    for (TopExp_Explorer ex(shape, TopAbs_EDGE); ex.More(); ex.Next())
        edgeTol = std::max(edgeTol, BRep_Tool::Tolerance(TopoDS::Edge(ex.Current())));
    t.size = D;
    t.same = std::max(1e-7, 1e-9 * D);
    t.snap = std::max(1e-6, 1e-7 * D) + std::min(edgeTol, 1e-4);
    t.fit = std::clamp(1e-5 * D, 1e-5, 1e-3);
    return t;
}

void projectEdge(const TopoDS_Edge& e, const gp_Pln& pln, const ProjectTolerance& tol, const std::string& tag,
                 std::vector<ProjectedCurve>& out, bool keepPoint)
{
    if (BRep_Tool::Degenerated(e))
        return;
    double f = 0, l = 0;
    Handle(Geom_Curve) C = BRep_Tool::Curve(e, f, l);
    if (C.IsNull())
        return;
    const Frame2 F(pln);
    TopoDS_Vertex v1, v2;
    TopExp::Vertices(e, v1, v2);
    const P2 e0 = v1.IsNull() ? F.at(C->Value(f)) : F.at(BRep_Tool::Pnt(v1));
    const P2 e1 = v2.IsNull() ? F.at(C->Value(l)) : F.at(BRep_Tool::Pnt(v2));
    const bool closed = (!v1.IsNull() && v1.IsSame(v2)) || C->Value(f).Distance(C->Value(l)) < tol.same;
    try {
        curve3d(C, f, l, closed, e0, e1, F, tol, tag, out, keepPoint);
    } catch (const Standard_Failure&) {
    }
}

bool hasAnalyticSilhouette(const TopoDS_Face& face, const gp_Pln& pln)
{
    const BRepAdaptor_Surface S(face, false);
    const gp_Dir n = pln.Axis().Direction();
    switch (S.GetType()) {
    case GeomAbs_Plane:
    case GeomAbs_Cylinder:
    case GeomAbs_Cone:
    case GeomAbs_Sphere:
        return true;
    case GeomAbs_Torus: {
        const double s = std::abs(S.Torus().Position().Direction().Dot(n));
        return s > 1 - kOn || s < kOn;
    }
    default:
        return false;
    }
}

void projectSilhouettes(const TopoDS_Face& face, const gp_Pln& pln, const ProjectTolerance& tol, const std::string& tag,
                        std::vector<ProjectedCurve>& out)
{
    try {
        const BRepAdaptor_Surface S(face, false);
        const Frame2 F(pln);
        const gp_Vec n = F.n;
        double umin, umax, vmin, vmax;
        BRepTools::UVBounds(face, umin, umax, vmin, vmax);
        BRepTopAdaptor_FClass2d cls(face, 1e-7);
        int count = 0;
        auto next = [&] { return tag + ":" + std::to_string(count++); };
        switch (S.GetType()) {
        case GeomAbs_Cylinder: {
            const gp_Cylinder cy = S.Cylinder();
            const gp_Ax3 ax = cy.Position();
            const double p = gp_Vec(ax.XDirection()).Dot(n), q = gp_Vec(ax.YDirection()).Dot(n);
            if (std::hypot(p, q) < kOn)
                return;   // seen end on: its rims are the outline
            const double u1 = std::atan2(-p, q);
            for (double u : {u1, u1 + kPi}) {
                if (!into(u, umin, umax)) {
                    count += 1;
                    continue;
                }
                const std::string t = next();
                int piece = 0;
                for (const auto& [va, vb] : insideRanges(cls, [&](double v) { return gp_Pnt2d(u, v); }, vmin, vmax)) {
                    const P2 a = F.at(ElSLib::Value(u, va, cy)), b = F.at(ElSLib::Value(u, vb, cy));
                    if (dist(a, b) >= tol.same)
                        out.push_back(makeLine(a, b, t + (piece++ ? "." + std::to_string(piece) : "")));
                }
            }
            return;
        }
        case GeomAbs_Cone: {
            const gp_Cone co = S.Cone();
            const gp_Ax3 ax = co.Position();
            const double p = gp_Vec(ax.XDirection()).Dot(n), q = gp_Vec(ax.YDirection()).Dot(n), s = gp_Vec(ax.Direction()).Dot(n);
            const double h = std::hypot(p, q);
            if (h < kOn)
                return;
            const double c = std::tan(co.SemiAngle()) * s / h;
            if (std::abs(c) > 1)
                return;   // seen from inside its nappe: only its rim shows
            const double phi = std::atan2(q, p), ac = std::acos(std::clamp(c, -1.0, 1.0));
            for (double u : {phi - ac, phi + ac}) {
                if (!into(u, umin, umax)) {
                    count += 1;
                    continue;
                }
                const std::string t = next();
                int piece = 0;
                for (const auto& [va, vb] : insideRanges(cls, [&](double v) { return gp_Pnt2d(u, v); }, vmin, vmax)) {
                    const P2 a = F.at(ElSLib::Value(u, va, co)), b = F.at(ElSLib::Value(u, vb, co));
                    if (dist(a, b) >= tol.same)
                        out.push_back(makeLine(a, b, t + (piece++ ? "." + std::to_string(piece) : "")));
                }
            }
            return;
        }
        case GeomAbs_Sphere: {
            // The great circle across the projection: a circle of the sphere's radius, trimmed to the face.
            const gp_Sphere sp = S.Sphere();
            const P2 c = F.at(sp.Location());
            const double r = sp.Radius();
            auto at = [&](double th) {
                const gp_Pnt P = sp.Location().Translated((F.x * std::cos(th) + F.y * std::sin(th)) * r);
                double u, v;
                ElSLib::Parameters(sp, P, u, v);
                into(u, umin, umax);
                return gp_Pnt2d(u, v);
            };
            auto ranges = insideRanges(cls, at, 0, kTwoPi);
            joinAround(ranges, 0, kTwoPi);
            const std::string t = next();
            int piece = 0;
            for (const auto& [a0, a1] : ranges)
                out.push_back(makeArc(c, r, a0, a1, t + (piece++ ? "." + std::to_string(piece) : "")));
            return;
        }
        case GeomAbs_Torus: {
            const gp_Torus to = S.Torus();
            const gp_Ax3 ax = to.Position();
            const gp_Vec X(ax.XDirection()), Y(ax.YDirection()), Z(ax.Direction());
            const double R = to.MajorRadius(), r = to.MinorRadius(), s = Z.Dot(n);
            const P2 x2 = F.vec(X), y2 = F.vec(Y);
            if (std::abs(s) > 1 - kOn) {
                // Seen along its axis: the outer and inner circles (v = 0, v = pi), parallel to the plane.
                const bool ccw = cross(x2, y2) > 0;
                for (double v : {0.0, kPi}) {
                    if (!into(v, vmin, vmax)) {
                        count += 1;
                        continue;
                    }
                    const std::string t = next();
                    const double rr = R + r * std::cos(v);
                    if (rr < tol.same)
                        continue;
                    const P2 c = F.at(ax.Location());
                    auto ranges = insideRanges(cls, [&](double u) { return gp_Pnt2d(u, v); }, umin, umax);
                    if (umax - umin >= kTwoPi - 1e-9)
                        joinAround(ranges, umin, umax);
                    int piece = 0;
                    for (const auto& [ua, ub] : ranges) {
                        const double base = angleOf(x2);
                        const double a0 = ccw ? base + ua : base - ub, a1 = ccw ? base + ub : base - ua;
                        out.push_back(makeArc(c, rr, a0, a1, t + (piece++ ? "." + std::to_string(piece) : "")));
                    }
                }
                return;
            }
            if (std::abs(s) < kOn) {
                // Across its axis: the two meridians in the plane square to the projection (circles of r), and the
                // top and bottom parallels (v = +-pi/2), seen edge on.
                const double p = X.Dot(n), q = Y.Dot(n);
                const double u1 = std::atan2(-p, q);
                for (double u : {u1, u1 + kPi}) {
                    if (!into(u, umin, umax)) {
                        count += 1;
                        continue;
                    }
                    const std::string t = next();
                    const gp_Vec d = X * std::cos(u) + Y * std::sin(u);
                    const P2 c = F.at(ax.Location().Translated(d * R));
                    const P2 d2 = F.vec(d), z2 = F.vec(Z);
                    const bool ccw = cross(d2, z2) > 0;
                    auto ranges = insideRanges(cls, [&](double v) { return gp_Pnt2d(u, v); }, vmin, vmax);
                    if (vmax - vmin >= kTwoPi - 1e-9)
                        joinAround(ranges, vmin, vmax);
                    int piece = 0;
                    for (const auto& [va, vb] : ranges) {
                        const double base = angleOf(d2);
                        const double a0 = ccw ? base + va : base - vb, a1 = ccw ? base + vb : base - va;
                        out.push_back(makeArc(c, r, a0, a1, t + (piece++ ? "." + std::to_string(piece) : "")));
                    }
                }
                for (double v : {kPi / 2, -kPi / 2}) {
                    if (!into(v, vmin, vmax)) {
                        count += 1;
                        continue;
                    }
                    const std::string t = next();
                    const P2 c = F.at(ax.Location().Translated(Z * (r * std::sin(v))));
                    const double rr = R + r * std::cos(v);
                    auto ranges = insideRanges(cls, [&](double u) { return gp_Pnt2d(u, v); }, umin, umax);
                    if (umax - umin >= kTwoPi - 1e-9)
                        joinAround(ranges, umin, umax);
                    int piece = 0;
                    for (const auto& [ua, ub] : ranges)
                        edgeOnConic(c, mul(x2, rr), mul(y2, rr), ua, ub, tol, t + (piece++ ? "." + std::to_string(piece) : ""), out,
                                    false);
                }
                return;
            }
            return;   // at a slant: projectOutlines
        }
        default:
            return;
        }
    } catch (const Standard_Failure&) {
    }
}

void projectOutlines(const std::vector<TopoDS_Face>& faces, const gp_Pln& pln, const ProjectTolerance& tol, const std::string& tag,
                     std::vector<ProjectedCurve>& out)
{
    if (faces.empty())
        return;
    std::vector<ProjectedCurve> found;
    try {
        BRep_Builder bb;
        TopoDS_Compound all;
        bb.MakeCompound(all);
        for (const TopoDS_Face& f : faces)
            bb.Add(all, f);
        const TopoDS_Shape copy = BRepBuilderAPI_Copy(all, true, false).Shape();
        const gp_Ax2 ax(pln.Location(), pln.Axis().Direction(), pln.XAxis().Direction());
        Handle(HLRBRep_Algo) algo = new HLRBRep_Algo();
        algo->Add(copy);
        algo->Projector(HLRAlgo_Projector(ax));
        algo->Update();
        algo->Hide();
        HLRBRep_HLRToShape result(algo);
        // Its results are in the projector's frame (x, y, 0): back onto the plane, where the projection is exact.
        gp_Trsf toWorld;
        toWorld.SetTransformation(gp_Ax3(ax));
        toWorld.Invert();
        for (const TopoDS_Shape& s : {result.OutLineVCompound(), result.OutLineHCompound()}) {
            if (s.IsNull())
                continue;
            BRepLib::BuildCurves3d(s);   // (they may come with only their curves in the projection's plane)
            for (TopExp_Explorer ex(s, TopAbs_EDGE); ex.More(); ex.Next()) {
                const TopoDS_Edge e = TopoDS::Edge(ex.Current().Moved(TopLoc_Location(toWorld)));
                projectEdge(e, pln, tol, "", found, false);
            }
        }
    } catch (const Standard_Failure&) {
        return;
    }
    // A silhouette along a seam (a revolved face's profile, seen square on) is an edge to the algorithm, not an outline:
    // the seam itself, where the face turns away all along it.
    const gp_Dir n = pln.Axis().Direction();
    for (const TopoDS_Face& f : faces)
        for (TopExp_Explorer ex(f, TopAbs_EDGE); ex.More(); ex.Next()) {
            const TopoDS_Edge e = TopoDS::Edge(ex.Current());
            if (!BRep_Tool::IsClosed(e, f) || BRep_Tool::Degenerated(e) || e.Orientation() != TopAbs_FORWARD)
                continue;
            try {
                double a = 0, b = 0;
                const Handle(Geom2d_Curve) pc = BRep_Tool::CurveOnSurface(e, f, a, b);
                if (pc.IsNull())
                    continue;
                const BRepAdaptor_Surface S(f);
                bool turned = true;
                for (int i = 0; i <= 8 && turned; ++i) {
                    const gp_Pnt2d uv = pc->Value(a + (b - a) * i / 8);
                    gp_Pnt p;
                    gp_Vec du, dv;
                    S.D1(uv.X(), uv.Y(), p, du, dv);
                    const gp_Vec nn = du.Crossed(dv);
                    if (nn.Magnitude() < 1e-12)
                        continue;   // (a pole)
                    turned = std::abs(nn.Normalized().Dot(gp_Vec(n))) < 1e-6;
                }
                if (turned)
                    projectEdge(e, pln, tol, "", found, false);
            } catch (const Standard_Failure&) {
            }
        }
    // Named in an order of their own (where they are), not the algorithm's.
    auto key = [](const ProjectedCurve& c) {
        const P2 p = c.points.empty() ? c.center : c.points[0];
        return std::make_tuple(c.kind, std::round(p[0] * 1e6), std::round(p[1] * 1e6));
    };
    std::stable_sort(found.begin(), found.end(), [&](const ProjectedCurve& a, const ProjectedCurve& b) { return key(a) < key(b); });
    for (size_t i = 0; i < found.size(); ++i) {
        found[i].tag = tag + ":" + std::to_string(i);
        out.push_back(found[i]);
    }
}

std::vector<P2> sampleProjected(const ProjectedCurve& c, int n)
{
    std::vector<P2> out;
    if (c.kind == "point" && !c.points.empty())
        return {c.points[0]};
    if (c.kind == "line" && c.points.size() == 2) {
        for (int i = 0; i <= n; ++i)
            out.push_back(add(c.points[0], mul(sub(c.points[1], c.points[0]), double(i) / n)));
        return out;
    }
    if (c.kind == "circle" || (c.kind == "arc" && c.points.size() == 2)) {
        double a0 = 0, a1 = kTwoPi;
        if (c.kind == "arc") {
            a0 = angleOf(sub(c.points[0], c.center));
            a1 = a0 + wrap2pi(angleOf(sub(c.points[1], c.center)) - a0);
        }
        for (int i = 0; i <= n; ++i) {
            const double a = a0 + (a1 - a0) * i / n;
            out.push_back(add(c.center, {c.radius * std::cos(a), c.radius * std::sin(a)}));
        }
        return out;
    }
    if (c.kind == "ellipse" || c.kind == "earc") {
        const double t0 = c.kind == "earc" ? c.t0 : 0, t1 = c.kind == "earc" ? c.t1 : kTwoPi;
        for (int i = 0; i <= n; ++i)
            out.push_back(earcAt(c, t0 + (t1 - t0) * i / n));
        return out;
    }
    if (c.kind == "conic" && c.points.size() == 2) {
        const double w = c.rho / (1 - c.rho);
        for (int i = 0; i <= n; ++i) {
            const double t = double(i) / n, b0 = (1 - t) * (1 - t), b1 = 2 * t * (1 - t) * w, b2 = t * t;
            const double s = b0 + b1 + b2;
            out.push_back({(b0 * c.points[0][0] + b1 * c.apex[0] + b2 * c.points[1][0]) / s,
                           (b0 * c.points[0][1] + b1 * c.apex[1] + b2 * c.points[1][1]) / s});
        }
        return out;
    }
    if (c.kind == "bspline" && c.points.size() >= 2) {
        cc::sketch::BSpline2 b;
        b.degree = c.degree;
        b.knots = c.knots;
        b.poles = c.points;
        b.weights = c.weights;
        if (b.knots.size() != b.poles.size() + size_t(b.degree) + 1)
            return c.points;
        for (int i = 0; i <= n; ++i)
            out.push_back(b.at(double(i) / n));
        return out;
    }
    if (c.kind == "fit_spline" && c.points.size() >= 2) {
        const cc::sketch::BSpline2 b = cc::sketch::interpolate(c.points);
        for (int i = 0; i <= n; ++i)
            out.push_back(b.at(double(i) / n));
        return out;
    }
    return c.points;
}

// ---- The clean pass ---------------------------------------------------------------------------

namespace {

// Points by place, for finding those within a distance.
class PointGrid {
public:
    explicit PointGrid(double cell) : m_cell(std::max(cell, 1e-12)) {}
    void add(P2 p, size_t id) { m_cells[key(cell(p[0]), cell(p[1]))].push_back({p, id}); }
    template <class F> void near(P2 p, double r, F&& f) const
    {
        const long cx = cell(p[0]), cy = cell(p[1]);
        const long reach = long(std::ceil(r / m_cell));
        for (long dx = -reach; dx <= reach; ++dx)
            for (long dy = -reach; dy <= reach; ++dy) {
                auto it = m_cells.find(key(cx + dx, cy + dy));
                if (it == m_cells.end())
                    continue;
                for (const auto& [q, id] : it->second)
                    if (dist(p, q) <= r)
                        f(q, id);
            }
    }

private:
    long cell(double v) const { return long(std::floor(v / m_cell)); }
    static long long key(long x, long y) { return (long long)(x) * 73856093LL ^ (long long)(y) * 19349663LL; }
    double m_cell;
    std::unordered_map<long long, std::vector<std::pair<P2, size_t>>> m_cells;
};

bool hasEnds(const ProjectedCurve& c)
{
    return (c.kind == "line" || c.kind == "arc" || c.kind == "conic") ? c.points.size() == 2
         : c.kind == "bspline"                                       ? c.points.size() >= 2
         : c.kind == "earc"                                          ? !fullEarc(c)
                                                                     : false;
}
std::vector<P2> endsOf(const ProjectedCurve& c)
{
    if (c.kind == "earc")
        return fullEarc(c) ? std::vector<P2>{} : std::vector<P2>{earcAt(c, c.t0), earcAt(c, c.t1)};
    if (!hasEnds(c))
        return {};
    return {c.points.front(), c.points.back()};
}

// One geometric key for ordering (after the tag).
std::vector<double> geometryKey(const ProjectedCurve& c)
{
    std::vector<double> k;
    auto put = [&](P2 p) {
        k.push_back(std::round(p[0] * 1e7) / 1e7);
        k.push_back(std::round(p[1] * 1e7) / 1e7);
    };
    if (c.kind == "circle" || c.kind == "arc" || c.kind == "ellipse" || c.kind == "earc")
        put(c.center);
    for (const P2& p : c.points)
        put(p);
    k.push_back(std::round(c.radius * 1e7) / 1e7);
    if (c.kind == "earc") {
        put(c.major);
        k.push_back(std::round(c.t0 * 1e9) / 1e9);
    }
    if (c.kind == "conic")
        put(c.apex);
    return k;
}
bool before(const ProjectedCurve& a, const ProjectedCurve& b)
{
    if (a.tag != b.tag)
        return a.tag < b.tag;
    if (a.kind != b.kind)
        return a.kind < b.kind;
    return geometryKey(a) < geometryKey(b);
}

// The same curve twice (either way round, where that's the same).
bool sameCurve(const ProjectedCurve& a, const ProjectedCurve& b, double t)
{
    if (a.kind != b.kind)
        return false;
    auto pts = [&](bool either) {
        if (a.points.size() != b.points.size())
            return false;
        bool fwd = true, back = either;
        for (size_t i = 0; i < a.points.size(); ++i) {
            fwd = fwd && dist(a.points[i], b.points[i]) <= t;
            back = back && dist(a.points[i], b.points[b.points.size() - 1 - i]) <= t;
        }
        return fwd || back;
    };
    if (a.kind == "point" || a.kind == "line")
        return pts(true);
    if (a.kind == "circle")
        return dist(a.center, b.center) <= t && std::abs(a.radius - b.radius) <= t;
    if (a.kind == "arc")
        return dist(a.center, b.center) <= t && std::abs(a.radius - b.radius) <= t && pts(false);
    if (a.kind == "conic")
        return pts(true) && dist(a.apex, b.apex) <= t && std::abs(a.rho - b.rho) <= 1e-9;
    if (a.kind == "earc" || a.kind == "bspline" || a.kind == "ellipse") {
        if (a.kind == "earc" && fullEarc(a) != fullEarc(b))
            return false;
        const auto sa = sampleProjected(a, 8), sb = sampleProjected(b, 8);
        if (sa.size() != sb.size())
            return false;
        bool fwd = true, back = true;
        for (size_t i = 0; i < sa.size(); ++i) {
            fwd = fwd && dist(sa[i], sb[i]) <= t;
            back = back && dist(sa[i], sb[sa.size() - 1 - i]) <= t;
        }
        if (a.kind == "earc" && fullEarc(a)) {   // a full one: the same ellipse, wherever it starts
            if (dist(a.center, b.center) > t || std::abs(a.radius - b.radius) > t ||
                std::abs(dist(a.major, a.center) - dist(b.major, b.center)) > t)
                return false;
            const P2 da = unit(sub(a.major, a.center)), db = unit(sub(b.major, b.center));
            return std::abs(cross(da, db)) * dist(a.major, a.center) <= t;
        }
        return fwd || back;
    }
    return false;
}

void dropDuplicates(std::vector<ProjectedCurve>& v, double t)
{
    auto rep = [](const ProjectedCurve& c) -> P2 {
        if (c.kind == "circle" || c.kind == "arc" || c.kind == "earc" || c.kind == "ellipse")
            return c.center;
        if (c.points.empty())
            return {0, 0};
        if (c.kind == "line" || c.kind == "conic")
            return mul(add(c.points.front(), c.points.back()), 0.5);
        if (c.kind == "bspline")
            return mul(add(c.points.front(), c.points.back()), 0.5);
        return c.points[0];
    };
    PointGrid grid(t * 4);
    std::vector<bool> gone(v.size(), false);
    for (size_t i = 0; i < v.size(); ++i) {
        bool dup = false;
        grid.near(rep(v[i]), t * 2, [&](P2, size_t j) {
            if (!dup && !gone[j] && sameCurve(v[i], v[j], t)) {
                dup = true;
                if (v[i].tag < v[j].tag)
                    v[j].tag = v[i].tag;
            }
        });
        if (dup)
            gone[i] = true;
        else
            grid.add(rep(v[i]), i);
    }
    std::vector<ProjectedCurve> kept;
    for (size_t i = 0; i < v.size(); ++i)
        if (!gone[i])
            kept.push_back(std::move(v[i]));
    v = std::move(kept);
}

// How many curves end at each place (points left out): touching pieces of one line or circle are joined only where
// nothing else ends.
struct EndCount {
    PointGrid grid;
    double r;
    EndCount(const std::vector<ProjectedCurve>& v, double t) : grid(t * 4), r(t)
    {
        size_t n = 0;
        for (const auto& c : v)
            if (c.kind != "point")
                for (const P2& p : endsOf(c))
                    grid.add(p, n++);
    }
    int at(P2 p) const
    {
        int n = 0;
        grid.near(p, r, [&](P2, size_t) { ++n; });
        return n;
    }
};

// Angular ranges [a, b] (b > a, at most a full turn) united; touching ones joined only where `join` says so.
std::vector<std::pair<double, double>> uniteRanges(std::vector<std::pair<double, double>> r, double tolA,
                                                   const std::function<bool(double)>& join, bool& full)
{
    full = false;
    for (auto& [a, b] : r) {
        const double s = std::min(b - a, kTwoPi);
        a = wrap2pi(a);
        b = a + s;
        if (s >= kTwoPi - tolA)
            full = true;
    }
    if (full || r.empty())
        return {};
    std::sort(r.begin(), r.end());
    std::vector<std::pair<double, double>> m;
    for (const auto& x : r) {
        if (!m.empty() && (x.first < m.back().second - tolA || (x.first <= m.back().second + tolA && join(m.back().second)))) {
            m.back().second = std::max(m.back().second, x.second);
            continue;
        }
        m.push_back(x);
    }
    // Round the turn: the last into the first.
    if (m.size() >= 2) {
        const double endLast = m.back().second, startFirst = m.front().first + kTwoPi;
        if (endLast > startFirst + tolA || (endLast >= startFirst - tolA && join(startFirst))) {
            m.front().first = m.back().first;
            m.front().second = std::max(m.front().second + kTwoPi, endLast);
            m.pop_back();
        }
    }
    for (const auto& x : m)
        if (x.second - x.first >= kTwoPi - tolA)
            full = true;
    return m;
}

void mergeArcs(std::vector<ProjectedCurve>& v, const ProjectTolerance& tol, const EndCount& ends)
{
    // Circles and arcs of one circle; ellipses' pieces of one ellipse.
    std::vector<ProjectedCurve> rest, out;
    std::vector<std::vector<size_t>> groups;
    std::vector<ProjectedCurve> round;
    for (auto& c : v)
        (c.kind == "circle" || c.kind == "arc" || c.kind == "earc" ? round : rest).push_back(std::move(c));
    PointGrid grid(tol.snap * 4);
    std::vector<int> groupOf(round.size(), -1);
    auto sameCarrier = [&](const ProjectedCurve& a, const ProjectedCurve& b) {
        const bool ea = a.kind == "earc", eb = b.kind == "earc";
        if (ea != eb || dist(a.center, b.center) > tol.snap || std::abs(a.radius - b.radius) > tol.snap)
            return false;
        if (!ea)
            return true;
        const double la = dist(a.major, a.center), lb = dist(b.major, b.center);
        if (std::abs(la - lb) > tol.snap)
            return false;
        return std::abs(cross(unit(sub(a.major, a.center)), unit(sub(b.major, b.center)))) * la <= tol.snap;
    };
    for (size_t i = 0; i < round.size(); ++i) {
        int g = -1;
        grid.near(round[i].center, tol.snap * 2, [&](P2, size_t j) {
            if (g < 0 && sameCarrier(round[i], round[j]))
                g = groupOf[j];
        });
        if (g < 0) {
            g = int(groups.size());
            groups.emplace_back();
        }
        groupOf[i] = g;
        groups[size_t(g)].push_back(i);
        grid.add(round[i].center, i);
    }
    for (const auto& members : groups) {
        const ProjectedCurve& ref = round[members.front()];
        std::string tagMin = ref.tag;
        for (size_t i : members)
            tagMin = std::min(tagMin, round[i].tag);
        const bool ell = ref.kind == "earc";
        const double rad = ell ? dist(ref.major, ref.center) : ref.radius;
        const double tolA = tol.snap / std::max(std::min(rad, ell ? ref.radius : rad), 1e-9);
        std::vector<std::pair<double, double>> ranges;
        bool anyFull = false;
        const P2 refDir = ell ? unit(sub(ref.major, ref.center)) : P2{1, 0};
        for (size_t i : members) {
            const ProjectedCurve& c = round[i];
            if (c.kind == "circle" || (ell && fullEarc(c))) {
                anyFull = true;
                continue;
            }
            if (ell) {
                const double off = dot(unit(sub(c.major, c.center)), refDir) < 0 ? kPi : 0.0;
                ranges.emplace_back(c.t0 + off, c.t1 + off);
            } else {
                const double a0 = angleOf(sub(c.points[0], c.center));
                ranges.emplace_back(a0, a0 + wrap2pi(angleOf(sub(c.points[1], c.center)) - a0));
            }
        }
        auto at = [&](double t) {
            return ell ? earcAt(ref, t) : add(ref.center, {ref.radius * std::cos(t), ref.radius * std::sin(t)});
        };
        bool full = anyFull;
        std::vector<std::pair<double, double>> united;
        if (!full)
            united = uniteRanges(ranges, tolA, [&](double t) { return ends.at(at(t)) <= 2; }, full);
        if (full) {
            out.push_back(ell ? makeEarc(ref.center, sub(ref.major, ref.center), ref.radius, 0, kTwoPi, tagMin)
                              : makeCircle(ref.center, ref.radius, tagMin));
            continue;
        }
        // Each united range takes the smallest tag of what's in it.
        for (const auto& [a, b] : united) {
            std::string t;
            for (size_t i : members) {
                const ProjectedCurve& c = round[i];
                double s0, s1;
                if (ell) {
                    const double off = dot(unit(sub(c.major, c.center)), refDir) < 0 ? kPi : 0.0;
                    s0 = c.t0 + off;
                    s1 = c.t1 + off;
                } else {
                    s0 = angleOf(sub(c.points[0], c.center));
                    s1 = s0 + wrap2pi(angleOf(sub(c.points[1], c.center)) - s0);
                }
                const double mid = wrap2pi(0.5 * (s0 + s1));
                const bool inside = (mid >= a - tolA && mid <= b + tolA) || (mid + kTwoPi >= a - tolA && mid + kTwoPi <= b + tolA);
                if (inside && (t.empty() || c.tag < t))
                    t = c.tag;
            }
            if (t.empty())
                t = tagMin;
            if (members.size() == 1) {   // as it was (its ends exactly where they were)
                out.push_back(round[members.front()]);
                continue;
            }
            if (ell) {
                out.push_back(makeEarc(ref.center, sub(ref.major, ref.center), ref.radius, a, b, t));
            } else {
                ProjectedCurve c = makeArc(ref.center, ref.radius, a, b, t);
                // The ends of the pieces it's made of, where they were exactly.
                for (size_t i : members)
                    if (round[i].kind == "arc")
                        for (P2& e : c.points)
                            for (const P2& q : round[i].points)
                                if (dist(e, q) < tol.snap)
                                    e = q;
                recenter(c);
                out.push_back(c);
            }
        }
    }
    v = std::move(rest);
    for (auto& c : out)
        v.push_back(std::move(c));
}

void mergeLines(std::vector<ProjectedCurve>& v, const ProjectTolerance& tol, const EndCount& ends)
{
    std::vector<ProjectedCurve> lines, out;
    for (auto& c : v)
        (c.kind == "line" ? lines : out).push_back(std::move(c));
    struct Carrier {
        double angle, offset;
        size_t i;
    };
    std::vector<Carrier> cs;
    for (size_t i = 0; i < lines.size(); ++i) {
        const P2 d = sub(lines[i].points[1], lines[i].points[0]);
        double a = std::atan2(d[1], d[0]);
        if (a < 0)
            a += kPi;
        if (a >= kPi - 1e-9)
            a -= kPi;
        const P2 u{std::cos(a), std::sin(a)};
        cs.push_back({a, cross(u, lines[i].points[0]), i});
    }
    std::sort(cs.begin(), cs.end(), [](const Carrier& a, const Carrier& b) {
        return a.angle != b.angle ? a.angle < b.angle : a.offset < b.offset;
    });
    // Groups: by angle (consecutive within a hair), then by offset.
    std::vector<std::vector<size_t>> groups;
    for (size_t s = 0; s < cs.size();) {
        size_t e = s + 1;
        while (e < cs.size() && cs[e].angle - cs[e - 1].angle < 1e-9)
            ++e;
        std::vector<Carrier> band(cs.begin() + long(s), cs.begin() + long(e));
        std::sort(band.begin(), band.end(), [](const Carrier& a, const Carrier& b) { return a.offset < b.offset; });
        for (size_t p = 0; p < band.size();) {
            size_t q = p + 1;
            while (q < band.size() && band[q].offset - band[q - 1].offset <= tol.snap)
                ++q;
            std::vector<size_t> g;
            for (size_t k = p; k < q; ++k)
                g.push_back(band[k].i);
            groups.push_back(g);
            p = q;
        }
        s = e;
    }
    for (const auto& g : groups) {
        if (g.size() == 1) {
            out.push_back(std::move(lines[g[0]]));
            continue;
        }
        const ProjectedCurve& ref = lines[g[0]];
        const P2 u = unit(sub(ref.points[1], ref.points[0]));
        const P2 o = ref.points[0];
        struct Span {
            double a, b;
            P2 pa, pb;
            std::string tag;
        };
        std::vector<Span> spans;
        for (size_t i : g) {
            const ProjectedCurve& c = lines[i];
            double a = dot(sub(c.points[0], o), u), b = dot(sub(c.points[1], o), u);
            P2 pa = c.points[0], pb = c.points[1];
            if (a > b) {
                std::swap(a, b);
                std::swap(pa, pb);
            }
            spans.push_back({a, b, pa, pb, c.tag});
        }
        std::sort(spans.begin(), spans.end(), [](const Span& x, const Span& y) { return x.a < y.a; });
        std::vector<Span> m;
        for (const Span& s : spans) {
            if (!m.empty() && (s.a < m.back().b - tol.snap || (s.a <= m.back().b + tol.snap && ends.at(m.back().pb) <= 2))) {
                if (s.b > m.back().b) {
                    m.back().b = s.b;
                    m.back().pb = s.pb;
                }
                m.back().tag = std::min(m.back().tag, s.tag);
                continue;
            }
            m.push_back(s);
        }
        for (const Span& s : m)
            out.push_back(makeLine(s.pa, s.pb, s.tag));
    }
    v = std::move(out);
}

// ---- The outline: what bounds the shape's shadow on the plane.

struct Curve2d {
    Handle(Geom2d_Curve) c;
    double a = 0, b = 0;   // its range
};
Curve2d toGeom2d(const ProjectedCurve& p)
{
    Curve2d out;
    try {
        if (p.kind == "line") {
            const P2 d = sub(p.points[1], p.points[0]);
            out.c = new Geom2d_Line(gp_Pnt2d(p.points[0][0], p.points[0][1]), gp_Dir2d(d[0], d[1]));
            out.b = len(d);
        } else if (p.kind == "circle" || p.kind == "arc") {
            out.c = new Geom2d_Circle(gp_Ax2d(gp_Pnt2d(p.center[0], p.center[1]), gp_Dir2d(1, 0)), p.radius);
            if (p.kind == "circle") {
                out.b = kTwoPi;
            } else {
                out.a = angleOf(sub(p.points[0], p.center));
                out.b = out.a + wrap2pi(angleOf(sub(p.points[1], p.center)) - out.a);
            }
        } else if (p.kind == "earc") {
            const P2 M = unit(sub(p.major, p.center)), m = rot90(M);
            const double R = dist(p.major, p.center);
            out.c = new Geom2d_Ellipse(gp_Ax22d(gp_Pnt2d(p.center[0], p.center[1]), gp_Dir2d(M[0], M[1]), gp_Dir2d(m[0], m[1])),
                                       std::max(R, p.radius), std::min(R, p.radius));
            out.a = p.t0;
            out.b = p.t1;
        } else if (p.kind == "bspline") {
            TColgp_Array1OfPnt2d P(1, int(p.points.size()));
            for (size_t i = 0; i < p.points.size(); ++i)
                P.SetValue(int(i) + 1, gp_Pnt2d(p.points[i][0], p.points[i][1]));
            std::vector<double> uk;
            std::vector<int> mk;
            for (double k : p.knots) {
                if (!uk.empty() && std::abs(k - uk.back()) < 1e-12)
                    ++mk.back();
                else {
                    uk.push_back(k);
                    mk.push_back(1);
                }
            }
            TColStd_Array1OfReal K(1, int(uk.size()));
            TColStd_Array1OfInteger Mu(1, int(mk.size()));
            for (size_t i = 0; i < uk.size(); ++i) {
                K.SetValue(int(i) + 1, uk[i]);
                Mu.SetValue(int(i) + 1, mk[i]);
            }
            if (p.weights.empty()) {
                out.c = new Geom2d_BSplineCurve(P, K, Mu, p.degree);
            } else {
                TColStd_Array1OfReal W(1, int(p.weights.size()));
                for (size_t i = 0; i < p.weights.size(); ++i)
                    W.SetValue(int(i) + 1, p.weights[i]);
                out.c = new Geom2d_BSplineCurve(P, W, K, Mu, p.degree);
            }
            out.a = 0;
            out.b = 1;
        }
    } catch (const Standard_Failure&) {
        out.c.Nullify();
    }
    return out;
}

// The part of a piece from a to b (its own parameter, as toGeom2d's).
ProjectedCurve subPiece(const ProjectedCurve& p, const Curve2d& g, double a, double b)
{
    if (p.kind == "line") {
        const P2 u = unit(sub(p.points[1], p.points[0]));
        return makeLine(add(p.points[0], mul(u, a)), add(p.points[0], mul(u, b)), p.tag);
    }
    if (p.kind == "circle" || p.kind == "arc")
        return makeArc(p.center, p.radius, a, b, p.tag);
    if (p.kind == "earc")
        return makeEarc(p.center, sub(p.major, p.center), p.radius, a, b, p.tag);
    if (p.kind == "bspline") {
        Handle(Geom2d_BSplineCurve) bs = Handle(Geom2d_BSplineCurve)::DownCast(g.c->Copy());
        bs->Segment(a, b);
        ProjectedCurve c = p;
        c.points.clear();
        c.weights.clear();
        c.knots.clear();
        for (int i = 1; i <= bs->NbPoles(); ++i) {
            c.points.push_back({bs->Pole(i).X(), bs->Pole(i).Y()});
            if (bs->IsRational())
                c.weights.push_back(bs->Weight(i));
        }
        const double k0 = bs->FirstParameter(), k1 = bs->LastParameter();
        for (int i = 1; i <= bs->NbKnots(); ++i)
            for (int m = 0; m < bs->Multiplicity(i); ++m)
                c.knots.push_back((bs->Knot(i) - k0) / (k1 - k0));
        return c;
    }
    return p;
}

void keepOutline(std::vector<ProjectedCurve>& v, const TopoDS_Shape& shape, const gp_Pln& pln, const ProjectTolerance& tol)
{
    std::vector<Curve2d> g;
    std::vector<Bnd_Box2d> boxes;
    for (const ProjectedCurve& c : v) {
        g.push_back(toGeom2d(c));
        Bnd_Box2d box;
        if (!g.back().c.IsNull()) {
            try {
                BndLib_Add2dCurve::Add(g.back().c, g.back().a, g.back().b, tol.snap, box);
            } catch (const Standard_Failure&) {
            }
        }
        boxes.push_back(box);
    }
    // Where each piece is crossed by the others.
    std::vector<std::vector<double>> cuts(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        if (g[i].c.IsNull())
            continue;
        for (size_t j = i + 1; j < v.size(); ++j) {
            if (g[j].c.IsNull() || boxes[i].IsOut(boxes[j]))
                continue;
            try {
                Handle(Geom2d_TrimmedCurve) ci = new Geom2d_TrimmedCurve(g[i].c, g[i].a, g[i].b);
                Handle(Geom2d_TrimmedCurve) cj = new Geom2d_TrimmedCurve(g[j].c, g[j].a, g[j].b);
                Geom2dAPI_InterCurveCurve x(ci, cj, tol.snap);
                const Geom2dInt_GInter& in = x.Intersector();
                for (int k = 1; k <= in.NbPoints(); ++k) {
                    cuts[i].push_back(in.Point(k).ParamOnFirst());
                    cuts[j].push_back(in.Point(k).ParamOnSecond());
                }
            } catch (const Standard_Failure&) {
            }
        }
    }
    // Is a sketch point inside the shadow: does the line through it, along the plane's normal, meet the shape?
    const Frame2 F(pln);
    IntCurvesFace_ShapeIntersector hit;
    hit.Load(shape, tol.same);
    Bnd_Box sb;
    BRepBndLib::Add(shape, sb, false);
    const double reach = sb.IsVoid() ? 1e6 : 2 * (std::sqrt(sb.SquareExtent()) + sb.Distance(Bnd_Box(F.o, F.o)) + 1);
    auto inside = [&](P2 q) {
        hit.Perform(gp_Lin(F.world(q), gp_Dir(F.n)), -reach, reach);
        return hit.IsDone() && hit.NbPnt() > 0;
    };
    const double delta = std::clamp(1e-4 * tol.size, 10 * tol.snap, 0.05);
    std::vector<ProjectedCurve> kept;
    for (size_t i = 0; i < v.size(); ++i) {
        if (g[i].c.IsNull()) {
            kept.push_back(v[i]);
            continue;
        }
        std::vector<double> ts{g[i].a, g[i].b};
        for (double t : cuts[i])
            if (t > g[i].a && t < g[i].b)
                ts.push_back(t);
        std::sort(ts.begin(), ts.end());
        std::vector<std::pair<double, double>> on;
        for (size_t k = 0; k + 1 < ts.size(); ++k) {
            const double a = ts[k], b = ts[k + 1];
            if (b - a < 1e-12)
                continue;
            gp_Pnt2d p;
            gp_Vec2d d;
            g[i].c->D1(0.5 * (a + b), p, d);
            if (d.Magnitude() < 1e-15)
                continue;
            const P2 m{p.X(), p.Y()}, nrm = rot90(unit({d.X(), d.Y()}));
            if (inside(add(m, mul(nrm, delta))) != inside(sub(m, mul(nrm, delta)))) {
                if (!on.empty() && std::abs(on.back().second - a) < 1e-12)
                    on.back().second = b;
                else
                    on.emplace_back(a, b);
            }
        }
        if (on.empty())
            continue;
        const bool closed = v[i].kind == "circle" || (v[i].kind == "earc" && fullEarc(v[i]));
        if (on.size() == 1 && on[0].first <= g[i].a + 1e-12 && on[0].second >= g[i].b - 1e-12) {
            kept.push_back(v[i]);
            continue;
        }
        if (closed && on.size() >= 2 && on.front().first <= g[i].a + 1e-12 && on.back().second >= g[i].b - 1e-12) {
            on.front().first = on.back().first - (g[i].b - g[i].a);
            on.pop_back();
        }
        int n = 0;
        for (const auto& [a, b] : on) {
            ProjectedCurve c = subPiece(v[i], g[i], a, b);
            if (n++)
                c.tag += "." + std::to_string(n);
            kept.push_back(c);
        }
    }
    v = std::move(kept);
}

// Elliptical arcs leave as ellipses (whole) or conics of at most 90 degrees each.
void finishEarcs(std::vector<ProjectedCurve>& v)
{
    std::vector<ProjectedCurve> out;
    for (auto& c : v) {
        if (c.kind != "earc") {
            out.push_back(std::move(c));
            continue;
        }
        if (fullEarc(c)) {
            ProjectedCurve e;
            e.kind = "ellipse";
            e.center = c.center;
            e.major = c.major;
            e.radius = c.radius;
            e.tag = c.tag;
            out.push_back(e);
            continue;
        }
        const double sweep = c.t1 - c.t0;
        const int k = std::max(1, int(std::ceil(sweep / (kPi / 2) - 1e-9)));
        const P2 M = sub(c.major, c.center), m = mul(rot90(unit(M)), c.radius);
        for (int i = 0; i < k; ++i) {
            const double ta = c.t0 + sweep * i / k, tb = c.t0 + sweep * (i + 1) / k, h = tb - ta, mid = 0.5 * (ta + tb);
            ProjectedCurve q;
            q.kind = "conic";
            q.points = {earcAt(c, ta), earcAt(c, tb)};
            q.apex = add(c.center, mul(add(mul(M, std::cos(mid)), mul(m, std::sin(mid))), 1 / std::cos(h / 2)));
            const double w = std::cos(h / 2);
            q.rho = w / (1 + w);
            q.tag = k == 1 ? c.tag : c.tag + "/" + std::to_string(i);
            out.push_back(q);
        }
    }
    v = std::move(out);
}

// Ends that nearly meet: onto one point (arcs' and conics' ends first, then lines', then splines'), so outlines close
// and corners are one point.
void snapEnds(std::vector<ProjectedCurve>& v, const ProjectTolerance& tol)
{
    struct End {
        int rank;
        size_t piece;
        size_t index;
    };
    std::vector<End> ends;
    auto rank = [](const std::string& k) { return k == "arc" ? 0 : k == "conic" ? 1 : k == "line" ? 2 : k == "bspline" ? 3 : 4; };
    for (size_t i = 0; i < v.size(); ++i) {
        const ProjectedCurve& c = v[i];
        if (!hasEnds(c) && c.kind != "point")
            continue;
        if (c.kind == "point") {
            ends.push_back({4, i, 0});
            continue;
        }
        ends.push_back({rank(c.kind), i, 0});
        ends.push_back({rank(c.kind), i, c.points.size() - 1});
    }
    std::stable_sort(ends.begin(), ends.end(), [](const End& a, const End& b) {
        return a.rank != b.rank ? a.rank < b.rank : a.piece != b.piece ? a.piece < b.piece : a.index < b.index;
    });
    PointGrid grid(tol.snap * 4);
    std::vector<P2> reps;
    std::vector<bool> moved(v.size(), false);
    for (const End& e : ends) {
        P2& p = v[e.piece].points[e.index];
        size_t best = size_t(-1);
        double bd = 1e300;
        grid.near(p, tol.snap, [&](P2 q, size_t id) {
            const double d = dist(p, q);
            if (d < bd) {
                bd = d;
                best = id;
            }
        });
        if (best == size_t(-1)) {
            grid.add(p, reps.size());
            reps.push_back(p);
        } else if (p != reps[best]) {
            p = reps[best];
            moved[e.piece] = true;
        }
    }
    // An arc whose ends moved: its centre onto their bisector, so they're as far from it.
    for (size_t i = 0; i < v.size(); ++i)
        if (moved[i])
            recenter(v[i]);
}

} // namespace

void cleanProjection(std::vector<ProjectedCurve>& v, const ProjectTolerance& tol, const CleanOptions& opt)
{
    // Nothing without size or that isn't a number.
    auto bad = [&](const ProjectedCurve& c) {
        for (const P2& p : c.points)
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]))
                return true;
        if ((c.kind == "circle" || c.kind == "arc" || c.kind == "earc") && !(c.radius > tol.same))
            return true;
        if (c.kind == "line" && dist(c.points[0], c.points[1]) < tol.same)
            return true;
        return false;
    };
    v.erase(std::remove_if(v.begin(), v.end(), bad), v.end());
    std::stable_sort(v.begin(), v.end(), before);
    dropDuplicates(v, tol.snap);
    if (opt.merge) {
        const EndCount ends(v, tol.snap);
        mergeArcs(v, tol, ends);
        mergeLines(v, tol, ends);
        std::stable_sort(v.begin(), v.end(), before);
        dropDuplicates(v, tol.snap);
    }
    if (opt.outlineOf && opt.plane) {
        v.erase(std::remove_if(v.begin(), v.end(), [](const ProjectedCurve& c) { return c.kind == "point"; }), v.end());
        keepOutline(v, *opt.outlineOf, *opt.plane, tol);
    }
    finishEarcs(v);
    std::stable_sort(v.begin(), v.end(), before);
    snapEnds(v, tol);
    // Points: only lone ones, unless they're what was asked for; one for each place.
    {
        PointGrid endGrid(tol.snap * 4), pointGrid(tol.snap * 4);
        size_t n = 0;
        for (const auto& c : v)
            if (c.kind != "point")
                for (const P2& p : endsOf(c))
                    endGrid.add(p, n++);
        std::vector<ProjectedCurve> kept;
        size_t np = 0;
        for (auto& c : v) {
            if (c.kind == "point") {
                bool onEnd = false, again = false;
                endGrid.near(c.points[0], tol.snap, [&](P2, size_t) { onEnd = true; });
                pointGrid.near(c.points[0], tol.snap, [&](P2, size_t) { again = true; });
                if ((onEnd && !opt.keepPoints) || again)
                    continue;
                pointGrid.add(c.points[0], np++);
            }
            kept.push_back(std::move(c));
        }
        v = std::move(kept);
    }
    std::stable_sort(v.begin(), v.end(), before);
    std::map<std::string, int> seen;
    for (auto& c : v) {
        const int n = ++seen[c.tag];
        if (n > 1)
            c.tag += "#" + std::to_string(n);
    }
}

} // namespace cc::doc::features
