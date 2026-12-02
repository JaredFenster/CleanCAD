#include "cc/kernel/Mesh.h"
#include "cc/kernel/Ops.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRep_Tool.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <GProp_GProps.hxx>
#include <TColgp_Array2OfPnt.hxx>
#include <TColgp_Array1OfPnt.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TColStd_Array1OfInteger.hxx>
#include <TopExp.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <gp_Pln.hxx>
#include <catch2/catch_test_macros.hpp>

using namespace cc::kernel;

namespace {
TopoDS_Face patch(bool right, double bend, double slope = 0)
{
    // Bicubic Bezier patches meet at x=0. The right patch's transverse
    // curvature can change without changing the common position or tangent.
    TColgp_Array2OfPnt p(1, 4, 1, 4);
    const double z[] = {0, 0, bend / 3, bend};
    for (int i = 1; i <= 4; ++i)
        for (int j = 1; j <= 4; ++j) {
            const double x = (right ? 0 : -10) + (i - 1) * 10.0 / 3;
            p(i, j) = gp_Pnt(x, (j - 1) * 10.0 / 3, right ? z[i - 1] + slope * x : 0);
        }
    TColStd_Array1OfReal knots(1, 2); knots(1) = 0; knots(2) = 1;
    TColStd_Array1OfInteger mult(1, 2); mult(1) = mult(2) = 4;
    Handle(Geom_BSplineSurface) s = new Geom_BSplineSurface(p, knots, knots, mult, mult, 3, 3);
    return BRepBuilderAPI_MakeFace(s, 1e-7).Face();
}

TopoDS_Shape c0Prism()
{
    // One C0 spline edge, two exact straight spans, forming a bent roof.
    // Extrusion gives a valid solid with one internally non-C1 face.
    TColgp_Array1OfPnt p(1, 7);
    for (int i = 1; i <= 7; ++i)
        p(i) = gp_Pnt((i - 1) * 5, 0, i <= 4 ? 0 : (i - 4) * 2);
    TColStd_Array1OfReal knots(1, 3); knots(1) = 0; knots(2) = .5; knots(3) = 1;
    TColStd_Array1OfInteger mult(1, 3); mult(1) = 4; mult(2) = 3; mult(3) = 4;
    Handle(Geom_BSplineCurve) c = new Geom_BSplineCurve(p, knots, mult, 3);
    BRepBuilderAPI_MakeWire wire;
    wire.Add(BRepBuilderAPI_MakeEdge(c));
    wire.Add(BRepBuilderAPI_MakeEdge(p(7), gp_Pnt(30, 0, -10)));
    wire.Add(BRepBuilderAPI_MakeEdge(gp_Pnt(30, 0, -10), gp_Pnt(0, 0, -10)));
    wire.Add(BRepBuilderAPI_MakeEdge(gp_Pnt(0, 0, -10), p(1)));
    return BRepPrimAPI_MakePrism(BRepBuilderAPI_MakeFace(wire.Wire()), gp_Vec(0, 20, 0)).Shape();
}

double volume(const TopoDS_Shape& s)
{
    GProp_GProps props;
    BRepGProp::VolumeProperties(s, props);
    return std::abs(props.Mass());
}
}

TEST_CASE("spline fillet boundaries render while smooth subdivisions stay hidden", "[fillet-shell]")
{
    for (int variant = 0; variant < 3; ++variant)
        for (bool mirrored : {false, true}) {
            INFO("variant " << variant << " mirrored " << mirrored);
            BRepBuilderAPI_Sewing sew(1e-7);
            sew.Add(patch(false, 0));
            sew.Add(patch(true, variant == 1 ? 4 : 0, variant == 2 ? 0.02 : 0));
            sew.Perform();
            auto shape = sew.SewedShape();
            if (mirrored) {
                gp_Trsf t; t.SetMirror(gp_Ax2(gp_Pnt(12, 3, 4), gp_Dir(1, 0, 0)));
                shape = BRepBuilderAPI_Transform(shape, t, true).Shape();
            }
            TopTools_IndexedDataMapOfShapeListOfShape ef;
            TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, ef);
            int shared = -1;
            for (int i = 1; i <= ef.Extent(); ++i)
                if (ef.FindFromIndex(i).Extent() == 2) shared = i - 1;
            REQUIRE(shared >= 0);
            const auto mesh = tessellate(shape);
            bool drawn = false;
            for (const auto& e : mesh.edges)
                if (e.topoIndex == uint32_t(shared)) drawn = e.segmentCount > 0;
            CHECK(drawn == (variant != 0));
        }
}

TEST_CASE("shell prepares internally C0 spline faces and preserves face history", "[fillet-shell]")
{
    const auto input = c0Prism();
    REQUIRE(BRepCheck_Analyzer(input).IsValid());
    TopTools_IndexedMapOfShape fs;
    TopExp::MapShapes(input, TopAbs_FACE, fs);
    int bottom = -1, c0 = -1;
    for (int i = 1; i <= fs.Extent(); ++i) {
        auto face = TopoDS::Face(fs(i));
        if (BRep_Tool::Surface(face)->Continuity() == GeomAbs_C0) c0 = i - 1;
        BRepAdaptor_Surface s(face);
        if (s.GetType() == GeomAbs_Plane && std::abs(s.Plane().Location().Z() + 10) < 1e-6)
            bottom = i - 1;
    }
    REQUIRE(bottom >= 0);
    REQUIRE(c0 >= 0);
    for (int opening : {bottom, c0, -1}) {
        INFO("opening " << opening);
        OpRequest request;
        request.op = "shell";
        request.shapes = {input};
        request.params = {{"thickness", 1}, {"faces", nlohmann::json::array()}};
        if (opening >= 0) request.params["faces"].push_back(opening);
        const auto result = runOp(request);
        REQUIRE(BRepCheck_Analyzer(result.shape).IsValid());
        CHECK(volume(result.shape) > 0);
        CHECK(volume(result.shape) < volume(input) * .6);
        REQUIRE_FALSE(result.history.IsNull());
        if (opening != c0) {
            CHECK_FALSE(result.history->Modified(fs(c0 + 1)).IsEmpty());
            CHECK_FALSE(result.history->Generated(fs(c0 + 1)).IsEmpty());
        }
    }
}
