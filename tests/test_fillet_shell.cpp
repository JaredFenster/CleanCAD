#include "cc/kernel/Mesh.h"
#include "cc/kernel/Ops.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRep_Tool.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <GProp_GProps.hxx>
#include <TColgp_Array2OfPnt.hxx>
#include <TColgp_Array1OfPnt.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TColStd_Array1OfInteger.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <gp_Pln.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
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

TopoDS_Shape slottedCup(double filletRadius = 1)
{
    // Generated tapered cup: four round-bottomed slots divide the rim into
    // four caps. The small fillets disappear in the inward offset and require
    // intersection trimming. No imported design or topology indices are used.
    TopoDS_Shape shape = BRepPrimAPI_MakeCone(28, 25, 36).Shape();
    shape = BRepAlgoAPI_Cut(shape, BRepPrimAPI_MakeCone(
        gp_Ax2(gp_Pnt(0, 0, 3), gp_Dir(0, 0, 1)), 13, 16, 33).Shape()).Shape();
    if (filletRadius == 1) {
        BRepFilletAPI_MakeFillet floor(shape);
        for (TopExp_Explorer e(shape, TopAbs_EDGE); e.More(); e.Next()) {
            Bnd_Box bounds;
            BRepBndLib::Add(e.Current(), bounds);
            if (std::abs(bounds.CornerMin().Z() - 3) < 1e-4 && std::abs(bounds.CornerMax().Z() - 3) < 1e-4)
                floor.Add(1.2, TopoDS::Edge(e.Current()));
        }
        floor.Build();
        REQUIRE(floor.IsDone());
        shape = floor.Shape();
    }
    if (filletRadius == 2) {
        // Put the periodic seam inside a retained cap. A seam through a slot
        // does not exercise the complementary-arc trimming defect.
        gp_Trsf seam;
        seam.SetRotation(gp_Ax1(gp::Origin(), gp::DZ()), std::acos(-1.) / 4);
        shape = BRepBuilderAPI_Transform(shape, seam, true).Shape();
    }
    for (bool alongX : {true, false}) {
        const auto block = alongX ? BRepPrimAPI_MakeBox(gp_Pnt(-40, -4, 12), 80, 8, 40).Shape()
                                  : BRepPrimAPI_MakeBox(gp_Pnt(-4, -40, 12), 8, 80, 40).Shape();
        const auto round = BRepPrimAPI_MakeCylinder(
            gp_Ax2(alongX ? gp_Pnt(-40, 0, 12) : gp_Pnt(0, -40, 12),
                   alongX ? gp_Dir(1, 0, 0) : gp_Dir(0, 1, 0)), 4, 80).Shape();
        shape = BRepAlgoAPI_Cut(shape, BRepAlgoAPI_Fuse(block, round).Shape()).Shape();
    }
    ShapeUpgrade_UnifySameDomain unify(shape, true, true, true);
    unify.Build();
    shape = unify.Shape();
    TopTools_IndexedMapOfShape edges;
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    BRepFilletAPI_MakeFillet fillet(shape);
    int selected = 0;
    for (int i = 1; i <= edges.Extent(); ++i) {
        Bnd_Box bounds;
        BRepBndLib::Add(edges(i), bounds);
        const auto lo = bounds.CornerMin(), hi = bounds.CornerMax();
        const auto centre = (lo.XYZ() + hi.XYZ()) * .5;
        // One side of each slot, at both the inner and outer cone.
        if (hi.Z() - lo.Z() > 20 &&
            ((std::abs(hi.Y() - lo.Y()) < 1e-4 && centre.X() * centre.Y() < 0) ||
             (std::abs(hi.X() - lo.X()) < 1e-4 && centre.X() * centre.Y() > 0))) {
            fillet.Add(filletRadius, TopoDS::Edge(edges(i)));
            ++selected;
        }
    }
    REQUIRE(selected == 8);
    fillet.Build();
    REQUIRE(fillet.IsDone());
    return fillet.Shape();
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

TEST_CASE("shell opens the bottom and all four filleted caps", "[fillet-shell]")
{
    for (double filletRadius : {1., 2.}) {
        INFO("fillet radius " << filletRadius);
        const auto source = slottedCup(filletRadius);
        for (bool rotated : {false, true}) {
            INFO("rotated " << rotated);
            gp_Trsf placement;
            if (rotated)
                placement.SetRotation(gp_Ax1(gp_Pnt(3, -4, 1), gp_Dir(1, 2, 3)), .7);
            const auto input = BRepBuilderAPI_Transform(source, placement, true).Shape();
            REQUIRE(BRepCheck_Analyzer(input).IsValid());
            TopTools_IndexedMapOfShape faces;
            TopExp::MapShapes(input, TopAbs_FACE, faces);
            OpRequest request;
            request.op = "shell";
            request.shapes = {input};
            request.params = {{"thickness", 1.5}, {"faces", nlohmann::json::array()}};
            for (int i = 1; i <= faces.Extent(); ++i) {
                BRepAdaptor_Surface surface(TopoDS::Face(faces(i)));
                if (surface.GetType() != GeomAbs_Plane)
                    continue;
                const double z = surface.Plane().Location().Transformed(placement.Inverted()).Z();
                if (std::abs(z) < 1e-5 || std::abs(z - 36) < 1e-5)
                    request.params["faces"].push_back(i - 1);
            }
            REQUIRE(request.params["faces"].size() == 5);
            if (filletRadius == 2) {
                // Call OCCT directly: application fallbacks cannot hide a broken
                // periodic trim or an incompletely extended native edge curve.
                TopTools_ListOfShape removed;
                for (const auto& index : request.params["faces"])
                    removed.Append(faces(index.get<int>() + 1));
                BRepOffsetAPI_MakeThickSolid native;
                native.MakeThickSolidByJoin(input, removed, -1.5, 1e-4, BRepOffset_Skin,
                                           true, false, GeomAbs_Arc, true);
                REQUIRE(native.IsDone());
                REQUIRE(BRepCheck_Analyzer(native.Shape()).IsValid());
            }
            const auto result = runOp(request);
            REQUIRE(BRepCheck_Analyzer(result.shape).IsValid());
            TopTools_IndexedMapOfShape solids, resultFaces;
            TopExp::MapShapes(result.shape, TopAbs_SOLID, solids);
            TopExp::MapShapes(result.shape, TopAbs_FACE, resultFaces);
            REQUIRE(solids.Extent() == 1);
            // The native intersection builder carries its measured section-curve
            // tolerance (under 3 microns here); the original smaller-fillet fixture
            // retains its existing, tighter bound.
            for (TopExp_Explorer e(result.shape, TopAbs_EDGE); e.More(); e.Next())
                CHECK(BRep_Tool::Tolerance(TopoDS::Edge(e.Current())) < (filletRadius == 1 ? 2e-4 : 3e-3));
            CHECK(volume(result.shape) > 0);
            CHECK(volume(result.shape) < volume(input) / 2);

            BRepClass3d_SolidClassifier classifier(result.shape);
            auto state = [&](double radius, double z, int sx, int sy) {
                classifier.Perform(gp_Pnt(sx * radius / std::sqrt(2.), sy * radius / std::sqrt(2.), z).Transformed(placement), 1e-7);
                return classifier.State();
            };
            for (int sx : {-1, 1}) for (int sy : {-1, 1}) {
                // Each cap is open and its void reaches the bottom, with no forgotten lid.
                for (double z : {.1, 2., 6., 20., 35.9})
                    CHECK(state(20, z, sx, sy) == TopAbs_OUT);
                // Check the rims as well as the middle: a straight extrusion of the
                // inner cap has the right thickness below it but changes the tapered
                // walls over the final 1.5 mm at each opening.
                const double outerOffset = 1.5 * std::sqrt(1 + std::pow(3. / 36, 2));
                const double innerOffset = 1.5 * std::sqrt(1 + std::pow(3. / 33, 2));
                for (double z : {.01, .1, 1.49, 1.51, 24., 34.49, 34.51, 35.9, 35.99}) {
                    INFO("height " << z << " quadrant " << sx << "," << sy);
                    const double outer = 28 - z * 3 / 36;
                    CHECK(state(outer - outerOffset + .01, z, sx, sy) == TopAbs_IN);
                    CHECK(state(outer - outerOffset - .01, z, sx, sy) == TopAbs_OUT);
                    if (z >= 24) {
                        const double inner = 13 + (z - 3) * 3 / 33;
                        CHECK(state(inner + innerOffset - .01, z, sx, sy) == TopAbs_IN);
                        CHECK(state(inner + innerOffset + .01, z, sx, sy) == TopAbs_OUT);
                    }
                }
            }
            REQUIRE_FALSE(result.history.IsNull());
            for (const auto& index : request.params["faces"]) {
                const auto& cap = faces(index.get<int>() + 1);
                CHECK((!result.history->Modified(cap).IsEmpty() || !result.history->Generated(cap).IsEmpty()));
            }
            for (int i = 1; i <= faces.Extent(); ++i) {
                for (const auto& f : result.history->Modified(faces(i))) CHECK(resultFaces.Contains(f));
                for (const auto& f : result.history->Generated(faces(i))) CHECK(resultFaces.Contains(f));
            }
        }
    }
}
