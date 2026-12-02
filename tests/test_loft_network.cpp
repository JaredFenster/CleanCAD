#include "features/LoftNetwork.h"
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <GC_MakeArcOfCircle.hxx>
#include <GeomAPI_Interpolate.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_Circle.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <TColgp_HArray1OfPnt.hxx>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

using cc::doc::features::loftNetwork;
namespace {
constexpr double pi = 3.14159265358979323846;
TopoDS_Wire arc(double x, double z, bool split = false)
{
    auto curve = GC_MakeArcOfCircle(gp_Pnt(x - 5, 0, z), gp_Pnt(x, 5, z), gp_Pnt(x + 5, 0, z)).Value();
    BRepBuilderAPI_MakeWire wire;
    const double a = curve->FirstParameter(), b = curve->LastParameter();
    if (split) {
        const double c = a + (b - a) * 0.31;
        wire.Add(BRepBuilderAPI_MakeEdge(curve, a, c));
        wire.Add(BRepBuilderAPI_MakeEdge(curve, c, b));
    } else
        wire.Add(BRepBuilderAPI_MakeEdge(curve));
    return wire.Wire();
}
TopoDS_Wire rail(double x, bool split = false)
{
    auto points = new TColgp_HArray1OfPnt(1, 3);
    points->SetValue(1, {x, 0, 0});
    points->SetValue(2, {x + 3, 0, 10});
    points->SetValue(3, {x, 0, 20});
    GeomAPI_Interpolate interpolation(points, false, 1e-8);
    interpolation.Perform();
    auto c = interpolation.Curve();
    BRepBuilderAPI_MakeWire wire;
    if (split) {
        double t = c->FirstParameter() + (c->LastParameter() - c->FirstParameter()) * 0.37;
        wire.Add(BRepBuilderAPI_MakeEdge(c, c->FirstParameter(), t));
        wire.Add(BRepBuilderAPI_MakeEdge(c, t, c->LastParameter()));
    } else
        wire.Add(BRepBuilderAPI_MakeEdge(c));
    return wire.Wire();
}
auto bentTube(bool split = false, bool middle = false)
{
    std::vector<TopoDS_Wire> sections{arc(0, 0, split)};
    std::vector<std::vector<gp_Pnt>> crossings{{{-5, 0, 0}, {5, 0, 0}}};
    if (middle) {
        sections.push_back(arc(3, 10, split));
        crossings.push_back({{-2, 0, 10}, {8, 0, 10}});
    }
    sections.push_back(arc(0, 20, split));
    crossings.push_back({{-5, 0, 20}, {5, 0, 20}});
    return loftNetwork(sections, {rail(-5, split), rail(5, split)}, crossings, false, 0.005);
}
} // namespace

TEST_CASE("guided network preserves circular sections through a translated bend", "[loft-network]")
{
    for (bool middle : {false, true}) {
        auto result = bentTube(false, middle);
        REQUIRE(result.error < 0.005);
        REQUIRE(result.surface->Continuity() >= GeomAbs_C1);
        for (int j = 1; j < 20; ++j) {
            double v = j / 20.0;
            auto a = result.surface->Value(0, v), b = result.surface->Value(1, v);
            gp_Pnt center((a.X() + b.X()) / 2, 0, (a.Z() + b.Z()) / 2);
            for (int i = 1; i < 20; ++i) {
                auto p = result.surface->Value(i / 20.0, v);
                REQUIRE(std::abs(p.Z() - center.Z()) < 0.002);
                REQUIRE(std::abs(p.Distance(center) - 5) < 0.002);
            }
        }
    }
}

TEST_CASE("guided network is invariant under splitting tangent curve edges", "[loft-network]")
{
    auto a = bentTube(), b = bentTube(true);
    for (int i = 0; i <= 30; ++i)
        for (int j = 0; j <= 30; ++j)
            REQUIRE(a.surface->Value(i / 30.0, j / 30.0).Distance(b.surface->Value(i / 30.0, j / 30.0)) < 0.002);
}

TEST_CASE("guided network derivatives agree across an intermediate section", "[loft-network]")
{
    auto result = bentTube(false, true);
    for (int i = 1; i < 20; ++i) {
        gp_Pnt a, b;
        gp_Vec au, av, bu, bv;
        result.surface->D1(i / 20.0, result.sections[1] - 1e-7, a, au, av);
        result.surface->D1(i / 20.0, result.sections[1] + 1e-7, b, bu, bv);
        REQUIRE(au.Crossed(av).Angle(bu.Crossed(bv)) < 1e-5);
        REQUIRE((av - bv).Magnitude() < 1e-4);
    }
}

TEST_CASE("closed guided network has a smooth periodic seam", "[loft-network]")
{
    std::vector<TopoDS_Wire> sections;
    std::vector<std::vector<gp_Pnt>> crossings;
    for (double z : {0.0, 20.0}) {
        Handle(Geom_Circle) c = new Geom_Circle(gp_Ax2(gp_Pnt(0, 0, z), gp_Dir(0, 0, 1)), 5);
        sections.push_back(BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(c)));
        crossings.push_back({{5, 0, z}, {-5, 0, z}});
    }
    auto result = loftNetwork(sections, {rail(5), rail(-5)}, crossings, true, 0.005);
    for (int j = 0; j <= 20; ++j) {
        gp_Pnt a, b;
        gp_Vec au, av, bu, bv;
        result.surface->D1(0, j / 20.0, a, au, av);
        result.surface->D1(1, j / 20.0, b, bu, bv);
        REQUIRE(a.Distance(b) < 1e-7);
        REQUIRE((au - bu).Magnitude() < 1e-6);
        REQUIRE((av - bv).Magnitude() < 1e-6);
    }
}
