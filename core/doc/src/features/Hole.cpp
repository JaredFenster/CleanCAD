// Hole and thread.
//
// Hole:
//   {"sketch": <sketch>, "points": [<point id>, ...] | "all",   // placement: sketch points (all: the
//                                                                // sketch's lone points); or
//    "face": <face ref>, "at": [[x, y, z], ...],                 // points (projected) on a face
//    "references": [{"edge": <edge ref>, "distance": <length>},  // (a flat face, one place) held at these distances
//                   ...],                                        //   from up to two straight edges (SolidCraft's
//                                                                //   reference edges): "at" moved in the face's plane,
//                                                                //   square to each edge's line, staying on the side of
//                                                                //   it "at" is; the distances are dimensions
//    "type": "simple" | "counterbore" | "countersink",
//    "tap": "simple" | "clearance" | "tapped",
//    "size": "M6",                                               // clearance / tapped (ISO metric)
//    "fit": "close" | "normal" | "loose",                        // clearance fit (ISO 273)
//    "diameter": <length>,                                       // simple (or override)
//    "extent": "distance" | "all" | "next" | "to",
//    "depth": <length>, "to": <face, vertex, point or plane>,  // distance or depth target
//    "tip": "angle" | "flat", "tip_angle": <angle> (118 deg),
//    "cbore_diameter", "cbore_depth", "csink_diameter", "csink_angle" (90 deg),
//    "thread_depth": <length> (tapped; default the whole hole), "modeled": false,
//    "flip": false,                                               // default: against the sketch normal
//    "bodies": [...]}
//
// Thread (on cylindrical faces):
//   {"faces": [<face ref>, ...], "size": "M8" | null, "pitch": <length>,   // size: ISO coarse
//    "length": <length> | null (the whole face), "offset": <length>,
//    "modeled": false, "right_handed": true,
//    "resize": false}   // true (new threads): the face first goes to the size's minor diameter (a hole) or major (a bolt), Fusion's
// Apart from that resize, a cosmetic thread changes no geometry: it's recorded (d.info()["threads"]) and the view draws the face as threaded (ThreadFace, render/shaders/thread.frag).
// A modelled one cuts the ISO 68-1 profile: flat crests and roots, 60 degree flanks, its minor and major diameters those of the size. It runs out through an
// open end of the face; where it stops against material or part way along, the groove rises out of the surface over half a turn.
//
// Hole faces are named "<f>:wall.<k>", "<f>:tip.<k>", "<f>:cbore.<k>", "<f>:cbore_floor.<k>",
// "<f>:csink.<k>" (k: the sketch point id, or the index of the point on the face).

#include "Extent.h"

#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include "StandardParts.h"

#include "cc/doc/Definition.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <Geom2d_Line.hxx>
#include <GeomLProp_SLProps.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <ShapeAnalysis_Surface.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Lin2d.hxx>
#include <gp_Pln.hxx>

#include <cmath>
#include <map>
#include <optional>
#include <tuple>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

struct MetricSize {
    double d, pitch, close, normal, loose, cboreD, cboreH;
};

// ISO 261 coarse pitches, ISO 273 clearances, ISO 4762 counterbores.
const std::map<std::string, MetricSize>& metric()
{
    static const std::map<std::string, MetricSize> m = {
        {"M1.6", {1.6, 0.35, 1.7, 1.8, 2.0, 3.3, 1.8}}, {"M2", {2, 0.4, 2.2, 2.4, 2.6, 4.3, 2.3}},
        {"M2.5", {2.5, 0.45, 2.7, 2.9, 3.1, 5.0, 2.8}}, {"M3", {3, 0.5, 3.2, 3.4, 3.6, 6.5, 3.4}},
        {"M4", {4, 0.7, 4.3, 4.5, 4.8, 8.0, 4.4}},      {"M5", {5, 0.8, 5.3, 5.5, 5.8, 10.0, 5.4}},
        {"M6", {6, 1.0, 6.4, 6.6, 7.0, 11.0, 6.4}},     {"M8", {8, 1.25, 8.4, 9.0, 10.0, 15.0, 8.6}},
        {"M10", {10, 1.5, 10.5, 11.0, 12.0, 18.0, 10.6}}, {"M12", {12, 1.75, 13.0, 13.5, 14.5, 20.0, 12.6}},
        {"M14", {14, 2.0, 15.0, 15.5, 16.5, 24.0, 14.6}}, {"M16", {16, 2.0, 17.0, 17.5, 18.5, 26.0, 16.6}},
        {"M20", {20, 2.5, 21.0, 22.0, 24.0, 33.0, 20.6}}, {"M24", {24, 3.0, 25.0, 26.0, 28.0, 40.0, 24.8}},
        {"M30", {30, 3.5, 31.0, 33.0, 35.0, 48.0, 30.8}},
    };
    return m;
}

const MetricSize& sizeOf(const std::string& size)
{
    auto it = metric().find(size);
    if (it == metric().end()) {
        std::string list;
        for (const auto& [k, v] : metric())
            list += (list.empty() ? "" : ", ") + k;
        throw FeatureError("'size': no ISO metric size '" + size + "' (" + list + ")");
    }
    return it->second;
}

struct Placement {
    gp_Pnt at;
    gp_Dir dir;        // into the material
    std::string key;   // for names
};

std::vector<Placement> placements(BuildContext& ctx, const Json& d)
{
    std::vector<Placement> out;
    const bool flip = d.value("flip", false);
    // A standard part's cut: where the part is, into the material under its plane.
    if (d.contains("_part_frame")) {
        const Json& f = d["_part_frame"];
        const gp_Pnt at(f[0].get<double>(), f[1].get<double>(), f[2].get<double>());
        const gp_Dir n(f[3].get<double>(), f[4].get<double>(), f[5].get<double>());
        out.push_back({at, flip ? n : n.Reversed(), "0"});
        return out;
    }
    if (d.contains("sketch")) {
        const std::string name = d["sketch"].get<std::string>();
        FeaturePtr f = ctx.def.sketchFeature(name);
        auto it = f ? ctx.state.sketches.find(f->id) : ctx.state.sketches.end();
        if (it == ctx.state.sketches.end())
            throw FeatureError("'sketch': '" + name + "' is not built before this hole");
        const SketchGeometry& g = *it->second;
        const auto& sk = *g.solved;
        std::vector<std::string> ids;
        if (!d.contains("points") || (d["points"].is_string() && d["points"] == "all")) {
            // The lone points: not an end, centre or pole of any curve.
            std::set<std::string> used;
            for (const auto& c : sk.curves) {
                for (const std::string* p : {&c.a, &c.b, &c.center, &c.apex})
                    if (!p->empty())
                        used.insert(*p);
                for (const auto& p : c.poles)
                    used.insert(p);
            }
            for (const auto& p : sk.points)
                if (!sk.isBuiltin(p.id) && !used.count(p.id))
                    ids.push_back(p.id);
            if (ids.empty())
                throw FeatureError("'points': the sketch has no points of its own (draw points for the holes; one on the sketch's origin is the origin: pick it, or give points=[\"O\"])");
        } else {
            for (const Json& p : d["points"])
                ids.push_back(p.get<std::string>());
        }
        gp_Dir n = g.frame.Direction();
        if (!flip)
            n.Reverse();
        for (const auto& id : ids) {
            const cc::sketch::Point* p = sk.point(id);
            if (!p)
                throw FeatureError("'points': no point '" + id + "' in " + name);
            const gp_Pnt w = g.frame.Location().Translated(gp_Vec(g.frame.XDirection()) * p->x +
                                                           gp_Vec(g.frame.YDirection()) * p->y);
            out.push_back({w, n, id});
        }
        return out;
    }
    const auto hits = ctx.resolve(required(d, "face"), "face");
    if (hits.empty() || hits[0].kind != RefKind::Face)
        throw FeatureError("'face' must be a face");
    const TopoDS_Face face = TopoDS::Face(hits[0].body->topology()->faces(hits[0].topo[0] + 1));
    Handle(Geom_Surface) s = BRep_Tool::Surface(face);
    ShapeAnalysis_Surface sas(s);
    // Reference edges: the one place moved to its distances from them.
    std::optional<gp_Pnt> referenced;
    if (d.contains("references") && d["references"].is_array() && !d["references"].empty()) {
        const Json& at = required(d, "at");
        if (at.size() != 1)
            throw FeatureError("'references': reference edges place one hole: pick one place on the face");
        BRepAdaptor_Surface sa(face, false);
        if (sa.GetType() != GeomAbs_Plane)
            throw FeatureError("'references': reference edges need a flat face");
        const gp_Pln pln = sa.Plane();
        std::vector<std::pair<gp_Pnt, gp_Dir>> lines;
        std::vector<double> distances;
        for (const Json& r : d["references"]) {
            const auto eh = ctx.resolve(r.at("edge"), "references");
            if (eh.empty() || eh[0].kind != RefKind::Edge || eh[0].topo.empty())
                continue;   // (lost: warned; the place isn't held to it)
            BRepAdaptor_Curve cu(TopoDS::Edge(eh[0].body->topology()->edges(eh[0].topo[0] + 1)));
            if (cu.GetType() != GeomAbs_Line)
                throw FeatureError("'references': a reference edge must be straight");
            lines.emplace_back(cu.Line().Location(), cu.Line().Direction());
            distances.push_back(ctx.length(r.at("distance")));
        }
        if (!lines.empty()) {
            gp_Pnt place;
            std::string why;
            if (!holeReferencePlace(ctx.point(at[0], "at"), pln.Location(), pln.Axis().Direction(), lines, distances, place, &why))
                throw FeatureError("'references': " + why);
            BRepClass_FaceClassifier inside(face, place, 1e-6);
            if (inside.State() == TopAbs_OUT)
                throw FeatureError("'references': at these distances the hole is off its face");
            referenced = place;
        }
    }
    int k = 0;
    for (const Json& a : required(d, "at")) {
        const gp_Pnt q = referenced ? *referenced : ctx.point(a, "at");
        const gp_Pnt2d uv = sas.ValueOfUV(q, 1e-7);
        GeomLProp_SLProps props(s, uv.X(), uv.Y(), 1, 1e-9);
        gp_Dir n = props.Normal();
        if (face.Orientation() == TopAbs_REVERSED)
            n.Reverse();
        if (!flip)
            n.Reverse();
        out.push_back({props.Value(), n, std::to_string(k++)});
    }
    return out;
}

// The hole's tool: a half-section revolved about the axis, faces named by their part.
NamedShape holeTool(const Placement& pl, const std::vector<std::pair<std::array<double, 2>, std::string>>& profile,
                    const std::string& fid)
{
    // profile: (r, s) points from the axis at the top round to the axis at the bottom; each point's
    // name is the face made by the segment that starts there.
    gp_Vec x = gp_Vec(pl.dir).Crossed(gp_Vec(0, 0, 1));
    if (x.Magnitude() < 1e-9)
        x = gp_Vec(pl.dir).Crossed(gp_Vec(1, 0, 0));
    x.Normalize();
    auto P = [&](const std::array<double, 2>& rs) {
        return pl.at.Translated(x * rs[0] + gp_Vec(pl.dir) * rs[1]);
    };
    BRepBuilderAPI_MakeWire wire;
    std::vector<std::pair<TopoDS_Edge, std::string>> edges;
    for (size_t i = 0; i < profile.size(); ++i) {
        const gp_Pnt a = P(profile[i].first), b = P(profile[(i + 1) % profile.size()].first);
        if (a.Distance(b) < 1e-9)
            continue;
        const TopoDS_Edge e = BRepBuilderAPI_MakeEdge(a, b).Edge();
        wire.Add(e);
        edges.emplace_back(wire.Edge(), profile[i].second);
    }
    if (!wire.IsDone())
        throw FeatureError("the hole's profile is broken (check its sizes)");
    BRepBuilderAPI_MakeFace face(wire.Wire(), true);
    if (!face.IsDone())
        throw FeatureError("the hole's profile is broken (check its sizes)");
    BRepPrimAPI_MakeRevol rev(face.Face(), gp_Ax1(pl.at, pl.dir), 2 * kPi, true);
    if (!rev.IsDone())
        throw FeatureError("the hole couldn't be made in the kernel");
    auto names = std::make_shared<FaceNames>();
    // Map each profile edge (as it is in the face) to its generated face.
    for (TopExp_Explorer ex(face.Face(), TopAbs_EDGE); ex.More(); ex.Next())
        for (const auto& [e, n] : edges)
            if (e.IsSame(ex.Current()))
                for (const TopoDS_Shape& g : rev.Generated(ex.Current()))
                    if (g.ShapeType() == TopAbs_FACE)
                        names->add(g, fid + ":" + n + "." + pl.key);
    return {rev.Shape(), names};
}

// A modelled thread on a cylinder of radius r: the groove from z0 to z1 along `axis`, whose root is at radius `root`.
struct ThreadCut {
    double r = 0, root = 0, pitch = 0, z0 = 0, z1 = 0;
    bool openStart = false, openEnd = false;   // goes on out through the end of the face
    bool internal = false, rightHanded = true;
};

// The tool for it: the profile swept along the helix, with what it needs at each end.
TopoDS_Shape threadTool(const gp_Ax3& axis, const ThreadCut& c)
{
    const double P = c.pitch;
    const double air = c.internal ? -1.0 : 1.0;      // from the surface into the air, radially
    const double t30 = std::tan(kPi / 6);
    const double half = (c.internal ? 0.0625 : 0.125) * P;   // half of the flat at the root: ISO's P/8 at a nut's major diameter, P/4 at a bolt's minor
    const double e = 0.05 * P;                       // past the surface, for a clean cut (the tool mustn't meet itself: its width stays below P)
    const double outer = c.r + air * e;
    // A face bigger than the size (or a hole smaller): as deep as the groove can go without running into the turn beside it.
    const double deepest = (0.47 * P - half) / t30;
    const double root = std::abs(outer - c.root) > deepest ? outer - air * deepest : c.root;
    const double halfAtSurface = half + std::abs(c.r - root) * t30;
    const double sense = c.rightHanded ? 1.0 : -1.0;
    const gp_Pnt o = axis.Location();
    const gp_Vec xr(axis.XDirection()), yr(axis.YDirection()), zr(axis.Direction());

    const auto section = [&](double z, double atRoot, double atOuter, double flat) {
        const double th = sense * 2 * kPi * z / P;
        const gp_Vec radial = xr * std::cos(th) + yr * std::sin(th);
        const double w = flat + std::abs(atOuter - atRoot) * t30;
        const auto at = [&](double rho, double along) { return o.Translated(radial * rho + zr * along); };
        return BRepBuilderAPI_MakePolygon(at(atOuter, z - w), at(atRoot, z - flat), at(atRoot, z + flat), at(atOuter, z + w), true).Wire();
    };

    // Where the groove's middle runs. An open end: well past it. Otherwise it stops inside the length, the run-out's turn included.
    const double runout = 0.5 * P;
    const double margin = 0.25 * P;
    double lo = c.openStart ? c.z0 - 1.5 * P : c.z0 + margin + runout;
    double hi = c.openEnd ? c.z1 + 1.5 * P : c.z1 - margin - runout;
    bool tailLo = !c.openStart, tailHi = !c.openEnd;
    if (hi - lo < 0.5 * P) {
        // Too short for a run-out: the groove's full width within it, ending square.
        tailLo = tailHi = false;
        lo = c.openStart ? lo : c.z0 + halfAtSurface;
        hi = c.openEnd ? hi : c.z1 - halfAtSurface;
        if (hi - lo < 0.1 * P)
            throw FeatureError("'length': too short for a thread of this pitch");
    }

    Handle(Geom_CylindricalSurface) cyl = new Geom_CylindricalSurface(axis, c.r);
    const gp_Dir2d dir(sense * 2 * kPi, P);
    Handle(Geom2d_Line) line = new Geom2d_Line(gp_Pnt2d(sense * 2 * kPi * lo / P, lo), dir);
    // In half turns: a surface going round and round is what a boolean does worst, and what approximates worst.
    const double along = std::hypot(2 * kPi, P) * (hi - lo) / P;
    const int pieces = std::max(1, int(std::ceil((hi - lo) / P * 2)));
    BRepBuilderAPI_MakeWire spine;
    TopoDS_Edge firstEdge;
    for (int k = 0; k < pieces; ++k) {
        TopoDS_Edge piece = BRepBuilderAPI_MakeEdge(line, cyl, along * k / pieces, along * (k + 1) / pieces).Edge();
        BRepLib::BuildCurves3d(piece, 1e-6);
        spine.Add(piece);
        if (k == 0)
            firstEdge = spine.Edge();
    }
    BRepOffsetAPI_MakePipeShell pipe(spine.Wire());
    pipe.SetMode(axis.Direction());   // the profile stays in the plane through the axis
    // Located on the spine by its first vertex: left to itself it seats the profile on whichever turn it finds nearest.
    TopoDS_Vertex spineStart, spineEnd;
    TopExp::Vertices(firstEdge, spineStart, spineEnd, true);
    pipe.Add(section(lo, root, outer, half), spineStart);
    pipe.Build();
    if (!pipe.IsDone() || !pipe.MakeSolid())
        throw FeatureError("the thread's helix couldn't be swept");
    TopoDS_Shape tool = pipe.Shape();
    // Which side's its inside depends on how the profile happens to run against the helix; a boolean takes it at its word.
    {
        TopoDS_Solid solid;
        for (TopExp_Explorer ex(tool, TopAbs_SOLID); ex.More() && solid.IsNull(); ex.Next())
            solid = TopoDS::Solid(ex.Current());
        if (!solid.IsNull() && BRepLib::OrientClosedSolid(solid))
            tool = solid;
    }

    // The run-outs, each from where the sweep ended: the root rising out through the surface as the groove narrows.
    const auto addTail = [&](const TopoDS_Shape& from, double z, double way) {
        try {
            BRepOffsetAPI_ThruSections loft(true, false, 1e-6);
            // (Made solid, the sweep's end is the face that caps it.)
            TopExp_Explorer endWire(from, TopAbs_WIRE);
            if (!endWire.More())
                return;
            loft.AddWire(TopoDS::Wire(endWire.Current()));
            const int n = 10;
            for (int k = 1; k <= n; ++k) {
                const double f = double(k) / n;
                const double atRoot = root + (c.r + air * e - root) * f;
                const double atOuter = outer + air * e * f;
                loft.AddWire(section(z + way * runout * f, atRoot, atOuter, half + (0.03 * P - half) * f));
            }
            loft.Build();
            if (!loft.IsDone() || loft.Shape().IsNull())
                return;
            BRepAlgoAPI_Fuse fuse;
            TopTools_ListOfShape args, tools;
            args.Append(tool);
            tools.Append(loft.Shape());
            fuse.SetArguments(args);
            fuse.SetTools(tools);
            fuse.SetFuzzyValue(1e-4);
            fuse.Build();
            if (fuse.HasErrors() || fuse.Shape().IsNull())
                return;
            int solids = 0;
            for (TopExp_Explorer ex(fuse.Shape(), TopAbs_SOLID); ex.More(); ex.Next())
                ++solids;
            GProp_GProps was, now;
            BRepGProp::VolumeProperties(tool, was);
            BRepGProp::VolumeProperties(fuse.Shape(), now);
            if (solids == 1 && now.Mass() > was.Mass())
                tool = fuse.Shape();
        } catch (const Standard_Failure&) {
            // It ends square instead.
        }
    };
    if (tailHi)
        addTail(pipe.LastShape(), hi, 1);
    if (tailLo)
        addTail(pipe.FirstShape(), lo, -1);
    return tool;
}

// Is there nothing past this end of the thread for the groove to run into? z: the end, along the axis; way: which way is out.
bool openEnd(const Body& body, const gp_Ax3& axis, double z, double way, double r, bool internal, double pitch)
{
    const double out = 0.25 * pitch;
    const double rho = r + (internal ? -out : out);
    BRepClass3d_SolidClassifier inside(body.shape);
    const gp_Vec xr(axis.XDirection()), yr(axis.YDirection()), zr(axis.Direction());
    for (int k = 0; k < 4; ++k) {
        const double th = kPi / 4 + k * kPi / 2;
        inside.Perform(axis.Location().Translated((xr * std::cos(th) + yr * std::sin(th)) * rho + zr * (z + way * out)), 1e-7);
        if (inside.State() == TopAbs_IN)
            return false;
    }
    return true;
}

// Cylindrical face geometry: axis frame at the face's start, radius, extent along the axis.
void cylinderOf(const TopoDS_Face& f, gp_Ax3& frame, double& r, double& len, bool& internal)
{
    BRepAdaptor_Surface s(f, false);
    if (s.GetType() != GeomAbs_Cylinder)
        throw FeatureError("'faces': a thread needs cylindrical faces");
    const gp_Cylinder cyl = s.Cylinder();
    r = cyl.Radius();
    double u0, u1, v0, v1;
    BRepTools::UVBounds(f, u0, u1, v0, v1);
    const gp_Ax3 pos = cyl.Position();
    frame = gp_Ax3(pos.Location().Translated(gp_Vec(pos.Direction()) * v0), pos.Direction(), pos.XDirection());
    len = v1 - v0;
    // A hole's wall faces the axis: its outward normal points inward.
    GeomLProp_SLProps props(BRep_Tool::Surface(f), 0.5 * (u0 + u1), 0.5 * (v0 + v1), 1, 1e-9);
    gp_Dir n = props.Normal();
    if (f.Orientation() == TopAbs_REVERSED)
        n.Reverse();
    const gp_Vec radial(cyl.Location(), props.Value());
    const gp_Vec radialPerp = radial - gp_Vec(pos.Direction()) * radial.Dot(gp_Vec(pos.Direction()));
    internal = gp_Vec(n).Dot(radialPerp) < 0;
}

// Records cosmetic threads on the named faces of the bodies: from their end nearest `from` along `into`.
void recordThread(BuildContext& ctx, const std::string& faceName, const std::string& designation, double dia,
                  double pitch, double length, bool internal, bool rh, const gp_Dir& into)
{
    for (const auto& b : ctx.state.bodies) {
        const auto t = b->topology();
        for (int i = 0; i < int(t->faceNames.size()); ++i)
            for (const auto& n : t->faceNames[size_t(i)])
                if (n == faceName) {
                    gp_Ax3 frame;
                    double r, len;
                    bool in;
                    cylinderOf(TopoDS::Face(t->faces(i + 1)), frame, r, len, in);
                    CosmeticThread th;
                    th.feature = ctx.feature.id;
                    th.face = makeReference(*b, RefKind::Face, i);
                    th.designation = designation;
                    th.diameter = dia;
                    th.pitch = pitch;
                    th.length = std::min(length, len);
                    th.fromEnd = gp_Vec(frame.Direction()).Dot(gp_Vec(into)) < 0;
                    th.internal = internal;
                    th.rightHanded = rh;
                    ctx.state.threads.push_back(std::move(th));
                }
    }
}

// The body holding a named cylinder face, and how far along `axis` the face runs.
const Body* wallRange(BuildContext& ctx, const std::string& faceName, const gp_Ax3& axis, double& z0, double& z1)
{
    const Body* found = nullptr;
    z0 = 1e300;
    z1 = -1e300;
    for (const auto& b : ctx.state.bodies) {
        const auto t = b->topology();
        for (int i = 0; i < int(t->faceNames.size()); ++i)
            for (const auto& n : t->faceNames[size_t(i)])
                if (n == faceName) {
                    gp_Ax3 frame;
                    double r, len;
                    bool in;
                    cylinderOf(TopoDS::Face(t->faces(i + 1)), frame, r, len, in);
                    const double a = gp_Vec(axis.Location(), frame.Location()).Dot(gp_Vec(axis.Direction()));
                    const double way = gp_Vec(frame.Direction()).Dot(gp_Vec(axis.Direction())) < 0 ? -1 : 1;
                    z0 = std::min({z0, a, a + way * len});
                    z1 = std::max({z1, a, a + way * len});
                    found = b.get();
                }
    }
    return found;
}

std::string fmt(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%g", v);
    return buf;
}

void buildHole(BuildContext& ctx)
{
    Json fromPart;
    if (ctx.feature.data.contains("part")) {
        // A standard part's cut (StandardParts.cpp): its sizes and place from the part as it is now.
        const std::string pid = ctx.feature.data["part"].get<std::string>();
        const FeaturePtr part = ctx.def.feature(pid);
        if (!part || part->type != "standard_part")
            throw FeatureError("'part': the standard part it cut this hole for is gone (delete the hole)");
        if (part->suppressed)
            return;   // (its part suppressed: no hole either)
        fromPart = standardPartHole(ctx, part->data, part->id);
        if (fromPart.is_null())
            return;   // (its cut taken off)
        gp_Ax3 frame = standardPartFrame(ctx, part->data);
        // Where the part's occurrence stands now, relative to this hole's component (followPartCut, as the regeneration
        // builds it): moved, driven or a drag captured, the hole goes with it.
        if (ctx.feature.data.contains("_placement"))
            frame.Transform(contextTrsf(ctx.feature.data["_placement"]));
        const gp_Pnt o = frame.Location();
        const gp_Dir n = frame.Direction();
        fromPart["_part_frame"] = {o.X(), o.Y(), o.Z(), n.X(), n.Y(), n.Z()};
        if (fromPart["bodies"].empty()) {
            ctx.warn("nothing to cut: no other body in this component");
            return;
        }
    }
    const Json& d = fromPart.is_null() ? ctx.feature.data : fromPart;
    const std::string type = stringOr(d, "type", "simple"), tap = stringOr(d, "tap", "simple");
    const MetricSize* ms = d.contains("size") && d["size"].is_string() ? &sizeOf(d["size"].get<std::string>()) : nullptr;
    double dia = 0;
    if (d.contains("diameter"))
        dia = ctx.length(d["diameter"]);
    else if (ms && tap == "tapped")
        dia = ms->d - ms->pitch;   // the tap drill
    else if (ms && tap == "clearance") {
        const std::string fit = stringOr(d, "fit", "normal");
        dia = fit == "close" ? ms->close : fit == "loose" ? ms->loose : ms->normal;
    } else if (ms)
        dia = ms->d;
    if (!(dia > 0))
        throw FeatureError("'diameter': give one (or a 'size')");
    const double R = dia / 2;

    std::vector<const Body*> targets = participants(ctx, d);
    const auto pls = placements(ctx, d);
    const std::string extent = stringOr(d, "extent", "distance");
    // Include the start plane. A sketch may be well outside the participating solids.
    Bnd_Box bounds;
    for (const auto& pl : pls)
        bounds.Add(pl.at);
    for (const Body* b : targets)
        BRepBndLib::Add(b->shape, bounds);
    const double big = 2 * std::sqrt(bounds.SquareExtent()) + 10;
    const double depth = extent == "distance" ? ctx.length(required(d, "depth")) : big;
    if (!(depth > 0))
        throw FeatureError("'depth' must be above 0");
    // Bounded holes end exactly at the selected surface or the first exit, without a tip beyond it.
    const bool angled = (extent == "distance" || extent == "all") && stringOr(d, "tip", "angle") == "angle";
    const double tipAngle = d.contains("tip_angle") ? ctx.angle(d["tip_angle"]) : 118 * kPi / 180;
    const double tipH = angled ? R / std::tan(tipAngle / 2) : 0;

    std::vector<std::pair<std::array<double, 2>, std::string>> prof;   // (r, s) and the face from it
    prof.push_back({{0, 0}, "top"});
    if (type == "counterbore") {
        const double cd = d.contains("cbore_diameter") ? ctx.length(d["cbore_diameter"]) : ms ? ms->cboreD : 2 * dia;
        const double ch = d.contains("cbore_depth") ? ctx.length(d["cbore_depth"]) : ms ? ms->cboreH : dia;
        if (cd <= dia || ch <= 0 || ch >= depth)
            throw FeatureError("'cbore_diameter' / 'cbore_depth': the counterbore must be wider than the hole and shallower");
        prof.push_back({{cd / 2, 0}, "cbore"});
        prof.push_back({{cd / 2, ch}, "cbore_floor"});
        prof.push_back({{R, ch}, "wall"});
    } else if (type == "countersink") {
        const double sd = d.contains("csink_diameter") ? ctx.length(d["csink_diameter"]) : ms ? 2 * ms->d : 2 * dia;
        const double sa = d.contains("csink_angle") ? ctx.angle(d["csink_angle"]) : kPi / 2;
        const double sh = (sd / 2 - R) / std::tan(sa / 2);
        if (sd <= dia || sh >= depth)
            throw FeatureError("'csink_diameter': the countersink must be wider than the hole and shallower");
        prof.push_back({{sd / 2, 0}, "csink"});
        prof.push_back({{R, sh}, "wall"});
    } else if (type == "simple") {
        prof.push_back({{R, 0}, "wall"});
    } else {
        throw FeatureError("'type' must be simple, counterbore or countersink");
    }
    prof.push_back({{R, depth}, angled ? "tip" : "floor"});
    if (angled)
        prof.push_back({{0, depth + tipH}, "axis"});
    else
        prof.push_back({{0, depth}, "axis"});

    std::vector<NamedShape> stops;
    if (extent == "next")
        for (const Body* b : targets)
            stops.push_back(b->named());
    std::vector<NamedShape> tools;
    for (const auto& pl : pls) {
        NamedShape drill = holeTool(pl, prof, ctx.feature.id);
        if (extent == "next" || extent == "to") {
            // Limit each placement before combining the tools. Two centres can encounter different
            // walls even on one body, and the same body can resume across a gap.
            if (extent == "to")
                stops = {holeDepthLimit(ctx, required(d, "to"), pl.at, pl.dir, big)};
            if (stops.empty())
                throw FeatureError("'extent': To Next needs a body in the drilling direction");
            const auto split = booleanNamed(BoolOp::Common, drill, stops, ctx.feature.id);
            const auto piece = firstPiece(split.shape, pl.at, gp_Vec(pl.dir));
            if (piece.IsNull())
                throw FeatureError("'extent': nothing in the way of this hole in the drilling direction");
            drill = {piece, split.names};
        }
        tools.push_back(drill);
    }
    const NamedShape tool = fuseAllNamed(tools, ctx.feature.id);
    applyTool(ctx, tool, "cut", d);

    if (tap == "tapped") {
        if (!ms)
            throw FeatureError("'size': a tapped hole needs a thread size");
        const double tlen = d.contains("thread_depth") ? ctx.length(d["thread_depth"]) : depth;
        const std::string designation = d["size"].get<std::string>() + "x" + fmt(ms->pitch);
        if (d.value("modeled", false)) {
            for (const auto& pl : pls) {
                gp_Vec x = gp_Vec(pl.dir).Crossed(gp_Vec(0, 0, 1));
                if (x.Magnitude() < 1e-9)
                    x = gp_Vec(pl.dir).Crossed(gp_Vec(1, 0, 0));
                const gp_Ax3 ax(pl.at, pl.dir, gp_Dir(x));
                // Along the wall as it came out: "through all" has no depth of its own to go by.
                double z0, z1;
                const Body* wall = wallRange(ctx, ctx.feature.id + ":wall." + pl.key, ax, z0, z1);
                if (!wall)
                    continue;
                ThreadCut cut;
                cut.r = R;
                cut.root = ms->d / 2;
                cut.pitch = ms->pitch;
                cut.z0 = z0;
                cut.z1 = std::min(z1, tlen);
                cut.internal = true;
                cut.rightHanded = d.value("right_handed", true);
                if (!(cut.root > cut.r))
                    throw FeatureError("'diameter': a hole this big has no material left for an " + designation + " thread");
                cut.openStart = openEnd(*wall, ax, cut.z0, -1, R, true, ms->pitch);
                cut.openEnd = cut.z1 >= z1 - 1e-6 && openEnd(*wall, ax, cut.z1, 1, R, true, ms->pitch);
                auto names = std::make_shared<FaceNames>();
                const TopoDS_Shape g = threadTool(ax, cut);
                for (TopExp_Explorer ex(g, TopAbs_FACE); ex.More(); ex.Next())
                    names->add(ex.Current(), ctx.feature.id + ":thread." + pl.key);
                applyTool(ctx, {g, names}, "cut", d);
            }
        } else {
            for (const auto& pl : pls)
                recordThread(ctx, ctx.feature.id + ":wall." + pl.key, designation, ms->d, ms->pitch,
                             std::min(tlen, depth), true, d.value("right_handed", true), pl.dir);
        }
    }
}

void buildThread(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const auto hits = ctx.resolve(required(d, "faces"), "faces");
    const bool rh = d.value("right_handed", true);
    const bool resize = d.value("resize", false);
    for (const auto& h : hits) {
        const Body body = *h.body;
        // Each face by its names once the body's been remade (resizing one renumbers the faces).
        std::vector<std::vector<std::string>> names;
        for (int fi : h.topo)
            names.push_back(body.topology()->faceNames[size_t(fi)]);
        // (Not resizing: the faces as the body had them, as before.)
        const auto locate = [&](size_t k) -> std::pair<const Body*, int> {
            if (!resize)
                return {&body, h.topo[k]};
            const Body* now = ctx.state.body(body.id);
            if (now && now->shape.IsSame(body.shape))
                return {now, h.topo[k]};
            if (now && !names[k].empty()) {
                const auto t = now->topology();
                for (int i = 0; i < int(t->faceNames.size()); ++i)
                    if (t->faceNames[size_t(i)] == names[k])
                        return {now, i};
            }
            throw FeatureError("'faces': a face was lost resizing another");
        };
        for (size_t k = 0; k < h.topo.size(); ++k) {
            const Body* cur = nullptr;
            int fi = 0;
            std::tie(cur, fi) = locate(k);
            TopoDS_Face f = TopoDS::Face(cur->topology()->faces(fi + 1));
            gp_Ax3 frame;
            double r, len;
            bool internal;
            cylinderOf(f, frame, r, len, internal);
            // The size: given, or the ISO size nearest the face's diameter (major for a bolt,
            // minor for a tapped hole).
            const MetricSize* ms = nullptr;
            std::string size;
            if (d.contains("size") && d["size"].is_string()) {
                size = d["size"].get<std::string>();
                ms = &sizeOf(size);
            } else {
                double best = 1e9;
                for (const auto& [k, v] : metric()) {
                    const double want = internal ? v.d - v.pitch : v.d;
                    if (std::abs(want - 2 * r) < best) {
                        best = std::abs(want - 2 * r);
                        ms = &v;
                        size = k;
                    }
                }
                if (best > 0.15 * 2 * r)
                    throw FeatureError("'size': no ISO size fits a " + fmt(2 * r) + " mm diameter (give one)");
            }
            const double pitch = d.contains("pitch") ? ctx.length(d["pitch"]) : ms->pitch;
            // Fusion's: the face goes to the thread's size first, a hole to its minor diameter (ISO 68-1's basic D1 =
            // D - 1.0825 P: 4.917 for M6x1), a bolt to its major, modeled or not. ("resize", set for threads made since;
            // older ones left the face as it was.) Only a face near the size (within 15 %, as Fusion offers only the sizes
            // that fit it): one further off is threaded as it is, and said.
            if (resize) {
                const double want = (internal ? ms->d - 1.0825317547305482 * pitch : ms->d) / 2;
                if (!(want > 1e-6))
                    throw FeatureError("'pitch': too coarse for an " + size + " thread");
                if (std::abs(want - r) > 0.15 * want) {
                    ctx.warn("the face's " + fmt(2 * r) + " mm is too far from " + size + "'s " + (internal ? "minor" : "major") +
                             " diameter (" + fmt(2 * want) + " mm) to resize it to that: threaded as it is");
                } else if (std::abs(want - r) > 1e-7) {
                    // Along its outward normal: out of a bolt, into a hole's axis.
                    replaceWithSolids(ctx, *cur, offsetFaces(ctx, *cur, {fi}, internal ? r - want : want - r), "thread", true);
                    // The face moved: the biggest one on its axis at the new radius (its names may have changed).
                    cur = ctx.state.body(body.id);
                    if (!cur)
                        throw FeatureError("'faces': the body went resizing the face");
                    const auto t = cur->topology();
                    const gp_Ax1 axis = frame.Axis();
                    double best = 0;
                    fi = -1;
                    for (int i = 0; i < t->faces.Extent(); ++i) {
                        BRepAdaptor_Surface s(TopoDS::Face(t->faces(i + 1)), false);
                        if (s.GetType() != GeomAbs_Cylinder || std::abs(s.Cylinder().Radius() - want) > 1e-6 ||
                            !s.Cylinder().Axis().IsCoaxial(axis, 1e-6, 1e-6))
                            continue;
                        GProp_GProps p;
                        BRepGProp::SurfaceProperties(t->faces(i + 1), p);
                        if (p.Mass() > best) {
                            best = p.Mass();
                            fi = i;
                        }
                    }
                    if (fi < 0)
                        throw FeatureError("'faces': the face couldn't be resized to the thread's size");
                    // (Later faces found by their names in the body as it is now.)
                    names[k] = t->faceNames[size_t(fi)];
                    f = TopoDS::Face(t->faces(fi + 1));
                    cylinderOf(f, frame, r, len, internal);
                }
            }
            const double offset = d.contains("offset") ? ctx.length(d["offset"]) : 0.0;
            double length = d.contains("length") && !d["length"].is_null() ? ctx.length(d["length"]) : len - offset;
            length = std::min(length, len - offset);
            if (!(length > 0))
                throw FeatureError("'length': nothing left of the face to thread");
            const std::string designation = size + "x" + fmt(pitch);
            if (d.value("modeled", false)) {
                const Body* before = resize ? cur : ctx.state.body(body.id);
                if (!before)
                    continue;
                ThreadCut spec;
                spec.r = r;
                spec.pitch = pitch;
                spec.z0 = offset;
                spec.z1 = offset + length;
                spec.internal = internal;
                spec.rightHanded = rh;
                // From the size, not the face: a bolt's minor diameter, a nut's major.
                spec.root = internal ? ms->d / 2 : ms->d / 2 - 0.54127 * pitch;
                if (internal ? !(spec.root > r) : !(spec.root < r))
                    throw FeatureError("'size': this face has no material left for an " + size + " thread");
                spec.openStart = offset <= 1e-9 && openEnd(*before, frame, spec.z0, -1, r, internal, pitch);
                spec.openEnd = offset + length >= len - 1e-9 && openEnd(*before, frame, spec.z1, 1, r, internal, pitch);
                const TopoDS_Shape g = threadTool(frame, spec);
                auto names = std::make_shared<FaceNames>();
                for (TopExp_Explorer ex(g, TopAbs_FACE); ex.More(); ex.Next())
                    names->add(ex.Current(), ctx.feature.id + ":thread");
                const Body* now = ctx.state.body(body.id);
                if (!now)
                    continue;
                const NamedShape cut = booleanNamed(BoolOp::Cut, now->named(), {{g, names}}, ctx.feature.id);
                replaceWithSolids(ctx, *now, cut, "thread");
            } else {
                CosmeticThread th;
                th.feature = ctx.feature.id;
                th.face = makeReference(*cur, RefKind::Face, fi);
                th.designation = designation;
                th.diameter = ms->d;
                th.pitch = pitch;
                th.length = length;
                th.offset = offset;
                th.internal = internal;
                th.rightHanded = rh;
                ctx.state.threads.push_back(std::move(th));
            }
        }
    }
}

} // namespace

bool metricHoleSize(const std::string& size, double& d, double& pitch, double& normalClearance, double& cboreD, double& cboreH)
{
    const auto it = metric().find(size);
    if (it == metric().end())
        return false;
    d = it->second.d;
    pitch = it->second.pitch;
    normalClearance = it->second.normal;
    cboreD = it->second.cboreD;
    cboreH = it->second.cboreH;
    return true;
}

FeatureType makeHoleType()
{
    FeatureType t;
    t.type = "hole";
    t.namePrefix = "Hole";
    t.dimensions = {{"diameter", UnitKind::Length},       {"depth", UnitKind::Length},
                    {"tip_angle", UnitKind::Angle},       {"cbore_diameter", UnitKind::Length},
                    {"cbore_depth", UnitKind::Length},    {"csink_diameter", UnitKind::Length},
                    {"csink_angle", UnitKind::Angle},     {"thread_depth", UnitKind::Length}};
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError("hole data must be an object");
        // (A standard part's cut: all it is comes from the part, StandardParts.cpp.)
        if (d.contains("part")) {
            if (!d["part"].is_string())
                throw FeatureError("'part': the standard part it's the cut of");
            return;
        }
        if (!d.contains("sketch") && !(d.contains("face") && d.contains("at")))
            throw FeatureError("'sketch': a hole needs sketch points, or a 'face' and points 'at'");
        if (d.contains("sketch") && !d["sketch"].is_string())
            throw FeatureError("'sketch' must be a sketch");
        const std::string type = stringOr(d, "type", "simple");
        if (type != "simple" && type != "counterbore" && type != "countersink")
            throw FeatureError("'type' must be simple, counterbore or countersink");
        const std::string tap = stringOr(d, "tap", "simple");
        if (tap != "simple" && tap != "clearance" && tap != "tapped")
            throw FeatureError("'tap' must be simple, clearance or tapped");
        if ((tap != "simple") && !d.contains("size"))
            throw FeatureError("'size': a " + tap + " hole needs a thread size (M6, ...)");
        if (d.contains("size") && d["size"].is_string())
            sizeOf(d["size"].get<std::string>());
        const std::string extent = stringOr(d, "extent", "distance");
        if (extent != "distance" && extent != "all" && extent != "next" && extent != "to")
            throw FeatureError("'extent' must be distance, all, next or to");
        if (extent == "to" && (!d.contains("to") || d["to"].is_null()))
            throw FeatureError("missing 'to': pick a face, plane or point for the hole depth");
        if (extent == "distance" && !d.contains("depth"))
            throw FeatureError("missing 'depth'");
        if (!d.contains("diameter") && !d.contains("size"))
            throw FeatureError("missing 'diameter'");
        const std::string tip = stringOr(d, "tip", "angle");
        if (tip != "angle" && tip != "flat")
            throw FeatureError("'tip' must be angle or flat");
        if (d.contains("references")) {
            const Json& r = d["references"];
            if (!r.is_array() || r.size() > 2)
                throw FeatureError("'references': up to two, each {\"edge\": <edge>, \"distance\": <length>}");
            for (const Json& e : r)
                if (!e.is_object() || !e.contains("edge") || !e.contains("distance"))
                    throw FeatureError("'references': each needs an 'edge' and a 'distance'");
            if (!r.empty() && !d.contains("face"))
                throw FeatureError("'references': reference edges place a hole on a face ('face', 'at')");
            if (!r.empty() && d.contains("at") && d["at"].is_array() && d["at"].size() != 1)
                throw FeatureError("'references': reference edges place one hole: pick one place on the face");
        }
    };
    t.references = [](const Json& d) {
        std::vector<std::string> refs;
        if (d.contains("sketch") && d["sketch"].is_string())
            refs.push_back(d["sketch"].get<std::string>());
        if (d.contains("to") && d["to"].is_string()) {
            const auto to = d["to"].get<std::string>();
            if (to != "XY" && to != "XZ" && to != "YZ" && to != "O")
                refs.push_back(to);
        }
        return refs;
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& k : {"diameter", "depth", "cbore_diameter", "cbore_depth", "csink_diameter", "thread_depth"})
            if (d.contains(k))
                visit(d[k], UnitKind::Length);
        for (const auto& k : {"tip_angle", "csink_angle"})
            if (d.contains(k))
                visit(d[k], UnitKind::Angle);
        if (d.contains("at"))
            for (Json& p : d["at"])
                if (p.is_array())
                    for (Json& v : p)
                        visit(v, UnitKind::Length);
        if (d.contains("references") && d["references"].is_array())
            for (Json& r : d["references"])
                if (r.is_object() && r.contains("distance"))
                    visit(r["distance"], UnitKind::Length);
    };
    t.dimensionSlots = [](Json& d, const FeatureType::DimSlotVisitor& visit) {
        if (d.contains("references") && d["references"].is_array())
            for (size_t k = 0; k < d["references"].size(); ++k)
                if (d["references"][k].is_object() && d["references"][k].contains("distance"))
                    visit("references." + std::to_string(k) + ".distance", d["references"][k]["distance"], UnitKind::Length);
    };
    t.build = buildHole;
    return t;
}

FeatureType makeThreadType()
{
    FeatureType t;
    t.type = "thread";
    t.namePrefix = "Thread";
    t.dimensions = {{"pitch", UnitKind::Length}, {"length", UnitKind::Length}, {"offset", UnitKind::Length}};
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object() || !d.contains("faces"))
            throw FeatureError("'faces': a thread needs cylindrical faces");
        if (d.contains("size") && d["size"].is_string())
            sizeOf(d["size"].get<std::string>());
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& k : {"pitch", "length", "offset"})
            if (d.contains(k) && !d[k].is_null())
                visit(d[k], UnitKind::Length);
    };
    t.build = buildThread;
    return t;
}

} // namespace cc::doc::features

namespace cc::doc {

bool holeReferencePlace(const gp_Pnt& at, const gp_Pnt& origin, const gp_Dir& normal,
                        const std::vector<std::pair<gp_Pnt, gp_Dir>>& lines, const std::vector<double>& distances, gp_Pnt& out,
                        std::string* why)
{
    const auto fail = [&](const char* w) {
        if (why)
            *why = w;
        return false;
    };
    const gp_Vec n(normal);
    // The place on the plane, and each line in it: a point on it, the way across it towards the place, how far.
    const gp_Pnt q = at.Translated(-n * gp_Vec(origin, at).Dot(n));
    struct Across {
        gp_Vec m;   // unit, in the plane, square to the line, towards q
        double s;   // q's distance from it
    };
    std::vector<Across> ls;
    for (size_t k = 0; k < lines.size() && k < distances.size(); ++k) {
        gp_Vec dv(lines[k].second);
        dv -= n * dv.Dot(n);
        if (dv.Magnitude() < 1e-9)
            return fail("a reference edge stands square to the face");
        dv.Normalize();
        const gp_Pnt p = lines[k].first.Translated(-n * gp_Vec(origin, lines[k].first).Dot(n));
        gp_Vec m = n.Crossed(dv);
        double s = gp_Vec(p, q).Dot(m);
        if (s < 0) {
            m.Reverse();
            s = -s;
        }
        if (!(distances[k] >= 0))
            return fail("a distance must be 0 or more");
        ls.push_back({m, s});
    }
    if (ls.size() == 1) {
        out = q.Translated(ls[0].m * (distances[0] - ls[0].s));
        return true;
    }
    if (ls.size() == 2) {
        // q + u m0 + v m1, its distance along each m_i what it's given: (u m0 + v m1) . m_i = D_i - s_i.
        const double b = ls[0].m.Dot(ls[1].m);
        const double det = 1 - b * b;
        if (std::abs(det) < 1e-9)
            return fail("the two reference edges are parallel: pick edges that cross");
        const double r0 = distances[0] - ls[0].s, r1 = distances[1] - ls[1].s;
        const double u = (r0 - b * r1) / det, v = (r1 - b * r0) / det;
        out = q.Translated(ls[0].m * u + ls[1].m * v);
        return true;
    }
    out = q;
    return true;
}

ThreadFace transformed(const ThreadFace& f, const gp_Trsf& t)
{
    ThreadFace out = f;
    const gp_Pnt o = gp_Pnt(f.origin[0], f.origin[1], f.origin[2]).Transformed(t);
    const gp_Dir z = gp_Dir(f.direction[0], f.direction[1], f.direction[2]).Transformed(t);
    out.origin = {o.X(), o.Y(), o.Z()};
    out.direction = {z.X(), z.Y(), z.Z()};
    return out;
}

double drawnThreadRadius(const ThreadFace& f, double nominal)
{
    return f.internal ? nominal / 2 : nominal / 2 - 0.61343 * f.pitch;
}

std::vector<ThreadFace> threadFaces(const ModelState& state)
{
    std::vector<ThreadFace> out;
    for (size_t k = 0; k < state.threads.size(); ++k) {
        const CosmeticThread& th = state.threads[k];
        const Resolved at = resolveReference(state, th.face);
        const Body* body = at.ok() ? state.body(at.body) : nullptr;
        if (!body)
            continue;
        const auto topology = body->topology();
        for (const int topo : at.topo) {
            if (topo < 0 || topo >= topology->faces.Extent())
                continue;
            gp_Ax3 frame;
            double r, len;
            bool internal;
            try {
                features::cylinderOf(TopoDS::Face(topology->faces(topo + 1)), frame, r, len, internal);
            } catch (const FeatureError&) {
                continue;   // no longer a cylinder: nothing to draw it on
            }
            ThreadFace f;
            f.body = at.body;
            f.topo = topo;
            f.thread = k;
            const gp_Pnt o = frame.Location();
            const gp_Dir z = frame.Direction();
            f.origin = {o.X(), o.Y(), o.Z()};
            f.direction = {z.X(), z.Y(), z.Z()};
            f.radius = r;
            f.pitch = th.pitch;
            f.start = th.fromEnd ? std::max(0.0, len - th.offset - th.length) : std::min(len, th.offset);
            f.end = th.fromEnd ? std::max(0.0, len - th.offset) : std::min(len, th.offset + th.length);
            f.internal = internal;
            f.rightHanded = th.rightHanded;
            out.push_back(std::move(f));
        }
    }
    return out;
}

} // namespace cc::doc
