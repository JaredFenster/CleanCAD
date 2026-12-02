// Exact projection onto a sketch plane (core/doc/src/features/ProjectCurves.h): hand-made shapes, no Document.

#include "features/ProjectCurves.h"

#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <GC_MakeArcOfCircle.hxx>
#include <GeomAPI_PointsToBSpline.hxx>
#include <GeomConvert.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_Circle.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <TColgp_Array1OfPnt.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <gp_Ax2.hxx>
#include <gp_Circ.hxx>
#include <gp_Pln.hxx>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>

using namespace cc::doc::features;
using Catch::Approx;

namespace {

constexpr double kPi = 3.14159265358979323846;
const gp_Pln kXY(gp_Ax3(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1), gp_Dir(1, 0, 0)));

ProjectTolerance tolerance()
{
    ProjectTolerance t;
    t.size = 100;
    return t;
}

std::vector<ProjectedCurve> project(const TopoDS_Edge& e, bool keepPoint = false)
{
    std::vector<ProjectedCurve> out;
    projectEdge(e, kXY, tolerance(), "t", out, keepPoint);
    return out;
}

ProjectedCurve line(double x0, double y0, double x1, double y1, const std::string& tag)
{
    ProjectedCurve c;
    c.kind = "line";
    c.points = {{x0, y0}, {x1, y1}};
    c.tag = tag;
    return c;
}

} // namespace

TEST_CASE("a circle seen edge on is the segment it covers")
{
    // In the plane y = 0 (its axis along Y), centre (1, 0, 2), radius 5: from above, x from -4 to 6.
    const TopoDS_Edge e = BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(gp_Pnt(1, 0, 2), gp_Dir(0, 1, 0)), 5)).Edge();
    const auto out = project(e);
    REQUIRE(out.size() == 1);
    CHECK(out[0].kind == "line");
    const double x0 = std::min(out[0].points[0][0], out[0].points[1][0]), x1 = std::max(out[0].points[0][0], out[0].points[1][0]);
    CHECK(x0 == Approx(-4).margin(1e-12));
    CHECK(x1 == Approx(6).margin(1e-12));
    CHECK(std::abs(out[0].points[0][1]) < 1e-12);
}

TEST_CASE("a line seen end on is a point")
{
    const TopoDS_Edge e = BRepBuilderAPI_MakeEdge(gp_Pnt(3, 4, 0), gp_Pnt(3, 4, 9)).Edge();
    CHECK(project(e).empty());
    const auto out = project(e, true);
    REQUIRE(out.size() == 1);
    CHECK(out[0].kind == "point");
    CHECK(out[0].points[0][0] == Approx(3));
    CHECK(out[0].points[0][1] == Approx(4));
}

TEST_CASE("a tilted arc is conics of at most 90 degrees, weights cos(h / 2)")
{
    // 270 degrees of a circle tilted 30 degrees about X.
    const gp_Ax2 ax(gp_Pnt(0, 0, 0), gp_Dir(0, -std::sin(kPi / 6), std::cos(kPi / 6)), gp_Dir(1, 0, 0));
    Handle(Geom_TrimmedCurve) arc = GC_MakeArcOfCircle(gp_Circ(ax, 10), 0.0, 1.5 * kPi, true).Value();
    std::vector<ProjectedCurve> out = project(BRepBuilderAPI_MakeEdge(arc).Edge());
    REQUIRE(out.size() == 1);
    CHECK(out[0].kind == "earc");
    CleanOptions opt;
    opt.merge = false;
    cleanProjection(out, tolerance(), opt);
    REQUIRE(out.size() == 3);
    const double w = std::cos(kPi / 4);
    for (const ProjectedCurve& c : out) {
        CHECK(c.kind == "conic");
        CHECK(c.rho == Approx(w / (1 + w)).margin(1e-12));
        // On the ellipse x^2 / 100 + y^2 / (100 cos^2 30) = 1, all along.
        for (const auto& p : sampleProjected(c, 16))
            CHECK(p[0] * p[0] / 100 + p[1] * p[1] / (100 * std::cos(kPi / 6) * std::cos(kPi / 6)) == Approx(1).margin(1e-12));
    }
}

TEST_CASE("a B-spline that's a circle comes back a circle")
{
    Handle(Geom_Circle) c = new Geom_Circle(gp_Ax2(gp_Pnt(2, 3, 0), gp_Dir(0, 0, 1)), 7);
    Handle(Geom_BSplineCurve) b = GeomConvert::CurveToBSplineCurve(new Geom_TrimmedCurve(c, 0, kPi / 2));
    const auto out = project(BRepBuilderAPI_MakeEdge(b).Edge());
    REQUIRE(out.size() == 1);
    CHECK(out[0].kind == "arc");
    CHECK(out[0].radius == Approx(7).margin(1e-9));
    CHECK(out[0].center[0] == Approx(2).margin(1e-9));
    CHECK(out[0].center[1] == Approx(3).margin(1e-9));
}

TEST_CASE("a free B-spline keeps its poles, knots and weights")
{
    TColgp_Array1OfPnt pts(1, 6);
    for (int i = 1; i <= 6; ++i)
        pts.SetValue(i, gp_Pnt(10.0 * i, (i % 2) ? 3 : -3, 2.0 * i));
    Handle(Geom_BSplineCurve) b = GeomAPI_PointsToBSpline(pts).Curve();
    const auto out = project(BRepBuilderAPI_MakeEdge(b).Edge());
    REQUIRE(out.size() == 1);
    REQUIRE(out[0].kind == "bspline");
    REQUIRE(int(out[0].points.size()) == b->NbPoles());
    for (int i = 1; i <= b->NbPoles(); ++i) {
        CHECK(out[0].points[size_t(i - 1)][0] == Approx(b->Pole(i).X()).margin(1e-12));
        CHECK(out[0].points[size_t(i - 1)][1] == Approx(b->Pole(i).Y()).margin(1e-12));
    }
    CHECK(out[0].degree == b->Degree());
}

TEST_CASE("collinear lines are united, and split only where something else ends")
{
    std::vector<ProjectedCurve> v{line(0, 0, 10, 0, "a"), line(5, 0, 20, 0, "b"), line(20, 0, 30, 0, "c")};
    cleanProjection(v, tolerance(), CleanOptions{});
    REQUIRE(v.size() == 1);
    CHECK(v[0].tag == "a");
    CHECK(std::min(v[0].points[0][0], v[0].points[1][0]) == Approx(0));
    CHECK(std::max(v[0].points[0][0], v[0].points[1][0]) == Approx(30));
    // A line ending where two meet: they stay two.
    std::vector<ProjectedCurve> w{line(0, 0, 20, 0, "a"), line(20, 0, 30, 0, "b"), line(20, 0, 20, 5, "c")};
    cleanProjection(w, tolerance(), CleanOptions{});
    CHECK(w.size() == 3);
}

TEST_CASE("the clean pass doesn't depend on the order it's given")
{
    std::vector<ProjectedCurve> v{line(0, 0, 10, 0, "e:1"), line(10, 0, 10, 10, "e:2"), line(10, 10.0000003, 0, 10, "e:3"),
                                  line(0, 10, 0, 0, "e:4"), line(2, 0, 8, 0, "e:5")};
    std::vector<ProjectedCurve> a = v, b(v.rbegin(), v.rend()), c = v;
    std::swap(c[0], c[3]);
    std::swap(c[1], c[4]);
    for (auto* x : {&a, &b, &c})
        cleanProjection(*x, tolerance(), CleanOptions{});
    auto same = [](const std::vector<ProjectedCurve>& x, const std::vector<ProjectedCurve>& y) {
        if (x.size() != y.size())
            return false;
        for (size_t i = 0; i < x.size(); ++i)
            if (x[i].tag != y[i].tag || x[i].points != y[i].points)
                return false;
        return true;
    };
    CHECK(a.size() == 4);
    CHECK(same(a, b));
    CHECK(same(a, c));
    // The corner that was a hair apart: one point now.
    bool shared = false;
    for (const auto& x : a)
        for (const auto& y : a)
            if (&x != &y && x.points.back() == y.points.front() && x.points.back()[1] > 5 && x.points.back()[0] > 5)
                shared = true;
    CHECK(shared);
}

TEST_CASE("a revolved free-form face's outline comes from the hidden-line algorithm, on its silhouette")
{
    // A vase: a B-spline profile in the XZ plane turned about Z. Seen from the front (along Y), its outline is the
    // profile and its mirror.
    TColgp_Array1OfPnt pts(1, 5);
    const double r[5] = {5, 8, 6, 9, 4};
    for (int i = 1; i <= 5; ++i)
        pts.SetValue(i, gp_Pnt(r[i - 1], 0, 5.0 * (i - 1)));
    Handle(Geom_BSplineCurve) prof = GeomAPI_PointsToBSpline(pts).Curve();
    const TopoDS_Shape vase = BRepPrimAPI_MakeRevol(BRepBuilderAPI_MakeEdge(prof).Edge(), gp_Ax1(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1))).Shape();
    std::vector<TopoDS_Face> faces;
    for (TopExp_Explorer ex(vase, TopAbs_FACE); ex.More(); ex.Next())
        faces.push_back(TopoDS::Face(ex.Current()));
    REQUIRE(!faces.empty());
    const gp_Pln front(gp_Ax3(gp_Pnt(0, -50, 0), gp_Dir(0, 1, 0), gp_Dir(1, 0, 0)));
    CHECK(!hasAnalyticSilhouette(faces[0], front));
    std::vector<ProjectedCurve> out;
    projectOutlines(faces, front, tolerance(), "h", out);
    REQUIRE(!out.empty());
    // Each point on the profile (or its mirror): |x| is the profile's radius at that height.
    int checked = 0;
    for (const ProjectedCurve& c : out)
        for (const auto& p : sampleProjected(c, 8)) {
            const double z = std::abs(p[1]);
            if (z < 0.5 || z > 19.5)
                continue;
            // The profile's radius at height z (it rises monotonically: bisect its parameter).
            double lo = prof->FirstParameter(), hi = prof->LastParameter();
            for (int it = 0; it < 80; ++it) {
                const double m = 0.5 * (lo + hi);
                (prof->Value(m).Z() < z ? lo : hi) = m;
            }
            CHECK(std::abs(p[0]) == Approx(prof->Value(lo).X()).margin(1e-3));
            ++checked;
        }
    std::string what;
    for (const ProjectedCurve& c : out)
        what += c.kind + "(" + std::to_string(c.points.size()) + ") ";
    INFO(what);
    CHECK(checked > 10);
}
