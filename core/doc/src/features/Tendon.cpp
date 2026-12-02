#include "Common.h"
#include "cc/doc/Tendon.h"

#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <gp_Circ.hxx>
#include <Eigen/Geometry>
#include <cmath>
#include <limits>

namespace cc::doc {
namespace {
using V = Eigen::Vector3d;
constexpr double pi = 3.14159265358979323846;
V vec(const Json& j)
{
    if (!j.is_array() || j.size() != 3)
        throw FeatureError("tendon point/direction needs three numbers");
    V v(j[0].get<double>(), j[1].get<double>(), j[2].get<double>());
    if (!v.allFinite())
        throw FeatureError("tendon coordinates must be finite (mm)");
    return v;
}
V norm(V v)
{
    if (v.norm() < 1e-12)
        throw FeatureError("tendon direction must be nonzero");
    return v.normalized();
}
Json json(const V& v) { return Json::array({v.x(), v.y(), v.z()}); }
gp_Pnt point(const V& v) { return {v.x(), v.y(), v.z()}; }
gp_Dir dir(const V& v) { return {v.x(), v.y(), v.z()}; }
double positive(const Json& j)
{
    const double v = j.get<double>();
    if (!(v > 0) || !std::isfinite(v))
        throw FeatureError("tendon radius, turns and diameter must be positive and finite");
    return v;
}
bool circle(const Json& e)
{
    const auto k = e.value("kind", std::string());
    return !e.contains("turns") && (k == "pulley" || k == "roller" || k == "post" || k == "bearing");
}
int sense(const Json& e)
{
    const auto s = e.value("side", std::string("ccw"));
    if (s != "ccw" && s != "cw")
        throw FeatureError("tendon side must be cw or ccw");
    return s == "ccw" ? 1 : -1;
}
struct Segment {
    V a, b, center = V::Zero(), axis = V::UnitZ();
    double angle = 0, rise = 0, radius = 0, length = 0;
    V tangent() const { return norm(radius ? V(axis.cross(a - center) * angle + axis * rise) : V(b - a)); }
};
std::vector<Segment> solve(const Json& route)
{
    const auto& es = route.at("path");
    const size_t n = es.size();
    const bool closed = route.value("closed", false);
    if (n < 2 || (!closed && (circle(es.front()) || circle(es.back()))))
        throw FeatureError("an open tendon needs endpoints and at least two elements");
    std::vector<V> in(n), out(n);
    std::map<size_t, Segment> helices, spans;
    for (size_t i = 0; i < n; ++i) {
        const auto& e = es[i];
        if (e.value("kind", std::string()) != "capstan" && !e.contains("turns"))
            continue;
        Segment h;
        h.center = vec(e.at("center"));
        h.axis = norm(vec(e.at("axis")));
        V x = vec(e.value("x", Json::array({1, 0, 0})));
        x = norm(x - h.axis * x.dot(h.axis));
        const V y = h.axis.cross(x);
        h.radius = positive(e.at("radius"));
        const double turns = positive(e.at("turns")), phase = e.value("start_angle", 0.0) * pi / 180;
        h.angle = sense(e) * turns * 2 * pi;
        h.rise = e.value("pitch", 0.0) * turns;
        if (!std::isfinite(phase) || !std::isfinite(h.rise))
            throw FeatureError("capstan phase and pitch must be finite");
        h.a = h.center + h.radius * (x * std::cos(phase) + y * std::sin(phase));
        h.b = h.center + h.radius * (x * std::cos(phase + h.angle) + y * std::sin(phase + h.angle)) + h.axis * h.rise;
        h.length = std::hypot(h.radius * h.angle, h.rise);
        helices[i] = h;
    }
    for (size_t i = 0; i < (closed ? n : n - 1); ++i) {
        const size_t j = (i + 1) % n;
        const auto& a = es[i]; const auto& b = es[j];
        const bool ca = circle(a), cb = circle(b);
        V p = ca ? vec(a.at("center")) : helices.contains(i) ? helices[i].b : vec(a.at("point"));
        V q = cb ? vec(b.at("center")) : helices.contains(j) ? helices[j].a : vec(b.at("point"));
        if (ca || cb) {
            const V axis = norm(vec((ca ? a : b).at("axis")));
            const double ra = ca ? positive(a.at("radius")) : 0, rb = cb ? positive(b.at("radius")) : 0;
            const int sa = ca ? sense(a) : 1;
            int sb = cb ? sense(b) : 1;
            if (ca && cb) {
                const double alignment = axis.dot(norm(vec(b.at("axis"))));
                if (std::abs(std::abs(alignment) - 1) > 1e-8 || std::abs((q - p).dot(axis)) > 1e-7)
                    throw FeatureError("adjacent tendon grooves must be coplanar with parallel axes");
                sb *= alignment > 0 ? 1 : -1;
            }
            V delta = q - p; delta -= axis * delta.dot(axis);
            const double distance = delta.norm(), k = distance > 1e-12 ? (sa * ra - sb * rb) / distance : 2;
            if (std::abs(k) >= 1 - 1e-12)
                throw FeatureError("no tangent between tendon elements " + std::to_string(i + 1) + " and " + std::to_string(j + 1));
            const V along = delta / distance, normal = k * along - std::sqrt(1 - k * k) * axis.cross(along);
            p += sa * ra * normal; q += sb * rb * normal;
        }
        out[i] = p; in[j] = q;
        if ((q - p).norm() > 1e-9) {
            Segment s; s.a = p; s.b = q; s.length = (q - p).norm(); spans[i] = s;
        }
    }
    std::vector<Segment> result;
    for (size_t i = 0; i < n; ++i) {
        const auto& e = es[i];
        if (circle(e)) {
            Segment s; s.a = in[i]; s.b = out[i]; s.center = vec(e.at("center")); s.axis = norm(vec(e.at("axis")));
            const V u = s.a - s.center, v = s.b - s.center;
            double angle = std::atan2(sense(e) * s.axis.dot(u.cross(v)), u.dot(v));
            if (angle < 0) angle += 2 * pi;
            s.angle = sense(e) * angle; s.radius = positive(e.at("radius")); s.length = s.radius * angle;
            if (angle > 1e-10) result.push_back(s);
        } else if (helices.contains(i)) result.push_back(helices[i]);
        if (spans.contains(i)) result.push_back(spans[i]);
    }
    if (result.empty()) throw FeatureError("tendon has no length");
    return result;
}
TopoDS_Shape shape(const std::vector<Segment>& segments, double diameter, std::string& method, bool fallback = true)
{
    BRepBuilderAPI_MakeWire wire;
    for (const auto& s : segments) {
        if (!s.radius) wire.Add(BRepBuilderAPI_MakeEdge(point(s.a), point(s.b)).Edge());
        else if (std::abs(s.rise) < 1e-9) {
            if (std::abs(s.angle) > 2 * pi + 1e-8) throw FeatureError("zero-pitch multi-turn capstan overlaps itself");
            wire.Add(BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(point(s.center), dir(s.angle > 0 ? s.axis : V(-s.axis)), dir(s.a - s.center)), s.radius), 0, std::abs(s.angle)).Edge());
        } else {
            const auto h = features::helixWire(gp_Ax3(point(s.center), dir(s.axis), dir(s.a - s.center)), s.radius,
                                             s.rise / (std::abs(s.angle) / (2 * pi)), std::abs(s.angle) / (2 * pi), s.angle < 0, 0, 1e-7);
            for (TopExp_Explorer e(h, TopAbs_EDGE); e.More(); e.Next()) wire.Add(TopoDS::Edge(e.Current()));
        }
    }
    if (!wire.IsDone()) throw FeatureError("tendon path edges do not join");
    const auto profile = BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(point(segments.front().a), dir(segments.front().tangent())), diameter / 2)).Edge()).Wire();
    double nominal = 0;
    for (const auto& s : segments) nominal += s.length * pi * diameter * diameter / 4;
    const auto acceptable = [nominal](const TopoDS_Shape& s) {
        return BRepCheck_Analyzer(s).IsValid() && std::abs(features::volumeOf(s) - nominal) < .01 * nominal;
    };
    // Failed Build/MakeSolid calls can throw as well as return false. Both need
    // the same fallback; an open lid changes fleet angles at the prescribed wraps.
    // RoundCorner is unsafe for these mixed helix/arc fleet-angle paths in
    // OCCT 8: repeated open-lid sweeps can corrupt its heap even when Build
    // returns a shape. RightCorner preserves tangent arcs too; use the round
    // envelope of separate tubes when that pipe cannot be made.
    try {
        BRepOffsetAPI_MakePipeShell pipe(wire.Wire());
        pipe.Add(profile); pipe.SetTransitionMode(BRepBuilderAPI_RightCorner); pipe.Build();
        if (pipe.IsDone() && pipe.MakeSolid() && acceptable(pipe.Shape())) {
            method = "miter";
            return pipe.Shape();
        }
    } catch (const Standard_Failure&) {
        // Try the tube construction; its individual solids are checked too.
    }
    if (!fallback || segments.size() == 1) throw FeatureError("tendon sweep is not a valid solid");
    {
        std::vector<TopoDS_Shape> pieces;
        for (size_t i = 0; i < segments.size(); ++i) {
            std::string single;
            pieces.push_back(shape({segments[i]}, diameter, single, false));
            if (i) pieces.push_back(BRepPrimAPI_MakeSphere(point(segments[i].a), diameter / 2).Shape());
        }
        BRep_Builder builder;
        TopoDS_Compound tubes;
        builder.MakeCompound(tubes);
        for (const auto& piece : pieces) builder.Add(tubes, piece);
        if (!BRepCheck_Analyzer(tubes).IsValid()) throw FeatureError("tendon tube segments are not valid solids");
        method = "overlapping tubes";
        return tubes;
    }
}
}

Json placedTendon(const Json& route, const Assembly* assembly, const LiveAssembly* live)
{
    Json out = route;
    for (auto& e : out.at("path")) {
        const auto path = e.value("occurrence", std::string());
        if (path.empty()) continue;
        const int part = assembly ? assembly->instanceOf(path) : -1;
        if (part < 0) throw FeatureError("missing tendon attachment occurrence: " + path);
        const auto& t = live ? live->pose(part) : assembly->poses[size_t(part)];
        for (const auto* key : {"point", "center"}) if (e.contains(key)) e[key] = json(t.apply(vec(e[key])));
        for (const auto* key : {"axis", "x"}) if (e.contains(key)) e[key] = json(t.r * vec(e[key]));
        e.erase("occurrence");
    }
    return out;
}

std::optional<Json> followTendon(const FeatureDef& feature, const Assembly* assembly)
{
    if (feature.type != "tendon") return std::nullopt;
    Json out = feature.data;
    try { out["world_route"] = placedTendon(out.at("route"), assembly); }
    catch (const std::exception& e) { out["attachment_error"] = e.what(); }
    return out;
}

Json tendonDisplay(const Definition& definition)
{
    const auto it = definition.extras.find("cleancad.tendon");
    return it != definition.extras.end() ? it->value("display", Json::object()) : Json::object();
}

Json tendonReadout(const Json& route, const Json& settings)
{
    double length = 0;
    for (const auto& s : solve(route)) length += s.length;
    Json row = {{"id", route.at("id")}, {"name", route.at("name")}, {"length_mm", length},
                {"change_mm", nullptr}, {"capstan_turns", nullptr}, {"color", route.value("color", std::string("#e27a30"))}};
    const auto refs = settings.find("references");
    if (refs == settings.end()) return row;
    const auto ref = refs->find(route.at("id").get<std::string>());
    if (ref == refs->end()) return row;
    const double change = length - ref->at("length_mm").get<double>();
    row["change_mm"] = change;
    if (ref->contains("travel_per_turn_mm") && !(*ref)["travel_per_turn_mm"].is_null())
        row["capstan_turns"] = change / positive((*ref)["travel_per_turn_mm"]);
    if (settings.value("enabled", false)) {
        const double t = std::clamp(change / positive(settings.at("scale_mm")), -1.0, 1.0);
        const int neutral[] = {210, 210, 210}, blue[] = {44, 116, 216}, red[] = {220, 66, 50};
        const int* end = t < 0 ? blue : red;
        char color[8];
        std::snprintf(color, sizeof color, "#%02x%02x%02x", int(neutral[0] + std::abs(t) * (end[0] - neutral[0])),
                      int(neutral[1] + std::abs(t) * (end[1] - neutral[1])), int(neutral[2] + std::abs(t) * (end[2] - neutral[2])));
        row["color"] = color;
    }
    return row;
}

std::shared_ptr<const cc::kernel::MeshData> tendonMesh(const Json& route)
{
    const auto segments = solve(route);
    std::vector<V> pts;
    for (const auto& s : segments) {
        const int count = s.radius ? std::max(1, int(std::ceil(std::abs(s.angle) / .06))) : 1;
        for (int k = pts.empty() ? 0 : 1; k <= count; ++k) {
            const double t = double(k) / count;
            const V radial = s.a - s.center;
            pts.push_back(s.radius ? V(s.center + radial * std::cos(t * s.angle) + s.axis.cross(radial) * std::sin(t * s.angle) + s.axis * (t * s.rise)) : V(s.a + t * (s.b - s.a)));
        }
    }
    auto mesh = std::make_shared<cc::kernel::MeshData>();
    constexpr int sides = 12;
    const double radius = positive(route.at("material").at("diameter")) / 2;
    V low = V::Constant(std::numeric_limits<double>::infinity()), high = -low, x = V::Zero();
    for (size_t i = 0; i < pts.size(); ++i) {
        const V tangent = norm(pts[std::min(i + 1, pts.size() - 1)] - pts[i ? i - 1 : 0]);
        if (i == 0 || (x - tangent * x.dot(tangent)).norm() < 1e-6) x = tangent.unitOrthogonal();
        x = norm(x - tangent * x.dot(tangent)); const V y = tangent.cross(x);
        for (int k = 0; k < sides; ++k) {
            const V normal = x * std::cos(2 * pi * k / sides) + y * std::sin(2 * pi * k / sides), p = pts[i] + radius * normal;
            mesh->vertices.push_back({float(p.x()), float(p.y()), float(p.z()), float(normal.x()), float(normal.y()), float(normal.z())});
            low = low.cwiseMin(p); high = high.cwiseMax(p);
            if (i) {
                const uint32_t a = uint32_t((i - 1) * sides + k), b = uint32_t((i - 1) * sides + (k + 1) % sides), c = uint32_t(i * sides + k), d = uint32_t(i * sides + (k + 1) % sides);
                mesh->indices.insert(mesh->indices.end(), {a, b, c, b, d, c});
            }
        }
    }
    if (!route.value("closed", false)) {
        for (int end = 0; end < 2; ++end) {
            const size_t ring = end ? pts.size() - 1 : 0;
            const V n = end ? norm(pts.back() - pts[pts.size()-2]) : norm(pts[0] - pts[1]);
            const V p = pts[ring];
            const uint32_t center = uint32_t(mesh->vertices.size());
            mesh->vertices.push_back({float(p.x()), float(p.y()), float(p.z()), float(n.x()), float(n.y()), float(n.z())});
            for (int k = 0; k < sides; ++k) {
                const uint32_t a = uint32_t(ring * sides + k), b = uint32_t(ring * sides + (k+1)%sides);
                if (end) mesh->indices.insert(mesh->indices.end(), {center, a, b});
                else mesh->indices.insert(mesh->indices.end(), {center, b, a});
            }
        }
    }
    mesh->faces.push_back({0, uint32_t(mesh->indices.size()), 0});
    for (int k = 0; k < 3; ++k) { mesh->boundsMin[k] = float(low[k]); mesh->boundsMax[k] = float(high[k]); }
    mesh->deflection = .02;
    return mesh;
}

namespace features {
FeatureType makeTendonType()
{
    FeatureType t;
    t.type = "tendon"; t.namePrefix = "Tendon"; t.standalone = true;
    t.validate = [](const Json& data, const Definition&) {
        if (!data.contains("route") || !data["route"].contains("path")) throw FeatureError("tendon needs a saved route");
    };
    t.build = [](BuildContext& ctx) {
        if (ctx.feature.data.contains("attachment_error")) throw FeatureError(ctx.feature.data["attachment_error"].get<std::string>());
        const auto& route = ctx.feature.data.contains("world_route") ? ctx.feature.data["world_route"] : ctx.feature.data.at("route");
        if (!ctx.feature.data.contains("world_route"))
            for (const auto& e : route.at("path"))
                if (e.contains("occurrence")) throw FeatureError("missing tendon attachment occurrence: " + e["occurrence"].get<std::string>());
        const auto segments = solve(route);
        double length = 0; for (const auto& s : segments) length += s.length;
        std::string method;
        const auto id = ctx.addBody(shape(segments, positive(route.at("material").at("diameter")), method));
        auto b = std::make_shared<Body>(*ctx.state.body(id));
        b->name = route.at("name").get<std::string>(); b->look = route.value("color", std::string("#e27a30"));
        ctx.state.replaceBody(id, b);
        ctx.record.details = {{"length_mm", length}, {"diameter_mm", route["material"]["diameter"]}, {"envelope", method}};
        if (method == "overlapping tubes")
            ctx.record.messages.push_back("Display uses overlapping exact tube solids: volume includes junction overlaps. Length and route clearance remain analytic.");
    };
    return t;
}
}
}
