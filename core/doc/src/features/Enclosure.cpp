// Parametric fastening and ventilation features, using the same exact boolean/history path as extrusions.
#include "Advanced.h"
#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepGProp.hxx>
#include <BRepOffsetAPI_MakeOffset.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <GProp_GProps.hxx>
#include <TopExp_Explorer.hxx>
#include <gp_Pln.hxx>

namespace cc::doc::features {
namespace {
using namespace advanced;
constexpr double pi = 3.14159265358979323846;
gp_Ax3 frame(BuildContext& ctx, const Json& d)
{
    const Json support = d.value("plane", Json("XY"));
    auto f = ctx.plane(support);
    if (support.is_object()) {
        const Json ref = support.contains("body") ? support : support.value("face", Json());
        if (!ref.is_null()) {
            GProp_GProps props;
            BRepGProp::SurfaceProperties(advanced::face(ctx, ref, "plane"), props);
            f.SetLocation(props.CentreOfMass());
        }
    }
    if (d.contains("center")) {
        const auto& p = d["center"];
        if (!p.is_array() || p.size() != 2)
            throw FeatureError("Center contains X and Y");
        f.SetLocation(f.Location().Translated(gp_Vec(f.XDirection()) * ctx.length(p[0]) +
                                              gp_Vec(f.YDirection()) * ctx.length(p[1])));
    }
    return f;
}
gp_Pnt point(const gp_Ax3& f, double x, double y, double z = 0)
{
    return f.Location().Translated(gp_Vec(f.XDirection()) * x + gp_Vec(f.YDirection()) * y + gp_Vec(f.Direction()) * z);
}
TopoDS_Shape box(const gp_Ax3& f, double x, double y, double z, double w, double l, double h)
{
    return BRepPrimAPI_MakeBox(gp_Ax2(point(f, x, y, z), f.Direction(), f.XDirection()), w, l, h).Shape();
}
TopoDS_Wire rectangle(const gp_Ax3& f, double x0, double y0, double x1, double y1, double z)
{
    BRepBuilderAPI_MakePolygon p;
    for (const auto& q : {point(f, x0, y0, z), point(f, x1, y0, z), point(f, x1, y1, z), point(f, x0, y1, z)})
        p.Add(q);
    p.Close();
    return p.Wire();
}
TopoDS_Shape loft(const TopoDS_Wire& a, const TopoDS_Wire& b)
{
    BRepOffsetAPI_ThruSections op(true, true, 1e-6);
    op.AddWire(a);
    op.AddWire(b);
    op.Build();
    if (!op.IsDone())
        throw FeatureError("The drafted shape could not be built");
    return op.Shape();
}

void boss(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    const auto f = frame(ctx, d);
    double h = positive(ctx, d, "height", 10), r = positive(ctx, d, "diameter", 8) / 2;
    double bore = d.contains("bore") ? ctx.length(d["bore"]) / 2 : 1.5;
    double draft = d.contains("draft") ? ctx.angle(d["draft"]) : 0;
    double top = r - h * std::tan(draft);
    if (bore < 0 || top <= bore + 1e-5)
        throw FeatureError("Boss diameter and draft must leave material around the bore");
    gp_Ax2 axis(f.Location(), f.Direction(), f.XDirection());
    TopoDS_Shape shape = std::abs(top - r) < 1e-9 ? BRepPrimAPI_MakeCylinder(axis, r, h).Shape()
                                                  : BRepPrimAPI_MakeCone(axis, r, top, h).Shape();
    if (bore > 0)
        shape = boolean(BoolOp::Cut, shape, BRepPrimAPI_MakeCylinder(axis, bore, h).Shape());
    int n = count(ctx, d, "ribs", 4, 0, 32);
    double w = positive(ctx, d, "rib_width", 1.2), reach = positive(ctx, d, "rib_length", 5);
    std::vector<TopoDS_Shape> pieces{shape};
    for (int i = 0; i < n; ++i) {
        auto rf = f;
        rf.Rotate(gp_Ax1(f.Location(), f.Direction()), 2 * pi * i / n);
        BRepBuilderAPI_MakePolygon p;
        p.Add(point(rf, r - w, -w / 2, 0));
        p.Add(point(rf, r + reach, -w / 2, 0));
        p.Add(point(rf, r - w, -w / 2, h * .8));
        p.Close();
        pieces.push_back(
            BRepPrimAPI_MakePrism(BRepBuilderAPI_MakeFace(p.Wire()).Face(), gp_Vec(rf.YDirection()) * w).Shape());
    }
    applyTool(ctx, {fuseAll(pieces), nullptr}, d.value("op", std::string("join")), d);
}

void snap(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    auto f = frame(ctx, d);
    double h = positive(ctx, d, "height", 12), w = positive(ctx, d, "width", 6), t = positive(ctx, d, "thickness", 1.5);
    double over = positive(ctx, d, "overhang", 1), head = positive(ctx, d, "head_height", 3);
    double draft = d.contains("draft") ? ctx.angle(d["draft"]) : 0;
    double taper = h * std::tan(draft);
    if (head >= h || std::abs(taper) * 2 >= std::min(w, t))
        throw FeatureError("Hook height/draft leaves no usable stem");
    auto stem = loft(rectangle(f, -w / 2, -t / 2, w / 2, t / 2, 0),
                     rectangle(f, -w / 2 + taper, -t / 2 + taper, w / 2 - taper, t / 2 - taper, h));
    BRepBuilderAPI_MakePolygon p;
    p.Add(point(f, -w / 2, t / 2 - taper, h - head));
    p.Add(point(f, -w / 2, t / 2 + over, h - head));
    p.Add(point(f, -w / 2, t / 2 - taper, h));
    p.Close();
    auto headShape =
        BRepPrimAPI_MakePrism(BRepBuilderAPI_MakeFace(p.Wire()).Face(), gp_Vec(f.XDirection()) * w).Shape();
    auto hook = fuseAll({stem, headShape});
    Json targets = d;
    if (d.contains("receiver") && !d["receiver"].is_null() && d.value("op", std::string("join")) == "join") {
        const auto* receiver = resolveBody(ctx, d["receiver"].get<std::string>());
        if (!receiver)
            throw FeatureError("Select the receiving body");
        targets["bodies"] = Json::array();
        for (const auto* body : participants(ctx, d))
            if (body->id != receiver->id)
                targets["bodies"].push_back(body->id);
        if (targets["bodies"].empty())
            throw FeatureError("Join the hook to a body other than its receiver, or choose New Body");
    }
    applyTool(ctx, {hook, nullptr}, d.value("op", std::string("join")), targets);
    if (d.contains("receiver") && !d["receiver"].is_null()) {
        double gap = d.contains("clearance") ? ctx.length(d["clearance"]) : 0.2;
        if (gap < 0)
            throw FeatureError("Clearance cannot be negative");
        auto pocket =
            box(f, -w / 2 - gap, -t / 2 - gap, h - head - gap, w + 2 * gap, t + over + 2 * gap, head + 2 * gap);
        applyTool(ctx, {pocket, nullptr}, "cut", {{"bodies", Json::array({d["receiver"]})}});
    }
}

TopoDS_Wire offset(const TopoDS_Wire& w, double distance)
{
    if (std::abs(distance) < 1e-9)
        return w;
    BRepOffsetAPI_MakeOffset op(w, GeomAbs_Arc, false);
    op.Perform(distance);
    if (!op.IsDone())
        throw FeatureError("Rim offset failed; reduce width or clearance");
    std::vector<TopoDS_Wire> wires;
    for (TopExp_Explorer ex(op.Shape(), TopAbs_WIRE); ex.More(); ex.Next())
        wires.push_back(TopoDS::Wire(ex.Current()));
    if (op.Shape().ShapeType() == TopAbs_WIRE && wires.empty())
        wires.push_back(TopoDS::Wire(op.Shape()));
    if (wires.size() != 1)
        throw FeatureError("Rim offset splits into multiple loops; reduce width");
    return wires.front();
}
TopoDS_Shape band(const TopoDS_Wire& w, const gp_Dir& n, double width, double height, double inset, double draft)
{
    auto outer = offset(w, inset), inner = offset(w, inset - width);
    BRepBuilderAPI_MakeFace a(outer, true), b(inner, true);
    if (!a.IsDone() || !b.IsDone())
        throw FeatureError("Lip and Groove needs a planar closed loop");
    gp_Trsf up;
    up.SetTranslation(gp_Vec(n) * height);
    auto topOuter =
        TopoDS::Wire(BRepBuilderAPI_Transform(offset(w, inset - height * std::tan(draft)), up, true).Shape());
    auto topInner =
        TopoDS::Wire(BRepBuilderAPI_Transform(offset(w, inset - width + height * std::tan(draft)), up, true).Shape());
    if (width <= 2 * std::abs(height * std::tan(draft)))
        throw FeatureError("Draft consumes the lip width");
    return boolean(BoolOp::Cut, loft(outer, topOuter), loft(inner, topInner));
}
void lipGroove(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    auto wire = chainWire(ctx, required(d, "curves"), "curves");
    BRepBuilderAPI_MakeFace check(wire, true);
    if (!check.IsDone())
        throw FeatureError("Select a closed planar rim");
    BRepAdaptor_Surface surf(check.Face());
    auto normal = surf.Plane().Axis().Direction();
    if (d.value("reverse", false))
        normal.Reverse();
    double width = positive(ctx, d, "width", 1.5), height = positive(ctx, d, "height", 2);
    double gap = d.contains("clearance") ? ctx.length(d["clearance"]) : 0.2;
    double draft = d.contains("draft") ? ctx.angle(d["draft"]) : 0;
    if (gap < 0)
        throw FeatureError("Clearance cannot be negative");
    auto lip = band(wire, normal, width, height, 0, draft);
    auto groove = band(wire, normal, width + 2 * gap, height + gap, gap, draft);
    bool made = false;
    if (d.contains("lip_body") && !d["lip_body"].is_null()) {
        applyTool(ctx, {lip, nullptr}, "join", {{"bodies", Json::array({d["lip_body"]})}});
        made = true;
    }
    if (d.contains("groove_body") && !d["groove_body"].is_null()) {
        applyTool(ctx, {groove, nullptr}, "cut", {{"bodies", Json::array({d["groove_body"]})}});
        made = true;
    }
    if (!made)
        throw FeatureError("Choose the lip body, groove body, or both");
}

void vent(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    auto f = face(ctx, required(d, "boundary"), "boundary");
    BRepAdaptor_Surface surf(f);
    if (surf.GetType() != GeomAbs_Plane)
        throw FeatureError("Vent requires a planar boundary face");
    auto frame = surf.Plane().Position();
    double depth = positive(ctx, d, "depth", 3), rib = positive(ctx, d, "rib_width", 1.5),
           spar = positive(ctx, d, "spar_width", 1.5);
    int nx = count(ctx, d, "ribs", 4, 0, 100), ny = count(ctx, d, "spars", 2, 0, 100);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(f, u0, u1, v0, v1);
    if ((nx && rib >= (u1 - u0) / (nx + 1)) || (ny && spar >= (v1 - v0) / (ny + 1)))
        throw FeatureError("The grille bars leave no openings");
    gp_Dir normal = frame.Direction();
    if (f.Orientation() == TopAbs_REVERSED)
        normal.Reverse();
    // Cut inwards from the selected outside face; an explicit reverse is useful for an internal face.
    if (!d.value("reverse", false))
        normal.Reverse();
    double frameWidth = d.contains("frame_width") ? ctx.length(d["frame_width"]) : 2;
    if (frameWidth < 0)
        throw FeatureError("Frame width cannot be negative");
    TopoDS_Shape aperture = f;
    if (frameWidth > 1e-9) {
        GProp_GProps original;
        BRepGProp::SurfaceProperties(f, original);
        bool found = false;
        for (double direction : {-1.0, 1.0}) {
            try {
                auto inset =
                    BRepBuilderAPI_MakeFace(offset(BRepTools::OuterWire(f), direction * frameWidth), true).Face();
                GProp_GProps props;
                BRepGProp::SurfaceProperties(inset, props);
                if (props.Mass() > 1e-7 && props.Mass() < original.Mass() - 1e-7) {
                    aperture = boolean(BoolOp::Common, f, inset);
                    found = true;
                    break;
                }
            } catch (const Standard_Failure&) {
            } catch (const FeatureError&) {
            }
        }
        if (!found)
            throw FeatureError("Frame width leaves no usable vent opening");
    }
    auto opening = BRepPrimAPI_MakePrism(aperture, gp_Vec(normal) * depth).Shape();
    std::vector<TopoDS_Shape> bars;
    double low = gp_Vec(normal).Dot(gp_Vec(frame.Direction())) < 0 ? -depth : 0;
    for (int i = 1; i <= nx; ++i)
        bars.push_back(box(frame, u0 + (u1 - u0) * i / (nx + 1) - rib / 2, v0, low, rib, v1 - v0, depth));
    for (int i = 1; i <= ny; ++i)
        bars.push_back(box(frame, u0, v0 + (v1 - v0) * i / (ny + 1) - spar / 2, low, u1 - u0, spar, depth));
    auto tool = bars.empty() ? opening : boolean(BoolOp::Cut, opening, fuseAll(bars));
    double area = volumeOf(tool) / depth;
    ctx.record.details["open_area_mm2"] = area;
    GProp_GProps props;
    BRepGProp::SurfaceProperties(f, props);
    ctx.record.details["open_fraction"] = area / props.Mass();
    applyTool(ctx, {tool, nullptr}, "cut", d);
}
} // namespace

FeatureType makeEnclosureType()
{
    FeatureType t;
    t.type = "enclosure";
    t.namePrefix = "Enclosure";
    for (const char* key : {"height", "diameter", "bore", "rib_width", "rib_length", "width", "thickness", "overhang",
                            "head_height", "clearance", "depth", "spar_width", "frame_width"})
        t.dimensions.push_back({key, UnitKind::Length});
    t.dimensions.push_back({"draft", UnitKind::Angle});
    t.build = [](BuildContext& c) {
        auto kind = c.feature.data.value("kind", "");
        if (kind == "mounting_boss")
            boss(c);
        else if (kind == "snap_hook")
            snap(c);
        else if (kind == "lip_groove")
            lipGroove(c);
        else if (kind == "vent")
            vent(c);
        else
            throw FeatureError("Unknown enclosure feature");
    };
    t.validate = [](const Json& d, const Definition&) { required(d, "kind"); };
    t.references = references;
    auto dims = t.dimensions;
    t.expressions = [dims](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dims)
            if (d.contains(dim.key))
                visit(d[dim.key], dim.unit);
        for (const char* key : {"ribs", "spars"})
            if (d.contains(key))
                visit(d[key], UnitKind::Unitless);
        if (d.contains("center"))
            for (auto& v : d["center"])
                visit(v, UnitKind::Length);
    };
    return t;
}
} // namespace cc::doc::features
