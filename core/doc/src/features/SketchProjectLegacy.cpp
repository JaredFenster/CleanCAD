// The projector as it was before the rewrite (docs/solidcraft/projection.md 4.9), frozen: lines stay lines, circles in
// planes parallel to the sketch stay circles or arcs, anything else becomes a fit spline through 25 points along it;
// ids are list positions. A sketch saved before the rewrite has constraints on those ids: its projections' curves now
// are matched to what this gives, once, and then keep their ids. Never change this file.

#include "SketchData.h"

#include "cc/doc/Naming.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <BRep_Tool.hxx>
#include <ElSLib.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Pln.hxx>

#include <cmath>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::array<double, 2> legacyOnPlane(const gp_Pln& pln, const gp_Pnt& p)
{
    double u, v;
    ElSLib::Parameters(pln, p, u, v);
    return {u, v};
}

void legacyProjectEdge(const TopoDS_Edge& e, const gp_Pln& pln, std::vector<ProjectedCurve>& out)
{
    BRepAdaptor_Curve c(e);
    const double t0 = c.FirstParameter(), t1 = c.LastParameter();
    const gp_Dir n = pln.Axis().Direction();
    ProjectedCurve pc;
    if (c.GetType() == GeomAbs_Line) {
        pc.kind = "line";
        pc.points = {legacyOnPlane(pln, c.Value(t0)), legacyOnPlane(pln, c.Value(t1))};
        if (std::hypot(pc.points[1][0] - pc.points[0][0], pc.points[1][1] - pc.points[0][1]) < 1e-7)
            return;   // seen end on: a point
        out.push_back(pc);
        return;
    }
    if (c.GetType() == GeomAbs_Circle && std::abs(c.Circle().Axis().Direction().Dot(n)) > 1 - 1e-9) {
        const gp_Circ circ = c.Circle();
        pc.center = legacyOnPlane(pln, circ.Location());
        pc.radius = circ.Radius();
        if (std::abs(t1 - t0 - 2 * kPi) < 1e-9 || BRep_Tool::IsClosed(e)) {
            pc.kind = "circle";
            out.push_back(pc);
            return;
        }
        // An arc: counter-clockwise (in the sketch) from one end to the other through the middle.
        const auto s = legacyOnPlane(pln, c.Value(t0)), m = legacyOnPlane(pln, c.Value(0.5 * (t0 + t1))),
                   f = legacyOnPlane(pln, c.Value(t1));
        auto ang = [&](const std::array<double, 2>& q) { return std::atan2(q[1] - pc.center[1], q[0] - pc.center[0]); };
        auto wrap = [](double a) {
            a = std::fmod(a, 2 * kPi);
            return a < 0 ? a + 2 * kPi : a;
        };
        const bool forward = wrap(ang(m) - ang(s)) < wrap(ang(f) - ang(s));
        pc.kind = "arc";
        pc.points = forward ? std::vector<std::array<double, 2>>{s, f} : std::vector<std::array<double, 2>>{f, s};
        out.push_back(pc);
        return;
    }
    // Anything else: points along it, joined by a fit spline.
    pc.kind = "fit_spline";
    const int samples = 24;
    for (int i = 0; i <= samples; ++i)
        pc.points.push_back(legacyOnPlane(pln, c.Value(t0 + (t1 - t0) * i / samples)));
    double len = 0;
    for (size_t i = 1; i < pc.points.size(); ++i)
        len += std::hypot(pc.points[i][0] - pc.points[i - 1][0], pc.points[i][1] - pc.points[i - 1][1]);
    if (len < 1e-7)
        return;
    if (BRep_Tool::IsClosed(e))
        pc.points.back() = pc.points.front();
    out.push_back(pc);
}

} // namespace

std::vector<ProjectedCurve> legacyProjectOntoSketch(const ModelState& state, const Json& projection, const gp_Ax3& frame)
{
    std::vector<ProjectedCurve> out;
    if (projection.contains("curves"))
        return out;   // (stored: never projected)
    gp_Pln pln(frame);
    if (projection.contains("context"))
        pln.Transform(contextTrsf(projection["context"]).Inverted());
    const std::string bodyId = projection.value("body", std::string());
    const Body* body = state.body(bodyId);
    auto element = [&](const Json& ref, RefKind kind) -> std::vector<TopoDS_Shape> {
        std::vector<TopoDS_Shape> found;
        if (ref.is_number_integer()) {
            if (!body)
                return found;
            const auto t = body->topology();
            const int i = ref.get<int>();
            const auto& map = kind == RefKind::Edge ? t->edges : kind == RefKind::Vertex ? t->vertices : t->faces;
            if (i >= 0 && i < map.Extent())
                found.push_back(map(i + 1));
            return found;
        }
        const Resolved r = resolveReference(state, ref);
        if (!r.ok())
            return found;
        const auto t = state.body(r.body)->topology();
        for (int i : r.topo)
            found.push_back(kind == RefKind::Edge ? t->edges(i + 1) : kind == RefKind::Vertex ? t->vertices(i + 1) : t->faces(i + 1));
        return found;
    };
    if (projection.contains("edges"))
        for (const Json& v : projection["edges"])
            for (const auto& e : element(v, RefKind::Edge))
                legacyProjectEdge(TopoDS::Edge(e), pln, out);
    if (projection.contains("vertices"))
        for (const Json& v : projection["vertices"])
            for (const auto& x : element(v, RefKind::Vertex)) {
                ProjectedCurve pc;
                pc.kind = "point";
                pc.points = {legacyOnPlane(pln, BRep_Tool::Pnt(TopoDS::Vertex(x)))};
                out.push_back(pc);
            }
    if (projection.value("intersect", false) && body) {
        BRepAlgoAPI_Section section(body->shape, pln, false);
        section.ComputePCurveOn1(false);
        section.Approximation(true);
        section.Build();
        if (section.IsDone())
            for (TopExp_Explorer ex(section.Shape(), TopAbs_EDGE); ex.More(); ex.Next())
                legacyProjectEdge(TopoDS::Edge(ex.Current()), pln, out);
    }
    if (projection.contains("face"))
        for (const auto& f : element(projection["face"], RefKind::Face))
            for (TopExp_Explorer ee(f, TopAbs_EDGE); ee.More(); ee.Next())
                legacyProjectEdge(TopoDS::Edge(ee.Current()), pln, out);
    if (projection.value("whole", false) && body) {
        TopTools_IndexedMapOfShape edges;
        TopExp::MapShapes(body->shape, TopAbs_EDGE, edges);
        std::vector<ProjectedCurve> all;
        for (int i = 1; i <= edges.Extent(); ++i)
            legacyProjectEdge(TopoDS::Edge(edges(i)), pln, all);
        auto near = [](const std::array<double, 2>& a, const std::array<double, 2>& b) {
            return std::hypot(a[0] - b[0], a[1] - b[1]) < 1e-6;
        };
        auto same = [&](const ProjectedCurve& a, const ProjectedCurve& b) {
            if (a.kind != b.kind)
                return false;
            if (a.kind == "circle" || a.kind == "arc")
                if (!near(a.center, b.center) || std::abs(a.radius - b.radius) > 1e-6)
                    return false;
            if (a.points.size() != b.points.size())
                return false;
            bool fwd = true, back = true;
            for (size_t k = 0; k < a.points.size(); ++k) {
                fwd = fwd && near(a.points[k], b.points[k]);
                back = back && near(a.points[k], b.points[b.points.size() - 1 - k]);
            }
            return fwd || (back && a.kind != "arc");
        };
        for (const ProjectedCurve& c : all) {
            bool dup = false;
            for (const ProjectedCurve& k : out)
                dup = dup || same(c, k);
            if (!dup)
                out.push_back(c);
        }
    }
    return out;
}

} // namespace cc::doc::features
