#include "Advanced.h"
#include <BRepBuilderAPI_NurbsConvert.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepOffsetAPI_MakeOffsetShape.hxx>
#include <BRepTools.hxx>
#include <BRepTools_Modification.hxx>
#include <BRepTools_Modifier.hxx>
#include <BRep_Tool.hxx>
#include <GeomConvert.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <ShapeFix_Shape.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS_Vertex.hxx>
#include <algorithm>

namespace cc::doc::features {
void buildSculptedFace(BuildContext&, bool);
namespace {
using namespace advanced;
void indent(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    const auto* target = resolveBody(ctx, required(d, "target").get<std::string>());
    if (!target)
        throw FeatureError("Select the target body");
    Body original = *target;
    std::vector<TopoDS_Shape> tools;
    double clearance = d.contains("clearance") ? ctx.length(d["clearance"]) : 0.2;
    if (clearance < 0)
        throw FeatureError("Clearance cannot be negative");
    for (const auto* body : participants(ctx, d, "tools")) {
        if (body->id == original.id)
            throw FeatureError("The target body cannot be its own indent tool");
        if (clearance < 1e-9)
            tools.push_back(body->shape);
        else {
            BRepOffsetAPI_MakeOffsetShape op;
            op.PerformByJoin(body->shape, clearance, 1e-5, BRepOffset_Skin, false, false, GeomAbs_Arc, true);
            if (!op.IsDone())
                throw FeatureError("The tool cannot be offset by this clearance");
            tools.push_back(op.Shape());
        }
    }
    if (tools.empty())
        throw FeatureError("Choose an indent tool body");
    auto tool = fuseAll(tools);
    auto mode = d.value("mode", std::string("cut"));
    if (mode == "cut") {
        auto result = booleanNamed(BoolOp::Cut, original.named(), {{tool, nullptr}}, ctx.feature.id);
        replaceWithSolids(ctx, original, result, "indent", true);
    } else if (mode == "pocket") {
        double wall = positive(ctx, d, "thickness", 1);
        BRepOffsetAPI_MakeOffsetShape offset;
        offset.PerformByJoin(tool, wall, 1e-5, BRepOffset_Skin, false, false, GeomAbs_Arc, true);
        if (!offset.IsDone())
            throw FeatureError("Cannot create the requested pocket wall thickness");
        auto envelope = booleanNamed(BoolOp::Fuse, original.named(), {{offset.Shape(), nullptr}}, ctx.feature.id);
        auto result = booleanNamed(BoolOp::Cut, envelope, {{tool, nullptr}}, ctx.feature.id);
        replaceWithSolids(ctx, original, result, "indent", true);
    } else
        throw FeatureError("Indent mode must be cut or pocket");
}

// NURBS deformation keeps the original UV parameterization and pcurves. Refinement is driven by
// the measured error against the requested spatial mapping, rather than a fixed control net.
class Warp final : public BRepTools_Modification {
  public:
    std::function<gp_Pnt(const gp_Pnt&)> map;
    double tolerance = 0.01, worst = 0;
    bool NewSurface(const TopoDS_Face& f, Handle(Geom_Surface) & result, TopLoc_Location& location, double& tol,
                    bool& reverseWires, bool& reverseFace) override
    {
        auto original = BRep_Tool::Surface(f);
        double u0, u1, v0, v1;
        BRepTools::UVBounds(f, u0, u1, v0, v1);
        auto base = GeomConvert::SurfaceToBSplineSurface(new Geom_RectangularTrimmedSurface(original, u0, u1, v0, v1));
        for (int n = 4; n <= 128; n *= 2) {
            auto net = Handle(Geom_BSplineSurface)::DownCast(base->Copy());
            // Linear surfaces need a cubic basis to represent bending without many planar strips.
            net->IncreaseDegree(std::max(3, net->UDegree()), std::max(3, net->VDegree()));
            for (int i = 1; i < n; ++i) {
                net->InsertUKnot(u0 + (u1 - u0) * i / n, 1, 1e-10);
                net->InsertVKnot(v0 + (v1 - v0) * i / n, 1, 1e-10);
            }
            for (int i = 1; i <= net->NbUPoles(); ++i)
                for (int j = 1; j <= net->NbVPoles(); ++j)
                    net->SetPole(i, j, map(net->Pole(i, j)));
            double error = 0;
            for (int i = 0; i <= 2 * n; ++i)
                for (int j = 0; j <= 2 * n; ++j) {
                    double u = u0 + (u1 - u0) * i / (2 * n), v = v0 + (v1 - v0) * j / (2 * n);
                    error = std::max(error, net->Value(u, v).Distance(map(original->Value(u, v))));
                }
            if (error <= tolerance * .25) {
                worst = std::max(worst, error);
                result = net;
                location = TopLoc_Location();
                tol = tolerance;
                reverseWires = reverseFace = false;
                return true;
            }
        }
        throw FeatureError("Flex could not meet the surface tolerance; reduce deformation or increase tolerance");
    }
    bool NewCurve(const TopoDS_Edge& e, Handle(Geom_Curve) & result, TopLoc_Location& location, double& tol) override
    {
        double a, b;
        auto original = BRep_Tool::Curve(e, a, b);
        if (original.IsNull())
            return false;
        auto base = GeomConvert::CurveToBSplineCurve(new Geom_TrimmedCurve(original, a, b));
        for (int n = 4; n <= 1024; n *= 2) {
            auto curve = Handle(Geom_BSplineCurve)::DownCast(base->Copy());
            curve->IncreaseDegree(std::max(3, curve->Degree()));
            for (int i = 1; i < n; ++i)
                curve->InsertKnot(a + (b - a) * i / n, 1, 1e-10);
            for (int i = 1; i <= curve->NbPoles(); ++i)
                curve->SetPole(i, map(curve->Pole(i)));
            double error = 0;
            for (int i = 0; i <= 2 * n; ++i) {
                double t = a + (b - a) * i / (2 * n);
                error = std::max(error, curve->Value(t).Distance(map(original->Value(t))));
            }
            if (error <= tolerance * .25) {
                worst = std::max(worst, error);
                result = curve;
                location = TopLoc_Location();
                tol = tolerance;
                return true;
            }
        }
        throw FeatureError("Flex could not meet the curve tolerance");
    }
    bool NewPoint(const TopoDS_Vertex& v, gp_Pnt& p, double& tol) override
    {
        p = map(BRep_Tool::Pnt(v));
        tol = tolerance;
        return true;
    }
    bool NewCurve2d(const TopoDS_Edge&, const TopoDS_Face&, const TopoDS_Edge&, const TopoDS_Face&,
                    Handle(Geom2d_Curve) &, double&) override
    {
        return false;
    }
    bool NewParameter(const TopoDS_Vertex&, const TopoDS_Edge&, double&, double&) override { return false; }
    GeomAbs_Shape Continuity(const TopoDS_Edge& e, const TopoDS_Face& a, const TopoDS_Face& b, const TopoDS_Edge&,
                             const TopoDS_Face&, const TopoDS_Face&) override
    {
        return BRep_Tool::Continuity(e, a, b);
    }
};

void flex(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    const auto frame = ctx.plane(d.value("plane", Json("XY")));
    double start = d.contains("start") ? ctx.length(d["start"]) : 0, end = ctx.length(required(d, "end"));
    if (end <= start + 1e-7)
        throw FeatureError("Flex end must be greater than start");
    double length = end - start, angle = d.contains("angle") ? ctx.angle(d["angle"]) : 0,
           amount = d.contains("amount") ? ctx.length(d["amount"]) : 0;
    double factor = d.contains("factor") ? ctx.number(d["factor"]) : 1;
    auto mode = d.value("mode", std::string("bend"));
    if (mode != "bend" && mode != "twist" && mode != "taper" && mode != "stretch")
        throw FeatureError("Unknown flex mode");
    if ((mode == "taper" && factor <= 0) || (mode == "stretch" && length + amount <= 0))
        throw FeatureError("Flex would invert the body");
    std::vector<Body> originals;
    for (const auto* b : participants(ctx, d))
        originals.push_back(*b);
    if (originals.empty())
        throw FeatureError("Select bodies to flex");
    for (const auto& body : originals) {
        Handle(Warp) warp = new Warp;
        warp->tolerance = positive(ctx, d, "tolerance", 0.01);
        warp->map = [=](const gp_Pnt& p) {
            gp_Vec v(frame.Location(), p);
            double x = v.Dot(gp_Vec(frame.XDirection())), y = v.Dot(gp_Vec(frame.YDirection())),
                   z = v.Dot(gp_Vec(frame.Direction()));
            double q = std::clamp((z - start) / length, 0.0, 1.0);
            if (mode == "twist") {
                double a = angle * q, xx = x * std::cos(a) - y * std::sin(a);
                y = x * std::sin(a) + y * std::cos(a);
                x = xx;
            } else if (mode == "taper") {
                double scale = 1 + (factor - 1) * q;
                x *= scale;
                y *= scale;
            } else if (mode == "stretch")
                z += amount * q;
            else if (std::abs(angle) > 1e-10) {
                double r = length / angle, a = angle * q, tail = z - start - q * length;
                if (std::abs(x) >= std::abs(r))
                    throw FeatureError("Bend radius is smaller than the body's radial extent");
                double xx = r - (r - x) * std::cos(a) + tail * std::sin(a);
                z = start + (r - x) * std::sin(a) + tail * std::cos(a);
                x = xx;
            }
            return frame.Location().Translated(gp_Vec(frame.XDirection()) * x + gp_Vec(frame.YDirection()) * y +
                                               gp_Vec(frame.Direction()) * z);
        };
        BRepBuilderAPI_NurbsConvert nurbs(body.shape, true);
        BRepTools_Modifier modifier(nurbs.Shape());
        modifier.Perform(warp);
        if (!modifier.IsDone())
            throw FeatureError("Flex could not rebuild this body");
        auto shape = modifier.ModifiedShape(nurbs.Shape());
        ShapeFix_Shape fix(shape);
        fix.SetPrecision(warp->tolerance);
        fix.SetMaxTolerance(warp->tolerance * 2);
        fix.Perform();
        shape = fix.Shape();
        if (!BRepCheck_Analyzer(shape).IsValid() || (!body.isSurface() && solidsOf(shape).empty()))
            throw FeatureError("Flex produced an invalid body; reduce the deformation");
        Handle(BRepTools_History) history = new BRepTools_History;
        for (TopExp_Explorer faces(body.shape, TopAbs_FACE); faces.More(); faces.Next()) {
            auto changed = modifier.ModifiedShape(nurbs.ModifiedShape(faces.Current()));
            if (!fix.Context().IsNull())
                changed = fix.Context()->Apply(changed);
            for (TopExp_Explorer mapped(changed, TopAbs_FACE); mapped.More(); mapped.Next())
                if (!mapped.Current().IsSame(faces.Current()))
                    history->AddModified(faces.Current(), mapped.Current());
        }
        ctx.setBody(body, {shape, propagateNames(shape, {body.named()}, history, ctx.feature.id, "flex")});
        ctx.record.details["maximum_sampled_error"] = warp->worst;
    }
}
} // namespace

FeatureType makeShapeToolsType()
{
    FeatureType t;
    t.type = "shape_tools";
    t.namePrefix = "Shape";
    t.dimensions = {{"clearance", UnitKind::Length}, {"thickness", UnitKind::Length}, {"height", UnitKind::Length},
                    {"tolerance", UnitKind::Length}, {"start", UnitKind::Length},     {"end", UnitKind::Length},
                    {"amount", UnitKind::Length},    {"angle", UnitKind::Angle},      {"factor", UnitKind::Unitless}};
    t.build = [](BuildContext& c) {
        auto kind = c.feature.data.value("kind", "");
        if (kind == "indent")
            indent(c);
        else if (kind == "flex")
            flex(c);
        else if (kind == "dome")
            buildSculptedFace(c, true);
        else
            throw FeatureError("Unknown shape tool");
    };
    t.validate = [](const Json& d, const Definition&) { required(d, "kind"); };
    t.references = advanced::references;
    auto dims = t.dimensions;
    t.expressions = [dims](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dims)
            if (d.contains(dim.key))
                visit(d[dim.key], dim.unit);
    };
    return t;
}
} // namespace cc::doc::features
