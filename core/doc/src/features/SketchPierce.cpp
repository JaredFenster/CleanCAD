#include "SketchData.h"
#include "cc/doc/Assembly.h"
#include "cc/doc/Naming.h"

#include <BRep_Tool.hxx>
#include <ElSLib.hxx>
#include <GeomAPI_IntCS.hxx>
#include <Geom_Plane.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <TopoDS.hxx>
#include <gp_Pln.hxx>

#include <algorithm>
#include <cmath>
#include <limits>

namespace cc::doc::features {

bool hasSketchReferences(const Json& data)
{
    if (data.contains("projections"))
        return true;
    for (const auto& k : data.value("constraints", Json::array()))
        if (k.is_object() && k.value("type", "") == "pierce")
            return true;
    return false;
}

PiercePoint piercePoint(const ModelState& state, const Json& source, const gp_Ax3& frame)
{
    constexpr double tol = 1e-7;
    gp_Pln plane(frame);
    if (source.contains("context"))
        plane.Transform(contextTrsf(source["context"]).Inverted());
    auto uv = [&](const gp_Pnt& p) {
        std::array<double, 2> out;
        ElSLib::Parameters(plane, p, out[0], out[1]);
        return out;
    };
    if (source.contains("axis")) {
        const auto id = source.at("axis").get<std::string>();
        gp_Ax1 axis;
        if (id == "X" || id == "Y" || id == "Z")
            axis = gp_Ax1(gp::Origin(), id == "X" ? gp::DX() : id == "Y" ? gp::DY() : gp::DZ());
        else if (const auto it = state.axes.find(id); it != state.axes.end())
            axis = it->second.axis;
        else
            throw FeatureError("axis is not available before this sketch");
        const gp_Vec normal(plane.Axis().Direction()), direction(axis.Direction());
        const double denominator = normal.Dot(direction);
        if (std::abs(denominator) < 1e-12)
            throw FeatureError(
                "the axis is parallel to or lies in the sketch plane; use Coincident for coplanar geometry");
        const double t = gp_Vec(axis.Location(), plane.Location()).Dot(normal) / denominator;
        return {uv(axis.Location().Translated(direction * t)), 0};
    }

    std::vector<TopoDS_Edge> edges;
    if (source.contains("sketch")) {
        const auto it = state.sketches.find(source.at("sketch").get<std::string>());
        if (it == state.sketches.end())
            throw FeatureError("the source curve must precede this sketch in the same design");
        const auto& g = *it->second;
        const auto id = source.at("curve").get<std::string>();
        const auto gather = [&](const auto& ids, const auto& curves) {
            for (size_t i = 0; i < ids.size() && i < curves.size(); ++i)
                if (ids[i] == id)
                    edges.push_back(curves[i]);
        };
        gather(g.edgeCurves, g.edges);
        gather(g.constructionCurves, g.construction);
    } else if (source.contains("edges") && source["edges"].is_array() && source["edges"].size() == 1) {
        const Json& ref = source["edges"][0];
        const Body* body = state.body(source.value("body", std::string()));
        std::vector<int> indices;
        if (ref.is_number_integer())
            indices.push_back(ref.get<int>());
        else {
            const auto resolved = resolveReference(state, ref);
            if (!resolved.ok() || resolved.kind != RefKind::Edge)
                throw FeatureError("cannot resolve the source edge: " + resolved.message);
            body = state.body(resolved.body);
            indices = resolved.topo;
        }
        if (!body)
            throw FeatureError("the source body is not available before this sketch");
        const auto topology = body->topology();
        for (int i : indices) {
            if (i < 0 || i >= topology->edges.Extent())
                throw FeatureError("the source edge is not available");
            edges.push_back(TopoDS::Edge(topology->edges(i + 1)));
        }
    }
    if (edges.empty())
        throw FeatureError("select one external sketch curve, model edge or construction axis");

    std::vector<PiercePoint> candidates;
    const Handle(Geom_Plane) surface = new Geom_Plane(plane);
    for (size_t i = 0; i < edges.size(); ++i) {
        double first, last;
        TopLoc_Location location;
        Handle(Geom_Curve) curve = BRep_Tool::Curve(edges[i], location, first, last);
        if (curve.IsNull() || !std::isfinite(first) || !std::isfinite(last) || last <= first)
            throw FeatureError("the source has no finite curve");
        curve = Handle(Geom_Curve)::DownCast(curve->Transformed(location.Transformation()));
        Handle(Geom_TrimmedCurve) trimmed = new Geom_TrimmedCurve(curve, first, last);
        GeomAPI_IntCS intersection(trimmed, surface);
        if (!intersection.IsDone())
            throw FeatureError("could not intersect the curve with the sketch plane");
        if (intersection.NbSegments() > 0)
            throw FeatureError("the curve lies in the sketch plane; use Coincident instead");
        for (int n = 1; n <= intersection.NbPoints(); ++n) {
            double u, v, t;
            intersection.Parameters(n, u, v, t);
            if (t < first - tol || t > last + tol)
                continue;
            const auto p = uv(intersection.Point(n));
            if (std::any_of(candidates.begin(), candidates.end(),
                            [&](const auto& c) { return std::hypot(c.point[0] - p[0], c.point[1] - p[1]) < tol; }))
                continue;
            candidates.push_back(
                {p, (double(i) + std::clamp((t - first) / (last - first), 0.0, 1.0)) / double(edges.size())});
        }
    }
    if (candidates.empty())
        throw FeatureError("the finite curve does not cross the sketch plane");
    const auto near = source.value("near", std::array<double, 2>{0, 0});
    const auto score = [&](const PiercePoint& p) {
        return source.contains("pierce_parameter") ? std::abs(p.parameter - source["pierce_parameter"].get<double>())
                                                   : std::hypot(p.point[0] - near[0], p.point[1] - near[1]);
    };
    return *std::min_element(candidates.begin(), candidates.end(),
                             [&](const auto& a, const auto& b) { return score(a) < score(b); });
}

} // namespace cc::doc::features
