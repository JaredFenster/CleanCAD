#include "cc/doc/Contact.h"
#include "cc/doc/Assembly.h"

#include "cc/doc/Regen.h"
#include "features/Common.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepTools.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS_Vertex.hxx>
#include <Standard_Failure.hxx>
#include "cc/doc/Naming.h"
#include <cstring>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepGProp.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <TopoDS.hxx>
#include <gp_Circ.hxx>
#include <gp_Cone.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Pln.hxx>
#include <gp_Sphere.hxx>
#include <gp_Torus.hxx>

#include <algorithm>
#include <optional>
#include <chrono>
#include <cmath>

namespace cc::doc {

namespace as = cc::assembly;
using as::Mat3;
using as::Vec3;
using as::Xform;

namespace {

constexpr double kPi = 3.14159265358979323846;

Vec3 v3(const gp_XYZ& p) { return {p.X(), p.Y(), p.Z()}; }

// A frame with this z, its x as close to `xHint` as can be.
Xform frameFrom(const Vec3& at, Vec3 z, const Vec3& xHint)
{
    z.normalize();
    Vec3 x = xHint - z * z.dot(xHint);
    if (x.norm() < 1e-9) {
        const Vec3 other = std::abs(z.x()) < 0.9 ? Vec3::UnitX() : Vec3::UnitY();
        x = other - z * z.dot(other);
    }
    x.normalize();
    Xform f;
    f.r.col(0) = x;
    f.r.col(1) = z.cross(x);
    f.r.col(2) = z;
    f.p = at;
    return f;
}

Xform frameOfAx3(const gp_Ax3& a)
{
    return frameFrom(v3(a.Location().XYZ()), v3(a.Direction().XYZ()), v3(a.XDirection().XYZ()));
}

Vec3 pointOf(BuildContext& ctx, const Json& p, const std::string& field)
{
    if (!p.is_array() || p.size() != 3)
        throw FeatureError("'" + field + "' must be [x, y, z]");
    return {ctx.length(p[0]), ctx.length(p[1]), ctx.length(p[2])};
}

Vec3 directionOf(const Json& p, const std::string& field)
{
    if (!p.is_array() || p.size() != 3 || !p[0].is_number() || !p[1].is_number() || !p[2].is_number())
        throw FeatureError("'" + field + "' must be [x, y, z] (numbers)");
    const Vec3 v(p[0].get<double>(), p[1].get<double>(), p[2].get<double>());
    if (v.norm() < 1e-12)
        throw FeatureError("'" + field + "' has no length");
    return v.normalized();
}

Xform frameOfFace(const TopoDS_Face& f, const std::string& snap, const std::string& field)
{
    BRepAdaptor_Surface s(f, false);
    GProp_GProps g;
    BRepGProp::SurfaceProperties(f, g);
    const Vec3 centroid = v3(g.CentreOfMass().XYZ());
    const auto onAxis = [&](const gp_Ax1& axis, const gp_Dir& x) {
        const Vec3 o = v3(axis.Location().XYZ()), z = v3(axis.Direction().XYZ());
        double t = (centroid - o).dot(z);
        if (snap == "start" || snap == "end") {
            if (s.GetType() != GeomAbs_Cylinder)
                throw FeatureError("'" + field + "': snap '" + snap + "' takes a cylinder, a line or an arc");
            double u0, u1, v0, v1;   // (the face's own bounds: the surface unrestricted runs on for ever)
            BRepTools::UVBounds(f, u0, u1, v0, v1);
            t = snap == "start" ? v0 : v1;
        }
        return frameFrom(o + z * t, z, v3(x.XYZ()));
    };
    switch (s.GetType()) {
    case GeomAbs_Plane: {
        const gp_Pln pl = s.Plane();
        gp_Dir n = pl.Axis().Direction();
        if (f.Orientation() == TopAbs_REVERSED)
            n.Reverse();
        return frameFrom(centroid, v3(n.XYZ()), v3(pl.XAxis().Direction().XYZ()));
    }
    case GeomAbs_Cylinder: {
        const gp_Cylinder c = s.Cylinder();
        return onAxis(c.Axis(), c.Position().XDirection());
    }
    case GeomAbs_Cone: {
        const gp_Cone c = s.Cone();
        return onAxis(c.Axis(), c.Position().XDirection());
    }
    case GeomAbs_Torus: {
        const gp_Torus c = s.Torus();
        return frameFrom(v3(c.Location().XYZ()), v3(c.Axis().Direction().XYZ()), v3(c.Position().XDirection().XYZ()));
    }
    case GeomAbs_Sphere: {
        const gp_Sphere c = s.Sphere();
        return frameFrom(v3(c.Location().XYZ()), v3(c.Position().Direction().XYZ()), v3(c.Position().XDirection().XYZ()));
    }
    default:
        return frameFrom(centroid, Vec3::UnitZ(), Vec3::UnitX());
    }
}

Xform frameOfEdge(const TopoDS_Edge& e, const std::string& snap)
{
    BRepAdaptor_Curve c(e);
    double t0 = c.FirstParameter(), t1 = c.LastParameter();
    if (e.Orientation() == TopAbs_REVERSED)
        std::swap(t0, t1);
    const double t = snap == "start" ? t0 : snap == "end" ? t1 : 0.5 * (t0 + t1);
    if (c.GetType() == GeomAbs_Circle) {
        const gp_Circ circ = c.Circle();
        const Vec3 z = v3(circ.Axis().Direction().XYZ()), x = v3(circ.Position().XDirection().XYZ());
        if (snap == "start" || snap == "end" || snap == "middle")
            return frameFrom(v3(c.Value(t).XYZ()), z, x);
        return frameFrom(v3(circ.Location().XYZ()), z, x);
    }
    gp_Pnt p;
    gp_Vec d;
    c.D1(t, p, d);
    if (e.Orientation() == TopAbs_REVERSED)
        d.Reverse();
    if (d.Magnitude() < 1e-12)
        d = gp_Vec(0, 0, 1);
    return frameFrom(v3(p.XYZ()), v3(d.XYZ()), Vec3::UnitX());
}

Xform originFrame(BuildContext& ctx, const Json& o, const std::string& field);

// The middle of the closed outline of `face` that `edge` runs along (a rectangle's centre, a slot's, a polygon's): the
// centre of its length. Not on that face: none.
std::optional<Vec3> loopCentre(const TopoDS_Face& face, const TopoDS_Edge& edge)
{
    for (TopExp_Explorer w(face, TopAbs_WIRE); w.More(); w.Next()) {
        bool has = false;
        for (TopExp_Explorer e(w.Current(), TopAbs_EDGE); e.More() && !has; e.Next())
            has = e.Current().IsSame(edge);
        if (!has)
            continue;
        GProp_GProps g;
        BRepGProp::LinearProperties(w.Current(), g);
        if (g.Mass() < 1e-12)
            return std::nullopt;
        return v3(g.CentreOfMass().XYZ());
    }
    return std::nullopt;
}

// One reference's face / edge / vertex, as resolved before this feature.
std::pair<RefKind, TopoDS_Shape> resolvedOne(BuildContext& ctx, const Json& ref, const std::string& field)
{
    const auto hits = ctx.resolve(ref, field);
    if (hits.empty())
        throw FeatureError("'" + field + "': what it used is gone (reselect)");
    const auto t = hits[0].body->topology();
    const int i = hits[0].topo.at(0);
    if (hits[0].kind == RefKind::Vertex)
        return {RefKind::Vertex, t->vertices(i + 1)};
    if (hits[0].kind == RefKind::Edge)
        return {RefKind::Edge, t->edges(i + 1)};
    return {RefKind::Face, t->faces(i + 1)};
}

// Fusion's Between Two Faces: the place (`at`, else the first face's centre) taken square onto the plane midway
// between two flat faces (parallel: the mid-plane; at an angle: the plane that halves it).
Xform betweenFrame(BuildContext& ctx, const Json& o, const std::string& field)
{
    const Json& b = o["between"];
    const std::string key = field + ".between";
    if (!b.is_array() || b.size() != 2)
        throw FeatureError("'" + key + "': two flat faces, please");
    Vec3 p[2], n[2];
    TopoDS_Face first;
    for (int k = 0; k < 2; ++k) {
        const auto [kind, shape] = resolvedOne(ctx, b[size_t(k)], key);
        if (kind != RefKind::Face)
            throw FeatureError("'" + key + "': two flat faces (the " + std::string(k ? "second" : "first") + " is an " +
                               (kind == RefKind::Edge ? "edge" : "a corner") + ")");
        const TopoDS_Face f = TopoDS::Face(shape);
        BRepAdaptor_Surface s(f, false);
        if (s.GetType() != GeomAbs_Plane)
            throw FeatureError("'" + key + "': the " + std::string(k ? "second" : "first") + " face isn't flat");
        const gp_Pln pl = s.Plane();
        gp_Dir d = pl.Axis().Direction();
        if (f.Orientation() == TopAbs_REVERSED)
            d.Reverse();
        n[k] = v3(d.XYZ());
        p[k] = v3(pl.Location().XYZ());
        if (k == 0)
            first = f;
    }
    // The two normals the same way round; the plane m.x = c halves the two (n0.x - c0 = -(n1.x - c1)).
    const Vec3 n1 = n[0].dot(n[1]) < 0 ? Vec3(-n[1]) : n[1];
    const Vec3 m = n[0] + n1;
    const double c = n[0].dot(p[0]) + n1.dot(p[1]);
    Xform f = o.contains("at") ? originFrame(ctx, o["at"], field + ".at") : frameOfFace(first, "center", field);
    f.p = f.p - m * ((m.dot(f.p) - c) / m.squaredNorm());
    return f;
}

// Fusion's Two Edge Intersection: where the lines of two edges meet (skew: midway along their closest approach). Its z
// square to both, its x along the first.
Xform edgesFrame(BuildContext& ctx, const Json& o, const std::string& field)
{
    const Json& e = o["edges"];
    const std::string key = field + ".edges";
    if (!e.is_array() || e.size() != 2)
        throw FeatureError("'" + key + "': two edges, please");
    Vec3 p[2], d[2];
    for (int k = 0; k < 2; ++k) {
        const auto [kind, shape] = resolvedOne(ctx, e[size_t(k)], key);
        if (kind != RefKind::Edge)
            throw FeatureError("'" + key + "': two edges (the " + std::string(k ? "second" : "first") + " is a " +
                               (kind == RefKind::Face ? "face" : "corner") + ")");
        const TopoDS_Edge edge = TopoDS::Edge(shape);
        BRepAdaptor_Curve c(edge);
        gp_Pnt at;
        gp_Vec v;
        c.D1(0.5 * (c.FirstParameter() + c.LastParameter()), at, v);
        if (v.Magnitude() < 1e-12)
            throw FeatureError("'" + key + "': the " + std::string(k ? "second" : "first") + " edge has no direction");
        if (edge.Orientation() == TopAbs_REVERSED)
            v.Reverse();
        p[k] = v3(at.XYZ());
        d[k] = v3(v.XYZ()).normalized();
    }
    const Vec3 w = p[0] - p[1];
    const double b = d[0].dot(d[1]), dw0 = d[0].dot(w), dw1 = d[1].dot(w);
    const double den = 1.0 - b * b;
    if (den < 1e-10)
        throw FeatureError("'" + key + "': the edges are parallel: their lines never meet");
    const double s = (b * dw1 - dw0) / den, t = (dw1 - b * dw0) / den;
    const Vec3 at = 0.5 * ((p[0] + d[0] * s) + (p[1] + d[1] * t));
    return frameFrom(at, d[0].cross(d[1]), d[0]);
}

// Which of the frame's axes an origin's "normal" names (the snap's direction on it): 0, 1, 2; z when it hasn't one.
int normalOfField(const Json& o, const std::string& field)
{
    if (!o.is_object() || !o.contains("normal"))
        return 2;
    const int k = o["normal"].is_string() ? normalAxisIndex(o["normal"].get<std::string>()) : -1;
    if (k < 0)
        throw FeatureError("'" + field + ".normal' must be x, y or z (got " + o["normal"].dump() + ")");
    return k;
}

Xform originFrameRaw(BuildContext& ctx, const Json& o, const std::string& field);

// Where an <origin> is, in its component's coordinates (turned by its "normal").
Xform originFrame(BuildContext& ctx, const Json& o, const std::string& field)
{
    const int k = normalOfField(o, field);
    return withNormalAxis(originFrameRaw(ctx, o, field), k);
}

Xform originFrameRaw(BuildContext& ctx, const Json& o, const std::string& field)
{
    if (o.contains("joint_origin")) {
        if (o.contains("source_feature")) {
            const FeaturePtr source = ctx.def.feature(o.at("source_feature").get<std::string>());
            const std::string name = o.at("joint_origin").get<std::string>();
            if (!source || !source->data.contains("joint_origins") || !source->data["joint_origins"].contains(name))
                throw FeatureError("'" + field + "': inserted part has no joint origin " + name + "; update its reference");
            return parseTransform(source->data["joint_origins"][name].at("frame"), field);
        }
        // A named place (Joint Origin): where it stands, as built before this joint.
        const FeaturePtr f = ctx.def.feature(o["joint_origin"].get<std::string>());
        if (!f || f->type != "joint_origin")
            throw FeatureError("'" + field + "': no joint origin " + o["joint_origin"].dump());
        const auto at = ctx.state.jointOrigins.find(f->id);
        if (at == ctx.state.jointOrigins.end())
            throw FeatureError("'" + field + "': the joint origin " + f->name + " comes after this joint");
        return frameOfAx3(at->second);
    }
    const std::string snap = o.value("snap", std::string("center"));
    if (snap != "center" && snap != "start" && snap != "end" && snap != "middle" && snap != "loop")
        throw FeatureError("'" + field + "': snap must be center, start, end, middle or loop (got '" + snap + "')");
    if (o.contains("frame")) {
        return parseTransform(o["frame"], field + ".frame");
    }
    if (o.contains("point")) {
        const Vec3 at = pointOf(ctx, o["point"], field + ".point");
        const Vec3 z = o.contains("z") ? directionOf(o["z"], field + ".z") : Vec3(Vec3::UnitZ());
        const Vec3 x = o.contains("x") ? directionOf(o["x"], field + ".x") : Vec3(Vec3::UnitX());
        return frameFrom(at, z, x);
    }
    if (o.contains("geometry")) {
        const Json& g = o["geometry"];
        try {
            return frameOfAx3(ctx.plane(g, field));
        } catch (const FeatureError&) {
        }
        try {
            const gp_Ax1 a = ctx.axis(g, field);
            return frameFrom(v3(a.Location().XYZ()), v3(a.Direction().XYZ()), Vec3::UnitX());
        } catch (const FeatureError&) {
        }
        return frameFrom(v3(ctx.point(g, field).XYZ()), Vec3::UnitZ(), Vec3::UnitX());
    }
    if (o.contains("between"))
        return betweenFrame(ctx, o, field);
    if (o.contains("edges"))
        return edgesFrame(ctx, o, field);
    if (o.contains("at")) {
        // A place on a face (Fusion's Ctrl-held snap points: a corner, an edge's middle, a circle's centre): there,
        // turned as the face is (its normal, a round face's axis).
        if (!o["at"].is_object())
            throw FeatureError("'" + field + ".at': an origin, please ({ref, snap}, {point}, ...)");
        // An outline's centre (snap "loop": the face's closed outline that edge runs along, a rectangle's middle).
        if (o.contains("ref") && o["at"].value("snap", std::string()) == "loop" && o["at"].contains("ref")) {
            const auto [fk, fs] = resolvedOne(ctx, o["ref"], field);
            const auto [ek, es] = resolvedOne(ctx, o["at"]["ref"], field + ".at");
            if (fk == RefKind::Face && ek == RefKind::Edge)
                if (const auto c = loopCentre(TopoDS::Face(fs), TopoDS::Edge(es))) {
                    Json base = o;
                    base.erase("at");
                    Xform f = originFrameRaw(ctx, base, field);
                    f.p = *c;
                    return f;
                }
        }
        const Xform at = originFrame(ctx, o["at"], field + ".at");
        if (!o.contains("ref"))
            return at;
        Json base = o;
        base.erase("at");
        Xform f = originFrameRaw(ctx, base, field);   // (its normal: turned once, by the caller)
        f.p = at.p;
        return f;
    }
    if (o.contains("ref")) {
        const auto hits = ctx.resolve(o["ref"], field);
        const auto t = hits.at(0).body->topology();
        const int i = hits[0].topo.at(0);
        if (hits[0].kind == RefKind::Vertex)
            return frameFrom(v3(BRep_Tool::Pnt(TopoDS::Vertex(t->vertices(i + 1))).XYZ()), Vec3::UnitZ(), Vec3::UnitX());
        if (hits[0].kind == RefKind::Edge)
            return frameOfEdge(TopoDS::Edge(t->edges(i + 1)), snap == "loop" ? std::string("middle") : snap);   // (no face: its middle)
        return frameOfFace(TopoDS::Face(t->faces(i + 1)), snap, field);
    }
    if (o.contains("body")) {
        const Body* b = ctx.state.body(o["body"].get<std::string>());
        if (!b)
            throw FeatureError("'" + field + "': no body " + o["body"].dump());
        GProp_GProps g;
        BRepGProp::VolumeProperties(b->shape, g);
        return frameFrom(v3(g.CentreOfMass().XYZ()), Vec3::UnitZ(), Vec3::UnitX());
    }
    throw FeatureError("'" + field + "': an origin is {ref}, {body}, {point}, {geometry}, {between}, {edges} or {frame}");
}

// Which way is out of the material at a joint's pick: a flat face's outward normal, or an
// edge's flat neighbour's (a hole's rim: the face round it; a pin's end: its end face). None for
// anything else (a vertex, a cylinder, a box's edge between two flat faces, a literal point).
std::optional<Vec3> outwardOf(BuildContext& ctx, const Json& o)
{
    if (!o.contains("ref"))
        return std::nullopt;
    const auto hits = ctx.resolve(o["ref"], "origin");
    const auto t = hits.at(0).body->topology();
    const int i = hits[0].topo.at(0);
    auto planeOut = [](const TopoDS_Face& f) -> std::optional<Vec3> {
        BRepAdaptor_Surface s(f);
        if (s.GetType() != GeomAbs_Plane)
            return std::nullopt;
        gp_Dir n = s.Plane().Axis().Direction();
        if (!s.Plane().Direct())   // (a mirrored face: its plane's frame left-handed, its normal the other way)
            n.Reverse();
        if (f.Orientation() == TopAbs_REVERSED)
            n.Reverse();
        return Vec3(n.X(), n.Y(), n.Z());
    };
    if (hits[0].kind == RefKind::Face)
        return planeOut(TopoDS::Face(t->faces(i + 1)));
    if (hits[0].kind != RefKind::Edge)
        return std::nullopt;
    const TopoDS_Edge e = TopoDS::Edge(t->edges(i + 1));
    TopTools_IndexedDataMapOfShapeListOfShape up;
    TopExp::MapShapesAndAncestors(hits[0].body->shape, TopAbs_EDGE, TopAbs_FACE, up);
    const int k = up.FindIndex(e);
    if (k == 0)
        return std::nullopt;
    std::optional<Vec3> found;
    int flat = 0;
    for (const TopoDS_Shape& f : up(k))
        if (auto n = planeOut(TopoDS::Face(f)); n && (!found || (*found - *n).norm() > 1e-6)) {
            found = n;
            ++flat;
        }
    return flat == 1 ? found : std::nullopt;
}

// The motion's frame in the origin's: its z on `axis`, its x on `slide`.
Xform axisFrame(const Json& d)
{
    auto named = [](const Json& j, const std::string& field) -> Vec3 {
        if (j.is_string()) {
            const std::string s = j.get<std::string>();
            if (s == "x") return Vec3::UnitX();
            if (s == "y") return Vec3::UnitY();
            if (s == "z") return Vec3::UnitZ();
            throw FeatureError("'" + field + "' must be x, y, z or [x, y, z] (got '" + s + "')");
        }
        return directionOf(j, field);
    };
    Vec3 z = Vec3::UnitZ();
    if (d.contains("axis"))
        z = named(d["axis"], "axis");
    Vec3 xh = std::abs(z.z()) > 0.9 ? Vec3(Vec3::UnitX()) : Vec3(Vec3::UnitZ());
    if (d.contains("slide")) {
        xh = named(d["slide"], "slide");
        if (std::abs(xh.dot(z)) > 1 - 1e-9)
            throw FeatureError("'slide' can't run along the joint's 'axis'");
    }
    return frameFrom(Vec3::Zero(), z, xh);
}

std::string joinPath(const std::string& a, const std::string& b)
{
    if (a.empty())
        return b;
    return b.empty() ? a : a + "/" + b;
}

std::vector<std::string> splitPath(const std::string& p)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (at < p.size()) {
        const size_t next = p.find('/', at);
        out.push_back(p.substr(at, next == std::string::npos ? std::string::npos : next - at));
        if (next == std::string::npos)
            break;
        at = next + 1;
    }
    return out;
}

bool isAngleName(const std::string& n) { return n == "rotation" || n == "rotation2" || n == "yaw" || n == "pitch" || n == "roll"; }

// The instances of the definition's tree, with their poses as stored (captured positions over them).
void expandInstances(const Definition& def, Assembly& a, const CapturedPositions& captured)
{
    AssemblyInstance root;
    a.instances.push_back(root);
    a.byPath[""] = 0;
    a.ofComponent[""].push_back(0);
    std::vector<Xform> world{Xform()};
    // A copy whose timeline entry is rolled back or suppressed isn't there.
    std::set<std::string> absent;
    const std::vector<char> inBranch = def.branchMask();
    for (size_t i = 0; i < def.features.size(); ++i) {
        const FeatureDef& f = *def.features[i];
        if (f.type == "copy_component" && (f.suppressed || !inBranch[i] || int(i) >= def.activeCount()))
            absent.insert(f.data.value("occurrence", std::string()));
    }
    std::function<void(int, const std::string&, int)> expand = [&](int parent, const std::string& comp, int depth) {
        if (depth > 32)
            return;   // (cycles are refused when they'd be made)
        for (const Occurrence& o : def.occurrences) {
            if (o.parent != comp || absent.count(o.id))
                continue;
            AssemblyInstance in;
            in.path = joinPath(a.instances[size_t(parent)].path, o.id);
            in.occurrence = o.id;
            in.component = o.component;
            in.parent = parent;
            in.grounded = o.grounded;
            in.part = int(a.instances.size());
            auto pose = def.instancePoses.find(in.path);
            const auto took = captured.poses.find(in.path);
            const Xform local = fromTransform(took != captured.poses.end() ? took->second
                                              : pose != def.instancePoses.end() ? pose->second : o.transform);
            world.push_back(world[size_t(parent)] * local);
            const int index = int(a.instances.size());
            a.byPath[in.path] = index;
            a.ofComponent[in.component].push_back(index);
            const std::string childComp = in.component;
            a.instances.push_back(std::move(in));
            expand(index, childComp, depth + 1);
        }
    };
    expand(0, "", 0);
    a.poses = std::move(world);
}

void setError(FeatureRecord& rec, const std::string& message)
{
    rec.status = FeatureRecord::Status::Error;
    if (std::find(rec.messages.begin(), rec.messages.end(), message) == rec.messages.end())
        rec.messages.push_back(message);
}

// The instance of `instance`'s own path a side lands on; throws naming the field.
int sideInstance(const Assembly& a, const std::string& prefix, const Json& side, const std::string& field)
{
    const std::string rel = side.value("occurrence", std::string());
    const int i = a.instanceOf(joinPath(prefix, rel));
    if (i < 0)
        throw FeatureError("'" + field + "': no occurrence '" + rel + "'");
    return i;
}

// The rigid links a sub-assembly's tree makes (docs/phase6/SOLVER.md): a nested instance rides its
// parent, unless joints inside that parent move it. Of a group of siblings jointed only among
// themselves, one stays with the parent (grounded ones if any, or the first).
void addTreeLinks(Assembly& a)
{
    const int n = int(a.instances.size());
    std::vector<int> group(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        group[size_t(i)] = i;
    std::function<int(int)> find = [&](int x) { return group[size_t(x)] == x ? x : group[size_t(x)] = find(group[size_t(x)]); };
    std::vector<char> inScope(static_cast<size_t>(n), 0);
    auto chain = [&](int i) {
        std::vector<int> c;
        for (; i >= 0; i = a.instances[size_t(i)].parent)
            c.push_back(i);
        std::reverse(c.begin(), c.end());
        return c;
    };
    for (const as::Joint& J : a.model.joints) {
        const auto ca = chain(J.a), cb = chain(J.b);
        size_t k = 0;
        while (k + 1 < ca.size() && k + 1 < cb.size() && ca[k + 1] == cb[k + 1])
            ++k;
        const int scope = ca[k];
        const int sa = k + 1 < ca.size() ? ca[k + 1] : scope;
        const int sb = k + 1 < cb.size() ? cb[k + 1] : scope;
        if (sa != scope)
            inScope[size_t(sa)] = 1;
        if (sb != scope)
            inScope[size_t(sb)] = 1;
        group[size_t(find(sa))] = find(sb);
    }
    std::map<int, bool> anchored;   // group -> it holds to its parent already
    for (int i = 1; i < n; ++i) {
        const AssemblyInstance& in = a.instances[size_t(i)];
        if (in.parent == 0 || !inScope[size_t(i)])
            continue;
        if (find(i) == find(in.parent) || in.grounded)
            anchored[find(i)] = true;
    }
    auto link = [&](int child) {
        const int parent = a.instances[size_t(child)].parent;
        a.model.rigid.push_back({parent, child, a.poses[size_t(parent)].inverse() * a.poses[size_t(child)], -1});
    };
    for (int i = 1; i < n; ++i) {
        const AssemblyInstance& in = a.instances[size_t(i)];
        if (in.parent == 0)
            continue;   // top level: free, unless jointed or grounded
        if (!inScope[size_t(i)]) {
            link(i);
            continue;
        }
        if (in.grounded) {
            link(i);
            continue;
        }
        auto& held = anchored[find(i)];
        if (!held) {
            held = true;
            link(i);
        }
    }
}

} // namespace

std::array<double, 12> toTransform(const Xform& x) { return x.toArray(); }
Xform fromTransform(const Transform& t) { return Xform::fromArray(t); }

namespace {
// Each built Position feature, in timeline order.
template <class Fn>
void forBuiltPositions(const Definition& def, Fn fn)
{
    bool any = false;
    for (const FeaturePtr& f : def.features)
        any = any || f->type == "position";
    if (!any)
        return;
    const std::vector<char> inBranch = def.branchMask();
    const size_t active = size_t(std::max(0, def.activeCount()));
    for (size_t i = 0; i < def.features.size() && i < active; ++i) {
        const FeatureDef& f = *def.features[i];
        if (f.type == "position" && !f.suppressed && (i >= inBranch.size() || inBranch[i]) && f.data.is_object())
            fn(i, f);
    }
}
} // namespace

CapturedPositions capturedPositions(const Definition& def)
{
    CapturedPositions out;
    forBuiltPositions(def, [&](size_t, const FeatureDef& f) {
        if (const auto p = f.data.find("poses"); p != f.data.end() && p->is_object())
            for (auto e = p->begin(); e != p->end(); ++e)
                if (e->is_array() && e->size() == 12)
                    out.poses[e.key()] = e->get<Transform>();
        if (const auto v = f.data.find("values"); v != f.data.end() && v->is_object())
            for (auto e = v->begin(); e != v->end(); ++e)
                if (e->is_array())
                    out.values[e.key()] = e->get<std::vector<double>>();
    });
    return out;
}

int positionHolding(const Definition& def, const char* field, const std::string& key)
{
    int found = -1;
    forBuiltPositions(def, [&](size_t i, const FeatureDef& f) {
        if (const auto p = f.data.find(field); p != f.data.end() && p->is_object() && p->contains(key))
            found = int(i);
    });
    return found;
}

void bakePositions(Definition& def)
{
    const CapturedPositions c = capturedPositions(def);
    for (const auto& [path, t] : c.poses) {
        if (path.find('/') != std::string::npos) {
            def.instancePoses[path] = t;
            continue;
        }
        for (Occurrence& o : def.occurrences)
            if (o.id == path && o.parent.empty())
                o.transform = t;
    }
    for (const auto& [key, q] : c.values)
        def.jointValues[key] = q;
    if (def.rollback >= 0) {
        int kept = 0;
        for (int i = 0; i < def.rollback && i < int(def.features.size()); ++i)
            kept += def.features[size_t(i)]->type != "position";
        def.rollback = kept;
    }
    std::erase_if(def.features, [](const FeaturePtr& f) { return f->type == "position"; });
}

Json transformJson(const Xform& x) { return x.toArray(); }

Json assemblySnapshot(const Assembly& a, const Json& pending)
{
    Json poses = Json::object(), values = Json::object();
    for (size_t i = 1; i < a.instances.size() && i < a.poses.size(); ++i)
        if (i < a.freePlaced.size() && a.freePlaced[i])   // (a jointed part's place follows from the values)
            poses[a.instances[i].path] = transformJson(a.poses[size_t(a.instances[i].parent)].inverse() * a.poses[i]);
    for (size_t j = 0; j < a.joints.size() && j < a.values.size(); ++j) {
        const int n = as::dofCount(a.model.joints[j].type);
        if (n <= 0)
            continue;
        values[a.joints[j].key] = std::vector<double>(a.values[j].begin(), a.values[j].begin() + n);
    }
    if (pending.is_object()) {
        for (const char* k : {"poses", "values"})
            if (pending.contains(k) && pending[k].is_object())
                for (auto it = pending[k].begin(); it != pending[k].end(); ++it) {
                    if (std::string(k) == "values") {
                        values[it.key()] = it.value();
                        continue;
                    }
                    const int i = a.instanceOf(it.key());
                    if (i > 0 && size_t(i) < a.freePlaced.size() && a.freePlaced[size_t(i)])
                        poses[it.key()] = it.value();
                }
    }
    return {{"poses", std::move(poses)}, {"values", std::move(values)}};
}

Xform parseTransform(const Json& j, const std::string& field)
{
    if (j.is_array()) {
        if (j.size() != 12)
            throw FeatureError("'" + field + "': a transform is 12 numbers (row-major 3x4)");
        std::array<double, 12> a{};
        for (size_t i = 0; i < 12; ++i) {
            if (!j[i].is_number())
                throw FeatureError("'" + field + "': a transform is 12 numbers (row-major 3x4)");
            a[i] = j[i].get<double>();
        }
        Xform x = Xform::fromArray(a);
        // Rigid, or it couldn't go in the view's transforms: orthonormalized from its columns.
        if ((x.r.transpose() * x.r - Mat3::Identity()).norm() > 1e-6 || x.r.determinant() < 0)
            throw FeatureError("'" + field + "': not a rigid transform");
        return x;
    }
    if (!j.is_object())
        throw FeatureError("'" + field + "': a transform is 12 numbers or {x, y, z, rx, ry, rz}");
    auto num = [&](const char* k) {
        if (!j.contains(k))
            return 0.0;
        if (!j[k].is_number())
            throw FeatureError("'" + field + "." + k + "' must be a number");
        return j[k].get<double>();
    };
    Xform x;
    if (j.contains("axis")) {
        const Vec3 axis = directionOf(j["axis"], field + ".axis");
        const Vec3 about = j.contains("about") ? Vec3(j["about"].at(0).get<double>(), j["about"].at(1).get<double>(), j["about"].at(2).get<double>())
                                                : Vec3(Vec3::Zero());
        x = Xform::translation(about) * Xform::rotation(axis, num("angle") * kPi / 180) * Xform::translation(-about);
    } else {
        x = Xform::rotation(Vec3::UnitZ(), num("rz") * kPi / 180) * Xform::rotation(Vec3::UnitY(), num("ry") * kPi / 180) *
            Xform::rotation(Vec3::UnitX(), num("rx") * kPi / 180);
    }
    x.p += Vec3(num("x"), num("y"), num("z"));
    return x;
}

std::vector<std::string> jointValueNames(as::JointType t)
{
    switch (t) {
    case as::JointType::Rigid: return {};
    case as::JointType::Revolute: return {"rotation"};
    case as::JointType::Slider: return {"slide"};
    case as::JointType::Cylindrical: return {"rotation", "slide"};
    case as::JointType::PinSlot: return {"rotation", "slide"};
    case as::JointType::Planar: return {"rotation", "slide1", "slide2"};
    case as::JointType::Ball: return {"yaw", "pitch", "roll"};
    case as::JointType::Parallel: return {"rotation", "slide1", "slide2", "slide3"};
    case as::JointType::Angle: return {"rotation", "slide1", "slide2", "slide3", "rotation2"};
    case as::JointType::Tangent: return {"rotation", "slide1", "slide2", "rotation2"};
    }
    return {};
}

void splitObjectId(const std::string& object, std::string& body, std::string& path)
{
    const size_t at = object.find('@');
    if (at == std::string::npos) {
        body = object;
        path.clear();
    } else {
        body = object.substr(0, at);
        path = object.substr(at + 1);
    }
}

std::string normalizePath(const Definition& def, const std::string& scope, const std::string& path, const std::string& field)
{
    std::string cur = scope, out;
    for (const std::string& seg : splitPath(path)) {
        const Occurrence* hit = nullptr;
        for (const Occurrence& o : def.occurrences)
            if (o.parent == cur && o.id == seg)
                hit = &o;
        if (!hit)
            for (const Occurrence& o : def.occurrences)
                if (o.parent == cur && o.name == seg)
                    hit = &o;
        if (!hit)
            throw FeatureError("'" + field + "': no occurrence '" + seg + "' in " +
                               (cur.empty() ? std::string("the root") : "component " + cur));
        out = joinPath(out, hit->id);
        cur = hit->component;
    }
    return out;
}

AssemblyPtr buildAssembly(const Definition& def, const ParameterValues& values,
                          const std::vector<std::shared_ptr<const ModelState>>& states,
                          std::vector<FeatureRecord>& records)
{
    const auto t0 = std::chrono::steady_clock::now();
    const int active = def.activeCount();
    bool any = !def.occurrences.empty();
    for (const FeaturePtr& f : def.features)
        any = any || f->type == "joint";
    if (!any)
        return nullptr;

    auto ap = std::make_shared<Assembly>();
    Assembly& a = *ap;
    const CapturedPositions captured = capturedPositions(def);
    expandInstances(def, a, captured);
    for (size_t i = 0; i < a.instances.size(); ++i) {
        as::Part p;
        p.id = a.instances[i].path;
        p.pose = a.poses[i];
        p.grounded = i == 0 || (a.instances[i].parent == 0 && a.instances[i].grounded);
        a.model.parts.push_back(std::move(p));
    }

    const auto keyOf = [](const std::string& feature, const std::string& prefix) {
        return prefix.empty() ? feature : feature + "@" + prefix;
    };
    std::vector<const FeatureDef*> links;
    std::vector<size_t> linkIndex;
    const std::vector<char> inBranch = def.branchMask();
    for (size_t i = 0; i < def.features.size() && int(i) < active; ++i) {
        const FeatureDef& f = *def.features[i];
        if (f.suppressed || !inBranch[i] || i >= records.size() || i >= states.size())
            continue;
        FeatureRecord& rec = records[i];
        if (f.type == "motion_link") {
            links.push_back(&f);
            linkIndex.push_back(i);
            continue;
        }
        if (f.type != "joint" && f.type != "rigid_group")
            continue;
        auto comp = a.ofComponent.find(f.component);
        if (comp == a.ofComponent.end())
            continue;   // its component isn't placed anywhere
        // Geometry as it stands at this point of the timeline.
        ModelState& state = const_cast<ModelState&>(*states[i]);
        BuildContext ctx(def, values, f, state, rec);
        try {
            const Json& d = f.data;
            if (f.type == "rigid_group") {
                const Json& list = d.at("occurrences");
                const Json& relative = d.contains("relative") ? d["relative"] : Json::object();
                for (const int scope : comp->second) {
                    const std::string& prefix = a.instances[size_t(scope)].path;
                    const std::string firstPath = list[0].get<std::string>();
                    const int first = a.instanceOf(joinPath(prefix, firstPath));
                    if (first < 0)
                        throw FeatureError("'occurrences': no occurrence '" + firstPath + "'");
                    for (size_t k = 1; k < list.size(); ++k) {
                        const std::string path = list[k].get<std::string>();
                        const int other = a.instanceOf(joinPath(prefix, path));
                        if (other < 0)
                            throw FeatureError("'occurrences': no occurrence '" + path + "'");
                        as::Joint J;
                        J.id = f.id;
                        J.type = as::JointType::Rigid;
                        J.a = first;
                        J.b = other;
                        J.frameA = relative.contains(path) ? parseTransform(relative[path], "relative")
                                                            : a.poses[size_t(first)].inverse() * a.poses[size_t(other)];
                        a.model.joints.push_back(std::move(J));
                        a.joints.push_back({f.id, keyOf(f.id, prefix) + "#" + std::to_string(k), prefix, "rigid_group"});
                    }
                }
                continue;
            }

            // A Mate feature may hold several mates between the same parts (SolidWorks' PropertyManager, kept open): its
            // own and each of "more", a joint each, keyed "<id>#m<k>".
            std::vector<const Json*> mateList{&f.data};
            if (f.data.contains("more") && f.data["more"].is_array())
                for (const Json& m : f.data["more"])
                    mateList.push_back(&m);
            for (size_t mi = 0; mi < mateList.size(); ++mi) {
            const Json& d = *mateList[mi];
            const std::string jid = mi == 0 ? f.id : f.id + "#m" + std::to_string(mi);
            const as::JointType type = *as::jointTypeFromName(d.at("type").get<std::string>());
            const auto names = jointValueNames(type);
            const Xform axis = axisFrame(d);
            // Offset and angle of b's origin on a's, in a's frame.
            Xform adjust;
            if (d.contains("offset")) {
                if (d["offset"].is_array())
                    adjust.p = pointOf(ctx, d["offset"], "offset");
                else
                    adjust.p = Vec3(0, 0, ctx.length(d["offset"]));
            }
            if (d.contains("angle"))
                adjust.r = Eigen::AngleAxisd(ctx.angle(d["angle"]), Vec3::UnitZ()).toRotationMatrix();
            const bool flip = d.value("flip", false);

            Xform frameA, frameB;
            const bool asBuilt = d.value("as_built", false);
            if (asBuilt) {
                const Xform relative = d.contains("relative") ? parseTransform(d["relative"], "relative") : Xform();
                Xform origin = originFrame(ctx, d.at("origin"), "origin");
                // (In the coordinates of what it was given on: into the `on` side's, as they stood when it was made.)
                if (d.contains("origin_on") && d["origin_on"].is_object() && d["origin_on"].contains("transform"))
                    origin = parseTransform(d["origin_on"]["transform"], "origin_on") * origin;
                if (d.value("on", std::string("a")) == "b") {
                    frameB = origin * axis;
                    frameA = relative * frameB;
                } else {
                    frameA = origin * axis;
                    frameB = relative.inverse() * frameA;
                }
            } else {
                const Xform oa = originFrame(ctx, d.at("a").at("origin"), "a");
                const Xform ob = originFrame(ctx, d.at("b").at("origin"), "b");
                // "mate" (the Joint dialog's, Fusion's way): the picks come together face to face,
                // out of the material each side, so a part's underside picked onto a top sits on
                // it rather than turned over into it; flip turns it the other way. (Without it, b's
                // z simply lines up with a's: joints made before.)
                // (Each pick's "normal" says which of its frame's axes the face normal / axis is on: flip turns b's that
                // way round, a half-turn about the next axis; face to face only when both have it on the same axis.)
                const int ka = normalAxisOf(ctx, d.at("a").at("origin")), kb = normalAxisOf(ctx, d.at("b").at("origin"));
                // Reverse both the picked normal and the selected joint axis.
                // Rotating about the next normal axis can rotate ABOUT the
                // joint axis when the user chose a different axis for motion.
                const Vec3 normal = Vec3::Unit(kb);
                const Vec3 across = normal.cross(Vec3(axis.r.col(2)));
                const Xform turnB = Xform::rotation(across.norm() > 1e-9 ? Vec3(across.normalized()) : flipAxisOf(kb), kPi);
                Xform flipB = flip ? turnB : Xform();
                if (d.value("mate", false) && ka == kb) {
                    const auto na = outwardOf(ctx, d.at("a").at("origin"));
                    const auto nb = outwardOf(ctx, d.at("b").at("origin"));
                    if (na && nb) {
                        const double sa = na->dot(Vec3(oa.r.col(ka))), sb = nb->dot(Vec3(ob.r.col(kb)));
                        if (std::abs(sa) > 1e-6 && std::abs(sb) > 1e-6 && (sa > 0) == (sb > 0))
                            flipB = flip ? Xform() : turnB;
                    }
                }
                frameA = oa * adjust * axis;
                frameB = ob * flipB * axis;
            }

            // Limits and where it starts.
            std::array<as::Limit, as::kMaxDof> limits;
            std::array<double, as::kMaxDof> start{};
            std::array<bool, as::kMaxDof> given{};
            for (size_t k = 0; k < names.size(); ++k) {
                const bool angle = isAngleName(names[k]);
                const auto eval = [&](const Json& v) { return angle ? ctx.angle(v) : ctx.length(v); };
                if (d.contains("limits") && d["limits"].is_object() && d["limits"].contains(names[k])) {
                    // {"min", "max", "rest"}, or [min, max, rest] (each may be null: no limit that side). A list was read
                    // as no limits at all (d.edit wrote one: a hinge limited to 0..0 swung free).
                    const Json& l = d["limits"][names[k]];
                    const auto part = [&](const char* key, size_t index) -> const Json* {
                        if (l.is_object())
                            return l.contains(key) && !l[key].is_null() ? &l[key] : nullptr;
                        if (l.is_array())
                            return index < l.size() && !l[index].is_null() ? &l[index] : nullptr;
                        return nullptr;
                    };
                    if (!l.is_object() && !l.is_array())
                        throw FeatureError("'limits." + names[k] + "': {min, max, rest} or [min, max, rest]");
                    if (const Json* v = part("min", 0)) limits[k].min = eval(*v);
                    if (const Json* v = part("max", 1)) limits[k].max = eval(*v);
                    if (const Json* v = part("rest", 2)) limits[k].rest = eval(*v);
                    if (limits[k].min && limits[k].max && *limits[k].min > *limits[k].max)
                        throw FeatureError("'limits." + names[k] + "': min is above max");
                }
                if (limits[k].rest)
                    start[k] = *limits[k].rest;
                if (d.contains("values") && d["values"].contains(names[k]))
                    start[k] = eval(d["values"][names[k]]);
                given[k] = limits[k].rest || (d.contains("values") && d["values"].contains(names[k]));
            }
            // A mate's fixed middle step: the angle between the faces; a cylinder's radius out from the plane.
            const bool mate = type == as::JointType::Parallel || type == as::JointType::Angle || type == as::JointType::Tangent;
            Xform middle;
            double tangentRadius = 0;
            if (type == as::JointType::Angle) {
                if (!d.contains("tilt"))
                    throw FeatureError("'tilt': an angle joint needs the angle between the faces");
                const double tilt = ctx.angle(d["tilt"]);
                if (std::abs(std::sin(tilt)) < 1e-6)
                    throw FeatureError("'tilt': at 0 or 180 deg the faces are parallel: use a parallel joint");
                middle = Xform::rotation(Vec3::UnitX(), tilt);
            }
            if (type == as::JointType::Tangent) {
                if (!d.contains("radius"))
                    throw FeatureError("'radius': a tangent joint needs the round face's radius");
                tangentRadius = ctx.length(d["radius"]);
                if (tangentRadius <= 0)
                    throw FeatureError("'radius' must be more than zero");
            }

            for (const int scope : comp->second) {
                const std::string& prefix = a.instances[size_t(scope)].path;
                const int ia = sideInstance(a, prefix, d.at("a"), "a"), ib = sideInstance(a, prefix, d.at("b"), "b");
                if (ia == ib)
                    throw FeatureError("'b': a joint joins two different occurrences");
                as::Joint J;
                J.id = jid;
                J.type = type;
                J.a = ia;
                J.b = ib;
                J.frameA = frameA;
                J.frameB = frameB;
                J.limits = limits;
                J.q = start;
                J.middle = middle;
                J.locked = f.data.value("locked", false);
                const std::string key = keyOf(jid, prefix);
                if (mate) {
                    // As SolidWorks' mates: from where the parts stand, the nearest pose that holds, not b snapped onto a.
                    const Xform wa = a.poses[size_t(ia)] * J.frameA;
                    Xform wb = a.poses[size_t(ib)] * J.frameB;
                    if (type == as::JointType::Parallel && !d.contains("flip") && wa.r.col(2).dot(wb.r.col(2)) < 0) {
                        J.frameB = J.frameB * Xform::rotation(Vec3::UnitX(), kPi);   // facing: the way they already are
                        wb = a.poses[size_t(ib)] * J.frameB;
                    }
                    const Xform x = wa.inverse() * wb;
                    if (type == as::JointType::Tangent) {
                        double side = x.p.z() < 0 ? -1.0 : 1.0;
                        if (d.value("flip", false))
                            side = -side;
                        J.middle = Xform::rotation(Vec3::UnitZ(), 0);
                        J.middle.p = Vec3(0, 0, side * tangentRadius);
                        J.middle = J.middle * Xform::rotation(Vec3::UnitX(), kPi / 2);
                    }
                    std::array<double, as::kMaxDof> q{};
                    if (type == as::JointType::Parallel) {
                        q = {std::atan2(x.r(1, 0), x.r(0, 0)), x.p.x(), x.p.y(), x.p.z(), 0};
                    } else {
                        // The rotation as Rz(q0) * middle's tilt * Rz(q_last), the tilted z nearest b's.
                        const Vec3 zb = x.r.col(2);
                        const Vec3 tz = J.middle.r.col(2);   // where the tilt puts z: (0, -sin t, cos t)
                        const double s = -tz.y();
                        const double q0 = std::abs(zb.x()) + std::abs(zb.y()) < 1e-12 ? 0.0 : std::atan2(zb.x() * (s < 0 ? -1 : 1), -zb.y() * (s < 0 ? -1 : 1));
                        const Mat3 rest = (Xform::rotation(Vec3::UnitZ(), q0).r * J.middle.r).transpose() * x.r;
                        const double qn = std::atan2(rest(1, 0), rest(0, 0));
                        if (type == as::JointType::Angle)
                            q = {q0, x.p.x(), x.p.y(), x.p.z(), qn};
                        else
                            q = {q0, x.p.x(), x.p.y(), qn, 0};
                    }
                    for (size_t k = 0; k < names.size(); ++k)
                        if (!given[k])
                            J.q[k] = q[k];
                } else if ((type == as::JointType::Planar || type == as::JointType::Cylindrical) && d.contains("mate_kind")) {
                    // A Mate dialog's coincident, distance or concentric (SolidWorks'): what it leaves free starts where the part
                    // stands, so it moves as little as it must (a joint's snaps the picks' centres together: the part jumped).
                    const Xform x = (a.poses[size_t(ia)] * J.frameA).inverse() * (a.poses[size_t(ib)] * J.frameB);
                    const double turn = std::atan2(x.r(1, 0), x.r(0, 0));
                    std::array<double, as::kMaxDof> q{};
                    if (type == as::JointType::Planar)
                        q = {turn, x.p.x(), x.p.y(), 0, 0};   // (Tx Ty Rz)
                    else
                        q = {turn, x.p.z(), 0, 0, 0};         // (Rz Tz)
                    for (size_t k = 0; k < names.size(); ++k)
                        if (!given[k])
                            J.q[k] = q[k];
                }
                if (auto c = captured.values.find(key); c != captured.values.end()) {
                    for (size_t k = 0; k < std::min<size_t>(as::kMaxDof, c->second.size()); ++k)
                        J.q[k] = c->second[k];
                } else if (auto v = def.jointValues.find(key); v != def.jointValues.end()) {
                    for (size_t k = 0; k < std::min<size_t>(as::kMaxDof, v->second.size()); ++k)
                        J.q[k] = v->second[k];
                }
                if (J.locked && f.data.contains("locked_values")) {
                    const auto v = f.data["locked_values"].find(key);
                    if (v != f.data["locked_values"].end() && v->is_array())
                        for (size_t k = 0; k < std::min<size_t>(as::kMaxDof, v->size()); ++k)
                            J.q[k] = (*v)[k].get<double>();
                }
                a.model.joints.push_back(std::move(J));
                a.joints.push_back({f.id, key, prefix, jointTypeName(type)});
            }
            }   // (each mate)
        } catch (const FeatureError& e) {
            setError(rec, e.what());
        } catch (const std::exception& e) {
            setError(rec, e.what());
        }
    }
    addTreeLinks(a);
    for (AssemblyJoint& j : a.joints)
        if (const FeaturePtr f = def.feature(j.feature))
            j.name = f->name;

    // Motion links (they name joints, for each instance of their component).
    for (size_t li = 0; li < links.size(); ++li) {
        const FeatureDef& f = *links[li];
        FeatureRecord& rec = records[linkIndex[li]];
        ModelState& state = const_cast<ModelState&>(*states[linkIndex[li]]);
        BuildContext ctx(def, values, f, state, rec);
        try {
            const Json& d = f.data;
            const FeaturePtr fa = def.feature(d.at("a").get<std::string>()), fb = def.feature(d.at("b").get<std::string>());
            if (!fa || !fb)
                throw FeatureError(std::string("'") + (fa ? "b" : "a") + "': no such joint");
            auto valueIndex = [&](const FeaturePtr& j, const char* field) {
                if (j->type != "joint")
                    throw FeatureError(std::string("'") + field + "': " + j->name + " isn't a joint");
                const auto type = as::jointTypeFromName(j->data.value("type", std::string()));
                const auto names = type ? jointValueNames(*type) : std::vector<std::string>{};
                if (names.empty())
                    throw FeatureError(std::string("'") + field + "': " + j->name + " has no motion to link");
                const std::string key = std::string(field) + "_value";
                const std::string want = d.value(key, names[0]);
                const auto it = std::find(names.begin(), names.end(), want);
                if (it == names.end())
                    throw FeatureError("'" + key + "': " + j->name + " has no '" + want + "'");
                return std::pair<int, std::string>(int(it - names.begin()), want);
            };
            const auto [da, nameA] = valueIndex(fa, "a");
            const auto [db, nameB] = valueIndex(fb, "b");
            double ratio;
            if (d.contains("ratio")) {
                ratio = ctx.number(d["ratio"]);
            } else {
                const double aa = isAngleName(nameA) ? ctx.angle(d.at("a_amount")) : ctx.length(d.at("a_amount"));
                const double ab = isAngleName(nameB) ? ctx.angle(d.at("b_amount")) : ctx.length(d.at("b_amount"));
                if (std::abs(aa) < 1e-12)
                    throw FeatureError("'a_amount' can't be zero");
                ratio = ab / aa;
            }
            const double offset = !d.contains("offset") ? 0.0 : isAngleName(nameB) ? ctx.angle(d["offset"]) : ctx.length(d["offset"]);
            auto comp = a.ofComponent.find(f.component);
            if (comp == a.ofComponent.end())
                continue;
            for (const int scope : comp->second) {
                const std::string& prefix = a.instances[size_t(scope)].path;
                const std::string pa = joinPath(prefix, d.value("a_in", std::string()));
                const std::string pb = joinPath(prefix, d.value("b_in", std::string()));
                int ja = -1, jb = -1;
                for (size_t j = 0; j < a.joints.size(); ++j) {
                    if (a.joints[j].feature == fa->id && a.joints[j].prefix == pa) ja = int(j);
                    if (a.joints[j].feature == fb->id && a.joints[j].prefix == pb) jb = int(j);
                }
                if (ja < 0 || jb < 0)
                    throw FeatureError(std::string("'") + (ja < 0 ? "a" : "b") + "': that joint isn't active in this component");
                a.model.links.push_back({f.id, ja, da, jb, db, ratio, offset});
                a.linkFeatures.push_back(f.id);
            }
        } catch (const FeatureError& e) {
            setError(rec, e.what());
        }
    }

    as::Solver solver(a.model);
    a.poses = solver.poses();
    a.states.reserve(a.model.joints.size());
    a.values.reserve(a.model.joints.size());
    for (size_t j = 0; j < a.model.joints.size(); ++j) {
        a.states.push_back(solver.jointState(int(j)));
        std::array<double, as::kMaxDof> v{};
        for (int k = 0; k < as::dofCount(a.model.joints[j].type); ++k)
            v[size_t(k)] = solver.value(int(j), k);
        a.values.push_back(v);
    }
    a.dofs = solver.dofs();
    a.freePlaced.assign(a.instances.size(), 0);
    for (size_t i = 1; i < a.instances.size() && i < a.model.parts.size(); ++i)
        a.freePlaced[i] = solver.isFreeRoot(int(i)) ? 1 : 0;
    // Each part's own freedom: what grounding it takes away (none: it's fully constrained by what it's mated to).
    a.freeDofs.assign(a.instances.size(), 0);
    // Not tied to the ground at all: free every way (the solver counts only what joints leave free).
    for (size_t i = 1; i < a.instances.size() && i < a.model.parts.size(); ++i)
        if (!a.model.parts[i].grounded && !solver.isTiedToGround(int(i)))
            a.freeDofs[i] = 6;
    if (a.dofs > 0) {
        for (size_t i = 1; i < a.instances.size(); ++i) {
            if (a.freeDofs[i] == 6)
                continue;
            if (a.instances.size() > 41) {
                a.freeDofs[i] = -1;
                continue;
            }
            if (i >= a.model.parts.size() || a.model.parts[i].grounded)
                continue;
            as::Model held = a.model;
            held.parts[i].grounded = true;
            try {
                as::Solver s(held);
                a.freeDofs[i] = std::max(0, a.dofs - s.dofs());
            } catch (const std::exception&) {
                a.freeDofs[i] = -1;
            }
        }
    }
    a.loops = solver.loopCount();
    a.blocks = solver.blockCount();
    a.clusters = solver.clusterCount();

    // What couldn't hold goes on the feature, red, as a feature that failed does.
    for (size_t j = 0; j < a.states.size(); ++j)
        if (!a.states[j].ok)
            if (auto i = def.indexOf(a.joints[j].feature); i && *i < records.size())
                setError(records[*i], a.states[j].message);
    const auto& linkErrors = solver.linkErrors();
    for (size_t l = 0; l < linkErrors.size(); ++l)
        if (!linkErrors[l].empty())
            if (auto i = def.indexOf(a.linkFeatures[l]); i && *i < records.size())
                setError(records[*i], linkErrors[l]);
    a.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return ap;
}

std::vector<PlacedBody> placedBodies(const RegenResult& r)
{
    std::vector<PlacedBody> out;
    if (!r.finalState)
        return out;
    out.reserve(r.finalState->bodies.size());
    for (const auto& b : r.finalState->bodies) {
        if (!r.assembly) {
            out.push_back({b->id, b->id, "", 0});
            continue;
        }
        auto it = r.assembly->ofComponent.find(b->owner);
        if (it == r.assembly->ofComponent.end())
            continue;   // its component isn't placed anywhere
        for (const int i : it->second) {
            const std::string& path = r.assembly->instances[size_t(i)].path;
            out.push_back({path.empty() ? b->id : b->id + "@" + path, b->id, path, i});
        }
    }
    return out;
}

Xform originFrameOf(BuildContext& ctx, const Json& origin, const std::string& field)
{
    return originFrame(ctx, origin, field);
}

int normalAxisIndex(const std::string& normal)
{
    if (normal == "x" || normal == "X")
        return 0;
    if (normal == "y" || normal == "Y")
        return 1;
    if (normal == "z" || normal == "Z" || normal.empty())
        return 2;
    return -1;
}

Xform withNormalAxis(const Xform& f, int axis)
{
    // The snap's direction (the frame's z) onto `axis`, the others going round with it: a third of a turn about (1, 1, 1)
    // (x: (z, x, y); y: (y, z, x)), right-handed still.
    if (axis != 0 && axis != 1)
        return f;
    Xform out = f;
    const int from[2][3] = {{2, 0, 1}, {1, 2, 0}};
    for (int k = 0; k < 3; ++k)
        out.r.col(k) = f.r.col(from[axis][k]);
    return out;
}

int normalAxisOf(BuildContext& ctx, const Json& origin)
{
    // Each turn moves the snap's direction one or two axes on round (x <- z: +1, y <- z: +2, from where it was).
    int k = 2;
    try {
        if (origin.contains("source_feature")) {
            const auto f = ctx.def.feature(origin["source_feature"].get<std::string>());
            if (f && f->data.contains("joint_origins"))
                k = f->data["joint_origins"].at(origin.at("joint_origin").get<std::string>()).value("normal_axis", 2);
        }
        else if (origin.is_object() && origin.contains("joint_origin") && origin["joint_origin"].is_string())
            if (const FeaturePtr f = ctx.def.feature(origin["joint_origin"].get<std::string>()); f && f->data.contains("origin"))
                k = normalAxisOf(ctx, f->data["origin"]);
        const int own = normalOfField(origin, "origin");
        k = (k + (own + 1) % 3) % 3;
    } catch (const FeatureError&) {
    }
    return k;
}

Vec3 flipAxisOf(int axis)
{
    return axis == 0 ? Vec3(Vec3::UnitY()) : axis == 1 ? Vec3(Vec3::UnitZ()) : Vec3(Vec3::UnitX());
}



Json describeAssembly(const Definition& def, const Assembly& a, const std::vector<Xform>* posesIn,
                      const std::vector<std::array<double, as::kMaxDof>>* valuesIn, const std::vector<as::JointState>* statesIn)
{
    const auto& poses = posesIn ? *posesIn : a.poses;
    const auto& values = valuesIn ? *valuesIn : a.values;
    const auto& states = statesIn ? *statesIn : a.states;
    Json j;
    j["active"] = def.activeComponent;
    Json comps = Json::array();
    auto addComponent = [&](const std::string& id, const std::string& name) {
        Json paths = Json::array();
        if (auto it = a.ofComponent.find(id); it != a.ofComponent.end())
            for (int i : it->second)
                paths.push_back(a.instances[size_t(i)].path);
        comps.push_back({{"id", id}, {"name", name}, {"active", def.activeComponent == id}, {"occurrences", std::move(paths)}});
    };
    addComponent("", "Root");
    for (const Component& c : def.components)
        addComponent(c.id, c.name);
    j["components"] = std::move(comps);

    Json occs = Json::array();
    for (size_t i = 1; i < a.instances.size(); ++i) {
        const AssemblyInstance& in = a.instances[i];
        const Occurrence* o = def.occurrence(in.occurrence);
        const Component* c = def.component(in.component);
        const Xform local = poses[size_t(in.parent)].inverse() * poses[i];
        occs.push_back({{"path", in.path}, {"id", in.occurrence}, {"name", o ? o->name : in.occurrence},
                        {"component", in.component}, {"component_name", c ? c->name : in.component},
                        {"parent", a.instances[size_t(in.parent)].path}, {"grounded", in.grounded},
                        {"free_dof", i < a.freeDofs.size() ? a.freeDofs[i] : -1},
                        {"fully_constrained", in.grounded || (i < a.freeDofs.size() && a.freeDofs[i] == 0)},
                        {"transform", transformJson(poses[i])}, {"local", transformJson(local)}});
    }
    j["occurrences"] = std::move(occs);

    Json joints = Json::array();
    for (size_t k = 0; k < a.joints.size(); ++k) {
        const AssemblyJoint& info = a.joints[k];
        const as::Joint& J = a.model.joints[k];
        const auto names = jointValueNames(J.type);
        Json vals = Json::object(), lims = Json::object(), atLimit = Json::array();
        for (size_t n = 0; n < names.size(); ++n) {
            const double f = isAngleName(names[n]) ? 180.0 / kPi : 1.0;
            vals[names[n]] = values[k][n] * f;
            Json l = Json::object();
            if (J.limits[n].min) l["min"] = *J.limits[n].min * f;
            if (J.limits[n].max) l["max"] = *J.limits[n].max * f;
            if (J.limits[n].rest) l["rest"] = *J.limits[n].rest * f;
            if (!l.empty())
                lims[names[n]] = std::move(l);
            if (states[k].atLimit[n])
                atLimit.push_back(names[n]);
        }
        FeaturePtr f = def.feature(info.feature);
        Json jj{{"id", info.feature}, {"key", info.key}, {"name", f ? f->name : info.feature}, {"type", info.type},
                {"a", a.instances[size_t(J.a)].path}, {"b", a.instances[size_t(J.b)].path},
                {"values", std::move(vals)}, {"limits", std::move(lims)}, {"at_limit", std::move(atLimit)},
                {"ok", states[k].ok}, {"in_loop", states[k].inLoop}, {"locked", J.locked}};
        if (!states[k].message.empty())
            jj["message"] = states[k].message;
        // A joint in a loop: how far it is from holding now (0 on the tree's joints: they hold by construction; a loop's
        // closing joint within Solver::kLoopPosTol mm / kLoopRotTol rad once the loop is solved).
        if (states[k].inLoop || states[k].gap > 0) {
            jj["gap"] = states[k].gap;
            jj["angle_gap"] = states[k].angleGap * 180.0 / kPi;
        }
        joints.push_back(std::move(jj));
    }
    j["joints"] = std::move(joints);
    j["dof"] = a.dofs;
    j["loops"] = a.loops;
    j["blocks"] = a.blocks;
    j["clusters"] = a.clusters;
    j["parts"] = a.instances.size();
    j["solve_ms"] = a.ms;
    return j;
}

// ---- Preparing features ----------------------------------------------------------------

namespace {

const std::string& firstInstanceOf(const Definition& def, const Assembly* current, const std::string& component)
{
    static const std::string root;
    if (component.empty())
        return root;
    if (current)
        if (auto it = current->ofComponent.find(component); it != current->ofComponent.end() && !it->second.empty())
            return current->instances[size_t(it->second.front())].path;
    (void)def;
    return root;
}

// World pose of a path: from the solved assembly if it's there (the occurrence may be younger),
// else composed from what's stored.
Xform worldOf(const Definition& def, const Assembly* current, const std::string& path)
{
    if (current)
        if (const int i = current->instanceOf(path); i >= 0)
            return current->poses[size_t(i)];
    Xform x;
    std::string walked;
    const CapturedPositions captured = capturedPositions(def);
    for (const std::string& seg : splitPath(path)) {
        walked = joinPath(walked, seg);
        const Occurrence* o = def.occurrence(seg);
        if (!o)
            break;
        auto pose = def.instancePoses.find(walked);
        const auto took = captured.poses.find(walked);
        x = x * fromTransform(took != captured.poses.end() ? took->second : pose != def.instancePoses.end() ? pose->second : o->transform);
    }
    return x;
}

// The occurrence (relative to `scope`) a body's component has, when it has just one there.
std::string occurrenceOfBody(const Definition& def, const std::string& scope, const std::string& owner, const std::string& field)
{
    if (owner == scope)
        return "";
    std::vector<std::string> found;
    std::function<void(const std::string&, const std::string&, int)> walk = [&](const std::string& comp, const std::string& prefix, int depth) {
        if (depth > 32)
            return;
        for (const Occurrence& o : def.occurrences) {
            if (o.parent != comp)
                continue;
            const std::string path = joinPath(prefix, o.id);
            if (o.component == owner)
                found.push_back(path);
            walk(o.component, path, depth + 1);
        }
    };
    walk(scope, "", 0);
    if (found.empty())
        throw FeatureError("'" + field + "': that isn't in this component or anything placed in it");
    if (found.size() > 1)
        throw FeatureError("'" + field + "': its component is placed " + std::to_string(found.size()) +
                           " times here: say which ('occurrence')");
    return found[0];
}

// A reference held by an origin (what tells us which occurrence it's on).
const Json* originRef(const Json& origin)
{
    if (origin.contains("ref") && origin["ref"].is_object())
        return &origin["ref"];
    // Between two faces, two edges: the first one's (both on one part).
    for (const char* k : {"between", "edges"})
        if (origin.contains(k) && origin[k].is_array() && !origin[k].empty() && origin[k][0].is_object())
            return &origin[k][0];
    if (origin.contains("at") && origin["at"].is_object())
        return originRef(origin["at"]);
    return nullptr;
}

// The occurrence a side / origin is on, relative to the joint's component.
std::string pathOfOrigin(const Definition& def, const FeatureDef& f, const ModelState& before, const Json& origin,
                         const Assembly* current, const std::string& field)
{
    if (origin.contains("joint_origin")) {
        // Whichever occurrence the geometry it's on belongs to.
        const FeaturePtr jo = def.feature(origin["joint_origin"].get<std::string>());
        if (!jo || jo->type != "joint_origin")
            throw FeatureError("'" + field + "': no joint origin " + origin["joint_origin"].dump());
        return pathOfOrigin(def, f, before, jo->data.at("origin"), current, field);
    }
    if (const Json* ref = originRef(origin)) {
        const std::string scopePath = firstInstanceOf(def, current, f.component);
        if (ref->contains("occurrence") && (*ref)["occurrence"].is_string()) {
            // Picked in the view: a path from the root.
            std::string p = (*ref)["occurrence"].get<std::string>();
            if (!scopePath.empty()) {
                if (p.rfind(scopePath + "/", 0) != 0)
                    throw FeatureError("'" + field + "': that's outside this joint's component");
                p = p.substr(scopePath.size() + 1);
            }
            return p;
        }
        if (ref->contains("body") && (*ref)["body"].is_string()) {
            const Body* b = before.body((*ref)["body"].get<std::string>());
            if (!b)
                throw FeatureError("'" + field + "': no body " + (*ref)["body"].dump() + " before this joint");
            return occurrenceOfBody(def, f.component, b->owner, field);
        }
    }
    if (origin.contains("at") && origin["at"].is_object() && !origin.contains("ref"))
        return pathOfOrigin(def, f, before, origin["at"], current, field);
    if (origin.contains("body") && origin["body"].is_string()) {
        const Body* b = before.body(origin["body"].get<std::string>());
        if (!b)
            throw FeatureError("'" + field + "': no body " + origin["body"].dump() + " before this joint");
        return occurrenceOfBody(def, f.component, b->owner, field);
    }
    if (origin.contains("geometry")) {
        // The origin's planes, axes and point ("XY", "Z", "O"): the joint's own component (the root: the
        // ground). A construction plane / axis / point or a sketch's point or curve: the component it's in.
        const Json& g = origin["geometry"];
        if (g.is_object() && (g.contains("body") || g.contains("kind")))
            return pathOfOrigin(def, f, before, Json{{"ref", g}}, current, field);
        std::string feature;
        if (g.is_string())
            feature = g.get<std::string>();
        else if (g.is_object() && g.contains("sketch") && g["sketch"].is_string())
            feature = g["sketch"].get<std::string>();
        const FeaturePtr ft = feature.empty() ? nullptr : def.feature(feature);
        if (!ft)
            return "";
        return occurrenceOfBody(def, f.component, ft->component, field);
    }
    // A place given by numbers alone (d.origin(point=(x, y, z))): in the joint's own component, as the origin's planes
    // and axes are (the root's: the ground).
    if (origin.contains("point") || origin.contains("frame"))
        return "";
    throw FeatureError("'" + field + "': say which occurrence it's on ('occurrence': a path, or (occurrence, place), "
                       "or a face / edge / vertex of it)");
}

} // namespace

void prepareAssemblyFeature(FeatureDef& f, const Definition& def, const ModelState& before, const Assembly* current)
{
    Json& d = f.data;
    const std::string scopePath = firstInstanceOf(def, current, f.component);
    if (f.type == "joint") {
        // Its own mate, and each of "more" (a Mate feature holding several): each side's occurrence, as picked.
        auto prepareJoint = [&](Json& d) {
            const bool asBuilt = d.value("as_built", false);
            if (d.value("type", std::string()) == "tangent" && !d.contains("radius")) {
                // (SolidWorks' tangent mate picks a flat face and a round one in either order: the round one is b.)
                auto radiusOf = [&](const char* side) -> std::optional<double> {
                    if (!d.contains(side) || !d[side].contains("origin") || !d[side]["origin"].contains("ref"))
                        return std::nullopt;
                    const Resolved r = resolveReference(before, d[side]["origin"]["ref"]);
                    const Body* b = r.ok() ? before.body(r.body) : nullptr;
                    if (!b || r.kind != RefKind::Face || r.topo.empty())
                        return std::nullopt;
                    BRepAdaptor_Surface s(TopoDS::Face(b->topology()->faces(r.topo[0] + 1)));
                    if (s.GetType() == GeomAbs_Cylinder)
                        return s.Cylinder().Radius();
                    return std::nullopt;
                };
                const auto ra = radiusOf("a"), rb = radiusOf("b");
                if (ra && !rb)
                    std::swap(d["a"], d["b"]);
                if (!ra && !rb)
                    throw FeatureError("a tangent mate takes a flat face and a round one");
                d["radius"] = rb ? *rb : *ra;
            }
            for (const char* side : {"a", "b"}) {
                Json& s = d[side];
                if (s.contains("occurrence") && !s["occurrence"].is_string())
                    throw FeatureError("'" + std::string(side) + ".occurrence' must be a path");
                if (s.contains("occurrence")) {
                    s["occurrence"] = normalizePath(def, f.component, s["occurrence"].get<std::string>(), std::string(side) + ".occurrence");
                } else if (s.contains("origin")) {
                    s["occurrence"] = pathOfOrigin(def, f, before, s["origin"], current, side);
                } else if (asBuilt && d.contains("origin") && d.value("on", std::string("a")) == side) {
                    s["occurrence"] = pathOfOrigin(def, f, before, d["origin"], current, side);
                } else {
                    throw FeatureError("'" + std::string(side) + "': say which occurrence ('occurrence')");
                }
                if (s.contains("origin") && s["origin"].contains("joint_origin")) {
                    Json& origin = s["origin"];
                    const std::string path = s["occurrence"].get<std::string>();
                    const std::string leaf = path.substr(path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1);
                    const Occurrence* occ = def.occurrence(leaf);
                    const std::string wanted = origin["joint_origin"].get<std::string>();
                    if (occ)
                        for (const FeaturePtr& source : def.features)
                            if (source->component == occ->component && source->type == "external_design" &&
                                source->data.contains("joint_origins") && source->data["joint_origins"].contains(wanted)) {
                                origin["source_feature"] = source->id;
                                break;
                            }
                }
            }
            if (d["a"]["occurrence"] == d["b"]["occurrence"])
                throw FeatureError("'b': a joint joins two different occurrences");
            const bool fresh = asBuilt && !d.contains("relative");
            if (fresh) {
                const Xform ta = worldOf(def, current, joinPath(scopePath, d["a"]["occurrence"].get<std::string>()));
                const Xform tb = worldOf(def, current, joinPath(scopePath, d["b"]["occurrence"].get<std::string>()));
                d["relative"] = transformJson(ta.inverse() * tb);
            }
            // Where an as-built joint's origin is given: a pick's own occurrence (a hole of either part), or, for numbers and
            // the origin's planes, the joint's component (the world at the top). Its frame is taken into the `on` side's
            // coordinates as they stood when it was made ("origin_on"; a and b from "relative", which holds that). Joints
            // made before this have none: their origin was read in the `on` side's coordinates, whatever it was on.
            if (asBuilt && (fresh || d.contains("origin_on")) && d.contains("origin")) {
                std::string space;
                bool known = true;
                try {
                    space = pathOfOrigin(def, f, before, d["origin"], current, "origin");
                } catch (const FeatureError&) {
                    known = false;
                }
                if (known) {
                    const bool onB = d.value("on", std::string("a")) == "b";
                    const std::string pa = d["a"]["occurrence"].get<std::string>(), pb = d["b"]["occurrence"].get<std::string>();
                    const std::string onPath = onB ? pb : pa, otherPath = onB ? pa : pb;
                    const Xform rel = parseTransform(d["relative"], "relative");
                    Xform x;
                    if (space == onPath)
                        x = Xform();
                    else if (space == otherPath)
                        x = onB ? rel.inverse() : rel;
                    else
                        x = worldOf(def, current, joinPath(scopePath, onPath)).inverse() * worldOf(def, current, joinPath(scopePath, space));
                    d["origin_on"] = {{"space", space}, {"transform", transformJson(x)}};
                }
            }
        };
        prepareJoint(d);
        if (d.contains("more") && d["more"].is_array())
            for (Json& m : d["more"])
                prepareJoint(m);
    } else if (f.type == "rigid_group") {
        Json list = Json::array();
        for (const Json& p : d.at("occurrences")) {
            if (!p.is_string())
                throw FeatureError("'occurrences': paths, please (got " + p.dump() + ")");
            list.push_back(normalizePath(def, f.component, p.get<std::string>(), "occurrences"));
        }
        d["occurrences"] = list;
        if (!d.contains("relative")) {
            const Xform first = worldOf(def, current, joinPath(scopePath, list[0].get<std::string>()));
            Json rel = Json::object();
            for (size_t k = 1; k < list.size(); ++k)
                rel[list[k].get<std::string>()] = transformJson(first.inverse() * worldOf(def, current, joinPath(scopePath, list[k].get<std::string>())));
            d["relative"] = std::move(rel);
        }
    } else if (f.type == "motion_link") {
        for (const char* k : {"a", "b"}) {
            const FeaturePtr j = def.feature(d[k].get<std::string>());
            if (!j)
                throw FeatureError("'" + std::string(k) + "': no joint '" + d[k].get<std::string>() + "'");
            if (j->type != "joint")
                throw FeatureError("'" + std::string(k) + "': " + j->name + " isn't a joint");
            d[k] = j->id;
        }
    }
}

void captureContext(Json& data, const std::string& component, const Definition& def, const Assembly* current)
{
    if (data.is_array()) {
        for (Json& v : data)
            captureContext(v, component, def, current);
        return;
    }
    if (!data.is_object())
        return;
    if (data.contains("occurrence") && data["occurrence"].is_string() && (data.contains("body") || data.contains("sketch") || data.contains("axis"))) {
        const std::string path = data["occurrence"].get<std::string>();
        const std::string here = firstInstanceOf(def, current, component);
        if (path == here) {
            data.erase("context");
        } else {
            const Xform rel = worldOf(def, current, here).inverse() * worldOf(def, current, path);
            if (rel.near(Xform(), 1e-9, 1e-9))
                data.erase("context");
            else
                data["context"] = transformJson(rel);
        }
    }
    for (auto it = data.begin(); it != data.end(); ++it)
        if (it.key() != "context")
            captureContext(it.value(), component, def, current);
}

AssemblyPtr storedPlacement(const Definition& def)
{
    if (def.occurrences.empty())
        return nullptr;
    auto a = std::make_shared<Assembly>();
    expandInstances(def, *a, capturedPositions(def));
    return a;
}

bool followProjection(Json& pj, const std::string& component, const Definition& def, const Assembly* current)
{
    if (!current || !pj.is_object() || !pj.contains("occurrence") || !pj["occurrence"].is_string() ||
        (!pj.contains("body") && !pj.contains("sketch") && !pj.contains("axis")) ||
        pj.contains("curves") || pj.value("follow", true) == false)
        return false;
    const std::string path = pj["occurrence"].get<std::string>();
    if (current->instanceOf(path) < 0)
        return false;   // (not placed now: as it sat)
    const std::string& here = firstInstanceOf(def, current, component);
    const Xform rel = worldOf(def, current, here).inverse() * worldOf(def, current, path);
    Xform had;
    bool readable = true;
    if (pj.contains("context"))
        try {
            had = fromTransform(pj["context"].get<Transform>());
        } catch (const std::exception&) {
            readable = false;
        }
    if (readable && had.near(rel, 1e-9, 1e-9))
        return false;   // (as it is: the same data, the same cache key)
    if (path == here || rel.near(Xform(), 1e-9, 1e-9))
        pj.erase("context");
    else
        pj["context"] = transformJson(rel);
    return true;
}

std::optional<Json> followPartCut(const FeatureDef& hole, const Definition& def, const Assembly* current)
{
    if (hole.type != "hole" || !hole.data.is_object() || !current)
        return std::nullopt;
    const auto pid = hole.data.find("part");
    if (pid == hole.data.end() || !pid->is_string())
        return std::nullopt;
    const FeaturePtr part = def.feature(pid->get<std::string>());
    if (!part || part->type != "standard_part" || part->component == hole.component)
        return std::nullopt;   // (a new body beside it: nothing placed apart)
    const std::string& path = firstInstanceOf(def, current, part->component);
    if (path.empty() || current->instanceOf(path) < 0)
        return std::nullopt;   // (not placed now: where it was made)
    const std::string& here = firstInstanceOf(def, current, hole.component);
    const Xform rel = worldOf(def, current, here).inverse() * worldOf(def, current, path);
    const bool home = rel.near(Xform(), 1e-9, 1e-9);
    const auto had = hole.data.find("_placement");
    if (had == hole.data.end()) {
        if (home)
            return std::nullopt;
    } else if (!home) {
        try {
            if (fromTransform(had->get<Transform>()).near(rel, 1e-9, 1e-9))
                return std::nullopt;   // (as it is: the same data, the same cache key)
        } catch (const std::exception&) {
        }
    }
    Json data = hole.data;
    if (home)
        data.erase("_placement");
    else
        data["_placement"] = transformJson(rel);
    return data;
}

std::optional<Json> followProjections(const FeatureDef& sketch, const Definition& def, const Assembly* current)
{
    if ((sketch.type == "projected_curve" || sketch.type == "curve") && sketch.data.is_object() && current) {
        Json data = sketch.data;
        bool changed = false;
        for (const char* key : {"source", "target", "direction", "faces", "face", "tools", "curves", "points"})
            if (data.contains(key)) {
                Json& refs = data[key];
                if (refs.is_array()) {
                    for (Json& ref : refs)
                        changed = followProjection(ref, sketch.component, def, current) || changed;
                } else {
                    changed = followProjection(refs, sketch.component, def, current) || changed;
                }
            }
        return changed ? std::optional<Json>(std::move(data)) : std::nullopt;
    }
    if (sketch.type != "sketch" || !sketch.data.is_object() || !current)
        return std::nullopt;
    std::optional<Json> out;
    for (const char* field : {"projections", "constraints"})
        if (const auto list = sketch.data.find(field); list != sketch.data.end() && list->is_array())
            for (size_t k = 0; k < list->size(); ++k) {
                const bool relation = std::string(field) == "constraints";
                if (relation && ((*list)[k].value("type", "") != "pierce" || !(*list)[k].contains("source")))
                    continue;
                Json pj = relation ? (*list)[k]["source"] : (*list)[k];
                if (!followProjection(pj, sketch.component, def, current))
                    continue;
                if (!out)
                    out = sketch.data;
                if (relation)
                    (*out)[field][k]["source"] = std::move(pj);
                else
                    (*out)[field][k] = std::move(pj);
            }
    return out;
}

gp_Trsf componentPlacement(const Definition& def, const Assembly* current, const std::string& component)
{
    return contextTrsf(transformJson(worldOf(def, current, firstInstanceOf(def, current, component))));
}

std::optional<Xform> jointOriginWorld(const RegenResult& r, const std::string& id, const LiveAssembly* live)
{
    if (!r.definition || !r.finalState)
        return std::nullopt;
    const FeaturePtr f = r.definition->feature(id);
    const auto at = r.finalState->jointOrigins.find(id);
    if (!f || at == r.finalState->jointOrigins.end())
        return std::nullopt;
    std::string path;
    if (const Json* ref = originRef(f->data.at("origin")); ref && ref->contains("occurrence") && (*ref)["occurrence"].is_string())
        path = (*ref)["occurrence"].get<std::string>();
    else
        path = firstInstanceOf(*r.definition, r.assembly.get(), f->component);
    if (live && r.assembly && &live->assembly() == r.assembly.get())
        if (const int i = r.assembly->instanceOf(path); i >= 0)
            return live->pose(i) * frameOfAx3(at->second);
    return worldOf(*r.definition, r.assembly.get(), path) * frameOfAx3(at->second);
}

std::optional<Xform> jointPickWorld(const RegenResult& r, const Json& pick, const std::string& snap)
{
    if (!r.definition || !r.finalState || !pick.is_object())
        return std::nullopt;
    try {
        // (Its "normal", if it says one: the frame turned so that axis takes the snap's direction.)
        const int normal = normalOfField(pick, "origin");
        if (pick.contains("joint_origin") && pick["joint_origin"].is_string()) {
            const auto w = jointOriginWorld(r, pick["joint_origin"].get<std::string>());
            return w ? std::optional<Xform>(withNormalAxis(*w, normal)) : std::nullopt;
        }
        const Definition& def = *r.definition;
        const Assembly* current = r.assembly.get();
        if (pick.contains("ref") || pick.contains("between") || pick.contains("edges") || pick.contains("at")) {
            // A whole origin (a Ctrl-held face's snap point, between two faces, two edges): its picks bound as the op will
            // bind them, then resolved as the joint will, in the root's scope.
            Json o = pick;
            bindReferences(o, *r.finalState);
            FeatureDef f;
            f.id = "_pick";
            f.type = "joint";
            FeatureRecord rec;
            ModelState& state = const_cast<ModelState&>(*r.finalState);
            BuildContext ctx(def, r.values, f, state, rec);
            const Xform local = originFrame(ctx, o, "origin");
            return worldOf(def, current, pathOfOrigin(def, f, *r.finalState, o, current, "origin")) * local;
        }
        if (pick.contains("geometry")) {
            // Resolved as the joint would, in the root's scope.
            FeatureDef f;
            f.id = "_pick";
            f.type = "joint";
            FeatureRecord rec;
            ModelState& state = const_cast<ModelState&>(*r.finalState);
            BuildContext ctx(def, r.values, f, state, rec);
            Json origin{{"geometry", pick["geometry"]}};
            if (pick.contains("normal"))
                origin["normal"] = pick["normal"];
            const Xform local = originFrame(ctx, origin, "origin");
            return worldOf(def, current, pathOfOrigin(def, f, *r.finalState, origin, current, "origin")) * local;
        }
        // A face / edge / vertex clicked in the view: "<body>@<path>" and its topology index.
        if (!pick.contains("body") || !pick["body"].is_string() || !pick.contains("topo") || !pick["topo"].is_number_integer())
            return std::nullopt;
        std::string body, path;
        splitObjectId(pick["body"].get<std::string>(), body, path);
        const Body* b = r.finalState->body(body);
        if (!b)
            return std::nullopt;
        if (path.empty())
            path = firstInstanceOf(def, current, b->owner);
        const auto t = b->topology();
        const int i = pick["topo"].get<int>();
        const std::string kind = pick.value("kind", std::string());
        Xform local;
        if (kind == "vertex" && i >= 0 && i < t->vertices.Extent())
            local = frameFrom(v3(BRep_Tool::Pnt(TopoDS::Vertex(t->vertices(i + 1))).XYZ()), Vec3::UnitZ(), Vec3::UnitX());
        else if (kind == "edge" && i >= 0 && i < t->edges.Extent())
            local = frameOfEdge(TopoDS::Edge(t->edges(i + 1)), snap);
        else if (kind == "face" && i >= 0 && i < t->faces.Extent())
            local = frameOfFace(TopoDS::Face(t->faces(i + 1)), snap, "origin");
        else
            return std::nullopt;
        return worldOf(def, current, path) * withNormalAxis(local, normal);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::vector<JointSnap> jointFaceSnaps(const RegenResult& r, const Json& pick)
{
    std::vector<JointSnap> out;
    if (!r.definition || !r.finalState || !pick.is_object() || pick.value("kind", std::string()) != "face" || !pick.contains("body") ||
        !pick["body"].is_string() || !pick.contains("topo") || !pick["topo"].is_number_integer())
        return out;
    try {
        const Definition& def = *r.definition;
        std::string body, path;
        splitObjectId(pick["body"].get<std::string>(), body, path);
        const Body* b = r.finalState->body(body);
        if (!b)
            return out;
        if (path.empty())
            path = firstInstanceOf(def, r.assembly.get(), b->owner);
        const auto t = b->topology();
        const int fi = pick["topo"].get<int>();
        if (fi < 0 || fi >= t->faces.Extent())
            return out;
        const TopoDS_Face face = TopoDS::Face(t->faces(fi + 1));
        const Xform world = worldOf(def, r.assembly.get(), path);
        const Xform base = frameOfFace(face, "center", "origin");   // turned as the face is, every one of them
        const auto add = [&](const char* kind, Json origin, const Vec3& at) {
            const Vec3 w = world.apply(at);   // (a repeat of a place already offered: left out)
            for (const JointSnap& s : out)
                if ((s.world.p - w).norm() < 1e-6)
                    return;
            Xform f = base;
            f.p = at;
            out.push_back({kind, std::move(origin), world * f});
        };
        const auto on = [&](const char* kind, int topo) {
            Json s = pick;
            s["kind"] = kind;
            s["topo"] = topo;
            return s;
        };
        add("center", Json{{"ref", pick}, {"snap", "center"}}, base.p);
        BRepAdaptor_Surface surface(face, false);
        if (surface.GetType() == GeomAbs_Cylinder)
            for (const char* end : {"start", "end"})
                add(!strcmp(end, "start") ? "axis_start" : "axis_end", Json{{"ref", pick}, {"snap", end}},
                    frameOfFace(face, end, "origin").p);
        // Its edges (each once; a round face's seam left out), round ones' centres first, then corners, then middles.
        std::vector<std::pair<int, TopoDS_Edge>> edges;
        for (TopExp_Explorer x(face, TopAbs_EDGE); x.More(); x.Next()) {
            const TopoDS_Edge e = TopoDS::Edge(x.Current());
            if (BRep_Tool::IsClosed(e, face) || BRep_Tool::Degenerated(e))
                continue;
            const int ei = t->edges.FindIndex(e) - 1;
            if (ei < 0 || std::any_of(edges.begin(), edges.end(), [&](const auto& q) { return q.first == ei; }))
                continue;
            edges.push_back({ei, e});
        }
        for (const auto& [ei, e] : edges)
            if (BRepAdaptor_Curve(e).GetType() == GeomAbs_Circle)
                add("circle_center", Json{{"ref", pick}, {"at", {{"ref", on("edge", ei)}, {"snap", "center"}}}}, frameOfEdge(e, "center").p);
        // Each closed outline's centre (a rectangle's, a slot's, a polygon's: a pocket or boss outline on the face, or the
        // face's own edge when it isn't its centre), named by its first edge; a lone circle's is its centre already.
        for (TopExp_Explorer w(face, TopAbs_WIRE); w.More(); w.Next()) {
            int first = -1, count = 0;
            for (TopExp_Explorer x(w.Current(), TopAbs_EDGE); x.More(); x.Next()) {
                const TopoDS_Edge e = TopoDS::Edge(x.Current());
                if (BRep_Tool::IsClosed(e, face) || BRep_Tool::Degenerated(e))
                    continue;
                ++count;
                if (first < 0)
                    first = t->edges.FindIndex(e) - 1;
            }
            if (first < 0 || count < 2)
                continue;
            if (const auto c = loopCentre(face, TopoDS::Edge(t->edges(first + 1))))
                add("loop_center", Json{{"ref", pick}, {"at", {{"ref", on("edge", first)}, {"snap", "loop"}}}}, *c);
        }
        for (const auto& [ei, e] : edges) {
            TopoDS_Vertex v0, v1;
            TopExp::Vertices(e, v0, v1);
            if (v0.IsNull() || v1.IsNull() || v0.IsSame(v1))
                continue;   // (a whole circle's one vertex is no corner)
            for (const TopoDS_Vertex& v : {v0, v1})
                if (const int vi = t->vertices.FindIndex(v) - 1; vi >= 0)
                    add("corner", Json{{"ref", pick}, {"at", {{"ref", on("vertex", vi)}}}}, v3(BRep_Tool::Pnt(v).XYZ()));
        }
        for (const auto& [ei, e] : edges) {
            TopoDS_Vertex v0, v1;
            TopExp::Vertices(e, v0, v1);
            if (v0.IsNull() || v1.IsNull() || v0.IsSame(v1))
                continue;   // (a whole circle: its centre is the place)
            add("midpoint", Json{{"ref", pick}, {"at", {{"ref", on("edge", ei)}, {"snap", "middle"}}}}, frameOfEdge(e, "middle").p);
        }
    } catch (const std::exception&) {
    } catch (const Standard_Failure&) {
    }
    return out;
}

// ---- Live ------------------------------------------------------------------------------

LiveAssembly::LiveAssembly(AssemblyPtr assembly)
    : m_assembly(std::move(assembly))
    , m_solver(m_assembly->model)
{
}

void LiveAssembly::notifyMoved()
{
    if (m_listener && !m_solver.changed().empty())
        m_listener(*this);
}

namespace {

bool samePoses(const as::Solver& a, const as::Solver& b)
{
    const auto& pa = a.poses();
    const auto& pb = b.poses();
    if (pa.size() != pb.size())
        return false;
    for (size_t i = 0; i < pa.size(); ++i)
        if (!pa[i].near(pb[i], 1e-9, 1e-9))
            return false;
    return true;
}

} // namespace

void LiveAssembly::markStep()
{
    if (!m_steps.empty() && samePoses(m_steps.back(), m_solver))
        return;   // (nothing moved since the last one: it stands for this one too)
    m_steps.push_back(m_solver);
    constexpr size_t kMaxSteps = 64;
    if (m_steps.size() > kMaxSteps)
        m_steps.erase(m_steps.begin());
}

bool LiveAssembly::undoStep()
{
    while (!m_steps.empty()) {
        as::Solver back = std::move(m_steps.back());
        m_steps.pop_back();
        if (samePoses(back, m_solver))
            continue;   // (a step that moved nothing: the one before it)
        restore(std::move(back));
        return true;
    }
    return false;
}

void LiveAssembly::revert()
{
    m_steps.clear();
    restore(as::Solver(m_assembly->model));
}

bool LiveAssembly::rebase(AssemblyPtr same)
{
    if (!same || same.get() == m_assembly.get())
        return same != nullptr;
    const Assembly& a = *same;
    const Assembly& b = *m_assembly;
    if (a.instances.size() != b.instances.size() || a.joints.size() != b.joints.size() || a.poses.size() != b.poses.size())
        return false;
    bool locksChanged = false;
    for (size_t j = 0; j < a.joints.size(); ++j)
        locksChanged = locksChanged || a.model.joints[j].locked != b.model.joints[j].locked;
    for (size_t i = 0; i < a.instances.size(); ++i)
        if (a.instances[i].path != b.instances[i].path || (!locksChanged && !a.poses[i].near(b.poses[i], 1e-9, 1e-9)))
            return false;
    for (size_t j = 0; j < a.joints.size(); ++j)
        if (a.joints[j].key != b.joints[j].key)
            return false;
    if (locksChanged) {
        // Only the constraint changes: start the new solver at every current live value and placement. Unrelated drags
        // remain pending against the new assembly. Old pending steps can't bypass the new lock; the document keeps their
        // complete history in the lock's undo snapshot and restores it if the lock is undone.
        as::Model model = a.model;
        for (size_t i = 0; i < model.parts.size(); ++i)
            model.parts[i].pose = m_solver.poses()[i];
        for (size_t j = 0; j < model.joints.size(); ++j)
            for (int k = 0; k < as::dofCount(model.joints[j].type); ++k)
                model.joints[j].q[size_t(k)] = m_solver.value(int(j), k);
        m_solver = as::Solver(std::move(model));
        m_steps.clear();
        m_grabPart = -1;
    }
    m_assembly = std::move(same);
    return true;
}

bool LiveAssembly::samePosition(const LiveAssembly& other) const
{
    if (!samePoses(m_solver, other.m_solver) || m_assembly->joints.size() != other.m_assembly->joints.size())
        return false;
    for (size_t j = 0; j < m_assembly->joints.size(); ++j) {
        if (m_assembly->joints[j].key != other.m_assembly->joints[j].key ||
            m_assembly->model.joints[j].type != other.m_assembly->model.joints[j].type)
            return false;
        for (int k = 0; k < as::dofCount(m_assembly->model.joints[j].type); ++k)
            if (std::abs(m_solver.value(int(j), k) - other.m_solver.value(int(j), k)) > 1e-10)
                return false;
    }
    return true;
}

int LiveAssembly::findJoint(const Definition& def, const std::string& joint, const std::string& prefix) const
{
    const auto& joints = m_assembly->joints;
    for (size_t j = 0; j < joints.size(); ++j)
        if (joints[j].key == joint)
            return int(j);
    const FeaturePtr f = def.feature(joint);
    if (!f)
        return -1;
    for (size_t j = 0; j < joints.size(); ++j)
        if (joints[j].feature == f->id && (prefix.empty() || joints[j].prefix == prefix))
            return int(j);
    return -1;
}

namespace {

// A value in a drive: a number (degrees or mm) or an expression. In solver units.
double driveValue(const Definition& def, const Json& v, bool angle, const std::string& field)
{
    if (v.is_number())
        return v.get<double>() * (angle ? kPi / 180.0 : 1.0);
    if (v.is_string()) {
        try {
            return evaluateExpression(v.get<std::string>(), angle ? UnitKind::Angle : UnitKind::Length, def.params, def.params.evaluate());
        } catch (const ExprError& e) {
            throw FeatureError("'" + field + "': '" + v.get<std::string>() + "': " + e.what());
        }
    }
    throw FeatureError("'" + field + "' must be a number or an expression");
}

std::string jointNameOf(const Assembly& a, int j)
{
    if (j < 0 || j >= int(a.joints.size()))
        return "?";
    const AssemblyJoint& info = a.joints[size_t(j)];
    std::string n = info.name.empty() ? info.feature : info.name;
    if (!info.prefix.empty())
        n += " (in " + info.prefix + ")";
    return n;
}

std::string valueText(const Assembly& a, const as::Solver& s, int j, int k)
{
    const auto names = jointValueNames(a.model.joints[size_t(j)].type);
    if (k < 0 || k >= int(names.size()))
        return "";
    const bool angle = isAngleName(names[size_t(k)]);
    char buf[64];
    std::snprintf(buf, sizeof buf, angle ? "%.4g deg" : "%.4g mm", s.value(j, k) * (angle ? 180.0 / kPi : 1.0));
    return (names.size() > 1 ? names[size_t(k)] + " " : std::string()) + buf;
}

// What stopped a step, by name: the joint whose limit held it, or the loop that couldn't close (its joints, how far off).
std::string stepMessage(const Assembly& a, const as::Solver& s, const as::StepResult& r, int driven)
{
    if (r.stopJoint >= 0 && a.model.joints[size_t(r.stopJoint)].locked)
        return jointNameOf(a, r.stopJoint) + " is locked: unlock it to move it";
    char buf[200];
    if (!r.ok && r.loopJoint >= 0) {
        std::string round;
        for (int j : s.loopJoints(r.loopJoint))
            round += (round.empty() ? "" : " > ") + jointNameOf(a, j);
        const bool out = !s.jointState(r.loopJoint).ok;
        std::snprintf(buf, sizeof buf, " (%s stays %.4g mm apart, %.3g deg turned%s)", jointNameOf(a, r.loopJoint).c_str(), r.gap,
                      r.angleGap * 180.0 / kPi, out ? "" : " at the value asked for");
        if (out)
            return "the loop " + round + " isn't held: " + jointNameOf(a, r.loopJoint) + " is over-constrained and left out of the solve" + buf;
        return "the loop " + round + " can't close there" + buf + "; it stopped as far as it goes";
    }
    if (r.limited && r.stopJoint >= 0) {
        if (r.stopJoint == driven)
            return "stopped at its limit (" + valueText(a, s, r.stopJoint, r.stopDof) + ")";
        return "stopped where " + jointNameOf(a, r.stopJoint) + " reaches its limit (" + valueText(a, s, r.stopJoint, r.stopDof) + ")";
    }
    return r.message;
}

} // namespace

void LiveAssembly::enableContact(const RegenResult& r, const std::vector<std::string>& paths)
{
    auto set = std::make_shared<ContactSet>(r, paths);
    set->baseline(m_solver.poses());
    m_contact = set->empty() ? nullptr : std::move(set);
}

template <class Step>
as::StepResult LiveAssembly::guarded(Step step)
{
    m_contactHit = false;
    if (!m_contact)
        return step();
    as::Solver before = m_solver;
    as::StepResult r = step();
    if (m_contact->collides(m_solver.poses(), m_solver.changed())) {
        m_contactHit = true;
        m_solver = std::move(before);
        r.limited = true;
        r.message = "stopped by contact";
        r.stopJoint = -1;
    }
    return r;
}

Json LiveAssembly::drive(const Definition& def, const std::string& joint, const Json& values, const std::string& prefix)
{
    const int j = findJoint(def, joint, prefix);
    if (j < 0)
        throw FeatureError("'joint': no active joint '" + joint + "'");
    const as::Joint& J = m_assembly->model.joints[size_t(j)];
    if (J.locked)
        throw FeatureError(m_assembly->joints[size_t(j)].name + " is locked: unlock it to move it");
    const auto names = jointValueNames(J.type);
    if (names.empty())
        throw FeatureError("'joint': a rigid joint doesn't move");
    const auto t0 = std::chrono::steady_clock::now();
    bool ok = true, limited = false;
    std::string message;
    int iterations = 0;
    auto one = [&](size_t k, const Json& v) {
        const double wanted = driveValue(def, v, isAngleName(names[k]), names[k]);
        as::StepResult r;
        if (m_contact) {
            // In steps no longer than a part could pass through in one go, stopping at the last that was clear.
            const double from = m_solver.value(j, int(k));
            const double step = isAngleName(names[k]) ? 2.0 * kPi / 180.0 : 1.0;
            const int n = std::clamp(int(std::ceil(std::abs(wanted - from) / step)), 1, 4000);
            double clear = from;
            for (int s = 1; s <= n; ++s) {
                const double v = from + (wanted - from) * s / n;
                r = guarded([&] { return m_solver.drive(j, int(k), v); });
                if (m_contactHit) {
                    // Close in on where they meet; each try that hits puts everything back.
                    double hit = v;
                    for (int i = 0; i < 8; ++i) {
                        const double mid = 0.5 * (clear + hit);
                        guarded([&] { return m_solver.drive(j, int(k), mid); });
                        (m_contactHit ? hit : clear) = mid;
                    }
                    guarded([&] { return m_solver.drive(j, int(k), clear); });
                    r.limited = true;
                    r.message = "stopped by contact";
                    r.stopJoint = -1;
                    break;
                }
                if (r.limited || !r.ok)
                    break;
                clear = v;
            }
        } else {
            r = m_solver.drive(j, int(k), wanted);
        }
        ok = ok && r.ok;
        limited = limited || r.limited;
        iterations += r.iterations;
        if (const std::string said = stepMessage(*m_assembly, m_solver, r, j); !said.empty())
            message = said;
    };
    if (values.is_object()) {
        for (auto it = values.begin(); it != values.end(); ++it) {
            const auto n = std::find(names.begin(), names.end(), it.key());
            if (n == names.end())
                throw FeatureError("'values': a " + std::string(as::jointTypeName(J.type)) + " joint has no '" + it.key() + "'");
            one(size_t(n - names.begin()), it.value());
        }
    } else {
        one(0, values);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    Json reached = Json::object();
    for (size_t k = 0; k < names.size(); ++k)
        reached[names[k]] = m_solver.value(j, int(k)) * (isAngleName(names[k]) ? 180.0 / kPi : 1.0);
    Json out{{"ok", ok}, {"limited", limited}, {"values", std::move(reached)}, {"iterations", iterations}, {"ms", ms}};
    if (!message.empty())
        out["message"] = message;
    notifyMoved();
    return out;
}

Json LiveAssembly::drag(const std::string& path, const Json& to, const Json& grabWorld)
{
    const int i = m_assembly->instanceOf(path);
    if (i < 0)
        throw FeatureError("'occurrence': no occurrence '" + path + "'");
    if (!to.is_array() || to.size() != 3)
        throw FeatureError("'to' must be [x, y, z]");
    const Vec3 target(to[0].get<double>(), to[1].get<double>(), to[2].get<double>());
    if (m_grabPart != i)
        markStep();   // (a new drag: a step of its own; the same part held on, the same step)
    if (m_grabPart != i || !grabWorld.is_null()) {
        Vec3 world = m_solver.poses()[size_t(i)].p;
        if (grabWorld.is_array() && grabWorld.size() == 3)
            world = Vec3(grabWorld[0].get<double>(), grabWorld[1].get<double>(), grabWorld[2].get<double>());
        m_grabLocal = m_solver.poses()[size_t(i)].inverse().apply(world);
        m_grabPart = i;
    }
    const auto t0 = std::chrono::steady_clock::now();
    as::StepResult r;
    if (m_contact) {
        const Vec3 from = m_solver.poses()[size_t(i)].apply(m_grabLocal);
        const int n = std::clamp(int(std::ceil((target - from).norm())), 1, 2000);
        double clear = 0;
        for (int s = 1; s <= n; ++s) {
            const double f = double(s) / n;
            r = guarded([&] { return m_solver.dragTo(i, m_grabLocal, from + (target - from) * f); });
            if (m_contactHit) {
                double hit = f;
                for (int b = 0; b < 8; ++b) {
                    const double mid = 0.5 * (clear + hit);
                    guarded([&] { return m_solver.dragTo(i, m_grabLocal, from + (target - from) * mid); });
                    (m_contactHit ? hit : clear) = mid;
                }
                guarded([&] { return m_solver.dragTo(i, m_grabLocal, from + (target - from) * clear); });
                r.limited = true;
                r.message = "stopped by contact";
                r.stopJoint = -1;
                break;
            }
            clear = f;
        }
    } else {
        r = m_solver.dragTo(i, m_grabLocal, target);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const Vec3 now = m_solver.poses()[size_t(i)].apply(m_grabLocal);
    Json out{{"ok", r.ok}, {"limited", r.limited}, {"reached", Json::array({now.x(), now.y(), now.z()})},
             {"gap", (now - target).norm()}, {"iterations", r.iterations}, {"ms", ms}};
    if (const std::string said = stepMessage(*m_assembly, m_solver, r, -1); !said.empty())
        out["message"] = said;
    notifyMoved();
    return out;
}

Json LiveAssembly::place(const std::string& path, const Json& transform)
{
    const int i = m_assembly->instanceOf(path);
    if (i < 0)
        throw FeatureError("'occurrence': no occurrence '" + path + "'");
    markStep();
    const bool ok = m_solver.place(i, parseTransform(transform, "transform"));
    notifyMoved();
    return Json{{"ok", ok}};
}

Json LiveAssembly::toRest()
{
    markStep();
    const as::StepResult r = m_solver.toRest();
    notifyMoved();
    Json unresolved = Json::array();
    for (size_t j = 0; j < m_assembly->model.joints.size(); ++j) {
        const auto& joint = m_assembly->model.joints[j];
        for (int k = 0; k < as::dofCount(joint.type); ++k)
            if (const auto& rest = joint.limits[size_t(k)].rest; rest && std::abs(m_solver.value(int(j), k) - *rest) > 1e-8)
                unresolved.push_back(m_assembly->joints[j].key);
    }
    return {{"ok", r.ok}, {"limited", r.limited}, {"message", r.message}, {"unresolved", unresolved}, {"iterations", r.iterations}};
}

Json LiveAssembly::pending() const
{
    const Assembly& a = *m_assembly;
    Json poses = Json::object();
    const auto& live = m_solver.poses();
    for (size_t i = 1; i < a.instances.size(); ++i)
        if (!live[i].near(a.poses[i], 1e-9, 1e-9))
            poses[a.instances[i].path] = transformJson(live[size_t(a.instances[i].parent)].inverse() * live[i]);
    Json values = Json::object();
    for (size_t j = 0; j < a.joints.size(); ++j) {
        const int n = as::dofCount(a.model.joints[j].type);
        bool differs = false;
        std::vector<double> v(static_cast<size_t>(n));
        for (int k = 0; k < n; ++k) {
            v[size_t(k)] = m_solver.value(int(j), k);
            differs = differs || std::abs(v[size_t(k)] - a.values[j][size_t(k)]) > 1e-12;
        }
        if (differs)
            values[a.joints[j].key] = v;
    }
    Json out = Json::object();
    if (!poses.empty())
        out["poses"] = std::move(poses);
    if (!values.empty())
        out["values"] = std::move(values);
    return out;
}

Json LiveAssembly::describe(const Definition& def) const
{
    std::vector<std::array<double, as::kMaxDof>> values;
    std::vector<as::JointState> states;
    const Assembly& a = *m_assembly;
    values.reserve(a.joints.size());
    states.reserve(a.joints.size());
    for (size_t j = 0; j < a.joints.size(); ++j) {
        std::array<double, as::kMaxDof> v{};
        for (int k = 0; k < as::dofCount(a.model.joints[j].type); ++k)
            v[size_t(k)] = m_solver.value(int(j), k);
        values.push_back(v);
        states.push_back(m_solver.jointState(int(j)));
    }
    return describeAssembly(def, a, &m_solver.poses(), &values, &states);
}

LiveAssembly::MotionPlan LiveAssembly::planMotion(const Definition& def, const Json& spec) const
{
    MotionPlan plan;
    plan.duration = spec.value("duration", 2.0);
    if (plan.duration <= 0)
        throw FeatureError("'duration' must be above zero (seconds)");
    const std::string mode = spec.value("mode", std::string("once"));
    if (mode != "once" && mode != "ping_pong" && mode != "loop")
        throw FeatureError("'mode' must be once, ping_pong or loop (got '" + mode + "')");
    plan.pingPong = mode == "ping_pong";
    plan.loop = mode == "loop";
    Json drives = spec.value("drives", Json::array());
    if (drives.empty()) {
        if (!spec.contains("joint"))
            throw FeatureError("'joint': which joint to play (or 'drives': [...])");
        drives.push_back(spec);
    }
    for (const Json& d : drives) {
        const std::string name = d.value("joint", std::string());
        const int j = findJoint(def, name, d.value("prefix", std::string()));
        if (j < 0)
            throw FeatureError("'joint': no active joint '" + name + "'");
        const as::Joint& J = m_assembly->model.joints[size_t(j)];
        if (J.locked)
            throw FeatureError(m_assembly->joints[size_t(j)].name + " is locked: unlock it to move it");
        const auto names = jointValueNames(J.type);
        if (names.empty())
            throw FeatureError("'joint': " + name + " is rigid: there's nothing to play");
        const std::string which = d.value("value", names[0]);
        const auto n = std::find(names.begin(), names.end(), which);
        if (n == names.end())
            throw FeatureError("'value': a " + std::string(as::jointTypeName(J.type)) + " joint has no '" + which + "'");
        const size_t k = size_t(n - names.begin());
        const bool angle = isAngleName(which);
        MotionDrive md;
        md.joint = j;
        md.dof = int(k);
        if (d.contains("values")) {
            for (const Json& kv : d["values"]) {
                if (!kv.is_array() || kv.size() != 2)
                    throw FeatureError("'values': a list of [seconds, value]");
                md.track.emplace_back(kv[0].get<double>(), driveValue(def, kv[1], angle, "values"));
            }
            if (md.track.empty())
                throw FeatureError("'values': empty");
            std::sort(md.track.begin(), md.track.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
        } else {
            const as::Limit& lim = J.limits[k];
            double from, to;
            if (d.contains("from"))
                from = driveValue(def, d["from"], angle, "from");
            else if (lim.min)
                from = *lim.min;
            else
                from = m_solver.value(j, int(k));
            if (d.contains("to"))
                to = driveValue(def, d["to"], angle, "to");
            else if (lim.max)
                to = *lim.max;
            else if (angle)
                to = from + 2 * kPi;
            else
                throw FeatureError("'to': how far to slide (it has no limit to play up to)");
            md.track = {{0.0, from}, {plan.duration, to}};
        }
        plan.drives.push_back(std::move(md));
    }
    return plan;
}

as::StepResult LiveAssembly::stepMotion(const MotionPlan& plan, double t)
{
    double at = t;
    if (plan.pingPong) {
        const double cycle = std::fmod(t, 2 * plan.duration);
        at = cycle <= plan.duration ? cycle : 2 * plan.duration - cycle;
    } else if (plan.loop) {
        at = std::fmod(t, plan.duration);
    } else {
        at = std::min(t, plan.duration);
    }
    as::StepResult total;
    for (const MotionDrive& d : plan.drives) {
        double v = d.track.back().second;
        if (at <= d.track.front().first) {
            v = d.track.front().second;
        } else {
            for (size_t i = 1; i < d.track.size(); ++i)
                if (at <= d.track[i].first) {
                    const auto& [t0, v0] = d.track[i - 1];
                    const auto& [t1, v1] = d.track[i];
                    v = t1 > t0 ? v0 + (v1 - v0) * (at - t0) / (t1 - t0) : v1;
                    break;
                }
        }
        const as::StepResult r = guarded([&] { return m_solver.drive(d.joint, d.dof, v); });
        total.ok = total.ok && r.ok;
        total.limited = total.limited || r.limited;
        total.iterations += r.iterations;
        if (const std::string said = stepMessage(*m_assembly, m_solver, r, d.joint); !said.empty())
            total.message = said;
        if (!r.ok && total.loopJoint < 0) {
            total.loopJoint = r.loopJoint;
            total.gap = r.gap;
            total.angleGap = r.angleGap;
        }
        if (r.limited && total.stopJoint < 0) {
            total.stopJoint = r.stopJoint;
            total.stopDof = r.stopDof;
        }
        total.value = r.value;
    }
    return total;
}

Json LiveAssembly::motion(const Definition& def, const Json& spec, bool notify)
{
    const MotionPlan plan = planMotion(def, spec);
    markStep();
    const double fps = spec.value("fps", 60.0);
    if (fps <= 0)
        throw FeatureError("'fps' must be above zero");
    const int frames = std::max(1, int(std::ceil(plan.duration * fps))) + 1;
    std::vector<int> samples;
    for (const Json& p : spec.value("sample", Json::array())) {
        const int i = m_assembly->instanceOf(p.get<std::string>());
        if (i < 0)
            throw FeatureError("'sample': no occurrence '" + p.get<std::string>() + "'");
        samples.push_back(i);
    }
    Json trace = Json::array();
    double total = 0, worst = 0;
    int stuck = 0, limited = 0, iterations = 0;
    std::string stuckMessage, limitMessage;
    Json values = Json::array();
    for (int f = 0; f < frames; ++f) {
        const double t = plan.duration * double(f) / double(frames - 1);
        const auto t0 = std::chrono::steady_clock::now();
        const as::StepResult r = stepMotion(plan, t);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        total += ms;
        worst = std::max(worst, ms);
        stuck += !r.ok;
        // What stopped it: the first frame that got stuck says it (else the first a limit held).
        if (!r.ok && stuckMessage.empty())
            stuckMessage = r.message;
        if (r.limited && limitMessage.empty())
            limitMessage = r.message;
        limited += r.limited;
        iterations += r.iterations;
        values.push_back(r.value);
        if (!samples.empty()) {
            Json at = Json::array();
            for (int i : samples) {
                const Vec3 p = m_solver.poses()[size_t(i)].p;
                at.push_back(Json::array({p.x(), p.y(), p.z()}));
            }
            trace.push_back(std::move(at));
        }
        if (notify)
            notifyMoved();
    }
    if (!notify)
        m_solver.clearChanged();
    Json out{{"frames", frames}, {"ms_mean", total / frames}, {"ms_max", worst}, {"stuck", stuck},
             {"limited", limited}, {"iterations", iterations}, {"values", std::move(values)}};
    if (!samples.empty())
        out["trace"] = std::move(trace);
    if (!stuckMessage.empty() || !limitMessage.empty())
        out["message"] = !stuckMessage.empty() ? stuckMessage : limitMessage;
    return out;
}


// ---- Named poses, through the joints ------------------------------------------------------

LiveAssembly::LiveAssembly(AssemblyPtr assembly, const as::Solver& from)
    : m_assembly(std::move(assembly))
    , m_solver(from)
{
}

namespace {

Xform between(const Xform& a, const Xform& b, double s)
{
    Xform x;
    x.p = a.p + (b.p - a.p) * s;
    const Eigen::Quaterniond qa(a.r), qb(b.r);
    x.r = qa.slerp(s, qb).toRotationMatrix();
    return x;
}

} // namespace

LiveAssembly::PosePlan LiveAssembly::planPose(const NamedPose& pose) const
{
    const Assembly& a = *m_assembly;
    PosePlan plan;
    std::set<std::string> found;
    if (pose.values.is_object())
        for (size_t j = 0; j < a.joints.size(); ++j) {
            const auto it = pose.values.find(a.joints[j].key);
            if (it == pose.values.end() || !it->is_array()) {
                // Joints added since this pose start at their rest or design
                // value, instead of staying wherever the last pose left them.
                const auto& joint = a.model.joints[j];
                if (!joint.locked)
                    for (int k = 0; k < as::dofCount(joint.type); ++k)
                        plan.to.push_back({int(j), k, joint.limits[size_t(k)].rest.value_or(a.values[j][size_t(k)])});
                continue;
            }
            found.insert(a.joints[j].key);
            if (a.model.joints[j].locked)
                continue;
            const int n = std::min(as::dofCount(a.model.joints[j].type), int(it->size()));
            for (int k = 0; k < n; ++k)
                if ((*it)[size_t(k)].is_number())
                    plan.to.push_back({int(j), k, (*it)[size_t(k)].get<double>()});
        }
    if (pose.values.is_object())
        for (auto it = pose.values.begin(); it != pose.values.end(); ++it)
            if (!found.count(it.key()))
                plan.missing.push_back(it.key());
    // The parts no joint and no ground places (a mechanism's free root) are carried where the pose has them, one per
    // cluster (what's rigid to it comes along). Placements of jointed parts, which poses saved before kept for every part,
    // are left to the joints: their values place them.
    std::set<int> clusters;
    if (pose.poses.is_object())
        for (auto it = pose.poses.begin(); it != pose.poses.end(); ++it) {
            const int i = a.instanceOf(it.key());
            if (i <= 0) {
                plan.missing.push_back(it.key());
                continue;
            }
            if (!m_solver.isFreeRoot(i) || !clusters.insert(m_solver.clusterOf(i)).second)
                continue;
            try {
                plan.free.push_back({i, Xform(), parseTransform(it.value(), "poses")});
            } catch (const FeatureError&) {
            }
        }
    return plan;
}

as::StepResult LiveAssembly::stepPose(PosePlan& plan, double s)
{
    s = std::clamp(s, 0.0, 1.0);
    if (!plan.started) {
        // From where things stand when it starts.
        plan.started = true;
        for (PosePlan::Free& f : plan.free)
            f.from = m_solver.poses()[size_t(f.part)];
        plan.from.clear();
        for (as::ValueGoal& g : plan.to) {
            const double now = m_solver.value(g.joint, g.dof);
            const as::Joint& J = m_assembly->model.joints[size_t(g.joint)];
            const as::Limit& lim = J.limits[size_t(g.dof)];
            // An angle with no limit either way: the shorter way round (350 deg from -10 is 20 deg away, not 360).
            if (as::dofIsAngle(J.type, g.dof) && !lim.min && !lim.max)
                g.value = now + std::remainder(g.value - now, 2.0 * kPi);
            plan.from.push_back({g.joint, g.dof, now});
            // How far it goes on the whole way (drive's steps), so the same values lead every frame (Solver::setValues).
            g.lead = std::abs(g.value - now) / (as::dofIsAngle(J.type, g.dof) ? 0.15 : std::max(1e-9, m_solver.scale() * 0.05));
        }
    }
    auto go = [&](double at) {
        for (const PosePlan::Free& f : plan.free) {
            const int parent = m_assembly->instances[size_t(f.part)].parent;
            const Xform to = (parent >= 0 ? m_solver.poses()[size_t(parent)] : Xform()) * f.to;
            m_solver.place(f.part, between(f.from, to, at));
        }
        std::vector<as::ValueGoal> goals = plan.to;
        for (size_t i = 0; i < goals.size(); ++i)
            goals[i].value = plan.from[i].value + (plan.to[i].value - plan.from[i].value) * at;
        const double prev = plan.at;
        as::StepResult r = m_solver.travel(goals);
        plan.at = r.ok ? at : prev + (at - prev) * r.value;
        return r;
    };
    as::StepResult r;
    if (!m_contact) {
        r = go(s);
    } else {
        // Parts that stop at each other (contact sets): in short steps, each taken back if it makes parts cross, stopping at
        // the last one clear.
        const double start = plan.at;
        const int n = std::clamp(int(std::ceil(std::abs(s - start) / 0.02)), 1, 500);
        for (int k = 1; k <= n; ++k) {
            const double was = plan.at;
            r = guarded([&] { return go(start + (s - start) * k / n); });
            if (m_contactHit) {
                plan.at = was;
                break;
            }
            if (!r.ok)
                break;
        }
    }
    r.value = plan.at;
    r.message = stepMessage(*m_assembly, m_solver, r, -1);
    return r;
}

Json LiveAssembly::goToPose(const NamedPose& pose)
{
    const auto t0 = std::chrono::steady_clock::now();
    PosePlan plan = planPose(pose);
    const as::StepResult r = stepPose(plan, 1.0);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    Json out{{"ok", r.ok}, {"limited", r.limited}, {"missing", plan.missing}, {"iterations", r.iterations}, {"ms", ms}};
    if (!r.message.empty())
        out["message"] = r.message;
    notifyMoved();
    return out;
}

Json LiveAssembly::posePath(const NamedPose& pose, int frames, const std::vector<std::string>& sample) const
{
    LiveAssembly copy(m_assembly, m_solver);
    PosePlan plan = copy.planPose(pose);
    const Assembly& a = *m_assembly;
    frames = std::clamp(frames, 1, 2000);
    Json out = Json::array();
    for (int k = 1; k <= frames; ++k) {
        const double s = double(k) / frames;
        const as::StepResult r = copy.stepPose(plan, s);
        double gap = 0, angleGap = 0;
        Json values = Json::object();
        for (size_t j = 0; j < a.joints.size(); ++j) {
            const as::JointState& st = copy.solver().jointState(int(j));
            if (st.inLoop) {
                gap = std::max(gap, st.gap);
                angleGap = std::max(angleGap, st.angleGap);
            }
            const auto names = jointValueNames(a.model.joints[j].type);
            if (names.empty())
                continue;
            Json v = Json::array();
            for (size_t n = 0; n < names.size(); ++n)
                v.push_back(copy.solver().value(int(j), int(n)) * (isAngleName(names[n]) ? 180.0 / kPi : 1.0));
            values[a.joints[j].key] = std::move(v);
        }
        Json row{{"at", s}, {"ok", r.ok}, {"limited", r.limited}, {"gap", gap}, {"angle_gap", angleGap * 180.0 / kPi},
                 {"values", std::move(values)}};
        if (!sample.empty()) {
            Json poses = Json::object();
            for (const std::string& path : sample)
                if (const int i = a.instanceOf(path); i >= 0)
                    poses[path] = transformJson(copy.pose(i));
            row["poses"] = std::move(poses);
        }
        if (!r.message.empty())
            row["message"] = r.message;
        out.push_back(std::move(row));
    }
    return out;
}

} // namespace cc::doc
