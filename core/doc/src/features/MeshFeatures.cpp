// The Mesh tab's features (cc/kernel/MeshOps.h), each changing mesh bodies in place. Bodies: "bodies" (default: all of the
// component's mesh bodies; Tessellate: its B-rep ones).
//
// mesh_tessellate {"deflection"?: <length>, "angle"?: <angle>}                a B-rep body as a mesh body
// mesh_repair     {"fill_holes"?: true, "orient"?: true, "remove_small"?: 0}  weld, drop what has no area, wind, fill
// mesh_reduce     {"ratio"?: 0.5 | "triangles"?: n}                           fewer triangles, keeping the shape
// mesh_remesh     {"edge_length"?: <length>, "iterations"?: 5}                even triangles (no edge length: the mean)
// mesh_face_groups {"angle"?: "20 deg"}                                       regions picked as faces of their own
// mesh_plane_cut  {"plane": ..., "offset"?: <length>, "mode"?: "trim" | "split", "flip"?: false, "cap"?: true}
//                                                                             trim: keeps the side the normal points to
// mesh_convert    {"mode"?: "prismatic" | "faceted"}                          a real body (open: a surface body)

#include "Common.h"

#include "cc/doc/Definition.h"
#include "cc/kernel/Exchange.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"

#include <gp_Ax3.hxx>

namespace cc::doc::features {

namespace {

namespace k = cc::kernel;

// What it works on, copied: changing a body invalidates pointers into the state.
std::vector<Body> targets(BuildContext& ctx, bool wantMesh)
{
    std::vector<Body> out;
    const Json& d = ctx.feature.data;
    if (d.contains("bodies") && d["bodies"].is_array() && !d["bodies"].empty()) {
        for (const Json& id : d["bodies"]) {
            const std::string name = id.is_string() ? id.get<std::string>() : std::string();
            const Body* b = ctx.state.body(name);
            if (!b)
                throw FeatureError("'bodies': no body '" + name + "' here");
            if (k::isMeshShape(b->shape) != wantMesh)
                throw FeatureError(std::string("'bodies': ") + b->name + (wantMesh ? " isn't a mesh" : " is a mesh already"));
            out.push_back(*b);
        }
        return out;
    }
    for (const auto& b : ctx.state.bodies)
        if (b && ctx.owns(*b) && k::isMeshShape(b->shape) == wantMesh)
            out.push_back(*b);
    if (out.empty())
        throw FeatureError(wantMesh ? "there's no mesh body here" : "there's no body to mesh here");
    return out;
}

// Kernel refusals say what to do; they're the feature's reasons.
template <class Fn>
void reasons(Fn fn)
{
    try {
        fn();
    } catch (const k::ExchangeError& e) {
        throw FeatureError(e.what());
    }
}

void buildTessellate(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double deflection = d.contains("deflection") ? ctx.length(d["deflection"]) : 0;
    const double angle = d.contains("angle") ? ctx.angle(d["angle"]) : 0.35;
    if (deflection < 0)
        throw FeatureError("'deflection' must be positive");
    if (d.contains("angle") && angle <= 0)
        throw FeatureError("'angle' must be positive");
    for (const Body& b : targets(ctx, false))
        reasons([&] { ctx.setBody(b, {k::meshShapeOf(k::meshOf(b.shape, deflection, angle)), nullptr}); });
}

void buildRepair(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    k::RepairOptions o;
    o.fillHoles = d.value("fill_holes", true);
    o.orient = d.value("orient", true);
    o.removeSmall = d.contains("remove_small") ? int(ctx.number(d["remove_small"])) : 0;
    for (const Body& b : targets(ctx, true))
        reasons([&] {
            k::TriMesh m = k::meshOf(b.shape);
            const k::MeshReport r = k::repairMesh(m, o);
            if (r.nonManifoldEdges)
                ctx.warn(b.name + ": " + std::to_string(r.nonManifoldEdges) + " edges still used by more than two triangles");
            if (!r.closed && !o.fillHoles)
                ctx.warn(b.name + ": still open");
            ctx.setBody(b, {k::meshShapeOf(m), nullptr});
        });
}

void buildReduce(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const bool byCount = d.contains("triangles");
    const double ratio = d.contains("ratio") ? ctx.number(d["ratio"]) : 0.5;
    if (!byCount && (ratio <= 0 || ratio >= 1))
        throw FeatureError("'ratio' must be between 0 and 1");
    for (const Body& b : targets(ctx, true))
        reasons([&] {
            k::TriMesh m = k::meshOf(b.shape);
            const int target = byCount ? int(ctx.number(d["triangles"])) : int(double(m.tris.size()) * ratio);
            if (target < 4)
                throw FeatureError("'triangles' must be at least 4");
            k::reduceMesh(m, target);
            ctx.setBody(b, {k::meshShapeOf(m), nullptr});
        });
}

void buildRemesh(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double edge = d.contains("edge_length") ? ctx.length(d["edge_length"]) : 0;
    if (d.contains("edge_length") && edge <= 0)
        throw FeatureError("'edge_length' must be positive");
    const int iterations = d.contains("iterations") ? int(ctx.number(d["iterations"])) : 5;
    if (iterations < 1 || iterations > 50)
        throw FeatureError("'iterations' must be from 1 to 50");
    for (const Body& b : targets(ctx, true))
        reasons([&] {
            k::TriMesh m = k::meshOf(b.shape);
            if (edge > 0) {
                // So fine it would make millions: the user's slip, not a wait.
                const k::MeshReport r = k::inspectMesh(m);
                if (r.area / (edge * edge * 0.433) > 4e6)
                    throw FeatureError("'edge_length': that would make millions of triangles");
            }
            k::remeshMesh(m, edge, iterations);
            ctx.setBody(b, {k::meshShapeOf(m), nullptr});
        });
}

void buildGroups(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double angle = d.contains("angle") ? ctx.angle(d["angle"]) : 20.0 * 3.14159265358979323846 / 180.0;
    if (angle <= 0)
        throw FeatureError("'angle' must be positive");
    for (const Body& b : targets(ctx, true))
        reasons([&] {
            const k::TriMesh m = k::meshOf(b.shape);
            const std::vector<int> groups = k::faceGroupsOf(m, angle);
            ctx.setBody(b, {k::meshShapeOf(m, &groups), nullptr});
        });
}

void buildPlaneCut(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    gp_Ax3 frame = ctx.plane(d.at("plane"));
    const double offset = d.contains("offset") ? ctx.length(d["offset"]) : 0;
    const gp_Pnt at = frame.Location().Translated(gp_Vec(frame.Direction()) * offset);
    gp_Dir n = frame.Direction();
    if (d.value("flip", false))
        n.Reverse();
    const std::string mode = d.value("mode", std::string("trim"));
    if (mode != "trim" && mode != "split")
        throw FeatureError("'mode' must be trim or split");
    const bool cap = d.value("cap", true);
    for (const Body& b : targets(ctx, true))
        reasons([&] {
            const k::TriMesh m = k::meshOf(b.shape);
            auto sides = k::planeCutMesh(m, {at.X(), at.Y(), at.Z()}, {n.X(), n.Y(), n.Z()}, cap);
            if (sides[0].tris.empty() && sides[1].tris.empty())
                throw FeatureError("nothing left");
            if (sides[0].tris.empty() || sides[1].tris.empty()) {
                ctx.warn(b.name + ": the plane doesn't cut it");
                if (mode == "trim" && sides[0].tris.empty())
                    throw FeatureError("the plane leaves nothing of " + b.name + ": flip it");
                return;
            }
            ctx.setBody(b, {k::meshShapeOf(sides[0]), nullptr});
            if (mode == "split")
                ctx.addBody(k::meshShapeOf(sides[1]));
        });
}

void buildConvert(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string mode = d.value("mode", std::string("prismatic"));
    if (mode != "prismatic" && mode != "faceted")
        throw FeatureError("'mode' must be prismatic or faceted");
    for (const Body& b : targets(ctx, true))
        reasons([&] {
            const k::TriMesh m = k::meshOf(b.shape);
            const k::MeshReport r = k::inspectMesh(m);
            if (!r.closed)
                ctx.warn(b.name + " isn't closed: it comes out as a surface body");
            ctx.setBody(b, {k::convertMesh(m, mode == "prismatic"), nullptr});
        });
}

FeatureType meshType(const char* type, const char* prefix, void (*build)(BuildContext&), std::vector<DimensionField> dims = {})
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.dimensions = std::move(dims);
    t.build = build;
    t.validate = [type = std::string(type)](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError(type + " data must be an object");
    };
    // What the feature's result hangs on: a parameter changing rebuilds it.
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        static const std::pair<const char*, UnitKind> fields[] = {
            {"deflection", UnitKind::Length}, {"angle", UnitKind::Angle},       {"ratio", UnitKind::Unitless},      {"triangles", UnitKind::Unitless},
            {"edge_length", UnitKind::Length}, {"iterations", UnitKind::Unitless}, {"remove_small", UnitKind::Unitless}, {"offset", UnitKind::Length}};
        for (const auto& [key, unit] : fields)
            if (d.contains(key) && !d[key].is_null())
                visit(d[key], unit);
    };
    return t;
}

} // namespace

std::vector<FeatureType> makeMeshFeatureTypes()
{
    std::vector<FeatureType> out;
    out.push_back(meshType("mesh_tessellate", "Tessellate", buildTessellate));
    out.push_back(meshType("mesh_repair", "Repair", buildRepair));
    out.push_back(meshType("mesh_reduce", "Reduce", buildReduce));
    out.push_back(meshType("mesh_remesh", "Remesh", buildRemesh, {{"edge_length", UnitKind::Length}}));
    out.push_back(meshType("mesh_face_groups", "Face Groups", buildGroups));
    FeatureType cut = meshType("mesh_plane_cut", "Plane Cut", buildPlaneCut, {{"offset", UnitKind::Length}});
    cut.references = [](const Json& d) {
        std::vector<std::string> ids;
        if (d.contains("plane") && d["plane"].is_string()) {
            const std::string p = d["plane"].get<std::string>();
            if (p != "XY" && p != "XZ" && p != "YZ")
                ids.push_back(p);
        }
        return ids;
    };
    out.push_back(cut);
    out.push_back(meshType("mesh_convert", "Convert Mesh", buildConvert));
    return out;
}

} // namespace cc::doc::features
