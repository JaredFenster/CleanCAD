// Extrude, with Fusion's and SolidWorks' options:
//   {"profiles": {"sketch": <sketch feature>, "select": "auto" | "all"}
//              | {"sketch": <sketch feature>, "at": [[u, v], ...]},   // regions containing these points
//              | {"sketch": ..., "regions": [{"curves": [...], "at": [u, v]}, ...]}   // fixed (below)
//              | {"faces": [<planar face ref>, ...]}                   // faces of bodies (their outlines)
//              (sketch regions and faces together: the faces go along the sketch's normal),
//    "profiles2": [{"sketch", "select" | "at"} | {"faces": [...]}, ...],   // secondary profiles
//                                           // on other planes: the same extrude (its direction,
//                                           // distances, ends), each from its own plane,
//    "op": "new" | "join" | "cut" | "intersect" | "component",   // component: a new component
//                                                                  // (a body until Phase 6)
//    "start": "profile" | "offset" | "surface" | "vertex",   // SolidWorks' From (default: the
//                                           // profile's plane; "offset" when start_offset is given)
//    "start_offset": <length>,              // start: offset
//    "start_ref": <plane | face | vertex | point>,   // start: surface / vertex (the extrude
//                                           // begins on it; a distance is measured from it)
//    "direction": "one" | "symmetric" | "two",   // two: a second side with its own end
//    "extent": "distance" | "all" | "to" | "next" | "body",   // side 1's end: Blind, Through All,
//                                           // Up To Surface / Vertex (Offset From Surface with
//                                           // to_offset), Up To Next, Up To Body
//    "to": <plane name | construction plane / point | face or vertex reference>,  (extent "to")
//    "to_offset": <length>,                 // past (+) or short of (-) the object
//    "to_body": <body>,                     // extent "body"
//    "distance": <length>, "taper": <angle>,   // side faces tilted: + outward (wider), - inward
//    "extent2", "distance2", "to2", "to_offset2", "to_body2", "taper2": side 2 (direction two;
//                                           // extent2 defaults to distance, taper2 to taper)
//    "measure": "half" | "whole",           // symmetric: per side (Fusion's default) or total
//    "along": <axis | edge | sketch line>,  // the direction (SolidWorks' Direction of Extrusion)
//    "flip": false,                         // the other way
//    "thin": "one" | "symmetric" | "two",   // a thin feature: a wall along the profile's outline
//    "thin_thickness": <length>, "thin_thickness2": <length> (two: the inner side),
//    "thin_flip": false,                    // one: inward instead of outward
//    "thin_cap": <length>,                  // closed ends of that thickness (hollow inside)
//    "bodies": [<body id or name>, ...]}    // participants for join/cut/intersect (and Up To Next)
//
// profiles "auto" picks the regions at even depth (outer regions and islands), so a circle inside
// a rectangle makes a hole, as most people mean. "all" takes every region. Either (and "at"
// points) is fixed when the feature is added or edited: stored as the regions it picked then
// ("regions": each by the curves bounding it and a point inside), so profiles a later sketch edit
// adds aren't extruded (as Fusion: new profiles are picked by hand).
//
// Up To Next ends where the extrusion first meets a body (a cut: where it comes out of the first
// one it goes into); Up To Body, on that body.
//
// Faces are named "<f>:side.<curve id>", "<f>:start" and "<f>:end" (docs/phase4/NAMING.md).

#include "Extent.h"
#include "cc/doc/ExtrudeProfiles.h"
#include <BRepAlgoAPI_Cut.hxx>

#include "cc/doc/Definition.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <Bnd_Box.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <BRepIntCurveSurface_Inter.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepOffsetAPI_DraftAngle.hxx>
#include <BRepOffsetAPI_MakeOffset.hxx>
#include <BRepPrimAPI_MakeHalfSpace.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <ElSLib.hxx>
#include <GProp_GProps.hxx>
#include <Poly_Triangulation.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>

namespace cc::doc {

gp_Dir extrudeFaceNormal(const TopoDS_Face& face)
{
    const BRepAdaptor_Surface surface(face, false);
    if (surface.GetType() != GeomAbs_Plane)
        throw FeatureError("'profiles': a face to extrude must be planar");
    const gp_Pln plane = surface.Plane();
    gp_Dir normal = plane.Axis().Direction();
    if (!plane.Direct())
        normal.Reverse();
    if (face.Orientation() == TopAbs_REVERSED)
        normal.Reverse();
    return normal;
}

std::vector<TopoDS_Face> outsideProfiles(const ModelState& state, const TopoDS_Face& face, const Json& sketches)
{
    if (sketches.empty())
        return {face};
    TopTools_ListOfShape args, tools;
    args.Append(face);
    const auto plane = BRepAdaptor_Surface(face, false).Plane();
    for (const auto& id : sketches) {
        const auto it = state.sketches.find(id.get<std::string>());
        if (it == state.sketches.end() || !it->second || it->second->profiles.empty())
            throw FeatureError("The sketch dividing this face has no closed regions. Repair it or reselect the face.");
        const auto& sk = *it->second;
        if (!plane.Axis().Direction().IsParallel(sk.frame.Direction(), 1e-8) || plane.Distance(sk.frame.Location()) > 1e-6)
            throw FeatureError("The sketch dividing this face has moved off its plane.");
        for (const Profile& p : sk.profiles)
            tools.Append(p.face);
    }
    BRepAlgoAPI_Cut cut;
    cut.SetArguments(args);
    cut.SetTools(tools);
    cut.SetNonDestructive(true);
    cut.Build();
    if (!cut.IsDone() || cut.HasErrors())
        throw FeatureError("Could not split the face along the sketch contours.");
    std::vector<TopoDS_Face> regions;
    for (TopExp_Explorer it(cut.Shape(), TopAbs_FACE); it.More(); it.Next())
        regions.push_back(TopoDS::Face(it.Current()));
    if (regions.empty())
        throw FeatureError("No face area remains outside the sketch contours.");
    return regions;
}

} // namespace cc::doc

namespace cc::doc::features {

namespace {

// A prism of a profile, with its faces named from the profile's curves.
NamedShape prismNamed(const Profile& p, const gp_Vec& v, const gp_Vec& start, const std::string& fid)
{
    TopoDS_Face base = p.face;
    if (start.Magnitude() > 0) {
        gp_Trsf t;
        t.SetTranslation(start);
        base = TopoDS::Face(p.face.Moved(TopLoc_Location(t)));
    }
    BRepPrimAPI_MakePrism mk(base, v, false, true);
    if (!mk.IsDone())
        throw FeatureError("extrusion failed in the kernel");
    auto names = std::make_shared<FaceNames>();
    int k = 0;
    for (TopExp_Explorer a(p.face, TopAbs_EDGE), b(base, TopAbs_EDGE); a.More() && b.More(); a.Next(), b.Next(), ++k) {
        const auto* tag = p.edgeTags ? p.edgeTags->find(a.Current()) : nullptr;
        const std::string n = fid + ":side." + (tag ? tag->front() : "e" + std::to_string(k));
        for (const TopoDS_Shape& g : mk.Generated(b.Current()))
            if (g.ShapeType() == TopAbs_FACE)
                names->add(g, n);
    }
    names->add(mk.FirstShape(), fid + ":start");
    names->add(mk.LastShape(), fid + ":end");
    return {mk.Shape(), names};
}

// Tilts a prism's side faces about the plane through `origin` (normal `n`, the pull direction):
// + outward (wider away from the plane), - inward.
NamedShape taper(const NamedShape& prism, double angle, const gp_Pnt& origin, const gp_Dir& n, const std::string& fid)
{
    if (std::abs(angle) < 1e-12)
        return prism;
    BRepOffsetAPI_DraftAngle draft(prism.shape);
    const gp_Pln neutral(origin, n);
    for (TopExp_Explorer ex(prism.shape, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face f = TopoDS::Face(ex.Current());
        const auto* nm = prism.names ? prism.names->find(f) : nullptr;
        if (!nm || nm->front().find(":side.") == std::string::npos)
            continue;
        draft.Add(f, n, -angle, neutral, true);
        if (!draft.AddDone())
            throw FeatureError("the taper can't tilt every side (try a smaller angle)");
    }
    draft.Build();
    if (!draft.IsDone())
        throw FeatureError("the taper failed in the kernel");
    TopTools_ListOfShape args;
    args.Append(prism.shape);
    Handle(BRepTools_History) h = new BRepTools_History(args, draft);
    const TopoDS_Shape out = draft.Shape();
    return {out, propagateNames(out, {prism}, h, fid, "taper")};
}

// A big face on the surface of an "up to" object: a plane, or a face's surface.
TopoDS_Face targetFace(BuildContext& ctx, const Json& to, const gp_Dir& n, double size,
                       std::optional<gp_Pnt> nearPoint = std::nullopt)
{
    gp_Pln pln;
    bool planar = false;
    if (to.is_string()) {
        const std::string name = to.get<std::string>();
        auto pt = ctx.state.points.find(resolveFeatureId(ctx.def, name));
        if (pt != ctx.state.points.end()) {
            pln = gp_Pln(pt->second.point, n);
            planar = true;
        } else {
            pln = gp_Pln(ctx.plane(to));
            planar = true;
        }
    } else if (to.is_object() && to.contains("context")) {
        // In another component's occurrence, as it sat there: its plane, or a plane through its point.
        pln = to.contains("vertex") ? gp_Pln(ctx.point(to, "to"), n) : gp_Pln(ctx.plane(to, "to"));
        planar = true;
    } else {
        const auto hits = ctx.resolve(to, "to");
        const Body* b = hits.at(0).body;
        const auto t = b->topology();
        if (hits[0].kind == RefKind::Vertex) {
            pln = gp_Pln(BRep_Tool::Pnt(TopoDS::Vertex(t->vertices(hits[0].topo[0] + 1))), n);
            planar = true;
        } else if (hits[0].kind == RefKind::Face) {
            const TopoDS_Face f = TopoDS::Face(t->faces(hits[0].topo[0] + 1));
            BRepAdaptor_Surface s(f, false);
            if (s.GetType() == GeomAbs_Plane) {
                pln = s.Plane();
                planar = true;
            } else {
                double u0, u1, v0, v1;
                BRepTools::UVBounds(f, u0, u1, v0, v1);
                Handle(Geom_Surface) surf = BRep_Tool::Surface(f);
                const double du = (u1 - u0) * 4, dv = (v1 - v0) * 4;
                double U0, U1, V0, V1;
                surf->Bounds(U0, U1, V0, V1);
                auto clampU = [&](double v) { return surf->IsUPeriodic() ? v : std::clamp(v, U0, U1); };
                auto clampV = [&](double v) { return surf->IsVPeriodic() ? v : std::clamp(v, V0, V1); };
                BRepBuilderAPI_MakeFace mk(surf, clampU(u0 - du), clampU(u1 + du), clampV(v0 - dv), clampV(v1 + dv), 1e-7);
                if (!mk.IsDone())
                    throw FeatureError("'to': can't extend that face");
                return mk.Face();
            }
        } else {
            throw FeatureError("'to' must be a plane, a face or a point");
        }
    }
    (void)planar;
    double cu, cv;
    ElSLib::Parameters(pln, nearPoint.value_or(pln.Location()), cu, cv);
    return BRepBuilderAPI_MakeFace(pln, cu - size, cu + size, cv - size, cv + size).Face();
}


// A point inside a planar face (the centre of the biggest triangle of its mesh: inside whatever
// its shape).
gp_Pnt pointInside(const TopoDS_Face& f)
{
    BRepMesh_IncrementalMesh mesh(f, 0.5, false, 0.5);
    TopLoc_Location loc;
    const Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(f, loc);
    if (!tri.IsNull() && tri->NbTriangles() > 0) {
        double best = -1;
        gp_Pnt at;
        for (int i = 1; i <= tri->NbTriangles(); ++i) {
            int a, b, c;
            tri->Triangle(i).Get(a, b, c);
            const gp_Pnt pa = tri->Node(a).Transformed(loc.Transformation());
            const gp_Pnt pb = tri->Node(b).Transformed(loc.Transformation());
            const gp_Pnt pc = tri->Node(c).Transformed(loc.Transformation());
            const double area = gp_Vec(pa, pb).Crossed(gp_Vec(pa, pc)).Magnitude();
            if (area > best) {
                best = area;
                at = gp_Pnt((pa.XYZ() + pb.XYZ() + pc.XYZ()) / 3.0);
            }
        }
        return at;
    }
    GProp_GProps g;
    BRepGProp::SurfaceProperties(f, g);
    return g.CentreOfMass();
}

// A planar face's outward normal (as the solid it bounds sees it).
// The region a planar face's outline offset by `off` encloses (+ outward, - inward; its holes
// the other way): the biggest loop less the others. Null when an inward offset leaves nothing.
TopoDS_Shape offsetRegion(const TopoDS_Face& f, double off)
{
    if (std::abs(off) < 1e-12)
        return f;
    BRepOffsetAPI_MakeOffset mo(f, GeomAbs_Arc);
    try {
        mo.Perform(off);
    } catch (const Standard_Failure&) {
        throw FeatureError("'thin_thickness': the outline can't be offset that far");
    }
    if (!mo.IsDone())
        throw FeatureError("'thin_thickness': the outline can't be offset that far");
    BRepAdaptor_Surface su(f, false);
    const gp_Pln pln = su.Plane();
    std::vector<std::pair<double, TopoDS_Face>> loops;
    for (TopExp_Explorer ex(mo.Shape(), TopAbs_WIRE); ex.More(); ex.Next()) {
        BRepBuilderAPI_MakeFace mf(pln, TopoDS::Wire(ex.Current()), true);
        if (!mf.IsDone())
            continue;
        GProp_GProps g;
        BRepGProp::SurfaceProperties(mf.Face(), g);
        loops.push_back({std::abs(g.Mass()), mf.Face()});
    }
    if (loops.empty())
        return {};
    std::sort(loops.begin(), loops.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    TopoDS_Shape region = loops[0].second;
    for (size_t i = 1; i < loops.size(); ++i)
        region = boolean(BoolOp::Cut, region, loops[i].second);
    return region;
}

std::vector<TopoDS_Face> facesOf(const TopoDS_Shape& s)
{
    std::vector<TopoDS_Face> out;
    if (s.IsNull())
        return out;
    for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next())
        out.push_back(TopoDS::Face(ex.Current()));
    return out;
}

// Where the line through p along n meets a face (its nearest crossing), if it does.
std::optional<gp_Pnt> lineHit(const TopoDS_Face& face, const gp_Pnt& p, const gp_Dir& n)
{
    BRepIntCurveSurface_Inter in;
    in.Init(face, gp_Lin(p, n), 1e-7);
    std::optional<gp_Pnt> best;
    double bestD = 1e300;
    for (; in.More(); in.Next()) {
        const double d = in.Pnt().Distance(p);
        if (d < bestD) {
            bestD = d;
            best = in.Pnt();
        }
    }
    return best;
}


// A half-space beyond (or short of) a face: the side holding `keep`.
NamedShape halfSpace(const TopoDS_Face& face, const gp_Pnt& keep, const std::string& name)
{
    BRepPrimAPI_MakeHalfSpace hs(face, keep);
    auto names = std::make_shared<FaceNames>();
    for (TopExp_Explorer ex(hs.Solid(), TopAbs_FACE); ex.More(); ex.Next())
        names->add(ex.Current(), name);
    return {hs.Solid(), names};
}

TopoDS_Face movedFace(const TopoDS_Face& f, const gp_Vec& v)
{
    if (v.Magnitude() < 1e-12)
        return f;
    gp_Trsf t;
    t.SetTranslation(v);
    return TopoDS::Face(f.Moved(TopLoc_Location(t)));
}

} // namespace

TopoDS_Shape firstPiece(const TopoDS_Shape& split, const gp_Pnt& start, const gp_Vec& direction)
{
    TopoDS_Shape piece;
    double best = 1e300;
    for (const TopoDS_Shape& sol : solidsOf(split)) {
        double lo = 1e300;
        for (TopExp_Explorer ex(sol, TopAbs_VERTEX); ex.More(); ex.Next())
            lo = std::min(lo, gp_Vec(start, BRep_Tool::Pnt(TopoDS::Vertex(ex.Current()))).Dot(direction));
        if (lo < best) {
            best = lo;
            piece = sol;
        }
    }
    return piece;
}

NamedShape holeDepthLimit(BuildContext& ctx, const Json& to, const gp_Pnt& start, const gp_Dir& dir, double reach)
{
    const TopoDS_Face face = targetFace(ctx, to, dir, 4 * reach, start);
    // A half space alone would keep the entire drill for targets behind or parallel to it.
    BRepIntCurveSurface_Inter crossing;
    crossing.Init(face, gp_Lin(start, dir), 1e-7);
    for (; crossing.More(); crossing.Next())
        if (crossing.W() > 1e-7)
            return halfSpace(face, start, ctx.feature.id + ":floor");
    throw FeatureError("'to': pick a surface or point ahead of the hole in the drilling direction");
}

FeatureType makeExtrudeType()
{
    FeatureType t;
    t.type = "extrude";
    t.namePrefix = "Extrude";
    t.dimensions = {{"distance", UnitKind::Length},       {"distance2", UnitKind::Length},
                    {"taper", UnitKind::Angle},           {"taper2", UnitKind::Angle},
                    {"start_offset", UnitKind::Length},   {"to_offset", UnitKind::Length},
                    {"to_offset2", UnitKind::Length},     {"thin_thickness", UnitKind::Length},
                    {"thin_thickness2", UnitKind::Length}, {"thin_cap", UnitKind::Length}};
    t.validate = [](const Json& data, const Definition&) {
        if (!data.is_object())
            throw FeatureError("extrude data must be an object");
        const Json& prof = required(data, "profiles");
        const bool sketch = prof.is_object() && prof.contains("sketch") && prof["sketch"].is_string();
        const bool faces = prof.is_object() && prof.contains("faces") && prof["faces"].is_array() && !prof["faces"].empty();
        if (!sketch && !faces)
            throw FeatureError("'profiles' must be {\"sketch\": ..., \"select\" | \"at\": ...} or {\"faces\": [...]}");
        const std::string op = stringOr(data, "op", "new");
        if (op != "new" && op != "join" && op != "cut" && op != "intersect" && op != "component")
            throw FeatureError("'op' must be new, join, cut, intersect or component");
        const std::string dir = stringOr(data, "direction", "one");
        if (dir != "one" && dir != "symmetric" && dir != "two")
            throw FeatureError("'direction' must be one, symmetric or two");
        auto checkSide = [&](const char* extentKey, const char* distKey, const char* toKey, const char* bodyKey,
                             const std::string& fallback) {
            const std::string extent = stringOr(data, extentKey, fallback);
            if (extent != "distance" && extent != "all" && extent != "to" && extent != "next" && extent != "body")
                throw FeatureError(std::string("'") + extentKey + "' must be distance, all, to, next or body");
            if (extent == "distance" && !data.contains(distKey))
                throw FeatureError(std::string("missing '") + distKey + "'");
            if (extent == "to" && !data.contains(toKey))
                throw FeatureError(std::string("'") + toKey + "': an extrude up to an object needs it");
            if (extent == "body" && !data.contains(bodyKey))
                throw FeatureError(std::string("'") + bodyKey + "': an extrude up to a body needs it");
            if (extent == "all" && (op == "new" || op == "component"))
                throw FeatureError(std::string("'") + extentKey + "': through all needs join, cut or intersect");
            return extent;
        };
        const std::string extent = checkSide("extent", "distance", "to", "to_body", "distance");
        if (dir == "symmetric" && extent != "distance" && extent != "all")
            throw FeatureError("'direction': symmetric (mid plane) goes a distance or through all");
        if (dir == "two")
            checkSide("extent2", "distance2", "to2", "to_body2", "distance");
        const std::string measure = stringOr(data, "measure", "half");
        if (measure != "half" && measure != "whole")
            throw FeatureError("'measure' must be half or whole");
        const std::string start = stringOr(data, "start", data.contains("start_offset") ? "offset" : "profile");
        if (start != "profile" && start != "offset" && start != "surface" && start != "vertex")
            throw FeatureError("'start' must be profile, offset, surface or vertex");
        if ((start == "surface" || start == "vertex") && !data.contains("start_ref"))
            throw FeatureError("'start_ref': starting from a surface or vertex needs it");
        if (data.contains("thin")) {
            const std::string thin = stringOr(data, "thin", "one");
            if (thin != "one" && thin != "symmetric" && thin != "two")
                throw FeatureError("'thin' must be one, symmetric or two");
            if (!data.contains("thin_thickness"))
                throw FeatureError("'thin_thickness': a thin extrude needs it");
            if (thin == "two" && !data.contains("thin_thickness2"))
                throw FeatureError("'thin_thickness2': a two-sided thin extrude needs it");
        }
    };
    t.references = [](const Json& data) {
        std::vector<std::string> refs;
        if (data.contains("profiles") && data["profiles"].contains("sketch"))
            refs.push_back(data["profiles"]["sketch"].get<std::string>());
        if (data.contains("profiles"))
            for (const auto& group : data["profiles"].value("outside", Json::array()))
                for (const auto& id : group)
                    refs.push_back(id.get<std::string>());
        if (data.contains("profiles2") && data["profiles2"].is_array())
            for (const Json& s2 : data["profiles2"])
                if (s2.is_object() && s2.contains("sketch") && s2["sketch"].is_string())
                    refs.push_back(s2["sketch"].get<std::string>());
        for (const char* k : {"to", "to2", "start_ref", "along"})
            if (data.contains(k) && data[k].is_string()) {
                const std::string to = data[k].get<std::string>();
                if (to != "XY" && to != "XZ" && to != "YZ" && to != "X" && to != "Y" && to != "Z" && to != "O")
                    refs.push_back(to);
            }
        return refs;
    };
    t.expressions = [](Json& data, const FeatureType::ExprVisitor& visit) {
        for (const char* key : {"distance", "distance2", "start_offset", "to_offset", "to_offset2", "thin_thickness",
                                "thin_thickness2", "thin_cap"})
            if (data.contains(key))
                visit(data[key], UnitKind::Length);
        for (const char* key : {"taper", "taper2"})
            if (data.contains(key))
                visit(data[key], UnitKind::Angle);
        if (data.contains("profiles") && data["profiles"].contains("at"))
            for (Json& p : data["profiles"]["at"])
                if (p.is_array())
                    for (Json& v : p)
                        visit(v, UnitKind::Length);
        if (data.contains("profiles") && data["profiles"].contains("regions"))
            for (Json& r : data["profiles"]["regions"])
                if (r.is_object() && r.contains("at") && r["at"].is_array())
                    for (Json& v : r["at"])
                        visit(v, UnitKind::Length);
        if (data.contains("profiles2") && data["profiles2"].is_array())
            for (Json& s2 : data["profiles2"])
                if (s2.is_object() && s2.contains("at") && s2["at"].is_array())
                    for (Json& p : s2["at"])
                        if (p.is_array())
                            for (Json& v : p)
                                visit(v, UnitKind::Length);
    };
    t.build = [](BuildContext& ctx) {
        const Json& d = ctx.feature.data;
        const Json& spec = d["profiles"];
        const std::string fid = ctx.feature.id;

        // ---- What is extruded: sketch regions, planar faces.
        std::vector<Profile> profiles;
        gp_Dir normal(0, 0, 1);
        gp_Pnt planeAt(0, 0, 0);
        bool haveNormal = false;
        if (spec.contains("sketch")) {
            const std::string sketchRef = spec["sketch"].get<std::string>();
            auto skIt = ctx.state.sketches.find(resolveSketchId(ctx.def, sketchRef));
            if (skIt == ctx.state.sketches.end())
                throw FeatureError("'profiles': sketch '" + sketchRef +
                                   "' is not built (missing, suppressed, failed or later in the timeline)");
            const SketchGeometry& sk = *skIt->second;
            for (const Profile* p : chooseProfiles(ctx, sk, spec))
                profiles.push_back(*p);
            if (profiles.empty() && !spec.contains("faces")) {
                const FeaturePtr sf = ctx.def.sketchFeature(sketchRef);
                const std::string name = sf ? sf->name : sketchRef;
                throw FeatureError(sk.profiles.empty()
                                       ? "'profiles': no closed profiles in " + name + " (its curves don't close a region: join their ends, or close the outline)"
                                       : "'profiles': none of " + name + "'s regions is picked (profiles=\"all\", or points inside them)");
            }
            normal = sk.frame.Direction();
            planeAt = sk.frame.Location();
            haveNormal = true;
        }
        if (spec.contains("faces")) {
            const Json outside = spec.value("outside", Json::array());
            for (size_t index = 0; index < spec["faces"].size(); ++index) {
                const Json exclusions = index < outside.size() ? outside[index] : Json::array();
                for (const auto& h : ctx.resolve(Json::array({spec["faces"][index]}), "profiles")) {
                    if (h.kind != RefKind::Face)
                        throw FeatureError("'profiles': give faces (planar ones) or sketch regions");
                    const auto topo = h.body->topology();
                    for (int i : h.topo) {
                        Profile p;
                        p.face = TopoDS::Face(topo->faces(i + 1));
                        const gp_Dir fn = extrudeFaceNormal(p.face);
                        if (!haveNormal) {
                            normal = fn;
                            planeAt = pointInside(p.face);
                            haveNormal = true;
                        }
                        for (const auto& region : outsideProfiles(ctx.state, p.face, exclusions)) {
                            Profile selected;
                            selected.face = region;
                            profiles.push_back(std::move(selected));
                        }
                    }
                }
            }
            if (profiles.empty())
                throw FeatureError("'profiles': none of its faces are here");
        }
        // Secondary profiles (other planes): extruded the same way, each from where it is.
        if (d.contains("profiles2") && d["profiles2"].is_array())
            for (const Json& s2 : d["profiles2"]) {
                if (!s2.is_object())
                    continue;
                if (s2.contains("sketch") && s2["sketch"].is_string()) {
                    auto it = ctx.state.sketches.find(resolveSketchId(ctx.def, s2["sketch"].get<std::string>()));
                    if (it == ctx.state.sketches.end())
                        throw FeatureError("'profiles2': sketch '" + s2["sketch"].get<std::string>() + "' is not built");
                    for (const Profile* pr : chooseProfiles(ctx, *it->second, s2, false))
                        profiles.push_back(*pr);
                }
                if (s2.contains("faces"))
                    for (const auto& h : ctx.resolve(s2["faces"], "profiles2")) {
                        const auto topo = h.body->topology();
                        for (int i : h.topo) {
                            Profile pr;
                            pr.face = TopoDS::Face(topo->faces(i + 1));
                            extrudeFaceNormal(pr.face);   // (planar, or an error)
                            profiles.push_back(pr);
                        }
                    }
            }

        // ---- Thin: each profile becomes the wall along its outline.
        const bool thin = d.contains("thin");
        double thinOut = 0, thinIn = 0;
        if (thin) {
            const std::string kind = stringOr(d, "thin", "one");
            const double t1 = ctx.length(d["thin_thickness"]);
            if (!(t1 > 0))
                throw FeatureError("'thin_thickness' must be above 0");
            if (kind == "one")
                (d.value("thin_flip", false) ? thinIn : thinOut) = t1;
            else if (kind == "symmetric")
                thinOut = thinIn = t1 / 2;
            else {
                thinOut = t1;
                thinIn = ctx.length(d["thin_thickness2"]);
            }
        }
        auto regionsOf = [&](double out, double in, bool ring) {
            std::vector<Profile> res;
            for (const Profile& p : profiles) {
                TopoDS_Shape r = offsetRegion(p.face, out);
                if (ring) {
                    const TopoDS_Shape inner = offsetRegion(p.face, -in);
                    if (!inner.IsNull())
                        r = boolean(BoolOp::Cut, r, inner);
                }
                for (const TopoDS_Face& f : facesOf(r)) {
                    Profile q;
                    q.face = f;
                    res.push_back(q);
                }
            }
            if (res.empty())
                throw FeatureError("'thin_thickness': nothing is left of the profiles");
            return res;
        };

        // ---- The direction and where it starts.
        std::string op = stringOr(d, "op", "new");
        const std::string dir = stringOr(d, "direction", "one");
        gp_Vec n(normal);
        if (d.contains("along")) {
            n = gp_Vec(ctx.direction(d["along"], "along"));
            if (std::abs(gp_Vec(normal).Dot(n)) < 1e-6)
                throw FeatureError("'along': that direction lies in the profile's plane");
        }
        if (d.value("flip", false))
            n.Reverse();
        const std::string start = stringOr(d, "start", d.contains("start_offset") ? "offset" : "profile");
        const double startOffset = start == "offset" && d.contains("start_offset") ? ctx.length(d["start_offset"]) : 0.0;
        const gp_Vec start0 = n * startOffset;
        const bool fromSurface = start == "surface" || start == "vertex";

        // A fixed-distance extrusion never uses the model's bounds. Avoid visiting every unrelated body for each boss.
        double big = 0;
        if (fromSurface || stringOr(d, "extent", "distance") != "distance" ||
            (dir == "two" && stringOr(d, "extent2", "distance") != "distance")) {
            std::vector<TopoDS_Shape> all;
            for (const auto& b : ctx.state.bodies)
                all.push_back(b->shape);
            for (const Profile& p : profiles)
                all.push_back(p.face);
            big = 2.0 * boxDiagonal(all) + 10.0;
        }
        TopoDS_Face startFace;
        if (fromSurface)
            startFace = targetFace(ctx, d["start_ref"], gp_Dir(n), 4.0 * big);
        // Where the extrusion starts, from a point of a profile (on it, or on the start surface).
        auto startOf = [&](const gp_Pnt& p) -> gp_Pnt {
            if (!fromSurface)
                return p.Translated(start0);
            if (auto h = lineHit(startFace, p, gp_Dir(n)))
                return *h;
            throw FeatureError("'start_ref': the profiles don't meet it along the extrude");
        };
        const gp_Pnt probeBase = pointInside(profiles.front().face);
        const gp_Pnt origin = planeAt.Translated(start0);

        std::vector<const Body*> targets;
        if (op != "new" && op != "component")
            targets = participants(ctx, d);
        const bool removal = op == "cut" || op == "intersect";

        // ---- One side: s = +1 (along n) or -1.
        struct Side {
            std::string extent;
            double distance = 0, taper = 0;
            const Json* to = nullptr;
            double toOffset = 0;
            std::string toBody;
        };
        double d1 = 0, d2 = 0;
        Side s1, s2;
        s1.extent = stringOr(d, "extent", "distance");
        if (s1.extent == "distance") {
            d1 = ctx.length(d["distance"]);
            if (dir == "symmetric" && stringOr(d, "measure", "half") == "whole")
                d1 /= 2;
        }
        s1.distance = d1;
        s1.taper = d.contains("taper") ? ctx.angle(d["taper"]) : 0.0;
        s1.to = d.contains("to") ? &d["to"] : nullptr;
        s1.toOffset = d.contains("to_offset") ? ctx.length(d["to_offset"]) : 0.0;
        s1.toBody = d.value("to_body", "");
        if (dir == "symmetric") {
            s2 = s1;
            s2.taper = d.contains("taper2") ? ctx.angle(d["taper2"]) : s1.taper;
            d2 = d1;
        } else if (dir == "two") {
            s2.extent = stringOr(d, "extent2", "distance");
            if (s2.extent == "distance")
                d2 = ctx.length(d["distance2"]);
            s2.distance = d2;
            s2.taper = d.contains("taper2") ? ctx.angle(d["taper2"]) : s1.taper;
            s2.to = d.contains("to2") ? &d["to2"] : nullptr;
            s2.toOffset = d.contains("to_offset2") ? ctx.length(d["to_offset2"]) : 0.0;
            s2.toBody = d.value("to_body2", "");
        }
        if (s1.extent == "distance" && (dir == "one" || s2.extent == "distance") && std::abs(d1) < 1e-9 &&
            std::abs(d2) < 1e-9)
            throw FeatureError("'distance': the extrude distance is zero");

        auto side = [&](const std::vector<Profile>& profs, int sgn, const Side& sp) -> NamedShape {
            const gp_Vec v = n * double(sgn);
            const bool blind = sp.extent == "distance";
            // From a surface: long, from far behind it, then cut at it.
            double len = blind && !fromSurface ? sp.distance : (fromSurface ? 2 * big : big);
            if (sp.extent == "all" && !fromSurface) {
                // Through all: to just past the farthest of the bodies it goes through (their
                // tight boxes' corners along the side), not on for ever.
                double reach = -1e300;
                const auto within = !targets.empty() ? targets : std::vector<const Body*>{};
                std::vector<const Body*> bodies = within;
                if (bodies.empty())
                    for (const auto& b : ctx.state.bodies)
                        if (ctx.owns(*b))
                            bodies.push_back(b.get());
                for (const Body* b : bodies) {
                    Bnd_Box box;
                    BRepBndLib::AddOptimal(b->shape, box, false, false);
                    if (box.IsVoid())
                        continue;
                    double x0, y0, z0, x1, y1, z1;
                    box.Get(x0, y0, z0, x1, y1, z1);
                    for (int k = 0; k < 8; ++k) {
                        const gp_Pnt c(k & 1 ? x1 : x0, k & 2 ? y1 : y0, k & 4 ? z1 : z0);
                        reach = std::max(reach, gp_Vec(origin, c).Dot(v));
                    }
                }
                if (!(reach > 1e-6)) {
                    if (dir == "one")
                        throw FeatureError("'extent': through all, but no body is that way (flip: the other way; a sketch on a "
                                           "face faces out of it)");
                    return NamedShape{};   // (this side has nothing to go through: the other only)
                }
                len = reach + std::max(1e-3, 1e-3 * reach);
            }
            const gp_Vec shift = fromSurface ? v * -big : start0;
            std::vector<NamedShape> pieces;
            for (const Profile& p : profs) {
                const gp_Dir pull(len >= 0 ? v : -v);
                pieces.push_back(taper(prismNamed(p, v * len, shift, fid), sp.taper, origin, pull, fid));
            }
            const gp_Pnt s0 = startOf(probeBase);
            // Up to next / to a body: each profile's column on its own (else only the piece at
            // the first profile would be kept), each the piece of it nearest its start.
            const bool perProfile = (sp.extent == "next" || sp.extent == "body") && pieces.size() > 1;
            std::vector<NamedShape> columns;
            if (perProfile)
                columns = pieces;
            else
                columns = {fuseAllNamed(pieces, fid)};
            std::vector<NamedShape> done;
            for (NamedShape tool : columns) {
            if (fromSurface) {
                tool = booleanNamed(BoolOp::Common, tool, {halfSpace(startFace, s0.Translated(v * 1e-3 * big), fid + ":start")}, fid);
                if (blind) {
                    const gp_Pnt mid = s0.Translated(v * (sp.distance / 2));
                    tool = booleanNamed(BoolOp::Common, tool,
                                        {halfSpace(movedFace(startFace, v * sp.distance), mid, fid + ":end")}, fid);
                }
            }
            if (sp.extent == "to") {
                // The part on the start's side of the object's surface (offset along the side).
                const TopoDS_Face face = targetFace(ctx, *sp.to, gp_Dir(v), 4.0 * big);
                const gp_Pnt behind = s0.Translated(v * -1e-3 * big);
                tool = booleanNamed(BoolOp::Common, tool, {halfSpace(movedFace(face, v * sp.toOffset), behind, fid + ":end")}, fid);
                if (solidsOf(tool.shape).empty())
                    throw FeatureError("'to': the object isn't in the extrude's way");
            } else if (sp.extent == "next" || sp.extent == "body") {
                std::vector<NamedShape> stops;
                if (sp.extent == "body") {
                    const Body* b = resolveBody(ctx, sp.toBody);
                    if (!b)
                        throw FeatureError("'to_body': no body '" + sp.toBody + "'");
                    stops.push_back(b->named());
                } else {
                    for (const Body* b : removal && !targets.empty() ? targets : std::vector<const Body*>{})
                        stops.push_back(b->named());
                    if (stops.empty())
                        for (const auto& b : ctx.state.bodies)
                            if (ctx.owns(*b))
                                stops.push_back(b->named());
                }
                if (stops.empty())
                    throw FeatureError("'extent': up to next needs a body in the way");
                // A boss: the extrusion up to the bodies (the piece that starts at the profile);
                // a cut: through the first one it goes into.
                const NamedShape split = booleanNamed(removal ? BoolOp::Common : BoolOp::Cut, tool, stops, fid);
                const TopoDS_Shape piece = firstPiece(split.shape, s0, v);
                if (piece.IsNull()) {
                    if (perProfile)
                        continue;   // this profile meets nothing: the others go on
                    throw FeatureError("'extent': nothing is in the extrude's way");
                }
                tool = {piece, split.names};
            }
            done.push_back(tool);
            }
            if (done.empty())
                throw FeatureError("'extent': nothing is in the extrude's way");
            return done.size() == 1 ? done[0] : fuseAllNamed(done, fid);
        };
        auto build = [&](const std::vector<Profile>& profs) -> NamedShape {
            const bool plain = !fromSurface && std::abs(s1.taper) < 1e-12 && std::abs(s2.taper) < 1e-12 &&
                               s1.extent == "distance" && s2.extent == "distance";
            if (dir == "one")
                return side(profs, 1, s1);
            if (plain) {
                // From -d2 to +d1 along the direction, as one prism (no seam face in the middle).
                std::vector<NamedShape> pieces;
                for (const Profile& p : profs)
                    pieces.push_back(prismNamed(p, n * (d1 + d2), start0 + n * -d2, fid));
                return fuseAllNamed(pieces, fid);
            }
            const NamedShape a = side(profs, 1, s1), b = side(profs, -1, s2);
            if (a.shape.IsNull() && b.shape.IsNull())
                throw FeatureError("'extent': through all, but no body is either way");
            if (a.shape.IsNull())
                return b;
            if (b.shape.IsNull())
                return a;
            return booleanNamed(BoolOp::Fuse, a, {b}, fid);
        };

        NamedShape tool;
        if (!thin) {
            tool = build(profiles);
        } else if (!d.contains("thin_cap")) {
            tool = build(regionsOf(thinOut, thinIn, true));
        } else {
            // Capped: the whole outline's solid, less its inside shortened by the cap at each end.
            const double cap = ctx.length(d["thin_cap"]);
            if (!(cap > 0))
                throw FeatureError("'thin_cap' must be above 0");
            const NamedShape outer = build(regionsOf(thinOut, 0, false));
            const NamedShape inner = build(regionsOf(-thinIn, 0, false));
            gp_Trsf up, down;
            up.SetTranslation(n * cap);
            down.SetTranslation(n * -cap);
            const NamedShape a{outer.shape.Moved(TopLoc_Location(up)), outer.names};
            const NamedShape b{outer.shape.Moved(TopLoc_Location(down)), outer.names};
            const NamedShape hollow = booleanNamed(BoolOp::Common, booleanNamed(BoolOp::Common, inner, {a}, fid), {b}, fid);
            tool = solidsOf(hollow.shape).empty() ? outer : booleanNamed(BoolOp::Cut, outer, {hollow}, fid);
        }
        if (solidsOf(tool.shape).empty())
            throw FeatureError("'extent': the extrude made nothing");

        applyTool(ctx, tool, op, d);
    };
    return t;
}

} // namespace cc::doc::features
