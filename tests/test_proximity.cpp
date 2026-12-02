// cc/kernel/Proximity.h: distances between triangle / segment sets placed anywhere, what's inside, the volume two share.
#include "cc/kernel/Proximity.h"

#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <gp_Ax1.hxx>
#include <gp_Trsf.hxx>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace cc::kernel;
using Catch::Approx;

namespace {

gp_Trsf moved(double x, double y, double z)
{
    gp_Trsf t;
    t.SetTranslation(gp_Vec(x, y, z));
    return t;
}

} // namespace

TEST_CASE("proximity: boxes apart, touching, crossing, one inside another", "[proximity]")
{
    const auto box = ProxSet::ofShape(BRepPrimAPI_MakeBox(10, 10, 10).Shape());
    const auto small = ProxSet::ofShape(BRepPrimAPI_MakeBox(2, 2, 2).Shape());
    REQUIRE(box->closed());
    REQUIRE(box->brep());
    const gp_Trsf id;

    // 5 mm apart along X, the second placed by a transform.
    ProxResult r = proxClosest(*box, id, *box, moved(15, 0, 0));
    REQUIRE(r.found());
    CHECK(r.distance == Approx(5).margin(1e-9));
    CHECK(r.a[0] == Approx(10).margin(1e-9));
    CHECK(r.b[0] == Approx(15).margin(1e-9));
    // Nothing within 4 mm.
    CHECK_FALSE(proxClosest(*box, id, *box, moved(15, 0, 0), 4).found());

    // Turned 90 degrees about Z round a point far off: the same distance.
    gp_Trsf turn;
    turn.SetRotation(gp_Ax1(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1)), M_PI / 2);
    gp_Trsf there = moved(35, 0, 0);
    there.Multiply(turn);   // the box spans x 25..35 there
    CHECK(proxClosest(*box, id, *box, there).distance == Approx(15).margin(1e-9));

    // Touching faces: 0; crossing: 0.
    CHECK(proxClosest(*box, id, *box, moved(10, 0, 0)).distance == Approx(0).margin(1e-9));
    CHECK(proxClosest(*box, id, *box, moved(5, 2, 1)).distance == Approx(0).margin(1e-9));

    // The small box inside the big one: its surface apart, a point of it inside.
    const ProxResult in = proxClosest(*box, id, *small, moved(4, 4, 4));
    CHECK(in.distance == Approx(4).margin(1e-9));
    CHECK(box->inside({5, 5, 5}));
    CHECK_FALSE(box->inside({15, 5, 5}));

    // Shared volume from the triangles: two boxes overlapping 5 x 8 x 9 (faces flush and not), and the small one inside.
    // (triangles cut where they cross down to a fixed depth: within 0.1 %)
    CHECK(proxOverlapVolume(*box, id, *box, moved(5, 2, 1), 0.01) == Approx(5 * 8 * 9).epsilon(1e-3));
    CHECK(proxOverlapVolume(*box, id, *box, moved(5, 0, 0), 0.01) == Approx(5 * 10 * 10).epsilon(1e-6));
    CHECK(proxOverlapVolume(*box, id, *small, moved(4, 4, 4), 0.01) == Approx(8).epsilon(1e-6));
    CHECK(proxOverlapVolume(*box, id, *box, moved(10, 0, 0), 0.01) == Approx(0).margin(1e-6));   // touching only
}

TEST_CASE("proximity: a polyline tube by a cylinder", "[proximity]")
{
    const auto cyl = ProxSet::ofShape(BRepPrimAPI_MakeCylinder(5, 20).Shape());
    // A line 3 mm off the round side, parallel to the axis: 3 mm from the true face, the triangles within the margin of it.
    const auto line = ProxSet::ofPolyline({{8, 0, -5}, {8, 0, 25}}, 0.5);
    const gp_Trsf id;
    const ProxResult r = proxClosest(*cyl, id, *line, id);
    REQUIRE(r.found());
    CHECK(std::abs(r.distance - 3) <= cyl->margin() + 1e-9);
    CHECK(line->radius() == 0.5);
    // Through it: crossing.
    const auto through = ProxSet::ofPolyline({{0, 0, -5}, {0, 0, 25}});
    CHECK(proxClosest(*cyl, id, *through, id).distance == Approx(0).margin(1e-12));
    // Only the segments near: proxNear.
    CHECK_FALSE(proxNear(*cyl, id, *line, id, 3 + cyl->margin() + 1e-6).empty());
    CHECK(proxNear(*cyl, id, *line, id, 2).empty());
}
