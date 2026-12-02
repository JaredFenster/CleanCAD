// Pictures in the model, and standard parts.
//
// canvas {"image": <base64>, "size": [w, h] (pixels), "plane": <plane>, "width": <length>, "center"?: [u, v], "rotation"?: <angle>,
//         "opacity"?: 0..1, "flip"?: false}: a reference picture on a plane, to trace. Changes no geometry.
// decal  {"image", "size", "face": <face>, "width", "center"?: [u, v] (from the face's middle), "rotation"?, "opacity"?}:
//        a picture on a face, flat or curved (laid on along the face's normal at its middle). Changes no geometry.
// What the view draws: ModelState::pictures.
//
// standard_part: the standard parts library (StandardParts.cpp, whose header has its data): screws, nuts, washers, inserts,
//                clinch nuts, standoffs, bearings and pins, each able to cut its own hole.

#include "Common.h"
#include "StandardParts.h"

#include "cc/doc/Definition.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepFilletAPI_MakeChamfer.hxx>
#include <BRepGProp.hxx>
#include <BRepLProp_SLProps.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <GProp_GProps.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <gp_Ax2.hxx>
#include <gp_Pln.hxx>

#include <cmath>
#include <map>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

void pictureFields(BuildContext& ctx, const Json& d, Picture& p, const gp_Ax3& frameIn)
{
    const Json& size = required(d, "size");
    if (!size.is_array() || size.size() != 2 || size[0].get<double>() <= 0 || size[1].get<double>() <= 0)
        throw FeatureError("'size': the picture's [width, height] in pixels");
    if (!d.contains("image") || !d["image"].is_string() || d["image"].get<std::string>().empty())
        throw FeatureError("'image': the picture");
    p.width = ctx.length(required(d, "width"));
    if (p.width <= 0)
        throw FeatureError("'width' must be above zero");
    p.height = p.width * size[1].get<double>() / size[0].get<double>();
    p.opacity = d.contains("opacity") ? ctx.number(d["opacity"]) : 1.0;
    if (p.opacity < 0 || p.opacity > 1)
        throw FeatureError("'opacity' must be from 0 to 1");
    gp_Ax3 frame = frameIn;
    if (d.contains("center") && d["center"].is_array() && d["center"].size() == 2) {
        const gp_Vec shift = gp_Vec(frame.XDirection()) * ctx.length(d["center"][0]) + gp_Vec(frame.YDirection()) * ctx.length(d["center"][1]);
        frame.Translate(shift);
    }
    if (d.contains("rotation"))
        frame.Rotate(gp_Ax1(frame.Location(), frame.Direction()), ctx.angle(d["rotation"]));
    if (d.value("flip", false))
        frame.XReverse();
    p.frame = frame;
    p.feature = ctx.feature.id;
}

void buildCanvas(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    Picture p;
    pictureFields(ctx, d, p, ctx.plane(required(d, "plane")));
    ctx.state.pictures[ctx.feature.id] = p;
}

void buildDecal(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string mapping = d.value("mapping", "planar");
    if (mapping != "surface" && mapping != "planar") throw FeatureError("decal mapping must be surface or planar");
    const auto hits = ctx.resolve(required(d, "face"), "face");
    if (hits.empty() || hits[0].topo.empty())
        throw FeatureError("'face': the face it goes on");
    const Body& body = *hits[0].body;
    const TopoDS_Face face = TopoDS::Face(body.topology()->faces(hits[0].topo[0] + 1));
    if (!BRep_Tool::Surface(face))
        throw FeatureError("'face': a real face");
    // The middle of the face: on it, as far as a parameter's middle is.
    double u0, u1, v0, v1;
    BRepTools::UVBounds(face, u0, u1, v0, v1);
    BRepAdaptor_Surface s(face);
    BRepLProp_SLProps props(s, 0.5 * (u0 + u1), 0.5 * (v0 + v1), 1, 1e-6);
    if (!props.IsNormalDefined())
        throw FeatureError("'face': no normal at its middle");
    gp_Dir n = props.Normal();
    if (face.Orientation() == TopAbs_REVERSED)
        n.Reverse();
    gp_Pnt at = props.Value();
    GProp_GProps g;
    BRepGProp::SurfaceProperties(face, g);
    if (s.GetType() == GeomAbs_Plane)
        at = g.CentreOfMass();
    // Upright if it can be: the frame's y as near world Z as the face allows.
    gp_Dir up = std::abs(n.Z()) > 0.95 ? gp_Dir(0, 1, 0) : gp_Dir(0, 0, 1);
    const gp_Dir x = up.Crossed(n);
    Picture p;
    pictureFields(ctx, d, p, gp_Ax3(at, n, x));
    p.isDecal = true;
    p.body = body.id;
    p.faceTopo = hits[0].topo;
    ctx.state.pictures[ctx.feature.id] = p;
}

// ---- Standard parts (StandardParts.cpp)

void buildStandard(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    TopoDS_Shape part = standardPartShape(ctx, d);
    const gp_Ax3 frame = standardPartFrame(ctx, d);
    gp_Trsf t;
    t.SetDisplacement(gp_Ax3(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1), gp_Dir(1, 0, 0)), frame);
    if (t.Form() != gp_Identity)
        part = BRepBuilderAPI_Transform(part, t, true).Shape();
    if (solidsOf(part).empty())
        throw FeatureError("the part failed in the kernel");
    applyTool(ctx, {part, nullptr}, stringOr(d, "op", "new"), d);
}

FeatureType pictureType(const char* type, const char* prefix, void (*build)(BuildContext&))
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.build = build;
    t.dimensions = {{"width", UnitKind::Length}, {"rotation", UnitKind::Angle}};
    t.validate = [type = std::string(type)](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError(type + " data must be an object");
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& [k, u] : {std::pair{"width", UnitKind::Length}, std::pair{"rotation", UnitKind::Angle}, std::pair{"opacity", UnitKind::Unitless},
                                   std::pair{"length", UnitKind::Length}, std::pair{"sheet", UnitKind::Length}})
            if (d.contains(k) && !d[k].is_null())
                visit(d[k], u);
        if (d.contains("center") && d["center"].is_array())
            for (Json& v : d["center"])
                visit(v, UnitKind::Length);
        // (A standard part's cut: its depth unless "all", the clearance it adds.)
        if (d.contains("cut") && d["cut"].is_object()) {
            Json& c = d["cut"];
            if (c.contains("depth") && !c["depth"].is_null() && c["depth"] != "all")
                visit(c["depth"], UnitKind::Length);
            if (c.contains("clearance") && !c["clearance"].is_null())
                visit(c["clearance"], UnitKind::Length);
        }
    };
    return t;
}

} // namespace

std::vector<FeatureType> makePictureFeatureTypes()
{
    std::vector<FeatureType> out;
    out.push_back(pictureType("canvas", "Canvas", buildCanvas));
    out.push_back(pictureType("decal", "Decal", buildDecal));
    FeatureType part = pictureType("standard_part", "Standard Part", buildStandard);
    part.dimensions = {{"length", UnitKind::Length}};
    out.push_back(part);
    return out;
}

} // namespace cc::doc::features
