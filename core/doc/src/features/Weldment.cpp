// Weldments and mould tools (SolidWorks'), as features.
//
// structural_member {"curves": [<sketch line>, ...], "profile": "square_tube" | "rect_tube" | "pipe" | "round_bar" | "flat_bar" | "angle" | "channel" | "i_beam",
//                    "width": <length>, "height"?: <length> (default width), "thickness"?: <length> (hollow and open sections), "flange"?: <length> (an I beam's or channel's flange,
//                    default thickness), "corner": "miter" | "butt" | "none", "rotation"?: <angle>}
//           One body a line, trimmed where they meet. A line need not join the next: a frame can branch; where more than two meet they butt, the first listed running through.
//           "trim"?: [<body id | feature name>, ...]: each member that runs into those bodies is cut by them, the piece towards its far end kept
//           (legs drawn up to a rail's centreline stop under it; against a round tube, coped)
// weld_gusset {"a": <flat face>, "b": <flat face>, "leg1": <length>, "leg2"?: <length>, "thickness": <length>}: a triangular plate in the corner where two faces meet, midway along it
// weld_end_cap {"face": <a tube's flat end>, "thickness": <length>}: a plate closing it, out from the end
// mold_tool {"body": <body>, "pull": <direction> (default Z), "margin": <length>, "shrink"?: 1.0, "parting"?: <length> (along the pull, from the origin; default the body's middle)}:
//           a block round the body, with the body (grown by shrink) taken out of it, split across the pull into two bodies. The body itself stays.

#include "Common.h"
#include "cc/kernel/Bounds.h"

#include "cc/doc/Definition.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_OBB.hxx>
#include <GProp_GProps.hxx>
#include <BRepGProp.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <gp_Ax2.hxx>
#include <gp_Circ.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

namespace cc::doc {

namespace features {

namespace {

constexpr double kPi = 3.14159265358979323846;

TopoDS_Wire polygonWire(const std::vector<std::array<double, 2>>& pts)
{
    BRepBuilderAPI_MakePolygon poly;
    for (const auto& p : pts)
        poly.Add(gp_Pnt(p[0], p[1], 0));
    poly.Close();
    return poly.Wire();
}

TopoDS_Wire circleWire(double r)
{
    return BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1), gp_Dir(1, 0, 0)), r)).Edge()).Wire();
}

struct Section {
    TopoDS_Wire outer;     // the outline
    TopoDS_Wire inner;     // a tube's hole; null if none
    std::string name;
    double reach = 0;      // from the path to the far corner
    std::vector<std::array<double, 2>> corners;   // the outline's, if it's straight-sided
    double radius = 0;                            // the outline's, if round

    // How far the section goes from the path, in a direction in its own plane.
    double support(double a, double b) const
    {
        const double length = std::hypot(a, b);
        if (length < 1e-12)
            return 0;
        if (radius > 0)
            return radius;
        double best = 0;
        for (const auto& p : corners)
            best = std::max(best, (p[0] * a + p[1] * b) / length);
        return best;
    }
};

std::string dimensionText(double value)
{
    char text[32];
    std::snprintf(text, sizeof text, "%g", value);
    return text;
}

Section sectionOf(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string kind = d.value("profile", std::string("square_tube"));
    const double w = ctx.length(required(d, "width"));
    if (w <= 0)
        throw FeatureError("'width' must be above zero");
    const double h = d.contains("height") ? ctx.length(d["height"]) : w;
    if (h <= 0)
        throw FeatureError("'height' must be above zero");
    const auto wall = [&] {
        const double t = ctx.length(required(d, "thickness"));
        if (t <= 0)
            throw FeatureError("'thickness' must be above zero");
        return t;
    };
    Section s;
    const double x = w / 2, y = h / 2;
    s.reach = std::hypot(x, y);
    if (kind == "square_tube" || kind == "rect_tube") {
        const double t = wall();
        if (2 * t >= std::min(w, h))
            throw FeatureError("'thickness': a tube's walls would meet");
        s.corners = {{-x, -y}, {x, -y}, {x, y}, {-x, y}};
        s.outer = polygonWire(s.corners);
        s.inner = polygonWire({{-x + t, -y + t}, {x - t, -y + t}, {x - t, y - t}, {-x + t, y - t}});
        s.name = "Tube " + dimensionText(w) + "x" + dimensionText(h) + "x" + dimensionText(t);
    } else if (kind == "pipe") {
        const double t = wall();
        if (2 * t >= w)
            throw FeatureError("'thickness': a pipe's walls would meet");
        s.outer = circleWire(x);
        s.inner = circleWire(x - t);
        s.reach = x;
        s.radius = x;
        s.name = "Pipe " + dimensionText(w) + "x" + dimensionText(t);
    } else if (kind == "round_bar") {
        s.outer = circleWire(x);
        s.reach = x;
        s.radius = x;
        s.name = "Round bar " + dimensionText(w);
    } else if (kind == "flat_bar") {
        s.corners = {{-x, -y}, {x, -y}, {x, y}, {-x, y}};
        s.outer = polygonWire(s.corners);
        s.name = "Flat bar " + dimensionText(w) + "x" + dimensionText(h);
    } else if (kind == "angle") {
        const double t = wall();
        if (t >= std::min(w, h))
            throw FeatureError("'thickness': an angle's legs would fill it");
        s.corners = {{-x, -y}, {x, -y}, {x, -y + t}, {-x + t, -y + t}, {-x + t, y}, {-x, y}};
        s.outer = polygonWire(s.corners);
        s.name = "Angle " + dimensionText(w) + "x" + dimensionText(h) + "x" + dimensionText(t);
    } else if (kind == "channel") {
        const double t = wall(), f = d.contains("flange") ? ctx.length(d["flange"]) : t;
        if (t >= w || 2 * f >= h)
            throw FeatureError("'thickness': a channel's walls would fill it");
        s.corners = {{-x, -y}, {x, -y}, {x, -y + f}, {-x + t, -y + f}, {-x + t, y - f}, {x, y - f}, {x, y}, {-x, y}};
        s.outer = polygonWire(s.corners);
        s.name = "Channel " + dimensionText(w) + "x" + dimensionText(h) + "x" + dimensionText(t);
    } else if (kind == "i_beam") {
        const double t = wall(), f = d.contains("flange") ? ctx.length(d["flange"]) : t;
        if (t >= w || 2 * f >= h)
            throw FeatureError("'thickness': an I beam's web would fill it");
        const double a = t / 2;
        s.corners = {{-x, -y}, {x, -y}, {x, -y + f}, {a, -y + f}, {a, y - f}, {x, y - f}, {x, y}, {-x, y}, {-x, y - f}, {-a, y - f}, {-a, -y + f}, {-x, -y + f}};
        s.outer = polygonWire(s.corners);
        s.name = "I beam " + dimensionText(w) + "x" + dimensionText(h) + "x" + dimensionText(t);
    } else {
        throw FeatureError("'profile': square_tube, rect_tube, pipe, round_bar, flat_bar, angle, channel or i_beam");
    }
    return s;
}

// Everything on the `normal` side of a plane through `at`, within reach.
TopoDS_Shape halfSpace(const gp_Pnt& at, const gp_Dir& normal, double reach)
{
    const gp_Ax2 ax(at, normal);
    const gp_Pnt corner = at.Translated(gp_Vec(ax.XDirection()) * -reach + gp_Vec(ax.YDirection()) * -reach);
    return BRepPrimAPI_MakeBox(gp_Ax2(corner, normal, ax.XDirection()), 2 * reach, 2 * reach, reach).Shape();
}

TopoDS_Shape cutWith(const TopoDS_Shape& shape, const TopoDS_Shape& tool)
{
    BRepAlgoAPI_Cut cut(shape, tool);
    cut.Build();
    if (!cut.IsDone())
        throw FeatureError("a corner wouldn't trim");
    return cut.Shape();
}

struct Member {
    gp_Pnt a, b;
    gp_Dir dir{0, 0, 1};
    gp_Dir up{0, 1, 0};
    bool extendA = false, extendB = false;
    TopoDS_Shape shape, envelope;
};

void buildStructuralMember(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const Json& curves = required(d, "curves");
    if (!curves.is_array() || curves.empty())
        throw FeatureError("'curves': at least one sketch line");
    const Section section = sectionOf(ctx);
    const std::string corner = d.value("corner", std::string("miter"));
    if (corner != "miter" && corner != "butt" && corner != "none")
        throw FeatureError("'corner': miter, butt or none");
    const double rotation = d.contains("rotation") ? ctx.angle(d["rotation"]) : 0.0;
    std::vector<Member> members;
    for (const Json& c : curves) {
        const TopoDS_Wire one = chainWire(ctx, Json::array({c}), "curves");
        TopExp_Explorer ex(one, TopAbs_EDGE);
        BRepAdaptor_Curve curve(TopoDS::Edge(ex.Current()));
        if (curve.GetType() != GeomAbs_Line)
            throw FeatureError("'curves': a structural member follows straight lines");
        Member m;
        m.a = curve.Value(curve.FirstParameter());
        m.b = curve.Value(curve.LastParameter());
        if (m.a.Distance(m.b) < 1e-6)
            throw FeatureError("'curves': a line with no length");
        m.dir = gp_Dir(gp_Vec(m.a, m.b));
        // Square to the sketch: the section's up is the sketch's normal, for a line in it.
        gp_Dir normal(0, 0, 1);
        if (c.is_object() && c.contains("sketch")) {
            const FeaturePtr f = ctx.def.sketchFeature(c["sketch"].get<std::string>());
            const auto it = f ? ctx.state.sketches.find(f->id) : ctx.state.sketches.end();
            if (it != ctx.state.sketches.end() && it->second)
                normal = it->second->frame.Direction();
        }
        m.up = normal.IsParallel(m.dir, 1e-6) ? gp_Dir(0, 1, 0) : normal;
        if (m.up.IsParallel(m.dir, 1e-6))
            m.up = gp_Dir(1, 0, 0);
        members.push_back(m);
    }
    // Who meets at each end.
    struct End {
        int member;
        bool isB;
    };
    std::vector<std::pair<gp_Pnt, std::vector<End>>> joints;
    const auto jointAt = [&](const gp_Pnt& p) -> std::vector<End>& {
        for (auto& j : joints)
            if (j.first.Distance(p) < 1e-6)
                return j.second;
        joints.push_back({p, {}});
        return joints.back().second;
    };
    for (size_t i = 0; i < members.size(); ++i) {
        jointAt(members[i].a).push_back({int(i), false});
        jointAt(members[i].b).push_back({int(i), true});
    }
    const double extra = corner == "none" ? 0 : section.reach * 4 + 1;
    for (const auto& [at, ends] : joints)
        if (ends.size() > 1 && corner != "none")
            for (const End& e : ends)
                (e.isB ? members[size_t(e.member)].extendB : members[size_t(e.member)].extendA) = true;
    // Each member as a prism, a little long where it'll be trimmed.
    for (Member& m : members) {
        const gp_Pnt from = m.a.Translated(gp_Vec(m.dir) * -(m.extendA ? extra : 0.0));
        const gp_Pnt to = m.b.Translated(gp_Vec(m.dir) * (m.extendB ? extra : 0.0));
        gp_Dir x = gp_Dir(gp_Vec(m.up).Crossed(gp_Vec(m.dir)));
        gp_Trsf place;
        place.SetTransformation(gp_Ax3(from, m.dir, x), gp_Ax3());
        if (rotation != 0) {
            gp_Trsf turn;
            turn.SetRotation(gp_Ax1(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1)), rotation);
            place = place * turn;
        }
        BRepBuilderAPI_MakeFace faceMaker(section.outer);
        TopoDS_Face outerFace = faceMaker.Face();
        TopoDS_Face face = outerFace;
        if (!section.inner.IsNull()) {
            BRepBuilderAPI_MakeFace withHole(section.outer);
            TopoDS_Wire hole = section.inner;
            hole.Reverse();
            withHole.Add(hole);
            face = withHole.Face();
        }
        const gp_Vec along = gp_Vec(from, to);
        const gp_Vec localAlong(0, 0, along.Magnitude());
        m.shape = BRepBuilderAPI_Transform(BRepPrimAPI_MakePrism(face, localAlong).Shape(), place, true).Shape();
        m.envelope = BRepBuilderAPI_Transform(BRepPrimAPI_MakePrism(outerFace, localAlong).Shape(), place, true).Shape();
    }
    // Trim where they meet.
    const double reach = 8 * section.reach + 10;
    for (const auto& [at, ends] : joints) {
        if (ends.size() < 2 || corner == "none")
            continue;
        const auto away = [&](const End& e) { return e.isB ? gp_Vec(members[size_t(e.member)].dir) * -1.0 : gp_Vec(members[size_t(e.member)].dir); };
        if (corner == "miter" && ends.size() == 2) {
            const gp_Vec da = away(ends[0]), db = away(ends[1]);
            const gp_Vec n = da - db;
            if (n.Magnitude() < 1e-6)
                continue;
            if ((da + db).Magnitude() < 1e-6) {
                // Straight on: they just meet.
                Member& m0 = members[size_t(ends[0].member)];
                Member& m1 = members[size_t(ends[1].member)];
                m0.shape = cutWith(m0.shape, halfSpace(at, gp_Dir(da * -1.0), reach));
                m1.shape = cutWith(m1.shape, halfSpace(at, gp_Dir(db * -1.0), reach));
                continue;
            }
            const gp_Dir normal(n);
            Member& m0 = members[size_t(ends[0].member)];
            Member& m1 = members[size_t(ends[1].member)];
            m0.shape = cutWith(m0.shape, halfSpace(at, normal.Reversed(), reach));
            m1.shape = cutWith(m1.shape, halfSpace(at, normal, reach));
            m0.envelope = cutWith(m0.envelope, halfSpace(at, normal.Reversed(), reach));
            m1.envelope = cutWith(m1.envelope, halfSpace(at, normal, reach));
            continue;
        }
        // Butt: the first runs through to its far side; the rest stop against it.
        Member& first = members[size_t(ends[0].member)];
        const gp_Vec firstAway = away(ends[0]);
        // Out to the others' far faces, no more: how far their sections reach back along it.
        double furthest = 0;
        for (size_t k = 1; k < ends.size(); ++k) {
            const Member& m = members[size_t(ends[k].member)];
            const gp_Vec along = gp_Vec(m.dir);
            const gp_Vec back = firstAway * -1.0;
            const gp_Vec inPlane = back - along * back.Dot(along);
            const double sine = inPlane.Magnitude();
            if (sine < 1e-6)
                continue;
            const gp_Vec x0 = gp_Vec(m.up).Crossed(along), y0(m.up);
            const gp_Vec X = x0 * std::cos(rotation) + y0 * std::sin(rotation), Y = y0 * std::cos(rotation) - x0 * std::sin(rotation);
            furthest = std::max(furthest, section.support(inPlane.Dot(X), inPlane.Dot(Y)) / sine);
        }
        if (furthest > 0) {
            const gp_Pnt end = at.Translated(firstAway * -furthest);
            first.shape = cutWith(first.shape, halfSpace(end, gp_Dir(firstAway * -1.0), reach));
            first.envelope = cutWith(first.envelope, halfSpace(end, gp_Dir(firstAway * -1.0), reach));
        }
        for (size_t k = 1; k < ends.size(); ++k) {
            Member& other = members[size_t(ends[k].member)];
            const gp_Vec towards = away(ends[k]);
            // What runs past the far face of the first is cut square, then the first is cut out of it.
            other.shape = cutWith(other.shape, first.envelope);
            other.envelope = cutWith(other.envelope, first.envelope);
            // The stub left beyond it.
            TopoDS_Shape keep;
            double bestVolume = -1;
            for (TopExp_Explorer solids(other.shape, TopAbs_SOLID); solids.More(); solids.Next()) {
                GProp_GProps props;
                BRepGProp::VolumeProperties(solids.Current(), props);
                const gp_Vec offset(at, props.CentreOfMass());
                const double score = offset.Dot(towards) > 0 ? props.Mass() : 0;
                if (score > bestVolume) {
                    bestVolume = score;
                    keep = solids.Current();
                }
            }
            if (!keep.IsNull())
                other.shape = keep;
        }
    }
    // Trimmed against other members (SolidWorks' Trim / Extend, body trim): each member that runs into one of those
    // bodies is cut by it, and of what's left the piece towards its far end is kept (a leg stops under the rail it was
    // drawn up into; on a round tube, coped). Bodies: ids, or features (their bodies).
    if (d.contains("trim") && d["trim"].is_array()) {
        std::vector<const Body*> tools;
        for (const Json& t : d["trim"]) {
            if (!t.is_string())
                throw FeatureError("'trim': body ids or feature names");
            const std::string key = t.get<std::string>();
            if (const Body* b = ctx.state.body(key)) {
                tools.push_back(b);
                continue;
            }
            const FeaturePtr f = ctx.def.feature(key);
            bool any = false;
            for (const auto& b : ctx.state.bodies)
                if (f && b && b->createdBy == f->id) {
                    tools.push_back(b.get());
                    any = true;
                }
            if (!any)
                throw FeatureError("'trim': no body or built feature '" + key + "'");
        }
        for (Member& m : members)
            for (const Body* tool : tools) {
                // Which end runs into it: the nearer to it. Keep the piece nearest the other end.
                BRepExtrema_DistShapeShape da(BRepBuilderAPI_MakeVertex(m.a).Vertex(), tool->shape), db(BRepBuilderAPI_MakeVertex(m.b).Vertex(), tool->shape);
                if (!da.IsDone() || !db.IsDone())
                    continue;
                const gp_Pnt far = da.Value() < db.Value() ? m.b : m.a;
                BRepAlgoAPI_Cut cut(m.shape, tool->shape);
                cut.Build();
                if (!cut.IsDone() || cut.HasErrors())
                    throw FeatureError("'trim': a member wouldn't trim against " + tool->name);
                TopoDS_Shape keep;
                double best = 1e300;
                int pieces = 0;
                for (TopExp_Explorer solids(cut.Shape(), TopAbs_SOLID); solids.More(); solids.Next()) {
                    ++pieces;
                    BRepExtrema_DistShapeShape to(BRepBuilderAPI_MakeVertex(far).Vertex(), solids.Current());
                    const double dist = to.IsDone() ? to.Value() : 1e300;
                    if (dist < best) {
                        best = dist;
                        keep = solids.Current();
                    }
                }
                if (pieces > 0 && !keep.IsNull())
                    m.shape = keep;
            }
    }
    for (Member& m : members) {
        // Its length along itself, as a cut list wants: the longest it reaches.
        double lo = 1e300, hi = -1e300;
        for (TopExp_Explorer ex(m.shape, TopAbs_VERTEX); ex.More(); ex.Next()) {
            const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(ex.Current()));
            const double along = gp_Vec(m.a, p).Dot(gp_Vec(m.dir));
            lo = std::min(lo, along);
            hi = std::max(hi, along);
        }
        const std::string id = ctx.addBody(m.shape);
        ctx.state.weldMembers[id] = {section.name, hi - lo};
    }
}

gp_Pln flatFace(const BuildContext::Hit& hit, const std::string& field, gp_Pnt& centre)
{
    if (!hit.body || hit.topo.empty() || hit.kind != RefKind::Face)
        throw FeatureError("'" + field + "': a flat face");
    const TopoDS_Face face = TopoDS::Face(hit.body->topology()->faces(hit.topo.front() + 1));
    BRepAdaptor_Surface surface(face);
    if (surface.GetType() != GeomAbs_Plane)
        throw FeatureError("'" + field + "': a flat face");
    gp_Pln plane = surface.Plane();
    if (face.Orientation() == TopAbs_REVERSED) {
        plane = gp_Pln(plane.Location(), plane.Axis().Direction().Reversed());
    }
    GProp_GProps props;
    BRepGProp::SurfaceProperties(face, props);
    centre = props.CentreOfMass();
    return plane;
}

void buildGusset(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const auto hitsA = ctx.resolve(required(d, "a"), "a");
    const auto hitsB = ctx.resolve(required(d, "b"), "b");
    if (hitsA.empty() || hitsB.empty())
        throw FeatureError("'a', 'b': two flat faces");
    gp_Pnt ca, cb;
    const gp_Pln pa = flatFace(hitsA[0], "a", ca), pb = flatFace(hitsB[0], "b", cb);
    const gp_Vec na(pa.Axis().Direction()), nb(pb.Axis().Direction());
    const gp_Vec line = na.Crossed(nb);
    if (line.Magnitude() < 1e-4)
        throw FeatureError("'a', 'b': two faces at an angle: these are parallel");
    const gp_Dir along(line);
    const double leg1 = ctx.length(required(d, "leg1"));
    const double leg2 = d.contains("leg2") ? ctx.length(d["leg2"]) : leg1;
    const double thickness = ctx.length(required(d, "thickness"));
    if (leg1 <= 0 || leg2 <= 0 || thickness <= 0)
        throw FeatureError("'leg1', 'leg2', 'thickness' must be above zero");
    // The line they'd meet on, at the point nearest both faces' middles.
    gp_Vec da = gp_Vec(along).Crossed(na);
    if (da.Dot(nb) < 0)
        da = -da;
    da.Normalize();
    gp_Vec db = gp_Vec(along).Crossed(nb);
    if (db.Dot(na) < 0)
        db = -db;
    db.Normalize();
    const gp_Vec toB(ca, pb.Location());
    const double alongA = toB.Dot(nb) / da.Dot(nb);
    const gp_Pnt onA = ca.Translated(da * alongA);
    const gp_Vec middle = (gp_Vec(cb.XYZ()) + gp_Vec(ca.XYZ())) * 0.5;
    const double t = (middle - gp_Vec(onA.XYZ())).Dot(gp_Vec(along));
    const gp_Pnt at = onA.Translated(gp_Vec(along) * t);
    const gp_Pnt p0 = at.Translated(gp_Vec(along) * (-thickness / 2));
    BRepBuilderAPI_MakePolygon tri;
    tri.Add(p0);
    tri.Add(p0.Translated(da * leg1));
    tri.Add(p0.Translated(db * leg2));
    tri.Close();
    BRepBuilderAPI_MakeFace face(tri.Wire());
    if (!face.IsDone())
        throw FeatureError("the gusset wouldn't make a face");
    ctx.addBody(BRepPrimAPI_MakePrism(face.Face(), gp_Vec(along) * thickness).Shape());
}

void buildEndCap(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const auto hits = ctx.resolve(required(d, "face"), "face");
    if (hits.empty() || !hits[0].body)
        throw FeatureError("'face': a member's flat end");
    gp_Pnt centre;
    const gp_Pln plane = flatFace(hits[0], "face", centre);
    const double thickness = ctx.length(required(d, "thickness"));
    if (thickness <= 0)
        throw FeatureError("'thickness' must be above zero");
    const TopoDS_Face face = TopoDS::Face(hits[0].body->topology()->faces(hits[0].topo.front() + 1));
    BRepBuilderAPI_MakeFace cap(cc::kernel::outerWire(face));
    if (!cap.IsDone())
        throw FeatureError("the end cap wouldn't make a face");
    ctx.addBody(BRepPrimAPI_MakePrism(cap.Face(), gp_Vec(plane.Axis().Direction()) * thickness).Shape());
}

void buildMoldTool(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const Body* body = ctx.state.body(required(d, "body").get<std::string>());
    if (!body)
        throw FeatureError("'body': no body " + d["body"].dump());
    ctx.refuseMesh(*body, "body");
    const gp_Dir pull = d.contains("pull") ? ctx.direction(d["pull"], "pull") : gp_Dir(0, 0, 1);
    const double margin = ctx.length(required(d, "margin"));
    if (margin <= 0)
        throw FeatureError("'margin' must be above zero");
    const double shrink = d.contains("shrink") ? ctx.number(d["shrink"]) : 1.0;
    if (shrink <= 0)
        throw FeatureError("'shrink' must be above zero (1.006 is 0.6% larger)");
    // A frame with the pull as its Z.
    const gp_Ax2 ax(gp_Pnt(0, 0, 0), pull);
    const gp_Vec X(ax.XDirection()), Y(ax.YDirection()), Z(pull);
    TopoDS_Shape part = body->shape;
    GProp_GProps props;
    BRepGProp::VolumeProperties(part, props);
    if (std::abs(shrink - 1) > 1e-12) {
        gp_Trsf grow;
        grow.SetScale(props.CentreOfMass(), shrink);
        part = BRepBuilderAPI_Transform(part, grow, true).Shape();
    }
    double lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
    // Off a fine enough mesh: a body's box from poles is loose, and the block should be even around it.
    const cc::kernel::TriMesh mesh = cc::kernel::meshOf(part);
    for (const auto& p : mesh.points) {
        const gp_Vec q(p[0], p[1], p[2]);
        const double u[3] = {q.Dot(X), q.Dot(Y), q.Dot(Z)};
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], u[k]);
            hi[k] = std::max(hi[k], u[k]);
        }
    }
    const double parting = d.contains("parting") ? ctx.length(d["parting"]) : (lo[2] + hi[2]) / 2;
    if (parting <= lo[2] || parting >= hi[2])
        throw FeatureError("'parting': the parting plane has to go through the body");
    const auto block = [&](double z0, double z1) {
        const gp_Pnt corner((X * (lo[0] - margin) + Y * (lo[1] - margin) + Z * z0).XYZ());
        return BRepPrimAPI_MakeBox(gp_Ax2(corner, pull, ax.XDirection()), hi[0] - lo[0] + 2 * margin, hi[1] - lo[1] + 2 * margin, z1 - z0).Shape();
    };
    const TopoDS_Shape cavity = cutWith(block(parting, hi[2] + margin), part);
    const TopoDS_Shape core = cutWith(block(lo[2] - margin, parting), part);
    const std::string a = ctx.addBody(cavity);
    const std::string b = ctx.addBody(core);
    (void)a;
    (void)b;
}

FeatureType weldType(const char* type, const char* prefix, void (*build)(BuildContext&), std::vector<DimensionField> dims)
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.dimensions = dims;
    t.build = [build](BuildContext& ctx) {
        try {
            build(ctx);
        } catch (const Standard_Failure& e) {
            throw FeatureError(std::string("it failed in the kernel: ") + (e.GetMessageString() ? e.GetMessageString() : "unknown"));
        }
    };
    t.validate = [type = std::string(type)](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError(type + " data must be an object");
    };
    t.expressions = [dims](Json& d, const std::function<void(Json&, UnitKind)>& fn) {
        for (const DimensionField& f : dims)
            if (d.contains(f.key))
                fn(d[f.key], f.unit);
    };
    return t;
}

} // namespace

std::vector<FeatureType> makeWeldmentFeatureTypes()
{
    std::vector<FeatureType> out;
    out.push_back(weldType("structural_member", "Member", buildStructuralMember,
                           {{"width", UnitKind::Length}, {"height", UnitKind::Length}, {"thickness", UnitKind::Length}, {"flange", UnitKind::Length}, {"rotation", UnitKind::Angle}}));
    out.push_back(weldType("weld_gusset", "Gusset", buildGusset, {{"leg1", UnitKind::Length}, {"leg2", UnitKind::Length}, {"thickness", UnitKind::Length}}));
    out.push_back(weldType("weld_end_cap", "End Cap", buildEndCap, {{"thickness", UnitKind::Length}}));
    out.push_back(weldType("mold_tool", "Mold Tool", buildMoldTool, {{"margin", UnitKind::Length}, {"parting", UnitKind::Length}, {"shrink", UnitKind::Unitless}}));
    return out;
}

} // namespace features

Json moldAnalysis(const Body& body, const std::array<double, 3>& pull)
{
    // One tessellation for the rays and the faces they start from: a face meshed on its own (finer) put its points
    // behind the whole body's coarser chords on a concave face (a hole's wall, an inside round), so rays started in
    // the material and every such face read as an undercut.
    const auto topo = body.topology();
    std::vector<TopoDS_Shape> faceList;
    for (int f = 1; f <= topo->faces.Extent(); ++f)
        faceList.push_back(topo->faces(f));
    std::vector<int> faceOf;
    const cc::kernel::TriMesh all = cc::kernel::meshOfFaces(body.shape, faceList, faceOf);
    const gp_Vec dir = gp_Vec(pull[0], pull[1], pull[2]).Normalized();
    const auto blocked = [&](const gp_Pnt& from, const gp_Vec& way) {
        // Moller-Trumbore against everything; from a little off the surface. (Few triangles: a mould check, not a render.)
        const gp_Pnt& o = from;
        for (const auto& t : all.tris) {
            const gp_Pnt a(all.points[size_t(t[0])][0], all.points[size_t(t[0])][1], all.points[size_t(t[0])][2]);
            const gp_Pnt b(all.points[size_t(t[1])][0], all.points[size_t(t[1])][1], all.points[size_t(t[1])][2]);
            const gp_Pnt c(all.points[size_t(t[2])][0], all.points[size_t(t[2])][1], all.points[size_t(t[2])][2]);
            const gp_Vec e1(a, b), e2(a, c);
            const gp_Vec p = way.Crossed(e2);
            const double det = e1.Dot(p);
            if (std::abs(det) < 1e-12)
                continue;
            const gp_Vec s(a, o);
            const double u = s.Dot(p) / det;
            if (u < -1e-9 || u > 1 + 1e-9)
                continue;
            const gp_Vec q = s.Crossed(e1);
            const double v = way.Dot(q) / det;
            if (v < -1e-9 || u + v > 1 + 1e-9)
                continue;
            if (e2.Dot(q) / det > 1e-6)
                return true;
        }
        return false;
    };
    Json cavity = Json::array(), core = Json::array(), undercut = Json::array(), side = Json::array();
    std::vector<std::vector<size_t>> trisOf(faceList.size());
    for (size_t t = 0; t < all.tris.size() && t < faceOf.size(); ++t)
        if (faceOf[t] >= 0 && size_t(faceOf[t]) < trisOf.size())
            trisOf[size_t(faceOf[t])].push_back(t);
    for (int f = 1; f <= topo->faces.Extent(); ++f) {
        bool toCavity = true, toCore = true;
        int count = 0;
        for (size_t ti : trisOf[size_t(f - 1)]) {
            const auto& t = all.tris[ti];
            const auto& a = all.points[size_t(t[0])];
            const auto& b = all.points[size_t(t[1])];
            const auto& c = all.points[size_t(t[2])];
            const gp_Pnt mid((a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3, (a[2] + b[2] + c[2]) / 3);
            const gp_Vec n = gp_Vec(gp_Pnt(a[0], a[1], a[2]), gp_Pnt(b[0], b[1], b[2])).Crossed(gp_Vec(gp_Pnt(a[0], a[1], a[2]), gp_Pnt(c[0], c[1], c[2])));
            if (n.Magnitude() < 1e-12)
                continue;
            ++count;
            // From just off the surface, on its outside: so a wall the pull runs along is judged by what's over and under it.
            const gp_Pnt off = mid.Translated(n.Normalized() * 1e-3);
            if (toCavity && blocked(off, dir))
                toCavity = false;
            if (toCore && blocked(off, dir.Reversed()))
                toCore = false;
        }
        if (count == 0)
            continue;
        if (!toCavity && !toCore)
            undercut.push_back(f - 1);
        else if (toCavity && !toCore)
            cavity.push_back(f - 1);
        else if (toCore && !toCavity)
            core.push_back(f - 1);
        else
            side.push_back(f - 1);
    }
    return {{"cavity", cavity}, {"core", core}, {"either", side}, {"undercut", undercut}};
}

} // namespace cc::doc
