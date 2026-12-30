#include "cc/sketch/Sketch.h"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace cc::sketch {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr const char* kAxisXEnd = "_Ox";
constexpr const char* kAxisYEnd = "_Oy";

struct V {
    double x, y;
};
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y}; }
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y}; }
V operator*(V a, double k) { return {a.x * k, a.y * k}; }
double dot(V a, V b) { return a.x * b.x + a.y * b.y; }
double cross(V a, V b) { return a.x * b.y - a.y * b.x; }
double norm(V a) { return std::sqrt(dot(a, a)); }

V pos(const Sketch& s, const std::string& id)
{
    const Point* p = s.point(id);
    if (!p)
        throw std::invalid_argument("no point '" + id + "'");
    return {p->x, p->y};
}

const Curve& curveOf(const Sketch& s, const std::string& id)
{
    const Curve* c = s.curve(id);
    if (!c)
        throw std::invalid_argument("no curve '" + id + "'");
    return *c;
}

double radiusOf(const Sketch& s, const Curve& c)
{
    if (c.type == CurveType::Circle)
        return c.radius;
    return norm(pos(s, c.a) - pos(s, c.center));
}

} // namespace

Sketch::Sketch()
{
    points.push_back({kOrigin, 0, 0, true});
    points.push_back({kAxisXEnd, 1, 0, true});
    points.push_back({kAxisYEnd, 0, 1, true});
    Curve x;
    x.id = kAxisX;
    x.a = kOrigin;
    x.b = kAxisXEnd;
    x.construction = true;
    Curve y = x;
    y.id = kAxisY;
    y.b = kAxisYEnd;
    curves.push_back(x);
    curves.push_back(y);
    reindex();
}

bool Sketch::isBuiltin(const std::string& id) const
{
    // Implicit support geometry participates in equations but has no visible
    // sketch entities of its own. Its edges belong to the supporting body.
    return id.rfind("__support_", 0) == 0 || id == kOrigin || id == kAxisX || id == kAxisY || id == kAxisXEnd || id == kAxisYEnd;
}

void Sketch::reindex()
{
    m_points.clear();
    m_curves.clear();
    for (size_t i = 0; i < points.size(); ++i)
        m_points[points[i].id] = i;
    for (size_t i = 0; i < curves.size(); ++i)
        m_curves[curves[i].id] = i;
}

Point* Sketch::point(const std::string& id)
{
    return const_cast<Point*>(static_cast<const Sketch*>(this)->point(id));
}
const Point* Sketch::point(const std::string& id) const
{
    auto it = m_points.find(id);
    if (it == m_points.end() && !aliases.empty())
        if (auto a = aliases.find(id); a != aliases.end())
            it = m_points.find(a->second);
    return it == m_points.end() ? nullptr : &points[it->second];
}
Curve* Sketch::curve(const std::string& id)
{
    auto it = m_curves.find(id);
    return it == m_curves.end() ? nullptr : &curves[it->second];
}
const Curve* Sketch::curve(const std::string& id) const
{
    auto it = m_curves.find(id);
    return it == m_curves.end() ? nullptr : &curves[it->second];
}

double measure(const Sketch& s, const Dimension& d)
{
    if (d.doubled) {   // across a midline: twice the distance
        Dimension once = d;
        once.doubled = false;
        return 2 * measure(s, once);
    }
    auto oriented = [&](V delta) {
        switch (d.orient) {
        case Orientation::Horizontal: return std::abs(delta.x);
        case Orientation::Vertical: return std::abs(delta.y);
        default: return norm(delta);
        }
    };
    switch (d.type) {
    case DimensionType::PathLength: {
        if (d.refs.empty())
            throw std::invalid_argument("Path length needs at least one curve");
        double total = 0;
        for (const auto& id : d.refs)
            total += curveLength(s, curveOf(s, id));
        return total;
    }
    case DimensionType::Radius:
    case DimensionType::Diameter: {
        const double r = radiusOf(s, curveOf(s, d.refs.at(0)));
        return d.type == DimensionType::Radius ? r : 2 * r;
    }
    case DimensionType::MajorRadius:
    case DimensionType::MinorRadius: {
        const EllipseShape e = ellipseShape(s, curveOf(s, d.refs.at(0)));
        return d.type == DimensionType::MajorRadius ? e.major : e.minor;
    }
    case DimensionType::Rho:
        return curveOf(s, d.refs.at(0)).rho;
    case DimensionType::Angle: {
        const Curve& l1 = curveOf(s, d.refs.at(0));
        const Curve& l2 = curveOf(s, d.refs.at(1));
        const auto d1 = angleDirection(s, l1, angleEnd(s, l1, l2)), d2 = angleDirection(s, l2, angleEnd(s, l2, l1));
        V u1{d1[0], d1[1]}, u2{d2[0], d2[1]};
        if (d.flip == 2 || d.flip == -2)
            u2 = {-u2.x, -u2.y};
        const double a = std::atan2(cross(u1, u2), dot(u1, u2));
        return d.flip < 0 ? -a : (d.flip > 0 ? a : std::abs(a));
    }
    case DimensionType::Distance: {
        if (d.refs.size() == 1) {
            const Curve& l = curveOf(s, d.refs[0]);
            return oriented(pos(s, l.b) - pos(s, l.a));
        }
        if (d.edge != 0 && d.refs.size() == 2) {
            // From a circle's / arc's centre, or (tangent) its edge: a point, a circle, or a line.
            auto isRound = [&](const std::string& id) {
                const Curve* c = s.curve(id);
                return c && (c->type == CurveType::Circle || c->type == CurveType::Arc);
            };
            auto isLn = [&](const std::string& id) {
                const Curve* c = s.curve(id);
                return c && c->type == CurveType::Line;
            };
            auto centre = [&](const std::string& id) {
                if (const Curve* c = s.curve(id))
                    return c->type == CurveType::Line ? (pos(s, c->a) + pos(s, c->b)) * 0.5 : pos(s, c->center);
                return pos(s, id);
            };
            auto rad = [&](const std::string& id) {
                return d.edge == 2 && isRound(id) ? radiusOf(s, *s.curve(id)) : 0.0;
            };
            const std::string& a = d.refs[0];
            const std::string& b = d.refs[1];
            if (isLn(a) || isLn(b)) {
                const std::string& lid = isLn(a) ? a : b;
                const std::string& other = isLn(a) ? b : a;
                const Curve& l = *s.curve(lid);
                const V la = pos(s, l.a), u = pos(s, l.b) - la, p = centre(other);
                const double len = norm(u);
                const double across = len > 0 ? std::abs(cross(u, p - la)) / len : norm(p - la);
                if (d.side == Dimension::OutsideSpan)
                    return across + rad(other);
                const double out = across - rad(other);
                return d.edge == 2 && (d.side < 0 || (d.side == 0 && out < 0)) ? -out : out;
            }
            // Tangent: the gap between the edges, the overlap (the other within reach), or the
            // gap inside (one circle in the other): never negative.
            const double dist = oriented(centre(b) - centre(a));
            const double ra = rad(a), rb = rad(b);
            if (d.edge != 2)
                return dist;
            if (d.side == Dimension::OutsideSpan)
                return std::abs(dist) + ra + rb;
            const int side = d.side != 0 ? d.side
                             : std::abs(dist) >= ra + rb ? 1
                             : d.orient == Orientation::Aligned && isRound(a) && isRound(b) && std::abs(dist) <= std::abs(ra - rb) ? -2
                                                                                                                                    : -1;
            if (side == -2)
                return std::max(ra, rb) - std::abs(dist) - std::min(ra, rb);
            return side < 0 ? ra + rb - std::abs(dist) : std::abs(dist) - ra - rb;
        }
        if (d.midpoint && d.refs.size() == 2) {
            // A line's end is its middle.
            auto at = [&](const std::string& id) {
                const Curve* c = s.curve(id);
                return c ? (pos(s, c->a) + pos(s, c->b)) * 0.5 : pos(s, id);
            };
            return oriented(at(d.refs[1]) - at(d.refs[0]));
        }
        const Curve* c0 = s.curve(d.refs.at(0));
        const Curve* c1 = s.curve(d.refs.at(1));
        if (!c0 && !c1)
            return oriented(pos(s, d.refs[1]) - pos(s, d.refs[0]));
        auto circ = [](const Curve* c) { return c && (c->type == CurveType::Circle || c->type == CurveType::Arc); };
        if (circ(c0) && circ(c1))   // an offset: between the radii
            return std::abs(radiusOf(s, *c1) - radiusOf(s, *c0));
        // A point (or a parallel line's start) and a line: the perpendicular distance.
        const Curve& line = c0 ? *c0 : *c1;
        const V p = c0 && c1 ? pos(s, c1->a) : pos(s, c0 ? d.refs[1] : d.refs[0]);
        const V a = pos(s, line.a), u = pos(s, line.b) - a;
        const double len = norm(u);
        return len > 0 ? std::abs(cross(u, p - a)) / len : norm(p - a);
    }
    }
    return 0;
}

ArcShape arcShape(const Sketch& s, const Curve& arc)
{
    const V c = pos(s, arc.center), a = pos(s, arc.a), b = pos(s, arc.b);
    ArcShape out;
    out.cx = c.x;
    out.cy = c.y;
    out.r = norm(a - c);
    out.start = std::atan2(a.y - c.y, a.x - c.x);
    out.end = std::atan2(b.y - c.y, b.x - c.x);
    while (out.end <= out.start + 1e-12)
        out.end += 2 * kPi;
    return out;
}

// ---- Curves --------------------------------------------------------------------------------

EllipseShape ellipseShape(const Sketch& s, const Curve& e)
{
    const V c = pos(s, e.center), a = pos(s, e.a);
    return {c.x, c.y, norm(a - c), e.radius, std::atan2(a.y - c.y, a.x - c.x)};
}

std::vector<double> clampedKnots(int poles, int degree)
{
    degree = std::max(1, std::min(degree, poles - 1));
    std::vector<double> k;
    for (int i = 0; i <= degree; ++i)
        k.push_back(0.0);
    const int inner = poles - degree - 1;
    for (int i = 1; i <= inner; ++i)
        k.push_back(double(i) / (inner + 1));
    for (int i = 0; i <= degree; ++i)
        k.push_back(1.0);
    return k;
}

namespace {

int findSpan(const std::vector<double>& U, int p, int n, double t)   // n = poles - 1
{
    if (t >= U[size_t(n + 1)])
        return n;
    if (t <= U[size_t(p)])
        return p;
    int lo = p, hi = n + 1;
    while (hi - lo > 1) {
        const int mid = (lo + hi) / 2;
        (t < U[size_t(mid)] ? hi : lo) = mid;
    }
    return lo;
}

// Basis functions N_{span-p..span, p}(t).
std::vector<double> basis(const std::vector<double>& U, int p, int span, double t)
{
    std::vector<double> N(size_t(p + 1), 0.0), left(size_t(p + 1)), right(size_t(p + 1));
    N[0] = 1.0;
    for (int j = 1; j <= p; ++j) {
        left[size_t(j)] = t - U[size_t(span + 1 - j)];
        right[size_t(j)] = U[size_t(span + j)] - t;
        double saved = 0.0;
        for (int r = 0; r < j; ++r) {
            const double den = right[size_t(r + 1)] + left[size_t(j - r)];
            const double tmp = den != 0 ? N[size_t(r)] / den : 0.0;
            N[size_t(r)] = saved + right[size_t(r + 1)] * tmp;
            saved = left[size_t(j - r)] * tmp;
        }
        N[size_t(j)] = saved;
    }
    return N;
}

} // namespace

std::array<double, 2> BSpline2::at(double t) const
{
    const int n = int(poles.size()) - 1;
    if (n < 0)
        return {0, 0};
    t = std::clamp(t, 0.0, 1.0);
    const int span = findSpan(knots, degree, n, t);
    const std::vector<double> N = basis(knots, degree, span, t);
    double x = 0, y = 0, w = 0;
    for (int j = 0; j <= degree; ++j) {
        const size_t i = size_t(span - degree + j);
        const double wi = weights.empty() ? 1.0 : weights[i];
        x += N[size_t(j)] * wi * poles[i][0];
        y += N[size_t(j)] * wi * poles[i][1];
        w += N[size_t(j)] * wi;
    }
    return w != 0 ? std::array<double, 2>{x / w, y / w} : std::array<double, 2>{x, y};
}

BSpline2 interpolate(const std::vector<std::array<double, 2>>& Q, const std::array<double, 2>* d0,
                     const std::array<double, 2>* d1)
{
    BSpline2 out;
    const int n = int(Q.size()) - 1;
    if (n < 1) {
        out.degree = 1;
        out.poles = {Q.empty() ? std::array<double, 2>{0, 0} : Q[0], Q.empty() ? std::array<double, 2>{0, 0} : Q[0]};
        out.knots = {0, 0, 1, 1};
        return out;
    }
    // Chord-length parameters.
    std::vector<double> u(size_t(n + 1), 0.0);
    double total = 0;
    for (int k = 1; k <= n; ++k)
        total += std::hypot(Q[size_t(k)][0] - Q[size_t(k - 1)][0], Q[size_t(k)][1] - Q[size_t(k - 1)][1]);
    for (int k = 1; k <= n; ++k)
        u[size_t(k)] = total > 0 ? u[size_t(k - 1)] + std::hypot(Q[size_t(k)][0] - Q[size_t(k - 1)][0],
                                                                 Q[size_t(k)][1] - Q[size_t(k - 1)][1]) / total
                                 : double(k) / n;
    u[size_t(n)] = 1.0;

    if (d0 || d1) {
        // Cubic with both end derivatives (a missing one estimated from its neighbour).
        auto estimate = [&](int k0, int k1) {
            const double du = std::max(u[size_t(k1)] - u[size_t(k0)], 1e-12);
            return std::array<double, 2>{(Q[size_t(k1)][0] - Q[size_t(k0)][0]) / du, (Q[size_t(k1)][1] - Q[size_t(k0)][1]) / du};
        };
        const std::array<double, 2> D0 = d0 ? *d0 : estimate(0, 1), D1 = d1 ? *d1 : estimate(n - 1, n);
        const int p = 3, m = n + 2;   // poles 0..m
        out.degree = p;
        out.knots = {0, 0, 0, 0};
        for (int k = 1; k < n; ++k)
            out.knots.push_back(u[size_t(k)]);
        out.knots.insert(out.knots.end(), {1, 1, 1, 1});
        Eigen::MatrixXd A = Eigen::MatrixXd::Zero(m + 1, m + 1);
        Eigen::MatrixXd B(m + 1, 2);
        A(0, 0) = 1;
        B.row(0) << Q[0][0], Q[0][1];
        const double s0 = p / out.knots[size_t(p + 1)];
        A(1, 0) = -s0;
        A(1, 1) = s0;
        B.row(1) << D0[0], D0[1];
        for (int k = 1; k < n; ++k) {
            const int span = findSpan(out.knots, p, m, u[size_t(k)]);
            const std::vector<double> N = basis(out.knots, p, span, u[size_t(k)]);
            for (int j = 0; j <= p; ++j)
                A(k + 1, span - p + j) = N[size_t(j)];
            B.row(k + 1) << Q[size_t(k)][0], Q[size_t(k)][1];
        }
        // The end: its derivative (row n + 1), then the point itself (row m = n + 2).
        const double s1 = p / (1.0 - out.knots[size_t(m)]);
        A(n + 1, m - 1) = -s1;
        A(n + 1, m) = s1;
        B.row(n + 1) << D1[0], D1[1];
        A(m, m) = 1;
        B.row(m) << Q[size_t(n)][0], Q[size_t(n)][1];
        const Eigen::MatrixXd P = A.colPivHouseholderQr().solve(B);
        for (int i = 0; i <= m; ++i)
            out.poles.push_back({P(i, 0), P(i, 1)});
        return out;
    }

    const int p = std::min(3, n);
    out.degree = p;
    out.knots.assign(size_t(p + 1), 0.0);
    for (int j = 1; j <= n - p; ++j) {
        double sum = 0;
        for (int i = j; i <= j + p - 1; ++i)
            sum += u[size_t(i)];
        out.knots.push_back(sum / p);
    }
    out.knots.insert(out.knots.end(), size_t(p + 1), 1.0);
    Eigen::MatrixXd A = Eigen::MatrixXd::Zero(n + 1, n + 1);
    Eigen::MatrixXd B(n + 1, 2);
    for (int k = 0; k <= n; ++k) {
        const int span = findSpan(out.knots, p, n, u[size_t(k)]);
        const std::vector<double> N = basis(out.knots, p, span, u[size_t(k)]);
        for (int j = 0; j <= p; ++j)
            A(k, span - p + j) = N[size_t(j)];
        B.row(k) << Q[size_t(k)][0], Q[size_t(k)][1];
    }
    const Eigen::MatrixXd P = A.partialPivLu().solve(B);
    for (int i = 0; i <= n; ++i)
        out.poles.push_back({P(i, 0), P(i, 1)});
    return out;
}

BSpline2 splineShape(const Sketch& s, const Curve& c)
{
    BSpline2 out;
    auto P = [&](const std::string& id) {
        const V v = pos(s, id);
        return std::array<double, 2>{v.x, v.y};
    };
    switch (c.type) {
    case CurveType::Spline: {
        for (const auto& id : c.poles)
            out.poles.push_back(P(id));
        if (c.degree > 0 && c.knots.size() == out.poles.size() + size_t(c.degree) + 1 &&
            (c.weights.empty() || c.weights.size() == out.poles.size())) {
            out.degree = c.degree;   // its own (projected): exact
            out.knots = c.knots;
            out.weights = c.weights;
            return out;
        }
        out.degree = std::max(1, std::min(3, int(out.poles.size()) - 1));
        out.knots = clampedKnots(int(out.poles.size()), out.degree);
        return out;
    }
    case CurveType::FitSpline: {
        std::vector<std::array<double, 2>> pts;
        for (const auto& id : c.poles)
            pts.push_back(P(id));
        // A handle sets the end's direction (and its length, how strongly): derivative = 3 x handle.
        std::array<double, 2> d0{}, d1{};
        if (!c.handle0.empty()) {
            const auto h = P(c.handle0);
            d0 = {3 * (h[0] - pts.front()[0]), 3 * (h[1] - pts.front()[1])};
        }
        if (!c.handle1.empty()) {
            const auto h = P(c.handle1);
            d1 = {3 * (pts.back()[0] - h[0]), 3 * (pts.back()[1] - h[1])};
        }
        if (c.handle0.empty() && c.handle1.empty() && c.poles.size() >= 4 && c.poles.front() == c.poles.back()) {
            // Closed (it ends on its start): one direction there, as through any other point (the
            // chord-length rate, from the point before to the point after).
            double total = 0;
            for (size_t k = 1; k < pts.size(); ++k)
                total += std::hypot(pts[k][0] - pts[k - 1][0], pts[k][1] - pts[k - 1][1]);
            const auto& a = pts[pts.size() - 2];
            const auto& b = pts[1];
            const double span = (std::hypot(b[0] - pts[0][0], b[1] - pts[0][1]) +
                                 std::hypot(pts[0][0] - a[0], pts[0][1] - a[1])) /
                                std::max(total, 1e-12);
            const std::array<double, 2> d{(b[0] - a[0]) / std::max(span, 1e-12), (b[1] - a[1]) / std::max(span, 1e-12)};
            return interpolate(pts, &d, &d);
        }
        return interpolate(pts, c.handle0.empty() ? nullptr : &d0, c.handle1.empty() ? nullptr : &d1);
    }
    case CurveType::Conic: {
        const double rho = std::clamp(c.rho, 1e-6, 1 - 1e-6);
        out.degree = 2;
        out.poles = {P(c.a), P(c.apex), P(c.b)};
        out.weights = {1.0, rho / (1 - rho), 1.0};
        out.knots = {0, 0, 0, 1, 1, 1};
        return out;
    }
    default:
        throw std::invalid_argument("curve " + c.id + " isn't a spline or conic");
    }
}

std::vector<std::array<double, 2>> sampleCurve(const Sketch& s, const Curve& c, int segments)
{
    std::vector<std::array<double, 2>> out;
    switch (c.type) {
    case CurveType::Line: {
        const V a = pos(s, c.a), b = pos(s, c.b);
        return {{a.x, a.y}, {b.x, b.y}};
    }
    case CurveType::Circle:
    case CurveType::Arc: {
        double cx, cy, r, a0 = 0, a1 = 2 * kPi;
        if (c.type == CurveType::Arc) {
            const ArcShape a = arcShape(s, c);
            cx = a.cx;
            cy = a.cy;
            r = a.r;
            a0 = a.start;
            a1 = a.end;
        } else {
            const V ctr = pos(s, c.center);
            cx = ctr.x;
            cy = ctr.y;
            r = c.radius;
        }
        const int n = std::max(4, int(std::ceil(segments * (a1 - a0) / (2 * kPi))));
        for (int i = 0; i <= n; ++i) {
            const double t = a0 + (a1 - a0) * i / n;
            out.push_back({cx + r * std::cos(t), cy + r * std::sin(t)});
        }
        return out;
    }
    case CurveType::Ellipse: {
        const EllipseShape e = ellipseShape(s, c);
        const double ca = std::cos(e.angle), sa = std::sin(e.angle);
        for (int i = 0; i <= segments; ++i) {
            const double t = 2 * kPi * i / segments;
            const double x = e.major * std::cos(t), y = e.minor * std::sin(t);
            out.push_back({e.cx + x * ca - y * sa, e.cy + x * sa + y * ca});
        }
        return out;
    }
    default: {
        const BSpline2 b = splineShape(s, c);
        const int n = std::max(8, segments * std::max(1, int(b.poles.size()) - b.degree));
        for (int i = 0; i <= n; ++i)
            out.push_back(b.at(double(i) / n));
        return out;
    }
    }
}

std::vector<std::string> curveEnds(const Curve& c)
{
    switch (c.type) {
    case CurveType::Circle:
    case CurveType::Ellipse:
        return {};
    default:
        return {c.a, c.b};
    }
}

namespace {
const std::pair<ConstraintType, const char*> kConstraintNames[] = {
    {ConstraintType::Coincident, "coincident"}, {ConstraintType::Horizontal, "horizontal"},
    {ConstraintType::Vertical, "vertical"},     {ConstraintType::Parallel, "parallel"},
    {ConstraintType::Perpendicular, "perpendicular"}, {ConstraintType::Tangent, "tangent"},
    {ConstraintType::Equal, "equal"}, {ConstraintType::EqualLength, "equal_length"}, {ConstraintType::Concentric, "concentric"},
    {ConstraintType::Midpoint, "midpoint"},     {ConstraintType::Collinear, "collinear"},
    {ConstraintType::Symmetric, "symmetric"},   {ConstraintType::Fix, "fix"},
    {ConstraintType::Curvature, "curvature"},   {ConstraintType::Rotated, "rotated"},
    {ConstraintType::Translated, "translated"},
    {ConstraintType::Pierce, "pierce"},
};
const std::pair<DimensionType, const char*> kDimensionNames[] = {
    {DimensionType::PathLength, "path_length"},
    {DimensionType::Distance, "distance"}, {DimensionType::Radius, "radius"},
    {DimensionType::Diameter, "diameter"}, {DimensionType::Angle, "angle"},
    {DimensionType::MajorRadius, "major_radius"}, {DimensionType::MinorRadius, "minor_radius"},
    {DimensionType::Rho, "rho"},
};
} // namespace

int angleEnd(const Sketch& s, const Curve& c, const Curve& other)
{
    if (c.type == CurveType::Line || c.a.empty() || c.b.empty())
        return 0;
    std::vector<V> theirs;
    for (const std::string& id : curveEnds(other))
        theirs.push_back(pos(s, id));
    if (theirs.empty())
        return 0;
    auto nearest = [&](const std::string& id) {
        const V p = pos(s, id);
        double best = 1e300;
        for (const V& q : theirs)
            best = std::min(best, norm(p - q));
        return best;
    };
    return nearest(c.b) < nearest(c.a) - 1e-12 ? 1 : 0;
}

std::array<double, 2> angleDirection(const Sketch& s, const Curve& c, int end)
{
    auto out = [](V v) { return std::array<double, 2>{v.x, v.y}; };
    switch (c.type) {
    case CurveType::Line:
        return out(pos(s, c.b) - pos(s, c.a));
    case CurveType::Spline: {
        if (c.poles.size() < 2)
            throw std::invalid_argument("spline " + c.id + " has too few points");
        const size_t n = c.poles.size();
        return end == 0 ? out(pos(s, c.poles[1]) - pos(s, c.poles[0])) : out(pos(s, c.poles[n - 2]) - pos(s, c.poles[n - 1]));
    }
    case CurveType::Conic:
        return out(pos(s, c.apex) - pos(s, end == 0 ? c.a : c.b));
    case CurveType::FitSpline: {
        const std::string& h = end == 0 ? c.handle0 : c.handle1;
        if (!h.empty())
            return out(pos(s, h) - pos(s, end == 0 ? c.a : c.b));
        const BSpline2 b = splineShape(s, c);   // no handle: the curve's own end tangent
        const auto p = b.at(end == 0 ? 0.0 : 1.0), q = b.at(end == 0 ? 1e-4 : 1 - 1e-4);
        return {q[0] - p[0], q[1] - p[1]};
    }
    default:
        throw std::invalid_argument("an angle needs lines, splines or conics");
    }
}

std::optional<ConstraintType> constraintTypeFromName(const std::string& name)
{
    for (const auto& [t, n] : kConstraintNames)
        if (name == n)
            return t;
    return std::nullopt;
}
std::vector<std::string> relationKey(ConstraintType type, std::vector<std::string> refs, int half)
{
    if (refs.empty() || type == ConstraintType::Pierce || type == ConstraintType::Translated ||
        type == ConstraintType::Rotated)
        return {};
    // Symmetry's axis stays last. The two objects can be picked in either order.
    if (type == ConstraintType::Symmetric) {
        if (refs.size() != 3)
            return {};
        if (refs[1] < refs[0])
            std::swap(refs[0], refs[1]);
        refs.push_back(std::to_string(half));
    } else {
        std::sort(refs.begin(), refs.end());
    }
    refs.push_back(constraintTypeName(type));
    return refs;
}

const char* constraintTypeName(ConstraintType t)
{
    for (const auto& [tt, n] : kConstraintNames)
        if (tt == t)
            return n;
    return "?";
}
std::optional<DimensionType> dimensionTypeFromName(const std::string& name)
{
    for (const auto& [t, n] : kDimensionNames)
        if (name == n)
            return t;
    return std::nullopt;
}
const char* dimensionTypeName(DimensionType t)
{
    for (const auto& [tt, n] : kDimensionNames)
        if (tt == t)
            return n;
    return "?";
}

} // namespace cc::sketch
