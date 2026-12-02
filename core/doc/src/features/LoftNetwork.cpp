#include "LoftNetwork.h"
#include "cc/doc/Feature.h"
#include <BRepAdaptor_Curve.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <Eigen/Dense>
#include <GCPnts_AbscissaPoint.hxx>
#include <GeomAPI_ProjectPointOnCurve.hxx>
#include <TColStd_Array1OfInteger.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TColgp_Array2OfPnt.hxx>
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>

namespace cc::doc::features {
namespace {
using Vec = Eigen::Vector3d;
Vec vector(const gp_Pnt& p)
{
    return {p.X(), p.Y(), p.Z()};
}
Vec vector(const gp_Vec& p)
{
    return {p.X(), p.Y(), p.Z()};
}
gp_Pnt point(const Vec& p)
{
    return {p.x(), p.y(), p.z()};
}
struct Jet {
    Vec p, d;
};

// True arc length within every edge as well as between edges. Native spline
// parameters are not a correspondence rule: splitting the same spline must not
// change the shape flow. Orientation is retained independently of curve domains.
class ArcPath {
    struct Edge {
        TopoDS_Edge edge;
        Handle(Geom_Curve) curve;
        double a, b, start, length;
        bool reverse;
    };
    std::vector<Edge> edges;
    double length = 0;
    bool closed;

  public:
    std::vector<double> breaks{0};
    ArcPath(const TopoDS_Wire& wire, bool periodic) : closed(periodic)
    {
        for (BRepTools_WireExplorer ex(wire); ex.More(); ex.Next()) {
            auto e = ex.Current();
            BRepAdaptor_Curve ac(e);
            const double l = GCPnts_AbscissaPoint::Length(ac, 1e-8);
            double a, b;
            auto c = BRep_Tool::Curve(e, a, b);
            if (c.IsNull() || l < 1e-9)
                throw FeatureError("The loft network contains a degenerate curve");
            edges.push_back({e, c, a, b, length, l, e.Orientation() == TopAbs_REVERSED});
            length += l;
            breaks.push_back(length);
        }
        if (edges.empty())
            throw FeatureError("The loft network contains an empty curve");
        for (auto& b : breaks)
            b /= length;
    }
    double parameter(const gp_Pnt& p) const
    {
        double best = 1e100, t = 0;
        for (const auto& e : edges) {
            GeomAPI_ProjectPointOnCurve proj(p, e.curve, e.a, e.b);
            if (proj.NbPoints() && proj.LowerDistance() < best) {
                best = proj.LowerDistance();
                BRepAdaptor_Curve ac(e.edge);
                const double q = proj.LowerDistanceParameter();
                double l = std::abs(q - e.a) < 1e-12 ? 0 : GCPnts_AbscissaPoint::Length(ac, e.a, q, 1e-8);
                if (e.reverse)
                    l = e.length - l;
                t = (e.start + l) / length;
            }
        }
        return std::clamp(t, 0.0, 1.0);
    }
    Jet at(double t, int side) const
    {
        if (closed) {
            t -= std::floor(t);
            if (t < 1e-11 && side < 0)
                t = 1;
        } else
            t = std::clamp(t, 0.0, 1.0);
        const double target = t * length;
        size_t i = 0;
        while (i + 1 < edges.size() &&
               (target > edges[i].start + edges[i].length + length * 1e-11 ||
                (side > 0 && std::abs(target - edges[i].start - edges[i].length) < length * 1e-11)))
            ++i;
        const auto& e = edges[i];
        double l = std::clamp(target - e.start, 0.0, e.length);
        if (e.reverse)
            l = e.length - l;
        double q = e.a;
        if (l >= e.length - 1e-10)
            q = e.b;
        else if (l > 1e-10) {
            BRepAdaptor_Curve ac(e.edge);
            GCPnts_AbscissaPoint solve(1e-9, ac, l, e.a);
            if (!solve.IsDone())
                throw FeatureError("Could not parameterize a loft curve by length");
            q = solve.Parameter();
        }
        gp_Pnt p;
        gp_Vec d;
        e.curve->D1(q, p, d);
        const double speed = d.Magnitude();
        if (speed < 1e-12)
            throw FeatureError("A loft curve has an undefined tangent");
        return {vector(p), vector(d) * ((e.reverse ? -length : length) / speed)};
    }
};

// Monotone cubic correspondence. Every crossing keeps its exact station; the
// speed stays continuous at guides/sections, without reversing the input curve.
class ParameterMap {
    std::vector<double> x, y, m;

  public:
    ParameterMap(std::vector<double> xx, std::vector<double> yy, bool periodic)
        : x(std::move(xx)), y(std::move(yy)), m(x.size())
    {
        std::vector<double> h, d;
        for (size_t i = 1; i < x.size(); ++i) {
            h.push_back(x[i] - x[i - 1]);
            if (h.back() < 1e-9 || y[i] - y[i - 1] < 1e-9)
                throw FeatureError("Loft crossings are too close to establish a stable correspondence");
            d.push_back((y[i] - y[i - 1]) / h.back());
        }
        auto slope = [](double hl, double hr, double dl, double dr) {
            const double w1 = 2 * hr + hl, w2 = hr + 2 * hl;
            return (w1 + w2) / (w1 / dl + w2 / dr);
        };
        m.front() = d.front();
        m.back() = d.back();
        for (size_t i = 1; i + 1 < x.size(); ++i)
            m[i] = slope(h[i - 1], h[i], d[i - 1], d[i]);
        if (periodic)
            m.front() = m.back() = slope(h.back(), h.front(), d.back(), d.front());
    }
    std::pair<double, double> at(double t) const
    {
        auto it = std::upper_bound(x.begin(), x.end(), t);
        size_t i = std::clamp<size_t>(it - x.begin(), 1, x.size() - 1) - 1;
        const double h = x[i + 1] - x[i], s = std::clamp((t - x[i]) / h, 0.0, 1.0);
        const double s2 = s * s, s3 = s2 * s;
        return {(2 * s3 - 3 * s2 + 1) * y[i] + (s3 - 2 * s2 + s) * h * m[i] + (-2 * s3 + 3 * s2) * y[i + 1] +
                    (s3 - s2) * h * m[i + 1],
                ((6 * s2 - 6 * s) * y[i] + (-6 * s2 + 6 * s) * y[i + 1]) / h + (3 * s2 - 4 * s + 1) * m[i] +
                    (3 * s2 - 2 * s) * m[i + 1]};
    }
    double inverse(double t) const
    {
        double lo = 0, hi = 1;
        for (int i = 0; i < 45; ++i) {
            const double mid = (lo + hi) * 0.5;
            (at(mid).first < t ? lo : hi) = mid;
        }
        return (lo + hi) * 0.5;
    }
};

struct Curve {
    std::shared_ptr<ArcPath> path;
    ParameterMap map;
    std::vector<double> breaks;
    mutable std::map<std::pair<double, int>, Jet> cache;
    Curve(std::shared_ptr<ArcPath> p, const std::vector<double>& stations, const std::vector<double>& positions,
          bool periodic)
        : path(std::move(p)), map(stations, positions, periodic), breaks(stations)
    {
        for (double t : path->breaks) {
            if (periodic && t < positions.front() + 1e-10)
                t += 1;
            if (t > positions.front() + 1e-10 && t < positions.back() - 1e-10)
                breaks.push_back(map.inverse(t));
        }
    }
    Jet at(double t, int side) const
    {
        const auto key = std::make_pair(t, side);
        auto found = cache.find(key);
        if (found != cache.end())
            return found->second;
        auto [p, derivative] = map.at(t);
        Jet j = path->at(p, side);
        j.d *= derivative;
        cache.emplace(key, j);
        return j;
    }
};

// Cardinal natural cubic interpolation (periodic around a closed profile).
// It is linear in the supplied values, so the Gordon correction is exact and
// shared patches use identical first and second derivatives across stations.
class Blend {
    std::vector<double> stations;
    Eigen::MatrixXd second;
    bool periodic;

  public:
    Blend(std::vector<double> s, bool closed) : stations(std::move(s)), periodic(closed)
    {
        const int n = int(stations.size());
        Eigen::MatrixXd a = Eigen::MatrixXd::Zero(n, n), b = a;
        for (int i = 0; i < n; ++i) {
            if (!periodic && (i == 0 || i + 1 == n)) {
                a(i, i) = 1;
                continue;
            }
            const int prev = (i + n - 1) % n, next = (i + 1) % n;
            const double hl = i ? stations[i] - stations[prev] : 1 - stations.back();
            const double hr = i + 1 < n ? stations[next] - stations[i] : 1 - stations[i];
            a(i, prev) += hl;
            a(i, i) += 2 * (hl + hr);
            a(i, next) += hr;
            b(i, prev) += 6 / hl;
            b(i, i) -= 6 / hl + 6 / hr;
            b(i, next) += 6 / hr;
        }
        auto lu = a.fullPivLu();
        if (!lu.isInvertible())
            throw FeatureError("The loft network has coincident interpolation stations");
        second = lu.solve(b);
    }
    std::pair<Eigen::VectorXd, Eigen::VectorXd> at(double t) const
    {
        const int n = int(stations.size());
        int i = int(std::upper_bound(stations.begin(), stations.end(), t) - stations.begin()) - 1;
        i = std::clamp(i, 0, periodic ? n - 1 : n - 2);
        const int next = (i + 1) % n;
        const double h = (next ? stations[next] : 1) - stations[i];
        const double b = std::clamp((t - stations[i]) / h, 0.0, 1.0), a = 1 - b;
        Eigen::VectorXd w =
            ((a * a * a - a) * second.row(i) + (b * b * b - b) * second.row(next)).transpose() * (h * h / 6);
        Eigen::VectorXd dw =
            ((1 - 3 * a * a) * second.row(i) + (3 * b * b - 1) * second.row(next)).transpose() * (h / 6);
        w[i] += a;
        w[next] += b;
        dw[i] -= 1 / h;
        dw[next] += 1 / h;
        return {w, dw};
    }
};

std::vector<double> cuts(const std::vector<Curve>& curves, double tolerance)
{
    std::vector<double> out{0, 1};
    for (const auto& c : curves)
        out.insert(out.end(), c.breaks.begin(), c.breaks.end());
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end(), [](double a, double b) { return std::abs(a - b) < 1e-9; }),
              out.end());
    if (out.size() > 129)
        throw FeatureError(
            "The loft curve network needs too many spans; simplify its curves or increase Guide Tolerance");
    out.front() = 0;
    out.back() = 1;
    for (size_t i = 0; i + 1 < out.size();) {
        const double a = out[i], b = out[i + 1], h = b - a;
        bool refine = false;
        for (const auto& c : curves) {
            const auto p = c.at(a, 1), q = c.at(b, -1);
            for (double s : {0.25, 0.5, 0.75}) {
                Vec approx = (2 * s * s * s - 3 * s * s + 1) * p.p + (s * s * s - 2 * s * s + s) * h * p.d +
                             (-2 * s * s * s + 3 * s * s) * q.p + (s * s * s - s * s) * h * q.d;
                if ((approx - c.at(a + h * s, 1).p).norm() > tolerance)
                    refine = true;
            }
        }
        if (refine) {
            if (out.size() >= 129 || h < 1e-9)
                throw FeatureError(
                    "The loft curve network needs too many spans; simplify its curves or increase Guide Tolerance");
            out.insert(out.begin() + i + 1, (a + b) * 0.5);
        } else
            ++i;
    }
    return out;
}

struct SurfaceJet {
    Vec p = Vec::Zero(), u = p, v = p, uv = p;
};
} // namespace

LoftNetworkSurface loftNetwork(const std::vector<TopoDS_Wire>& sections, const std::vector<TopoDS_Wire>& rails,
                               const std::vector<std::vector<gp_Pnt>>& crossings, bool closed, double tolerance)
{
    const size_t ns = sections.size(), nr = rails.size();
    std::vector<std::shared_ptr<ArcPath>> sp, rp;
    for (const auto& w : sections)
        sp.push_back(std::make_shared<ArcPath>(w, closed));
    for (const auto& w : rails)
        rp.push_back(std::make_shared<ArcPath>(w, false));
    std::vector<std::vector<double>> su(ns), rv(nr);
    std::vector<double> us(nr, 0), vs(ns, 0);
    for (size_t i = 0; i < ns; ++i) {
        for (size_t j = 0; j < nr; ++j) {
            double t = sp[i]->parameter(crossings[i][j]);
            if (closed && j && t < su[i].back() + 1e-8)
                t += 1;
            su[i].push_back(t);
            us[j] += (t - (closed ? su[i][0] : 0)) / ns;
        }
        if (closed)
            su[i].push_back(su[i][0] + 1);
        else {
            su[i].front() = 0;
            su[i].back() = 1;
        }
    }
    for (size_t j = 0; j < nr; ++j) {
        for (size_t i = 0; i < ns; ++i) {
            double t = rp[j]->parameter(crossings[i][j]);
            rv[j].push_back(t);
            vs[i] += t / nr;
        }
        rv[j].front() = 0;
        rv[j].back() = 1;
    }
    us.front() = 0;
    if (!closed)
        us.back() = 1;
    vs.front() = 0;
    vs.back() = 1;
    std::vector<double> uMap = us;
    if (closed)
        uMap.push_back(1);
    std::vector<Curve> profiles, guides;
    for (size_t i = 0; i < ns; ++i)
        profiles.emplace_back(sp[i], uMap, su[i], closed);
    for (size_t j = 0; j < nr; ++j)
        guides.emplace_back(rp[j], vs, rv[j], false);
    const auto u = cuts(profiles, tolerance * 0.1), v = cuts(guides, tolerance * 0.1);
    const size_t nu = 3 * (u.size() - 1) + 1, nv = 3 * (v.size() - 1) + 1;
    if (nu * nv > 100000)
        throw FeatureError("The loft network is too dense; simplify its curves or increase Guide Tolerance");
    Blend ub(us, closed), vb(vs, false);
    auto jet = [&](double x, double y, int sideU, int sideV) {
        auto [wu, du] = ub.at(x);
        auto [wv, dv] = vb.at(y);
        SurfaceJet s;
        for (size_t i = 0; i < ns; ++i) {
            auto p = profiles[i].at(x, sideU);
            s.p += wv[i] * p.p;
            s.u += wv[i] * p.d;
            s.v += dv[i] * p.p;
            s.uv += dv[i] * p.d;
        }
        for (size_t j = 0; j < nr; ++j) {
            auto p = guides[j].at(y, sideV);
            s.p += wu[j] * p.p;
            s.u += du[j] * p.p;
            s.v += wu[j] * p.d;
            s.uv += du[j] * p.d;
        }
        for (size_t i = 0; i < ns; ++i)
            for (size_t j = 0; j < nr; ++j) {
                const auto p = vector(crossings[i][j]);
                s.p -= wu[j] * wv[i] * p;
                s.u -= du[j] * wv[i] * p;
                s.v -= wu[j] * dv[i] * p;
                s.uv -= du[j] * dv[i] * p;
            }
        return s;
    };
    // Bicubic Hermite spans represent the Gordon sum, including its mixed
    // derivatives. Shared knots/derivatives make seams independent of sewing.
    TColgp_Array2OfPnt poles(1, int(nu), 1, int(nv));
    for (size_t i = 0; i + 1 < u.size(); ++i)
        for (size_t j = 0; j + 1 < v.size(); ++j)
            for (int a = 0; a < 2; ++a)
                for (int b = 0; b < 2; ++b) {
                    const double hu = (u[i + 1] - u[i]) * (a ? -1 : 1) / 3, hv = (v[j + 1] - v[j]) * (b ? -1 : 1) / 3;
                    auto s = jet(u[i + a], v[j + b], a ? -1 : 1, b ? -1 : 1);
                    const int ia = int(3 * i + 3 * a + 1), jb = int(3 * j + 3 * b + 1), da = a ? -1 : 1,
                              db = b ? -1 : 1;
                    poles.SetValue(ia, jb, point(s.p));
                    poles.SetValue(ia + da, jb, point(s.p + hu * s.u));
                    poles.SetValue(ia, jb + db, point(s.p + hv * s.v));
                    poles.SetValue(ia + da, jb + db, point(s.p + hu * s.u + hv * s.v + hu * hv * s.uv));
                }
    TColStd_Array1OfReal uk(1, int(u.size())), vk(1, int(v.size()));
    TColStd_Array1OfInteger um(1, int(u.size())), vm(1, int(v.size()));
    for (size_t i = 0; i < u.size(); ++i) {
        uk.SetValue(int(i + 1), u[i]);
        um.SetValue(int(i + 1), i == 0 || i + 1 == u.size() ? 4 : 3);
    }
    for (size_t i = 0; i < v.size(); ++i) {
        vk.SetValue(int(i + 1), v[i]);
        vm.SetValue(int(i + 1), i == 0 || i + 1 == v.size() ? 4 : 3);
    }
    Handle(Geom_BSplineSurface) surface = new Geom_BSplineSurface(poles, uk, vk, um, vm, 3, 3);
    // Hermite spans have matching derivatives on smooth input, but multiplicity
    // three advertises only C0 to downstream OCCT tools. Remove redundant knots
    // so offsets/thickening see the actual C1 continuity. Genuine corners remain.
    const double knotTolerance = std::min(1e-7, tolerance * 0.001);
    for (int i = 2; i < surface->NbUKnots(); ++i)
        surface->RemoveUKnot(i, 2, knotTolerance);
    for (int i = 2; i < surface->NbVKnots(); ++i)
        surface->RemoveVKnot(i, 2, knotTolerance);
    double error = 0;
    for (size_t i = 0; i < ns; ++i)
        for (size_t k = 0; k + 1 < u.size(); ++k)
            for (int n = 0; n <= 8; ++n) {
                double t = u[k] + (u[k + 1] - u[k]) * n / 8;
                error =
                    std::max(error, (vector(surface->Value(t, vs[i])) - profiles[i].at(t, n == 8 ? -1 : 1).p).norm());
            }
    for (size_t j = 0; j < nr; ++j)
        for (size_t k = 0; k + 1 < v.size(); ++k)
            for (int n = 0; n <= 8; ++n) {
                double t = v[k] + (v[k + 1] - v[k]) * n / 8;
                error = std::max(error, (vector(surface->Value(us[j], t)) - guides[j].at(t, n == 8 ? -1 : 1).p).norm());
            }
    if (!std::isfinite(error) || error > tolerance)
        throw FeatureError("The guided surface cannot follow the curve network within Guide Tolerance");
    for (size_t i = 0; i + 1 < u.size(); ++i)
        for (size_t j = 0; j + 1 < v.size(); ++j) {
            const double x = (u[i] + u[i + 1]) * 0.5, y = (v[j] + v[j + 1]) * 0.5;
            gp_Pnt p;
            gp_Vec du, dv;
            surface->D1(x, y, p, du, dv);
            const auto intended = jet(x, y, 1, 1);
            const Vec actual = vector(du).cross(vector(dv)), expected = intended.u.cross(intended.v);
            if (!actual.allFinite() || actual.norm() < 1e-10 * du.Magnitude() * dv.Magnitude() ||
                actual.dot(expected) <= 0)
                throw FeatureError("The loft network folds or collapses between its curves; adjust section "
                                   "correspondence or add a section");
        }
    return {surface, vs, us, error};
}
} // namespace cc::doc::features
