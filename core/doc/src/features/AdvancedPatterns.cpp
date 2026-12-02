#include "Advanced.h"
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepTools.hxx>
#include <Bnd_Box.hxx>
#include <TopExp_Explorer.hxx>
#include <gp_Pln.hxx>
#include <set>

namespace cc::doc::features {
namespace {
std::vector<TopoDS_Shape> seeds(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    std::vector<TopoDS_Shape> out;
    if (d.value("type", "bodies") == "bodies") {
        for (const auto* b : participants(ctx, d))
            out.push_back(b->shape);
    } else {
        for (const auto& name : required(d, "features")) {
            const auto id = resolveFeatureId(ctx.def, name.get<std::string>());
            auto found = ctx.state.tools.find(id);
            if (found == ctx.state.tools.end() || found->second.shape.shape.IsNull())
                throw FeatureError("Select a feature with a reusable solid tool");
            out.push_back(found->second.shape.shape);
        }
    }
    if (out.empty())
        throw FeatureError("Select seed bodies or features");
    return out;
}
} // namespace

std::vector<gp_Trsf> advancedPatternTransforms(BuildContext& ctx)
{
    using namespace advanced;
    const auto& d = ctx.feature.data;
    auto kind = d.value("kind", "");
    auto shapes = seeds(ctx);
    Bnd_Box box;
    for (const auto& s : shapes)
        BRepBndLib::AddOptimal(s, box, false, false);
    double x0, y0, z0, x1, y1, z1;
    box.Get(x0, y0, z0, x1, y1, z1);
    gp_Pnt origin = d.contains("anchor") ? ctx.point(d["anchor"]) : gp_Pnt((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2);
    gp_Ax3 plane = ctx.plane(d.value("plane", Json("XY")));
    std::vector<gp_Pnt> targets;
    if (kind == "table") {
        for (const auto& row : required(d, "positions")) {
            if (!row.is_array() || (row.size() != 2 && row.size() != 3))
                throw FeatureError("Each coordinate row needs X, Y and optionally Z");
            targets.push_back(plane.Location().Translated(
                gp_Vec(plane.XDirection()) * ctx.length(row[0]) + gp_Vec(plane.YDirection()) * ctx.length(row[1]) +
                gp_Vec(plane.Direction()) * (row.size() == 3 ? ctx.length(row[2]) : 0)));
        }
    } else if (kind == "sketch") {
        if (d.contains("source")) {
            const auto& ref = d["source"];
            const auto& g = sketchFor(ctx, ref, "source");
            if (!g.solved)
                throw FeatureError("Select a planar sketch containing points");
            for (const auto& p : g.solved->points)
                if (!g.solved->isBuiltin(p.id)) {
                    Json point = ref;
                    point["point"] = p.id;
                    targets.push_back(ctx.point(point));
                }
        } else
            for (const auto& point : required(d, "points"))
                targets.push_back(ctx.point(point));
    } else if (kind == "fill") {
        auto f = face(ctx, required(d, "boundary"), "boundary");
        BRepAdaptor_Surface surf(f);
        if (surf.GetType() != GeomAbs_Plane)
            throw FeatureError("Fill Pattern requires a planar boundary face");
        plane = surf.Plane().Position();
        const double sx = positive(ctx, d, "spacing", 10), sy = positive(ctx, d, "spacing2", sx);
        const double margin = d.contains("margin") ? ctx.length(d["margin"]) : 0;
        if (margin < 0)
            throw FeatureError("Margin must not be negative");
        double u0, u1, v0, v1;
        BRepTools::UVBounds(f, u0, u1, v0, v1);
        const double height = gp_Vec(plane.Location(), origin).Dot(gp_Vec(plane.Direction()));
        double footprint = 0;
        // A conservative footprint keeps every seed's bounding box away from the boundary and its holes.
        for (double x : {x0, x1})
            for (double y : {y0, y1})
                for (double z : {z0, z1}) {
                    gp_Vec delta(origin, gp_Pnt(x, y, z));
                    footprint = std::max(footprint, std::hypot(delta.Dot(gp_Vec(plane.XDirection())),
                                                               delta.Dot(gp_Vec(plane.YDirection()))));
                }
        std::vector<TopoDS_Shape> wires;
        for (TopExp_Explorer e(f, TopAbs_WIRE); e.More(); e.Next())
            wires.push_back(e.Current());
        const auto boundary = compound(wires);
        int nx = int(std::ceil((u1 - u0) / sx)), ny = int(std::ceil((v1 - v0) / sy));
        if (nx < 0 || ny < 0 || double(nx + 1) * (ny + 1) > 10000)
            throw FeatureError("Fill Pattern exceeds 10,000 candidate positions; increase spacing");
        for (int j = 0; j <= ny; ++j)
            for (int i = 0; i <= nx; ++i) {
                const double u = u0 + i * sx + (d.value("stagger", false) && j % 2 ? sx / 2 : 0), v = v0 + j * sy;
                BRepClass_FaceClassifier inside(f, gp_Pnt2d(u, v), 1e-7);
                if (inside.State() != TopAbs_IN)
                    continue;
                auto p = surf.Value(u, v);
                BRepExtrema_DistShapeShape gap(BRepBuilderAPI_MakeVertex(p), boundary);
                if (!gap.IsDone() || gap.Value() + 1e-7 < margin + footprint)
                    continue;
                targets.push_back(p.Translated(gp_Vec(plane.Direction()) * height));
            }
    } else
        throw FeatureError("Unknown advanced pattern layout");
    if (targets.size() > 2000)
        throw FeatureError("A pattern is limited to 2,000 instances");
    std::vector<gp_Trsf> result;
    for (const auto& point : targets) {
        if (point.Distance(origin) < 1e-7)
            continue;
        bool duplicate = false;
        for (const auto& tr : result)
            if (gp_Vec(tr.TranslationPart()).Subtracted(gp_Vec(origin, point)).Magnitude() < 1e-7) {
                duplicate = true;
                break;
            }
        if (duplicate)
            continue;
        gp_Trsf tr;
        tr.SetTranslation(gp_Vec(origin, point));
        result.push_back(tr);
    }
    ctx.record.details["instances"] = result.size() + 1;
    return result;
}

void buildVariablePattern(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    const auto id = resolveFeatureId(ctx.def, required(d, "feature").get<std::string>());
    const auto seed = ctx.def.feature(id);
    if (!seed)
        throw FeatureError("Select a seed feature");
    if (seed->type != "extrude" && seed->type != "revolve" && seed->type != "sweep" && seed->type != "loft" &&
        seed->type != "primitive" && seed->type != "hole")
        throw FeatureError("Variable Pattern supports extrude, revolve, sweep, loft, primitive and hole seeds");
    const auto* type = findFeatureType(seed->type);
    const auto& rows = required(d, "instances");
    if (!rows.is_array() || rows.empty() || rows.size() > 500)
        throw FeatureError("Give between 1 and 500 pattern instances");
    const auto parameter = d.value("parameter", std::string("distance"));
    auto setDimension = [&](FeatureDef& feature, const std::string& key, const Json& value) {
        const bool dimension = std::any_of(type->dimensions.begin(), type->dimensions.end(),
                                           [&](const auto& dim) { return dim.key == key; });
        if (!dimension || !feature.data.contains(key))
            throw FeatureError("The seed has no editable dimension named '" + key + "'");
        feature.data[key] = value;
    };
    size_t index = 0;
    for (const auto& row : rows) {
        FeatureDef f = *seed;
        f.id = ctx.feature.id + ".instance" + std::to_string(++index);
        f.component = ctx.feature.component;
        gp_Vec delta;
        if (row.is_array()) {
            if (row.size() != 4)
                throw FeatureError("Instance rows contain X, Y, Z and the dimension value");
            delta = gp_Vec(ctx.length(row[0]), ctx.length(row[1]), ctx.length(row[2]));
            setDimension(f, parameter, row[3]);
        } else if (row.is_object()) {
            const auto position = row.value("offset", Json::array({0, 0, 0}));
            if (position.size() != 3)
                throw FeatureError("Instance offsets contain X, Y and Z");
            delta = gp_Vec(ctx.length(position[0]), ctx.length(position[1]), ctx.length(position[2]));
            if (!required(row, "dimensions").is_object() || row["dimensions"].empty())
                throw FeatureError("Each instance needs at least one dimension override");
            for (auto it = row["dimensions"].begin(); it != row["dimensions"].end(); ++it)
                setDimension(f, it.key(), it.value());
        } else
            throw FeatureError("Invalid variable pattern row");
        // Build each instance's tool on an isolated copy. The original feature and its parameters remain immutable.
        ModelState scratch = ctx.state;
        FeatureRecord report;
        f.data["op"] = "new";
        BuildContext local(ctx.def, ctx.values, f, scratch, report);
        type->build(local);
        auto tool = scratch.tools.find(f.id);
        if (tool == scratch.tools.end() || tool->second.shape.shape.IsNull())
            throw FeatureError("The seed did not produce a reusable tool");
        gp_Trsf tr;
        tr.SetTranslation(delta);
        auto original = ctx.state.tools.find(seed->id);
        std::string op =
            original == ctx.state.tools.end() ? seed->data.value("op", std::string("new")) : original->second.op;
        applyTool(ctx, NamedShape{BRepBuilderAPI_Transform(tool->second.shape.shape, tr, true).Shape(), nullptr},
                  op == "component" ? "new" : op, d);
    }
    ctx.record.details["instances"] = rows.size() + 1;
}
} // namespace cc::doc::features
