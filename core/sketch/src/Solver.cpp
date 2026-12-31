#include "cc/sketch/Solver.h"

#include <Eigen/Dense>
#include <Eigen/Sparse>
#include <Eigen/SparseQR>
#include <Eigen/OrderingMethods>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace cc::sketch {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int N = 64;                  // most local variables one equation can use
// The derivative slots in use by the equation being evaluated: Jet arithmetic only touches
// these, so small equations stay cheap while a spline's can be large.
thread_local int g_n = N;
constexpr double kFailTol = 1e-6;      // a residual this large means "doesn't hold"

// ---- Forward-mode derivatives over an equation's local variables ------------------------

struct J {
    double v = 0;
    std::array<double, N> d;
    J()
    {
        for (int i = 0; i < g_n; ++i)
            d[size_t(i)] = 0.0;
    }
    J(double value) : v(value)
    {
        for (int i = 0; i < g_n; ++i)
            d[size_t(i)] = 0.0;
    }
};

J operator+(const J& a, const J& b)
{
    J r(a.v + b.v);
    for (int i = 0; i < g_n; ++i)
        r.d[i] = a.d[i] + b.d[i];
    return r;
}
J operator-(const J& a, const J& b)
{
    J r(a.v - b.v);
    for (int i = 0; i < g_n; ++i)
        r.d[i] = a.d[i] - b.d[i];
    return r;
}
J operator-(const J& a)
{
    J r(-a.v);
    for (int i = 0; i < g_n; ++i)
        r.d[i] = -a.d[i];
    return r;
}
J operator*(const J& a, const J& b)
{
    J r(a.v * b.v);
    for (int i = 0; i < g_n; ++i)
        r.d[i] = a.d[i] * b.v + a.v * b.d[i];
    return r;
}
J operator/(const J& a, const J& b)
{
    const double inv = 1.0 / b.v;
    J r(a.v * inv);
    for (int i = 0; i < g_n; ++i)
        r.d[i] = (a.d[i] - r.v * b.d[i]) * inv;
    return r;
}
J sqrt(const J& a)
{
    J r(std::sqrt(std::max(a.v, 0.0)));
    const double k = r.v > 1e-150 ? 0.5 / r.v : 0.0;
    for (int i = 0; i < g_n; ++i)
        r.d[i] = a.d[i] * k;
    return r;
}
J atan2(const J& y, const J& x)
{
    J r(std::atan2(y.v, x.v));
    const double den = x.v * x.v + y.v * y.v;
    const double k = den > 1e-300 ? 1.0 / den : 0.0;
    for (int i = 0; i < g_n; ++i)
        r.d[i] = (x.v * y.d[i] - y.v * x.d[i]) * k;
    return r;
}
J abs(const J& a) { return a.v < 0 ? -a : a; }

struct V2 {
    J x, y;
};
V2 operator-(const V2& a, const V2& b) { return {a.x - b.x, a.y - b.y}; }
V2 operator+(const V2& a, const V2& b) { return {a.x + b.x, a.y + b.y}; }
V2 operator*(const V2& a, double k) { return {a.x * J(k), a.y * J(k)}; }
J dot(const V2& a, const V2& b) { return a.x * b.x + a.y * b.y; }
J cross(const V2& a, const V2& b) { return a.x * b.y - a.y * b.x; }
J norm(const V2& a) { return sqrt(dot(a, a)); }
V2 unit(const V2& a)
{
    J n = norm(a);
    if (n.v < 1e-150)
        n = J(1e-150);
    return {a.x / n, a.y / n};
}

using Locals = std::vector<J>;
V2 P(const Locals& L, int slot) { return {L[size_t(slot)], L[size_t(slot) + 1]}; }

// ---- Plain-number geometry (branch choices) ---------------------------------------------

struct D2 {
    double x, y;
};
D2 operator-(D2 a, D2 b) { return {a.x - b.x, a.y - b.y}; }
double dotd(D2 a, D2 b) { return a.x * b.x + a.y * b.y; }
double crossd(D2 a, D2 b) { return a.x * b.y - a.y * b.x; }
double normd(D2 a) { return std::sqrt(dotd(a, a)); }
double sgn(double v) { return v < 0 ? -1.0 : 1.0; }

// ---- The system --------------------------------------------------------------------------

struct Equation {
    std::vector<int> vars;          // local slot -> global variable, or -1 (a constant)
    std::vector<double> consts;     // constant value, or base coordinate for a shared translation
    double value(size_t i, const std::vector<double>& x) const
    {
        return vars[i] < 0 ? consts[i] : consts[i] + x[size_t(vars[i])];
    }
    std::function<J(const Locals&)> f;
    int owner = -1;                 // index into System::owners; -1: built in (arc radius)
};

class System {
public:
    System(Sketch& s, const SolveOptions& o) : s(s), opt(o) {}

    Sketch& s;
    const SolveOptions& opt;
    SolveResult result;

    // Points joined by coincident / concentric constraints share one group.
    std::vector<int> parent;
    std::vector<int> groupVar;              // per group root: index of x (y = x + 1), -1 if fixed
    int translationVar = -1;   // shared dx, dy for a rigid selection
    std::vector<D2> groupPos;
    std::vector<bool> groupFixed;
    std::unordered_map<std::string, int> radiusVar;   // circle id -> variable (absent: fixed)
    std::vector<double> x;
    std::vector<Equation> eqs;
    std::vector<std::string> owners;
    std::vector<int> ownerRank;             // order of owners for redundancy (checkLast last)
    std::set<int> redundant, failed;
    // Per owner: its equations, and how many of them add to the rank (none: it's redundant).
    std::map<int, int> ownerRows, ownerAdds;
    std::map<int, std::set<int>> implied;   // a redundant owner -> the owners it follows from
    std::set<int> freeVars;
    std::vector<int> auxVars;               // curve parameters of point-on-spline constraints

    int root(int i)
    {
        while (parent[size_t(i)] != i) {
            parent[size_t(i)] = parent[size_t(parent[size_t(i)])];
            i = parent[size_t(i)];
        }
        return i;
    }
    int pointIndex(const std::string& id) const
    {
        const Point* p = s.point(id);
        if (!p)
            throw std::invalid_argument("no point '" + id + "'");
        return int(p - s.points.data());
    }
    int group(const std::string& id) { return root(pointIndex(id)); }
    const Curve& curve(const std::string& id) const
    {
        const Curve* c = s.curve(id);
        if (!c)
            throw std::invalid_argument("no curve '" + id + "'");
        return *c;
    }
    bool isPoint(const std::string& id) const { return s.point(id) != nullptr; }
    D2 posd(const std::string& id) { return groupPos[size_t(group(id))]; }
    double radiusd(const Curve& c)
    {
        if (c.type == CurveType::Circle) {
            auto it = radiusVar.find(c.id);
            return it == radiusVar.end() ? c.radius : x[size_t(it->second)];
        }
        return normd(posd(c.a) - posd(c.center));
    }

    void build();
    void run();
    void finish();

private:
    bool tangentAtSharedEnd(const Curve& c0, const Curve& c1, int owner, bool curvature);
    void lineEllipseTangent(Constraint& k, int owner);
    void pointOnSpline(const std::string& p, const Curve& c, int owner);
    void addConstraint(Constraint& k, int owner);
    void addDimension(Dimension& d, int owner);
};

// Collects one equation's local slots.
class EqB {
public:
    EqB(System& sys, int owner) : sys(sys) { e.owner = owner; }

    int pt(const std::string& id)
    {
        const int g = sys.group(id);
        const int slot = int(e.vars.size());
        const int v = sys.groupVar[size_t(g)];
        const D2 p = sys.groupPos[size_t(g)];
        e.vars.push_back(v);
        e.vars.push_back(v >= 0 ? v + 1 : -1);
        const bool relative = v < 0 || v == sys.translationVar;
        e.consts.push_back(relative ? p.x : 0.);
        e.consts.push_back(relative ? p.y : 0.);
        return slot;
    }
    struct Circ {
        int c = -1, r = -1, a = -1;
    };
    Circ circ(const Curve& c)
    {
        Circ out;
        out.c = pt(c.center);
        if (c.type == CurveType::Arc) {
            out.a = pt(c.a);
        } else {
            out.r = int(e.vars.size());
            auto it = sys.radiusVar.find(c.id);
            e.vars.push_back(it == sys.radiusVar.end() ? -1 : it->second);
            e.consts.push_back(it == sys.radiusVar.end() ? c.radius : 0.);
        }
        return out;
    }
    struct Line {
        int a = -1, b = -1;
    };
    Line line(const Curve& c) { return {pt(c.a), pt(c.b)}; }
    // A solver variable directly (curve parameters of point-on-curve constraints).
    int raw(int globalVar)
    {
        const int slot = int(e.vars.size());
        e.vars.push_back(globalVar);
        e.consts.push_back(0.);
        return slot;
    }
    // A circle's radius / an ellipse's minor radius.
    int scalar(const Curve& c)
    {
        const int slot = int(e.vars.size());
        auto it = sys.radiusVar.find(c.id);
        e.vars.push_back(it == sys.radiusVar.end() ? -1 : it->second);
        e.consts.push_back(it == sys.radiusVar.end() ? c.radius : 0.);
        return slot;
    }
    std::vector<int> pts(const std::vector<std::string>& ids)
    {
        std::vector<int> out;
        for (const auto& id : ids)
            out.push_back(pt(id));
        return out;
    }

    // A shared endpoint has two parallel solutions. Once the curves are
    // tangent, preserve which way each leaves the joint. A cross product
    // alone also vanishes when one of the two curves doubles back.
    void tangent(std::function<V2(const Locals&)> a, std::function<V2(const Locals&)> b)
    {
        g_n = 0;
        Locals initial;
        for (size_t i = 0; i < e.vars.size(); ++i)
            initial.emplace_back(e.value(i, sys.x));
        const double alignment = dot(unit(a(initial)), unit(b(initial))).v;
        add([=](const Locals& L) {
            const auto u = a(L), v = b(L);
            if (std::abs(alignment) < 1.0 - 1e-6)   // new, not yet tangent
                return cross(unit(u), unit(v));
            return atan2(cross(u, v), dot(u, v) * J(sgn(alignment)));
        });
    }

    void add(std::function<J(const Locals&)> f)
    {
        if (e.vars.size() > size_t(N))
            throw std::invalid_argument("an equation with too many variables");
        e.f = std::move(f);
        sys.eqs.push_back(e);
    }

private:
    System& sys;
    Equation e;
};

J R(const Locals& L, const EqB::Circ& c) { return c.r >= 0 ? L[size_t(c.r)] : norm(P(L, c.a) - P(L, c.c)); }

bool isCirc(const Curve& c) { return c.type == CurveType::Circle || c.type == CurveType::Arc; }
bool hasEnds(const Curve& c) { return c.type != CurveType::Circle && c.type != CurveType::Ellipse; }
bool isSplineLike(const Curve& c)
{
    return c.type == CurveType::Spline || c.type == CurveType::FitSpline || c.type == CurveType::Conic;
}

std::function<J(const Locals&)> lengthEquation(System& sys, EqB& b, const Curve& curve)
{
    if (curve.infinite || sys.s.isBuiltin(curve.id))
        throw std::invalid_argument("Curve length requires finite curves");
    if (curve.type == CurveType::Line) {
        auto line = b.line(curve);
        return [=](const Locals& l) { return norm(P(l, line.b) - P(l, line.a)); };
    }
    if (curve.type == CurveType::Circle) {
        auto circle = b.circ(curve);
        return [=](const Locals& l) { return abs(R(l, circle)) * J(2 * kPi); };
    }
    if (curve.type == CurveType::Arc) {
        const int center = b.pt(curve.center), start = b.pt(curve.a), end = b.pt(curve.b);
        return [=](const Locals& l) {
            auto a = P(l, start) - P(l, center), z = P(l, end) - P(l, center);
            J sweep = atan2(cross(a, z), dot(a, z));
            if (sweep.v <= 0)
                sweep = sweep + J(2 * kPi);
            return norm(a) * sweep;
        };
    }
    // Fits change their chord parameters when their points move. Differentiate
    // the same adaptive length evaluator used by readouts, including that refit.
    // Lines/circles/arcs above keep analytic derivatives on the common hot path.
    Sketch base;
    base.points.clear();
    base.curves.clear();
    std::set<std::string> ids(curve.poles.begin(), curve.poles.end());
    for (const auto& id : {curve.a, curve.b, curve.center, curve.apex, curve.handle0, curve.handle1})
        if (!id.empty())
            ids.insert(id);
    std::vector<int> slots;
    for (const auto& id : ids) {
        slots.push_back(b.pt(id));
        base.points.push_back(*sys.s.point(id));
    }
    base.reindex();
    const int radius = curve.type == CurveType::Ellipse ? b.scalar(curve) : -1;
    return [base, slots, radius, curve](const Locals& l) {
        Sketch current = base;
        Curve c = curve;
        for (size_t i = 0; i < slots.size(); ++i) {
            current.points[i].x = l[slots[i]].v;
            current.points[i].y = l[slots[i] + 1].v;
        }
        if (radius >= 0)
            c.radius = l[radius].v;
        J result(curveLength(current, c));
        auto derivative = [&](double& value, int slot) {
            const double old = value, h = std::clamp(std::abs(old) * 2e-6, 1e-6, 1e-4);
            value = old + h;
            const double high = curveLength(current, c);
            value = old - h;
            const double low = curveLength(current, c);
            value = old;
            result = result + (l[slot] - J(l[slot].v)) * J((high - low) / (2 * h));
        };
        for (size_t i = 0; i < slots.size(); ++i) {
            derivative(current.points[i].x, slots[i]);
            derivative(current.points[i].y, slots[i] + 1);
        }
        if (radius >= 0)
            derivative(c.radius, radius);
        return result;
    };
}

// ---- Splines and conics over derivatives --------------------------------------------------

int spanOf(const std::vector<double>& U, int p, int n, double t)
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

// A clamped (rational) B-spline's point at t, the poles given as slots.
V2 splinePoint(const Locals& L, const std::vector<int>& poles, const std::vector<double>& U, int p,
               const std::vector<double>& w, const J& t)
{
    const int n = int(poles.size()) - 1;
    const int span = spanOf(U, p, n, std::clamp(t.v, 0.0, 1.0));
    std::vector<J> N(size_t(p + 1)), left(size_t(p + 1)), right(size_t(p + 1));
    N[0] = J(1.0);
    for (int j = 1; j <= p; ++j) {
        left[size_t(j)] = t - J(U[size_t(span + 1 - j)]);
        right[size_t(j)] = J(U[size_t(span + j)]) - t;
        J saved(0.0);
        for (int r = 0; r < j; ++r) {
            const J den = right[size_t(r + 1)] + left[size_t(j - r)];
            const J tmp = std::abs(den.v) > 1e-300 ? N[size_t(r)] / den : J(0.0);
            N[size_t(r)] = saved + right[size_t(r + 1)] * tmp;
            saved = left[size_t(j - r)] * tmp;
        }
        N[size_t(j)] = saved;
    }
    J x(0.0), y(0.0), ws(0.0);
    for (int j = 0; j <= p; ++j) {
        const size_t i = size_t(span - p + j);
        const double wi = w.empty() ? 1.0 : w[i];
        const V2 q = P(L, poles[i]);
        x = x + N[size_t(j)] * J(wi) * q.x;
        y = y + N[size_t(j)] * J(wi) * q.y;
        ws = ws + N[size_t(j)] * J(wi);
    }
    return {x / ws, y / ws};
}

// Signed curvature at the start of a clamped B-spline / conic whose poles run away from it.
J startCurvature(const Locals& L, const std::vector<int>& poles, const std::vector<double>& U, int p, double w1)
{
    if (p < 2 || poles.size() < 3)
        return J(0.0);
    const V2 d1 = P(L, poles[1]) - P(L, poles[0]), d2 = P(L, poles[2]) - P(L, poles[1]);
    if (w1 > 0) {   // a conic (rational quadratic): (1 / (2 w^2)) cross(d1, d2) / |d1|^3
        const J l = norm(d1);
        return cross(d1, d2) / (l * l * l) * J(0.5 / (w1 * w1));
    }
    // C'(0) = a (P1 - P0), C''(0) = b ((P2 - P1) / c - (P1 - P0) / e)
    const double e = U[size_t(p + 1)] - U[1], c = U[size_t(p + 2)] - U[2], f = U[size_t(p + 1)] - U[2];
    const double a = p / e, b = p * (p - 1) / f;
    const V2 c1 = d1 * a;
    const V2 c2 = (d2 * (1.0 / c) - d1 * (1.0 / e)) * b;
    const J l = norm(c1);
    return cross(c1, c2) / (l * l * l);
}

void System::build()
{
    // Owners: constraints, then driving dimensions; checkLast ones go last for redundancy.
    std::set<std::string> last(opt.checkLast.begin(), opt.checkLast.end());
    for (auto& k : s.constraints)
        owners.push_back(k.id);
    for (auto& d : s.dimensions)
        owners.push_back(d.id);
    ownerRank.resize(owners.size());
    {
        std::vector<int> order(owners.size());
        std::iota(order.begin(), order.end(), 0);
        // In the order they were added (their ids count up, constraints and dimensions alike:
        // "k12" came after "k9"), so of two that say the same the later is the redundant one.
        auto added = [&](int i) -> long long {
            const std::string& id = owners[size_t(i)];
            const size_t k = id.find_last_not_of("0123456789");
            if (k == std::string::npos || k + 1 >= id.size() || id.size() - k > 15)
                return -1;
            return std::stoll(id.substr(k + 1));
        };
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return added(a) < added(b); });
        std::stable_partition(order.begin(), order.end(), [&](int i) { return !last.count(owners[size_t(i)]); });
        for (size_t r = 0; r < order.size(); ++r)
            ownerRank[size_t(order[r])] = int(r);
    }
    std::vector<int> processing(owners.size());
    std::iota(processing.begin(), processing.end(), 0);
    std::sort(processing.begin(), processing.end(), [&](int a, int b) { return ownerRank[size_t(a)] < ownerRank[size_t(b)]; });

    // Groups: union-find over points.
    parent.resize(s.points.size());
    std::iota(parent.begin(), parent.end(), 0);
    std::vector<bool> fixedPt(s.points.size());
    for (size_t i = 0; i < s.points.size(); ++i)
        fixedPt[i] = s.points[i].fixed;
    std::set<std::string> fixedRadius(opt.fixedRadii.begin(), opt.fixedRadii.end());
    for (const Curve& c : s.curves)
        if (c.fixedRadius)
            fixedRadius.insert(c.id);

    auto fail = [&](int owner, const std::string& why) {
        failed.insert(owner);
        if (result.error.empty())
            result.error = owners[size_t(owner)] + ": " + why;
    };
    auto merge = [&](int owner, const std::string& a, const std::string& b) {
        const int ra = group(a), rb = group(b);
        if (ra == rb) {
            redundant.insert(owner);
            return;
        }
        parent[size_t(rb)] = ra;
    };
    for (int o : processing) {
        if (size_t(o) >= s.constraints.size())
            continue;
        const Constraint& k = s.constraints[size_t(o)];
        try {
            if (k.type == ConstraintType::Coincident && k.refs.size() == 2 && isPoint(k.refs[0]) && isPoint(k.refs[1])) {
                merge(o, k.refs[0], k.refs[1]);
            } else if (k.type == ConstraintType::Concentric && k.refs.size() == 2) {
                auto centre = [&](const std::string& id) {
                    if (isPoint(id))
                        return id;
                    const Curve& c = curve(id);
                    if (!isCirc(c) && c.type != CurveType::Ellipse)
                        throw std::invalid_argument("concentric needs circles, arcs or ellipses");
                    return c.center;
                };
                merge(o, centre(k.refs[0]), centre(k.refs[1]));
            }
        } catch (const std::invalid_argument& e) {
            fail(o, e.what());
        }
    }
    // Fixed groups: a group with a fixed point is a constant at that point.
    const size_t np = s.points.size();
    std::vector<int> fixedBy(np, -1);   // root -> first fixed member
    for (size_t i = 0; i < np; ++i)
        if (fixedPt[i]) {
            const int r = root(int(i));
            if (fixedBy[size_t(r)] < 0)
                fixedBy[size_t(r)] = int(i);
        }
    for (int o : processing) {
        if (size_t(o) >= s.constraints.size())
            continue;
        const Constraint& k = s.constraints[size_t(o)];
        if (k.type != ConstraintType::Fix)
            continue;
        try {
            bool added = false;
            for (const std::string& ref : k.refs) {
                std::vector<std::string> pts;
                if (isPoint(ref)) {
                    pts.push_back(ref);
                } else {
                    const Curve& c = curve(ref);
                    for (const std::string* p : {&c.a, &c.b, &c.center, &c.handle0, &c.handle1, &c.apex})
                        if (!p->empty())
                            pts.push_back(*p);
                    pts.insert(pts.end(), c.poles.begin(), c.poles.end());
                    if ((c.type == CurveType::Circle || c.type == CurveType::Ellipse) && fixedRadius.insert(c.id).second)
                        added = true;
                }
                for (const std::string& p : pts) {
                    const int r = group(p);
                    if (fixedBy[size_t(r)] < 0) {
                        fixedBy[size_t(r)] = pointIndex(p);
                        added = true;
                    }
                }
            }
            if (!added)
                redundant.insert(o);
        } catch (const std::invalid_argument& e) {
            fail(o, e.what());
        }
    }

    // Keep distinct points distinct, but give the whole selection only two
    // variables. Coincident partners inherit the same motion through their
    // group root. A fixed member rules out translation of the entire set.
    std::vector<bool> translating;
    bool pinned = false;
    if (opt.translateTogether && !opt.drag.empty()) {
        translating.resize(np);
        for (const auto& target : opt.drag)
            if (isPoint(target.point)) {
                const int g = group(target.point);
                translating[size_t(g)] = true;
                pinned = pinned || fixedBy[size_t(g)] >= 0;
            }
    }

    // Group positions and variables. A free group starts at its members' mean.
    groupVar.assign(np, -1);
    groupPos.assign(np, {0, 0});
    groupFixed.assign(np, false);
    std::vector<int> count(np, 0);
    for (size_t i = 0; i < np; ++i) {
        const int r = root(int(i));
        groupPos[size_t(r)].x += s.points[i].x;
        groupPos[size_t(r)].y += s.points[i].y;
        ++count[size_t(r)];
    }
    for (size_t r = 0; r < np; ++r) {
        if (root(int(r)) != int(r))
            continue;
        if (fixedBy[r] >= 0) {
            const Point& f = s.points[size_t(fixedBy[r])];
            groupPos[r] = {f.x, f.y};
            groupFixed[r] = true;
        } else {
            groupPos[r].x /= count[r];
            groupPos[r].y /= count[r];
            if (!translating.empty() && translating[r]) {
                if (pinned) {
                    groupFixed[r] = true;
                    continue;
                }
                if (translationVar < 0) {
                    translationVar = int(x.size());
                    x.insert(x.end(), {0., 0.});
                }
                groupVar[r] = translationVar;
            } else {
                groupVar[r] = int(x.size());
                x.push_back(groupPos[r].x);
                x.push_back(groupPos[r].y);
            }
        }
    }
    // Two fixed points joined by a coincident constraint must already agree.
    for (int o : processing) {
        if (size_t(o) >= s.constraints.size())
            continue;
        const Constraint& k = s.constraints[size_t(o)];
        if (k.type != ConstraintType::Coincident || k.refs.size() != 2 || !isPoint(k.refs[0]) || !isPoint(k.refs[1]))
            continue;
        const Point* a = s.point(k.refs[0]);
        const Point* b = s.point(k.refs[1]);
        if (a->fixed && b->fixed && std::hypot(a->x - b->x, a->y - b->y) > kFailTol)
            fail(o, "joins two fixed points");
    }
    for (const Curve& c : s.curves)
        if ((c.type == CurveType::Circle || c.type == CurveType::Ellipse) && !fixedRadius.count(c.id)) {
            radiusVar[c.id] = int(x.size());
            x.push_back(c.radius);
        }

    // Built-in equations: an arc's end is as far from its centre as its start.
    for (const Curve& c : s.curves) {
        if (c.type != CurveType::Arc)
            continue;
        EqB b(*this, -1);
        const int cc = b.pt(c.center), a = b.pt(c.a), e = b.pt(c.b);
        b.add([=](const Locals& L) { return norm(P(L, e) - P(L, cc)) - norm(P(L, a) - P(L, cc)); });
    }
    for (int o : processing) {
        try {
            if (size_t(o) < s.constraints.size())
                addConstraint(s.constraints[size_t(o)], o);
            else
                addDimension(s.dimensions[size_t(o) - s.constraints.size()], o);
        } catch (const std::invalid_argument& e) {
            fail(o, e.what());
        }
    }
}

// The direction a curve leaves its end `end` in (towards its inside), as slots in `b`.
struct EndInfo {
    std::function<V2(const Locals&)> tangent;     // pointing into the curve from the end
    std::function<J(const Locals&)> curvature;    // signed, travelling into the curve
};

EndInfo endInfo(System& sys, EqB& b, const Curve& c, bool atStart)
{
    EndInfo e;
    switch (c.type) {
    case CurveType::Line: {
        const auto l = b.line(c);
        e.tangent = [=](const Locals& L) { return atStart ? P(L, l.b) - P(L, l.a) : P(L, l.a) - P(L, l.b); };
        e.curvature = [](const Locals&) { return J(0.0); };
        return e;
    }
    case CurveType::Arc: {
        const int ce = b.pt(c.center), s = b.pt(c.a), en = b.pt(c.b);
        // Counter-clockwise from a: into the arc at a is left of the radius; at b, right of it.
        e.tangent = [=](const Locals& L) {
            const V2 rad = P(L, atStart ? s : en) - P(L, ce);
            return atStart ? V2{-rad.y, rad.x} : V2{rad.y, -rad.x};
        };
        e.curvature = [=](const Locals& L) {
            const J rr = norm(P(L, s) - P(L, ce));
            return atStart ? J(1.0) / rr : J(-1.0) / rr;
        };
        return e;
    }
    case CurveType::Spline:
    case CurveType::Conic: {
        std::vector<std::string> ids = c.type == CurveType::Conic ? std::vector<std::string>{c.a, c.apex, c.b} : c.poles;
        if (!atStart)
            std::reverse(ids.begin(), ids.end());
        const std::vector<int> poles = b.pts(ids);
        const bool own = c.type == CurveType::Spline && c.degree > 0 && c.knots.size() == poles.size() + size_t(c.degree) + 1;
        const int p = c.type == CurveType::Conic ? 2 : own ? c.degree : std::max(1, std::min(3, int(poles.size()) - 1));
        std::vector<double> U = own ? c.knots : clampedKnots(int(poles.size()), p);
        if (!atStart) {   // reversed knots (1 - u, reversed)
            std::reverse(U.begin(), U.end());
            for (double& u : U)
                u = 1.0 - u;
        }
        const double rho = std::clamp(c.rho, 1e-6, 1 - 1e-6);
        double w1 = c.type == CurveType::Conic ? rho / (1 - rho) : 0.0;
        if (own && p == 2 && c.weights.size() == poles.size() && poles.size() >= 3) {
            // A rational quadratic end (a projected one): as a conic's, its middle weight against the ends'.
            const size_t i0 = atStart ? 0 : c.weights.size() - 1, i1 = atStart ? 1 : c.weights.size() - 2,
                         i2 = atStart ? 2 : c.weights.size() - 3;
            if (c.weights[i0] > 0 && c.weights[i2] > 0)
                w1 = c.weights[i1] / std::sqrt(c.weights[i0] * c.weights[i2]);
        }
        e.tangent = [=](const Locals& L) { return P(L, poles[1]) - P(L, poles[0]); };
        e.curvature = [=](const Locals& L) { return startCurvature(L, poles, U, p, w1); };
        return e;
    }
    case CurveType::FitSpline: {
        const std::string& h = atStart ? c.handle0 : c.handle1;
        if (h.empty())
            throw std::invalid_argument("tangency at a fit-point spline's end needs its tangent handle there");
        const int hp = b.pt(h), ep = b.pt(atStart ? c.a : c.b);
        e.tangent = [=](const Locals& L) { return atStart ? P(L, hp) - P(L, ep) : P(L, hp) - P(L, ep); };
        e.curvature = nullptr;   // not available
        return e;
    }
    default:
        throw std::invalid_argument("curve " + c.id + " has no ends");
    }
    (void)sys;
}

bool System::tangentAtSharedEnd(const Curve& c0, const Curve& c1, int owner, bool curvature)
{
    if (!hasEnds(c0) || !hasEnds(c1))
        return false;
    for (int i0 = 0; i0 < 2; ++i0)
        for (int i1 = 0; i1 < 2; ++i1) {
            const std::string& p0 = i0 == 0 ? c0.a : c0.b;
            const std::string& p1 = i1 == 0 ? c1.a : c1.b;
            if (group(p0) != group(p1))
                continue;
            // Curvature includes tangency; with a tangent constraint already there, only add
            // the curvature row (else the two tangency rows would be redundant).
            bool tangentToo = false;
            if (curvature)
                for (const Constraint& k : s.constraints)
                    tangentToo = tangentToo || (k.type == ConstraintType::Tangent && k.refs.size() == 2 &&
                                                ((k.refs[0] == c0.id && k.refs[1] == c1.id) ||
                                                 (k.refs[0] == c1.id && k.refs[1] == c0.id)));
            if (!tangentToo) {
                EqB b(*this, owner);
                const EndInfo e0 = endInfo(*this, b, c0, i0 == 0), e1 = endInfo(*this, b, c1, i1 == 0);
                b.tangent(e0.tangent, e1.tangent);
            }
            if (curvature) {
                EqB b(*this, owner);
                const EndInfo e0 = endInfo(*this, b, c0, i0 == 0), e1 = endInfo(*this, b, c1, i1 == 0);
                if (!e0.curvature || !e1.curvature)
                    throw std::invalid_argument("curvature at a fit-point spline's end isn't available yet");
                // Travelling along c0 into the joint and on into c1, the curvature is continuous:
                // into c1 it is e1's; out of c0 (reversed) it is minus e0's.
                b.add([=](const Locals& L) { return e0.curvature(L) + e1.curvature(L); });
            }
            return true;
        }
    return false;
}

void System::lineEllipseTangent(Constraint& k, int owner)
{
    const Curve* e = &curve(k.refs[0]);
    const Curve* l = &curve(k.refs[1]);
    if (e->type != CurveType::Ellipse)
        std::swap(e, l);
    if (l->type != CurveType::Line)
        throw std::invalid_argument("an ellipse is tangent to a line (other tangencies aren't available yet)");
    EqB b(*this, owner);
    const int ce = b.pt(e->center), ma = b.pt(e->a), mn = b.scalar(*e);
    const auto ln = b.line(*l);
    // In the ellipse's frame the line is ax + by + c = 0 (unit normal); tangent when
    // a^2 R^2 + b^2 r^2 = c^2.
    auto parts = [=](const Locals& L, J& root, J& c) {
        const V2 A = P(L, ma) - P(L, ce);
        const J Rm = norm(A);
        const V2 u = unit(A);
        const V2 w = unit(P(L, ln.b) - P(L, ln.a));
        const V2 nrm{-w.y, w.x};
        const J a = dot(nrm, u), bb = cross(u, nrm);
        c = J(0.0) - dot(nrm, P(L, ln.a) - P(L, ce));
        root = sqrt(a * a * Rm * Rm + bb * bb * L[size_t(mn)] * L[size_t(mn)]);
    };
    if (k.flip == 0) {
        const D2 c0 = posd(e->center), la = posd(l->a), lb = posd(l->b);
        const D2 w{lb.x - la.x, lb.y - la.y};
        k.flip = int(sgn(-(-w.y * (la.x - c0.x) + w.x * (la.y - c0.y))));
    }
    const double f = k.flip;
    b.add([=](const Locals& L) {
        J root, c;
        parts(L, root, c);
        return root - c * J(f);
    });
}

void System::pointOnSpline(const std::string& p, const Curve& c, int owner)
{
    // A hidden variable: where along the curve the point is (starting at the nearest sample).
    const Point* pp = s.point(p);
    if (!pp)
        throw std::invalid_argument("no point '" + p + "'");
    const BSpline2 shape = splineShape(s, c);
    double best = 1e300, t0 = 0;
    for (int i = 0; i <= 200; ++i) {
        const double t = i / 200.0;
        const auto q = shape.at(t);
        const double dd = std::hypot(q[0] - pp->x, q[1] - pp->y);
        if (dd < best) {
            best = dd;
            t0 = t;
        }
    }
    const int tv = int(x.size());
    x.push_back(t0);
    auxVars.push_back(tv);
    std::vector<std::string> ids = c.type == CurveType::Conic ? std::vector<std::string>{c.a, c.apex, c.b} : c.poles;
    for (int row = 0; row < 2; ++row) {
        EqB b(*this, owner);
        const int pt = b.pt(p), t = b.raw(tv);
        const std::vector<int> poles = b.pts(ids);
        const std::vector<double> U = shape.knots, w = shape.weights;
        const int deg = shape.degree;
        b.add([=](const Locals& L) {
            const V2 q = splinePoint(L, poles, U, deg, w, L[size_t(t)]);
            return row == 0 ? L[size_t(pt)] - q.x : L[size_t(pt + 1)] - q.y;
        });
    }
}

void System::addConstraint(Constraint& k, int owner)
{
    const auto& r = k.refs;
    auto need = [&](size_t n) {
        if (r.size() != n)
            throw std::invalid_argument(std::string(constraintTypeName(k.type)) + " needs " + std::to_string(n) + " references");
    };
    switch (k.type) {
    case ConstraintType::Pierce: {
        need(1);
        if (!isPoint(r[0]))
            throw std::invalid_argument("pierce needs a sketch point");
        for (int axis = 0; axis < 2; ++axis) {
            EqB b(*this, owner);
            const int p = b.pt(r[0]);
            const double target = axis == 0 ? k.value : k.value2;
            b.add([=](const Locals& L) { return L[size_t(p + axis)] - J(target); });
        }
        return;
    }
    case ConstraintType::Coincident: {
        need(2);
        if (isPoint(r[0]) && isPoint(r[1]))
            return;   // joined
        const bool firstIsPoint = isPoint(r[0]);
        const std::string& p = firstIsPoint ? r[0] : r[1];
        if (!isPoint(p))
            throw std::invalid_argument("coincident needs a point");
        const Curve& c = curve(firstIsPoint ? r[1] : r[0]);
        if (c.type == CurveType::Spline || c.type == CurveType::Conic) {
            pointOnSpline(p, c, owner);
            return;
        }
        if (c.type == CurveType::FitSpline)
            throw std::invalid_argument("a point on a fit-point spline: use one of its fit points");
        EqB b(*this, owner);
        const int pp = b.pt(p);
        if (c.type == CurveType::Line) {
            const auto l = b.line(c);
            b.add([=](const Locals& L) { return cross(unit(P(L, l.b) - P(L, l.a)), P(L, pp) - P(L, l.a)); });
        } else if (c.type == CurveType::Ellipse) {
            const int ce = b.pt(c.center), ma = b.pt(c.a), mn = b.scalar(c);
            b.add([=](const Locals& L) {
                const V2 A = P(L, ma) - P(L, ce);
                const J Rm = norm(A);
                const V2 u = unit(A), dd = P(L, pp) - P(L, ce);
                const J x = dot(dd, u) / Rm, y = cross(u, dd) / L[size_t(mn)];
                return (sqrt(x * x + y * y) - J(1.0)) * sqrt(Rm * L[size_t(mn)]);
            });
        } else {
            const auto cc = b.circ(c);
            b.add([=](const Locals& L) { return norm(P(L, pp) - P(L, cc.c)) - R(L, cc); });
        }
        return;
    }
    case ConstraintType::Horizontal:
    case ConstraintType::Vertical: {
        const int axis = k.type == ConstraintType::Horizontal ? 1 : 0;
        EqB b(*this, owner);
        int p0, p1;
        if (r.size() == 1) {
            const Curve& c = curve(r[0]);
            if (c.type != CurveType::Line)
                throw std::invalid_argument("horizontal/vertical needs a line or two points");
            p0 = b.pt(c.a);
            p1 = b.pt(c.b);
        } else {
            need(2);
            p0 = b.pt(r[0]);
            p1 = b.pt(r[1]);
        }
        b.add([=](const Locals& L) { return L[size_t(p1 + axis)] - L[size_t(p0 + axis)]; });
        return;
    }
    case ConstraintType::Parallel:
    case ConstraintType::Perpendicular: {
        need(2);
        const Curve &c0 = curve(r[0]), &c1 = curve(r[1]);
        if (k.type == ConstraintType::Perpendicular &&
            ((c0.type == CurveType::Line && isSplineLike(c1)) || (c1.type == CurveType::Line && isSplineLike(c0)))) {
            const Curve& line = c0.type == CurveType::Line ? c0 : c1;
            const Curve& spline = c0.type == CurveType::Line ? c1 : c0;
            // Keep the chosen endpoint when later edits move the curves past one another.
            if (k.flip == 0)
                k.flip = angleEnd(s, spline, line) == 0 ? 1 : -1;
            EqB b(*this, owner);
            const auto ln = b.line(line);
            const auto direction = endInfo(*this, b, spline, k.flip > 0).tangent;
            b.add([=](const Locals& l) { return dot(unit(P(l, ln.b) - P(l, ln.a)), unit(direction(l))); });
            return;
        }
        if (k.type == ConstraintType::Perpendicular && (c0.type == CurveType::Line) != (c1.type == CurveType::Line) &&
            (isCirc(c0) || isCirc(c1))) {
            // A line and a circle / arc: the line across it, through its centre (normal to it);
            // an arc ending on the line: square to it there (its radius at that end along the line).
            const Curve& ln = c0.type == CurveType::Line ? c0 : c1;
            const Curve& rc = c0.type == CurveType::Line ? c1 : c0;
            std::string end;
            if (rc.type == CurveType::Arc) {
                for (const std::string* p : {&rc.a, &rc.b})
                    for (const std::string* q : {&ln.a, &ln.b})
                        if (end.empty() && group(*p) == group(*q))
                            end = *p;
                for (const Constraint& q : s.constraints)
                    if (end.empty() && q.type == ConstraintType::Coincident && q.refs.size() == 2)
                        for (const std::string* p : {&rc.a, &rc.b})
                            if (end.empty() && ((q.refs[0] == *p && q.refs[1] == ln.id) || (q.refs[1] == *p && q.refs[0] == ln.id)))
                                end = *p;
            }
            EqB b(*this, owner);
            const auto l = b.line(ln);
            const int c = b.pt(rc.center);
            if (!end.empty()) {
                const int p = b.pt(end);
                b.add([=](const Locals& L) { return cross(unit(P(L, p) - P(L, c)), unit(P(L, l.b) - P(L, l.a))); });
            } else {
                b.add([=](const Locals& L) { return cross(unit(P(L, l.b) - P(L, l.a)), P(L, c) - P(L, l.a)); });
            }
            return;
        }
        if (c0.type != CurveType::Line || c1.type != CurveType::Line)
            throw std::invalid_argument("parallel needs two lines; perpendicular two lines, or a line and a circle / arc");
        EqB b(*this, owner);
        const auto l0 = b.line(c0), l1 = b.line(c1);
        const bool par = k.type == ConstraintType::Parallel;
        b.add([=](const Locals& L) {
            const V2 u = unit(P(L, l0.b) - P(L, l0.a)), v = unit(P(L, l1.b) - P(L, l1.a));
            return par ? cross(u, v) : dot(u, v);
        });
        return;
    }
    case ConstraintType::Tangent: {
        need(2);
        if (tangentAtSharedEnd(curve(r[0]), curve(r[1]), owner, false))
            return;
        if (curve(r[0]).type == CurveType::Ellipse || curve(r[1]).type == CurveType::Ellipse) {
            lineEllipseTangent(k, owner);
            return;
        }
        const Curve* c0 = &curve(r[0]);
        const Curve* c1 = &curve(r[1]);
        if (c0->type == CurveType::Line)
            std::swap(c0, c1);   // c0: a circle or arc
        if (!isCirc(*c0) || (c1->type == CurveType::Line ? false : !isCirc(*c1)))
            throw std::invalid_argument("tangent needs a line and a circle/arc, or two circles/arcs");
        // A shared end point (a line running into an arc, two arcs in a chain).
        std::string shared;
        if (c0->type == CurveType::Arc && (c1->type == CurveType::Arc || c1->type == CurveType::Line))
            for (const std::string* p : {&c0->a, &c0->b})
                for (const std::string* q : {&c1->a, &c1->b})
                    if (shared.empty() && group(*p) == group(*q))
                        shared = *p;
        // An arc's end held on the other curve (a trimmed circle's, on the lines it touched):
        // tangent there too. (Stated as the distance to the centre, it would say again what the
        // end on the line already says, there: the solver would call it redundant.)
        if (shared.empty() && c0->type == CurveType::Arc)
            for (const Constraint& q : s.constraints) {
                if (q.type != ConstraintType::Coincident || q.refs.size() != 2)
                    continue;
                for (const std::string* p : {&c0->a, &c0->b})
                    if (shared.empty() && ((q.refs[0] == *p && q.refs[1] == c1->id) || (q.refs[1] == *p && q.refs[0] == c1->id)))
                        shared = *p;
            }
        // ... and a line's end held on the circle (a line drawn off it, or onto it, tangent).
        if (shared.empty() && c1->type == CurveType::Line)
            for (const Constraint& q : s.constraints) {
                if (q.type != ConstraintType::Coincident || q.refs.size() != 2)
                    continue;
                for (const std::string* p : {&c1->a, &c1->b})
                    if (shared.empty() && ((q.refs[0] == *p && q.refs[1] == c0->id) || (q.refs[1] == *p && q.refs[0] == c0->id)))
                        shared = *p;
            }
        // A fixed line end exactly on a fixed circle is already a contact,
        // even if the sketch has no explicit point-on-circle constraint.
        // The distance equation has zero derivative here. During a drag use
        // the perpendicular radius instead, so a sideways pull just slides.
        if (shared.empty() && !opt.drag.empty() && c1->type == CurveType::Line &&
            c0->type == CurveType::Circle && groupFixed[size_t(group(c0->center))]) {
            const bool sized = !radiusVar.count(c0->id) ||
                std::any_of(s.dimensions.begin(), s.dimensions.end(), [&](const Dimension& d) {
                    return !d.driven && (d.type == DimensionType::Radius || d.type == DimensionType::Diameter) &&
                           d.refs.size() == 1 && d.refs[0] == c0->id;
                });
            if (sized)
                for (const auto* p : {&c1->a, &c1->b})
                    if (groupFixed[size_t(group(*p))] &&
                        std::abs(normd(posd(*p) - posd(c0->center)) - radiusd(*c0)) <= 1e-8)
                        shared = *p;
        }
        EqB b(*this, owner);
        if (!shared.empty()) {
            const int p = b.pt(shared), c = b.pt(c0->center);
            if (c1->type == CurveType::Line) {
                const auto l = b.line(*c1);
                const bool slide = !opt.drag.empty() && groupFixed[size_t(group(shared))] &&
                                   groupFixed[size_t(group(c0->center))];
                if (slide) {
                    b.add([=](const Locals& L) {
                        return dot(unit(P(L, p) - P(L, c)), P(L, l.b) - P(L, l.a));
                    });
                } else {
                    b.tangent([=](const Locals& L) {
                        const auto r = P(L, p) - P(L, c);
                        return V2{-r.y, r.x};
                    }, [=](const Locals& L) { return P(L, l.b) - P(L, l.a); });
                }
            } else {
                const int c2 = b.pt(c1->center);
                b.tangent([=](const Locals& L) { return P(L, p) - P(L, c); },
                          [=](const Locals& L) { return P(L, p) - P(L, c2); });
            }
            return;
        }
        const auto cc = b.circ(*c0);
        if (c1->type == CurveType::Line) {
            const auto l = b.line(*c1);
            if (k.flip == 0)
                k.flip = int(sgn(crossd(posd(c1->b) - posd(c1->a), posd(c0->center) - posd(c1->a))));
            const double f = k.flip;
            b.add([=](const Locals& L) {
                return cross(unit(P(L, l.b) - P(L, l.a)), P(L, cc.c) - P(L, l.a)) - R(L, cc) * J(f);
            });
        } else {
            const auto cd = b.circ(*c1);
            if (k.flip == 0) {
                const double dc = normd(posd(c0->center) - posd(c1->center));
                const double r0 = radiusd(*c0), r1 = radiusd(*c1);
                k.flip = std::abs(dc - (r0 + r1)) <= std::abs(dc - std::abs(r0 - r1)) ? 1 : -1;
            }
            const bool outside = k.flip > 0;
            b.add([=](const Locals& L) {
                const J dc = norm(P(L, cc.c) - P(L, cd.c));
                return outside ? dc - (R(L, cc) + R(L, cd)) : dc - abs(R(L, cc) - R(L, cd));
            });
        }
        return;
    }
    case ConstraintType::Equal: {
        need(2);
        const Curve &c0 = curve(r[0]), &c1 = curve(r[1]);
        EqB b(*this, owner);
        if (c0.type == CurveType::Line && c1.type == CurveType::Line) {
            const auto l0 = b.line(c0), l1 = b.line(c1);
            b.add([=](const Locals& L) { return norm(P(L, l0.b) - P(L, l0.a)) - norm(P(L, l1.b) - P(L, l1.a)); });
        } else if (isCirc(c0) && isCirc(c1)) {
            const auto a = b.circ(c0), d = b.circ(c1);
            b.add([=](const Locals& L) { return R(L, a) - R(L, d); });
        } else {
            throw std::invalid_argument("equal needs two lines or two circles/arcs");
        }
        return;
    }
    case ConstraintType::EqualLength: {
        need(2);
        EqB b(*this, owner);
        auto a = lengthEquation(*this, b, curve(r[0])), z = lengthEquation(*this, b, curve(r[1]));
        b.add([=](const Locals& l) { return a(l) - z(l); });
        return;
    }
    case ConstraintType::Concentric:
    case ConstraintType::Fix:
        return;   // joined / fixed in build()
    case ConstraintType::Curvature: {
        need(2);
        const Curve &c0 = curve(r[0]), &c1 = curve(r[1]);
        if (!isSplineLike(c0) && !isSplineLike(c1))
            throw std::invalid_argument("curvature (G2) joins a spline or conic to another curve");
        if (!tangentAtSharedEnd(c0, c1, owner, true))
            throw std::invalid_argument("curvature needs the two curves to share an end");
        return;
    }
    case ConstraintType::Rotated: {
        need(3);
        const double a = k.value;
        for (int row = 0; row < 2; ++row) {
            EqB b(*this, owner);
            const int c = b.pt(r[0]), pp = b.pt(r[1]), q = b.pt(r[2]);
            const double ca = std::cos(a), sa = std::sin(a);
            b.add([=](const Locals& L) {
                const V2 d = P(L, pp) - P(L, c);
                const J rx = d.x * J(ca) - d.y * J(sa), ry = d.x * J(sa) + d.y * J(ca);
                return row == 0 ? L[size_t(q)] - (L[size_t(c)] + rx) : L[size_t(q + 1)] - (L[size_t(c + 1)] + ry);
            });
        }
        return;
    }
    case ConstraintType::Translated: {
        if (r.size() != 2 && r.size() != 3)
            throw std::invalid_argument("translated needs two points (and a direction line)");
        const double along = k.value, across = k.value2;
        for (int row = 0; row < 2; ++row) {
            EqB b(*this, owner);
            const int pp = b.pt(r[0]), q = b.pt(r[1]);
            if (r.size() == 3) {
                const Curve& dir = curve(r[2]);
                if (dir.type != CurveType::Line)
                    throw std::invalid_argument("a pattern direction is a line");
                const auto l = b.line(dir);
                b.add([=](const Locals& L) {
                    const V2 u = unit(P(L, l.b) - P(L, l.a)), d = P(L, q) - P(L, pp);
                    return row == 0 ? dot(d, u) - J(along) : cross(u, d) - J(across);
                });
            } else {
                b.add([=](const Locals& L) {
                    return row == 0 ? L[size_t(q)] - L[size_t(pp)] - J(along) : L[size_t(q + 1)] - L[size_t(pp + 1)] - J(across);
                });
            }
        }
        return;
    }
    case ConstraintType::Midpoint: {
        need(2);
        if (!isPoint(r[0]) && !isPoint(r[1])) {
            // Two lines: their midpoints meet.
            const Curve &c0 = curve(r[0]), &c1 = curve(r[1]);
            if (c0.type != CurveType::Line || c1.type != CurveType::Line)
                throw std::invalid_argument("midpoint needs a point and a line, or two lines");
            for (int axis = 0; axis < 2; ++axis) {
                EqB b(*this, owner);
                const auto l0 = b.line(c0), l1 = b.line(c1);
                b.add([=](const Locals& L) {
                    return (L[size_t(l0.a + axis)] + L[size_t(l0.b + axis)] - L[size_t(l1.a + axis)] - L[size_t(l1.b + axis)]) *
                           J(0.5);
                });
            }
            return;
        }
        const bool firstIsPoint = isPoint(r[0]);
        const Curve& c = curve(firstIsPoint ? r[1] : r[0]);
        if (c.type != CurveType::Line)
            throw std::invalid_argument("midpoint needs a point and a line");
        for (int axis = 0; axis < 2; ++axis) {
            EqB b(*this, owner);
            const int p = b.pt(firstIsPoint ? r[0] : r[1]);
            const auto l = b.line(c);
            b.add([=](const Locals& L) {
                return L[size_t(p + axis)] - (L[size_t(l.a + axis)] + L[size_t(l.b + axis)]) * J(0.5);
            });
        }
        return;
    }
    case ConstraintType::Collinear: {
        need(2);
        const Curve &c0 = curve(r[0]), &c1 = curve(r[1]);
        if (c0.type != CurveType::Line || c1.type != CurveType::Line)
            throw std::invalid_argument("collinear needs two lines");
        for (const std::string* end : {&c1.a, &c1.b}) {
            EqB b(*this, owner);
            const auto l = b.line(c0);
            const int p = b.pt(*end);
            b.add([=](const Locals& L) { return cross(unit(P(L, l.b) - P(L, l.a)), P(L, p) - P(L, l.a)); });
        }
        return;
    }
    case ConstraintType::Symmetric: {
        need(3);
        const Curve& axis = curve(r[2]);
        if (axis.type != CurveType::Line)
            throw std::invalid_argument("symmetric needs a line to mirror about");
        auto pointPair = [&](const std::string& a, const std::string& d) {
            for (int row = k.half == 1 ? 1 : 0; row < (k.half == 2 ? 1 : 2); ++row) {
                EqB b(*this, owner);
                const int pa = b.pt(a), pd = b.pt(d);
                const auto l = b.line(axis);
                b.add([=](const Locals& L) {
                    const V2 u = unit(P(L, l.b) - P(L, l.a));
                    return row == 0 ? cross(u, (P(L, pa) + P(L, pd)) * 0.5 - P(L, l.a)) : dot(u, P(L, pd) - P(L, pa));
                });
            }
        };
        if (isPoint(r[0]) && isPoint(r[1])) {
            pointPair(r[0], r[1]);
            return;
        }
        const Curve &c0 = curve(r[0]), &c1 = curve(r[1]);
        if (isCirc(c0) && isCirc(c1)) {
            pointPair(c0.center, c1.center);
            EqB b(*this, owner);
            const auto a = b.circ(c0), d = b.circ(c1);
            b.add([=](const Locals& L) { return R(L, a) - R(L, d); });
            return;
        }
        if (c0.type == CurveType::Line && c1.type == CurveType::Line) {
            if (k.flip == 0) {
                // Pair the ends the way the mirror image lies closest.
                const D2 la = posd(axis.a), u0 = posd(axis.b) - la;
                const double len = std::max(normd(u0), 1e-12);
                const D2 u{u0.x / len, u0.y / len};
                auto mirror = [&](D2 p) {
                    const D2 d = p - la;
                    const double t = dotd(d, u);
                    return D2{la.x + 2 * t * u.x - d.x, la.y + 2 * t * u.y - d.y};
                };
                const double straight = normd(mirror(posd(c0.a)) - posd(c1.a)) + normd(mirror(posd(c0.b)) - posd(c1.b));
                const double crossed = normd(mirror(posd(c0.a)) - posd(c1.b)) + normd(mirror(posd(c0.b)) - posd(c1.a));
                k.flip = straight <= crossed ? 1 : -1;
            }
            pointPair(c0.a, k.flip > 0 ? c1.a : c1.b);
            pointPair(c0.b, k.flip > 0 ? c1.b : c1.a);
            return;
        }
        throw std::invalid_argument("symmetric needs two points, two circles/arcs or two lines, and a line");
    }
    }
}

void System::addDimension(Dimension& d, int owner)
{
    if (d.driven)
        return;
    const auto& r = d.refs;
    const double v = d.doubled ? d.value / 2 : d.value;   // across a midline: twice the distance
    EqB b(*this, owner);
    switch (d.type) {
    case DimensionType::PathLength: {
        if (r.empty() || std::set<std::string>(r.begin(), r.end()).size() != r.size())
            throw std::invalid_argument("Path length needs distinct selected curves");
        if (!std::isfinite(v) || v <= 0)
            throw std::invalid_argument("Path length must be positive");
        std::vector<std::function<J(const Locals&)>> lengths;
        for (const auto& id : r)
            lengths.push_back(lengthEquation(*this, b, curve(id)));
        b.add([=](const Locals& l) {
            J total(-v);
            for (const auto& length : lengths)
                total = total + length(l);
            return total;
        });
        return;
    }
    case DimensionType::Radius:
    case DimensionType::Diameter: {
        if (r.size() != 1 || !isCirc(curve(r[0])))
            throw std::invalid_argument("a radius / diameter needs a circle or arc");
        const auto c = b.circ(curve(r[0]));
        const double k = d.type == DimensionType::Radius ? 1.0 : 2.0;
        b.add([=](const Locals& L) { return R(L, c) * J(k) - J(v); });
        return;
    }
    case DimensionType::MajorRadius:
    case DimensionType::MinorRadius: {
        if (r.size() != 1 || curve(r[0]).type != CurveType::Ellipse)
            throw std::invalid_argument("a major / minor radius needs an ellipse");
        const Curve& c = curve(r[0]);
        if (d.type == DimensionType::MinorRadius) {
            const int mn = b.scalar(c);
            b.add([=](const Locals& L) { return L[size_t(mn)] - J(v); });
        } else {
            const int ce = b.pt(c.center), ma = b.pt(c.a);
            b.add([=](const Locals& L) { return norm(P(L, ma) - P(L, ce)) - J(v); });
        }
        return;
    }
    case DimensionType::Rho:
        // Not an equation: the document sets the conic's rho from it before solving.
        if (r.size() != 1 || curve(r[0]).type != CurveType::Conic)
            throw std::invalid_argument("rho needs a conic");
        return;
    case DimensionType::Angle: {
        if (r.size() != 2)
            throw std::invalid_argument("an angle needs two lines");
        const Curve &c0 = curve(r[0]), &c1 = curve(r[1]);
        auto angular = [](const Curve& c) {
            return c.type == CurveType::Line || c.type == CurveType::Spline || c.type == CurveType::FitSpline ||
                   c.type == CurveType::Conic;
        };
        if (!angular(c0) || !angular(c1) || (c0.type != CurveType::Line && c1.type != CurveType::Line))
            throw std::invalid_argument("an angle needs two lines, or a line and a spline or conic");
        // Each one's direction: a line's own; a spline's or conic's tangent at the end nearer the
        // other curve.
        const int end0 = angleEnd(s, c0, c1), end1 = angleEnd(s, c1, c0);
        auto direction = [&](const Curve& c, int end) -> std::function<V2(const Locals&)> {
            if (c.type == CurveType::Line) {
                const auto l = b.line(c);
                return [=](const Locals& L) { return P(L, l.b) - P(L, l.a); };
            }
            return endInfo(*this, b, c, end == 0).tangent;
        };
        const auto dir0 = direction(c0, end0), dir1 = direction(c1, end1);
        if (d.flip == 0) {
            // The reading of the angle between the lines (which of the four) nearest the value.
            const auto du = angleDirection(s, c0, end0), dw = angleDirection(s, c1, end1);
            const D2 u{du[0], du[1]}, w{dw[0], dw[1]};
            const double t = std::atan2(crossd(u, w), dotd(u, w));
            const double t2 = std::atan2(crossd(u, D2{-w.x, -w.y}), dotd(u, D2{-w.x, -w.y}));
            const std::pair<double, int> options[] = {{t, 1}, {-t, -1}, {t2, 2}, {-t2, -2}};
            double best = 1e300;
            for (auto [a, f] : options)
                if (a >= -1e-9 && std::abs(a - v) < best) {
                    best = std::abs(a - v);
                    d.flip = f;
                }
        }
        const double sigma = d.flip < 0 ? -1.0 : 1.0;
        const bool flipSecond = std::abs(d.flip) == 2;
        const bool bearing = d.flip == -1 && r[1] == kAxisX;
        b.add([=](const Locals& L) {
            const V2 u = dir0(L);
            V2 w = dir1(L);
            if (flipSecond)
                w = {-w.x, -w.y};
            J error = atan2(cross(u, w), dot(u, w)) * J(sigma) - J(v);
            if (bearing)
                error.v = std::remainder(error.v, 2 * kPi);
            return error;
        });
        return;
    }
    case DimensionType::Distance: {
        if (r.empty() || r.size() > 2)
            throw std::invalid_argument("a distance needs a line, two points, a point and a line, or two lines");
        if (d.edge != 0 && r.size() == 2) {
            // From a circle's / arc's centre, or (tangent) its edge, to a point, a circle or a
            // line: the centre distance (across the line), less each tangent circle's radius.
            const bool tangent = d.edge == 2;
            struct End {
                int p = -1;            // a point's (or a circle's centre's) slot
                EqB::Circ c;           // a circle / arc
                bool round = false;
            };
            auto endOf = [&](const std::string& id) -> End {
                End e;
                if (isPoint(id)) {
                    e.p = b.pt(id);
                    return e;
                }
                const Curve& c = curve(id);
                if (!isCirc(c))
                    throw std::invalid_argument("a distance from a circle's centre or edge: to a point, circle or line");
                e.c = b.circ(c);
                e.p = e.c.c;
                e.round = true;
                return e;
            };
            auto lineOf = [&](const std::string& id) -> const Curve* {
                if (isPoint(id))
                    return nullptr;
                const Curve& c = curve(id);
                return c.type == CurveType::Line ? &c : nullptr;
            };
            auto centreD = [&](const std::string& id) -> D2 {
                if (isPoint(id))
                    return posd(id);
                return posd(curve(id).center);
            };
            const Curve* ln = lineOf(r[0]) ? lineOf(r[0]) : lineOf(r[1]);
            if (ln) {
                const std::string& other = lineOf(r[0]) ? r[1] : r[0];
                const End e = endOf(other);
                if (d.flip == 0) {
                    const D2 a0 = posd(ln->a), a1 = posd(ln->b), q = centreD(other);
                    d.flip = int(sgn((a1.x - a0.x) * (q.y - a0.y) - (a1.y - a0.y) * (q.x - a0.x)));
                    if (d.flip == 0)
                        d.flip = 1;
                }
                const double f = d.flip;
                if (tangent && e.round && d.side == 0) {
                    // Across the line from the centre, less the radius; the line through the
                    // circle: the radius less it (never a negative value).
                    const D2 a0 = posd(ln->a), a1 = posd(ln->b), q = centreD(other);
                    const double ll = std::max(normd(a1 - a0), 1e-12);
                    const double across = ((a1.x - a0.x) * (q.y - a0.y) - (a1.y - a0.y) * (q.x - a0.x)) / ll * f;
                    d.side = across >= radiusd(curve(other)) ? 1 : -1;
                }
                const bool outer = d.side == Dimension::OutsideSpan;
                const double sideSign = d.side < 0 ? -1.0 : 1.0;
                const auto l = b.line(*ln);
                b.add([=](const Locals& L) {
                    J dist = cross(unit(P(L, l.b) - P(L, l.a)), P(L, e.p) - P(L, l.a)) * J(f);
                    if (tangent && e.round) {
                        const J radius = R(L, e.c);
                        // Crossing the reference cannot reduce an outside span below the radius.
                        dist = outer ? abs(dist) + radius : (dist - radius) * J(sideSign);
                    }
                    return dist - J(v);
                });
                return;
            }
            const End e0 = endOf(r[0]), e1 = endOf(r[1]);
            if (tangent && d.side == 0) {
                // The centre distance (as it's measured) against the radii: apart, the gap
                // between the edges; within reach, the overlap; one circle inside the other, the
                // gap between them inside.
                const D2 p0 = centreD(r[0]), p1 = centreD(r[1]);
                double dist = normd(p1 - p0);
                if (d.orient != Orientation::Aligned)
                    dist = std::abs(d.orient == Orientation::Horizontal ? p1.x - p0.x : p1.y - p0.y);
                const double r0 = e0.round ? radiusd(curve(r[0])) : 0.0, r1 = e1.round ? radiusd(curve(r[1])) : 0.0;
                d.side = dist >= r0 + r1                                                   ? 1
                         : d.orient == Orientation::Aligned && e0.round && e1.round &&
                                   dist <= std::abs(r0 - r1)                                 ? -2
                                                                                             : -1;
            }
            const int side = tangent ? d.side : 1;
            // What it measures from the (signed) centre distance: as its side says.
            auto measured = [=](const Locals& L, const J& dist) {
                J r0(0.0), r1(0.0);
                if (tangent && e0.round)
                    r0 = R(L, e0.c);
                if (tangent && e1.round)
                    r1 = R(L, e1.c);
                if (side == Dimension::OutsideSpan)
                    return abs(dist) + r0 + r1;
                if (side == -2) {
                    const J big = r0.v > r1.v ? r0 : r1, small = r0.v > r1.v ? r1 : r0;
                    return big - dist - small;
                }
                return side < 0 ? r0 + r1 - dist : dist - r0 - r1;
            };
            if (d.orient == Orientation::Aligned) {
                b.add([=](const Locals& L) { return measured(L, norm(P(L, e1.p) - P(L, e0.p))) - J(v); });
                return;
            }
            const bool horizontal = d.orient == Orientation::Horizontal;
            if (d.flip == 0) {
                const D2 p0 = centreD(r[0]), p1 = centreD(r[1]);
                d.flip = int(sgn(horizontal ? p1.x - p0.x : p1.y - p0.y));
                if (d.flip == 0)
                    d.flip = 1;
            }
            const double f = d.flip;
            b.add([=](const Locals& L) {
                const V2 dd = P(L, e1.p) - P(L, e0.p);
                return measured(L, (horizontal ? dd.x : dd.y) * J(f)) - J(v);
            });
            return;
        }
        if (d.midpoint && r.size() == 2) {
            // To a line's midpoint: each end a point, or the middle of a line.
            struct End {
                int p, q;   // q < 0: a point
            };
            auto endOf = [&](const std::string& id) -> End {
                if (isPoint(id))
                    return {b.pt(id), -1};
                const Curve& c = curve(id);
                if (c.type != CurveType::Line)
                    throw std::invalid_argument("a distance to a midpoint needs a line");
                return {b.pt(c.a), b.pt(c.b)};
            };
            auto endPos = [&](const std::string& id) -> D2 {
                if (isPoint(id))
                    return posd(id);
                const Curve& c = curve(id);
                const D2 a = posd(c.a), e = posd(c.b);
                return {(a.x + e.x) / 2, (a.y + e.y) / 2};
            };
            const End e0 = endOf(r[0]), e1 = endOf(r[1]);
            auto at = [](const Locals& L, End e) { return e.q < 0 ? P(L, e.p) : (P(L, e.p) + P(L, e.q)) * 0.5; };
            if (d.orient == Orientation::Aligned) {
                b.add([=](const Locals& L) { return norm(at(L, e1) - at(L, e0)) - J(v); });
                return;
            }
            const bool horizontal = d.orient == Orientation::Horizontal;
            if (d.flip == 0) {
                const D2 p0 = endPos(r[0]), p1 = endPos(r[1]);
                d.flip = int(sgn(horizontal ? p1.x - p0.x : p1.y - p0.y));
            }
            const double f = d.flip;
            b.add([=](const Locals& L) {
                const V2 dd = at(L, e1) - at(L, e0);
                return (horizontal ? dd.x : dd.y) * J(f) - J(v);
            });
            return;
        }
        // Two ends to measure between, or a point and a line.
        std::string p0, p1, lineId;
        if (r.size() == 1) {
            const Curve& c = curve(r[0]);
            if (c.type != CurveType::Line)
                throw std::invalid_argument("a one-reference distance needs a line");
            p0 = c.a;
            p1 = c.b;
        } else if (isPoint(r[0]) && isPoint(r[1])) {
            p0 = r[0];
            p1 = r[1];
        } else if (isPoint(r[0]) || isPoint(r[1])) {
            p0 = isPoint(r[0]) ? r[0] : r[1];
            lineId = isPoint(r[0]) ? r[1] : r[0];
        } else if (isCirc(curve(r[0])) && isCirc(curve(r[1]))) {
            // Two circles / arcs (an offset): how far the second's radius is from the first's.
            const Curve &k0 = curve(r[0]), &k1 = curve(r[1]);
            auto rad = [&](const Curve& k) {
                return k.type == CurveType::Circle ? k.radius : normd(posd(k.a) - posd(k.center));
            };
            if (d.flip == 0)
                d.flip = rad(k1) >= rad(k0) ? 1 : -1;
            const double f = d.flip;
            const auto c0 = b.circ(k0), c1 = b.circ(k1);
            b.add([=](const Locals& L) { return (R(L, c1) - R(L, c0)) * J(f) - J(v); });
            return;
        } else {
            lineId = r[0];
            p0 = curve(r[1]).a;   // two (parallel) lines: the second's start to the first
        }
        if (!lineId.empty()) {
            const Curve& c = curve(lineId);
            if (c.type != CurveType::Line)
                throw std::invalid_argument("a distance to a curve needs a line");
            if (d.flip == 0)
                d.flip = int(sgn(crossd(posd(c.b) - posd(c.a), posd(p0) - posd(c.a))));
            const double f = d.flip;
            const auto l = b.line(c);
            const int p = b.pt(p0);
            b.add([=](const Locals& L) { return cross(unit(P(L, l.b) - P(L, l.a)), P(L, p) - P(L, l.a)) * J(f) - J(v); });
            return;
        }
        const int a = b.pt(p0), e = b.pt(p1);
        if (d.orient == Orientation::Aligned) {
            b.add([=](const Locals& L) { return norm(P(L, e) - P(L, a)) - J(v); });
            return;
        }
        const int axis = d.orient == Orientation::Horizontal ? 0 : 1;
        if (d.flip == 0) {
            const D2 delta = posd(p1) - posd(p0);
            d.flip = int(sgn(axis == 0 ? delta.x : delta.y));
        }
        const double f = d.flip;
        b.add([=](const Locals& L) { return (L[size_t(e + axis)] - L[size_t(a + axis)]) * J(f) - J(v); });
        return;
    }
    }
}

// ---- Solving -------------------------------------------------------------------------------

using Eigen::MatrixXd;
using Eigen::VectorXd;
using SpMat = Eigen::SparseMatrix<double>;

struct Component {
    std::vector<int> vars;      // global variable indices
    std::vector<int> eqs;       // equation indices
    std::vector<int> dragged;   // global x indices of dragged points (y = x + 1)
    std::vector<int> draggedRadii;   // ... and of dragged circles' radii
    D2 dragOrigin{};            // first handle, before applying the cursor position
};

// Residuals and (optionally) the sparse Jacobian of a component's equations.
void evaluate(const System& sys, const Component& c, const std::unordered_map<int, int>& col,
              const std::vector<double>& xg, VectorXd& r, SpMat* jac, bool keepZeros = false)
{
    r.resize(Eigen::Index(c.eqs.size()));
    std::vector<Eigen::Triplet<double>> trip;
    if (jac)
        trip.reserve(c.eqs.size() * 6);
    Locals L;
    for (size_t row = 0; row < c.eqs.size(); ++row) {
        const Equation& e = sys.eqs[size_t(c.eqs[row])];
        g_n = int(e.vars.size());
        L.assign(e.vars.size(), J());
        for (size_t i = 0; i < e.vars.size(); ++i) {
            L[i].v = e.value(i, xg);
            if (e.vars[i] >= 0)
                L[i].d[i] = 1.0;
        }
        const J out = e.f(L);
        r[Eigen::Index(row)] = out.v;
        if (jac)
            for (size_t i = 0; i < e.vars.size(); ++i)
                if (e.vars[i] >= 0 && (keepZeros || out.d[i] != 0.0))
                    trip.emplace_back(int(row), col.at(e.vars[i]), out.d[i]);
    }
    if (jac) {
        jac->resize(Eigen::Index(c.eqs.size()), Eigen::Index(c.vars.size()));
        jac->setFromTriplets(trip.begin(), trip.end());   // duplicates (a shared variable) add up
    }
}

// Minimum-weighted-norm Newton step: dx = -W J^T (J W J^T + mu I)^-1 r. The small mu keeps it
// defined when rows are redundant.
bool newtonStep(const SpMat& Jm, const VectorXd& w, const VectorXd& r, VectorXd& dx)
{
    const SpMat JW = Jm * w.asDiagonal();
    SpMat A = JW * Jm.transpose();
    double big = 1.0;
    for (int k = 0; k < A.outerSize(); ++k)
        big = std::max(big, A.coeff(k, k));
    SpMat I(A.rows(), A.cols());
    I.setIdentity();
    A += I * (1e-12 * big);
    Eigen::SimplicialLDLT<SpMat> ldlt(A);
    if (ldlt.info() != Eigen::Success)
        return false;
    const VectorXd y = ldlt.solve(r);
    if (ldlt.info() != Eigen::Success || !y.allFinite())
        return false;
    dx = -(JW.transpose() * y);
    return true;
}

// Project the two unit motions of a handle into the null space of the
// constraints at the *solved* position. If the handle has one degree of
// freedom, either nonzero column describes its track and the corresponding
// motion of the rest of the sketch. Use the better-conditioned column.
bool linearDrag(const SpMat& jac, int x, int y, D2 delta, VectorXd& track, double& distance)
{
    // Use the orthogonal complement of the rows directly. Squaring the
    // condition number here loses accuracy near very short tangent lines.
    const SpMat jt = jac.transpose();
    Eigen::SparseQR<SpMat, Eigen::COLAMDOrdering<int>> qr;
    qr.setPivotThreshold(1e-9);
    qr.compute(jt);
    if (qr.info() != Eigen::Success || qr.rank() == jac.cols())
        return false;
    MatrixXd axes = MatrixXd::Zero(jac.cols(), 2);
    axes(x, 0) = axes(y, 1) = 1;
    MatrixXd basis = qr.matrixQ().adjoint() * axes;
    basis.topRows(qr.rank()).setZero();
    const MatrixXd motion = qr.matrixQ() * basis;
    const int k = motion(x, 0) >= motion(y, 1) ? 0 : 1;
    const D2 direction{motion(x, k), motion(y, k)};
    const double length = normd(direction);
    const double det = motion(x, 0) * motion(y, 1) - motion(x, 1) * motion(y, 0);
    if (length < 1e-8 || std::abs(det) > 1e-8 * length)
        return false;
    track = motion.col(k) / length;
    distance = dotd(delta, direction) / length;
    return track.allFinite() && std::isfinite(distance);
}

int solveComponent(System& sys, Component& c)
{
    const SolveOptions& opt = sys.opt;
    std::unordered_map<int, int> col;
    for (size_t i = 0; i < c.vars.size(); ++i)
        col[c.vars[i]] = int(i);
    const Eigen::Index n = Eigen::Index(c.vars.size());
    std::vector<double>& xg = sys.x;
    auto apply = [&](const VectorXd& dx, double alpha) {
        for (Eigen::Index i = 0; i < n; ++i)
            xg[size_t(c.vars[size_t(i)])] += alpha * dx[i];
    };
    auto snapshot = [&] {
        VectorXd v(n);
        for (Eigen::Index i = 0; i < n; ++i)
            v[i] = xg[size_t(c.vars[size_t(i)])];
        return v;
    };
    auto restore = [&](const VectorXd& v) {
        for (Eigen::Index i = 0; i < n; ++i)
            xg[size_t(c.vars[size_t(i)])] = v[i];
    };
    VectorXd w = VectorXd::Ones(n);
    auto setDragWeight = [&](double weight) {
        for (int v : c.dragged) {
            w[col.at(v)] = weight;
            w[col.at(v + 1)] = weight;
        }
        for (int v : c.draggedRadii)
            w[col.at(v)] = weight;
    };
    VectorXd r;
    SpMat Jm;
    int it = 0;
    auto newton = [&](int limit) {
        for (int k = 0; k < limit; ++k, ++it) {
            evaluate(sys, c, col, xg, r, &Jm);
            if (!r.size() || r.lpNorm<Eigen::Infinity>() < opt.tolerance)
                break;
            VectorXd dx;
            if (!newtonStep(Jm, w, r, dx))
                break;
            // Damped: shrink the step while the error grows.
            const double merit0 = r.squaredNorm();
            const VectorXd x0 = snapshot();
            double alpha = 1.0;
            bool improved = false;
            for (int tries = 0; tries < 16 && !improved; ++tries, alpha *= 0.5) {
                restore(x0);
                apply(dx, alpha);
                VectorXd r1;
                evaluate(sys, c, col, xg, r1, nullptr);
                improved = r1.squaredNorm() < merit0;
            }
            if (!improved) {
                restore(x0);
                break;
            }
            if (dx.lpNorm<Eigen::Infinity>() * alpha < 1e-15)
                break;
        }
    };

    // Pushing a point sideways off a straight track before linearizing can
    // change the slope of a dimensioned line. Correcting that error then
    // moves unrelated geometry on every mouse event. Accept a projection
    // only if the actual (possibly nonlinear) equations still hold.
    if (c.dragged.size() == 1 && c.draggedRadii.empty()) {
        const int v = c.dragged.front();
        const D2 target{xg[size_t(v)], xg[size_t(v + 1)]};
        xg[size_t(v)] = c.dragOrigin.x;
        xg[size_t(v + 1)] = c.dragOrigin.y;
        // Preserve the structural entries: QR of J^T requires nonempty
        // rows even for coordinates with zero derivative in this pose.
        evaluate(sys, c, col, xg, r, &Jm, true);
        VectorXd track;
        double distance;
        if (r.lpNorm<Eigen::Infinity>() <= opt.tolerance &&
            linearDrag(Jm, col.at(v), col.at(v + 1), target - c.dragOrigin, track, distance)) {
            const VectorXd start = snapshot();
            auto along = [&](double travel) {
                restore(start);
                apply(track, travel);
                evaluate(sys, c, col, xg, r, nullptr);
                return r.allFinite() && r.lpNorm<Eigen::Infinity>() <= opt.tolerance;
            };
            // A tiny projection alone can't distinguish a straight slide
            // from the tangent to a circle. Check a finite move in that case.
            constexpr double probe = 0.1;   // mm
            if (std::abs(distance) >= probe && along(distance))
                return 1;
            if (along(probe) || along(-probe)) {
                // A signed dimension can reverse beyond the end of the
                // track. Back off along it without reintroducing side load.
                for (int i = 0; i < 7; ++i, distance *= 0.5)
                    if (along(distance))
                        return 1;
                restore(start);
                return 1;
            }
            restore(start);
        }
        xg[size_t(v)] = target.x;
        xg[size_t(v + 1)] = target.y;
    }

    // Try to satisfy the equations with the grabbed coordinates pinned to the
    // cursor. A constrained handle (e.g. a point on a circle) may not reach it.
    // Restart from the original seed before projecting onto the allowed motion.
    if (!c.dragged.empty() || !c.draggedRadii.empty()) {
        const VectorXd seed = snapshot();
        setDragWeight(0.);
        newton(std::min(opt.maxIterations, 8));
        evaluate(sys, c, col, xg, r, nullptr);
        if (!r.size() || r.lpNorm<Eigen::Infinity>() < opt.tolerance)
            return it;
        restore(seed);
        setDragWeight(0.02);
    }
    newton(opt.maxIterations);

    // Levenberg-Marquardt when Newton didn't get there: far from a solution, or there is none
    // (then this finds the closest it can).
    evaluate(sys, c, col, xg, r, &Jm);
    if (r.size() && r.lpNorm<Eigen::Infinity>() > opt.tolerance) {
        double lambda = 1e-3;
        for (int k = 0; k < 200 && r.lpNorm<Eigen::Infinity>() > opt.tolerance; ++k, ++it) {
            SpMat A = SpMat(Jm.transpose()) * Jm;
            const VectorXd g = Jm.transpose() * r;
            for (Eigen::Index i = 0; i < n; ++i)
                A.coeffRef(i, i) += lambda * (A.coeff(i, i) + 1e-9) / w[i];
            Eigen::SimplicialLDLT<SpMat> ldlt(A);
            const VectorXd dx = -ldlt.solve(g);
            if (ldlt.info() != Eigen::Success || !dx.allFinite())
                break;
            const VectorXd x0 = snapshot();
            apply(dx, 1.0);
            VectorXd r1;
            evaluate(sys, c, col, xg, r1, nullptr);
            if (r1.squaredNorm() < r.squaredNorm()) {
                lambda = std::max(lambda / 3, 1e-12);
                evaluate(sys, c, col, xg, r, &Jm);
            } else {
                restore(x0);
                lambda *= 4;
                if (lambda > 1e12)
                    break;
            }
        }
    }
    return it;
}

// Rank, free variables and redundant rows of a component. Dense and exact for the usual
// sizes; sparse for big ones (redundancy is then checked only for the checkLast owners).
void analyzeComponent(System& sys, Component& c)
{
    std::unordered_map<int, int> col;
    for (size_t i = 0; i < c.vars.size(); ++i)
        col[c.vars[i]] = int(i);
    const Eigen::Index n = Eigen::Index(c.vars.size());
    if (c.eqs.empty()) {
        sys.result.dof += int(n);
        sys.freeVars.insert(c.vars.begin(), c.vars.end());
        return;
    }
    // Rows in owner order (checkLast last): the later of two equivalent constraints is the
    // redundant one.
    std::stable_sort(c.eqs.begin(), c.eqs.end(), [&](int a, int b) {
        const int oa = sys.eqs[size_t(a)].owner, ob = sys.eqs[size_t(b)].owner;
        const int ra = oa < 0 ? -1 : sys.ownerRank[size_t(oa)], rb = ob < 0 ? -1 : sys.ownerRank[size_t(ob)];
        return ra < rb;
    });
    VectorXd r;
    SpMat Js;
    evaluate(sys, c, col, sys.x, r, &Js);
    const Eigen::Index m = Js.rows();
    std::vector<bool> freeVar(size_t(n), true);
    int rank = 0;

    if (n <= 400 && m <= 800) {
        const MatrixXd Jm(Js);
        std::vector<VectorXd> basis;
        std::vector<Eigen::Index> independent;   // the rows that added to the rank
        std::vector<Eigen::Index> dependent;
        for (Eigen::Index row = 0; row < m; ++row) {
            VectorXd v = Jm.row(row).transpose();
            // A direction on a very short line can have huge derivatives.
            // It must not set the rank threshold for unrelated length rows.
            const double scale = std::max(1.0, v.norm());
            for (int pass = 0; pass < 2; ++pass)
                for (const VectorXd& q : basis)
                    v -= q.dot(v) * q;
            const double n1 = v.norm();
            const int owner = sys.eqs[size_t(c.eqs[size_t(row)])].owner;
            if (owner >= 0)
                ++sys.ownerRows[owner];
            if (n1 > 1e-8 * scale) {
                basis.push_back(v / n1);
                independent.push_back(row);
                if (owner >= 0)
                    ++sys.ownerAdds[owner];
            } else if (owner >= 0) {
                dependent.push_back(row);
            }
        }
        rank = int(basis.size());
        // What each dependent row follows from: it is a combination of the independent rows before
        // it (they are independent, so that combination is the only one); the owners with a part
        // in it.
        if (!dependent.empty() && !independent.empty()) {
            MatrixXd B(n, Eigen::Index(independent.size()));
            for (size_t k = 0; k < independent.size(); ++k)
                B.col(Eigen::Index(k)) = Jm.row(independent[k]).transpose();
            const Eigen::ColPivHouseholderQR<MatrixXd> qr(B);
            for (Eigen::Index row : dependent) {
                const int owner = sys.eqs[size_t(c.eqs[size_t(row)])].owner;
                const VectorXd v = Jm.row(row).transpose();
                if (v.norm() < 1e-12)
                    continue;   // touches nothing that moves: it follows from what's fixed
                const VectorXd coef = qr.solve(v);
                const double big = coef.cwiseAbs().maxCoeff();
                for (Eigen::Index k = 0; k < coef.size(); ++k)
                    if (std::abs(coef[k]) > 1e-6 * std::max(big, 1e-12)) {
                        const int o = sys.eqs[size_t(c.eqs[size_t(independent[size_t(k)])])].owner;
                        if (o >= 0 && o != owner)
                            sys.implied[owner].insert(o);
                    }
            }
        }
        // A variable is fixed when its unit vector lies in the row space.
        for (Eigen::Index i = 0; i < n; ++i) {
            double inRow = 0;
            for (const VectorXd& q : basis)
                inRow += q[i] * q[i];
            freeVar[size_t(i)] = inRow < 1 - 1e-8;
        }
    } else {
        auto rankOf = [](const SpMat& A) {
            SpMat At = A;
            At.makeCompressed();
            Eigen::SparseQR<SpMat, Eigen::COLAMDOrdering<int>> qr;
            qr.setPivotThreshold(1e-9);
            qr.compute(At);
            return int(qr.rank());
        };
        rank = rankOf(Js);
        // Free variables: P = J^T (J J^T)^-1 J projects onto the row space; e_i is in it when
        // P_ii = 1.
        SpMat A = Js * Js.transpose();
        SpMat I(m, m);
        I.setIdentity();
        double big = 1.0;
        for (int k = 0; k < A.outerSize(); ++k)
            big = std::max(big, A.coeff(k, k));
        A += I * (1e-10 * big);
        Eigen::SimplicialLDLT<SpMat> ldlt(A);
        for (Eigen::Index i = 0; i < n; ++i) {
            const VectorXd ci = Js.col(i);
            const VectorXd y = ldlt.solve(ci);
            freeVar[size_t(i)] = ci.dot(y) < 1 - 1e-6;
        }
        // Redundancy of the checkLast owners: dropping their rows keeps the rank.
        std::set<int> lastOwners;
        for (int e : c.eqs) {
            const int o = sys.eqs[size_t(e)].owner;
            if (o >= 0 && sys.ownerRank[size_t(o)] >= int(sys.owners.size() - sys.opt.checkLast.size()))
                lastOwners.insert(o);
        }
        const Eigen::SparseMatrix<double, Eigen::RowMajor> R(Js);
        for (int o : lastOwners) {
            std::vector<Eigen::Triplet<double>> t2;
            Eigen::Index out = 0;
            for (Eigen::Index row = 0; row < m; ++row) {
                if (sys.eqs[size_t(c.eqs[size_t(row)])].owner == o)
                    continue;
                for (Eigen::SparseMatrix<double, Eigen::RowMajor>::InnerIterator itr(R, row); itr; ++itr)
                    t2.emplace_back(int(out), int(itr.col()), itr.value());
                ++out;
            }
            SpMat sub(out, n);
            sub.setFromTriplets(t2.begin(), t2.end());
            if (rankOf(sub) == rank)
                sys.redundant.insert(o);
        }
    }
    sys.result.dof += int(n) - rank;
    for (size_t i = 0; i < c.vars.size(); ++i)
        if (freeVar[i])
            sys.freeVars.insert(c.vars[i]);
}

void System::run()
{
    // Components: variables linked by equations are solved together.
    const int nv = int(x.size());
    std::vector<int> vp(static_cast<size_t>(nv));
    std::iota(vp.begin(), vp.end(), 0);
    auto vroot = [&](int i) {
        while (vp[size_t(i)] != i) {
            vp[size_t(i)] = vp[size_t(vp[size_t(i)])];
            i = vp[size_t(i)];
        }
        return i;
    };
    for (const Equation& e : eqs) {
        int first = -1;
        for (int v : e.vars) {
            if (v < 0)
                continue;
            if (first < 0) {
                first = vroot(v);
            } else {
                const int rv = vroot(v);
                if (rv != first)
                    vp[size_t(rv)] = first;
            }
        }
    }
    std::map<int, Component> comps;
    for (int v = 0; v < nv; ++v)
        comps[vroot(v)].vars.push_back(v);
    for (size_t i = 0; i < eqs.size(); ++i)
        for (int v : eqs[i].vars)
            if (v >= 0) {
                comps[vroot(v)].eqs.push_back(int(i));
                break;
            }
    for (const DragTarget& t : opt.drag) {
        if (const Curve* cv = s.point(t.point) ? nullptr : s.curve(t.point); cv && cv->type == CurveType::Circle) {
            // A circle's rim: its radius to the cursor's distance from the centre.
            auto it = radiusVar.find(cv->id);
            if (it == radiusVar.end() || it->second < 0)
                continue;
            const D2 c = posd(cv->center);
            x[size_t(it->second)] = std::max(1e-6, std::hypot(t.x - c.x, t.y - c.y));
            comps[vroot(it->second)].draggedRadii.push_back(it->second);
            continue;
        }
        if (!s.point(t.point))
            continue;
        const int g = group(t.point);
        const int v = groupVar[size_t(g)];
        if (v < 0)
            continue;   // fixed: it can't be dragged
        auto& component = comps[vroot(v)];
        auto& dragged = component.dragged;
        if (v == translationVar && !dragged.empty())
            continue;   // all targets specify the same translation
        if (dragged.empty())
            component.dragOrigin = {x[size_t(v)], x[size_t(v + 1)]};
        const D2 base = v == translationVar ? groupPos[size_t(g)] : D2{};
        x[size_t(v)] = t.x - base.x;
        x[size_t(v) + 1] = t.y - base.y;
        dragged.push_back(v);
    }
    for (auto& [root, c] : comps) {
        (void)root;
        if (!c.eqs.empty())
            result.iterations = std::max(result.iterations, solveComponent(*this, c));
    }

    // What doesn't hold.
    for (const Equation& e : eqs) {
        g_n = int(e.vars.size());
        Locals L(e.vars.size());
        for (size_t k = 0; k < e.vars.size(); ++k)
            L[k].v = e.value(k, x);
        const double v = std::abs(e.f(L).v);
        result.maxResidual = std::max(result.maxResidual, v);
        if (v > kFailTol && e.owner >= 0)
            failed.insert(e.owner);
    }

    if (opt.analyze) {
        for (auto& [root, c] : comps) {
            (void)root;
            analyzeComponent(*this, c);
        }
        // An equation in nothing that moves (a constraint between fixed things) adds nothing.
        for (const Equation& e : eqs)
            if (e.owner >= 0 && std::none_of(e.vars.begin(), e.vars.end(), [](int v) { return v >= 0; }))
                ++ownerRows[e.owner];
        for (const auto& [o, rows] : ownerRows)
            if (rows > 0 && ownerAdds[o] == 0)
                redundant.insert(o);
    }
}

void System::finish()
{
    // Positions, radii and measured values back into the sketch.
    for (size_t i = 0; i < s.points.size(); ++i) {
        const int g = root(int(i));
        const int v = groupVar[size_t(g)];
        if (v >= 0) {
            const D2 base = v == translationVar ? groupPos[size_t(g)] : D2{};
            s.points[i].x = base.x + x[size_t(v)];
            s.points[i].y = base.y + x[size_t(v) + 1];
        } else if (!s.points[i].fixed) {
            s.points[i].x = groupPos[size_t(g)].x;
            s.points[i].y = groupPos[size_t(g)].y;
        }
    }
    for (Curve& c : s.curves) {
        auto it = radiusVar.find(c.id);
        if (it != radiusVar.end())
            c.radius = x[size_t(it->second)];
    }
    for (Dimension& d : s.dimensions)
        if (d.driven) {
            try {
                d.value = measure(s, d);
            } catch (const std::exception&) {
            }
        }

    for (int o : failed)
        result.failed.push_back(owners[size_t(o)]);
    for (int o : redundant) {
        result.redundant.push_back(owners[size_t(o)]);
        std::vector<std::string>& by = result.impliedBy[owners[size_t(o)]];
        if (auto it = implied.find(o); it != implied.end())
            for (int k : it->second)
                by.push_back(owners[size_t(k)]);
    }
    result.ok = failed.empty() && result.error.empty();

    if (opt.analyze) {
        auto pointFree = [&](const std::string& id) {
            const int v = groupVar[size_t(group(id))];
            return v >= 0 && (freeVars.count(v) || freeVars.count(v + 1));
        };
        for (const Point& p : s.points)
            if (!s.isBuiltin(p.id) && pointFree(p.id))
                result.freePoints.push_back(p.id);
        for (const Curve& c : s.curves) {
            if (s.isBuiltin(c.id))
                continue;
            bool free = false;
            for (const std::string* p : {&c.a, &c.b, &c.center, &c.handle0, &c.handle1, &c.apex})
                free = free || (!p->empty() && pointFree(*p));
            for (const std::string& p : c.poles)
                free = free || pointFree(p);
            auto it = radiusVar.find(c.id);
            free = free || (it != radiusVar.end() && freeVars.count(it->second));
            if (free)
                result.freeCurves.push_back(c.id);
        }
    }
}

} // namespace

namespace {

SolveResult solveOnce(Sketch& sketch, const SolveOptions& options)
{
    const auto t0 = std::chrono::steady_clock::now();
    sketch.reindex();
    System sys(sketch, options);
    sys.build();
    sys.run();
    sys.finish();
    sys.result.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return sys.result;
}

// The points' extent (its diagonal), mm.
double sizeOf(const Sketch& s)
{
    double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    bool any = false;
    for (const Point& p : s.points) {
        if (s.isBuiltin(p.id) && p.id != kOrigin)
            continue;
        lo[0] = std::min(lo[0], p.x), lo[1] = std::min(lo[1], p.y);
        hi[0] = std::max(hi[0], p.x), hi[1] = std::max(hi[1], p.y);
        any = true;
    }
    for (const Curve& c : s.curves)
        if ((c.type == CurveType::Circle || c.type == CurveType::Ellipse) && s.point(c.center))
            any = true, lo[0] = std::min(lo[0], s.point(c.center)->x - c.radius), hi[0] = std::max(hi[0], s.point(c.center)->x + c.radius);
    return any ? std::hypot(hi[0] - lo[0], hi[1] - lo[1]) : 0.0;
}

// A curve's size, for "shrunk to nothing": a line's length, a circle's or arc's radius (else -1).
double curveSize(const Sketch& s, const Curve& c)
{
    try {
        if (c.type == CurveType::Line) {
            const Point *a = s.point(c.a), *b = s.point(c.b);
            return a && b ? std::hypot(b->x - a->x, b->y - a->y) : -1;
        }
        if (c.type == CurveType::Circle)
            return c.radius;
        if (c.type == CurveType::Arc)
            return arcShape(s, c).r;
    } catch (const std::exception&) {
    }
    return -1;
}

bool turned(const std::map<std::string, int>& before, const std::map<std::string, int>& after, std::vector<std::string>* where)
{
    bool any = false;
    for (const auto& [k, sign] : before)
        if (auto it = after.find(k); it != after.end() && it->second != sign) {
            any = true;
            if (where)
                where->push_back(k);
        }
    return any;
}

} // namespace

std::map<std::string, int> orientation(const Sketch& s, const std::vector<std::pair<std::string, std::string>>& skipCorners)
{
    std::map<std::string, int> out;
    const double size = std::max(sizeOf(s), 1e-9), eps = 1e-3 * size;
    auto at = [&](const std::string& id, double& x, double& y) {
        const Point* p = s.point(id);
        if (!p)
            return false;
        x = p->x, y = p->y;
        return true;
    };
    // Points held together (coincident point-point) are one place.
    std::map<std::string, std::string> parent;
    std::function<std::string(const std::string&)> find = [&](const std::string& id) -> std::string {
        auto it = parent.find(id);
        if (it == parent.end() || it->second == id)
            return id;
        return it->second = find(it->second);
    };
    for (const Constraint& k : s.constraints)
        if (k.type == ConstraintType::Coincident && k.refs.size() == 2 && s.point(k.refs[0]) && s.point(k.refs[1])) {
            const std::string a = find(k.refs[0]), b = find(k.refs[1]);
            if (a != b)
                parent[a] = b;
        }
    auto skipped = [&](const std::string& a, const std::string& b) {
        for (const auto& [p, q] : skipCorners)
            if ((p == a && q == b) || (p == b && q == a))
                return true;
        return false;
    };
    // Corners: where two lines meet, which way the second turns from the first.
    std::map<std::string, std::vector<std::pair<const Curve*, std::string>>> corners;   // place -> (line, its far end)
    for (const Curve& c : s.curves)
        if (c.type == CurveType::Line && !s.isBuiltin(c.id)) {
            corners[find(c.a)].push_back({&c, c.b});
            corners[find(c.b)].push_back({&c, c.a});
        }
    for (const auto& [place, lines] : corners) {
        double cx, cy;
        if (lines.size() < 2 || !at(place, cx, cy))
            continue;
        for (size_t i = 0; i < lines.size() && i < 4; ++i)
            for (size_t j = i + 1; j < lines.size() && j < 4; ++j) {
                if (skipped(lines[i].first->id, lines[j].first->id))
                    continue;
                double ax, ay, bx, by;
                if (!at(lines[i].second, ax, ay) || !at(lines[j].second, bx, by))
                    continue;
                const double ux = ax - cx, uy = ay - cy, wx = bx - cx, wy = by - cy;
                const double lu = std::hypot(ux, uy), lw = std::hypot(wx, wy);
                if (lu < eps || lw < eps)
                    continue;
                const double sine = (ux * wy - uy * wx) / (lu * lw);
                if (std::abs(sine) > 1e-3)
                    out["corner:" + place + ":" + lines[i].first->id + "/" + lines[j].first->id] = sine > 0 ? 1 : -1;
            }
    }
    // Tangency alone admits a second, mirrored solution. Preserve the side
    // of the directed segment on which the centre lies.
    for (const Constraint& k : s.constraints) {
        if (k.type != ConstraintType::Tangent || k.refs.size() != 2)
            continue;
        const Curve *line = s.curve(k.refs[0]), *round = s.curve(k.refs[1]);
        if (!line || !round)
            continue;
        if (line->type != CurveType::Line)
            std::swap(line, round);
        if (line->type != CurveType::Line || (round->type != CurveType::Circle && round->type != CurveType::Arc))
            continue;
        double ax, ay, bx, by, x, y;
        if (!at(line->a, ax, ay) || !at(line->b, bx, by) || !at(round->center, x, y))
            continue;
        const double dx = bx - ax, dy = by - ay, len = std::hypot(dx, dy);
        if (len < 1e-8)
            continue;
        const double side = (dx * (y - ay) - dy * (x - ax)) / len;
        if (std::abs(side) > 1e-8)
            out["tangent:" + k.id] = side > 0 ? 1 : -1;
    }
    // Triangles of lines and point-to-point distances.
    std::map<std::string, std::set<std::string>> next;
    auto link = [&](const std::string& a, const std::string& b) {
        const std::string p = find(a), q = find(b);
        if (p != q && s.point(p) && s.point(q)) {
            next[p].insert(q);
            next[q].insert(p);
        }
    };
    for (const Curve& c : s.curves)
        if (c.type == CurveType::Line && !s.isBuiltin(c.id))
            link(c.a, c.b);
    for (const Dimension& d : s.dimensions)
        if (d.type == DimensionType::Distance && d.refs.size() == 2 && s.point(d.refs[0]) && s.point(d.refs[1]))
            link(d.refs[0], d.refs[1]);
    int triangles = 0;
    for (const auto& [a, na] : next)
        for (const std::string& b : na) {
            if (b <= a)
                continue;
            for (const std::string& c : next[b]) {
                if (c <= b || !na.count(c) || ++triangles > 1024)
                    continue;
                double ax, ay, bx, by, cx, cy;
                if (!at(a, ax, ay) || !at(b, bx, by) || !at(c, cx, cy))
                    continue;
                const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
                if (std::abs(area) > eps * size)
                    out["triangle:" + a + "/" + b + "/" + c] = area > 0 ? 1 : -1;
            }
        }
    // Dimensions: a point's side of the line it's measured from; a horizontal / vertical distance's direction.
    for (const Dimension& d : s.dimensions) {
        if (d.type != DimensionType::Distance || d.refs.size() != 2)
            continue;
        const Curve* l0 = s.curve(d.refs[0]);
        const Curve* l1 = s.curve(d.refs[1]);
        const Curve* line = l0 && l0->type == CurveType::Line ? l0 : l1 && l1->type == CurveType::Line ? l1 : nullptr;
        const std::string other = line == l0 ? d.refs[1] : d.refs[0];
        double px, py;
        if (line && !d.midpoint && d.edge == 0 && at(other, px, py)) {
            double ax, ay, bx, by;
            if (at(line->a, ax, ay) && at(line->b, bx, by)) {
                const double l = std::hypot(bx - ax, by - ay);
                const double side = l > 0 ? ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) / l : 0;
                if (std::abs(side) > eps)
                    out["side:" + d.id] = side > 0 ? 1 : -1;
            }
        }
        double ax, ay, bx, by;
        if (d.orient != Orientation::Aligned && at(d.refs[0], ax, ay) && at(d.refs[1], bx, by)) {
            const double delta = d.orient == Orientation::Horizontal ? bx - ax : by - ay;
            if (std::abs(delta) > eps)
                out["direction:" + d.id] = delta > 0 ? 1 : -1;
        }
    }
    return out;
}

// Do not pass through a vanished contact or wrap an arc through zero
// sweep. A large valid change can still be reached in smaller steps.
bool changesTangent(const Sketch& from, const Sketch& to)
{
    for (const auto& k : from.constraints) {
        if (k.type != ConstraintType::Tangent || k.refs.size() != 2)
            continue;
        const Curve *a = from.curve(k.refs[0]), *b = from.curve(k.refs[1]);
        if (!a || !b)
            continue;
        for (const auto* c : {a, b}) {
            if (c->type == CurveType::Arc && from.point(c->center) && from.point(c->a) && from.point(c->b)) {
                const auto old = arcShape(from, *c), next = arcShape(to, *c);
                if ((old.r > 1e-7 && next.r < 1e-8) ||
                    std::abs((next.end - next.start) - (old.end - old.start)) > kPi)
                    return true;
            }
        }
        if (b->type == CurveType::Line)
            std::swap(a, b);
        if (a->type == CurveType::Line && isCirc(*b)) {
            auto side = [&](const Sketch& s) {
                const Point *p = s.point(a->a), *q = s.point(a->b), *o = s.point(b->center);
                if (!p || !q || !o)
                    return 0.;
                const double dx = q->x - p->x, dy = q->y - p->y, len = std::hypot(dx, dy);
                return len < 1e-8 ? 0. : (dx * (o->y - p->y) - dy * (o->x - p->x)) / len;
            };
            const double initial = side(from);
            if (std::abs(initial) > 1e-8 && side(to) * sgn(initial) < 1e-8)
                return true;
        }
    }
    return false;
}

SolveResult solve(Sketch& sketch, const SolveOptions& options)
{
    if (!options.drag.empty()) {
        sketch.reindex();
        const auto signs = orientation(sketch, {});
        // A sparse mouse stream can skip straight past a collapsed tangent.
        // Check the segment direction as well as the signed side, since both
        // endpoints and the circle can move in one solve.
        auto safe = [&](const Sketch& next) {
            if (changesTangent(sketch, next) || turned(signs, orientation(next, {}), nullptr))
                return false;
            for (const Constraint& k : sketch.constraints) {
                if (k.type != ConstraintType::Tangent)
                    continue;
                for (const auto& ref : k.refs) {
                    const auto* c = sketch.curve(ref);
                    if (!c || c->type != CurveType::Line)
                        continue;
                    const auto *a = sketch.point(c->a), *b = sketch.point(c->b);
                    const auto *p = next.point(c->a), *q = next.point(c->b);
                    if (a && b && p && q && std::hypot(b->x-a->x, b->y-a->y) > 1e-7 &&
                        (b->x-a->x)*(q->x-p->x) + (b->y-a->y)*(q->y-p->y) <= 0)
                        return false;
                }
            }
            return true;
        };
        SolveOptions step = options;
        for (int retry = 0; retry < 7; ++retry) {
            Sketch trial = sketch;
            auto r = solveOnce(trial, step);
            if (r.ok && r.maxResidual <= kFailTol && safe(trial)) {
                sketch = std::move(trial);
                return r;
            }
            for (auto& t : step.drag) {
                if (const Point* p = sketch.point(t.point)) {
                    t.x = (t.x + p->x) / 2;
                    t.y = (t.y + p->y) / 2;
                } else if (const Curve* c = sketch.curve(t.point); c && c->type == CurveType::Circle) {
                    if (const Point* p = sketch.point(c->center)) {
                        const double angle = std::atan2(t.y - p->y, t.x - p->x);
                        t.x = (t.x + p->x + c->radius * std::cos(angle)) / 2;
                        t.y = (t.y + p->y + c->radius * std::sin(angle)) / 2;
                    }
                }
            }
        }
        step.drag.clear();
        return solveOnce(sketch, step);
    }
    if (!options.continuation)
        return solveOnce(sketch, options);
    const auto t0 = std::chrono::steady_clock::now();
    sketch.reindex();
    // The values it doesn't have yet: from what it measures now to what's asked.
    struct Move {
        size_t index;
        double from, to;
    };
    std::vector<Move> moves;
    std::vector<std::pair<std::string, std::string>> turning;   // an angle being changed: its lines may turn
    double largest = 0;
    for (size_t i = 0; i < sketch.dimensions.size(); ++i) {
        const Dimension& d = sketch.dimensions[i];
        if (d.driven || d.type == DimensionType::Rho)
            continue;
        if (d.type != DimensionType::Angle)
            largest = std::max(largest, std::abs(d.value));
        double now;
        try {
            now = measure(sketch, d);
        } catch (const std::exception&) {
            continue;
        }
        if (!std::isfinite(now) || std::abs(now - d.value) <= 1e-9 * (1 + std::abs(d.value)))
            continue;
        moves.push_back({i, now, d.value});
        if (d.type == DimensionType::Angle && d.refs.size() == 2)
            turning.emplace_back(d.refs[0], d.refs[1]);
    }
    const Sketch start = sketch;
    auto collapsed = [&](const Sketch& candidate) {
        std::vector<std::string> ids;
        for (const Curve& c : candidate.curves)
            if (const Curve* was = start.curve(c.id); was && !candidate.isBuiltin(c.id)) {
                const double a = curveSize(start, *was), b = curveSize(candidate, c);
                if (a > 1e-3 && b >= 0 && b < 1e-5)
                    ids.push_back(c.id);
            }
        return ids;
    };
    auto finishWith = [&](SolveResult r, int steps, bool flipped, std::vector<std::string> where) {
        r.steps = steps;
        r.flipped = flipped;
        r.flippedAt = std::move(where);
        r.extent = sizeOf(start) + largest;
        for (const Point& p : sketch.points)
            if (const Point* q = start.point(p.id); q && !sketch.isBuiltin(p.id))
                r.moved = std::max(r.moved, std::hypot(p.x - q->x, p.y - q->y));
        r.collapsed = collapsed(sketch);
        r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return r;
    };
    if (moves.empty()) {   // nothing to get to: as ever
        SolveResult r = solveOnce(sketch, options);
        return finishWith(std::move(r), 0, false, {});
    }
    const auto before = orientation(start, turning);
    SolveOptions quick = options;
    quick.analyze = false;
    quick.continuation = false;
    // 1. At once.
    Sketch jump = start;
    const SolveResult j = solveOnce(jump, quick);
    std::vector<std::string> where;
    const bool badTangent = changesTangent(start, jump);
    const bool jumpTurned = j.ok && (turned(before, orientation(jump, turning), &where) || badTangent);
    const auto lost = collapsed(jump);
    if (j.ok && !jumpTurned && lost.empty()) {
        sketch = std::move(jump);
        return finishWith(solveOnce(sketch, options), 0, false, {});
    }
    // Sharing a distance change between both ends can squeeze a neighbouring
    // segment to zero (e.g. between tangent fillets). Retry from the original
    // shape with that segment held, so the free end can take up the change.
    // Release the holds and verify the real equations before accepting it.
    if (!lost.empty() && std::any_of(moves.begin(), moves.end(), [&](const Move& m) {
            return start.dimensions[m.index].type == DimensionType::Distance;
        })) {
        SolveOptions held = quick;
        for (const auto& id : lost) {
            const Curve* c = start.curve(id);
            if (c->type == CurveType::Line)
                for (const auto* end : {&c->a, &c->b})
                    if (const Point* p = start.point(*end))
                        held.drag.push_back({p->id, p->x, p->y});
        }
        if (!held.drag.empty()) {
            Sketch trial = start;
            if (solveOnce(trial, held).ok) {
                SolveResult r = solveOnce(trial, options);
                if (r.ok && r.maxResidual <= kFailTol && collapsed(trial).empty() &&
                    !changesTangent(start, trial) && !turned(before, orientation(trial, turning), nullptr)) {
                    sketch = std::move(trial);
                    return finishWith(std::move(r), 1, false, {});
                }
            }
        }
    }
    // 2. Stepped there from the values it has (halving a step that fails or turns it, doubling one that works).
    Sketch cur = start;
    double t = 0, step = 0.5;
    int steps = 0;
    while (t < 1 && steps < 96) {
        const double tn = std::min(1.0, t + step);
        Sketch trial = cur;
        for (const Move& m : moves)
            trial.dimensions[m.index].value = tn >= 1 ? m.to : m.from + (m.to - m.from) * tn;
        ++steps;
        const SolveResult r = solveOnce(trial, quick);
        if (r.ok && !changesTangent(cur, trial) && !turned(before, orientation(trial, turning), nullptr)) {
            cur = std::move(trial);
            t = tn;
            step = std::min(0.5, step * 2);
        } else {
            step /= 2;
            if (step < 1.0 / 64)
                break;
        }
    }
    if (t >= 1) {
        sketch = std::move(cur);
        return finishWith(solveOnce(sketch, options), steps, false, {});
    }
    // The ordinary last-resort jump is never allowed to reverse a
    // tangency, including on the first placement of a dimension.
    if (badTangent) {
        SolveResult refused;
        refused.error = "That size would reverse a tangent. The sketch has been left unchanged.";
        return finishWith(std::move(refused), steps, true, std::move(where));
    }
    // 3. No way there that keeps it: where the jump went (turned over, or not solved).
    sketch = std::move(jump);
    return finishWith(solveOnce(sketch, options), steps, jumpTurned, where);
}

} // namespace cc::sketch
