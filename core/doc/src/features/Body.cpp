// Features on whole bodies.
//
// Shell     {"faces": [<face ref>] (removed: open), "bodies": [<body>] (hollow, closed),
//            "thickness": <length>, "direction": "inside" | "outside", "join": "arc" | "intersection"}
// Combine   {"target": <body>, "tools": [<body>], "op": "join" | "cut" | "intersect",
//            "keep_tools": false, "new_body": false}
// Mirror    {"type": "bodies" | "features" | "faces", "bodies" | "features" | "faces": [...],
//            "plane": <plane>, "plane2"?: <plane>, "op": "new" | "join" | "auto" | "replace"} (bodies: copies, joined,
//            or replaced in place, keeping body/face names; replace uses only one plane;
//            auto: join when every body touches one of its copies, else new; plane2
//            SolidWorks' Secondary Mirror Plane: also across it, the first copy too: three copies)
// Pattern   {"kind": "rectangular" | "circular" | "path", "type": "bodies" | "features" | "faces",
//            "bodies" | "features" | "faces": [...], "skip": [instance index, ...],
//            rectangular: "direction": <dir>, "count": n, "spacing": <length>,
//                         "direction2": <dir>, "count2": n, "spacing2": <length>,
//                         "distribution": "spacing" | "extent" (spacing = the total),
//                         "symmetric": false, "flip": false, "flip2": false (the other way along that direction)
//            circular:    "axis": <axis>, "count": n, "angle": <angle> (360 deg: full), "symmetric": false, "flip": false,
//                         "count_total": false (symmetric: true, the count in all, Fusion's, centred on the original over
//                         the angle; false, as made before it, the count each side, the angle across both)
//            path:        "path": [<curve>...], "count": n, "spacing": <length>,
//                         "distribution": "spacing" | "extent", "orientation": "identical" | "path"}
//   features: their tools (what an extrude, hole, revolve, ... added or removed) are applied again
//   at each instance, with the same operation. faces: the features that made them.
// Move      {"bodies": [<body>], "copy": false,
//            "type": "translate" | "rotate" | "point_to_point" | "free",
//            "x", "y", "z": <length> (translate / free), "rx", "ry", "rz": <angle> (free, about
//            "center" or the origin), "axis": <axis>, "angle": <angle> (rotate),
//            "from_point", "to_point": <point> (point_to_point)}
// Scale     {"bodies": [<body>], "point": <point> (default the origin), "factor": n
//            | "factors": [x, y, z] (non-uniform)}
// Remove    {"bodies": [<body>]}   (they're gone from here on in the timeline)
// Split     {"bodies": [<body>], "tool": <plane | face ref | body>, "extend": true}
// Thicken   {"faces": [<face ref>], "thickness": <length>, "direction": "one" | "symmetric",
//            "flip": false, "op": "new" | "join" | "cut"}
// Boundary  {"tools": [<plane | face ref | body>], "cells": [[x, y, z], ...] | "all",
//            "op": "new" | "join" | "cut"}

#include "Common.h"
#include <BRepExtrema_DistShapeShape.hxx>
#include <TopLoc_Location.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <GProp_GProps.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <cstdio>
#include <set>

#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"
#include "cc/doc/Definition.h"

#include <BOPAlgo_MakerVolume.hxx>
#include <BRepAdaptor_CompCurve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBuilderAPI_GTransform.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <GProp_GProps.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <gp_GTrsf.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>

#include <cmath>
#include <set>

namespace cc::doc::features {
std::vector<gp_Trsf> advancedPatternTransforms(BuildContext& ctx);
void buildVariablePattern(BuildContext& ctx);

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<const Body*> bodiesOf(BuildContext& ctx, const Json& d, const char* key)
{
    if (!d.contains(key) || !d[key].is_array() || d[key].empty())
        throw FeatureError(std::string("'") + key + "': give the bodies");
    return participants(ctx, d, key);
}

// A transformed copy of a named shape; its faces get "<prefix>/<name>".
NamedShape transformed(const NamedShape& s, const gp_Trsf& t, const std::string& prefix)
{
    if (cc::kernel::isMeshShape(s.shape))
        return {cc::kernel::transformMeshShape(s.shape, gp_GTrsf(t)), nullptr};
    BRepBuilderAPI_Transform mk(s.shape, t, true);
    if (!mk.IsDone())
        throw FeatureError("the transform failed in the kernel");
    TopTools_ListOfShape args;
    args.Append(s.shape);
    Handle(BRepTools_History) h = new BRepTools_History(args, mk);
    return {mk.Shape(), prefixedNames(mk.Shape(), s, h, prefix)};
}

// The same, keeping the names (a moved body is the same body).
NamedShape moved(const NamedShape& s, const gp_Trsf& t, const std::string& fid)
{
    if (cc::kernel::isMeshShape(s.shape))
        return {cc::kernel::transformMeshShape(s.shape, gp_GTrsf(t)), nullptr};
    BRepBuilderAPI_Transform mk(s.shape, t, true);
    if (!mk.IsDone())
        throw FeatureError("the transform failed in the kernel");
    TopTools_ListOfShape args;
    args.Append(s.shape);
    Handle(BRepTools_History) h = new BRepTools_History(args, mk);
    return {mk.Shape(), propagateNames(mk.Shape(), {s}, h, fid, "move")};
}

// A plane / face / body as a splitting or bounding tool, its faces named "<fid>:<tag>".
NamedShape toolShape(BuildContext& ctx, const Json& ref, const std::string& field, double size, const std::string& tag)
{
    auto names = std::make_shared<FaceNames>();
    TopoDS_Shape s;
    if (ref.is_string() && ctx.state.body(ref.get<std::string>()) == nullptr && !resolveBody(ctx, ref.get<std::string>())) {
        const gp_Pln pl(ctx.plane(ref, field));
        s = BRepBuilderAPI_MakeFace(pl, -size, size, -size, size).Face();
        names->add(s, ctx.feature.id + ":" + tag);
        return {s, names};
    }
    if (ref.is_string()) {
        const Body* b = resolveBody(ctx, ref.get<std::string>());
        return b->named();
    }
    const auto hits = ctx.resolve(ref, field);
    if (hits.empty() || hits[0].kind != RefKind::Face)
        throw FeatureError("'" + field + "' must be a plane, a face or a body");
    const TopoDS_Face f = TopoDS::Face(hits[0].body->topology()->faces(hits[0].topo[0] + 1));
    BRepAdaptor_Surface a(f, false);
    if (a.GetType() == GeomAbs_Plane) {
        s = BRepBuilderAPI_MakeFace(a.Plane(), -size, size, -size, size).Face();
    } else if (ctx.feature.data.value("extend", true)) {
        double u0, u1, v0, v1;
        BRepTools::UVBounds(f, u0, u1, v0, v1);
        Handle(Geom_Surface) surf = BRep_Tool::Surface(f);
        double U0, U1, V0, V1;
        surf->Bounds(U0, U1, V0, V1);
        const double du = (u1 - u0) * 2, dv = (v1 - v0) * 2;
        auto cu = [&](double v) { return surf->IsUPeriodic() ? v : std::clamp(v, U0, U1); };
        auto cv = [&](double v) { return surf->IsVPeriodic() ? v : std::clamp(v, V0, V1); };
        const bool fullU = surf->IsUPeriodic() && (u1 - u0) > kPi;
        s = BRepBuilderAPI_MakeFace(surf, fullU ? U0 : cu(u0 - du), fullU ? U1 : cu(u1 + du), cv(v0 - dv), cv(v1 + dv), 1e-7).Face();
    } else {
        s = f;
    }
    names->add(s, ctx.feature.id + ":" + tag);
    return {s, names};
}

double sizeAround(BuildContext& ctx)
{
    std::vector<TopoDS_Shape> all;
    for (const auto& b : ctx.state.bodies)
        all.push_back(b->shape);
    return 2 * boxDiagonal(all) + 100;
}

// ---- Shell

void buildShell(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double t = ctx.length(required(d, "thickness"));
    if (!(t > 0))
        throw FeatureError("'thickness' must be above 0");
    const std::string dir = stringOr(d, "direction", "inside");
    const double signedT = dir == "outside" ? -t : t;
    std::map<const Body*, std::vector<int>> faces;
    if (d.contains("faces"))
        for (const auto& h : ctx.resolve(d["faces"], "faces"))
            for (int f : h.topo)
                faces[h.body].push_back(f);
    if (d.contains("bodies"))
        for (const Body* b : participants(ctx, d))
            faces[b];
    if (faces.empty())
        throw FeatureError("'faces': give faces to remove, or bodies to hollow");
    for (const auto& [bp, list] : faces) {
        const Body body = *bp;
        cc::kernel::OpRequest req;
        req.op = "shell";
        req.shapes = {body.shape};
        req.params = {{"faces", list}, {"thickness", signedT}, {"join", stringOr(d, "join", "arc")}};
        const NamedShape out = kernelOp(req, {body.named()}, ctx.feature.id, "shell", true);
        replaceWithSolids(ctx, body, out, "shell", true);
    }
}

// ---- Combine

void buildCombine(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const Body* target = resolveBody(ctx, required(d, "target").get<std::string>());
    if (!target)
        throw FeatureError("'target': no body " + d["target"].dump());
    ctx.refuseMesh(*target, "target");
    ctx.refuseSurface(*target, "target");
    std::vector<const Body*> tools = bodiesOf(ctx, d, "tools");
    std::vector<NamedShape> shapes;
    for (const Body* b : tools) {
        if (b == target)
            throw FeatureError("'tools': the target can't be a tool");
        shapes.push_back(b->named());
    }
    const std::string op = stringOr(d, "op", "join");
    const BoolOp bop = op == "join" ? BoolOp::Fuse : op == "cut" ? BoolOp::Cut : BoolOp::Common;
    if (op != "join" && op != "cut" && op != "intersect")
        throw FeatureError("'op' must be join, cut or intersect");
    const NamedShape r = booleanNamed(bop, target->named(), shapes, ctx.feature.id);
    const Body tgt = *target;
    if (!d.value("keep_tools", false))
        for (const Body* b : tools)
            ctx.state.replaceBody(b->id, nullptr);
    if (d.value("new_body", false)) {
        for (const auto& s : solidsOf(r.shape))
            ctx.addBody(s, r.names);
        return;
    }
    replaceWithSolids(ctx, tgt, r, op.c_str());
}

// ---- Patterns and mirrors

// The tools of the features a pattern / mirror copies (faces: the features that made them).
std::vector<std::pair<std::string, FeatureTool>> featureTools(BuildContext& ctx, const Json& d)
{
    std::vector<std::string> ids;
    if (stringOr(d, "type", "bodies") == "faces") {
        for (const auto& h : ctx.resolve(required(d, "faces"), "faces")) {
            const auto t = h.body->topology();
            for (int f : h.topo) {
                const std::string& n = t->primary(f);
                const std::string fid = n.substr(0, n.find(':'));
                if (std::find(ids.begin(), ids.end(), fid) == ids.end())
                    ids.push_back(fid);
            }
        }
    } else {
        for (const Json& f : required(d, "features")) {
            const std::string id = f.is_string() ? resolveFeatureId(ctx.def, f.get<std::string>()) : "";
            if (id.empty())
                throw FeatureError("'features': no feature " + f.dump());
            ids.push_back(id);
        }
    }
    // In the timeline's order, as they were built: a chamfer on an edge an extrude made comes after the extrude.
    std::stable_sort(ids.begin(), ids.end(), [&](const std::string& a, const std::string& b) {
        const auto ia = ctx.def.indexOf(a), ib = ctx.def.indexOf(b);
        return (ia ? *ia : size_t(-1)) < (ib ? *ib : size_t(-1));
    });
    std::vector<std::pair<std::string, FeatureTool>> out;
    for (const auto& id : ids) {
        auto it = ctx.state.tools.find(id);
        if (it == ctx.state.tools.end()) {
            FeaturePtr f = ctx.def.feature(id);
            throw FeatureError("'" + std::string(d.contains("faces") ? "faces" : "features") + "': " +
                               (f ? f->name : id) + " adds or removes no solid, so it can't be copied (pattern its bodies?)");
        }
        out.emplace_back(id, it->second);
    }
    return out;
}

// A copied feature's cosmetic threads go with it: onto the copy's face ("<prefix>/<name>").
void copyThreads(BuildContext& ctx, const std::string& feature, const std::string& prefix)
{
    std::vector<CosmeticThread> add;
    for (const auto& th : ctx.state.threads) {
        if (th.feature != feature)
            continue;
        const Json& f = th.face.value("face", Json::object());
        if (!f.contains("names") || f["names"].empty())
            continue;
        const std::string want = compactName(prefix + "/" + f["names"][0].get<std::string>());
        for (const auto& b : ctx.state.bodies) {
            const auto t = b->topology();
            for (int i = 0; i < int(t->faceNames.size()); ++i)
                if (std::find(t->faceNames[size_t(i)].begin(), t->faceNames[size_t(i)].end(), want) !=
                    t->faceNames[size_t(i)].end()) {
                    CosmeticThread c = th;
                    c.feature = ctx.feature.id;
                    c.face = makeReference(*b, RefKind::Face, i);
                    add.push_back(std::move(c));
                }
        }
    }
    for (auto& c : add)
        ctx.state.threads.push_back(std::move(c));
}

// A face's fingerprint: its surface's type and its edges (each by its ends and middle), rounded. The same face rebuilt (a fillet
// run in the guard comes back as new shapes throughout) has the same one.
std::string faceKey(const TopoDS_Face& f, double q)
{
    auto pt = [&](const gp_Pnt& p) {
        char b[96];
        std::snprintf(b, sizeof b, "%lld,%lld,%lld;", (long long)std::llround(p.X() / q), (long long)std::llround(p.Y() / q),
                      (long long)std::llround(p.Z() / q));
        return std::string(b);
    };
    std::vector<std::string> edges;
    for (TopExp_Explorer ex(f, TopAbs_EDGE); ex.More(); ex.Next()) {
        const TopoDS_Edge& e = TopoDS::Edge(ex.Current());
        if (BRep_Tool::Degenerated(e))
            continue;
        BRepAdaptor_Curve c(e);
        std::string a = pt(c.Value(c.FirstParameter())), b = pt(c.Value(c.LastParameter()));
        if (b < a)
            std::swap(a, b);
        edges.push_back(std::to_string(int(c.GetType())) + ":" + a + b + pt(c.Value((c.FirstParameter() + c.LastParameter()) / 2)));
    }
    std::sort(edges.begin(), edges.end());
    std::string k = std::to_string(int(BRepAdaptor_Surface(f, false).GetType())) + "|";
    for (const auto& e : edges)
        k += e + "|";
    return k;
}

// The surface a face lies on, rounded, for the elementary ones (plane, cylinder, cone, sphere, torus); "" for the rest.
std::string surfaceKey(const TopoDS_Face& f, double q)
{
    const BRepAdaptor_Surface s(f, false);
    auto r = [&](double v) { return std::to_string((long long)std::llround(v / q)) + ","; };
    // A line's direction either way: the first non-zero coordinate positive.
    auto canon = [](gp_Dir d) {
        if (d.X() < -1e-9 || (std::abs(d.X()) <= 1e-9 && (d.Y() < -1e-9 || (std::abs(d.Y()) <= 1e-9 && d.Z() < 0))))
            d.Reverse();
        return d;
    };
    auto dir = [&](const gp_Dir& in) {
        const gp_Dir d = canon(in);
        auto a = [&](double v) { return std::to_string((long long)std::llround(v * 1e7)) + ","; };
        return a(d.X()) + a(d.Y()) + a(d.Z());
    };
    auto axis = [&](const gp_Ax1& ax) {
        // The axis as a line: its direction and the point on it nearest the origin.
        const gp_Vec d(ax.Direction());
        const gp_Vec p(ax.Location().XYZ());
        const gp_Vec n = p - d * p.Dot(d);
        return dir(ax.Direction()) + r(n.X()) + r(n.Y()) + r(n.Z());
    };
    switch (s.GetType()) {
    case GeomAbs_Plane: {
        const gp_Pln p = s.Plane();
        const gp_Dir c = canon(p.Axis().Direction());
        return "P" + dir(c) + r(gp_Vec(p.Location().XYZ()).Dot(gp_Vec(c)));   // its normal and offset
    }
    case GeomAbs_Cylinder:
        return "C" + axis(s.Cylinder().Axis()) + r(s.Cylinder().Radius());
    case GeomAbs_Cone:
        return "K" + axis(s.Cone().Axis()) + r(s.Cone().Apex().X()) + r(s.Cone().Apex().Y()) + r(s.Cone().Apex().Z()) +
               std::to_string((long long)std::llround(s.Cone().SemiAngle() * 1e7));
    case GeomAbs_Sphere:
        return "S" + r(s.Sphere().Location().X()) + r(s.Sphere().Location().Y()) + r(s.Sphere().Location().Z()) +
               r(s.Sphere().Radius());
    case GeomAbs_Torus:
        return "T" + axis(s.Torus().Axis()) + r(s.Torus().Location().X()) + r(s.Torus().Location().Y()) +
               r(s.Torus().Location().Z()) + r(s.Torus().MajorRadius()) + r(s.Torus().MinorRadius());
    default:
        return "";
    }
}

// What `before` lost and gained to become `after` (before - after, after - before). The two differ only where their faces do:
// both are cut down to a box round the faces one has and the other hasn't, and those pieces compared (on a big body, a few
// faces filleted: a tenth of the time of comparing them whole).
std::pair<TopoDS_Shape, TopoDS_Shape> shapeDiff(const TopoDS_Shape& before, const TopoDS_Shape& after)
{
    auto whole = [&] { return std::make_pair(boolean(BoolOp::Cut, before, after), boolean(BoolOp::Cut, after, before)); };
    Bnd_Box all;
    BRepBndLib::Add(before, all);
    BRepBndLib::Add(after, all);
    if (all.IsVoid())
        return whole();
    const double diag = std::sqrt(all.SquareExtent()), q = std::max(diag * 1e-7, 1e-7);
    std::multiset<std::string> keysBefore, keysAfter;
    std::vector<std::pair<TopoDS_Face, std::string>> fb, fa;
    for (TopExp_Explorer ex(before, TopAbs_FACE); ex.More(); ex.Next()) {
        fb.emplace_back(TopoDS::Face(ex.Current()), faceKey(TopoDS::Face(ex.Current()), q));
        keysBefore.insert(fb.back().second);
    }
    for (TopExp_Explorer ex(after, TopAbs_FACE); ex.More(); ex.Next()) {
        fa.emplace_back(TopoDS::Face(ex.Current()), faceKey(TopoDS::Face(ex.Current()), q));
        keysAfter.insert(fa.back().second);
    }
    // A face changed only in its outline (a big side face a fillet trimmed) stays on its surface: the change is where the faces
    // on surfaces the other hasn't are (the fillet's round, the corner it took), each box doubled to take in the corner it
    // rounds off. Checked by the volumes: what's lost and gained must come to the difference, else it's done whole.
    std::multiset<std::string> surfBefore, surfAfter;
    std::vector<std::string> sb, sa;
    for (const auto& [f, k] : fb) {
        sb.push_back(surfaceKey(f, q));
        surfBefore.insert(sb.back());
    }
    for (const auto& [f, k] : fa) {
        sa.push_back(surfaceKey(f, q));
        surfAfter.insert(sa.back());
    }
    bool anyChanged = false;
    Bnd_Box changed;
    auto take = [&](const TopoDS_Face& f) {
        Bnd_Box b;
        BRepBndLib::Add(f, b);
        if (b.IsVoid())
            return;
        // Out by about its width (its area over its length): a round or chamfer's corner is that far from it.
        double x0, y0, z0, x1, y1, z1;
        b.Get(x0, y0, z0, x1, y1, z1);
        const double length = std::max({x1 - x0, y1 - y0, z1 - z0, 1e-9});
        GProp_GProps g;
        BRepGProp::SurfaceProperties(f, g);
        b.Enlarge(std::min(1.5 * std::abs(g.Mass()) / length, length / 2) + 1e-6);
        changed.Add(b);
    };
    for (size_t i = 0; i < fb.size(); ++i)
        if (!keysAfter.count(fb[i].second)) {
            anyChanged = true;
            if (sb[i].empty() || !surfAfter.count(sb[i]))
                take(fb[i].first);
        }
    for (size_t i = 0; i < fa.size(); ++i)
        if (!keysBefore.count(fa[i].second)) {
            anyChanged = true;
            if (sa[i].empty() || !surfBefore.count(sa[i]))
                take(fa[i].first);
        }
    if (!anyChanged)
        return {TopoDS_Shape(), TopoDS_Shape()};   // the same faces: nothing changed
    if (changed.IsVoid())
        return whole();
    changed.Enlarge(diag * 1e-3);
    double x0, y0, z0, x1, y1, z1, X0, Y0, Z0, X1, Y1, Z1;
    changed.Get(x0, y0, z0, x1, y1, z1);
    all.Get(X0, Y0, Z0, X1, Y1, Z1);
    const double boxVol = (x1 - x0) * (y1 - y0) * (z1 - z0), allVol = (X1 - X0) * (Y1 - Y0) * (Z1 - Z0);
    if (!(boxVol > 0) || boxVol > 0.5 * allVol)
        return whole();
    try {
        const TopoDS_Shape box = BRepPrimAPI_MakeBox(gp_Pnt(x0, y0, z0), gp_Pnt(x1, y1, z1)).Shape();
        const TopoDS_Shape b = boolean(BoolOp::Common, before, box), a = boolean(BoolOp::Common, after, box);
        if (b.IsNull() || a.IsNull())
            return whole();
        TopoDS_Shape r = boolean(BoolOp::Cut, b, a), g = boolean(BoolOp::Cut, a, b);
        const double vb = volumeOf(before), va = volumeOf(after);
        const double vr = r.IsNull() ? 0 : volumeOf(r), vg = g.IsNull() ? 0 : volumeOf(g);
        if (std::abs((vb - vr + vg) - va) > 1e-6 * std::max({std::abs(vb), std::abs(va), 1e-9}) + 1e-9)
            return whole();   // some of the change was outside the box
        return {r, g};
    } catch (const Standard_Failure&) {
        return whole();
    } catch (const FeatureError&) {
        return whole();
    }
}

// Applies copies of bodies or feature tools at each transform (instance k of `trsfs`).
void applyCopies(BuildContext& ctx, const Json& d, const std::vector<gp_Trsf>& trsfs, const std::string& bodyOp)
{
    const std::string type = stringOr(d, "type", "bodies");
    const std::string fid = ctx.feature.id;
    if (type == "bodies") {
        const auto bodies = bodiesOf(ctx, d, "bodies");
        std::vector<Body> originals;
        for (const Body* b : bodies)
            originals.push_back(*b);
        for (const Body& b : originals) {
            std::vector<NamedShape> copies;
            for (size_t k = 0; k < trsfs.size(); ++k)
                copies.push_back(transformed(b.named(), trsfs[k], fid + ":" + std::to_string(k + 1)));
            if (cc::kernel::isMeshShape(b.shape)) {
                if (bodyOp == "join")
                    throw FeatureError("'bodies': " + b.name + " is a mesh, and meshes can't join: use New Body");
                for (const auto& c : copies)
                    ctx.addBody(c.shape, c.names);
            } else if (bodyOp == "join") {
                const Body* now = ctx.state.body(b.id);
                const NamedShape r = booleanNamed(BoolOp::Fuse, now->named(), copies, fid);
                replaceWithSolids(ctx, *now, r, "join");
            } else {
                for (const auto& c : copies) {
                    const auto solids = solidsOf(c.shape);
                    if (solids.empty())
                        ctx.addBody(c.shape, c.names);   // a surface
                    for (const auto& s : solids)
                        ctx.addBody(s, c.names);
                }
            }
        }
        return;
    }
    const auto tools = featureTools(ctx, d);
    auto ownedBodies = [&] {
        Json opts = {{"bodies", Json::array()}};
        for (const auto& b : ctx.state.bodies)
            if (ctx.owns(*b))
                opts["bodies"].push_back(b->id);
        return opts;
    };
    for (const auto& [id, tool] : tools) {
        if (tool.op == "dressup") {
            // A fillet / chamfer / mirror / pattern: what it took away (before - after) cut, what it added (after - before)
            // joined, a body it made made again, at each copy.
            std::vector<TopoDS_Shape> removed, added, made;
            for (const auto& [before, after] : tool.changes) {
                if (before.IsNull()) {
                    made.push_back(after);
                    continue;
                }
                const auto [r, a] = shapeDiff(before, after);
                if (!r.IsNull() && std::abs(volumeOf(r)) > 1e-9)
                    removed.push_back(r);
                if (!a.IsNull() && std::abs(volumeOf(a)) > 1e-9)
                    added.push_back(a);
            }
            for (size_t k = 0; k < trsfs.size(); ++k) {
                const std::string prefix = fid + ":" + std::to_string(k + 1);
                for (const TopoDS_Shape& s : removed)
                    applyTool(ctx, transformed({s, nullptr}, trsfs[k], prefix), "cut", ownedBodies());
                for (const TopoDS_Shape& s : added)
                    applyTool(ctx, transformed({s, nullptr}, trsfs[k], prefix), "join", ownedBodies());
                for (const TopoDS_Shape& s : made)
                    applyTool(ctx, transformed({s, nullptr}, trsfs[k], prefix), "new", Json::object());
            }
            continue;
        }
        if (trsfs.size() > 1 && (tool.op == "cut" || tool.op == "join")) {
            // All the copies at once: one boolean, not one a copy (a circular pattern of 12 holes).
            std::vector<NamedShape> copies;
            for (size_t k = 0; k < trsfs.size(); ++k)
                copies.push_back(transformed(tool.shape, trsfs[k], fid + ":" + std::to_string(k + 1)));
            applyTools(ctx, copies, tool.op, ownedBodies());
            for (size_t k = 0; k < trsfs.size(); ++k)
                copyThreads(ctx, id, fid + ":" + std::to_string(k + 1));
            continue;
        }
        for (size_t k = 0; k < trsfs.size(); ++k) {
            const NamedShape c = transformed(tool.shape, trsfs[k], fid + ":" + std::to_string(k + 1));
            Json opts = Json::object();
            if (tool.op != "new" && tool.op != "component") {
                // The bodies it touches now (a copy may land on another body).
                opts["bodies"] = Json::array();
                for (const auto& b : ctx.state.bodies)
                    if (ctx.owns(*b))
                        opts["bodies"].push_back(b->id);
            }
            applyTool(ctx, c, tool.op == "component" ? "new" : tool.op, opts);
            copyThreads(ctx, id, fid + ":" + std::to_string(k + 1));
        }
    }
    ctx.state.tools.erase(fid);   // a pattern is not itself a tool
}

std::vector<int> skipList(const Json& d)
{
    std::vector<int> s;
    for (const Json& v : d.value("skip", Json::array()))
        if (v.is_number_integer())
            s.push_back(v.get<int>());
    return s;
}

void buildMirror(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    std::string op = stringOr(d, "op", "new");
    if (op == "replace") {
        if (stringOr(d, "type", "bodies") != "bodies")
            throw FeatureError("Replace Body requires bodies, not features or faces");
        if (d.contains("plane2") && !d["plane2"].is_null())
            throw FeatureError("Replace Body uses one mirror plane; remove the secondary mirror plane");
    }
    const gp_Ax3 pl = ctx.plane(required(d, "plane"), "plane");
    gp_Trsf t;
    t.SetMirror(gp_Ax2(pl.Location(), pl.Direction(), pl.XDirection()));
    if (op == "replace") {
        // Snapshot before replacing: state replacement can invalidate participant pointers. Unlike a copy, the
        // reflected body and its faces keep their identities, including references used by configuration branches.
        std::vector<Body> originals;
        for (const Body* body : bodiesOf(ctx, d, "bodies"))
            originals.push_back(*body);
        for (const Body& body : originals)
            ctx.setBody(body, moved(body.named(), t, ctx.feature.id));
        return;
    }
    std::vector<gp_Trsf> copies{t};
    // SolidWorks' Secondary Mirror Plane: the copy across the first plane, the original across the second, and the first
    // copy across the second too (a quarter mirrored into all four). The same plane twice is refused, not a copy over itself.
    if (d.contains("plane2") && !d["plane2"].is_null()) {
        const gp_Ax3 p2 = ctx.plane(d["plane2"], "plane2");
        if (p2.Direction().IsParallel(pl.Direction(), 1e-9) &&
            std::abs(gp_Vec(pl.Location(), p2.Location()).Dot(gp_Vec(pl.Direction()))) < 1e-7)
            throw FeatureError("'plane2': the secondary mirror plane is the mirror plane itself");
        gp_Trsf t2;
        t2.SetMirror(gp_Ax2(p2.Location(), p2.Direction(), p2.XDirection()));
        copies.push_back(t2);
        copies.push_back(t2 * t);   // across the first, then the second
    }
    if (op == "auto") {
        op = "new";
        if (stringOr(d, "type", "bodies") == "bodies") {
            const auto bodies = bodiesOf(ctx, d, "bodies");
            bool all = !bodies.empty();
            for (const Body* b : bodies) {
                bool touches = false;
                if (!cc::kernel::isMeshShape(b->shape) && !solidsOf(b->shape).empty())   // (a surface or mesh: new)
                    for (const gp_Trsf& t : copies) {
                        const TopoDS_Shape c = b->shape.Moved(TopLoc_Location(t));
                        if (!boxesTouch(b->shape, c))
                            continue;
                        BRepExtrema_DistShapeShape dist(b->shape, c);
                        if (dist.IsDone() && dist.Value() < 1e-6) {
                            touches = true;
                            break;
                        }
                    }
                all = all && touches;
            }
            if (all)
                op = "join";
        }
    }
    applyCopies(ctx, d, copies, op);
}

void buildPattern(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string kind = stringOr(d, "kind", "rectangular");
    const auto skip = skipList(d);
    std::vector<gp_Trsf> trsfs;
    int index = 0;   // instance numbers: 0 is the original
    auto push = [&](const gp_Trsf& t) {
        ++index;
        if (std::find(skip.begin(), skip.end(), index) == skip.end())
            trsfs.push_back(t);
    };
    const bool symmetric = d.value("symmetric", false);
    if (kind == "variable") { buildVariablePattern(ctx); return; }
    if (kind == "table" || kind == "sketch" || kind == "fill") {
        for (const auto& tr : advancedPatternTransforms(ctx)) push(tr);
    } else if (kind == "rectangular") {
        auto axisOffsets = [&](const char* dirKey, const char* countKey, const char* spaceKey, const char* flipKey,
                               std::vector<gp_Vec>& out) {
            out = {gp_Vec(0, 0, 0)};
            if (!d.contains(dirKey))
                return;
            const gp_Dir dir = ctx.direction(d[dirKey], dirKey);
            const int n = int(std::lround(ctx.number(d.contains(countKey) ? d[countKey] : Json(1))));
            if (n < 1)
                throw FeatureError(std::string("'") + countKey + "' must be at least 1");
            double sp = d.contains(spaceKey) ? ctx.length(d[spaceKey]) : 0;
            if (d.value(flipKey, false))
                sp = -sp;
            if (stringOr(d, "distribution", "spacing") == "extent" && n > 1)
                sp /= (symmetric ? 2 * (n - 1) : (n - 1));
            out.clear();
            for (int i = symmetric ? -(n - 1) : 0; i < n; ++i)
                out.push_back(gp_Vec(dir) * (sp * i));
        };
        std::vector<gp_Vec> a, b;
        axisOffsets("direction", "count", "spacing", "flip", a);
        axisOffsets("direction2", "count2", "spacing2", "flip2", b);
        // A model edge's direction runs as the edge does: along the front edge of a plate that's
        // -X, and every copy of a hole lands off the plate ("cut doesn't touch any body"). When
        // no copy of a cut / join touches a body and the other way along the same line they
        // would, they go that way. (Only what builds nothing changes; Flip still turns them.)
        if (stringOr(d, "type", "bodies") != "bodies" && !symmetric && a.size() > 1) {
            const auto tools = featureTools(ctx, d);
            auto touching = [&](double sense) {
                int hits = 0;
                for (const auto& u : a)
                    for (const auto& v : b) {
                        const gp_Vec w = u * sense + v;
                        if (w.Magnitude() < 1e-12)
                            continue;
                        gp_Trsf t;
                        t.SetTranslation(w);
                        for (const auto& [id, tool] : tools) {
                            if (tool.op == "new" || tool.op == "component")
                                return -1;   // new bodies: wherever they're put
                            if (tool.shape.shape.IsNull())
                                continue;    // (a fillet / chamfer: it goes where what it's on goes)
                            const TopoDS_Shape moved = tool.shape.shape.Moved(TopLoc_Location(t));
                            for (const auto& body : ctx.state.bodies)
                                if (ctx.owns(*body) && boxesTouch(body->shape, moved))
                                    ++hits;
                        }
                    }
                return hits;
            };
            if (touching(1) == 0 && touching(-1) > 0)
                for (auto& u : a)
                    u.Reverse();
        }
        for (const auto& u : a)
            for (const auto& v : b) {
                const gp_Vec w = u + v;
                if (w.Magnitude() < 1e-12)
                    continue;   // the original
                gp_Trsf t;
                t.SetTranslation(w);
                push(t);
            }
    } else if (kind == "circular") {
        const gp_Ax1 ax = ctx.axis(required(d, "axis"), "axis");
        const int n = int(std::lround(ctx.number(required(d, "count"))));
        if (n < 2)
            throw FeatureError("'count' must be at least 2");
        const double total = (d.contains("angle") ? ctx.angle(d["angle"]) : 2 * kPi) * (d.value("flip", false) ? -1 : 1);
        const bool full = std::abs(std::abs(total) - 2 * kPi) < 1e-9;
        // Symmetric: the count in all, the original in the middle (Fusion's Quantity; "count_total", set for features made
        // since), an even one with the extra instance the positive way; before that, the count each side.
        const bool inAll = d.value("count_total", false);
        int from = 0, to = n - 1;
        double step = full ? total / n : total / (n - 1);
        if (symmetric && !full) {
            if (inAll) {
                from = -((n - 1) / 2);
                to = n - 1 + from;
            } else {
                from = -(n - 1);
                step /= 2;
            }
        }
        for (int i = from; i <= to; ++i) {
            if (i == 0)
                continue;
            gp_Trsf t;
            t.SetRotation(ax, step * i);
            push(t);
        }
    } else if (kind == "path") {
        TopTools_ListOfShape edges;
        for (const Json& r : required(d, "path"))
            for (const TopoDS_Edge& e : edgesOf(ctx, r, "path"))
                edges.Append(e);
        BRepBuilderAPI_MakeWire mk;
        mk.Add(edges);
        if (!mk.IsDone())
            throw FeatureError("'path': the curves don't make one chain");
        BRepAdaptor_CompCurve c(mk.Wire());
        const double len = GCPnts_AbscissaPoint::Length(c);
        const int n = int(std::lround(ctx.number(required(d, "count"))));
        if (n < 2)
            throw FeatureError("'count' must be at least 2");
        double sp = d.contains("spacing") ? ctx.length(d["spacing"]) : len / (n - 1);
        if (stringOr(d, "distribution", "spacing") == "extent")
            sp /= (n - 1);
        const bool follow = stringOr(d, "orientation", "identical") == "path";
        gp_Pnt p0;
        gp_Vec t0;
        c.D1(c.FirstParameter(), p0, t0);
        for (int i = 1; i < n; ++i) {
            const double s = sp * i;
            if (s > len + 1e-7)
                throw FeatureError("'spacing': the pattern runs past the end of the path");
            GCPnts_AbscissaPoint ap(c, std::min(s, len), c.FirstParameter());
            gp_Pnt p;
            gp_Vec tv;
            c.D1(ap.Parameter(), p, tv);
            gp_Trsf t;
            if (follow && tv.Magnitude() > 1e-12 && t0.Magnitude() > 1e-12) {
                gp_Trsf r;
                const gp_Vec axis = t0.Crossed(tv);
                if (axis.Magnitude() > 1e-12)
                    r.SetRotation(gp_Ax1(p0, gp_Dir(axis)), t0.Angle(tv));
                gp_Trsf m;
                m.SetTranslation(gp_Vec(p0, p));
                t = m * r;
            } else {
                t.SetTranslation(gp_Vec(p0, p));
            }
            push(t);
        }
    } else {
        throw FeatureError("'kind' must be rectangular, circular or path");
    }
    if (trsfs.empty())
        throw FeatureError("'count': the pattern has no copies");
    applyCopies(ctx, d, trsfs, stringOr(d, "op", "new"));
}

// ---- Move / copy, scale

void buildMove(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string type = stringOr(d, "type", "translate");
    gp_Trsf t;
    auto L = [&](const char* k) { return d.contains(k) ? ctx.length(d[k]) : 0.0; };
    auto A = [&](const char* k) { return d.contains(k) ? ctx.angle(d[k]) : 0.0; };
    if (type == "translate") {
        t.SetTranslation(gp_Vec(L("x"), L("y"), L("z")));
    } else if (type == "rotate") {
        t.SetRotation(ctx.axis(required(d, "axis"), "axis"), A("angle"));
    } else if (type == "point_to_point") {
        t.SetTranslation(gp_Vec(ctx.point(required(d, "from_point"), "from_point"), ctx.point(required(d, "to_point"), "to_point")));
    } else if (type == "matrix") {
        const Json& m = required(d, "matrix");
        if (!m.is_array() || m.size() != 12)
            throw FeatureError("'matrix' must be 12 numbers, row by row");
        t.SetValues(m[0].get<double>(), m[1].get<double>(), m[2].get<double>(), m[3].get<double>(), m[4].get<double>(), m[5].get<double>(),
                    m[6].get<double>(), m[7].get<double>(), m[8].get<double>(), m[9].get<double>(), m[10].get<double>(), m[11].get<double>());
    } else if (type == "free") {
        const gp_Pnt c = d.contains("center") ? ctx.point(d["center"], "center") : gp_Pnt(0, 0, 0);
        gp_Trsf rx, ry, rz, tr;
        rx.SetRotation(gp_Ax1(c, gp_Dir(1, 0, 0)), A("rx"));
        ry.SetRotation(gp_Ax1(c, gp_Dir(0, 1, 0)), A("ry"));
        rz.SetRotation(gp_Ax1(c, gp_Dir(0, 0, 1)), A("rz"));
        tr.SetTranslation(gp_Vec(L("x"), L("y"), L("z")));
        t = tr * rz * ry * rx;
    } else {
        throw FeatureError("'type' must be translate, rotate, point_to_point, free or matrix");
    }
    const bool copy = d.value("copy", false);
    std::vector<Body> bodies;
    for (const Body* b : bodiesOf(ctx, d, "bodies"))
        bodies.push_back(*b);
    for (const Body& b : bodies) {
        if (copy) {
            const NamedShape c = transformed(b.named(), t, ctx.feature.id + ":1");
            ctx.addBody(c.shape, c.names);
        } else {
            ctx.setBody(b, moved(b.named(), t, ctx.feature.id));
        }
    }
}

void buildRemove(BuildContext& ctx)
{
    const std::vector<const Body*> bodies = bodiesOf(ctx, ctx.feature.data, "bodies");
    if (bodies.empty())
        throw FeatureError("'bodies': nothing to remove");
    std::vector<std::string> ids;
    for (const Body* b : bodies)
        ids.push_back(b->id);
    for (const std::string& id : ids)
        ctx.state.replaceBody(id, nullptr);
}

void buildScale(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const gp_Pnt c = d.contains("point") ? ctx.point(d["point"], "point") : gp_Pnt(0, 0, 0);
    std::vector<Body> bodies;
    for (const Body* b : bodiesOf(ctx, d, "bodies"))
        bodies.push_back(*b);
    for (const Body& b : bodies) {
        if (cc::kernel::isMeshShape(b.shape)) {
            double fx, fy, fz;
            if (d.contains("factors")) {
                const Json& f = d["factors"];
                if (!f.is_array() || f.size() != 3)
                    throw FeatureError("'factors' must be [x, y, z]");
                fx = ctx.number(f[0]), fy = ctx.number(f[1]), fz = ctx.number(f[2]);
            } else {
                fx = fy = fz = ctx.number(required(d, "factor"));
            }
            if (!(fx > 0 && fy > 0 && fz > 0))
                throw FeatureError("'factors' must be above 0");
            gp_GTrsf g;
            g.SetValue(1, 1, fx);
            g.SetValue(2, 2, fy);
            g.SetValue(3, 3, fz);
            g.SetTranslationPart(gp_XYZ(c.X() * (1 - fx), c.Y() * (1 - fy), c.Z() * (1 - fz)));
            ctx.setBody(b, {cc::kernel::transformMeshShape(b.shape, g), nullptr});
            continue;
        }
        if (d.contains("factors")) {
            const Json& f = d["factors"];
            if (!f.is_array() || f.size() != 3)
                throw FeatureError("'factors' must be [x, y, z]");
            const double fx = ctx.number(f[0]), fy = ctx.number(f[1]), fz = ctx.number(f[2]);
            if (!(fx > 0 && fy > 0 && fz > 0))
                throw FeatureError("'factors' must be above 0");
            gp_GTrsf g;
            g.SetValue(1, 1, fx);
            g.SetValue(2, 2, fy);
            g.SetValue(3, 3, fz);
            g.SetTranslationPart(gp_XYZ(c.X() * (1 - fx), c.Y() * (1 - fy), c.Z() * (1 - fz)));
            BRepBuilderAPI_GTransform mk(b.shape, g, true);
            if (!mk.IsDone())
                throw FeatureError("the scale failed in the kernel");
            TopTools_ListOfShape args;
            args.Append(b.shape);
            Handle(BRepTools_History) h = new BRepTools_History(args, mk);
            ctx.setBody(b, {mk.Shape(), propagateNames(mk.Shape(), {b.named()}, h, ctx.feature.id, "scale")});
        } else {
            const double f = ctx.number(required(d, "factor"));
            if (!(f > 0))
                throw FeatureError("'factor' must be above 0");
            gp_Trsf t;
            t.SetScale(c, f);
            ctx.setBody(b, moved(b.named(), t, ctx.feature.id));
        }
    }
}

// ---- Split, thicken, boundary fill

void buildSplitBody(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const NamedShape tool = toolShape(ctx, required(d, "tool"), "tool", sizeAround(ctx), "split");
    std::vector<Body> bodies;
    for (const Body* b : bodiesOf(ctx, d, "bodies"))
        bodies.push_back(*b);
    for (const Body& b : bodies) {
        BRepAlgoAPI_Splitter sp;
        TopTools_ListOfShape args, tools;
        args.Append(b.shape);
        tools.Append(tool.shape);
        sp.SetArguments(args);
        sp.SetTools(tools);
        sp.Build();
        if (!sp.IsDone() || sp.HasErrors())
            throw FeatureError("the split failed in the kernel");
        NamedShape r{sp.Shape(), propagateNames(sp.Shape(), {b.named(), tool}, sp.History(), ctx.feature.id, "split")};
        const auto solids = solidsOf(r.shape);
        if (solids.size() < 2)
            ctx.warn("the tool doesn't split " + b.name);
        // Each side's new face also gets a side mark: pos / neg of the tool's normal.
        auto names = std::make_shared<FaceNames>(*r.names);
        gp_Dir n(0, 0, 1);
        gp_Pnt o;
        bool planar = false;
        for (TopExp_Explorer ex(tool.shape, TopAbs_FACE); ex.More() && !planar; ex.Next()) {
            BRepAdaptor_Surface a(TopoDS::Face(ex.Current()), false);
            if (a.GetType() == GeomAbs_Plane) {
                n = a.Plane().Axis().Direction();
                o = a.Plane().Location();
                planar = true;
            }
        }
        if (planar)
            for (const auto& s : solids) {
                GProp_GProps p;
                BRepGProp::VolumeProperties(s, p);
                const std::string side = gp_Vec(o, p.CentreOfMass()).Dot(gp_Vec(n)) >= 0 ? "pos" : "neg";
                for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next())
                    if (const auto* nm = names->find(ex.Current()))
                        if (nm->front() == ctx.feature.id + ":split")
                            names->add(ex.Current(), ctx.feature.id + ":split." + side);
            }
        replaceWithSolids(ctx, b, {r.shape, names}, "split", true);
    }
}

void buildThicken(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double t = ctx.length(required(d, "thickness"));
    const bool sym = stringOr(d, "direction", "one") == "symmetric";
    const double off = (d.value("flip", false) ? -1.0 : 1.0) * (sym ? t / 2 : t);
    BRepBuilderAPI_Sewing sew(1e-6);
    std::vector<NamedShape> inputs;
    for (const auto& h : ctx.resolve(required(d, "faces"), "faces")) {
        for (int f : h.topo)
            sew.Add(h.body->topology()->faces(f + 1));
        inputs.push_back(h.body->named());
    }
    sew.Perform();
    TopoDS_Shape sheet = sew.SewedShape();
    BRepOffsetAPI_MakeThickSolid mk;
    if (sym) {
        // A symmetric thicken: thicken both ways and join.
        BRepOffsetAPI_MakeThickSolid a, b;
        a.MakeThickSolidBySimple(sheet, off);
        b.MakeThickSolidBySimple(sheet, -off);
        if (!a.IsDone() || !b.IsDone())
            throw FeatureError("the thicken failed in the kernel (too thick for the faces' curvature?)");
        auto na = std::make_shared<FaceNames>(), nb = std::make_shared<FaceNames>();
        for (TopExp_Explorer ex(a.Shape(), TopAbs_FACE); ex.More(); ex.Next())
            na->add(ex.Current(), ctx.feature.id + ":thick");
        for (TopExp_Explorer ex(b.Shape(), TopAbs_FACE); ex.More(); ex.Next())
            nb->add(ex.Current(), ctx.feature.id + ":thick");
        const NamedShape both = booleanNamed(BoolOp::Fuse, {a.Shape(), na}, {{b.Shape(), nb}}, ctx.feature.id);
        applyTool(ctx, both, stringOr(d, "op", "new"), d);
        return;
    }
    mk.MakeThickSolidBySimple(sheet, off);
    if (!mk.IsDone())
        throw FeatureError("the thicken failed in the kernel (too thick for the faces' curvature?)");
    TopTools_ListOfShape args;
    args.Append(sheet);
    Handle(BRepTools_History) h = new BRepTools_History(args, mk);
    auto names = std::make_shared<FaceNames>();
    TopTools_IndexedMapOfShape sheetFaces;
    TopExp::MapShapes(sheet, TopAbs_FACE, sheetFaces);
    // The faces at the start keep the source faces' names under "<f>:start/", the offset ones "<f>:end/".
    int k = 0;
    for (TopExp_Explorer ex(mk.Shape(), TopAbs_FACE); ex.More(); ex.Next(), ++k) {
        bool named = false;
        for (int i = 1; i <= sheetFaces.Extent() && !named; ++i) {
            if (ex.Current().IsSame(sheetFaces(i))) {
                names->add(ex.Current(), ctx.feature.id + ":start." + std::to_string(i - 1));
                named = true;
            }
            for (const TopoDS_Shape& m : h->Modified(sheetFaces(i)))
                if (!named && m.IsSame(ex.Current())) {
                    names->add(ex.Current(), ctx.feature.id + ":end." + std::to_string(i - 1));
                    named = true;
                }
        }
        if (!named)
            names->add(ex.Current(), ctx.feature.id + ":side." + std::to_string(k));
    }
    applyTool(ctx, {mk.Shape(), names}, stringOr(d, "op", "new"), d);
}

void buildBoundaryFill(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double size = sizeAround(ctx);
    BOPAlgo_MakerVolume mv;
    TopTools_ListOfShape args;
    std::vector<NamedShape> inputs;
    int k = 0;
    for (const Json& t : required(d, "tools")) {
        const NamedShape s = toolShape(ctx, t, "tools", size, "tool" + std::to_string(k++));
        args.Append(s.shape);
        inputs.push_back(s);
    }
    mv.SetArguments(args);
    mv.SetIntersect(true);
    mv.Perform();
    if (mv.HasErrors())
        throw FeatureError("the boundary fill failed in the kernel");
    const TopoDS_Shape cells = mv.Shape();
    const FaceNamesPtr names = propagateNames(cells, inputs, mv.History(), ctx.feature.id, "fill");
    std::vector<TopoDS_Shape> chosen;
    const Json& want = d.contains("cells") ? d["cells"] : Json("all");
    for (TopExp_Explorer ex(cells, TopAbs_SOLID); ex.More(); ex.Next()) {
        if (want.is_string()) {
            chosen.push_back(ex.Current());
            continue;
        }
        for (const Json& p : want) {
            BRepClass3d_SolidClassifier cls(ex.Current(), ctx.point(p, "cells"), 1e-7);
            if (cls.State() == TopAbs_IN) {
                chosen.push_back(ex.Current());
                break;
            }
        }
    }
    if (chosen.empty())
        throw FeatureError("'cells': no closed cell there (the tools must enclose a volume)");
    BRep_Builder bb;
    TopoDS_Compound c;
    bb.MakeCompound(c);
    for (const auto& s : chosen)
        bb.Add(c, s);
    const NamedShape tool = chosen.size() == 1 ? NamedShape{chosen[0], names} : fuseAllNamed([&] {
        std::vector<NamedShape> v;
        for (const auto& s : chosen)
            v.push_back({s, names});
        return v;
    }(), ctx.feature.id);
    applyTool(ctx, tool, stringOr(d, "op", "new"), d);
}

// ---- Registration helpers

std::vector<std::string> featureRefs(const Json& d)
{
    std::vector<std::string> refs;
    if (d.contains("feature") && d["feature"].is_string()) refs.push_back(d["feature"].get<std::string>());
    if (d.contains("source") && d["source"].is_object() && d["source"].contains("sketch")) refs.push_back(d["source"]["sketch"].get<std::string>());
    for (const char* k : {"features"})
        for (const Json& f : d.value(k, Json::array()))
            if (f.is_string())
                refs.push_back(f.get<std::string>());
    for (const char* k : {"plane", "plane2", "axis", "direction", "direction2", "point", "center", "anchor"})
        if (d.contains(k)) {
            const Json& v = d[k];
            if (v.is_string()) {
                const std::string s = v.get<std::string>();
                static const std::set<std::string> words = {"XY", "XZ", "YZ", "X", "Y", "Z", "O", "inside", "outside",
                                                            "one", "symmetric", "two"};
                if (!words.count(s) && s.find('.') == std::string::npos)   // body ids ("f3.b0") aren't features
                    refs.push_back(s);
            } else if (v.is_object() && v.contains("sketch") && v["sketch"].is_string()) {
                refs.push_back(v["sketch"].get<std::string>());
            }
        }
    for (const char* key : {"path", "points"})
        for (const Json& p : d.value(key, Json::array()))
            if (p.is_object() && p.contains("sketch") && p["sketch"].is_string())
                refs.push_back(p["sketch"].get<std::string>());
    return refs;
}

FeatureType simple(const char* type, const char* prefix, void (*build)(BuildContext&),
                   std::vector<DimensionField> dims, std::vector<std::string> required = {})
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.dimensions = std::move(dims);
    t.validate = [required, type = std::string(type)](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError(type + " data must be an object");
        for (const auto& k : required)
            if (!d.contains(k))
                throw FeatureError("missing '" + k + "'");
    };
    t.references = featureRefs;
    const auto dimsCopy = t.dimensions;
    t.expressions = [dimsCopy](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dimsCopy)
            if (d.contains(dim.key) && !d[dim.key].is_null())
                visit(d[dim.key], dim.unit);
        for (const char* k : {"factors", "point", "from_point", "to_point", "center", "direction", "direction2"})
            if (d.contains(k) && d[k].is_array() && d[k].size() == 3)
                for (Json& v : d[k])
                    visit(v, std::string(k) == "factors" || std::string(k).rfind("direction", 0) == 0
                                 ? UnitKind::Unitless : UnitKind::Length);
        for (const char* key : {"positions", "instances"})
            if (d.contains(key) && d[key].is_array())
                for (Json& row : d[key]) {
                    if (row.is_array()) for (Json& v : row) visit(v, UnitKind::Length);
                    else if (row.is_object()) {
                        if (row.contains("offset")) for (Json& v : row["offset"]) visit(v, UnitKind::Length);
                        if (row.contains("dimensions")) for (Json& v : row["dimensions"]) visit(v, UnitKind::Length);
                    }
                }
        if (d.contains("cells") && d["cells"].is_array())
            for (Json& p : d["cells"])
                if (p.is_array())
                    for (Json& v : p)
                        visit(v, UnitKind::Length);
    };
    t.build = build;
    return t;
}

} // namespace

FeatureType makeShellType()
{
    return simple("shell", "Shell", buildShell, {{"thickness", UnitKind::Length}}, {"thickness"});
}
FeatureType makeCombineType()
{
    return simple("combine", "Combine", buildCombine, {}, {"target", "tools"});
}
FeatureType makeMirrorType()
{
    return simple("mirror", "Mirror", buildMirror, {}, {"plane"});
}
FeatureType makePatternType()
{
    return simple("pattern", "Pattern", buildPattern,
                  {{"count", UnitKind::Unitless}, {"spacing", UnitKind::Length}, {"count2", UnitKind::Unitless},
                   {"spacing2", UnitKind::Length}, {"angle", UnitKind::Angle}, {"margin", UnitKind::Length}});
}
FeatureType makeMoveType()
{
    return simple("move", "Move", buildMove,
                  {{"x", UnitKind::Length}, {"y", UnitKind::Length}, {"z", UnitKind::Length}, {"rx", UnitKind::Angle},
                   {"ry", UnitKind::Angle}, {"rz", UnitKind::Angle}, {"angle", UnitKind::Angle}},
                  {"bodies"});
}
FeatureType makeRemoveType()
{
    return simple("remove", "Remove", buildRemove, {}, {"bodies"});
}
FeatureType makeScaleType()
{
    return simple("scale", "Scale", buildScale, {{"factor", UnitKind::Unitless}}, {"bodies"});
}
FeatureType makeSplitBodyType()
{
    return simple("split_body", "Split Body", buildSplitBody, {}, {"bodies", "tool"});
}
FeatureType makeThickenType()
{
    return simple("thicken", "Thicken", buildThicken, {{"thickness", UnitKind::Length}}, {"faces", "thickness"});
}
FeatureType makeBoundaryFillType()
{
    return simple("boundary_fill", "Boundary Fill", buildBoundaryFill, {}, {"tools"});
}

} // namespace cc::doc::features
