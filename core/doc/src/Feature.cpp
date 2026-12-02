#include "cc/kernel/Mesh.h"
#include "cc/doc/Feature.h"

#include "cc/doc/Definition.h"
#include "cc/doc/Naming.h"

#include <TopLoc_Location.hxx>
#include <Poly_Triangulation.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRep_Tool.hxx>
#include <TopoDS.hxx>
#include <gp_Pln.hxx>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <thread>

namespace cc::doc {

gp_Trsf contextTrsf(const Json& context)
{
    gp_Trsf t;
    const std::vector<double> v = context.get<std::vector<double>>();
    if (v.size() != 12)
        throw FeatureError("a reference's 'context' is a 3x4 transform (12 numbers)");
    t.SetValues(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11]);
    return t;
}

std::string_view statusName(FeatureRecord::Status s)
{
    switch (s) {
    case FeatureRecord::Status::Ok: return "ok";
    case FeatureRecord::Status::Warning: return "warning";
    case FeatureRecord::Status::Error: return "error";
    case FeatureRecord::Status::Suppressed: return "suppressed";
    case FeatureRecord::Status::RolledBack: return "rolled back";
    case FeatureRecord::Status::OtherBranch: return "other branch";
    }
    return "?";
}

namespace {

double evalField(const BuildContext& ctx, const Json& field, UnitKind kind)
{
    if (field.is_number())
        return field.get<double>() * (kind == UnitKind::Angle ? 3.14159265358979323846 / 180.0 : 1.0);
    if (!field.is_string())
        throw FeatureError("expected an expression, got " + field.dump());
    try {
        return evaluateExpression(field.get<std::string>(), kind, ctx.def.params, ctx.values);
    } catch (const ExprError& e) {
        throw FeatureError("'" + field.get<std::string>() + "': " + e.what());
    }
}

} // namespace

void testBuildDelay(const FeatureDef& feature)
{
    const char* v = std::getenv("CLEANCAD_TEST_BUILD_DELAY_MS");   // (each time: a test turns it on and off)
    const int ms = v ? std::max(0, std::atoi(v)) : 0;
    if (ms <= 0)
        return;
    if (const FeatureType* t = findFeatureType(feature.type); t && t->assemblyOnly)
        return;
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void forEachExpression(const FeatureDef& f, const std::function<void(const std::string& text, UnitKind unit)>& visit)
{
    const FeatureType* t = findFeatureType(f.type);
    if (!t || !t->expressions)
        return;
    Json copy = f.data;
    t->expressions(copy, [&](Json& field, UnitKind unit) {
        if (field.is_string())
            visit(f.type == "curve" && f.data.value("kind", "") == "equation"
                ? Expression::parse(field.get<std::string>()).renamed("t", "0") : field.get<std::string>(), unit);
    });
}

double BuildContext::length(const Json& f) const { return evalField(*this, f, UnitKind::Length); }
double BuildContext::angle(const Json& f) const { return evalField(*this, f, UnitKind::Angle); }
double BuildContext::number(const Json& f) const { return evalField(*this, f, UnitKind::Unitless); }

void BuildContext::warn(std::string message)
{
    record.messages.push_back(std::move(message));
    if (record.status == FeatureRecord::Status::Ok)
        record.status = FeatureRecord::Status::Warning;
}

std::string BuildContext::addBody(TopoDS_Shape solid, FaceNamesPtr names)
{
    auto b = std::make_shared<Body>();
    b->id = feature.id + ".b" + std::to_string(m_bodiesAdded++);
    b->name = "Body" + std::to_string(++state.bodyCounter);
    b->names = completeNames(solid, names, feature.id);
    b->shape = std::move(solid);
    b->createdBy = feature.id;
    b->owner = feature.component;
    b->component = !b->owner.empty();
    const std::string id = b->id;
    // A build starts at the preceding feature's state; this feature's monotonically numbered ids are new. Searching
    // all preceding bodies for each addition made a large stored insert quadratic in the assembly's body count.
    if (std::getenv("CLEANCAD_TEST_LINEAR_NEW_BODIES"))
        state.replaceBody(id, std::move(b));
    else
        state.bodies.push_back(std::move(b));
    return id;
}

bool BuildContext::owns(const Body& b) const
{
    return b.owner == feature.component;
}

void BuildContext::setBody(const Body& old, const NamedShape& s)
{
    if (const auto source = def.feature(old.createdBy); source && source->type == "deformation")
        throw FeatureError(old.name + " is a live deformation: bake a snapshot before modifying its mesh");
    if (!owns(old)) {
        const auto it = def.bodyNames.find(old.id);
        throw FeatureError((it != def.bodyNames.end() ? it->second : old.name) +
                           " is in another component: activate that component to change it");
    }
    auto b = std::make_shared<Body>();
    b->id = old.id;
    b->name = old.name;
    b->createdBy = old.createdBy;
    b->component = old.component;
    b->owner = old.owner;
    b->names = completeNames(s.shape, s.names, feature.id);
    b->shape = s.shape;
    state.replaceBody(old.id, std::move(b));
}

bool BuildContext::meshWelcome() const
{
    const std::string& t = feature.type;
    return t.rfind("mesh_", 0) == 0 || t == "surface" || t == "move" || t == "remove" || t == "scale" || t == "mirror" || t == "pattern" || t == "joint" ||
           t == "joint_origin" || t == "rigid_group" || t == "to_component" || t == "base_feature" || t == "external_design" || t == "derive" || t == "canvas";
}

bool BuildContext::surfaceWelcome() const
{
    const std::string& t = feature.type;
    return t == "shape_tools" || t == "curve" || t == "projected_curve" || t.rfind("surface", 0) == 0 || t.rfind("mesh_", 0) == 0 || t == "move" || t == "remove" || t == "scale" || t == "mirror" || t == "pattern" ||
           t == "split_body" || t == "joint" || t == "joint_origin" || t == "rigid_group" || t == "to_component" || t == "base_feature" || t == "align" ||
           t == "external_design" || t == "derive" || t == "canvas" || t == "decal";
}

void BuildContext::refuseSurface(const Body& b, const std::string& field) const
{
    if (!surfaceWelcome() && b.isSurface()) {
        const auto named = def.bodyNames.find(b.id);
        throw FeatureError("'" + field + "': " + (named != def.bodyNames.end() ? named->second : b.defaultName()) +
                           " is a surface, with no enclosed volume: use Thicken, or Patch and Stitch a closed volume first");
    }
}

void BuildContext::refuseMesh(const Body& b, const std::string& field) const
{
    if (!meshWelcome() && cc::kernel::isMeshShape(b.shape)) {
        const auto named = def.bodyNames.find(b.id);
        throw FeatureError("'" + field + "': " + (named != def.bodyNames.end() ? named->second : b.name) +
                           " is a mesh, with no real surfaces: Mesh > Convert Mesh makes it a body");
    }
}

std::vector<BuildContext::Hit> BuildContext::resolve(const Json& refs, const std::string& field)
{
    std::vector<Hit> out;
    std::vector<const Json*> list;
    if (refs.is_array())
        for (const Json& r : refs)
            list.push_back(&r);
    else if (refs.is_object())
        list.push_back(&refs);
    int lost = 0;
    for (size_t i = 0; i < list.size(); ++i) {
        const Json& ref = *list[i];
        if (isRawReference(ref))
            throw FeatureError("'" + field + "': a reference by index was never bound (add it through an op)");
        const Resolved r = resolveReference(state, ref);
        Json rec{{"field", field}, {"index", i}, {"kind", refKindName(r.kind)}, {"how", r.how}};
        rec["body"] = r.body;
        rec["topo"] = r.topo;
        record.refs.push_back(std::move(rec));
        if (!r.message.empty())
            warn("'" + field + "' " + std::to_string(i + 1) + ": " + r.message);
        if (!r.ok()) {
            ++lost;
            continue;
        }
        if (const Body* hit = state.body(r.body))
            refuseMesh(*hit, field);
        out.push_back({state.body(r.body), r.kind, r.topo, int(i)});
    }
    if (!list.empty() && lost == int(list.size()))
        throw FeatureError("'" + field + "': " + (list.size() == 1 ? std::string("what it used is gone")
                                                                    : "everything it used is gone") +
                           " (reselect)");
    return out;
}

namespace {

const SketchGeometry* sketchOf(const BuildContext& ctx, const Json& ref, const std::string& field)
{
    const std::string name = ref["sketch"].is_string() ? ref["sketch"].get<std::string>() : "";
    FeaturePtr f = ctx.def.sketchFeature(name);
    if (!f)
        throw FeatureError("'" + field + "': no sketch '" + name + "'");
    auto it = ctx.state.sketches.find(f->id);
    if (it == ctx.state.sketches.end())
        throw FeatureError("'" + field + "': sketch '" + name + "' is not built before this feature");
    return it->second.get();
}

gp_Pnt sketchPointWorld(const SketchGeometry& g, const std::string& id, const std::string& field)
{
    const cc::sketch::Point* p = g.solved ? g.solved->point(id) : nullptr;
    if (!p)
        throw FeatureError("'" + field + "': no point '" + id + "' in the sketch");
    return g.frame.Location().Translated(gp_Vec(g.frame.XDirection()) * p->x + gp_Vec(g.frame.YDirection()) * p->y);
}

enum class GeoKind { Plane, Axis, Point };

struct Geo {
    GeoKind kind;
    gp_Ax3 plane;
    gp_Ax1 axis;
    gp_Pnt point;
};

Geo geometryIn(BuildContext& ctx, const Json& ref, const std::string& field);

// In the feature's component: a reference into another component's occurrence holds how that
// sat ("context"); see captureContext.
Geo geometryOf(BuildContext& ctx, const Json& ref, const std::string& field)
{
    Geo g = geometryIn(ctx, ref, field);
    if (!ref.is_object() || !ref.contains("context"))
        return g;
    const gp_Trsf t = contextTrsf(ref["context"]);
    g.plane.Transform(t);
    g.axis.Transform(t);
    g.point.Transform(t);
    return g;
}

Geo geometryIn(BuildContext& ctx, const Json& ref, const std::string& field)
{
    Geo g{GeoKind::Point, gp_Ax3(), gp_Ax1(), gp_Pnt()};
    if (ref.is_object() && ref.contains("frame") && ref["frame"].is_object()) {
        // A plane written out (a derived sketch: where it stood in its own design).
        const Json& f = ref["frame"];
        const auto v = [&](const char* key) {
            const Json& a = f.at(key);
            return gp_XYZ(a.at(0).get<double>(), a.at(1).get<double>(), a.at(2).get<double>());
        };
        g.kind = GeoKind::Plane;
        g.plane = gp_Ax3(gp_Pnt(v("origin")), gp_Dir(v("normal")), gp_Dir(v("x")));
        return g;
    }
    if (ref.is_string()) {
        const std::string name = ref.get<std::string>();
        gp_Ax3 ax;
        if (standardPlane(name, ax)) {
            g.kind = GeoKind::Plane;
            g.plane = ax;
            return g;
        }
        if (name == "X" || name == "Y" || name == "Z") {
            g.kind = GeoKind::Axis;
            g.axis = gp_Ax1(gp_Pnt(0, 0, 0), name == "X" ? gp_Dir(1, 0, 0) : name == "Y" ? gp_Dir(0, 1, 0) : gp_Dir(0, 0, 1));
            return g;
        }
        if (name == "O") {
            g.point = gp_Pnt(0, 0, 0);
            return g;
        }
        FeaturePtr f = ctx.def.feature(name);
        const std::string id = f ? f->id : name;
        if (auto it = ctx.state.planes.find(id); it != ctx.state.planes.end()) {
            g.kind = GeoKind::Plane;
            g.plane = it->second.frame;
            return g;
        }
        if (auto it = ctx.state.axes.find(id); it != ctx.state.axes.end()) {
            g.kind = GeoKind::Axis;
            g.axis = it->second.axis;
            return g;
        }
        if (auto it = ctx.state.points.find(id); it != ctx.state.points.end()) {
            g.point = it->second.point;
            return g;
        }
        if (f)
            throw FeatureError("'" + field + "': " + f->name + " is not built (suppressed, failed or after this feature)");
        throw FeatureError("'" + field + "': no plane, axis or point '" + name + "'");
    }
    if (ref.is_object() && ref.contains("sketch")) {
        const SketchGeometry* sk = sketchOf(ctx, ref, field);
        if (ref.contains("point")) {
            g.point = sketchPointWorld(*sk, ref["point"].get<std::string>(), field);
            return g;
        }
        const std::string cid = ref.value("curve", std::string());
        const cc::sketch::Curve* c = nullptr;
        if (sk->solved)
            for (const auto& cc : sk->solved->curves)
                if (cc.id == cid)
                    c = &cc;
        if (!c)
            throw FeatureError("'" + field + "': no curve '" + cid + "' in the sketch");
        if (c->type == cc::sketch::CurveType::Line) {
            const gp_Pnt a = sketchPointWorld(*sk, c->a, field), b = sketchPointWorld(*sk, c->b, field);
            if (a.Distance(b) < 1e-9)
                throw FeatureError("'" + field + "': the line has no length");
            g.kind = GeoKind::Axis;
            g.axis = gp_Ax1(a, gp_Dir(gp_Vec(a, b)));
            return g;
        }
        if (c->type == cc::sketch::CurveType::Circle || c->type == cc::sketch::CurveType::Arc) {
            g.kind = GeoKind::Axis;
            g.axis = gp_Ax1(sketchPointWorld(*sk, c->center, field), sk->frame.Direction());
            return g;
        }
        throw FeatureError("'" + field + "': use a line, circle or arc of the sketch");
    }
    if (ref.is_object() && ref.contains("body")) {
        const auto hits = ctx.resolve(ref, field);
        const Body* b = hits.at(0).body;
        const auto t = b->topology();
        const int i = hits[0].topo.at(0);
        if (hits[0].kind == RefKind::Vertex) {
            g.point = BRep_Tool::Pnt(TopoDS::Vertex(t->vertices(i + 1)));
            return g;
        }
        if (hits[0].kind == RefKind::Face) {
            const TopoDS_Face f = TopoDS::Face(t->faces(i + 1));
            BRepAdaptor_Surface s(f, false);
            switch (s.GetType()) {
            case GeomAbs_Plane: {
                const gp_Pln pl = s.Plane();
                // The outward side, right-handed.
                gp_Dir n = pl.Axis().Direction();
                if (f.Orientation() == TopAbs_REVERSED)
                    n.Reverse();
                g.kind = GeoKind::Plane;
                g.plane = gp_Ax3(pl.Location(), n, pl.XAxis().Direction());
                return g;
            }
            case GeomAbs_Cylinder:
                g.kind = GeoKind::Axis;
                g.axis = s.Cylinder().Axis();
                return g;
            case GeomAbs_Cone:
                g.kind = GeoKind::Axis;
                g.axis = s.Cone().Axis();
                return g;
            case GeomAbs_Torus:
                g.kind = GeoKind::Axis;
                g.axis = s.Torus().Axis();
                return g;
            case GeomAbs_Sphere:
                g.point = s.Sphere().Location();
                return g;
            default: {
                // A mesh body's face (triangles, no surface): a plane if they all lie in one.
                TopLoc_Location loc;
                const Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(f, loc);
                if (!tri.IsNull() && tri->NbTriangles() > 0) {
                    gp_XYZ normal(0, 0, 0), centre(0, 0, 0);
                    double area = 0;
                    for (int k = 1; k <= tri->NbTriangles(); ++k) {
                        int a, b, c;
                        tri->Triangle(k).Get(a, b, c);
                        const gp_XYZ pa = tri->Node(a).Transformed(loc.Transformation()).XYZ(), pb = tri->Node(b).Transformed(loc.Transformation()).XYZ(),
                                     pc = tri->Node(c).Transformed(loc.Transformation()).XYZ();
                        const gp_XYZ cr = (pb - pa).Crossed(pc - pa);
                        normal += cr;
                        area += cr.Modulus() / 2;
                        centre += (pa + pb + pc) * (cr.Modulus() / 6);
                    }
                    if (area > 1e-12 && normal.Modulus() > 1e-12) {
                        centre /= area;
                        gp_Dir n(normal);
                        if (f.Orientation() == TopAbs_REVERSED)
                            n.Reverse();
                        double worst = 0, size = 0;
                        for (int k = 1; k <= tri->NbNodes(); ++k) {
                            const gp_XYZ q = tri->Node(k).Transformed(loc.Transformation()).XYZ() - centre;
                            worst = std::max(worst, std::abs(q.Dot(n.XYZ())));
                            size = std::max(size, q.Modulus());
                        }
                        if (worst <= 1e-4 + 1e-4 * size) {
                            g.kind = GeoKind::Plane;
                            g.plane = gp_Ax3(gp_Pnt(centre), n);
                            return g;
                        }
                    }
                    throw FeatureError("'" + field + "': that mesh face isn't flat (Generate Face Groups splits a mesh into its flat faces; or pick a plane)");
                }
                throw FeatureError("'" + field + "': that face is neither planar nor round");
            }
            }
        }
        const TopoDS_Edge e = TopoDS::Edge(t->edges(i + 1));
        BRepAdaptor_Curve c(e);
        if (c.GetType() == GeomAbs_Line) {
            gp_Pnt a = c.Value(c.FirstParameter()), b = c.Value(c.LastParameter());
            if (e.Orientation() == TopAbs_REVERSED)
                std::swap(a, b);
            g.kind = GeoKind::Axis;
            g.axis = gp_Ax1(a, gp_Dir(gp_Vec(a, b)));
            return g;
        }
        if (c.GetType() == GeomAbs_Circle) {
            g.kind = GeoKind::Axis;
            g.axis = c.Circle().Axis();
            return g;
        }
        throw FeatureError("'" + field + "': use a straight or circular edge");
    }
    throw FeatureError("'" + field + "': not a plane, axis or point reference: " + ref.dump());
}

} // namespace

gp_Ax3 BuildContext::plane(const Json& ref, const std::string& field)
{
    const Geo g = geometryOf(*this, ref, field);
    if (g.kind != GeoKind::Plane)
        throw FeatureError("'" + field + "' must be a plane or a planar face");
    return g.plane;
}

gp_Ax1 BuildContext::axis(const Json& ref, const std::string& field)
{
    const Geo g = geometryOf(*this, ref, field);
    if (g.kind == GeoKind::Axis)
        return g.axis;
    if (g.kind == GeoKind::Plane)   // a plane's normal through its origin
        return gp_Ax1(g.plane.Location(), g.plane.Direction());
    throw FeatureError("'" + field + "' must be an axis, a line, an edge or a round face");
}

gp_Pnt BuildContext::point(const Json& ref, const std::string& field)
{
    if (ref.is_array() && ref.size() == 3)   // [x, y, z] expressions
        return gp_Pnt(length(ref[0]), length(ref[1]), length(ref[2]));
    const Geo g = geometryOf(*this, ref, field);
    if (g.kind == GeoKind::Point)
        return g.point;
    if (g.kind == GeoKind::Axis)   // a circle / cylinder: its centre
        return g.axis.Location();
    return g.plane.Location();
}

gp_Dir BuildContext::direction(const Json& ref, const std::string& field)
{
    if (ref.is_array() && ref.size() == 3) {
        const gp_Vec v(number(ref[0]), number(ref[1]), number(ref[2]));
        if (v.Magnitude() < 1e-12)
            throw FeatureError("'" + field + "' has no length");
        return gp_Dir(v);
    }
    const Geo g = geometryOf(*this, ref, field);
    if (g.kind == GeoKind::Axis)
        return g.axis.Direction();
    if (g.kind == GeoKind::Plane)
        return g.plane.Direction();
    throw FeatureError("'" + field + "' must be a direction (an axis, edge or plane)");
}

} // namespace cc::doc
