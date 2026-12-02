// Projected geometry: a body's edges, faces, silhouettes or section on a sketch plane, as fixed sketch curves (Fusion's
// Project and Intersect). docs/solidcraft/projection.md: what each mode gathers (4.4), the exact projection and the clean
// pass (ProjectCurves.cpp), ids that stay (4.7), the cache (4.8), and older sketches (4.9, SketchProjectLegacy.cpp).

#include "SketchData.h"

#include "ProjectCurves.h"

#include "cc/doc/Naming.h"
#include "cc/doc/SketchTools.h"
#include "cc/doc/Assembly.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <TopoDS_Compound.hxx>
#include <ElSLib.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Pln.hxx>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

namespace cc::doc::features {

namespace {

using P2 = std::array<double, 2>;

std::array<double, 2> onPlane(const gp_Pln& pln, const gp_Pnt& p)
{
    double u, v;
    ElSLib::Parameters(pln, p, u, v);
    return {u, v};
}
double dist(P2 a, P2 b) { return std::hypot(a[0] - b[0], a[1] - b[1]); }

} // namespace

void bindProjections(Json& projections, const ModelState& state)
{
    if (!projections.is_array())
        return;
    for (Json& pj : projections) {
        for (const char* key : {"sketch", "axis"})
        if (auto sk = pj.find(key); sk != pj.end() && sk->is_string()) {
            const std::string source = sk->get<std::string>();
            if (const size_t at = source.find('@'); at != std::string::npos) {
                pj["occurrence"] = source.substr(at + 1);
                pj[key] = source.substr(0, at);
            }
        }
        std::string bodyId = pj.value("body", std::string());
        // Picked in an occurrence ("<body>@<path>"): the path goes beside it.
        if (const size_t at = bodyId.find('@'); at != std::string::npos) {
            pj["occurrence"] = bodyId.substr(at + 1);
            bodyId.resize(at);
            pj["body"] = bodyId;
        }
        const Body* b = state.body(bodyId);
        if (!b)
            continue;   // reported when it builds
        if (pj.contains("edges") && pj["edges"].is_array())
            for (Json& e : pj["edges"])
                if (e.is_number_integer())
                    e = makeReference(*b, RefKind::Edge, e.get<int>());
        if (pj.contains("face") && pj["face"].is_number_integer())
            pj["face"] = makeReference(*b, RefKind::Face, pj["face"].get<int>());
        if (pj.contains("faces") && pj["faces"].is_array())   // (an intersect's faces)
            for (Json& f : pj["faces"])
                if (f.is_number_integer())
                    f = makeReference(*b, RefKind::Face, f.get<int>());
        if (pj.contains("vertices") && pj["vertices"].is_array())
            for (Json& v : pj["vertices"])
                if (v.is_number_integer())
                    v = makeReference(*b, RefKind::Vertex, v.get<int>());
    }
}

namespace {
double rounded(double v)
{
    const double r = std::round(v * 1e9) / 1e9;
    return r == 0 ? 0.0 : r;   // (no -0)
}
Json uv(const std::array<double, 2>& p)
{
    return Json::array({rounded(p[0]), rounded(p[1])});
}
P2 readUv(const Json& j)
{
    return {j.at(0).get<double>(), j.at(1).get<double>()};
}
} // namespace

Json projectedCurveJson(const ProjectedCurve& c)
{
    Json pts = Json::array();
    for (const auto& p : c.points)
        pts.push_back(uv(p));
    Json j{{"kind", c.kind}, {"points", std::move(pts)}};
    if (c.kind == "circle" || c.kind == "arc" || c.kind == "ellipse") {
        j["center"] = uv(c.center);
        j["radius"] = rounded(c.radius);
    }
    if (c.kind == "ellipse")
        j["major"] = uv(c.major);
    if (c.kind == "conic") {
        j["apex"] = uv(c.apex);
        j["rho"] = c.rho;
    }
    if (c.kind == "bspline") {
        j["degree"] = c.degree;
        j["knots"] = c.knots;
        if (!c.weights.empty())
            j["weights"] = c.weights;
    }
    if (c.construction)
        j["construction"] = true;
    return j;
}

ProjectedCurve projectedCurveFrom(const Json& j)
{
    ProjectedCurve c;
    c.kind = j.value("kind", std::string("line"));
    for (const Json& p : j.value("points", Json::array()))
        c.points.push_back({p.at(0).get<double>(), p.at(1).get<double>()});
    if (j.contains("center"))
        c.center = readUv(j["center"]);
    if (j.contains("major"))
        c.major = readUv(j["major"]);
    if (j.contains("apex"))
        c.apex = readUv(j["apex"]);
    c.radius = j.value("radius", 0.0);
    c.rho = j.value("rho", 0.5);
    c.degree = j.value("degree", 3);
    if (j.contains("knots") && j["knots"].is_array())
        c.knots = j["knots"].get<std::vector<double>>();
    if (j.contains("weights") && j["weights"].is_array())
        c.weights = j["weights"].get<std::vector<double>>();
    c.construction = j.value("construction", false);
    c.k = j.value("k", -1);   // (a projection frozen with its link off: the ids it had)
    const bool whole =
        (c.kind == "line" && c.points.size() == 2) || (c.kind == "arc" && c.points.size() == 2 && c.radius > 0) ||
        (c.kind == "point" && c.points.size() == 1) || (c.kind == "fit_spline" && c.points.size() >= 2) ||
        (c.kind == "circle" && c.radius > 0) || (c.kind == "ellipse" && c.radius > 0 && dist(c.major, c.center) > 0) ||
        (c.kind == "conic" && c.points.size() == 2 && c.rho > 0 && c.rho < 1) ||
        (c.kind == "bspline" && c.points.size() >= 2 && c.degree >= 1 && c.knots.size() == c.points.size() + size_t(c.degree) + 1 &&
         (c.weights.empty() || c.weights.size() == c.points.size()));
    if (!whole)
        throw FeatureError("a stored curve that isn't whole: " + j.dump());
    return c;
}

std::vector<ProjectedCurve> sketchCurvesOf(const SketchGeometry& g)
{
    // The sketch's edges lie in its plane: each comes out exactly as it is (an ellipse an ellipse, a spline its own
    // B-spline), in the sketch's coordinates.
    std::vector<ProjectedCurve> out;
    const gp_Pln pln(g.frame);
    const ProjectTolerance tol;
    for (const TopoDS_Edge& e : g.edges)
        projectEdge(e, pln, tol, "", out, false);
    const size_t solid = out.size();
    for (const TopoDS_Edge& e : g.construction)
        projectEdge(e, pln, tol, "", out, false);
    for (size_t i = solid; i < out.size(); ++i)
        out[i].construction = true;
    // Elliptical arcs as conics, as everywhere else.
    {
        CleanOptions opt;
        opt.merge = false;
        opt.keepPoints = true;
        std::vector<ProjectedCurve> fixed;
        for (ProjectedCurve& c : out) {
            if (c.kind != "earc") {
                fixed.push_back(std::move(c));
                continue;
            }
            std::vector<ProjectedCurve> one{c};
            cleanProjection(one, tol, opt);
            for (ProjectedCurve& q : one) {
                q.construction = c.construction;
                q.tag.clear();
                fixed.push_back(std::move(q));
            }
        }
        out = std::move(fixed);
    }
    // Points on their own (a sketch point), not the ends of curves.
    if (g.solved) {
        std::set<std::string> used;
        for (const auto& cv : g.solved->curves)
            for (const std::string* p : {&cv.a, &cv.b, &cv.center, &cv.handle0, &cv.handle1, &cv.apex})
                if (!p->empty())
                    used.insert(*p);
        for (const auto& cv : g.solved->curves)
            for (const std::string& p : cv.poles)
                used.insert(p);
        for (const auto& p : g.solved->points)
            if (!used.count(p.id) && !g.solved->isBuiltin(p.id)) {
                ProjectedCurve pc;
                pc.kind = "point";
                pc.points = {{{p.x, p.y}}};
                out.push_back(pc);
            }
    }
    return out;
}

// ---- Gathering, by mode ---------------------------------------------------------------------

namespace {

// One surface: the same one (handle and place), or the same plane, cylinder, cone, sphere or torus.
bool sameSurface(const TopoDS_Face& a, const TopoDS_Face& b)
{
    TopLoc_Location la, lb;
    const Handle(Geom_Surface) sa = BRep_Tool::Surface(a, la), sb = BRep_Tool::Surface(b, lb);
    if (!sa.IsNull() && sa == sb && la.IsEqual(lb))
        return true;
    const BRepAdaptor_Surface A(a, false), B(b, false);
    if (A.GetType() != B.GetType())
        return false;
    const double t = 1e-7;
    auto sameAxis = [&](const gp_Ax1& x, const gp_Ax1& y) {
        return x.Direction().IsParallel(y.Direction(), 1e-9) && gp_Lin(x).Distance(y.Location()) < t;
    };
    switch (A.GetType()) {
    case GeomAbs_Plane: {
        const gp_Pln p = A.Plane(), q = B.Plane();
        return p.Axis().Direction().IsParallel(q.Axis().Direction(), 1e-9) && p.Distance(q.Location()) < t;
    }
    case GeomAbs_Cylinder:
        return std::abs(A.Cylinder().Radius() - B.Cylinder().Radius()) < t && sameAxis(A.Cylinder().Axis(), B.Cylinder().Axis());
    case GeomAbs_Cone:
        return A.Cone().Apex().Distance(B.Cone().Apex()) < t && std::abs(A.Cone().SemiAngle() - B.Cone().SemiAngle()) < 1e-9 &&
               sameAxis(A.Cone().Axis(), B.Cone().Axis());
    case GeomAbs_Sphere:
        return A.Sphere().Location().Distance(B.Sphere().Location()) < t && std::abs(A.Sphere().Radius() - B.Sphere().Radius()) < t;
    case GeomAbs_Torus:
        return A.Torus().Location().Distance(B.Torus().Location()) < t && sameAxis(A.Torus().Axis(), B.Torus().Axis()) &&
               std::abs(A.Torus().MajorRadius() - B.Torus().MajorRadius()) < t &&
               std::abs(A.Torus().MinorRadius() - B.Torus().MinorRadius()) < t;
    default:
        return false;
    }
}

// An edge that isn't one you'd see: degenerate, a seam (closed on its face), or where a surface made in pieces is cut
// (two faces of one surface: a cylinder in halves).
bool hiddenEdge(const Topology& t, int i)
{
    const TopoDS_Edge e = TopoDS::Edge(t.edges(i + 1));
    if (BRep_Tool::Degenerated(e))
        return true;
    const auto& fs = t.edgeFaces[size_t(i)];
    for (int f : fs)
        if (BRep_Tool::IsClosed(e, TopoDS::Face(t.faces(f + 1))))
            return true;
    return fs.size() == 2 && fs[0] != fs[1] && sameSurface(TopoDS::Face(t.faces(fs[0] + 1)), TopoDS::Face(t.faces(fs[1] + 1)));
}

// A face and the faces it's one surface with, joined across edges.
std::vector<int> wholeSurface(const Topology& t, int face)
{
    std::vector<int> out{face};
    std::set<int> seen{face};
    for (size_t k = 0; k < out.size(); ++k)
        for (int nb : t.faceNeighbors[size_t(out[k])])
            if (!seen.count(nb) && sameSurface(TopoDS::Face(t.faces(out[k] + 1)), TopoDS::Face(t.faces(nb + 1)))) {
                seen.insert(nb);
                out.push_back(nb);
            }
    std::sort(out.begin(), out.end());
    return out;
}

void gatherFaces(const Topology& t, const std::vector<int>& faces, const gp_Pln& pln, const ProjectTolerance& tol,
                 std::vector<ProjectedCurve>& out, bool allEdges)
{
    std::set<int> edges;
    if (allEdges) {
        for (int i = 0; i < t.edges.Extent(); ++i)
            edges.insert(i);
    } else {
        for (int f : faces)
            for (TopExp_Explorer ex(t.faces(f + 1), TopAbs_EDGE); ex.More(); ex.Next())
                if (const int i = t.edges.FindIndex(ex.Current()); i > 0)
                    edges.insert(i - 1);
    }
    for (int i : edges)
        if (!hiddenEdge(t, i))
            projectEdge(TopoDS::Edge(t.edges(i + 1)), pln, tol, "e:" + t.edgeKeyText(i), out, false);
    std::vector<TopoDS_Face> other;
    for (int f : faces) {
        const TopoDS_Face face = TopoDS::Face(t.faces(f + 1));
        if (hasAnalyticSilhouette(face, pln))
            projectSilhouettes(face, pln, tol, "s:" + t.primary(f), out);
        else
            other.push_back(face);
    }
    projectOutlines(other, pln, tol, "h", out);
}

// The projection itself, tagged and cleaned, without ids.
std::vector<ProjectedCurve> computePieces(const ModelState& state, const Json& projection, const gp_Pln& pln)
{
    std::vector<ProjectedCurve> out;
    const std::string pid = projection.value("id", std::string());
    if (projection.contains("sketch")) {
        const std::string source = projection.at("sketch").get<std::string>();
        const auto it = state.sketches.find(source);
        if (it == state.sketches.end() || !it->second || !it->second->solved)
            throw FeatureError("projection " + pid + ": no sketch '" + source + "' before this sketch");
        const auto& g = *it->second;
        const bool whole = projection.value("whole", false);
        std::set<std::string> curves, points, foundCurves;
        for (const auto& id : projection.value("curve_ids", Json::array()))
            curves.insert(id.get<std::string>());
        for (const auto& id : projection.value("point_ids", Json::array()))
            points.insert(id.get<std::string>());
        const auto addEdges = [&](const std::vector<TopoDS_Edge>& edges, const std::vector<std::string>& ids, bool construction) {
            for (size_t i = 0; i < edges.size() && i < ids.size(); ++i) {
                if (!whole && !curves.count(ids[i]))
                    continue;
                const auto tol = projectTolerance(edges[i]);
                std::vector<ProjectedCurve> pieces;
                projectEdge(edges[i], pln, tol, "curve:" + ids[i], pieces, true);
                CleanOptions options;
                options.keepPoints = true;
                options.merge = false;
                cleanProjection(pieces, tol, options);
                for (auto& piece : pieces) {
                    piece.construction = construction;
                    out.push_back(std::move(piece));
                }
                foundCurves.insert(ids[i]);
            }
        };
        addEdges(g.edges, g.edgeCurves, false);
        addEdges(g.construction, g.constructionCurves, true);
        for (const auto& id : foundCurves)
            curves.erase(id);
        if (!curves.empty())
            throw FeatureError("projection " + pid + ": no curve '" + *curves.begin() + "' in sketch '" + source + "'");
        if (whole) {
            std::set<std::string> used;
            for (const auto& curve : g.solved->curves) {
                for (const std::string* p : {&curve.a, &curve.b, &curve.center, &curve.handle0, &curve.handle1, &curve.apex})
                    used.insert(*p);
                used.insert(curve.poles.begin(), curve.poles.end());
            }
            for (const auto& point : g.solved->points)
                if (!g.solved->isBuiltin(point.id) && !used.count(point.id))
                    points.insert(point.id);
        }
        for (const auto& id : points) {
            const auto* point = g.solved->point(id);
            if (!point)
                throw FeatureError("projection " + pid + ": no point '" + id + "' in sketch '" + source + "'");
            ProjectedCurve piece;
            piece.kind = "point";
            piece.tag = "point:" + id;
            const gp_Pnt world = g.frame.Location().Translated(gp_Vec(g.frame.XDirection()) * point->x +
                                                              gp_Vec(g.frame.YDirection()) * point->y);
            piece.points = {onPlane(pln, world)};
            out.push_back(std::move(piece));
        }
        return out;
    }
    const std::string bodyId = projection.value("body", std::string());
    const Body* body = state.body(bodyId);
    auto needBody = [&]() -> const Body& {
        if (!body)
            throw FeatureError("projection " + pid + ": no body '" + bodyId + "' before this sketch");
        return *body;
    };
    // A reference (or the Phase 3 index) to its body and topology indices.
    auto element = [&](const Json& ref, RefKind kind) -> std::pair<const Body*, std::vector<int>> {
        if (ref.is_number_integer()) {
            const Body& b = needBody();
            const auto t = b.topology();
            const int i = ref.get<int>();
            const auto& map = kind == RefKind::Edge ? t->edges : kind == RefKind::Vertex ? t->vertices : t->faces;
            if (i < 0 || i >= map.Extent())
                throw FeatureError("projection " + pid + ": no " + refKindName(kind) + " " + std::to_string(i));
            return {&b, {i}};
        }
        const Resolved r = resolveReference(state, ref);
        if (!r.ok())
            throw FeatureError("projection " + pid + ": " + r.message);
        return {state.body(r.body), r.topo};
    };
    if (projection.contains("edges")) {
        std::vector<ProjectedCurve> got;
        ProjectTolerance tol;
        int i = 0;
        for (const Json& v : projection["edges"]) {
            const auto [b, topo] = element(v, RefKind::Edge);
            tol = projectTolerance(b->shape);
            const auto t = b->topology();
            int n = 0;
            for (int e : topo)
                projectEdge(TopoDS::Edge(t->edges(e + 1)), pln, tol, "r" + std::to_string(i) + "." + std::to_string(n++), got, true);
            ++i;
        }
        CleanOptions opt;
        opt.keepPoints = true;
        opt.merge = false;
        cleanProjection(got, tol, opt);
        out.insert(out.end(), got.begin(), got.end());
    }
    // Points alone: a body's corners, each a fixed point of the sketch.
    if (projection.contains("vertices")) {
        int i = 0;
        for (const Json& v : projection["vertices"]) {
            const auto [b, topo] = element(v, RefKind::Vertex);
            const auto t = b->topology();
            int n = 0;
            for (int x : topo) {
                ProjectedCurve pc;
                pc.kind = "point";
                pc.points = {onPlane(pln, BRep_Tool::Pnt(TopoDS::Vertex(t->vertices(x + 1))))};
                pc.tag = "v" + std::to_string(i) + "." + std::to_string(n++);
                out.push_back(pc);
            }
            ++i;
        }
    }
    if (projection.value("intersect", false)) {
        const Body& b = needBody();
        // Fusion's Intersect: where the body (or only those of its faces given) cuts the sketch plane. The section's edges
        // lie in it: as they are.
        TopoDS_Shape cut = b.shape;
        if (projection.contains("faces") && projection["faces"].is_array() && !projection["faces"].empty()) {
            TopoDS_Compound c;
            BRep_Builder builder;
            builder.MakeCompound(c);
            const auto bt = b.topology();
            for (const Json& f : projection["faces"]) {
                const auto [fb, topo] = element(f, RefKind::Face);
                if (fb != &b)
                    throw FeatureError("projection " + pid + ": its faces must be of its body");
                for (int x : topo)
                    builder.Add(c, bt->faces(x + 1));
            }
            cut = c;
        }
        BRepAlgoAPI_Section section(cut, pln, false);
        section.ComputePCurveOn1(false);
        section.Approximation(true);
        section.Build();
        if (!section.IsDone())
            throw FeatureError("projection " + pid + ": the plane can't cut the body");
        const ProjectTolerance tol = projectTolerance(b.shape);
        const auto t = b.topology();
        std::vector<ProjectedCurve> got;
        for (TopExp_Explorer ex(section.Shape(), TopAbs_EDGE); ex.More(); ex.Next()) {
            const TopoDS_Edge e = TopoDS::Edge(ex.Current());
            TopoDS_Shape face;
            std::string tag = "x:";
            if (section.HasAncestorFaceOn1(e, face))
                if (const int fi = t->faces.FindIndex(face); fi > 0)
                    tag += t->primary(fi - 1);
            projectEdge(e, pln, tol, tag, got, false);
        }
        cleanProjection(got, tol, CleanOptions{});
        out.insert(out.end(), got.begin(), got.end());
    }
    if (projection.contains("face")) {
        const auto [b, topo] = element(projection["face"], RefKind::Face);
        const auto t = b->topology();
        const ProjectTolerance tol = projectTolerance(b->shape);
        std::set<int> faces;
        for (int f : topo)
            for (int g : wholeSurface(*t, f))
                faces.insert(g);
        std::vector<ProjectedCurve> got;
        gatherFaces(*t, std::vector<int>(faces.begin(), faces.end()), pln, tol, got, false);
        cleanProjection(got, tol, CleanOptions{});
        out.insert(out.end(), got.begin(), got.end());
    }
    const bool outline = projection.value("outline", false);
    if (projection.value("whole", false) || outline) {
        // Fusion's Project with the Bodies filter: every edge of the body you'd see, and its faces' silhouettes, once.
        // Outline: only what bounds its shadow.
        const Body& b = needBody();
        const auto t = b.topology();
        const ProjectTolerance tol = projectTolerance(b.shape);
        std::vector<int> faces(size_t(t->faces.Extent()));
        for (size_t i = 0; i < faces.size(); ++i)
            faces[i] = int(i);
        std::vector<ProjectedCurve> got;
        gatherFaces(*t, faces, pln, tol, got, true);
        CleanOptions opt;
        if (outline) {
            opt.outlineOf = &b.shape;
            opt.plane = &pln;
        }
        cleanProjection(got, tol, opt);
        out.insert(out.end(), got.begin(), got.end());
    }
    return out;
}

// ---- The cache ------------------------------------------------------------------------------

struct CacheEntry {
    std::string key;
    std::vector<ProjectedCurve> pieces;
    std::vector<std::shared_ptr<const Body>> keep;   // the bodies, so their shapes' and names' addresses aren't reused meanwhile
    std::shared_ptr<const SketchGeometry> sketch;   // likewise for a linked source sketch
};
std::mutex g_cacheMutex;
std::list<CacheEntry> g_cache;   // most recent first
std::atomic<long> g_misses{0}, g_hits{0};
constexpr size_t kCacheSize = 64;

std::string cacheKey(const char* what, const ModelState& state, const Json& projection, const gp_Pln& pln,
                     std::vector<std::shared_ptr<const Body>>& keep)
{
    Json j = projection;
    j.erase("made");
    j.erase("id");
    std::ostringstream os;
    os.precision(17);
    os << what << '|' << j.dump() << '|';
    const gp_Ax3& a = pln.Position();
    for (const gp_XYZ& v : {a.Location().XYZ(), a.Direction().XYZ(), a.XDirection().XYZ(), a.YDirection().XYZ()})
        os << v.X() << ',' << v.Y() << ',' << v.Z() << ';';
    // The bodies it names (itself, and in its references): each one's shape, where it is, and its names.
    const std::string text = j.dump();
    if (const auto source = j.find("sketch"); source != j.end() && source->is_string())
        if (const auto sk = state.sketches.find(source->get<std::string>()); sk != state.sketches.end())
            os << "sketch@" << static_cast<const void*>(sk->second.get()) << ';';
    for (const auto& bp : state.bodies) {
        const Body& b = *bp;
        if (b.shape.IsNull() || text.find("\"" + b.id + "\"") == std::string::npos)
            continue;
        os << b.id << '@' << static_cast<const void*>(b.shape.TShape().get()) << ':' << int(b.shape.Orientation()) << ':'
           << static_cast<const void*>(b.names.get()) << ':';
        const gp_Trsf t = b.shape.Location().Transformation();
        for (int r = 1; r <= 3; ++r)
            for (int c = 1; c <= 4; ++c)
                os << t.Value(r, c) << ',';
        os << ';';
        keep.push_back(bp);
    }
    return os.str();
}

template <class F>
std::vector<ProjectedCurve> cached(const char* what, const ModelState& state, const Json& projection, const gp_Pln& pln, F&& compute)
{
    std::vector<std::shared_ptr<const Body>> keep;
    const std::string key = cacheKey(what, state, projection, pln, keep);
    {
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        for (auto it = g_cache.begin(); it != g_cache.end(); ++it)
            if (it->key == key) {
                g_cache.splice(g_cache.begin(), g_cache, it);
                ++g_hits;
                return g_cache.front().pieces;
            }
    }
    ++g_misses;
    std::vector<ProjectedCurve> pieces = compute();
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    std::shared_ptr<const SketchGeometry> sketch;
    if (const auto source = projection.find("sketch"); source != projection.end() && source->is_string())
        if (const auto sk = state.sketches.find(source->get<std::string>()); sk != state.sketches.end())
            sketch = sk->second;
    g_cache.push_front({key, pieces, keep, std::move(sketch)});
    while (g_cache.size() > kCacheSize)
        g_cache.pop_back();
    return pieces;
}

// ---- Ids that stay (4.7) --------------------------------------------------------------------

// What "made" keeps of a curve: its defining points (ends, centre, major end, apex; a spline's ends and middle).
std::vector<P2> definingPoints(const ProjectedCurve& c)
{
    if (c.kind == "line" || c.kind == "point")
        return c.points;
    if (c.kind == "arc")
        return {c.center, c.points[0], c.points[1]};
    if (c.kind == "circle")
        return {c.center};
    if (c.kind == "ellipse")
        return {c.center, c.major};
    if (c.kind == "conic")
        return {c.points[0], c.points[1], c.apex};
    if (c.kind == "bspline") {
        const auto s = sampleProjected(c, 2);
        return {s.front(), s[1], s.back()};
    }
    return c.points;
}
bool orientable(const std::string& kind) { return kind == "line" || kind == "conic" || kind == "bspline"; }

void reverse(ProjectedCurve& c)
{
    std::reverse(c.points.begin(), c.points.end());
    if (c.kind == "bspline") {
        std::reverse(c.weights.begin(), c.weights.end());
        std::reverse(c.knots.begin(), c.knots.end());
        for (double& k : c.knots)
            k = 1 - k;
    }
}

struct Made {
    int k = 0;
    std::string tag, kind;
    std::vector<P2> at;
    double r = 0;
    const ProjectedCurve* legacy = nullptr;   // an older file's: the whole curve the old projector gave
    bool used = false;
};

// How far a curve is from a "made" entry: the defining points (either way round, where that's the same), or, against an
// older file's curve, the curves' samples. A large number when they can't be the same.
double distance(const ProjectedCurve& c, const Made& m, bool& reversed)
{
    reversed = false;
    constexpr double kNo = 1e300;
    if (m.legacy) {
        const std::string& lk = m.legacy->kind;
        const bool point = c.kind == "point", lpoint = lk == "point";
        if (point != lpoint)
            return kNo;
        if (lk != c.kind && lk != "fit_spline")
            return kNo;
        const auto a = sampleProjected(c, 24), b = sampleProjected(*m.legacy, 24);
        auto oneWay = [](const std::vector<P2>& x, const std::vector<P2>& y) {
            double worst = 0;
            for (const P2& p : x) {
                double best = 1e300;
                for (size_t i = 0; i + 1 < y.size(); ++i) {
                    const P2 d{y[i + 1][0] - y[i][0], y[i + 1][1] - y[i][1]};
                    const double l2 = d[0] * d[0] + d[1] * d[1];
                    const double t = l2 > 0 ? std::clamp(((p[0] - y[i][0]) * d[0] + (p[1] - y[i][1]) * d[1]) / l2, 0.0, 1.0) : 0.0;
                    best = std::min(best, dist(p, {y[i][0] + d[0] * t, y[i][1] + d[1] * t}));
                }
                if (y.size() == 1)
                    best = dist(p, y[0]);
                worst = std::max(worst, best);
            }
            return worst;
        };
        if (orientable(c.kind) && !m.legacy->points.empty() && !c.points.empty())
            reversed = dist(c.points.front(), m.legacy->points.front()) > dist(c.points.back(), m.legacy->points.front());
        return std::max(oneWay(a, b), oneWay(b, a));
    }
    if (m.kind != c.kind)
        return kNo;
    const std::vector<P2> at = definingPoints(c);
    if (at.size() != m.at.size())
        return kNo;
    auto cost = [&](bool rev) {
        double worst = 0;
        for (size_t i = 0; i < at.size(); ++i) {
            size_t j = i;
            if (rev && i < 2 && (c.kind == "line" || c.kind == "conic"))
                j = 1 - i;
            if (rev && c.kind == "bspline")
                j = at.size() - 1 - i;
            worst = std::max(worst, dist(at[i], m.at[j]));
        }
        return worst + std::abs(c.radius - m.r);
    };
    const double fwd = cost(false);
    if (!orientable(c.kind))
        return fwd;
    const double back = cost(true);
    reversed = back < fwd;
    return std::min(fwd, back);
}

void addLegacyAliases(ProjectedCurve& c, const ProjectedCurve& old)
{
    // An older fit spline's end points were ".0" and ".<last>": the new curve's ends are ".0" and ".1".
    if (old.kind != "fit_spline" || old.points.size() < 2)
        return;
    const bool closed = old.points.front() == old.points.back();
    const int last = int(old.points.size()) - 1;
    if (closed || !(c.kind == "line" || c.kind == "arc" || c.kind == "conic" || c.kind == "bspline"))
        return;
    const P2 a = c.points.front(), b = c.points.back();
    const P2 oa = old.points.front(), ob = old.points.back();
    // Which of the new ends each old end is nearer.
    const std::string first = dist(oa, a) <= dist(oa, b) ? "0" : "1";
    const std::string second = dist(ob, b) <= dist(ob, a) ? "1" : "0";
    if (first != "0")
        c.aliases.push_back({"0", first});
    c.aliases.push_back({std::to_string(last), second});
}

void nameCurves(std::vector<ProjectedCurve>& pieces, const Json& projection, const std::vector<ProjectedCurve>* legacy)
{
    std::vector<Made> made;
    if (legacy) {
        for (size_t i = 0; i < legacy->size(); ++i) {
            Made m;
            m.k = int(i);
            m.kind = (*legacy)[i].kind;
            m.legacy = &(*legacy)[i];
            made.push_back(m);
        }
    } else {
        for (const Json& e : projection.value("made", Json::array())) {
            if (!e.is_object() || !e.contains("k"))
                continue;
            Made m;
            m.k = e.value("k", 0);
            m.tag = e.value("tag", std::string());
            m.kind = e.value("kind", std::string());
            for (const Json& p : e.value("at", Json::array()))
                if (p.is_array() && p.size() == 2)
                    m.at.push_back(readUv(p));
            m.r = e.value("r", 0.0);
            made.push_back(m);
        }
    }
    int next = 0;
    for (const Made& m : made)
        next = std::max(next, m.k + 1);
    std::vector<bool> named(pieces.size(), false);
    auto take = [&](size_t i, Made& m, bool reversed) {
        pieces[i].k = m.k;
        if (reversed)
            reverse(pieces[i]);
        if (m.legacy)
            addLegacyAliases(pieces[i], *m.legacy);
        m.used = true;
        named[i] = true;
    };
    // 1. By source.
    {
        std::map<std::string, size_t> byTag;
        for (size_t j = 0; j < made.size(); ++j)
            if (!made[j].tag.empty())
                byTag.emplace(made[j].tag + "|" + made[j].kind, j);
        for (size_t i = 0; i < pieces.size(); ++i) {
            auto it = byTag.find(pieces[i].tag + "|" + pieces[i].kind);
            if (it == byTag.end() || made[it->second].used)
                continue;
            bool reversed = false;
            distance(pieces[i], made[it->second], reversed);
            take(i, made[it->second], reversed);
        }
    }
    // 2. By where they were, within a tenth of the whole's size.
    {
        double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
        for (const ProjectedCurve& c : pieces)
            for (const P2& p : sampleProjected(c, 4))
                for (int a = 0; a < 2; ++a) {
                    lo[a] = std::min(lo[a], p[a]);
                    hi[a] = std::max(hi[a], p[a]);
                }
        const double diag = pieces.empty() ? 0 : std::hypot(hi[0] - lo[0], hi[1] - lo[1]);
        const double limit = std::max(0.1 * diag, 1e-6);
        struct Pair {
            double d;
            size_t i, j;
            bool rev;
        };
        std::vector<Pair> pairs;
        for (size_t i = 0; i < pieces.size(); ++i) {
            if (named[i])
                continue;
            for (size_t j = 0; j < made.size(); ++j) {
                if (made[j].used)
                    continue;
                bool rev = false;
                const double d = distance(pieces[i], made[j], rev);
                if (d <= limit)
                    pairs.push_back({d, i, j, rev});
            }
        }
        std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) {
            return a.d != b.d ? a.d < b.d : a.i != b.i ? a.i < b.i : a.j < b.j;
        });
        for (const Pair& p : pairs)
            if (!named[p.i] && !made[p.j].used)
                take(p.i, made[p.j], p.rev);
    }
    // 3. The rest are new.
    for (size_t i = 0; i < pieces.size(); ++i)
        if (!named[i])
            pieces[i].k = next++;
}

} // namespace

Json madeOf(const std::vector<ProjectedCurve>& curves)
{
    Json out = Json::array();
    for (const ProjectedCurve& c : curves) {
        Json at = Json::array();
        for (const P2& p : definingPoints(c))
            at.push_back(uv(p));
        Json e{{"k", c.k}, {"tag", c.tag}, {"kind", c.kind}, {"at", std::move(at)}};
        if (c.kind == "circle" || c.kind == "arc" || c.kind == "ellipse")
            e["r"] = rounded(c.radius);
        out.push_back(std::move(e));
    }
    return out;
}

ProjectionCacheStats projectionCacheStats()
{
    return {g_misses.load(), g_hits.load()};
}

std::vector<ProjectedCurve> projectOntoSketch(const ModelState& state, const Json& projection, const gp_Ax3& frame)
{
    if (projection.value("pierce", false)) {
        ProjectedCurve point;
        point.kind = "point";
        point.points.push_back(piercePoint(state, projection, frame).point);
        return {point};
    }
    std::vector<ProjectedCurve> out;
    if (projection.contains("curves")) {
        // Stored, not projected (an assembly's sketch, taken in): as they are, in this sketch's coordinates.
        for (const Json& j : projection["curves"])
            out.push_back(projectedCurveFrom(j));
        return out;
    }
    gp_Pln pln(frame);
    // A body in another component's occurrence, as it sat (captureContext): the sketch's plane
    // in the body's coordinates instead, with the same (u, v) on it.
    if (projection.contains("context"))
        pln.Transform(contextTrsf(projection["context"]).Inverted());
    out = cached("new", state, projection, pln, [&] { return computePieces(state, projection, pln); });
    if ((projection.contains("made") && projection["made"].is_array()) || projection.contains("sketch")) {
        nameCurves(out, projection, nullptr);
    } else {
        // A sketch from before the rewrite: its ids were the old projector's list positions.
        const std::vector<ProjectedCurve> old =
            cached("legacy", state, projection, pln, [&] { return legacyProjectOntoSketch(state, projection, frame); });
        nameCurves(out, projection, &old);
    }
    std::stable_sort(out.begin(), out.end(), [](const ProjectedCurve& a, const ProjectedCurve& b) { return a.k < b.k; });
    return out;
}

} // namespace cc::doc::features

namespace cc::doc {

Json prepareProjection(const ModelState& before, const Json& projection, const Definition& definition,
                       const std::string& component, const Assembly* placed)
{
    Json entries = Json::array({projection});
    features::bindProjections(entries, before);
    Json& pj = entries.front();
    for (const char* key : {"sketch", "axis"})
        if (pj.contains(key) && pj[key].is_string())
            if (const auto feature = definition.feature(pj[key].get<std::string>()))
                pj[key] = feature->id;
    if (!pj.contains("occurrence")) {
        std::optional<std::string> owner;
        if (pj.contains("sketch") || pj.contains("axis")) {
            const char* key = pj.contains("sketch") ? "sketch" : "axis";
            if (const auto source = definition.feature(pj[key].get<std::string>()))
                owner = source->component;
        } else if (const auto body = before.body(pj.value("body", std::string())))
            owner = body->owner;
        if (owner && *owner != component) {
            if (owner->empty())
                pj["occurrence"] = "";
            else if (placed)
                if (const auto instances = placed->ofComponent.find(*owner);
                    instances != placed->ofComponent.end() && !instances->second.empty())
                    pj["occurrence"] = placed->instances[size_t(instances->second.front())].path;
        }
    }
    captureContext(entries, component, definition, placed);
    return entries.front();
}

namespace {
// An entry as the Project tool has it (indices; a body in an occurrence by "<body>@<path>"), ready to project on its own.
Json standalone(const Json& projection)
{
    Json pj = projection;
    for (const char* key : {"body", "sketch"})
        if (pj.value(key, std::string()).find('@') != std::string::npos)
            throw FeatureError("prepare the projection's occurrence placement before previewing it");
    pj["made"] = Json::array();
    return pj;
}
} // namespace

Json previewProjection(const ModelState& before, const Json& projection, const gp_Ax3& frame)
{
    Json out = Json::array();
    for (const features::ProjectedCurve& c : features::projectOntoSketch(before, standalone(projection), frame)) {
        Json j = features::projectedCurveJson(c);
        Json samples = Json::array();
        for (const auto& p : features::sampleProjected(c, c.kind == "line" || c.kind == "point" ? 1 : 48))
            samples.push_back({p[0], p[1]});
        j["samples"] = std::move(samples);
        out.push_back(std::move(j));
    }
    return out;
}

bool alreadyProjected(const ModelState& before, const Json& projection, const gp_Ax3& frame, const cc::sketch::Sketch& solved)
{
    namespace sk = cc::sketch;
    const std::vector<features::ProjectedCurve> curves = features::projectOntoSketch(before, standalone(projection), frame);
    if (curves.empty())
        return false;
    const double tol = 1e-5;
    auto nearSegment = [](std::array<double, 2> p, double ax, double ay, double bx, double by) {
        const double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
        const double t = l2 > 0 ? std::clamp(((p[0] - ax) * dx + (p[1] - ay) * dy) / l2, 0.0, 1.0) : 0.0;
        return std::hypot(ax + dx * t - p[0], ay + dy * t - p[1]);
    };
    auto onSketch = [&](std::array<double, 2> p, bool pointOnly) {
        for (const sk::Point& q : solved.points)
            if (std::hypot(q.x - p[0], q.y - p[1]) < tol)
                return true;
        if (pointOnly)
            return false;
        for (const sk::Curve& c : solved.curves) {
            if (solved.isBuiltin(c.id))
                continue;
            try {
                if (c.type == sk::CurveType::Line) {
                    const sk::Point *a = solved.point(c.a), *b = solved.point(c.b);
                    if (a && b && nearSegment(p, a->x, a->y, b->x, b->y) < tol)
                        return true;
                    continue;
                }
                if (c.type == sk::CurveType::Circle) {
                    const sk::Point* m = solved.point(c.center);
                    if (m && std::abs(std::hypot(p[0] - m->x, p[1] - m->y) - c.radius) < tol)
                        return true;
                    continue;
                }
                const auto pts = sk::sampleCurve(solved, c, 512);
                for (size_t i = 0; i + 1 < pts.size(); ++i)
                    if (nearSegment(p, pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1]) < 1e-3)
                        return true;
            } catch (const std::exception&) {
            }
        }
        return false;
    };
    for (const features::ProjectedCurve& c : curves)
        for (const auto& p : features::sampleProjected(c, 8))
            if (!onSketch(p, c.kind == "point"))
                return false;
    return true;
}

Json projectionStats()
{
    const features::ProjectionCacheStats s = features::projectionCacheStats();
    return {{"misses", s.misses}, {"hits", s.hits}};
}

} // namespace cc::doc
