// Revolve, sweep and loft: profiles moved through space. Side faces are named
// "<f>:side.<curve id>" after the profile's sketch curves, caps "<f>:start" / "<f>:end".
//
// Revolve:
//   {"profiles": {"sketch", "select" | "at"}, "axis": <axis>,
//    "extent": "angle" | "full", "angle": <angle>, "direction": "one" | "symmetric" | "two",
//    "angle2": <angle>, "op": "new" | "join" | "cut" | "intersect" | "component", "bodies": [...]}
//
// Sweep:
//   {"profiles": {...}, "path": [<sketch curve | edge>, ...],       // a connected chain
//    "guide": [<sketch curve | edge>, ...],                           // a guide rail (optional)
//    "orientation": "perpendicular" | "parallel",                     // the profile turns with the path, or not
//    "twist": <angle>,                                                // turned along the path
//    "op", "bodies"}
//   The twist turns the profile about the path: along a straight path exactly (a screw motion, swept along a helix about
//   the line); along a curve, a smooth loft through the profile placed every 7.5 degrees of twist. A Helix feature's curve
//   ({"sketch": <helix>, "curve": "helix"}) as the path: the profile goes round with the helix about its axis (the binormal
//   held along it), each point keeping its distance from the axis.
//
// Loft:
//   {"sections": [{"sketch", "select" | "at"} | {"point": <point>}, ...],   // in order
//    "rails": [<sketch curve | edge>, ...] | "centerline": <sketch curve | edge>,
//    "ruled": false, "closed": false, "op", "bodies",
//    "common_knots": true}   // (new lofts) spline sections on one knot vector first (Common.h commonKnotSections)
//   guides (rails alias): each finite guide chain intersects every section. Centerline is a spine.

#include "Common.h"
#include "GuidedLoft.h"
#include "cc/kernel/Bounds.h"

#include "cc/doc/Definition.h"
#include "cc/kernel/Faults.h"

#include <BRepAlgoAPI_Cut.hxx>
#include <memory>
#include <Geom_Plane.hxx>
#include <BRepLib_FindSurface.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <cmath>
#include <cstdio>
#include <Standard_Failure.hxx>
#include <spdlog/spdlog.h>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepAdaptor_CompCurve.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Lin.hxx>
#include <BRepOffsetAPI_MakePipe.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <cmath>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

void validateOp(const Json& d)
{
    const std::string op = stringOr(d, "op", "new");
    if (op != "new" && op != "join" && op != "cut" && op != "intersect" && op != "component")
        throw FeatureError("'op' must be new, join, cut, intersect or component");
}

std::vector<std::string> sketchRefs(const Json& d, const char* key)
{
    std::vector<std::string> refs;
    auto add = [&](const Json& v) {
        if (v.is_object() && v.contains("sketch") && v["sketch"].is_string())
            refs.push_back(v["sketch"].get<std::string>());
    };
    if (d.contains(key)) {
        if (d[key].is_array())
            for (const Json& v : d[key])
                add(v);
        else
            add(d[key]);
    }
    return refs;
}

void profileExprs(Json& spec, const FeatureType::ExprVisitor& visit)
{
    if (spec.is_object() && spec.contains("at"))
        for (Json& p : spec["at"])
            if (p.is_array())
                for (Json& v : p)
                    visit(v, UnitKind::Length);
    if (spec.is_object() && spec.contains("regions"))
        for (Json& r : spec["regions"])
            if (r.is_object() && r.contains("at") && r["at"].is_array())
                for (Json& v : r["at"])
                    visit(v, UnitKind::Length);
}

// Names a generator's faces from a profile: Generated(edge) -> side.<curve>.
void nameFromProfile(FaceNames& names, const Profile& p, const TopoDS_Shape& movedFace,
                     const std::function<TopTools_ListOfShape(const TopoDS_Shape&)>& generated, const std::string& fid)
{
    int k = 0;
    for (TopExp_Explorer a(p.face, TopAbs_EDGE), b(movedFace, TopAbs_EDGE); a.More() && b.More(); a.Next(), b.Next(), ++k) {
        const std::string n = fid + ":side." + profileEdgeTag(p, a.Current(), k);
        for (const TopoDS_Shape& g : generated(b.Current()))
            if (g.ShapeType() == TopAbs_FACE)
                names.add(g, n);
    }
}

void finishOp(BuildContext& ctx, const NamedShape& tool)
{
    const std::string op = stringOr(ctx.feature.data, "op", "new");
    applyTool(ctx, tool, op, ctx.feature.data);
}

TopoDS_Wire chainOf(BuildContext& ctx, const Json& refs, const std::string& field)
{
    TopTools_ListOfShape edges;
    if (refs.is_array())
        for (const Json& r : refs)
            for (const TopoDS_Edge& e : edgesOf(ctx, r, field))
                edges.Append(e);
    else
        for (const TopoDS_Edge& e : edgesOf(ctx, refs, field))
            edges.Append(e);
    BRepBuilderAPI_MakeWire mk;
    mk.Add(edges);
    if (!mk.IsDone())
        throw FeatureError("'" + field + "': the curves don't make one connected chain");
    TopTools_IndexedMapOfShape expected, actual;
    for (const auto& edge : edges)
        expected.Add(edge);
    TopExp::MapShapes(mk.Wire(), TopAbs_EDGE, actual);
    int traversed = 0;
    for (BRepTools_WireExplorer ex(mk.Wire()); ex.More(); ex.Next())
        ++traversed;
    if (expected.Extent() != actual.Extent() || traversed != actual.Extent())
        throw FeatureError("'" + field + "': every selected curve must belong to one unbranched connected chain");
    return mk.Wire();
}

// ---- Revolve

void buildRevolve(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const SketchGeometry& sk = sketchFor(ctx, d["profiles"]);
    const auto profiles = chooseProfiles(ctx, sk, d["profiles"]);
    if (profiles.empty())
        throw FeatureError("'profiles': no closed profiles");
    const gp_Ax1 axis = ctx.axis(required(d, "axis"), "axis");
    const std::string extent = stringOr(d, "extent", "angle"), dir = stringOr(d, "direction", "one");
    double a1 = extent == "full" ? 2 * kPi : ctx.angle(required(d, "angle"));
    double a2 = 0;
    if (extent != "full") {
        if (dir == "symmetric") {
            a1 /= 2;
            a2 = a1;
        } else if (dir == "two") {
            a2 = ctx.angle(required(d, "angle2"));
        }
    }
    if (d.value("flip", false)) {
        a1 = -a1;
        a2 = -a2;
    }
    const double total = a1 + a2;
    if (std::abs(total) < 1e-9)
        throw FeatureError("'angle': the revolve angle is zero");
    if (std::abs(total) > 2 * kPi + 1e-9)
        throw FeatureError("'angle': more than a full turn");
    const bool full = std::abs(std::abs(total) - 2 * kPi) < 1e-9;
    const std::string fid = ctx.feature.id;
    std::vector<NamedShape> pieces;
    for (const Profile* p : profiles) {
        TopoDS_Face base = p->face;
        if (std::abs(a2) > 0) {
            gp_Trsf t;
            t.SetRotation(axis, -a2);
            base = TopoDS::Face(p->face.Moved(TopLoc_Location(t)));
        }
        BRepPrimAPI_MakeRevol mk(base, axis, total, false);
        if (!mk.IsDone())
            throw FeatureError("the revolve failed in the kernel (does the profile cross the axis?)");
        auto names = std::make_shared<FaceNames>();
        nameFromProfile(*names, *p, base, [&](const TopoDS_Shape& e) { return mk.Generated(e); }, fid);
        if (!full) {
            names->add(mk.FirstShape(), fid + ":start");
            names->add(mk.LastShape(), fid + ":end");
        }
        pieces.push_back({mk.Shape(), names});
    }
    finishOp(ctx, fuseAllNamed(pieces, fid));
}

// ---- Sweep

// Frames along a wire, at fractions of its length: rotation-minimising (Wang et al.'s double reflection), or with
// `binormal` given, its normal square to that direction and the tangent (a helix's own screw motion about its axis).
struct Station {
    gp_Pnt p;
    gp_Dir t, n;
};

std::vector<Station> stations(const TopoDS_Wire& w, int count, const gp_Dir& n0, const gp_Dir* binormal = nullptr)
{
    BRepAdaptor_CompCurve c(w);
    const double len = GCPnts_AbscissaPoint::Length(c);
    std::vector<Station> out;
    gp_Dir n = n0;
    for (int i = 0; i <= count; ++i) {
        GCPnts_AbscissaPoint ap(c, len * i / count, c.FirstParameter());
        const double u = ap.IsDone() ? ap.Parameter() : c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / count;
        gp_Pnt p;
        gp_Vec v;
        c.D1(u, p, v);
        const gp_Dir t(v);
        if (binormal) {
            const gp_Vec b = gp_Vec(*binormal).Crossed(gp_Vec(t));
            if (b.Magnitude() > 1e-9)
                n = gp_Dir(b);
        } else if (!out.empty()) {
            // Double reflection: carries n along without twisting it.
            const gp_Vec v1(out.back().p, p);
            const double c1 = v1.Dot(v1);
            if (c1 > 1e-18) {
                const gp_Vec rL = gp_Vec(out.back().n) - v1 * (2 / c1) * v1.Dot(gp_Vec(out.back().n));
                const gp_Vec tL = gp_Vec(out.back().t) - v1 * (2 / c1) * v1.Dot(gp_Vec(out.back().t));
                const gp_Vec v2 = gp_Vec(t) - tL;
                const double c2 = v2.Dot(v2);
                const gp_Vec nn = c2 > 1e-18 ? rL - v2 * (2 / c2) * v2.Dot(rL) : rL;
                n = gp_Dir(nn);
            }
        }
        out.push_back({p, t, n});
    }
    return out;
}

// The profile wire moved from the path's start frame to station s, turned by `twist` about the tangent.
TopoDS_Wire placed(const TopoDS_Wire& w, const Station& s0, const Station& s, double twist)
{
    const gp_Ax3 from(s0.p, s0.t, s0.n), to(s.p, s.t, s.n);
    gp_Trsf t;
    t.SetTransformation(to, from);
    gp_Trsf r;
    r.SetRotation(gp_Ax1(s.p, s.t), twist);
    return TopoDS::Wire(BRepBuilderAPI_Transform(w, r * t, true).Shape());
}

// A path that is one straight line (any number of collinear line edges): its start and direction, and its length.
bool straightPath(const TopoDS_Wire& w, gp_Pnt& start, gp_Dir& dir, double& length)
{
    BRepAdaptor_CompCurve c(w);
    const gp_Pnt a = c.Value(c.FirstParameter()), b = c.Value(c.LastParameter());
    length = a.Distance(b);
    if (length < 1e-9)
        return false;
    const gp_Lin line(a, gp_Dir(gp_Vec(a, b)));
    for (TopExp_Explorer ex(w, TopAbs_EDGE); ex.More(); ex.Next()) {
        BRepAdaptor_Curve e(TopoDS::Edge(ex.Current()));
        if (e.GetType() != GeomAbs_Line)
            return false;
        for (const double u : {e.FirstParameter(), e.LastParameter()})
            if (line.Distance(e.Value(u)) > 1e-7)
                return false;
    }
    start = a;
    dir = line.Direction();
    return true;
}

// A screw motion's sweep (exact to OCCT's surface fit): the wire carried along `spine`, a helix, by a frame whose
// binormal stays `axis` (GeomFill_ConstantBiNormal: on a helix it turns with it about the axis, rising as it does).
// The wire starts where it lies, held to the spine's first point; every point of it keeps its distance from the axis.
TopoDS_Shape screwSweep(const TopoDS_Wire& spine, const gp_Dir& axis, const TopoDS_Wire& w, const std::string& fid, FaceNames& names,
                        const Profile* p)
{
    BRepOffsetAPI_MakePipeShell mk(spine);
    mk.SetMode(axis);
    mk.SetTolerance(1e-6, 1e-6, 1e-3);
    TopoDS_Vertex v0, v1;
    TopExp::Vertices(spine, v0, v1);
    mk.Add(w, v0, false, false);
    mk.SetTransitionMode(BRepBuilderAPI_RoundCorner);
    mk.Build();
    if (!mk.IsDone() || !mk.MakeSolid())
        throw FeatureError("the sweep failed in the kernel (a helix too tight for the profile?)");
    int k = 0;
    for (TopExp_Explorer ee(w, TopAbs_EDGE); ee.More(); ee.Next(), ++k)
        for (const TopoDS_Shape& g : mk.Generated(ee.Current()))
            if (g.ShapeType() == TopAbs_FACE)
                names.add(g, fid + ":side." + (p ? profileEdgeTag(*p, ee.Current(), k) : "e" + std::to_string(k)));
    names.add(mk.FirstShape(), fid + ":start");
    names.add(mk.LastShape(), fid + ":end");
    return mk.Shape();
}

void buildSweep(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const SketchGeometry& sk = sketchFor(ctx, d["profiles"]);
    const auto profiles = chooseProfiles(ctx, sk, d["profiles"]);
    if (profiles.empty())
        throw FeatureError("'profiles': no closed profiles");
    const TopoDS_Wire path = chainOf(ctx, required(d, "path"), "path");
    const double twist = d.contains("twist") ? ctx.angle(d["twist"]) : 0.0;
    const bool twisted = std::abs(twist) > 1e-12;
    const bool parallel = stringOr(d, "orientation", "perpendicular") == "parallel";
    const bool guided = d.contains("guide");
    const std::string fid = ctx.feature.id;
    // A failure's words. The likely cause when the profile stands well off the path (an agent's rib drawn 102 mm from where its
    // path starts): a sweep carries the profile along from where it is, so it swings wide round every bend and folds on itself.
    auto failure = [&](const Profile* p) {
        std::string msg = "the sweep failed in the kernel (a path too tight for the profile?)";
        try {
            BRepExtrema_DistShapeShape dist(p->face, path);
            Bnd_Box box;
            BRepBndLib::Add(p->face, box);
            const double size = box.IsVoid() ? 0.0 : std::sqrt(box.SquareExtent());
            if (dist.IsDone() && dist.NbSolution() > 0 && dist.Value() > std::max(1e-3, 0.5 * size)) {
                char buf[32];
                std::snprintf(buf, sizeof buf, "%.4g", dist.Value());
                msg = std::string("the sweep failed in the kernel: the profile is ") + buf +
                      " mm from the path, and a sweep carries it along from where it is, so it swings wide round the path's "
                      "bends and folds on itself. Draw the profile where the path starts (a sketch on a plane along the path at "
                      "0: d.plane(type=\"along_path\", path=..., at=0); s.to_sketch(point) gives a world point's place in it)";
            }
        } catch (...) {
        }
        return FeatureError(msg);
    };
    // A Helix feature's curve as the path: the profile goes round with the helix about its axis (the binormal held along
    // the axis), not turned by the curve's own frame, so it keeps its distance from the axis everywhere.
    gp_Ax3 helix;
    bool onHelix = !guided && !parallel;
    {
        const Json& pr = d["path"];
        const std::vector<Json> refs = pr.is_array() ? std::vector<Json>(pr.begin(), pr.end()) : std::vector<Json>{pr};
        bool first = true;
        for (const Json& r : refs) {
            gp_Ax3 f;
            if (!helixFrame(ctx, r, f) || (!first && !f.Direction().IsParallel(helix.Direction(), 1e-9))) {
                onHelix = false;
                break;
            }
            helix = f;
            first = false;
        }
        onHelix = onHelix && !refs.empty();
    }
    // A twist along a straight path is a screw motion about it: swept exactly along a helix about the line (its pitch the
    // length a turn of twist takes), the binormal held along the line.
    gp_Pnt lineStart;
    gp_Dir lineDir;
    double lineLength = 0;
    const bool screw = twisted && !guided && !onHelix && straightPath(path, lineStart, lineDir, lineLength);
    // The start frame's normal (a twist's zero): towards the profile's x direction, off the tangent.
    auto startNormal = [&] {
        BRepAdaptor_CompCurve c(path);
        gp_Pnt p0;
        gp_Vec v0;
        c.D1(c.FirstParameter(), p0, v0);
        gp_Vec x(sk.frame.XDirection());
        x -= v0.Normalized() * x.Dot(v0.Normalized());
        if (x.Magnitude() < 1e-9) {
            x = gp_Vec(sk.frame.YDirection());
            x -= v0.Normalized() * x.Dot(v0.Normalized());
        }
        return gp_Dir(x);
    };
    std::vector<NamedShape> pieces;
    for (const Profile* p : profiles) {
        auto names = std::make_shared<FaceNames>();
        if (!twisted && !guided && !parallel && !onHelix) {
            // The face swept whole (BRepFill_Pipe). On some inputs OCCT fails there or faults outright (8.0.1 reads a section
            // face it never built, BRepFill_Pipe.cxx:809: an access violation, cc/kernel/Faults.h); then each wire is swept on
            // its own below (MakePipeShell, the same corrected Frenet frame) and the holes cut out, as a guided sweep is.
            std::string failed;
            try {
                cc::kernel::catchingFaults([&] {
                    BRepOffsetAPI_MakePipe mk(path, p->face, GeomFill_IsCorrectedFrenet);
                    mk.Build();
                    if (!mk.IsDone())
                        throw failure(p);
                    nameFromProfile(*names, *p, p->face, [&](const TopoDS_Shape& e) { return mk.Generated(e); }, fid);
                    names->add(mk.FirstShape(), fid + ":start");
                    names->add(mk.LastShape(), fid + ":end");
                    pieces.push_back({mk.Shape(), names});
                });
            } catch (const cc::kernel::KernelFault& e) {
                failed = e.what();
            } catch (const FeatureError& e) {
                failed = e.what();
            } catch (const Standard_Failure& e) {
                failed = std::string("kernel: ") + e.what();
            }
            if (failed.empty())
                continue;
            spdlog::info("sweep {}: the face's sweep failed ({}); sweeping its wires one by one", fid, failed);
            names = std::make_shared<FaceNames>();
        }
        // Each wire on its own (outer, then holes cut out).
        TopoDS_Shape outer;
        std::vector<TopoDS_Shape> holes;
        const TopoDS_Wire outerWire = cc::kernel::outerWire(p->face);
        for (TopExp_Explorer ex(p->face, TopAbs_WIRE); ex.More(); ex.Next()) {
            const TopoDS_Wire w = TopoDS::Wire(ex.Current());
            TopoDS_Shape made;
            if (onHelix && !twisted) {
                made = screwSweep(path, helix.Direction(), w, fid, *names, p);
            } else if (screw) {
                // The spine: a helix about the line, as far out as the profile reaches (any radius gives the same motion).
                Bnd_Box box;
                BRepBndLib::Add(w, box);
                const double reach = box.IsVoid() ? 1.0 : std::max(1.0, std::sqrt(box.SquareExtent()) / 2);
                const double turns = std::abs(twist) / (2 * kPi);
                const gp_Ax3 frame(lineStart, lineDir, startNormal());
                const TopoDS_Wire spine = helixWire(frame, reach, lineLength / turns, turns, twist < 0, 0, 1e-7);
                made = screwSweep(spine, lineDir, w, fid, *names, p);
            } else if (twisted && !guided && !parallel) {
                // Along a curve (or a helix) with a twist: a smooth loft through the profile placed along it, a station
                // every 7.5 degrees of twist (at least 24, more for a path of many curves), each turned by its share.
                int edges = 0;
                for (TopExp_Explorer ee(path, TopAbs_EDGE); ee.More(); ee.Next())
                    ++edges;
                const int n = std::min(400, std::max({24, int(std::ceil(std::abs(twist) / (kPi / 24))), 8 * edges}));
                const gp_Dir bn = helix.Direction();
                const auto st = stations(path, n, startNormal(), onHelix ? &bn : nullptr);
                BRepOffsetAPI_ThruSections loft(true, false, 1e-6);
                loft.CheckCompatibility(false);
                for (int i = 0; i <= n; ++i)
                    loft.AddWire(placed(w, st[0], st[size_t(i)], twist * i / n));
                loft.Build();
                if (!loft.IsDone())
                    throw failure(p);
                int k = 0;
                for (TopExp_Explorer ee(w, TopAbs_EDGE); ee.More(); ee.Next(), ++k)
                    for (const TopoDS_Shape& g : loft.Generated(ee.Current()))
                        if (g.ShapeType() == TopAbs_FACE)
                            names->add(g, fid + ":side." + profileEdgeTag(*p, ee.Current(), k));
                if (!loft.FirstShape().IsNull())
                    names->add(loft.FirstShape(), fid + ":start");
                if (!loft.LastShape().IsNull())
                    names->add(loft.LastShape(), fid + ":end");
                made = loft.Shape();
            } else {
                // A plain sweep here is the face's sweep failed (above): its frame tried three ways, corrected Frenet (as the
                // face's), then on a flat path the binormal held square to its plane (exact for it), then OCCT's discrete
                // trihedron (steady along a wiggly fit spline). Each attempt's fault or failure only moves on to the next.
                const bool plain = !guided && !parallel && !twisted;
                gp_Dir flatNormal;
                bool flat = false;
                if (plain) {
                    BRepLib_FindSurface fs(path, 1e-6, true);
                    if (fs.Found())
                        if (Handle(Geom_Plane) pl = Handle(Geom_Plane)::DownCast(fs.Surface()); !pl.IsNull()) {
                            flatNormal = pl->Axis().Direction();
                            flat = true;
                        }
                }
                std::unique_ptr<BRepOffsetAPI_MakePipeShell> made_;
                for (int attempt = 0; attempt < (plain ? 3 : 1) && !made_; ++attempt) {
                    if (attempt == 1 && !flat)
                        continue;
                    auto mk = std::make_unique<BRepOffsetAPI_MakePipeShell>(path);
                    if (guided) {
                        mk->SetMode(chainOf(ctx, d["guide"], "guide"), false, BRepFill_Contact);
                    } else if (parallel) {
                        mk->SetMode(gp_Ax2(sk.frame.Location(), sk.frame.Direction(), sk.frame.XDirection()));
                    } else if (attempt == 0) {
                        mk->SetMode(false);   // corrected Frenet
                    } else if (attempt == 1) {
                        mk->SetMode(flatNormal);
                    } else {
                        mk->SetDiscreteMode();
                    }
                    if (twisted && !guided) {
                        // (Parallel, with a twist: the profile kept square to the sketch, turned at stations.)
                        const int n = std::max(8, int(std::ceil(std::abs(twist) / (kPi / 6))));
                        const auto st = stations(path, n, startNormal());
                        for (int i = 0; i <= n; ++i)
                            mk->Add(placed(w, st[0], st[size_t(i)], twist * i / n), false, false);
                    } else {
                        mk->Add(w, false, false);
                    }
                    bool ok = false;
                    if (plain) {
                        try {
                            cc::kernel::catchingFaults([&] {
                                mk->Build();
                                ok = mk->IsDone() && mk->MakeSolid();
                            });
                        } catch (const cc::kernel::KernelFault& e) {
                            spdlog::info("sweep {}: frame {} faulted ({})", fid, attempt, e.what());
                        } catch (const Standard_Failure& e) {
                            spdlog::info("sweep {}: frame {} failed ({})", fid, attempt, e.what());
                        }
                    } else {
                        mk->Build();
                        ok = mk->IsDone() && mk->MakeSolid();
                    }
                    if (ok) {
                        if (attempt > 0)
                            spdlog::info("sweep {}: built with frame {} ({})", fid, attempt, attempt == 1 ? "binormal" : "discrete");
                        made_ = std::move(mk);
                    }
                }
                if (!made_)
                    throw failure(p);
                BRepOffsetAPI_MakePipeShell& mk = *made_;
                if (!twisted || guided) {
                    int k = 0;
                    for (TopExp_Explorer ee(w, TopAbs_EDGE); ee.More(); ee.Next(), ++k)
                        for (const TopoDS_Shape& g : mk.Generated(ee.Current()))
                            if (g.ShapeType() == TopAbs_FACE)
                                names->add(g, fid + ":side." + profileEdgeTag(*p, ee.Current(), k));
                }
                names->add(mk.FirstShape(), fid + ":start");
                names->add(mk.LastShape(), fid + ":end");
                made = mk.Shape();
            }
            if (w.IsSame(outerWire))
                outer = made;
            else
                holes.push_back(made);
        }
        NamedShape piece{outer, names};
        for (const auto& h : holes)
            piece = booleanNamed(BoolOp::Cut, piece, {{h, names}}, fid);
        pieces.push_back(piece);
    }
    finishOp(ctx, fuseAllNamed(pieces, fid));
}

// ---- Loft

struct Section {
    const Profile* profile = nullptr;   // or a face of a body, or a point
    TopoDS_Face face;
    gp_Pnt point;
    bool shaped() const { return profile || !face.IsNull(); }
    const TopoDS_Face& outline() const { return profile ? profile->face : face; }
};

void buildLoft(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    std::vector<Section> secs;
    for (const Json& s : required(d, "sections")) {
        Section sec;
        if (s.is_object() && s.contains("point")) {
            sec.point = ctx.point(s["point"], "sections");
        } else if (s.is_object() && s.contains("face")) {
            // A body's face: its outline (and holes), as a profile's.
            const auto hits = ctx.resolve(s["face"], "sections");
            if (hits.size() != 1 || hits[0].kind != RefKind::Face || hits[0].topo.size() != 1)
                throw FeatureError("'sections': a face section must be one face");
            const auto topo = hits[0].body->topology();
            const int i = hits[0].topo[0];
            if (!topo || i < 0 || i >= topo->faces.Extent())
                throw FeatureError("'sections': that face is gone");
            sec.face = TopoDS::Face(topo->faces(i + 1));
        } else {
            const SketchGeometry& sk = sketchFor(ctx, s, "sections");
            const auto ps = chooseProfiles(ctx, sk, s, false);
            if (ps.size() != 1)
                throw FeatureError("'sections': each section must pick one profile (pick it by a point 'at')");
            sec.profile = ps[0];
        }
        secs.push_back(sec);
    }
    if (secs.size() < 2)
        throw FeatureError("'sections': a loft needs at least two");
    const bool ruled = d.value("ruled", false), closed = d.value("closed", false);
    const std::string fid = ctx.feature.id;
    auto names = std::make_shared<FaceNames>();
    // Holes: the k-th inner wire of every section lofts into the k-th hole.
    size_t holes = SIZE_MAX;
    for (const auto& s : secs)
        if (s.shaped()) {
            size_t n = 0;
            for (TopExp_Explorer ex(s.outline(), TopAbs_WIRE); ex.More(); ex.Next())
                ++n;
            if (holes != SIZE_MAX && holes != n - 1)
                throw FeatureError("Loft sections must have matching hole counts; split the transition into separate lofts");
            holes = n - 1;
        }
    if (holes == SIZE_MAX)
        holes = 0;
    auto wireOf = [&](const Section& s, size_t which) {   // 0: outer, k: the k-th hole
        const TopoDS_Wire outer = cc::kernel::outerWire(s.outline());
        if (which == 0)
            return outer;
        size_t k = 0;
        for (TopExp_Explorer ex(s.outline(), TopAbs_WIRE); ex.More(); ex.Next())
            if (!ex.Current().IsSame(outer) && ++k == which)
                return TopoDS::Wire(ex.Current());
        return outer;
    };
    const bool guided = hasLoftGuides(d);
    const bool along = d.contains("centerline") && !d["centerline"].empty();
    if (along && (ruled || closed))
        throw FeatureError("Centerline lofts do not use Ruled or Closed; turn those options off");
    std::vector<TopoDS_Shape> solids;
    for (size_t w = 0; w <= holes; ++w) {
        if (guided && w == 0) {
            std::vector<TopoDS_Wire> ws;
            for (const auto& s : secs) {
                if (!s.shaped())
                    throw FeatureError("Guided lofts require profiles or faces, including at both ends");
                ws.push_back(wireOf(s, w));
            }
            auto result = guidedLoft(ctx, ws, true);
            solids.push_back(result.shape);
            names = std::make_shared<FaceNames>(*result.names);
            continue;
        }
        if (along) {
            const Json& spineRef = d["centerline"];
            BRepOffsetAPI_MakePipeShell mk(chainOf(ctx, spineRef, "centerline"));
            mk.SetMode(false);
            for (const auto& s : secs) {
                if (!s.shaped())
                    throw FeatureError("'sections': a loft along a curve takes profiles and faces only");
                mk.Add(wireOf(s, w), false, true);
            }
            mk.Build();
            if (!mk.IsDone() || !mk.MakeSolid())
                throw FeatureError("the loft failed in the kernel (sections too different, or not along the curve?)");
            int k = 0;
            for (TopExp_Explorer ee(wireOf(secs[0], w), TopAbs_EDGE); ee.More(); ee.Next(), ++k)
                for (const TopoDS_Shape& g : mk.Generated(ee.Current()))
                    if (g.ShapeType() == TopAbs_FACE)
                        names->add(g, fid + ":side." + (secs[0].profile ? profileEdgeTag(*secs[0].profile, ee.Current(), k)
                                                                        : std::to_string(w) + "." + std::to_string(k)));
            names->add(mk.FirstShape(), fid + ":start");
            names->add(mk.LastShape(), fid + ":end");
            solids.push_back(mk.Shape());
            continue;
        }
        BRepOffsetAPI_ThruSections mk(true, ruled, 1e-6);
        mk.CheckCompatibility(true);
        // The shaped sections' wires; a new loft's on one knot vector first (commonKnotSections: OCCT would merge every
        // section's spline knots into hundreds of control points), `origin` saying which profile edge each new one stands for.
        std::vector<TopoDS_Wire> ws;
        for (const auto& s : secs)
            if (s.shaped())
                ws.push_back(wireOf(s, w));
        TopTools_DataMapOfShapeShape origin;
        if (d.value("common_knots", false) && ws.size() >= 2) {
            Json how;
            if (commonKnotSections(ws, 5e-3, &how, &origin)) {
                if (!ctx.record.details.contains("sections"))
                    ctx.record.details["sections"] = Json::array();
                ctx.record.details["sections"].push_back(how);
            }
        }
        size_t next = 0;
        for (const auto& s : secs) {
            if (s.shaped())
                mk.AddWire(ws[next++]);
            else
                mk.AddVertex(BRepBuilderAPI_MakeVertex(s.point).Vertex());
        }
        if (closed) {
            if (!secs[0].shaped())
                throw FeatureError("'closed': a closed loft can't start at a point");
            mk.AddWire(ws[0]);
        }
        mk.Build();
        if (!mk.IsDone())
            throw FeatureError("the loft failed in the kernel (sections too different?)");
        // Side faces after the first shaped section's curves (a profile's, or a face's edges), named by the edge each
        // stands for and its place in the section's own wire.
        next = 0;
        for (const auto& s : secs) {
            if (!s.shaped())
                continue;
            TopTools_IndexedMapOfShape own;
            for (TopExp_Explorer ee(wireOf(s, w), TopAbs_EDGE); ee.More(); ee.Next())
                own.Add(ee.Current());
            int k = 0;
            for (TopExp_Explorer ee(ws[next], TopAbs_EDGE); ee.More(); ee.Next(), ++k) {
                const TopoDS_Shape& was = origin.IsBound(ee.Current()) ? origin(ee.Current()) : ee.Current();
                const int at = own.Contains(was) ? own.FindIndex(was) - 1 : k;
                for (const TopoDS_Shape& g : mk.Generated(ee.Current()))
                    if (g.ShapeType() == TopAbs_FACE)
                        names->add(g, fid + ":side." + (s.profile ? profileEdgeTag(*s.profile, was, at)
                                                                  : std::to_string(w) + "." + std::to_string(at)));
            }
            break;
        }
        if (!mk.FirstShape().IsNull())
            names->add(mk.FirstShape(), fid + ":start");
        if (!mk.LastShape().IsNull())
            names->add(mk.LastShape(), fid + ":end");
        solids.push_back(mk.Shape());
    }
    NamedShape tool{solids[0], names};
    for (size_t i = 1; i < solids.size(); ++i)
        tool = booleanNamed(BoolOp::Cut, tool, {{solids[i], names}}, fid);
    finishOp(ctx, tool);
}

} // namespace

FeatureType makeRevolveType()
{
    FeatureType t;
    t.type = "revolve";
    t.namePrefix = "Revolve";
    t.dimensions = {{"angle", UnitKind::Angle}, {"angle2", UnitKind::Angle}};
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError("revolve data must be an object");
        required(d, "profiles");
        required(d, "axis");
        validateOp(d);
        const std::string extent = stringOr(d, "extent", "angle");
        if (extent != "angle" && extent != "full")
            throw FeatureError("'extent' must be angle or full");
        if (extent == "angle" && !d.contains("angle"))
            throw FeatureError("missing 'angle'");
        const std::string dir = stringOr(d, "direction", "one");
        if (dir != "one" && dir != "symmetric" && dir != "two")
            throw FeatureError("'direction' must be one, symmetric or two");
        if (dir == "two" && extent == "angle" && !d.contains("angle2"))
            throw FeatureError("'angle2': a two-sided revolve needs it");
    };
    t.references = [](const Json& d) {
        auto r = sketchRefs(d, "profiles");
        for (const auto& s : sketchRefs(d, "axis"))
            r.push_back(s);
        if (d.contains("axis") && d["axis"].is_string()) {
            const std::string a = d["axis"].get<std::string>();
            if (a != "X" && a != "Y" && a != "Z")
                r.push_back(a);
        }
        return r;
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const char* k : {"angle", "angle2"})
            if (d.contains(k))
                visit(d[k], UnitKind::Angle);
        if (d.contains("profiles"))
            profileExprs(d["profiles"], visit);
    };
    t.build = buildRevolve;
    return t;
}

FeatureType makeSweepType()
{
    FeatureType t;
    t.type = "sweep";
    t.namePrefix = "Sweep";
    t.dimensions = {{"twist", UnitKind::Angle}};
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError("sweep data must be an object");
        required(d, "profiles");
        required(d, "path");
        validateOp(d);
        const std::string o = stringOr(d, "orientation", "perpendicular");
        if (o != "perpendicular" && o != "parallel")
            throw FeatureError("'orientation' must be perpendicular or parallel");
    };
    t.references = [](const Json& d) {
        auto r = sketchRefs(d, "profiles");
        for (const char* k : {"path", "guide"})
            for (const auto& s : sketchRefs(d, k))
                r.push_back(s);
        return r;
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        if (d.contains("twist"))
            visit(d["twist"], UnitKind::Angle);
        if (d.contains("profiles"))
            profileExprs(d["profiles"], visit);
    };
    t.build = buildSweep;
    return t;
}

FeatureType makeLoftType()
{
    FeatureType t;
    t.type = "loft";
    t.namePrefix = "Loft";
    t.dimensions = {{"guide_tolerance", UnitKind::Length}};
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object() || !d.contains("sections") || !d["sections"].is_array())
            throw FeatureError("'sections': a loft needs a list of sections");
        validateOp(d);
    };
    t.references = [](const Json& d) {
        auto r = sketchRefs(d, "sections");
        for (const char* k : {"rails", "guides", "centerline"})
            for (const auto& s : sketchRefs(d, k))
                r.push_back(s);
        return r;
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        if (d.contains("guide_tolerance"))
            visit(d["guide_tolerance"], UnitKind::Length);
        if (d.contains("sections"))
            for (Json& s : d["sections"])
                profileExprs(s, visit);
    };
    t.build = buildLoft;
    return t;
}

TopoDS_Wire chainWire(BuildContext& ctx, const Json& refs, const std::string& field)
{
    return chainOf(ctx, refs, field);
}

} // namespace cc::doc::features
