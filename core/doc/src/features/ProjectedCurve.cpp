// Project a planar sketch onto trimmed faces, or intersect the normal extrusions of two sketches.
#include "Common.h"
#include "cc/doc/Definition.h"
#include "cc/doc/Assembly.h"

#include <BRepAlgoAPI_Section.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <ShapeAnalysis_FreeBounds.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_HSequenceOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>

#include <algorithm>
#include <array>
#include <cmath>

namespace cc::doc::features {
namespace {

struct Source {
    gp_Ax3 frame;
    std::vector<TopoDS_Edge> edges;
};

gp_Trsf placement(const BuildContext& ctx, const Json& ref, const std::string& owner)
{
    if (ref.contains("context"))
        return contextTrsf(ref["context"]);
    // An explicitly captured occurrence without a context has the identity relative placement.
    if (ref.contains("occurrence") || owner == ctx.feature.component)
        return {};
    const auto placed = storedPlacement(ctx.def);
    return componentPlacement(ctx.def, placed.get(), ctx.feature.component).Inverted() * componentPlacement(ctx.def, placed.get(), owner);
}

Source source(BuildContext& ctx, const Json& ref, const char* field)
{
    const auto& g = sketchFor(ctx, ref, field);
    if (!g.solved)
        throw FeatureError(std::string("'") + field + "' must be a planar sketch");
    Source out{g.frame, g.edges};
    if (out.edges.empty())
        throw FeatureError(std::string("'") + field + "' has no non-construction curves");
    const auto feature = ctx.def.feature(g.featureId);
    const gp_Trsf tr = placement(ctx, ref, feature ? feature->component : std::string());
    out.frame.Transform(tr);
    for (auto& edge : out.edges)
        edge = TopoDS::Edge(BRepBuilderAPI_Transform(edge, tr, true).Shape());
    return out;
}

TopoDS_Shape curtain(const Source& s, const gp_Dir& direction, double lo, double hi)
{
    BRep_Builder builder;
    TopoDS_Compound result;
    builder.MakeCompound(result);
    gp_Trsf shift;
    shift.SetTranslation(gp_Vec(direction) * lo);
    for (const auto& edge : s.edges) {
        const auto start = BRepBuilderAPI_Transform(edge, shift, true).Shape();
        BRepPrimAPI_MakePrism prism(start, gp_Vec(direction) * (hi - lo), true);
        if (!prism.IsDone())
            throw FeatureError("The sketch could not be projected in this direction");
        builder.Add(result, prism.Shape());
    }
    return result;
}

std::array<double, 6> bounds(const TopoDS_Shape& shape)
{
    Bnd_Box box;
    BRepBndLib::AddOptimal(shape, box, false, false);
    std::array<double, 6> out{};
    if (!box.IsVoid())
        box.Get(out[0], out[1], out[2], out[3], out[4], out[5]);
    return out;
}

void buildProjectedCurve(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string mode = d.value("mode", std::string("faces"));
    if (mode != "faces" && mode != "sketches")
        throw FeatureError("Projection type must be 'faces' or 'sketches'");
    const Source a = source(ctx, required(d, "source"), "source");
    BRep_Builder builder;
    TopoDS_Compound targets;
    builder.MakeCompound(targets);
    Source b;
    double sine = 1;
    if (mode == "sketches") {
        b = source(ctx, required(d, "target"), "target");
        sine = gp_Vec(a.frame.Direction()).Crossed(gp_Vec(b.frame.Direction())).Magnitude();
        if (sine < 1e-7)
            throw FeatureError("Sketch on sketch needs sketches on non-parallel planes");
        for (const auto& edge : b.edges)
            builder.Add(targets, edge);
    } else {
        const Json& faces = required(d, "faces");
        const Json refs = faces.is_array() ? faces : Json::array({faces});
        const auto hits = ctx.resolve(faces, "faces");
        size_t count = 0;
        for (const auto& hit : hits) {
            if (!hit.body || hit.kind != RefKind::Face)
                throw FeatureError("Projection faces must be faces of a solid or surface body");
            for (int index : hit.topo) {
                TopoDS_Shape face = hit.body->topology()->faces(index + 1);
                const auto& ref = refs.at(size_t(hit.source));
                face = BRepBuilderAPI_Transform(face, placement(ctx, ref, hit.body->owner), true).Shape();
                builder.Add(targets, face);
                ++count;
            }
        }
        if (!count)
            throw FeatureError("Select at least one projection face");
    }
    // Enclose all finite inputs. For oblique sketch planes the intersection can lie farther away by 1/sin(angle).
    Bnd_Box box;
    BRepBndLib::AddOptimal(targets, box, false, false);
    for (const auto& edge : a.edges)
        BRepBndLib::AddOptimal(edge, box, false, false);
    double x0, y0, z0, x1, y1, z1;
    box.Get(x0, y0, z0, x1, y1, z1);
    const double reach = (4 * gp_Pnt(x0, y0, z0).Distance(gp_Pnt(x1, y1, z1)) + 10) / sine;
    gp_Dir direction = a.frame.Direction();
    double lo = -reach, hi = reach;
    if (mode == "faces") {
        if (d.contains("direction") && !d["direction"].is_null())
            direction = ctx.direction(d["direction"], "direction");
        if (std::abs(direction.Dot(a.frame.Direction())) < 1e-7)
            throw FeatureError("Projection direction must not lie in the sketch plane");
        if (d.value("reverse", false))
            direction.Reverse();
        if (!d.value("both_directions", false))
            lo = 0;
    } else {
        targets = TopoDS::Compound(curtain(b, b.frame.Direction(), -reach, reach));
    }
    const TopoDS_Shape sheets = curtain(a, direction, lo, hi);
    BRepAlgoAPI_Section section(sheets, targets, false);
    section.Approximation(true);
    section.ComputePCurveOn1(true);
    section.ComputePCurveOn2(true);
    section.Build();
    if (!section.IsDone())
        throw FeatureError("The projected curve could not be computed");
    Handle(TopTools_HSequenceOfShape) input = new TopTools_HSequenceOfShape;
    for (TopExp_Explorer ex(section.Shape(), TopAbs_EDGE); ex.More(); ex.Next()) {
        GProp_GProps props;
        BRepGProp::LinearProperties(ex.Current(), props);
        if (props.Mass() > 1e-7)
            input->Append(ex.Current());
    }
    if (input->IsEmpty())
        throw FeatureError(mode == "faces" ? "The sketch does not reach the selected faces; try Reverse Projection or Both Directions"
                                           : "The two sketches do not produce a projected curve");
    Handle(TopTools_HSequenceOfShape) wires = new TopTools_HSequenceOfShape;
    ShapeAnalysis_FreeBounds::ConnectEdgesToWires(input, 1e-6, false, wires);
    std::vector<TopoDS_Shape> ordered;
    for (int i = 1; i <= wires->Length(); ++i)
        ordered.push_back(wires->Value(i));
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto& x, const auto& y) { return bounds(x) < bounds(y); });
    auto g = std::make_shared<SketchGeometry>();
    g->featureId = ctx.feature.id;
    g->frame = a.frame;
    for (size_t i = 0; i < ordered.size(); ++i)
        for (BRepTools_WireExplorer ex(TopoDS::Wire(ordered[i])); ex.More(); ex.Next()) {
            g->edges.push_back(ex.Current());
            g->edgeCurves.push_back("curve" + std::to_string(i + 1));
        }
    ctx.state.sketches[ctx.feature.id] = std::move(g);
    ctx.record.details = {{"curves", ordered.size()}};
}

} // namespace

FeatureType makeProjectedCurveType()
{
    FeatureType t;
    t.type = "projected_curve";
    t.namePrefix = "Projected Curve";
    t.build = buildProjectedCurve;
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError("Projected Curve data must be an object");
        required(d, "source");
        const auto mode = d.value("mode", std::string("faces"));
        if (mode != "faces" && mode != "sketches")
            throw FeatureError("Projection type must be 'faces' or 'sketches'");
        required(d, mode == "faces" ? "faces" : "target");
    };
    t.references = [](const Json& d) {
        std::vector<std::string> refs;
        const bool onFaces = d.value("mode", std::string("faces")) == "faces";
        for (const char* key : {"source", onFaces ? "direction" : "target"})
            if (d.contains(key) && d[key].is_object() && d[key].contains("sketch") && d[key]["sketch"].is_string())
                refs.push_back(d[key]["sketch"].get<std::string>());
        if (onFaces && d.contains("direction") && d["direction"].is_string()) {
            const auto direction = d["direction"].get<std::string>();
            if (direction != "X" && direction != "Y" && direction != "Z" && direction != "XY" && direction != "XZ" && direction != "YZ")
                refs.push_back(direction);
        }
        return refs;
    };
    t.expressions = [](Json&, const FeatureType::ExprVisitor&) {};
    return t;
}
} // namespace cc::doc::features
