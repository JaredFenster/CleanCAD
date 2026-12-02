// Rib and web: thin walls from open sketch curves, grown until they meet the body.
//
// Rib  {"sketch": <sketch>, "curves": [<curve id>, ...] (default: every non-construction curve),
//       "thickness": <length>, "direction": "symmetric" | "one", "flip": false (one: which side),
//       "flip_depth": false, "extend": true, "bodies": [...]}
//   Thickness across the sketch plane; the wall fills, in the sketch plane, from the curves to
//   the body (the side that closes on it; flip_depth for the other).
// Web  {"sketch", "curves", "thickness": <length>, "depth": <length> | null (to the body),
//       "flip": false, "extend": true, "bodies": [...]}
//   Thickness in the sketch plane, across each curve; depth along the sketch normal (down,
//   against it, unless flip), to the next face when no depth is given.
// Lines are extended (extend) so walls reach the body; the parts outside it are dropped.

#include "Common.h"

#include "cc/doc/Definition.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRep_Tool.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <TopTools_ListOfShape.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <Bnd_Box.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>

#include <cmath>

namespace cc::doc::features {

namespace {

struct Curve2 {
    std::string id;
    TopoDS_Edge edge;
    bool line = false;
    gp_Pnt a, b;
};

std::vector<Curve2> curvesOf(BuildContext& ctx, const Json& d, const SketchGeometry*& sk)
{
    const std::string name = required(d, "sketch").get<std::string>();
    FeaturePtr f = ctx.def.sketchFeature(name);
    auto it = f ? ctx.state.sketches.find(f->id) : ctx.state.sketches.end();
    if (it == ctx.state.sketches.end())
        throw FeatureError("'sketch': '" + name + "' is not built before this feature");
    sk = it->second.get();
    std::vector<std::string> want;
    for (const Json& c : d.value("curves", Json::array()))
        want.push_back(c.get<std::string>());
    std::vector<Curve2> out;
    for (size_t i = 0; i < sk->edges.size(); ++i) {
        if (!want.empty() && std::find(want.begin(), want.end(), sk->edgeCurves[i]) == want.end())
            continue;
        Curve2 c;
        c.id = sk->edgeCurves[i];
        c.edge = sk->edges[i];
        BRepAdaptor_Curve a(c.edge);
        c.line = a.GetType() == GeomAbs_Line;
        c.a = a.Value(a.FirstParameter());
        c.b = a.Value(a.LastParameter());
        out.push_back(c);
    }
    if (out.empty())
        throw FeatureError("'curves': no curves to make walls from");
    return out;
}

// How far a shape goes along a direction (its vertices: walls are planar).
double reach(const TopoDS_Shape& s, const gp_Vec& v)
{
    double m = -1e300;
    for (TopExp_Explorer ex(s, TopAbs_VERTEX); ex.More(); ex.Next()) {
        const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(ex.Current()));
        m = std::max(m, gp_Vec(p.XYZ()).Dot(v));
    }
    return m;
}

struct Limit {
    gp_Vec dir;     // unit
    double far;     // the slab's end along it
};

// The pieces of `slab` outside the bodies that touch a probe (a point beside the curve) and
// stop short of the slab's far ends (a piece reaching one found no body there): the wall.
// a minus b, neither changed (the body is an earlier state's too).
void cutKeeping(BRepAlgoAPI_Cut& cut, const TopoDS_Shape& a, const TopoDS_Shape& b)
{
    TopTools_ListOfShape x, y;
    x.Append(a);
    y.Append(b);
    cut.SetArguments(x);
    cut.SetTools(y);
    cut.SetNonDestructive(true);
    cut.Build();
}

std::vector<TopoDS_Shape> wallPieces(const TopoDS_Shape& slab, const std::vector<const Body*>& bodies,
                                     const std::vector<gp_Pnt>& probes, const std::vector<Limit>& limits, double tol)
{
    TopoDS_Shape rest = slab;
    for (const Body* b : bodies) {
        BRepAlgoAPI_Cut cut;
        cutKeeping(cut, rest, b->shape);
        if (!cut.IsDone())
            throw FeatureError("the wall couldn't be fitted to the body");
        rest = cut.Shape();
    }
    std::vector<TopoDS_Shape> keep;
    for (const auto& s : solidsOf(rest)) {
        bool touches = false;
        for (const auto& p : probes) {
            BRepClass3d_SolidClassifier cls(s, p, 1e-7);
            touches = touches || cls.State() == TopAbs_IN || cls.State() == TopAbs_ON;
        }
        if (!touches)
            continue;
        bool open = false;
        for (const auto& l : limits)
            open = open || reach(s, l.dir) > l.far - tol;
        if (!open)
            keep.push_back(s);
    }
    return keep;
}

TopoDS_Face quad(const gp_Pnt& a, const gp_Pnt& b, const gp_Pnt& c, const gp_Pnt& d)
{
    BRepBuilderAPI_MakePolygon poly(a, b, c, d, true);
    return BRepBuilderAPI_MakeFace(poly.Wire(), true).Face();
}

void buildRib(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const SketchGeometry* sk = nullptr;
    const auto curves = curvesOf(ctx, d, sk);
    const double t = ctx.length(required(d, "thickness"));
    if (!(t > 0))
        throw FeatureError("'thickness' must be above 0");
    const auto bodies = participants(ctx, d);
    std::vector<TopoDS_Shape> all;
    for (const Body* b : bodies)
        all.push_back(b->shape);
    const double L = 2 * boxDiagonal(all) + 20;
    const gp_Vec n(sk->frame.Direction());
    const bool sym = stringOr(d, "direction", "symmetric") == "symmetric";
    const double lo = sym ? -t / 2 : (d.value("flip", false) ? -t : 0), hi = lo + t;
    std::vector<NamedShape> walls;
    for (const auto& c : curves) {
        if (!c.line)
            throw FeatureError("'curves': a rib takes lines (" + c.id + " isn't one)");
        gp_Vec u(c.a, c.b);
        u.Normalize();
        const double ext = d.value("extend", true) ? L : 0;
        const gp_Pnt a = c.a.Translated(u * -ext), b = c.b.Translated(u * ext);
        const gp_Vec m = n.Crossed(u);   // in the sketch plane, across the line
        const gp_Pnt mid((c.a.XYZ() + c.b.XYZ()) / 2);
        std::vector<TopoDS_Shape> found;
        for (int side : {1, -1}) {
            if (d.value("flip_depth", false) == (side == 1) && d.contains("flip_depth"))
                continue;
            const gp_Vec s = m * (side * L);
            const TopoDS_Face strip = quad(a.Translated(n * lo), b.Translated(n * lo), b.Translated(n * lo + s),
                                           a.Translated(n * lo + s));
            const TopoDS_Shape slab = BRepPrimAPI_MakePrism(strip, n * (hi - lo)).Shape();
            const gp_Vec sd = m * side;
            const std::vector<Limit> lim = {{sd, gp_Vec(mid.XYZ()).Dot(sd) + L},
                                            {u, gp_Vec(b.XYZ()).Dot(u)}, {-u, gp_Vec(a.XYZ()).Dot(-u)}};
            const gp_Pnt probe = mid.Translated(m * (side * 1e-3) + n * ((lo + hi) / 2));
            auto pieces = wallPieces(slab, bodies, {probe}, ext > 0 ? lim : std::vector<Limit>{lim[0]}, 1e-3 * L);
            if (!pieces.empty()) {
                found = pieces;
                break;
            }
        }
        if (found.empty())
            throw FeatureError("the rib from " + c.id + " doesn't close on the body (try flip_depth, or extend the line)");
        auto names = std::make_shared<FaceNames>();
        for (const auto& p : found)
            for (TopExp_Explorer ex(p, TopAbs_FACE); ex.More(); ex.Next())
                names->add(ex.Current(), ctx.feature.id + ":rib." + c.id);
        for (const auto& p : found)
            walls.push_back({p, names});
    }
    applyTool(ctx, fuseAllNamed(walls, ctx.feature.id), "join", d);
}

void buildWeb(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const SketchGeometry* sk = nullptr;
    const auto curves = curvesOf(ctx, d, sk);
    const double t = ctx.length(required(d, "thickness"));
    if (!(t > 0))
        throw FeatureError("'thickness' must be above 0");
    const auto bodies = participants(ctx, d);
    std::vector<TopoDS_Shape> all;
    for (const Body* b : bodies)
        all.push_back(b->shape);
    const double L = 2 * boxDiagonal(all) + 20;
    gp_Vec n(sk->frame.Direction());
    if (!d.value("flip", false))
        n.Reverse();   // down into the part, as Fusion
    const bool toNext = !d.contains("depth") || d["depth"].is_null();
    const double depth = toNext ? L : ctx.length(d["depth"]);
    std::vector<NamedShape> walls;
    for (const auto& c : curves) {
        if (!c.line)
            throw FeatureError("'curves': a web takes lines (" + c.id + " isn't one)");
        gp_Vec u(c.a, c.b);
        u.Normalize();
        const double ext = d.value("extend", true) ? L : 0;
        const gp_Pnt a = c.a.Translated(u * -ext), b = c.b.Translated(u * ext);
        const gp_Vec m = gp_Vec(sk->frame.Direction()).Crossed(u) * (t / 2);
        const TopoDS_Face band = quad(a.Translated(-m), b.Translated(-m), b.Translated(m), a.Translated(m));
        const TopoDS_Shape slab = BRepPrimAPI_MakePrism(band, n * depth).Shape();
        const gp_Pnt mid((c.a.XYZ() + c.b.XYZ()) / 2);
        const gp_Vec nd = n.Normalized();
        std::vector<Limit> lim = {{nd, gp_Vec(mid.XYZ()).Dot(nd) + depth}};
        if (ext > 0) {
            lim.push_back({u, gp_Vec(b.XYZ()).Dot(u)});
            lim.push_back({-u, gp_Vec(a.XYZ()).Dot(-u)});
        }
        std::vector<TopoDS_Shape> found;
        if (toNext) {
            found = wallPieces(slab, bodies, {mid.Translated(n * 1e-3)}, lim, 1e-3 * L);
        } else {
            // A set depth: the slab, trimmed to the body's walls along the line.
            TopoDS_Shape rest = slab;
            for (const Body* bb : bodies) {
                BRepAlgoAPI_Cut cut;
                cutKeeping(cut, rest, bb->shape);
                rest = cut.Shape();
            }
            for (const auto& s : solidsOf(rest)) {
                BRepClass3d_SolidClassifier cls(s, mid.Translated(n * 1e-3), 1e-7);
                if (cls.State() == TopAbs_IN || cls.State() == TopAbs_ON)
                    found.push_back(s);
            }
        }
        if (found.empty())
            throw FeatureError("the web from " + c.id + " doesn't close on the body (flip it, or give a depth)");
        auto names = std::make_shared<FaceNames>();
        for (const auto& p : found)
            for (TopExp_Explorer ex(p, TopAbs_FACE); ex.More(); ex.Next())
                names->add(ex.Current(), ctx.feature.id + ":web." + c.id);
        for (const auto& p : found)
            walls.push_back({p, names});
    }
    applyTool(ctx, fuseAllNamed(walls, ctx.feature.id), "join", d);
}

FeatureType wallType(const char* type, const char* prefix, void (*build)(BuildContext&), std::vector<DimensionField> dims)
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.dimensions = std::move(dims);
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object() || !d.contains("sketch") || !d["sketch"].is_string())
            throw FeatureError("'sketch': give the sketch with the curves");
        if (!d.contains("thickness"))
            throw FeatureError("missing 'thickness'");
    };
    t.references = [](const Json& d) { return std::vector<std::string>{d["sketch"].get<std::string>()}; };
    const auto dimsCopy = t.dimensions;
    t.expressions = [dimsCopy](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dimsCopy)
            if (d.contains(dim.key) && !d[dim.key].is_null())
                visit(d[dim.key], dim.unit);
    };
    t.build = build;
    return t;
}

} // namespace

FeatureType makeRibType() { return wallType("rib", "Rib", buildRib, {{"thickness", UnitKind::Length}}); }
FeatureType makeWebType()
{
    return wallType("web", "Web", buildWeb, {{"thickness", UnitKind::Length}, {"depth", UnitKind::Length}});
}

} // namespace cc::doc::features
