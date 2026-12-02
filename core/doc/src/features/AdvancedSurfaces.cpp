#include "Advanced.h"
#include <BRepAdaptor_Curve.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepFill_Filling.hxx>
#include <BRepGProp.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <GeomAPI_Interpolate.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_Surface.hxx>
#include <Poly_Triangulation.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <ShapeFix_Solid.hxx>
#include <TColgp_HArray1OfPnt.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS_Shell.hxx>
#include <map>
#include <set>

namespace cc::doc::features {
namespace {
using namespace advanced;
GeomAbs_Shape continuity(const Json& d)
{
    auto c = d.value("continuity", std::string("position"));
    if (c == "position")
        return GeomAbs_C0;
    if (c == "tangent")
        return GeomAbs_G1;
    if (c == "curvature")
        return GeomAbs_G2;
    throw FeatureError("Continuity must be position, tangent or curvature");
}
TopoDS_Edge interpolated(const std::vector<gp_Pnt>& points)
{
    Handle(TColgp_HArray1OfPnt) p = new TColgp_HArray1OfPnt(1, int(points.size()));
    for (int i = 1; i <= p->Length(); ++i)
        p->SetValue(i, points[i - 1]);
    GeomAPI_Interpolate fit(p, false, 1e-7);
    fit.Perform();
    if (!fit.IsDone())
        throw FeatureError("Surface edge interpolation failed");
    return BRepBuilderAPI_MakeEdge(fit.Curve()).Edge();
}

void boundary(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    auto order = continuity(d);
    BRepFill_Filling fill(3, 20, 3, false, 1e-5, positive(ctx, d, "tolerance", 0.01), 0.01, 0.1, 8, 16);
    std::vector<TopoDS_Face> supports;
    if (d.contains("supports"))
        supports = faces(ctx, d["supports"], "supports");
    size_t boundaryIndex = 0;
    for (const char* key : {"direction1", "direction2"}) {
        const auto& curves = required(d, key);
        if (!curves.is_array() || curves.size() < 2)
            throw FeatureError(std::string(key) + ": select at least two curves, ordered across the surface");
        for (size_t i = 0; i < curves.size(); ++i) {
            bool bound = i == 0 || i + 1 == curves.size();
            for (auto& edge : edgesOf(ctx, curves[i], key)) {
                if (bound && order != GeomAbs_C0) {
                    if (boundaryIndex >= supports.size())
                        throw FeatureError(
                            "Select one support face for each boundary edge to constrain tangency or curvature");
                    fill.Add(edge, supports[boundaryIndex++], order, true);
                } else
                    fill.Add(edge, GeomAbs_C0, bound);
            }
        }
    }
    fill.Build();
    if (!fill.IsDone())
        throw FeatureError("Boundary Surface could not satisfy this curve network");
    auto shape = fill.Face();
    if (!BRepCheck_Analyzer(shape).IsValid())
        throw FeatureError("The curve network produced an invalid boundary surface");
    ctx.record.details["maximum_boundary_error"] = fill.G0Error();
    ctx.addBody(shape);
}

void ruled(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    double length = positive(ctx, d, "distance", 10);
    auto mode = d.value("mode", std::string("normal"));
    TopoDS_Face support;
    Handle(Geom_Surface) surface;
    if (mode == "normal" || mode == "tangent" || mode == "tapered") {
        support = face(ctx, required(d, "face"));
        surface = BRep_Tool::Surface(support);
    }
    if (mode != "normal" && mode != "tangent" && mode != "tapered" && mode != "vector")
        throw FeatureError("Unknown ruled surface mode");
    gp_Dir direction = ctx.direction(d.value("direction", Json("Z")));
    double angle = d.contains("angle") ? ctx.angle(d["angle"]) : 0;
    BRepBuilderAPI_Sewing sew(1e-5);
    for (const auto& ref : required(d, "curves"))
        for (auto& edge : edgesOf(ctx, ref, "curves")) {
            BRepAdaptor_Curve c(edge);
            std::vector<gp_Pnt> points;
            int samples = count(ctx, d, "samples", 129, 9, 1025);
            for (int i = 0; i < samples; ++i) {
                gp_Pnt p;
                gp_Vec tangent;
                c.D1(c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / (samples - 1), p, tangent);
                gp_Vec out(direction);
                if (!surface.IsNull()) {
                    GeomAPI_ProjectPointOnSurf proj(p, surface);
                    if (!proj.NbPoints() || proj.LowerDistance() > 1e-4)
                        throw FeatureError("The edge must lie on the support face");
                    double u, v;
                    proj.LowerDistanceParameters(u, v);
                    gp_Pnt q;
                    gp_Vec su, sv;
                    surface->D1(u, v, q, su, sv);
                    gp_Vec n = su.Crossed(sv);
                    if (n.Magnitude() < 1e-12 || tangent.Magnitude() < 1e-12)
                        throw FeatureError("Ruled Surface encounters a singularity");
                    n.Normalize();
                    if (support.Orientation() == TopAbs_REVERSED)
                        n.Reverse();
                    auto side = tangent.Normalized().Crossed(n).Normalized();
                    out = mode == "normal"    ? n
                          : mode == "tangent" ? side
                                              : gp_Vec(direction) * std::cos(angle) + side * std::sin(angle);
                }
                if (d.value("reverse", false))
                    out.Reverse();
                points.push_back(p.Translated(out.Normalized() * length));
            }
            BRepOffsetAPI_ThruSections loft(false, true, 1e-5);
            loft.AddWire(BRepBuilderAPI_MakeWire(edge).Wire());
            loft.AddWire(BRepBuilderAPI_MakeWire(interpolated(points)).Wire());
            loft.Build();
            if (!loft.IsDone())
                throw FeatureError("Ruled Surface could not extend this edge");
            sew.Add(loft.Shape());
        }
    sew.Perform();
    if (sew.SewedShape().IsNull())
        throw FeatureError("Select at least one edge");
    ctx.addBody(sew.SewedShape());
}

void flatten(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    auto input = face(ctx, required(d, "face"));
    auto f = TopoDS::Face(BRepBuilderAPI_Copy(input).Shape());
    double tol = positive(ctx, d, "tolerance", 0.1);
    BRepMesh_IncrementalMesh tess(f, tol, false, 0.2, true);
    TopLoc_Location location;
    auto mesh = BRep_Tool::Triangulation(f, location);
    if (mesh.IsNull() || !mesh->HasUVNodes())
        throw FeatureError("Could not parameterize this face for flattening");
    int n = mesh->NbNodes();
    if (n > 20000)
        throw FeatureError("Flattening exceeds 20,000 vertices; increase tolerance");
    std::vector<gp_Pnt> source(n);
    std::vector<gp_Pnt2d> points(n);
    auto s = BRep_Tool::Surface(f);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(f, u0, u1, v0, v1);
    gp_Pnt middle;
    gp_Vec du, dv;
    s->D1((u0 + u1) / 2, (v0 + v1) / 2, middle, du, dv);
    for (int i = 0; i < n; ++i) {
        source[i] = mesh->Node(i + 1).Transformed(location.Transformation());
        auto uv = mesh->UVNode(i + 1);
        points[i] = gp_Pnt2d((uv.X() - u0) * du.Magnitude(), (uv.Y() - v0) * dv.Magnitude());
    }
    std::map<std::pair<int, int>, int> counts;
    std::vector<std::array<int, 3>> triangles;
    for (int i = 1; i <= mesh->NbTriangles(); ++i) {
        int a, b, c;
        mesh->Triangle(i).Get(a, b, c);
        --a;
        --b;
        --c;
        triangles.push_back({a, b, c});
        for (auto e : {std::pair{a, b}, std::pair{b, c}, std::pair{c, a}}) {
            if (e.first > e.second)
                std::swap(e.first, e.second);
            ++counts[e];
        }
    }
    struct Edge {
        int a, b;
        double length;
    };
    std::vector<Edge> edges;
    for (const auto& [e, count] : counts)
        edges.push_back({e.first, e.second, source[e.first].Distance(source[e.second])});
    // Minimize edge-length strain while retaining the initial UV orientation. The residual is reported, never hidden.
    int iterations = count(ctx, d, "iterations", 600, 1, 4000);
    for (int pass = 0; pass < iterations; ++pass) {
        std::vector<gp_Vec2d> delta(n);
        std::vector<double> weights(n, 0);
        for (const auto& e : edges) {
            gp_Vec2d v(points[e.a], points[e.b]);
            double len = v.Magnitude();
            if (len < 1e-12)
                continue;
            auto correction = v * ((len - e.length) / len * .5);
            delta[e.a] += correction;
            delta[e.b] -= correction;
            weights[e.a] += 1;
            weights[e.b] += 1;
        }
        for (int i = 1; i < n; ++i)
            if (weights[i])
                points[i].Translate(delta[i] * (0.8 / weights[i]));
    }
    double maxStrain = 0, sum = 0;
    for (const auto& e : edges)
        if (e.length > 1e-12) {
            double strain = points[e.a].Distance(points[e.b]) / e.length - 1;
            maxStrain = std::max(maxStrain, std::abs(strain));
            sum += strain * strain;
        }
    for (const auto& t : triangles) {
        gp_Vec2d a(points[t[0]], points[t[1]]), b(points[t[0]], points[t[2]]);
        if (a.Crossed(b) <= 1e-12)
            throw FeatureError("Flattening folds or collapses this face; split it into smaller patches");
    }
    std::map<int, std::vector<int>> adjacency;
    for (const auto& [e, count] : counts)
        if (count == 1) {
            adjacency[e.first].push_back(e.second);
            adjacency[e.second].push_back(e.first);
        }
    std::set<std::pair<int, int>> visited;
    std::vector<std::pair<double, TopoDS_Wire>> loops;
    for (const auto& [first, nexts] : adjacency)
        for (int next : nexts) {
            auto canonical = [](int a, int b) { return std::pair{std::min(a, b), std::max(a, b)}; };
            if (visited.count(canonical(first, next)))
                continue;
            std::vector<int> loop{first};
            int previous = first, current = next;
            for (int steps = 0; steps <= n; ++steps) {
                visited.insert(canonical(previous, current));
                if (current == first)
                    break;
                loop.push_back(current);
                const auto& adj = adjacency[current];
                if (adj.size() != 2)
                    throw FeatureError("Flattening requires a manifold face boundary");
                int following = adj[0] == previous ? adj[1] : adj[0];
                previous = current;
                current = following;
            }
            if (current != first || loop.size() < 3)
                throw FeatureError("Flattened boundary did not close");
            double area = 0;
            for (size_t i = 0; i < loop.size(); ++i) {
                const auto& a = points[loop[i]];
                const auto& b = points[loop[(i + 1) % loop.size()]];
                area += a.X() * b.Y() - b.X() * a.Y();
            }
            if (area < 0)
                std::reverse(loop.begin(), loop.end());
            BRepBuilderAPI_MakePolygon polygon;
            for (int index : loop)
                polygon.Add(gp_Pnt(points[index].X(), points[index].Y(), 0));
            polygon.Close();
            loops.push_back({std::abs(area), polygon.Wire()});
        }
    if (loops.empty())
        throw FeatureError("The face has no open boundary; split it before flattening");
    std::sort(loops.begin(), loops.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    BRepBuilderAPI_MakeFace result(loops.front().second, true);
    for (size_t i = 1; i < loops.size(); ++i) {
        auto w = loops[i].second;
        w.Reverse();
        result.Add(w);
    }
    if (!result.IsDone() || !BRepCheck_Analyzer(result.Face()).IsValid())
        throw FeatureError("The flattened outline overlaps itself; split the face");
    ctx.record.details = {{"maximum_edge_strain", maxStrain},
                          {"rms_edge_strain", std::sqrt(sum / edges.size())},
                          {"vertices", n},
                          {"boundary_tolerance", tol}};
    ctx.addBody(result.Face());
}
} // namespace

void replaceSculptedFace(BuildContext& ctx, const TopoDS_Face& replacement)
{
    auto hits = ctx.resolve(required(ctx.feature.data, "face"), "face");
    if (hits.size() != 1 || hits[0].topo.size() != 1)
        throw FeatureError("Select exactly one face to reshape");
    Body body = *hits[0].body;
    const auto original = body.topology()->faces(hits[0].topo[0] + 1);
    double tolerance = advanced::positive(ctx, ctx.feature.data, "tolerance", 0.01);
    BRepBuilderAPI_Sewing sew(tolerance);
    for (TopExp_Explorer e(body.shape, TopAbs_FACE); e.More(); e.Next())
        if (!e.Current().IsSame(original))
            sew.Add(e.Current());
    sew.Add(replacement);
    sew.Perform();
    auto shape = sew.SewedShape();
    Handle(ShapeBuild_ReShape) repairs;
    if (!body.isSurface()) {
        if (shape.ShapeType() != TopAbs_SHELL)
            throw FeatureError("The reshaped face does not close the original body");
        auto solid = BRepBuilderAPI_MakeSolid(TopoDS::Shell(shape)).Solid();
        ShapeFix_Solid fix(solid);
        fix.Perform();
        shape = fix.Solid();
        repairs = fix.Context();
    }
    if (!BRepCheck_Analyzer(shape).IsValid())
        throw FeatureError("The reshaped face produces invalid geometry; reduce the displacement");
    Handle(BRepTools_History) history = new BRepTools_History;
    for (TopExp_Explorer faces(body.shape, TopAbs_FACE); faces.More(); faces.Next()) {
        TopoDS_Shape changed = faces.Current().IsSame(original) ? replacement : faces.Current();
        if (sew.IsModified(changed))
            changed = sew.Modified(changed);
        else if (sew.IsModifiedSubShape(changed))
            changed = sew.ModifiedSubShape(changed);
        if (!repairs.IsNull())
            changed = repairs->Apply(changed);
        for (TopExp_Explorer mapped(changed, TopAbs_FACE); mapped.More(); mapped.Next())
            if (!mapped.Current().IsSame(faces.Current()))
                history->AddModified(faces.Current(), mapped.Current());
    }
    ctx.setBody(body, {shape, propagateNames(shape, {body.named()}, history, ctx.feature.id, "reshape")});
}

void buildSculptedFace(BuildContext& ctx, bool dome)
{
    using namespace advanced;
    const auto& d = ctx.feature.data;
    const auto hits = ctx.resolve(required(d, "face"), "face");
    if (hits.size() != 1 || hits[0].topo.size() != 1)
        throw FeatureError("Select exactly one face");
    const auto f = TopoDS::Face(hits[0].body->topology()->faces(hits[0].topo[0] + 1));
    int wires = 0;
    for (TopExp_Explorer edges(f, TopAbs_WIRE); edges.More(); edges.Next())
        ++wires;
    if (wires != 1)
        throw FeatureError("Reshape a face with one closed boundary; split faces with holes first");
    auto s = BRep_Tool::Surface(f);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(f, u0, u1, v0, v1);
    BRepFill_Filling fill(3, 20, 3, false, 1e-5, positive(ctx, d, "tolerance", 0.01), 0.01, 0.1, 8, 16);
    auto order = dome ? GeomAbs_C0 : continuity(d);
    for (TopExp_Explorer e(f, TopAbs_EDGE); e.More(); e.Next()) {
        if (order == GeomAbs_C0)
            fill.Add(TopoDS::Edge(e.Current()), order);
        else
            fill.Add(TopoDS::Edge(e.Current()), f, order);
    }
    if (dome) {
        gp_Pnt p;
        gp_Vec du, dv;
        s->D1((u0 + u1) / 2, (v0 + v1) / 2, p, du, dv);
        auto n = du.Crossed(dv).Normalized();
        if (f.Orientation() == TopAbs_REVERSED)
            n.Reverse();
        fill.Add(p.Translated(n * ctx.length(required(d, "height"))));
    } else {
        if (!d.contains("controls") || !d["controls"].is_array() || d["controls"].empty() || d["controls"].size() > 500)
            throw FeatureError("Give between 1 and 500 control points");
        for (const auto& row : required(d, "controls")) {
            if (!row.is_array() || row.size() != 5)
                throw FeatureError("Control rows contain U, V, dX, dY, dZ");
            double u = ctx.number(row[0]), v = ctx.number(row[1]);
            if (u <= 0 || u >= 1 || v <= 0 || v >= 1)
                throw FeatureError("Control points must be inside the face (0 < U,V < 1)");
            BRepClass_FaceClassifier inside(f, gp_Pnt2d(u0 + (u1 - u0) * u, v0 + (v1 - v0) * v), 1e-7);
            if (inside.State() != TopAbs_IN)
                throw FeatureError("A control point is outside the trimmed face");
            auto p = s->Value(u0 + (u1 - u0) * u, v0 + (v1 - v0) * v);
            fill.Add(p.Translated(gp_Vec(ctx.length(row[2]), ctx.length(row[3]), ctx.length(row[4]))));
        }
    }
    fill.Build();
    if (!fill.IsDone())
        throw FeatureError("The face cannot satisfy these shape constraints");
    ctx.record.details["boundary_error"] = fill.G0Error();
    replaceSculptedFace(ctx, fill.Face());
}

FeatureType makeAdvancedSurfaceType()
{
    FeatureType t;
    t.type = "surface_advanced";
    t.namePrefix = "Surface";
    t.dimensions = {{"distance", UnitKind::Length}, {"tolerance", UnitKind::Length}, {"angle", UnitKind::Angle}};
    t.build = [](BuildContext& c) {
        auto kind = c.feature.data.value("kind", "");
        if (kind == "boundary")
            boundary(c);
        else if (kind == "ruled")
            ruled(c);
        else if (kind == "flatten")
            flatten(c);
        else if (kind == "freeform")
            buildSculptedFace(c, false);
        else
            throw FeatureError("Unknown surface operation");
    };
    t.validate = [](const Json& d, const Definition&) { required(d, "kind"); };
    t.references = advanced::references;
    auto dims = t.dimensions;
    t.expressions = [dims](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dims)
            if (d.contains(dim.key))
                visit(d[dim.key], dim.unit);
        if (d.contains("controls"))
            for (auto& row : d["controls"])
                for (size_t i = 0; i < row.size(); ++i)
                    visit(row[i], i < 2 ? UnitKind::Unitless : UnitKind::Length);
    };
    return t;
}
} // namespace cc::doc::features
