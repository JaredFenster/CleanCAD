// Construction geometry: planes, axes and points, with every Fusion variant. Inputs are
// geometric references (BuildContext::plane / axis / point: "XY", "Z", construction features,
// sketch curves / points, face / edge / vertex references).
//
// Plane  {"type": "offset" (default) , "base": <plane>, "offset": <length>, "flip": false}
//        {"type": "angle", "axis": <axis>, "base": <plane>?, "angle": <angle>}
//             base: the plane the angle is measured from (default: the sketch's plane for a
//             sketch line, else the plane through the axis and world Z, or X when vertical)
//        {"type": "tangent", "face": <round face>, "angle": <angle>, "base": <plane>?}
//        {"type": "midplane", "a": <plane>, "b": <plane>}
//        {"type": "two_edges", "a": <axis>, "b": <axis>}
//        {"type": "three_points", "points": [<point>, <point>, <point>]}
//        {"type": "tangent_at_point", "face": <face>, "point": <point>}
//        {"type": "along_path", "path": <edge | sketch curve>, "at": 0..1}   (normal to the path)
// Axis   {"type": "cylinder", "face": <round face>}
//        {"type": "perpendicular_at_point", "face": <face>, "point": <point>}   (the face's normal)
//        {"type": "two_planes", "a": <plane>, "b": <plane>}
//        {"type": "two_points", "a": <point>, "b": <point>}
//        {"type": "edge", "edge": <axis>}
// Point  {"type": "vertex", "point": <point>}
//        {"type": "two_edges", "a": <axis>, "b": <axis>}       (their crossing, or closest point)
//        {"type": "three_planes", "planes": [<plane>, <plane>, <plane>]}
//        {"type": "center", "of": <circle edge | sphere / torus face>}
//        {"type": "edge_plane", "edge": <axis>, "plane": <plane>}
//        {"type": "along_path", "path": <edge | sketch curve>, "at": 0..1}

#include "Common.h"

#include "cc/doc/Definition.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRep_Tool.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <GeomLProp_SLProps.hxx>
#include <IntAna_QuadQuadGeo.hxx>
#include <ShapeAnalysis_Surface.hxx>
#include <TopoDS.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>

#include <cmath>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

void needs(const Json& d, std::initializer_list<const char*> keys, const std::string& what)
{
    for (const char* k : keys)
        if (!d.contains(k))
            throw FeatureError("missing '" + std::string(k) + "' (" + what + ")");
}

// A right-handed frame with normal n through p (x direction: any perpendicular, stable).
gp_Ax3 frameOf(const gp_Pnt& p, const gp_Dir& n)
{
    gp_Vec x = gp_Vec(0, 0, 1).Crossed(gp_Vec(n));
    if (x.Magnitude() < 1e-9)
        x = gp_Vec(1, 0, 0);
    return gp_Ax3(p, n, gp_Dir(x));
}

// A point of a face nearest p, and the face's outward normal there.
void onFace(const TopoDS_Face& f, const gp_Pnt& p, gp_Pnt& at, gp_Dir& n)
{
    Handle(Geom_Surface) s = BRep_Tool::Surface(f);
    ShapeAnalysis_Surface sas(s);
    const gp_Pnt2d uv = sas.ValueOfUV(p, 1e-7);
    GeomLProp_SLProps props(s, uv.X(), uv.Y(), 1, 1e-9);
    at = props.Value();
    if (!props.IsNormalDefined())
        throw FeatureError("'face': no normal there");
    n = props.Normal();
    if (f.Orientation() == TopAbs_REVERSED)
        n.Reverse();
}

TopoDS_Face faceRef(BuildContext& ctx, const Json& ref, const std::string& field)
{
    const auto hits = ctx.resolve(ref, field);
    if (hits.empty() || hits[0].kind != RefKind::Face)
        throw FeatureError("'" + field + "' must be a face");
    return TopoDS::Face(hits[0].body->topology()->faces(hits[0].topo[0] + 1));
}

// A point at a fraction of a path's length, with the tangent there.
void alongPath(BuildContext& ctx, const Json& d, gp_Pnt& p, gp_Dir& tangent)
{
    const TopoDS_Edge e = edgeOf(ctx, required(d, "path"), "path");
    const double at = d.contains("at") ? ctx.number(d["at"]) : 0.0;
    if (at < 0 || at > 1)
        throw FeatureError("'at' must be between 0 and 1");
    BRepAdaptor_Curve c(e);
    const double len = GCPnts_AbscissaPoint::Length(c);
    GCPnts_AbscissaPoint ap(c, at * len, c.FirstParameter());
    const double t = ap.IsDone() ? ap.Parameter() : c.FirstParameter() + at * (c.LastParameter() - c.FirstParameter());
    gp_Vec v;
    c.D1(t, p, v);
    if (v.Magnitude() < 1e-12)
        throw FeatureError("'path': no direction there");
    tangent = gp_Dir(v);
}

gp_Lin lineOf(const gp_Ax1& a) { return gp_Lin(a); }

// The closest points of two lines (the crossing, if they cross); false if parallel.
bool closest(const gp_Lin& a, const gp_Lin& b, gp_Pnt& pa, gp_Pnt& pb)
{
    const gp_Vec u(a.Direction()), v(b.Direction()), w(b.Location(), a.Location());
    const double A = u.Dot(u), B = u.Dot(v), C = v.Dot(v), D = u.Dot(w), E = v.Dot(w);
    const double den = A * C - B * B;
    if (std::abs(den) < 1e-12)
        return false;
    const double s = (B * E - C * D) / den, t = (A * E - B * D) / den;
    pa = a.Location().Translated(u * s);
    pb = b.Location().Translated(v * t);
    return true;
}

void buildPlane(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string type = stringOr(d, "type", "offset");
    gp_Ax3 frame;
    if (type == "offset") {
        frame = ctx.plane(required(d, "base"), "base");
        const double offset = d.contains("offset") ? ctx.length(d["offset"]) : 0.0;
        frame.Translate(gp_Vec(frame.Direction()) * offset);
    } else if (type == "angle") {
        const gp_Ax1 ax = ctx.axis(required(d, "axis"), "axis");
        gp_Dir base;
        if (d.contains("base")) {
            base = ctx.plane(d["base"], "base").Direction();
        } else if (d["axis"].is_object() && d["axis"].contains("sketch")) {
            // At 0 the plane is the sketch's own.
            const std::string name = d["axis"]["sketch"].is_string() ? d["axis"]["sketch"].get<std::string>() : std::string();
            const FeaturePtr sketch = ctx.def.sketchFeature(name);
            const auto it = ctx.state.sketches.find(sketch ? sketch->id : name);
            if (it == ctx.state.sketches.end() || !it->second)
                throw FeatureError("'axis': sketch '" + name + "' is not built before this feature");
            base = it->second->frame.Direction();
        } else {
            // At 0 the plane holds the axis and world Z (X when the axis is vertical).
            const gp_Vec up = std::abs(ax.Direction().Z()) > 0.99 ? gp_Vec(1, 0, 0) : gp_Vec(0, 0, 1);
            base = gp_Dir(gp_Vec(ax.Direction()).Crossed(up));
        }
        // The base plane's normal, made perpendicular to the axis, turned about it.
        gp_Vec n = gp_Vec(base) - gp_Vec(ax.Direction()) * gp_Vec(base).Dot(gp_Vec(ax.Direction()));
        if (n.Magnitude() < 1e-9)
            throw FeatureError("'base' is perpendicular to the axis: the angle has no start");
        gp_Dir nd(n);
        nd.Rotate(ax, ctx.angle(d.contains("angle") ? d["angle"] : Json(0)));
        frame = gp_Ax3(ax.Location(), nd, ax.Direction());
    } else if (type == "tangent") {
        const TopoDS_Face f = faceRef(ctx, required(d, "face"), "face");
        BRepAdaptor_Surface s(f, false);
        gp_Ax1 ax;
        double r = 0;
        if (s.GetType() == GeomAbs_Cylinder) {
            ax = s.Cylinder().Axis();
            r = s.Cylinder().Radius();
        } else if (s.GetType() == GeomAbs_Cone) {
            ax = s.Cone().Axis();
            r = s.Cone().RefRadius();
        } else {
            throw FeatureError("'face': a tangent plane needs a cylinder or cone");
        }
        gp_Vec u0 = d.contains("base") ? gp_Vec(ctx.plane(d["base"], "base").Direction())
                                       : gp_Vec(s.GetType() == GeomAbs_Cylinder ? s.Cylinder().XAxis().Direction()
                                                                                : s.Cone().XAxis().Direction());
        u0 -= gp_Vec(ax.Direction()) * u0.Dot(gp_Vec(ax.Direction()));
        if (u0.Magnitude() < 1e-9)
            throw FeatureError("'base' is perpendicular to the face's axis");
        gp_Dir u(u0);
        u.Rotate(ax, d.contains("angle") ? ctx.angle(d["angle"]) : 0.0);
        frame = gp_Ax3(ax.Location().Translated(gp_Vec(u) * r), u, ax.Direction());
    } else if (type == "midplane") {
        const gp_Ax3 a = ctx.plane(required(d, "a"), "a"), b = ctx.plane(required(d, "b"), "b");
        gp_Dir nb = b.Direction();
        if (std::abs(a.Direction().Dot(nb)) > 1 - 1e-9) {
            const double dist = gp_Vec(a.Location(), b.Location()).Dot(gp_Vec(a.Direction()));
            if (std::abs(dist) < 1e-9)   // (the same plane picked twice: no midplane to speak of)
                throw FeatureError("'b': the same plane as 'a': pick a second plane or face");
            frame = gp_Ax3(a.Location().Translated(gp_Vec(a.Direction()) * (dist / 2)), a.Direction(), a.XDirection());
        } else {
            // Not parallel: the plane halving their angle, through where they meet.
            IntAna_QuadQuadGeo inter(gp_Pln(a), gp_Pln(b), 1e-9, 1e-9);
            if (!inter.IsDone() || inter.NbSolutions() < 1)
                throw FeatureError("'a', 'b': the planes don't meet");
            const gp_Lin line = inter.Line(1);
            if (a.Direction().Dot(nb) > 0)
                nb.Reverse();
            gp_Vec n = gp_Vec(a.Direction()) - gp_Vec(nb);
            frame = gp_Ax3(line.Location(), gp_Dir(n), line.Direction());
        }
    } else if (type == "two_edges") {
        const gp_Ax1 a = ctx.axis(required(d, "a"), "a"), b = ctx.axis(required(d, "b"), "b");
        gp_Vec n = gp_Vec(a.Direction()).Crossed(gp_Vec(b.Direction()));
        if (n.Magnitude() < 1e-9)   // parallel: through both lines
            n = gp_Vec(a.Direction()).Crossed(gp_Vec(a.Location(), b.Location()));
        if (n.Magnitude() < 1e-9)
            throw FeatureError("'a', 'b': the edges are on one line");
        frame = gp_Ax3(a.Location(), gp_Dir(n), a.Direction());
    } else if (type == "three_points") {
        const Json& pts = required(d, "points");
        if (!pts.is_array() || pts.size() != 3)
            throw FeatureError("'points' must be three points");
        const gp_Pnt p0 = ctx.point(pts[0], "points"), p1 = ctx.point(pts[1], "points"), p2 = ctx.point(pts[2], "points");
        const gp_Vec n = gp_Vec(p0, p1).Crossed(gp_Vec(p0, p2));
        if (n.Magnitude() < 1e-12)
            throw FeatureError("'points': the three points are on a line");
        frame = gp_Ax3(p0, gp_Dir(n), gp_Dir(gp_Vec(p0, p1)));
    } else if (type == "tangent_at_point") {
        const TopoDS_Face f = faceRef(ctx, required(d, "face"), "face");
        gp_Pnt at;
        gp_Dir n;
        onFace(f, ctx.point(required(d, "point"), "point"), at, n);
        frame = frameOf(at, n);
    } else if (type == "along_path") {
        gp_Pnt p;
        gp_Dir t;
        alongPath(ctx, d, p, t);
        frame = frameOf(p, t);
    } else {
        throw FeatureError("'type' must be offset, angle, tangent, midplane, two_edges, three_points, "
                           "tangent_at_point or along_path");
    }
    if (d.value("flip", false))   // keep it right-handed (ZReverse would mirror sketches)
        frame = gp_Ax3(frame.Location(), frame.Direction().Reversed(), frame.XDirection());
    ctx.state.planes[ctx.feature.id] = Datum{ctx.feature.id, frame};
}

void buildAxis(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string type = stringOr(d, "type", "edge");
    gp_Ax1 ax;
    if (type == "cylinder") {
        ax = ctx.axis(required(d, "face"), "face");
    } else if (type == "perpendicular_at_point") {
        const TopoDS_Face f = faceRef(ctx, required(d, "face"), "face");
        gp_Pnt at;
        gp_Dir n;
        onFace(f, ctx.point(required(d, "point"), "point"), at, n);
        ax = gp_Ax1(at, n);
    } else if (type == "two_planes") {
        const gp_Ax3 a = ctx.plane(required(d, "a"), "a"), b = ctx.plane(required(d, "b"), "b");
        IntAna_QuadQuadGeo inter(gp_Pln(a), gp_Pln(b), 1e-9, 1e-9);
        if (!inter.IsDone() || inter.NbSolutions() < 1)
            throw FeatureError("'a', 'b': the planes are parallel");
        ax = inter.Line(1).Position();
    } else if (type == "two_points") {
        const gp_Pnt a = ctx.point(required(d, "a"), "a"), b = ctx.point(required(d, "b"), "b");
        if (a.Distance(b) < 1e-9)
            throw FeatureError("'a', 'b': the points are the same");
        ax = gp_Ax1(a, gp_Dir(gp_Vec(a, b)));
    } else if (type == "edge") {
        ax = ctx.axis(required(d, "edge"), "edge");
    } else {
        throw FeatureError("'type' must be cylinder, perpendicular_at_point, two_planes, two_points or edge");
    }
    if (d.value("flip", false))
        ax.Reverse();
    ctx.state.axes[ctx.feature.id] = DatumAxis{ctx.feature.id, ax};
}

void buildPoint(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string type = stringOr(d, "type", "vertex");
    gp_Pnt p;
    if (type == "vertex") {
        p = ctx.point(required(d, "point"), "point");
    } else if (type == "two_edges") {
        const gp_Ax1 a = ctx.axis(required(d, "a"), "a"), b = ctx.axis(required(d, "b"), "b");
        gp_Pnt pa, pb;
        if (!closest(lineOf(a), lineOf(b), pa, pb))
            throw FeatureError("'a', 'b': the edges are parallel");
        if (pa.Distance(pb) > 1e-6)
            ctx.warn("the edges don't cross: the point is midway between them");
        p = gp_Pnt((pa.XYZ() + pb.XYZ()) / 2);
    } else if (type == "three_planes") {
        const Json& pl = required(d, "planes");
        if (!pl.is_array() || pl.size() != 3)
            throw FeatureError("'planes' must be three planes");
        const gp_Ax3 a = ctx.plane(pl[0], "planes"), b = ctx.plane(pl[1], "planes"), c = ctx.plane(pl[2], "planes");
        IntAna_QuadQuadGeo inter(gp_Pln(a), gp_Pln(b), 1e-9, 1e-9);
        if (!inter.IsDone() || inter.NbSolutions() < 1)
            throw FeatureError("'planes': two of them are parallel");
        const gp_Lin line = inter.Line(1);
        const double den = gp_Vec(line.Direction()).Dot(gp_Vec(c.Direction()));
        if (std::abs(den) < 1e-12)
            throw FeatureError("'planes': they don't meet in a point");
        const double t = gp_Vec(line.Location(), c.Location()).Dot(gp_Vec(c.Direction())) / den;
        p = line.Location().Translated(gp_Vec(line.Direction()) * t);
    } else if (type == "center") {
        p = ctx.point(required(d, "of"), "of");
    } else if (type == "edge_plane") {
        const gp_Ax1 a = ctx.axis(required(d, "edge"), "edge");
        const gp_Ax3 pl = ctx.plane(required(d, "plane"), "plane");
        const double den = gp_Vec(a.Direction()).Dot(gp_Vec(pl.Direction()));
        if (std::abs(den) < 1e-12)
            throw FeatureError("'edge' is parallel to the plane");
        const double t = gp_Vec(a.Location(), pl.Location()).Dot(gp_Vec(pl.Direction())) / den;
        p = a.Location().Translated(gp_Vec(a.Direction()) * t);
    } else if (type == "along_path") {
        gp_Dir t;
        alongPath(ctx, d, p, t);
    } else {
        throw FeatureError("'type' must be vertex, two_edges, three_planes, center, edge_plane or along_path");
    }
    ctx.state.points[ctx.feature.id] = DatumPoint{ctx.feature.id, p};
}

// Feature ids among the string references of a datum's inputs.
std::vector<std::string> datumRefs(const Json& d)
{
    std::vector<std::string> refs;
    auto add = [&](const Json& v) {
        if (v.is_string()) {
            const std::string s = v.get<std::string>();
            if (s != "XY" && s != "XZ" && s != "YZ" && s != "X" && s != "Y" && s != "Z" && s != "O" && !s.empty())
                refs.push_back(s);
        } else if (v.is_object() && v.contains("sketch") && v["sketch"].is_string()) {
            refs.push_back(v["sketch"].get<std::string>());
        }
    };
    for (const char* k : {"base", "axis", "a", "b", "point", "edge", "plane", "of", "face", "path"})
        if (d.contains(k))
            add(d[k]);
    for (const char* k : {"points", "planes"})
        if (d.contains(k) && d[k].is_array())
            for (const Json& v : d[k])
                add(v);
    return refs;
}

FeatureType datumType(const char* type, const char* prefix, void (*build)(BuildContext&))
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.dimensions = {{"offset", UnitKind::Length}, {"angle", UnitKind::Angle}, {"at", UnitKind::Unitless}};
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError("construction data must be an object");
        const std::string type = stringOr(d, "type", "");
        if (type == "offset" || (type.empty() && d.contains("base") && !d.contains("axis")))
            needs(d, {"base"}, "an offset plane");
        else if (type == "angle")
            needs(d, {"axis"}, "a plane at an angle");
        else if (type == "tangent")
            needs(d, {"face"}, "a tangent plane");
        else if (type == "midplane" || type == "two_edges" || type == "two_planes" || type == "two_points")
            needs(d, {"a", "b"}, type);
        else if (type == "three_points")
            needs(d, {"points"}, type);
        else if (type == "tangent_at_point" || type == "perpendicular_at_point")
            needs(d, {"face", "point"}, type);
        else if (type == "along_path")
            needs(d, {"path"}, type);
        else if (type == "cylinder")
            needs(d, {"face"}, type);
        else if (type == "three_planes")
            needs(d, {"planes"}, type);
        else if (type == "center")
            needs(d, {"of"}, type);
        else if (type == "edge_plane")
            needs(d, {"edge", "plane"}, type);
    };
    t.references = datumRefs;
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        if (d.contains("offset"))
            visit(d["offset"], UnitKind::Length);
        if (d.contains("angle"))
            visit(d["angle"], UnitKind::Angle);
        if (d.contains("at"))
            visit(d["at"], UnitKind::Unitless);
        for (const char* k : {"point", "a", "b"})
            if (d.contains(k) && d[k].is_array())
                for (Json& v : d[k])
                    visit(v, UnitKind::Length);
        if (d.contains("points"))
            for (Json& p : d["points"])
                if (p.is_array())
                    for (Json& v : p)
                        visit(v, UnitKind::Length);
    };
    t.build = build;
    return t;
}

} // namespace

TopoDS_Edge edgeOf(BuildContext& ctx, const Json& ref, const std::string& field)
{
    if (ref.is_object() && ref.contains("sketch")) {
        const std::string name = ref["sketch"].is_string() ? ref["sketch"].get<std::string>() : "";
        FeaturePtr f = ctx.def.sketchFeature(name);
        auto it = f ? ctx.state.sketches.find(f->id) : ctx.state.sketches.end();
        if (it == ctx.state.sketches.end())
            throw FeatureError("'" + field + "': sketch '" + name + "' is not built before this feature");
        const SketchGeometry& g = *it->second;
        const std::string cid = ref.value("curve", std::string());
        for (size_t i = 0; i < g.edgeCurves.size(); ++i)
            if (g.edgeCurves[i] == cid)
                return g.edges[i];
        for (size_t i = 0; i < g.constructionCurves.size(); ++i)
            if (g.constructionCurves[i] == cid)
                return g.construction[i];
        throw FeatureError("'" + field + "': no curve '" + cid + "' in " + name);
    }
    const auto hits = ctx.resolve(ref, field);
    if (hits.empty() || hits[0].kind != RefKind::Edge)
        throw FeatureError("'" + field + "' must be an edge or a sketch curve");
    return TopoDS::Edge(hits[0].body->topology()->edges(hits[0].topo[0] + 1));
}

std::vector<TopoDS_Edge> edgesOf(BuildContext& ctx, const Json& ref, const std::string& field)
{
    if (ref.is_object() && ref.contains("sketch") && ref["sketch"].is_string()) {
        FeaturePtr f = ctx.def.sketchFeature(ref["sketch"].get<std::string>());
        auto it = f ? ctx.state.sketches.find(f->id) : ctx.state.sketches.end();
        if (it != ctx.state.sketches.end() && it->second) {
            const std::string cid = ref.value("curve", std::string());
            std::vector<TopoDS_Edge> out;
            for (size_t i = 0; i < it->second->edgeCurves.size() && i < it->second->edges.size(); ++i)
                if (it->second->edgeCurves[i] == cid)
                    out.push_back(it->second->edges[i]);
            if (out.size() > 1)
                return out;   // (a Helix's pieces)
        }
    }
    return {edgeOf(ctx, ref, field)};
}

bool helixFrame(const BuildContext& ctx, const Json& ref, gp_Ax3& frame)
{
    if (!ref.is_object() || !ref.contains("sketch") || !ref["sketch"].is_string() || ref.value("curve", std::string()) != "helix")
        return false;
    FeaturePtr f = ctx.def.feature(ref["sketch"].get<std::string>());
    if (!f || f->type != "helix")
        return false;
    auto it = ctx.state.sketches.find(f->id);
    if (it == ctx.state.sketches.end() || !it->second)
        return false;
    frame = it->second->frame;
    return true;
}

FeatureType makePlaneType() { return datumType("plane", "Plane", buildPlane); }
FeatureType makeAxisType() { return datumType("axis", "Axis", buildAxis); }
FeatureType makePointType() { return datumType("point", "Point", buildPoint); }

} // namespace cc::doc::features
