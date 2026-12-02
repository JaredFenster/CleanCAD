// The Surface tab: bodies with no inside, an open shell of faces. They draw, pick and measure as any body; solid
// features leave them alone unless named (and then say why), Thicken and Stitch make solids of them.
//
// surface {"kind": ..., ...}: a new surface body.
//   "extrude" {"curves": [...], "distance": <length>, "direction": "one" | "symmetric" | "two", "distance2"?, "along"?: <direction>, "flip"?}
//             (along: default the sketch's normal, or the plane the curves lie in)
//   "revolve" {"curves": [...], "axis": <axis>, "angle"?: <angle> (default all the way), "flip"?}
//   "sweep"   {"curves": [...], "path": [...]}
//   "loft"    {"sections": [[...], [...], ...], "ruled"?: false, "closed"?: false, "fit"?: <length>, "common_knots"?: false}
//             common_knots (new lofts true): the sections refitted onto one knot vector first (Common.h commonKnotSections)
//             fit: the loft refitted as a smooth B-spline passing within that of points sampled on it (see fitSurface)
//   "patch"   {"curves": [...]}: a closed chain, filled; flat if it lies in a plane, else smooth
//   "offset"  {"faces": [...], "distance": <length>}: a copy of faces, that far along their normals
//   "from_mesh" {"mesh": <body>, "box"?: [[lo], [hi]], "face"?: <topo index>, "grid"?: n, "smooth"?: 0.01, "extend"?: 0}: a smooth surface through
//             part of a scan, a height field over its best plane
// surface_trim {"bodies": [...], "tool": <plane | face> | "tool_bodies": [...] | "curves": [...] (cut along the sketch's
//               normal), "keep"?: "larger" | "smaller", "remove"?: [[x, y, z], ...] (the pieces nearest these go)}
// surface_untrim {"faces": [...], "mode"?: "holes" | "all"}: holes filled, or back to the whole of the surface
// surface_extend {"edges": [...], "distance": <length>}: free edges carried on along the surface
// surface_stitch {"bodies": [...], "tolerance"?: <length>}: joined at matching edges; closed, a solid
// surface_unstitch {"bodies": [...]}: each face a body of its own

#include "Common.h"
#include "GuidedLoft.h"
#include "cc/kernel/Bounds.h"

#include "cc/doc/Definition.h"
#include "cc/kernel/Exchange.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_FindPlane.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepFill_Filling.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepOffsetAPI_MakeOffsetShape.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepTools.hxx>
#include <BRepTools_ReShape.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <GeomAPI_PointsToBSplineSurface.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_Plane.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <ShapeAnalysis_Surface.hxx>
#include <TColgp_Array2OfPnt.hxx>
#include <Geom_Surface.hxx>
#include <ShapeAnalysis_FreeBounds.hxx>
#include <ShapeFix_Shell.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Pln.hxx>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numeric>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

template <class Fn>
auto kernel(const char* what, Fn fn)
{
    try {
        return fn();
    } catch (const Standard_Failure& e) {
        throw FeatureError(std::string(what) + " failed in the kernel: " + e.GetMessageString());
    }
}

double areaOf(const TopoDS_Shape& s)
{
    GProp_GProps g;
    BRepGProp::SurfaceProperties(s, g);
    return g.Mass();
}

// What the feature made as one body: a compound of a single shell is that shell.
void addSurface(BuildContext& ctx, const TopoDS_Shape& shape, const char* what)
{
    if (shape.IsNull())
        throw FeatureError(std::string(what) + " made nothing");
    TopExp_Explorer any(shape, TopAbs_FACE);
    if (!any.More())
        throw FeatureError(std::string(what) + " made no faces");
    ctx.addBody(shape);
}

// Faces of a body or a sheet, sewn into a shell where they meet.
TopoDS_Shape sewn(const std::vector<TopoDS_Face>& faces, double tolerance = 1e-5)
{
    if (faces.size() == 1)
        return faces[0];
    BRepBuilderAPI_Sewing sew(tolerance);
    for (const TopoDS_Face& f : faces)
        sew.Add(f);
    sew.Perform();
    return sew.SewedShape();
}

std::vector<TopoDS_Face> facesOf(const TopoDS_Shape& s)
{
    std::vector<TopoDS_Face> out;
    for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next())
        out.push_back(TopoDS::Face(ex.Current()));
    return out;
}

// The chains named in `curves`: a whole list is one chain, or several when separate ones are asked for ([[...], [...]]).
std::vector<TopoDS_Wire> chainsOf(BuildContext& ctx, const Json& curves, const std::string& field)
{
    std::vector<TopoDS_Wire> out;
    if (!curves.is_array() || curves.empty())
        throw FeatureError("'" + field + "': give the curves");
    if (curves[0].is_array()) {
        for (const Json& one : curves)
            out.push_back(chainWire(ctx, one, field));
        return out;
    }
    try {
        out.push_back(chainWire(ctx, curves, field));
    } catch (const FeatureError&) {
        // Curves that don't all join: each on its own.
        for (const Json& one : curves)
            out.push_back(chainWire(ctx, one, field));
    }
    return out;
}

// The way curves are carried when it isn't said: the sketch's normal, or the plane they lie in.
gp_Dir naturalDirection(BuildContext& ctx, const Json& curves, const std::vector<TopoDS_Wire>& wires, const std::string& field)
{
    const Json* first = &curves[0];
    while (first->is_array() && !first->empty())
        first = &(*first)[0];
    if (first->is_object() && first->contains("sketch")) {
        const FeaturePtr f = ctx.def.sketchFeature((*first)["sketch"].get<std::string>());
        if (f) {
            const auto it = ctx.state.sketches.find(f->id);
            if (it != ctx.state.sketches.end() && it->second)
                return it->second->frame.Direction();
        }
    }
    BRepBuilderAPI_FindPlane find(wires[0], 1e-6);
    if (find.Found())
        return find.Plane()->Pln().Axis().Direction();
    throw FeatureError("'" + field + "': these curves aren't in a plane: say which way ('along')");
}

void buildExtrude(BuildContext& ctx, const Json& d)
{
    const auto wires = chainsOf(ctx, required(d, "curves"), "curves");
    gp_Dir dir = d.contains("along") ? ctx.direction(d["along"], "along") : naturalDirection(ctx, d["curves"], wires, "curves");
    if (d.value("flip", false))
        dir.Reverse();
    const std::string how = stringOr(d, "direction", "one");
    double up = ctx.length(required(d, "distance")), down = 0;
    if (how == "symmetric") {
        up /= 2;
        down = up;
    } else if (how == "two") {
        down = ctx.length(required(d, "distance2"));
    } else if (how != "one") {
        throw FeatureError("'direction' must be one, symmetric or two");
    }
    if (std::abs(up + down) < 1e-9)
        throw FeatureError("'distance' can't be zero");
    std::vector<TopoDS_Face> faces;
    for (const TopoDS_Wire& w : wires) {
        gp_Trsf start;
        start.SetTranslation(gp_Vec(dir) * -down);
        const TopoDS_Shape from = down != 0 ? BRepBuilderAPI_Transform(w, start, true).Shape() : TopoDS_Shape(w);
        BRepPrimAPI_MakePrism prism(from, gp_Vec(dir) * (up + down), false, true);
        if (!prism.IsDone())
            throw FeatureError("the surface extrude failed in the kernel");
        for (const TopoDS_Face& f : facesOf(prism.Shape()))
            faces.push_back(f);
    }
    addSurface(ctx, sewn(faces), "the surface extrude");
}

void buildRevolve(BuildContext& ctx, const Json& d)
{
    const auto wires = chainsOf(ctx, required(d, "curves"), "curves");
    gp_Ax1 axis = ctx.axis(required(d, "axis"), "axis");
    if (d.value("flip", false))
        axis.Reverse();
    const double angle = d.contains("angle") ? ctx.angle(d["angle"]) : 2 * kPi;
    if (std::abs(angle) < 1e-9)
        throw FeatureError("'angle' can't be zero");
    std::vector<TopoDS_Face> faces;
    for (const TopoDS_Wire& w : wires) {
        BRepPrimAPI_MakeRevol rev(w, axis, std::min(angle, 2 * kPi), true);
        if (!rev.IsDone())
            throw FeatureError("the surface revolve failed in the kernel");
        for (const TopoDS_Face& f : facesOf(rev.Shape()))
            faces.push_back(f);
    }
    addSurface(ctx, sewn(faces), "the surface revolve");
}

void buildSweep(BuildContext& ctx, const Json& d)
{
    const auto wires = chainsOf(ctx, required(d, "curves"), "curves");
    for (const Json& c : required(d, "curves"))
        for (const Json& q : required(d, "path"))
            if (c == q)
                throw FeatureError("'path': a curve can't be both what's swept and the path it's swept along");
    const TopoDS_Wire path = chainWire(ctx, required(d, "path"), "path");
    std::vector<TopoDS_Face> faces;
    try {
        for (const TopoDS_Wire& w : wires) {
            BRepOffsetAPI_MakePipeShell pipe(path);
            pipe.Add(w);
            pipe.Build();
            if (!pipe.IsDone())
                throw FeatureError("the surface sweep failed in the kernel (does the curve touch the path, or kink along it?)");
            for (const TopoDS_Face& f : facesOf(pipe.Shape()))
                faces.push_back(f);
        }
    } catch (const Standard_Failure&) {
        throw FeatureError("the surface sweep failed in the kernel (does the curve touch the path, or kink along it?)");
    }
    addSurface(ctx, sewn(faces), "the surface sweep");
}

TopoDS_Shape fitSurface(const TopoDS_Shape& shape, double tol, Json& details)
{
    const auto t0 = std::chrono::steady_clock::now();
    const auto msSince = [&] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    };
    TopExp_Explorer ex(shape, TopAbs_FACE);
    if (!ex.More())
        return shape;
    const TopoDS_Face face = TopoDS::Face(ex.Current());
    ex.Next();
    if (ex.More()) {
        details["fit"] = {{"skipped", "the loft is several faces: refitted apart they wouldn't meet"}};
        return shape;
    }
    Handle(Geom_Surface) s = BRep_Tool::Surface(face);
    if (auto t = Handle(Geom_RectangularTrimmedSurface)::DownCast(s); !t.IsNull())
        s = t->BasisSurface();
    const auto bs = Handle(Geom_BSplineSurface)::DownCast(s);
    if (bs.IsNull()) {
        details["fit"] = {{"skipped", "the loft isn't a B-spline surface"}};
        return shape;
    }
    double u0, u1, v0, v1;
    BRepTools::UVBounds(face, u0, u1, v0, v1);
    const int nu = std::clamp(2 * bs->NbUPoles(), 16, 400), nv = std::clamp(2 * bs->NbVPoles(), 8, 200);
    TColgp_Array2OfPnt pts(1, nu, 1, nv);
    for (int a = 1; a <= nu; ++a)
        for (int b = 1; b <= nv; ++b)
            pts(a, b) = s->Value(u0 + (u1 - u0) * (a - 1) / (nu - 1), v0 + (v1 - v0) * (b - 1) / (nv - 1));
    GeomAPI_PointsToBSplineSurface approx(pts, 3, 3, GeomAbs_C2, tol);   // (cubic, as the loft is)
    if (!approx.IsDone() || approx.Surface().IsNull())
        throw FeatureError("'fit': no smooth surface passes within " + std::to_string(tol) + " mm of the loft's points");
    const Handle(Geom_BSplineSurface) fit = approx.Surface();
    const int before = bs->NbUPoles() * bs->NbVPoles(), after = fit->NbUPoles() * fit->NbVPoles();
    // How far it is from the exact loft between the points it was fitted to (each found from the one before: Newton, quick).
    ShapeAnalysis_Surface onFit(fit);
    double off = 0;
    for (int a = 0; a + 1 < nu; ++a) {
        gp_Pnt2d uv;
        bool first = true;
        for (int b = 0; b + 1 < nv; ++b) {
            const gp_Pnt p = s->Value(u0 + (u1 - u0) * (a + 0.5) / (nu - 1), v0 + (v1 - v0) * (b + 0.5) / (nv - 1));
            uv = first ? onFit.ValueOfUV(p, 1e-7) : onFit.NextValueOfUV(uv, p, 1e-7);
            first = false;
            off = std::max(off, onFit.Gap());
        }
    }
    details["fit"] = {{"tolerance", tol},
                      {"control_points", {fit->NbUPoles(), fit->NbVPoles()}},
                      {"before", {bs->NbUPoles(), bs->NbVPoles()}},
                      {"off_loft", off},
                      {"ms", msSince()}};
    if (2 * after > before) {
        details["fit"]["kept"] = "exact: the fit needs about as many control points";
        return shape;
    }
    TopoDS_Face out = BRepBuilderAPI_MakeFace(fit, 1e-6).Face();
    // Facing the way the loft's face did (the fit's parameters needn't run as the loft's, so its normal could come out the other
    // way, and what's offset or thickened from it go to the other side): compared at the middle.
    const auto normalAt = [](const TopoDS_Face& f, const gp_Pnt& near) {
        BRepAdaptor_Surface a(f);
        ShapeAnalysis_Surface sa(BRep_Tool::Surface(f));
        const gp_Pnt2d uv = sa.ValueOfUV(near, 1e-7);
        gp_Pnt p;
        gp_Vec du, dv;
        a.D1(uv.X(), uv.Y(), p, du, dv);
        gp_Vec n = du.Crossed(dv);
        if (f.Orientation() == TopAbs_REVERSED)
            n.Reverse();
        return n;
    };
    const gp_Pnt mid = s->Value((u0 + u1) / 2, (v0 + v1) / 2);
    const double agree = normalAt(face, mid).Normalized().Dot(normalAt(out, mid).Normalized());
    if (agree < 0)
        out.Reverse();
    if (shape.ShapeType() != TopAbs_SHELL)
        return out;
    // (In a shell as the loft's was: what's built on it, a thicken in particular, sees it as it saw the loft.)
    TopoDS_Shell shell;
    BRep_Builder b;
    b.MakeShell(shell);
    b.Add(shell, out);
    shell.Orientation(shape.Orientation());
    return shell;
}

void buildLoft(BuildContext& ctx, const Json& d)
{
    const Json& sections = required(d, "sections");
    if (!sections.is_array() || sections.size() < 2)
        throw FeatureError("'sections': at least two");
    BRepOffsetAPI_ThruSections loft(false, d.value("ruled", false), 1e-6);
    loft.CheckCompatibility(true);
    std::vector<TopoDS_Wire> wires;
    for (const Json& s : sections)
        wires.push_back(chainWire(ctx, s, "sections"));
    if (hasLoftGuides(d)) {
        auto result = guidedLoft(ctx, wires, false);
        ctx.addBody(result.shape, result.names);
        return;
    }
    if (d.contains("centerline") && !d["centerline"].empty()) {
        if (d.value("ruled", false) || d.value("closed", false) || d.contains("fit"))
            throw FeatureError("Centerline lofts do not use Ruled, Closed or Fit Tolerance");
        BRepOffsetAPI_MakePipeShell pipe(chainWire(ctx, d["centerline"], "centerline"));
        pipe.SetMode(false);
        for (const auto& wire : wires)
            pipe.Add(wire, false, true);
        pipe.Build();
        if (!pipe.IsDone())
            throw FeatureError("The surface centerline loft failed; check the section placement along its path");
        addSurface(ctx, pipe.Shape(), "the centerline surface loft");
        return;
    }
    // A new loft's sections on one knot vector, within 5 microns (commonKnotSections): not every section's knots merged into
    // hundreds of control points. Lofts from files before it ("common_knots" missing) as they were.
    if (d.value("common_knots", false)) {
        Json how;
        if (commonKnotSections(wires, 5e-3, &how))
            ctx.record.details["sections"] = how;
    }
    for (const TopoDS_Wire& w : wires)
        loft.AddWire(w);
    if (d.value("closed", false)) {
        if (wires.size() < 3)
            throw FeatureError("A closed surface loft needs at least three sections");
        loft.AddWire(wires.front());
    }
    loft.Build();
    if (!loft.IsDone())
        throw FeatureError("the surface loft failed in the kernel (sections of very different shapes?)");
    if (d.contains("fit") && !d["fit"].is_null()) {
        const double tol = ctx.length(d["fit"]);
        if (!(tol > 0))
            throw FeatureError("'fit': give a tolerance above zero");
        addSurface(ctx, fitSurface(loft.Shape(), tol, ctx.record.details), "the surface loft");
        return;
    }
    addSurface(ctx, loft.Shape(), "the surface loft");
}

void buildPatch(BuildContext& ctx, const Json& d)
{
    const TopoDS_Wire wire = chainWire(ctx, required(d, "curves"), "curves");
    if (!wire.Closed() && !BRep_Tool::IsClosed(wire))
        throw FeatureError("'curves': a patch needs a closed chain");
    BRepBuilderAPI_MakeFace flat(wire, true);
    if (flat.IsDone()) {
        addSurface(ctx, flat.Face(), "the patch");
        return;
    }
    BRepFill_Filling fill;
    for (TopExp_Explorer ex(wire, TopAbs_EDGE); ex.More(); ex.Next())
        fill.Add(TopoDS::Edge(ex.Current()), GeomAbs_C0);
    kernel("the patch", [&] {
        fill.Build();
        return 0;
    });
    if (!fill.IsDone())
        throw FeatureError("the patch failed in the kernel");
    addSurface(ctx, fill.Face(), "the patch");
}

void buildOffset(BuildContext& ctx, const Json& d)
{
    const double distance = ctx.length(required(d, "distance"));
    if (std::abs(distance) < 1e-9)
        throw FeatureError("'distance' can't be zero");
    std::vector<TopoDS_Face> faces;
    for (const auto& h : ctx.resolve(required(d, "faces"), "faces"))
        for (int f : h.topo)
            faces.push_back(TopoDS::Face(h.body->topology()->faces(f + 1)));
    BRepOffsetAPI_MakeOffsetShape off;
    off.PerformBySimple(sewn(faces), distance);
    if (!off.IsDone())
        throw FeatureError("the offset failed in the kernel (too far for the faces' curvature?)");
    addSurface(ctx, off.Shape(), "the offset");
}

void buildFromMesh(BuildContext& ctx, const Json& d)
{
    const Body* body = ctx.state.body(required(d, "mesh").get<std::string>());
    if (!body)
        throw FeatureError("'mesh': no body " + d["mesh"].dump());
    std::array<std::array<double, 3>, 2> box{};
    if (d.contains("box"))
        for (size_t i = 0; i < 2; ++i)
            for (size_t k = 0; k < 3; ++k)
                box[i][k] = d["box"].at(i).at(k).get<double>();
    TopoDS_Shape shape;
    try {
        const auto region = cc::kernel::meshRegion(body->shape, d.contains("box") ? &box : nullptr,
                                                   d.contains("face") && d["face"].is_number_integer() ? d["face"].get<int>() : -1);
        shape = cc::kernel::heightFieldSurface(region, d.value("grid", 0), d.value("smooth", 0.01), d.value("extend", 0.0));
    } catch (const cc::kernel::ExchangeError& e) {
        throw FeatureError(e.what());
    }
    addSurface(ctx, shape, "the surface");
}

void buildSurface(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string kind = required(d, "kind").get<std::string>();
    kernel("the surface", [&] {
        if (kind == "extrude")
            buildExtrude(ctx, d);
        else if (kind == "revolve")
            buildRevolve(ctx, d);
        else if (kind == "sweep")
            buildSweep(ctx, d);
        else if (kind == "loft")
            buildLoft(ctx, d);
        else if (kind == "patch")
            buildPatch(ctx, d);
        else if (kind == "offset")
            buildOffset(ctx, d);
        else if (kind == "from_mesh")
            buildFromMesh(ctx, d);
        else
            throw FeatureError("'kind' must be extrude, revolve, sweep, loft, patch, offset or from_mesh");
        return 0;
    });
}

// ---- Trim

std::vector<Body> surfaceTargets(BuildContext& ctx, const Json& d)
{
    std::vector<Body> out;
    for (const Body* b : participants(ctx, d))
        if (!cc::kernel::isMeshShape(b->shape))
            out.push_back(*b);
    if (out.empty())
        throw FeatureError("'bodies': give the surfaces");
    return out;
}

// What to cut with: a big flat face for a plane, the faces themselves, or curves drawn out along their sketch's normal.
TopoDS_Shape trimTool(BuildContext& ctx, const Json& d, double size)
{
    BRep_Builder b;
    TopoDS_Compound all;
    b.MakeCompound(all);
    bool any = false;
    if (d.contains("tool") && !d["tool"].is_null()) {
        const Json& t = d["tool"];
        if (t.is_object() && (t.contains("face") || t.contains("edge"))) {
            for (const auto& h : ctx.resolve(t, "tool"))
                for (int f : h.topo)
                    b.Add(all, h.body->topology()->faces(f + 1));
        } else {
            const gp_Pln pl(ctx.plane(t, "tool"));
            b.Add(all, BRepBuilderAPI_MakeFace(pl, -size, size, -size, size).Face());
        }
        any = true;
    }
    if (d.contains("tool_bodies") && d["tool_bodies"].is_array())
        for (const Json& id : d["tool_bodies"]) {
            const Body* tool = ctx.state.body(id.get<std::string>());
            if (!tool)
                throw FeatureError("'tool_bodies': no body " + id.dump());
            b.Add(all, tool->shape);
            any = true;
        }
    if (d.contains("curves") && !d["curves"].is_null()) {
        const auto wires = chainsOf(ctx, d["curves"], "curves");
        const gp_Dir dir = naturalDirection(ctx, d["curves"], wires, "curves");
        for (const TopoDS_Wire& w : wires) {
            gp_Trsf back;
            back.SetTranslation(gp_Vec(dir) * -size);
            BRepPrimAPI_MakePrism prism(BRepBuilderAPI_Transform(w, back, true).Shape(), gp_Vec(dir) * (2 * size), false, true);
            if (prism.IsDone())
                b.Add(all, prism.Shape());
        }
        any = true;
    }
    if (!any)
        throw FeatureError("'tool': a plane, a face, a body or curves to cut with");
    return all;
}

// The pieces a split left, joined across edges that aren't on the tool.
std::vector<std::vector<TopoDS_Face>> piecesOf(const TopoDS_Shape& result, const TopoDS_Shape& tool)
{
    const std::vector<TopoDS_Face> faces = facesOf(result);
    TopTools_IndexedDataMapOfShapeListOfShape edges;
    TopExp::MapShapesAndAncestors(result, TopAbs_EDGE, TopAbs_FACE, edges);
    std::vector<int> parent(faces.size());
    std::iota(parent.begin(), parent.end(), 0);
    const auto root = [&](int a) {
        while (parent[size_t(a)] != a)
            a = parent[size_t(a)] = parent[size_t(parent[size_t(a)])];
        return a;
    };
    const auto indexOf = [&](const TopoDS_Shape& f) {
        for (size_t i = 0; i < faces.size(); ++i)
            if (faces[i].IsSame(f))
                return int(i);
        return -1;
    };
    for (int i = 1; i <= edges.Extent(); ++i) {
        const TopTools_ListOfShape& around = edges(i);
        if (around.Extent() < 2)
            continue;
        BRepAdaptor_Curve c(TopoDS::Edge(edges.FindKey(i)));
        const gp_Pnt mid = c.Value(0.5 * (c.FirstParameter() + c.LastParameter()));
        BRepExtrema_DistShapeShape dist(BRepBuilderAPI_MakeVertex(mid).Vertex(), tool);
        if (dist.IsDone() && dist.Value() < 1e-5)
            continue;   // along the cut: the two sides of it
        int first = -1;
        for (const TopoDS_Shape& f : around) {
            const int fi = indexOf(f);
            if (fi < 0)
                continue;
            if (first < 0)
                first = fi;
            else
                parent[size_t(root(fi))] = root(first);
        }
    }
    std::map<int, std::vector<TopoDS_Face>> groups;
    for (size_t i = 0; i < faces.size(); ++i)
        groups[root(int(i))].push_back(faces[i]);
    std::vector<std::vector<TopoDS_Face>> out;
    for (auto& [r, g] : groups)
        out.push_back(std::move(g));
    return out;
}

void buildTrim(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    for (const Body& target : surfaceTargets(ctx, d)) {
        Bnd_Box box;
        BRepBndLib::Add(target.shape, box);
        const double size = std::sqrt(box.SquareExtent()) * 4 + 10;
        const TopoDS_Shape tool = trimTool(ctx, d, size);
        BRepAlgoAPI_Splitter split;
        TopTools_ListOfShape args, tools;
        args.Append(target.shape);
        tools.Append(tool);
        split.SetArguments(args);
        split.SetTools(tools);
        split.Build();
        if (!split.IsDone() || split.HasErrors())
            throw FeatureError("the trim failed in the kernel");
        auto pieces = piecesOf(split.Shape(), tool);
        if (pieces.size() < 2) {
            ctx.warn(target.name + ": the tool doesn't divide it");
            continue;
        }
        std::vector<double> areas;
        for (const auto& p : pieces) {
            double a = 0;
            for (const TopoDS_Face& f : p)
                a += areaOf(f);
            areas.push_back(a);
        }
        std::vector<char> gone(pieces.size(), 0);
        if (d.contains("remove") && d["remove"].is_array() && !d["remove"].empty()) {
            for (const Json& at : d["remove"]) {
                if (!at.is_array() || at.size() != 3)
                    throw FeatureError("'remove': points [x, y, z]");
                const gp_Pnt p(at[0].get<double>(), at[1].get<double>(), at[2].get<double>());
                size_t best = 0;
                double bestD = 1e300;
                for (size_t i = 0; i < pieces.size(); ++i)
                    for (const TopoDS_Face& f : pieces[i]) {
                        BRepExtrema_DistShapeShape dist(BRepBuilderAPI_MakeVertex(p).Vertex(), f);
                        if (dist.IsDone() && dist.Value() < bestD) {
                            bestD = dist.Value();
                            best = i;
                        }
                    }
                gone[best] = 1;
            }
        } else {
            const std::string keep = stringOr(d, "keep", "larger");
            if (keep != "larger" && keep != "smaller")
                throw FeatureError("'keep' must be larger or smaller");
            const size_t biggest = size_t(std::max_element(areas.begin(), areas.end()) - areas.begin());
            for (size_t i = 0; i < pieces.size(); ++i)
                gone[i] = (keep == "larger") == (i != biggest);
        }
        std::vector<TopoDS_Face> kept;
        for (size_t i = 0; i < pieces.size(); ++i)
            if (!gone[i])
                kept.insert(kept.end(), pieces[i].begin(), pieces[i].end());
        if (kept.empty())
            throw FeatureError("that would leave nothing of " + target.name);
        ctx.setBody(target, {sewn(kept), nullptr});
    }
}

// ---- Untrim and extend: a face rebuilt, and put back among its neighbours.

void replaceFaces(BuildContext& ctx, const Body& body, const std::vector<std::pair<TopoDS_Face, TopoDS_Face>>& swaps)
{
    std::vector<TopoDS_Face> faces = facesOf(body.shape);
    for (TopoDS_Face& f : faces)
        for (const auto& [from, to] : swaps)
            if (f.IsSame(from))
                f = to;
    ctx.setBody(body, {sewn(faces), nullptr});
}

void buildUntrim(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string mode = stringOr(d, "mode", "holes");
    if (mode != "holes" && mode != "all")
        throw FeatureError("'mode' must be holes or all");
    std::map<std::string, std::vector<std::pair<TopoDS_Face, TopoDS_Face>>> byBody;
    std::map<std::string, Body> bodies;
    for (const auto& h : ctx.resolve(required(d, "faces"), "faces"))
        for (int fi : h.topo) {
            const TopoDS_Face face = TopoDS::Face(h.body->topology()->faces(fi + 1));
            const Handle(Geom_Surface) surface = BRep_Tool::Surface(face);
            if (surface.IsNull())
                throw FeatureError("'faces': that face has no surface");
            TopoDS_Face made;
            if (mode == "holes") {
                BRepBuilderAPI_MakeFace mk(surface, cc::kernel::outerWire(face), true);
                if (!mk.IsDone())
                    throw FeatureError("the untrim failed in the kernel");
                made = mk.Face();
            } else {
                double u0, u1, v0, v1;
                surface->Bounds(u0, u1, v0, v1);
                // An endless surface goes as far as its face did, half as far again.
                double fu0, fu1, fv0, fv1;
                BRepTools::UVBounds(face, fu0, fu1, fv0, fv1);
                const double du = 0.5 * (fu1 - fu0), dv = 0.5 * (fv1 - fv0);
                u0 = std::max(u0, fu0 - du), u1 = std::min(u1, fu1 + du);
                v0 = std::max(v0, fv0 - dv), v1 = std::min(v1, fv1 + dv);
                BRepBuilderAPI_MakeFace mk(surface, u0, u1, v0, v1, 1e-6);
                if (!mk.IsDone())
                    throw FeatureError("the untrim failed in the kernel");
                made = mk.Face();
            }
            byBody[h.body->id].push_back({face, made});
            bodies.emplace(h.body->id, *h.body);
        }
    for (const auto& [id, swaps] : byBody)
        replaceFaces(ctx, bodies.at(id), swaps);
}

void buildExtend(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double distance = ctx.length(required(d, "distance"));
    if (distance <= 0)
        throw FeatureError("'distance' must be above zero");
    struct Sides {
        TopoDS_Face face;
        bool u0 = false, u1 = false, v0 = false, v1 = false;
    };
    std::map<std::string, std::vector<Sides>> byBody;
    std::map<std::string, Body> bodies;
    for (const auto& h : ctx.resolve(required(d, "edges"), "edges")) {
        TopTools_IndexedDataMapOfShapeListOfShape edges;
        TopExp::MapShapesAndAncestors(h.body->shape, TopAbs_EDGE, TopAbs_FACE, edges);
        for (int ei : h.topo) {
            const TopoDS_Edge edge = TopoDS::Edge(h.body->topology()->edges(ei + 1));
            const int at = edges.FindIndex(edge);
            if (at == 0 || edges(at).Extent() != 1)
                throw FeatureError("'edges': extend takes a free edge, with a face on one side only");
            const TopoDS_Face face = TopoDS::Face(edges(at).First());
            double fu0, fu1, fv0, fv1;
            BRepTools::UVBounds(face, fu0, fu1, fv0, fv1);
            double f, l;
            const Handle(Geom2d_Curve) pc = BRep_Tool::CurveOnSurface(edge, face, f, l);
            if (pc.IsNull())
                throw FeatureError("'edges': that edge has no place on its face");
            const gp_Pnt2d m = pc->Value(0.5 * (f + l));
            auto& list = byBody[h.body->id];
            auto it = std::find_if(list.begin(), list.end(), [&](const Sides& s) { return s.face.IsSame(face); });
            if (it == list.end()) {
                list.push_back({face});
                it = list.end() - 1;
            }
            const double du = m.X() - fu0, dU = fu1 - m.X(), dv = m.Y() - fv0, dV = fv1 - m.Y();
            const double least = std::min({du, dU, dv, dV});
            (least == du ? it->u0 : least == dU ? it->u1 : least == dv ? it->v0 : it->v1) = true;
            bodies.emplace(h.body->id, *h.body);
        }
    }
    for (const auto& [id, list] : byBody) {
        std::vector<std::pair<TopoDS_Face, TopoDS_Face>> swaps;
        for (const Sides& s : list) {
            TopoDS_Face out;
            kernel("the extend", [&] {
                BRepLib::ExtendFace(s.face, distance, s.u0, s.u1, s.v0, s.v1, out);
                return 0;
            });
            if (out.IsNull())
                throw FeatureError("the extend failed in the kernel");
            swaps.push_back({s.face, out});
        }
        replaceFaces(ctx, bodies.at(id), swaps);
    }
}

// ---- Stitch

void buildStitch(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double tolerance = d.contains("tolerance") ? ctx.length(d["tolerance"]) : 1e-3;
    if (!std::isfinite(tolerance) || tolerance <= 0)
        throw FeatureError("'tolerance' must be above zero");
    const auto targets = surfaceTargets(ctx, d);
    BRepBuilderAPI_Sewing sew(tolerance);
    for (const Body& b : targets)
        sew.Add(b.shape);
    sew.Perform();
    TopoDS_Shape result = sew.SewedShape();
    // Anything closed is a solid now.
    std::vector<TopoDS_Shape> regions;
    Handle(ShapeBuild_ReShape) repairs = new ShapeBuild_ReShape;
    int shells = 0, solids = 0, open = 0;
    for (TopExp_Explorer ex(result, TopAbs_SHELL); ex.More(); ex.Next()) {
        TopoDS_Shell shell = TopoDS::Shell(ex.Current());
        ++shells;
        TopTools_IndexedDataMapOfShapeListOfShape edges;
        TopExp::MapShapesAndAncestors(shell, TopAbs_EDGE, TopAbs_FACE, edges);
        bool closed = true;
        for (int i = 1; i <= edges.Extent(); ++i)
            closed = closed && (edges(i).Extent() == 2 || BRep_Tool::Degenerated(TopoDS::Edge(edges.FindKey(i))));
        if (closed) {
            ShapeFix_Shell fix(shell);
            fix.SetContext(repairs);
            fix.Perform();
            shell = fix.Shell();
            shell.Closed(true);
            BRepBuilderAPI_MakeSolid mk(shell);
            if (mk.IsDone()) {
                TopoDS_Solid solid = mk.Solid();
                BRepClass3d_SolidClassifier c(solid);
                c.PerformInfinitePoint(1e-7);
                if (c.State() == TopAbs_IN)
                    solid = BRepBuilderAPI_MakeSolid(TopoDS::Shell(shell.Reversed())).Solid();
                if (!BRepCheck_Analyzer(solid).IsValid())
                    throw FeatureError("Stitch could not make a valid solid; check overlapping or non-manifold surfaces");
                regions.push_back(solid);
                ++solids;
                continue;
            }
        }
        regions.push_back(shell);
        ++open;
    }
    for (TopExp_Explorer ex(result, TopAbs_FACE, TopAbs_SHELL); ex.More(); ex.Next()) {
        regions.push_back(ex.Current());
        ++open;
    }
    if (shells + open == 0)
        throw FeatureError("nothing to stitch");
    if (open)
        ctx.warn("Stitch left " + std::to_string(open) + " open surface(s); patch the open boundaries to make a solid");
    // Each disconnected region is independent. A compound containing a solid
    // and an open sheet would otherwise masquerade as one solid in the browser
    // and admit the sheet to solid-only operations.
    TopTools_IndexedMapOfShape sourceFaces;
    std::vector<size_t> owners;
    auto names = std::make_shared<FaceNames>();
    for (size_t i = 0; i < targets.size(); ++i)
        for (const auto& face : facesOf(targets[i].shape)) {
            const auto sewnFace = sew.IsModifiedSubShape(face) ? sew.ModifiedSubShape(face) :
                                  sew.IsModified(face) ? sew.Modified(face) : face;
            const auto mapped = repairs->Apply(sewnFace);
            for (TopExp_Explorer ex(mapped, TopAbs_FACE); ex.More(); ex.Next()) {
                if (!sourceFaces.Contains(ex.Current())) {
                    sourceFaces.Add(ex.Current());
                    owners.push_back(i);
                }
                if (targets[i].names)
                    if (const auto* tags = targets[i].names->find(face))
                        names->add(ex.Current(), *tags);
            }
        }
    std::vector<bool> retained(targets.size(), false);
    for (const auto& region : regions) {
        size_t owner = targets.size();
        for (TopExp_Explorer ex(region, TopAbs_FACE); ex.More(); ex.Next())
            if (const int at = sourceFaces.FindIndex(ex.Current()); at && !retained[owners[size_t(at - 1)]])
                owner = std::min(owner, owners[size_t(at - 1)]);
        if (owner < targets.size()) {
            ctx.setBody(targets[owner], {region, names});
            retained[owner] = true;
        } else
            ctx.addBody(region, names);
    }
    for (size_t i = 0; i < targets.size(); ++i)
        if (!retained[i])
            ctx.state.replaceBody(targets[i].id, nullptr);
    ctx.record.details["stitch"] = {{"solids", solids}, {"surfaces", open},
                                     {"free_edges", sew.NbFreeEdges()}, {"tolerance", tolerance}};
}

void buildUnstitch(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    for (const Body& b : surfaceTargets(ctx, d)) {
        const auto faces = facesOf(b.shape);
        if (faces.size() < 2) {
            ctx.warn(b.defaultName() + " has only the one face");
            continue;
        }
        ctx.setBody(b, {faces[0], nullptr});
        for (size_t i = 1; i < faces.size(); ++i)
            ctx.addBody(faces[i]);
    }
}

FeatureType surfaceType(const char* type, const char* prefix, void (*build)(BuildContext&), std::vector<DimensionField> dims)
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.dimensions = dims;
    t.build = build;
    t.validate = [type = std::string(type)](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError(type + " data must be an object");
    };
    t.expressions = [dims](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dims)
            if (d.contains(dim.key) && !d[dim.key].is_null())
                visit(d[dim.key], dim.unit);
    };
    t.references = [](const Json& d) {
        std::vector<std::string> ids;
        const std::function<void(const Json&)> walk = [&](const Json& j) {
            if (j.is_object()) {
                if (j.contains("sketch") && j["sketch"].is_string())
                    ids.push_back(j["sketch"].get<std::string>());
            } else if (j.is_array()) {
                for (const Json& x : j)
                    walk(x);
            }
        };
        for (const char* key : {"curves", "path", "sections", "guides", "rails", "centerline"})
            if (d.contains(key))
                walk(d[key]);
        for (const char* key : {"axis", "along", "tool"})
            if (d.contains(key) && d[key].is_string()) {
                const std::string s = d[key].get<std::string>();
                if (s != "X" && s != "Y" && s != "Z" && s != "XY" && s != "XZ" && s != "YZ" && s != "O")
                    ids.push_back(s);
            } else if (d.contains(key)) {
                walk(d[key]);
            }
        return ids;
    };
    return t;
}

} // namespace

std::vector<FeatureType> makeSurfaceFeatureTypes()
{
    std::vector<FeatureType> out;
    out.push_back(surfaceType("surface", "Surface", buildSurface,
                              {{"distance", UnitKind::Length}, {"distance2", UnitKind::Length}, {"angle", UnitKind::Angle},
                               {"guide_tolerance", UnitKind::Length}, {"fit", UnitKind::Length}}));
    out.push_back(surfaceType("surface_trim", "Trim", buildTrim, {}));
    out.push_back(surfaceType("surface_untrim", "Untrim", buildUntrim, {}));
    out.push_back(surfaceType("surface_extend", "Extend", buildExtend, {{"distance", UnitKind::Length}}));
    out.push_back(surfaceType("surface_stitch", "Stitch", buildStitch, {{"tolerance", UnitKind::Length}}));
    out.push_back(surfaceType("surface_unstitch", "Unstitch", buildUnstitch, {}));
    return out;
}

} // namespace cc::doc::features
