#include "cc/kernel/DemoParts.h"
#include "cc/kernel/Faults.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/Ops.h"

#include <BRepCheck_Analyzer.hxx>
#include <stdexcept>
#include <string>
#include <thread>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <Geom_Surface.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <gp_Ax1.hxx>
#include <gp_Ax2.hxx>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

TEST_CASE("demo bracket is a valid solid with the expected volume")
{
    const TopoDS_Shape s = cc::kernel::makeDemoBracket();
    REQUIRE_FALSE(s.IsNull());
    REQUIRE(BRepCheck_Analyzer(s).IsValid());

    GProp_GProps props;
    BRepGProp::VolumeProperties(s, props);
    // plate 80x50x10 minus corner fillets, + boss, - holes; rough bounds catch gross failures.
    CHECK(props.Mass() > 30000.0);
    CHECK(props.Mass() < 52000.0);
}

TEST_CASE("tessellation produces consistent GPU data")
{
    const cc::kernel::MeshData m = cc::kernel::tessellate(cc::kernel::makeDemoBracket());
    REQUIRE_FALSE(m.empty());
    REQUIRE(m.indices.size() % 3 == 0);
    REQUIRE(m.edgeLines.size() % 6 == 0);
    CHECK(m.edgeSegmentCount() > 0);
    CHECK(m.faces.size() > 10);

    for (uint32_t i : m.indices)
        REQUIRE(i < m.vertices.size());
    for (const auto& v : m.vertices) {
        const float len = std::sqrt(v.nx * v.nx + v.ny * v.ny + v.nz * v.nz);
        REQUIRE(len == Catch::Approx(1.0f).margin(1e-3));
    }
    CHECK(m.boundsMin[0] == Catch::Approx(-40.0f).margin(0.01));
    CHECK(m.boundsMax[2] == Catch::Approx(30.0f).margin(0.01));
}

TEST_CASE("triangles wind outward")
{
    // Signed volume from the triangle soup must be positive (= outward winding) and match the B-rep.
    const TopoDS_Shape s = cc::kernel::makeDemoBracket();
    const cc::kernel::MeshData m = cc::kernel::tessellate(s);
    double vol = 0;
    for (size_t i = 0; i < m.indices.size(); i += 3) {
        const auto& a = m.vertices[m.indices[i]];
        const auto& b = m.vertices[m.indices[i + 1]];
        const auto& c = m.vertices[m.indices[i + 2]];
        vol += (a.px * (b.py * c.pz - b.pz * c.py) - a.py * (b.px * c.pz - b.pz * c.px) +
                a.pz * (b.px * c.py - b.py * c.px)) / 6.0;
    }
    GProp_GProps props;
    BRepGProp::VolumeProperties(s, props);
    CHECK(vol > 0);
    CHECK(vol == Catch::Approx(props.Mass()).epsilon(0.01));
}

// A bore made of two cylinders, one per solid, whose seams stand a quarter turn apart (Fusion's V2.2 Capstan: Hole2's bore and
// Extrude4's wall going on below it, sketched on a mirrored face). Joined, unify must not make them one face wider than a turn
// (a staircase across the seam): BRepCheck passes that, but a cut whose tool lies on the bore came back empty and the body was
// "removed entirely". A ring opening the bore's end is cut cleanly, to its volume.
namespace {

double volumeOfShape(const TopoDS_Shape& s)
{
    GProp_GProps p;
    BRepGProp::VolumeProperties(s, p);
    return p.Mass();
}

int wideFaceCount(const TopoDS_Shape& s)
{
    int n = 0;
    for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face f = TopoDS::Face(ex.Current());
        const Handle(Geom_Surface) g = BRep_Tool::Surface(f);
        double u0, u1, v0, v1;
        BRepTools::UVBounds(f, u0, u1, v0, v1);
        n += g->IsUPeriodic() && u1 - u0 > g->UPeriod() + 1e-6;
    }
    return n;
}

// A tube: outer radius ro about Z between z0 and z1, the bore r 1.6 a cylinder of its own frame (axis up or down, seam
// along xdir).
TopoDS_Shape tube(double ro, double z0, double z1, bool boreDown, const gp_Dir& xdir)
{
    const TopoDS_Shape outer = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(0, 0, z0), gp_Dir(0, 0, 1)), ro, z1 - z0).Shape();
    const gp_Ax2 ax = boreDown ? gp_Ax2(gp_Pnt(0, 0, z1 + 1), gp_Dir(0, 0, -1), xdir) : gp_Ax2(gp_Pnt(0, 0, z0 - 1), gp_Dir(0, 0, 1), xdir);
    const TopoDS_Shape bore = BRepPrimAPI_MakeCylinder(ax, 1.6, z1 - z0 + 2).Shape();
    return BRepAlgoAPI_Cut(outer, bore).Shape();
}

TopoDS_Shape ringTool()
{
    BRepBuilderAPI_MakePolygon poly;
    poly.Add(gp_Pnt(1.6, 0, -3.1));
    poly.Add(gp_Pnt(2.5, 0, -3.1));
    poly.Add(gp_Pnt(2.5, 0, -1.6));
    poly.Add(gp_Pnt(1.6, 0, 0));
    poly.Close();
    return BRepPrimAPI_MakeRevol(BRepBuilderAPI_MakeFace(poly.Wire()).Face(), gp_Ax1(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1))).Shape();
}

} // namespace

TEST_CASE("a bore of two cylinders with seams apart stays booleanable after a join")
{
    for (const bool opposite : {true, false}) {
        INFO("the two bores' axes " << (opposite ? "opposite" : "the same way"));
        const TopoDS_Shape upper = tube(3.0, 0, 13, true, gp_Dir(0, -1, 0));
        const TopoDS_Shape lower = tube(4.2, -3.1, 0, !opposite, gp_Dir(1, 0, 0));
        cc::kernel::OpRequest join;
        join.op = "boolean";
        join.params = {{"kind", "fuse"}, {"unify", true}};
        join.shapes = {upper, lower};
        const TopoDS_Shape body = cc::kernel::runOp(join).shape;
        REQUIRE(BRepCheck_Analyzer(body).IsValid());
        CHECK(wideFaceCount(body) == 0);
        const double vBody = volumeOfShape(body);
        CHECK(vBody == Catch::Approx(M_PI * (9.0 * 13 + 4.2 * 4.2 * 3.1 - 1.6 * 1.6 * 16.1)).epsilon(1e-6));

        cc::kernel::OpRequest cut;
        cut.op = "boolean";
        cut.params = {{"kind", "cut"}, {"unify", true}};
        cut.shapes = {body, ringTool()};
        const TopoDS_Shape r = cc::kernel::runOp(cut).shape;
        REQUIRE(BRepCheck_Analyzer(r).IsValid());
        const double ring = M_PI * ((2.5 * 2.5 - 1.6 * 1.6) * 1.5 + 1.6 / 3 * (2.5 * 2.5 + 2.5 * 1.6 + 1.6 * 1.6) - 1.6 * 1.6 * 1.6);
        CHECK(volumeOfShape(r) == Catch::Approx(vBody - ring).epsilon(1e-6));
    }
}

TEST_CASE("kernel work run catching faults runs, and its exceptions come through")
{
    // (cc/kernel/Faults.h) Windows: an access violation inside catchingFaults is a KernelFault; elsewhere work runs as it is.
    int ran = 0;
    cc::kernel::catchingFaults([&] { ++ran; });
    CHECK(ran == 1);
    CHECK_THROWS_AS(cc::kernel::catchingFaults([] { throw std::runtime_error("plain"); }), std::runtime_error);
    // (The fault itself: tests/fault_check.cpp, a program of its own: Catch2 takes hardware faults first.)
}

// ---- Simplify (cc/kernel/Simplify.h): a bought part made light
#include "cc/kernel/Simplify.h"
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopExp.hxx>

TEST_CASE("simplify drops a body hidden inside a case and takes small rounds and holes off")
{
    // A closed case (a box with a box-shaped void: one solid of two shells), a pin inside the void, a block beside it.
    const TopoDS_Shape outer = BRepPrimAPI_MakeBox(gp_Pnt(0, 0, 0), 40, 30, 20).Shape();
    const TopoDS_Shape inner = BRepPrimAPI_MakeBox(gp_Pnt(5, 5, 5), 30, 20, 10).Shape();
    TopoDS_Shape shell = BRepAlgoAPI_Cut(outer, inner).Shape();
    // A 0.5 mm round on one outside edge and a 2 mm hole through the side.
    BRepFilletAPI_MakeFillet round(shell);
    TopTools_IndexedMapOfShape edges;
    TopExp::MapShapes(shell, TopAbs_EDGE, edges);
    for (int i = 1; i <= edges.Extent(); ++i) {
        Bnd_Box b;
        BRepBndLib::Add(edges(i), b);
        double x0, y0, z0, x1, y1, z1;
        b.Get(x0, y0, z0, x1, y1, z1);
        if (x0 > 39.9 && y0 > 29.9 && z1 - z0 > 19)   // the vertical edge at (40, 30)
            round.Add(0.5, TopoDS::Edge(edges(i)));
    }
    shell = round.Shape();
    const TopoDS_Shape pin = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(20, 15, 6), gp_Dir(0, 0, 1)), 2, 6).Shape();
    // A block beside it with a 2 mm hole through. (A hole into the case's void would let the pin be seen: kept, rightly.)
    const TopoDS_Shape block = BRepPrimAPI_MakeBox(gp_Pnt(50, 0, 0), 10, 10, 10).Shape();
    const TopoDS_Shape beside =
        BRepAlgoAPI_Cut(block, BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(55, -1, 5), gp_Dir(0, 1, 0)), 1.0, 12).Shape()).Shape();
    const auto faces = [](const TopoDS_Shape& s) {
        TopTools_IndexedMapOfShape m;
        TopExp::MapShapes(s, TopAbs_FACE, m);
        return m.Extent();
    };
    const auto volume = [](const TopoDS_Shape& s) {
        GProp_GProps p;
        BRepGProp::VolumeProperties(s, p);
        return p.Mass();
    };
    const int caseFaces = faces(shell);
    const double caseVolume = volume(shell);
    const int besideFaces = faces(beside);
    std::vector<TopoDS_Shape> bodies{shell, pin, beside};
    std::vector<char> keep;
    cc::kernel::SimplifyOptions o;
    o.holeMax = 3;
    const cc::kernel::SimplifyReport r = cc::kernel::simplifyBodies(bodies, keep, o);
    CHECK(keep == std::vector<char>{1, 0, 1});
    CHECK(r.hidden == 1);
    CHECK(r.removedFillets == 1);
    CHECK(r.removedHoles == 1);
    CHECK(faces(bodies[0]) == caseFaces - 1);
    CHECK(BRepCheck_Analyzer(bodies[0]).IsValid());
    // Sharp again: a hair more.
    CHECK(volume(bodies[0]) > caseVolume);
    CHECK(volume(bodies[0]) == Catch::Approx(caseVolume).epsilon(0.01));
    CHECK(faces(bodies[2]) == besideFaces - 1);   // the hole filled: the block again
    CHECK(volume(bodies[2]) == Catch::Approx(1000.0).epsilon(1e-6));

    // Hidden only: the rounds and holes stay.
    std::vector<TopoDS_Shape> again{shell, pin, beside};
    cc::kernel::SimplifyOptions hiddenOnly;
    hiddenOnly.detail = false;
    cc::kernel::simplifyBodies(again, keep, hiddenOnly);
    CHECK(keep == std::vector<char>{1, 0, 1});
    CHECK(again[0].IsSame(shell));
}
