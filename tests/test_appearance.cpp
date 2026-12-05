#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include "cc/doc/Appearance.h"
#include "cc/doc/Model.h"
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeTorus.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <TopoDS.hxx>
#include <cmath>

TEST_CASE("retained native UVs and legacy cached meshes map the same surfaces", "[appearance]")
{
    for (const auto& shape : {BRepPrimAPI_MakeCylinder(20, 40).Shape(), BRepPrimAPI_MakeTorus(20, 5).Shape()}) {
        cc::doc::Body body; body.id = "mapped"; body.shape = shape;
        const auto mesh = cc::kernel::tessellateCopy(body.shape, {});
        REQUIRE(mesh.surfaceUV.size() == mesh.vertices.size());
        auto legacy = mesh; legacy.surfaceUV.clear();
        for (const auto& face : mesh.faces) {
            const cc::doc::Json finish{{"pattern", "carbon_fiber"}, {"scale", {12., 12.}}};
            const auto native = cc::doc::appearanceTriangles(body, mesh, face.topoIndex, finish);
            const auto projected = cc::doc::appearanceTriangles(body, legacy, face.topoIndex, finish);
            REQUIRE(native.vertices.size() == projected.vertices.size());
            for (size_t i = 0; i < native.vertices.size(); ++i)
                CHECK(native.vertices[i] == Catch::Approx(projected.vertices[i]).margin(.00001));
        }
    }
}

TEST_CASE("surface decals use cylinder arc length instead of folded tangent projection", "[appearance]")
{
    cc::doc::Body body;
    body.id = "motor";
    body.shape = BRepPrimAPI_MakeCylinder(20, 40).Shape();
    const auto mesh = cc::kernel::tessellateCopy(body.shape, {});
    const auto topology = body.topology();
    int curved = -1;
    for (int i = 1; i <= topology->faces.Extent(); ++i)
        if (BRepAdaptor_Surface(TopoDS::Face(topology->faces(i))).GetType() == GeomAbs_Cylinder) curved = i - 1;
    REQUIRE(curved >= 0);
    const double pi = std::acos(-1.0);
    const gp_Ax3 frame(gp_Pnt(-20, 0, 20), gp_Dir(-1, 0, 0), gp_Dir(0, -1, 0));
    auto decal = cc::doc::decalTriangles(body, mesh, curved, frame, 40*pi, 40, "surface");
    REQUIRE(!decal.vertices.empty());
    double area = 0, lo = 1, hi = 0;
    for (size_t i = 0; i + 14 < decal.vertices.size(); i += 15) {
        const auto* v = decal.vertices.data() + i;
        area += std::abs((v[8]-v[3])*(v[14]-v[4])-(v[13]-v[3])*(v[9]-v[4]))*.5;
        for (int k = 0; k < 3; ++k) { lo = std::min(lo, double(v[k*5+3])); hi = std::max(hi, double(v[k*5+3])); }
    }
    CHECK(lo == Catch::Approx(0).margin(.00001));
    CHECK(hi == Catch::Approx(1).margin(.00001));
    CHECK(area == Catch::Approx(1).margin(.0001));
    auto planar = cc::doc::decalTriangles(body, mesh, curved, frame, 40*pi, 40, "planar");
    for (size_t i = 3; i < planar.vertices.size(); i += 5) CHECK(planar.vertices[i] > .3f);
    const auto signature = cc::doc::skinSignature(body);
    cc::kernel::tessellateCopy(body.shape, {.linearDeflection = .05});
    CHECK(cc::doc::skinSignature(body) == signature);
}

TEST_CASE("body skins unwrap both periodic torus directions without crossing islands", "[appearance]")
{
    cc::doc::Body body;
    body.id = "ring";
    body.shape = BRepPrimAPI_MakeTorus(20, 5).Shape();
    const auto mesh = cc::kernel::tessellateCopy(body.shape, {});
    const cc::doc::Json atlas{{"charts", {{{"face", 0}, {"rect", {0., 0., 1., 1.}}}}}};
    auto mapped = cc::doc::appearanceTriangles(body, mesh, 0, {{"skin", atlas}});
    REQUIRE(!mapped.vertices.empty());
    double area = 0;
    for (size_t i = 0; i + 14 < mapped.vertices.size(); i += 15) {
        const auto* v = mapped.vertices.data() + i;
        area += std::abs((v[8]-v[3])*(v[14]-v[4])-(v[13]-v[3])*(v[9]-v[4]))*.5;
        for (int axis : {3, 4}) {
            const double lo = std::min({v[axis], v[axis+5], v[axis+10]});
            const double hi = std::max({v[axis], v[axis+5], v[axis+10]});
            CHECK(hi - lo < .25);
            CHECK(lo >= 0);
            CHECK(hi <= 1);
        }
    }
    CHECK(area == Catch::Approx(1).margin(.0001));
}
