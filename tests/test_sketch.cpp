#include "cc/sketch/Solver.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <string>

using namespace cc::sketch;
using Catch::Approx;

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Builder {
    Sketch s;
    int n = 0;

    std::string pt(double x, double y)
    {
        const std::string id = "p" + std::to_string(++n);
        s.points.push_back({id, x, y, false});
        s.reindex();
        return id;
    }
    std::string line(const std::string& a, const std::string& b)
    {
        Curve c;
        c.id = "c" + std::to_string(++n);
        c.type = CurveType::Line;
        c.a = a;
        c.b = b;
        s.curves.push_back(c);
        s.reindex();
        return c.id;
    }
    std::string circle(const std::string& center, double r)
    {
        Curve c;
        c.id = "c" + std::to_string(++n);
        c.type = CurveType::Circle;
        c.center = center;
        c.radius = r;
        s.curves.push_back(c);
        s.reindex();
        return c.id;
    }
    std::string arc(const std::string& center, const std::string& a, const std::string& b)
    {
        Curve c;
        c.id = "c" + std::to_string(++n);
        c.type = CurveType::Arc;
        c.center = center;
        c.a = a;
        c.b = b;
        s.curves.push_back(c);
        s.reindex();
        return c.id;
    }
    std::string con(ConstraintType t, std::vector<std::string> refs)
    {
        const std::string id = "k" + std::to_string(++n);
        s.constraints.push_back({id, t, std::move(refs), 0});
        return id;
    }
    std::string dim(DimensionType t, std::vector<std::string> refs, double v, Orientation o = Orientation::Aligned)
    {
        Dimension d;
        d.id = "k" + std::to_string(++n);
        d.type = t;
        d.refs = std::move(refs);
        d.value = v;
        d.orient = o;
        s.dimensions.push_back(d);
        return d.id;
    }
    double x(const std::string& id) const { return s.point(id)->x; }
    double y(const std::string& id) const { return s.point(id)->y; }

    // A w x h rectangle from the origin, drawn a little off.
    struct Rect {
        std::string p[4], l[4];
    };
    Rect rect(double w, double h, bool dims = true)
    {
        Rect r;
        r.p[0] = pt(0.3, -0.2);
        r.p[1] = pt(w * 0.9, 0.4);
        r.p[2] = pt(w * 1.1, h * 0.8);
        r.p[3] = pt(-0.5, h * 1.2);
        for (int i = 0; i < 4; ++i)
            r.l[i] = line(r.p[i], r.p[(i + 1) % 4]);
        con(ConstraintType::Horizontal, {r.l[0]});
        con(ConstraintType::Horizontal, {r.l[2]});
        con(ConstraintType::Vertical, {r.l[1]});
        con(ConstraintType::Vertical, {r.l[3]});
        con(ConstraintType::Coincident, {r.p[0], kOrigin});
        if (dims) {
            dim(DimensionType::Distance, {r.l[0]}, w);
            dim(DimensionType::Distance, {r.l[1]}, h);
        }
        return r;
    }
};

bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

} // namespace

TEST_CASE("a dimensioned rectangle at the origin is fully constrained")
{
    Builder b;
    const auto r = b.rect(40, 24);
    const SolveResult res = solve(b.s);
    INFO(res.error);
    REQUIRE(res.ok);
    CHECK(res.dof == 0);
    CHECK(res.freePoints.empty());
    CHECK(res.freeCurves.empty());
    CHECK(res.redundant.empty());
    CHECK(b.x(r.p[0]) == Approx(0).margin(1e-9));
    CHECK(b.y(r.p[0]) == Approx(0).margin(1e-9));
    CHECK(b.x(r.p[2]) == Approx(40));
    CHECK(b.y(r.p[2]) == Approx(24));

    // A new value: everything follows.
    b.s.dimensions[0].value = 60;
    REQUIRE(solve(b.s).ok);
    CHECK(b.x(r.p[1]) == Approx(60));
    CHECK(b.x(r.p[2]) == Approx(60));
}

TEST_CASE("free geometry stays put and reports its freedom")
{
    Builder b;
    const auto a = b.pt(3, 4), e = b.pt(10, 6);
    const auto l = b.line(a, e);
    SolveResult res = solve(b.s);
    REQUIRE(res.ok);
    CHECK(res.dof == 4);
    CHECK(has(res.freePoints, a));
    CHECK(has(res.freeCurves, l));
    CHECK(b.x(a) == 3);
    CHECK(b.y(e) == 6);

    // Without dimensions, a rectangle has 2 degrees of freedom (width and height), and it keeps
    // its drawn size while the constraints straighten it.
    Builder c;
    const auto r = c.rect(30, 20, false);
    res = solve(c.s);
    REQUIRE(res.ok);
    CHECK(res.dof == 2);
    CHECK(c.y(r.p[1]) == Approx(0).margin(1e-9));
    CHECK(c.x(r.p[2]) == Approx(c.x(r.p[1])));
    CHECK(c.x(r.p[1]) > 25);
    CHECK(c.x(r.p[1]) < 35);
}

TEST_CASE("redundant and conflicting constraints are reported, the newest first")
{
    Builder b;
    const auto r = b.rect(40, 24);
    // A fifth horizontal: the rectangle's top is horizontal already, through the others.
    const auto extra = b.con(ConstraintType::Parallel, {r.l[0], r.l[2]});
    SolveOptions o;
    o.checkLast = {extra};
    SolveResult res = solve(b.s, o);
    REQUIRE(res.ok);
    CHECK(res.redundant == std::vector<std::string>{extra});

    // A second length for the bottom that disagrees: it can't hold.
    const auto clash = b.dim(DimensionType::Distance, {r.p[0], r.p[1]}, 50);
    o.checkLast = {clash};
    res = solve(b.s, o);
    CHECK_FALSE(res.ok);
    CHECK(has(res.redundant, clash));

    // Coincident twice: the second is redundant.
    Builder c;
    const auto p = c.pt(1, 1), q = c.pt(1.2, 1);
    c.con(ConstraintType::Coincident, {p, q});
    const auto again = c.con(ConstraintType::Coincident, {q, p});
    res = solve(c.s);
    CHECK(res.redundant == std::vector<std::string>{again});
    CHECK(c.x(p) == Approx(c.x(q)));
}

TEST_CASE("a slot: lines tangent to arcs at shared ends")
{
    // Two parallel lines joined by two half circles, all tangent, drawn roughly.
    Builder b;
    const auto a0 = b.pt(0, -5), a1 = b.pt(30, -4.5), a2 = b.pt(31, 5), a3 = b.pt(-1, 4.5);
    const auto c0 = b.pt(30, 0), c1 = b.pt(0, 0.2);
    const auto bottom = b.line(a0, a1);
    const auto right = b.arc(c0, a1, a2);
    const auto top = b.line(a2, a3);
    const auto left = b.arc(c1, a3, a0);
    b.con(ConstraintType::Tangent, {bottom, right});
    b.con(ConstraintType::Tangent, {right, top});
    b.con(ConstraintType::Tangent, {top, left});
    b.con(ConstraintType::Tangent, {left, bottom});
    b.con(ConstraintType::Horizontal, {bottom});
    b.con(ConstraintType::Equal, {left, right});   // as Fusion's slot tool adds
    b.con(ConstraintType::Coincident, {c1, kOrigin});
    b.dim(DimensionType::Distance, {c1, c0}, 40);
    b.dim(DimensionType::Radius, {right}, 6);
    const SolveResult res = solve(b.s);
    INFO(res.error);
    REQUIRE(res.ok);
    CHECK(res.dof == 0);
    CHECK(res.redundant.empty());
    // Tangent: each line is a radius away from the arc centres; the left radius follows.
    CHECK(b.y(a0) == Approx(-6));
    CHECK(b.y(a2) == Approx(6));
    CHECK(b.x(a1) == Approx(40));
    CHECK(arcShape(b.s, *b.s.curve(left)).r == Approx(6));
}

TEST_CASE("angles, symmetry, midpoints, equal and concentric")
{
    Builder b;
    const auto o = b.pt(0.2, 0.1), e1 = b.pt(20, 0.5), e2 = b.pt(15, 9);
    const auto l1 = b.line(o, e1), l2 = b.line(o, e2);
    b.con(ConstraintType::Coincident, {o, kOrigin});
    b.con(ConstraintType::Horizontal, {l1});
    b.dim(DimensionType::Angle, {l1, l2}, 30 * kPi / 180);
    b.con(ConstraintType::Equal, {l1, l2});
    b.dim(DimensionType::Distance, {l1}, 20);
    SolveResult res = solve(b.s);
    REQUIRE(res.ok);
    CHECK(res.dof == 0);
    CHECK(b.x(e2) == Approx(20 * std::cos(kPi / 6)));
    CHECK(b.y(e2) == Approx(10));

    // Points symmetric about the y axis, one at a midpoint of a line.
    Builder c;
    const auto p = c.pt(-7, 3), q = c.pt(6, 3.5), m = c.pt(1, 1);
    const auto l = c.line(p, q);
    c.con(ConstraintType::Symmetric, {p, q, kAxisY});
    c.con(ConstraintType::Midpoint, {m, l});
    res = solve(c.s);
    REQUIRE(res.ok);
    CHECK(c.x(p) == Approx(-c.x(q)));
    CHECK(c.y(p) == Approx(c.y(q)));
    CHECK(c.x(m) == Approx(0).margin(1e-9));

    // Concentric circles share a centre; equal radii follow a dimension.
    Builder d;
    const auto k1 = d.pt(1, 1), k2 = d.pt(1.5, 0.8);
    const auto ca = d.circle(k1, 3), cb = d.circle(k2, 5);
    d.con(ConstraintType::Concentric, {ca, cb});
    d.dim(DimensionType::Diameter, {ca}, 10);
    d.con(ConstraintType::Equal, {ca, cb});
    res = solve(d.s);
    REQUIRE(res.ok);
    CHECK(d.x(k1) == Approx(d.x(k2)));
    CHECK(d.s.curve(cb)->radius == Approx(5));
    CHECK(res.dof == 2);   // the shared centre
}

TEST_CASE("tangent circles keep their side; a line tangent to a circle")
{
    Builder b;
    const auto c1 = b.pt(0, 0), c2 = b.pt(9, 0);
    const auto a = b.circle(c1, 4), d = b.circle(c2, 4);
    b.con(ConstraintType::Fix, {c1});
    b.con(ConstraintType::Tangent, {a, d});
    b.dim(DimensionType::Radius, {a}, 4);
    b.dim(DimensionType::Radius, {d}, 6);
    SolveResult res = solve(b.s);
    REQUIRE(res.ok);
    CHECK(b.s.constraints[1].flip == 1);   // outside: they were nearly touching outside
    CHECK(std::hypot(b.x(c2), b.y(c2)) == Approx(10));

    Builder l;
    const auto e0 = l.pt(-10, 7), e1 = l.pt(10, 6), cc = l.pt(0, 0);
    const auto line = l.line(e0, e1), circ = l.circle(cc, 5);
    l.con(ConstraintType::Tangent, {line, circ});
    l.con(ConstraintType::Horizontal, {line});
    l.con(ConstraintType::Fix, {circ});
    res = solve(l.s);
    REQUIRE(res.ok);
    CHECK(l.y(e0) == Approx(5));
}

TEST_CASE("dragging past a tangent contact cannot reverse the segment")
{
    Builder b;
    const auto a = b.pt(0, 5), p = b.pt(12, 5), centre = b.pt(0, 0);
    const auto line = b.line(a, p), circle = b.circle(centre, 5);
    b.con(ConstraintType::Fix, {circle});
    b.con(ConstraintType::Fix, {a});
    b.con(ConstraintType::Tangent, {line, circle});
    REQUIRE(solve(b.s).ok);
    SolveOptions options;
    options.drag = {{p, 9, 12}};
    REQUIRE(solve(b.s, options).ok);
    CHECK(b.x(p) == Approx(9).margin(1e-7));
    CHECK(b.y(p) == Approx(5).margin(1e-7));
    options.drag = {{p, -20, 5}};
    for (int frame = 0; frame < 5; ++frame) {
        REQUIRE(solve(b.s, options).ok);
        CHECK(b.x(p) > 0);
        CHECK(b.y(p) == Approx(5).margin(1e-6));
    }
    options.drag = {{p, 18, 5}};
    REQUIRE(solve(b.s, options).ok);
    CHECK(b.x(p) == Approx(18).margin(1e-4));
}

TEST_CASE("a diameter constrains an oblique corner without shortening its centerline")
{
    Builder b;
    const auto guide = b.line(b.pt(0, 0), b.pt(3, 4));
    const auto low = b.pt(-21, -28), high = b.pt(21, 28), mid = b.pt(0, 0);
    const auto axis = b.line(low, high);
    b.s.curves.back().centerline = true;
    const auto top = b.pt(11, -2), corner = b.pt(5, -10), side = b.line(top, corner);
    b.con(ConstraintType::Fix, {guide});
    b.con(ConstraintType::Fix, {mid});
    b.con(ConstraintType::Midpoint, {mid, axis});
    b.con(ConstraintType::Parallel, {axis, guide});
    b.con(ConstraintType::Parallel, {side, axis});
    b.dim(DimensionType::Distance, {side, axis}, 20);
    b.s.dimensions.back().doubled = true;
    REQUIRE(solve(b.s).ok);
    SolveOptions opts;
    // The cursor wobbles across the track, including a purely lateral pull.
    for (double along : {4., -3., -3., 1., 0.}) {
        opts.drag = {{corner, 5 + .6 * along + 1.6, -10 + .8 * along - 1.2}};
        REQUIRE(solve(b.s, opts).ok);
        CHECK(b.x(corner) == Approx(5 + .6 * along).margin(1e-7));
        CHECK(b.y(corner) == Approx(-10 + .8 * along).margin(1e-7));
        CHECK(b.x(top) == Approx(11).margin(1e-7));
        CHECK(b.y(top) == Approx(-2).margin(1e-7));
        CHECK(b.x(high) == Approx(21).margin(1e-7));
        CHECK(b.y(high) == Approx(28).margin(1e-7));
    }
}

TEST_CASE("a free drag holds the cursor exactly and is stable at rest")
{
    Builder b;
    const auto a = b.pt(0, 0), p = b.pt(10, 0);
    const auto line = b.line(a, p);
    b.con(ConstraintType::Horizontal, {line});
    b.dim(DimensionType::Distance, {line}, 10);
    REQUIRE(solve(b.s).ok);
    SolveOptions options;
    options.drag = {{p, 14, 8}};
    for (int frame = 0; frame < 5; ++frame) {
        REQUIRE(solve(b.s, options).ok);
        CHECK(b.x(p) == Approx(14).margin(1e-8));
        CHECK(b.y(p) == Approx(8).margin(1e-8));
        CHECK(b.x(a) == Approx(4).margin(1e-8));
        CHECK(b.y(a) == Approx(8).margin(1e-8));
    }
}

TEST_CASE("dragging moves the dragged point as far as the constraints allow")
{
    Builder b;
    const auto a = b.pt(0, 0), e = b.pt(10, 0);
    const auto l = b.line(a, e);
    b.con(ConstraintType::Fix, {a});
    b.con(ConstraintType::Horizontal, {l});
    SolveOptions o;
    o.drag = {{e, 25, 7}};
    const SolveResult res = solve(b.s, o);
    REQUIRE(res.ok);
    CHECK(b.x(e) == Approx(25));
    CHECK(b.y(e) == Approx(0).margin(1e-9));   // the horizontal holds
    CHECK(b.x(a) == 0);

    // A length-dimensioned line pivots about its fixed end towards the cursor.
    Builder c;
    const auto p = c.pt(0, 0), q = c.pt(10, 0);
    const auto m = c.line(p, q);
    c.con(ConstraintType::Fix, {p});
    c.dim(DimensionType::Distance, {m}, 10);
    o.drag = {{q, 0, 30}};
    for (int step = 0; step < 4; ++step)   // a few frames of a drag
        REQUIRE(solve(c.s, o).ok);
    CHECK(c.x(q) == Approx(0).margin(1e-6));
    CHECK(c.y(q) == Approx(10));
}

TEST_CASE("a translated selection shares the motion allowed by external constraints")
{
    Builder b;
    const auto a = b.pt(2, 3), e = b.pt(12, 3), centre = b.pt(12, 8), end = b.pt(17, 8);
    const auto line = b.line(a, e);
    const auto arc = b.arc(centre, e, end);
    const auto circle = b.circle(b.pt(5, 8), 2);
    const auto other = b.pt(17, 8);
    b.con(ConstraintType::Tangent, {line, arc});
    b.con(ConstraintType::Coincident, {end, other});
    b.con(ConstraintType::Horizontal, {a, b.pt(-5, 3)});
    b.con(ConstraintType::Fix, {b.s.points.back().id});
    REQUIRE(solve(b.s).ok);
    SolveOptions o;
    o.translateTogether = true;
    o.fixedRadii = {circle};
    const auto ctr = b.s.curve(circle)->center;
    o.drag = {{a, 11, 10}, {e, 21, 10}, {centre, 21, 15}, {end, 26, 15}, {ctr, 14, 15}};
    REQUIRE(solve(b.s, o).ok);
    CHECK(b.x(a) == Approx(11).margin(1e-6));
    CHECK(b.y(a) == Approx(3).margin(1e-6));
    CHECK(b.x(e) - b.x(a) == Approx(10));
    CHECK(b.y(centre) - b.y(a) == Approx(5));
    CHECK(b.x(other) == Approx(26).margin(1e-6));
    CHECK(b.y(other) == Approx(8).margin(1e-6));
    CHECK(b.x(ctr) == Approx(14).margin(1e-6));
    CHECK(b.s.curve(circle)->radius == Approx(2));
    b.con(ConstraintType::Fix, {other});
    o.drag = {{a, 22, 3}, {e, 32, 3}, {end, 37, 8}};
    REQUIRE(solve(b.s, o).ok);
    CHECK(b.x(a) == Approx(11).margin(1e-6));
    CHECK(b.x(e) == Approx(21).margin(1e-6));
}

TEST_CASE("outer tangent distances drive the far side of an arc")
{
    for (int target = 0; target < 3; ++target) {
        Builder b;
        const auto center = b.pt(20, 0);
        const auto arc = b.arc(center, b.pt(25, 0), b.pt(20, 5));
        b.dim(DimensionType::Radius, {arc}, 5);
        const auto p = b.pt(0, 0);
        const auto ref = target == 0 ? p : target == 1 ? b.line(p, b.pt(0, 20)) : b.circle(p, 3);
        b.con(ConstraintType::Fix, {ref});
        b.con(ConstraintType::Horizontal, {center, p});
        b.dim(DimensionType::Distance, {ref, arc}, 32);
        auto& d = b.s.dimensions.back();
        d.edge = 2;
        CHECK(measure(b.s, d) == Approx(target == 2 ? 12 : 15));
        d.side = Dimension::OutsideSpan;
        CHECK(measure(b.s, d) == Approx(target == 2 ? 28 : 25));
        REQUIRE(solve(b.s).ok);
        CHECK(b.x(center) == Approx(target == 2 ? 24 : 27).margin(1e-6));
        CHECK(measure(b.s, b.s.dimensions.back()) == Approx(32));
    }
}

TEST_CASE("a big sketch solves fast")
{
    // 100 rectangles (800 coordinates), each chained to the last by a distance.
    Builder b;
    std::string prev;
    for (int i = 0; i < 100; ++i) {
        const double x0 = i * 15.0;
        Builder::Rect r;
        r.p[0] = b.pt(x0 + 0.3, 0.2);
        r.p[1] = b.pt(x0 + 9.7, -0.3);
        r.p[2] = b.pt(x0 + 10.4, 5.2);
        r.p[3] = b.pt(x0 - 0.2, 4.8);
        for (int k = 0; k < 4; ++k)
            r.l[k] = b.line(r.p[k], r.p[(k + 1) % 4]);
        b.con(ConstraintType::Horizontal, {r.l[0]});
        b.con(ConstraintType::Horizontal, {r.l[2]});
        b.con(ConstraintType::Vertical, {r.l[1]});
        b.con(ConstraintType::Vertical, {r.l[3]});
        b.dim(DimensionType::Distance, {r.l[0]}, 10);
        b.dim(DimensionType::Distance, {r.l[1]}, 5);
        if (prev.empty())
            b.con(ConstraintType::Coincident, {r.p[0], kOrigin});
        else {
            b.dim(DimensionType::Distance, {prev, r.p[0]}, 5, Orientation::Horizontal);
            b.con(ConstraintType::Horizontal, {prev, r.p[0]});
        }
        prev = r.p[1];
    }
    const SolveResult res = solve(b.s);
    REQUIRE(res.ok);
    CHECK(res.dof == 0);
    CHECK(b.x(prev) == Approx(99 * 15.0 + 10));
    INFO("solve took " << res.ms << " ms");
    CHECK(res.ms < 500);
}

TEST_CASE("spline maths: interpolation, conics, and curvature continuity checked numerically")
{
    // Through every fit point, with and without end derivatives.
    const std::vector<std::array<double, 2>> q = {{0, 0}, {10, 5}, {20, -3}, {30, 4}, {42, 0}};
    for (bool ends : {false, true}) {
        const std::array<double, 2> d0{30, 0}, d1{0, -30};
        const BSpline2 b = ends ? interpolate(q, &d0, &d1) : interpolate(q);
        for (const auto& p : q) {
            double best = 1e9;
            for (int i = 0; i <= 4000; ++i) {
                const auto c = b.at(i / 4000.0);
                best = std::min(best, std::hypot(c[0] - p[0], c[1] - p[1]));
            }
            CHECK(best < 2e-2);
        }
        if (ends) {   // the start derivative, by a finite difference
            const auto a = b.at(0), c = b.at(1e-6);
            CHECK((c[0] - a[0]) / 1e-6 == Approx(30).epsilon(1e-3));
            CHECK((c[1] - a[1]) / 1e-6 == Approx(0).margin(1e-2));
        }
    }

    // rho 0.5: a parabola, its middle at (A + 2M + B) / 4.
    Builder b;
    const auto A = b.pt(0, 0), M = b.pt(10, 10), B = b.pt(20, 0);
    Curve cn;
    cn.id = "cn";
    cn.type = CurveType::Conic;
    cn.a = A;
    cn.b = B;
    cn.apex = M;
    cn.rho = 0.5;
    b.s.curves.push_back(cn);
    b.s.reindex();
    const auto mid = splineShape(b.s, *b.s.curve("cn")).at(0.5);
    CHECK(mid[0] == Approx(10));
    CHECK(mid[1] == Approx(5));

    // An arc and a spline joined G2: the spline's curvature at the joint is the arc's 1 / R.
    Builder g;
    const auto c = g.pt(0, 0), s0 = g.pt(10, 0), e0 = g.pt(0, 10);
    const auto arc = g.arc(c, s0, e0);
    g.con(ConstraintType::Fix, {arc});
    std::vector<std::string> poles = {e0, g.pt(-5, 10), g.pt(-10, 8), g.pt(-15, 3)};
    Curve sp;
    sp.id = "sp";
    sp.type = CurveType::Spline;
    sp.poles = poles;
    sp.a = poles.front();
    sp.b = poles.back();
    g.s.curves.push_back(sp);
    g.s.reindex();
    g.con(ConstraintType::Curvature, {arc, "sp"});
    const SolveResult res = solve(g.s);
    INFO(res.error);
    REQUIRE(res.ok);
    const BSpline2 shape = splineShape(g.s, *g.s.curve("sp"));
    const double h = 1e-4;
    const auto p0 = shape.at(0), p1 = shape.at(h), p2 = shape.at(2 * h);
    const double dx = (p1[0] - p0[0]) / h, dy = (p1[1] - p0[1]) / h;
    const double ddx = (p2[0] - 2 * p1[0] + p0[0]) / (h * h), ddy = (p2[1] - 2 * p1[1] + p0[1]) / (h * h);
    const double kappa = (dx * ddy - dy * ddx) / std::pow(dx * dx + dy * dy, 1.5);
    CHECK(kappa == Approx(0.1).epsilon(1e-2));   // continuing round the circle the same way
    CHECK(std::abs(dy / dx) < 1e-3);   // leaving horizontally, as the arc does at its end (forward difference: O(h))
}

TEST_CASE("orientation: a triangle and its mirror image differ, corner by corner")
{
    Builder b;
    const auto a = b.pt(0, 0), p = b.pt(40, 0), c = b.pt(20, 22);
    b.line(a, p);
    b.line(p, c);
    b.line(c, a);
    const auto up = orientation(b.s);
    REQUIRE(!up.empty());
    b.s.point(c)->y = -22;   // mirrored about AB
    const auto down = orientation(b.s);
    int differ = 0;
    for (const auto& [k, sign] : up)
        if (auto it = down.find(k); it != down.end() && it->second != sign)
            ++differ;
    CHECK(differ == int(up.size()));
}

TEST_CASE("continuation: a flat triangle made tall keeps its apex on its side, and says how far it moved")
{
    Builder b;
    const auto a = b.pt(0, 0), p = b.pt(40, 0), c = b.pt(20, 1);
    const auto ab = b.line(a, p), pc = b.line(p, c), ca = b.line(c, a);
    b.con(ConstraintType::Coincident, {a, kOrigin});
    b.con(ConstraintType::Horizontal, {ab});
    b.dim(DimensionType::Distance, {ab}, 40);
    const auto d1 = b.dim(DimensionType::Distance, {pc}, std::hypot(20, 1));
    const auto d2 = b.dim(DimensionType::Distance, {ca}, std::hypot(20, 1));
    REQUIRE(solve(b.s).ok);
    for (auto& d : b.s.dimensions)
        if (d.id == d1 || d.id == d2)
            d.value = 100;
    SolveOptions o;
    o.continuation = true;
    const SolveResult r = solve(b.s, o);
    REQUIRE(r.ok);
    CHECK(!r.flipped);
    CHECK(b.y(c) > 0);
    CHECK(b.y(c) == Approx(std::sqrt(100.0 * 100 - 400)));
    CHECK(r.moved == Approx(b.y(c) - 1).epsilon(1e-6));
    CHECK(r.extent > 40);
}

TEST_CASE("curve length: a missing spline control point is reported without dereferencing it")
{
    Builder b;
    const auto a = b.pt(0, 0), z = b.pt(10, 0);
    const auto line = b.line(a, z);
    Curve spline;
    spline.id = "bad_spline";
    spline.type = CurveType::Spline;
    spline.a = a;
    spline.b = z;
    spline.poles = {a, "missing_point", z};
    b.s.curves.push_back(spline);
    b.s.reindex();
    b.con(ConstraintType::EqualLength, {line, spline.id});
    const auto result = solve(b.s);
    CHECK_FALSE(result.ok);
    CHECK(result.error.find("missing_point") != std::string::npos);
}
