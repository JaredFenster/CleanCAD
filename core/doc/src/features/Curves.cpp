// Editable engineering curves. Surface curves retain a pcurve on their support surface.
#include "Advanced.h"
#include <BRepAdaptor_Curve.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepLib.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <Geom2dAPI_Interpolate.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <GeomAPI_Interpolate.hxx>
#include <GeomAPI_ProjectPointOnCurve.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_Surface.hxx>
#include <ShapeAnalysis_FreeBounds.hxx>
#include <TColgp_HArray1OfPnt.hxx>
#include <TColgp_HArray1OfPnt2d.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_HSequenceOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopExp.hxx>
#include <algorithm>
#include <array>

namespace cc::doc::features {
namespace {
using namespace advanced;

void publish(BuildContext& ctx, const std::vector<TopoDS_Edge>& edges)
{
    if (edges.empty())
        throw FeatureError("The selected inputs produce no curves");
    auto g = std::make_shared<SketchGeometry>();
    g->featureId = ctx.feature.id;
    Handle(TopTools_HSequenceOfShape) input = new TopTools_HSequenceOfShape;
    for (const auto& e : edges)
        input->Append(e);
    Handle(TopTools_HSequenceOfShape) wires = new TopTools_HSequenceOfShape;
    ShapeAnalysis_FreeBounds::ConnectEdgesToWires(input, 1e-6, false, wires);
    for (int i = 1; i <= wires->Length(); ++i)
        for (BRepTools_WireExplorer ex(TopoDS::Wire(wires->Value(i))); ex.More(); ex.Next()) {
            g->edges.push_back(ex.Current());
            g->edgeCurves.push_back("curve" + std::to_string(i));
        }
    ctx.record.details["curves"] = wires->Length();
    ctx.state.sketches[ctx.feature.id] = std::move(g);
}

TopoDS_Edge interpolate(const std::vector<gp_Pnt>& points, double tol)
{
    if (points.size() >= 2 && points.front().Distance(points.back()) > 1e-8) {
        const gp_Vec span(points.front(), points.back());
        bool straight = true;
        double previous = -1e-9;
        for (const auto& point : points) {
            const double along = gp_Vec(points.front(), point).Dot(span) / span.SquareMagnitude();
            if (along < previous - 1e-9 || along > 1 + 1e-9) {
                straight = false;
                break;
            }
            previous = along;
            if (span.Crossed(gp_Vec(points.front(), point)).Magnitude() / span.Magnitude() > 1e-9) {
                straight = false;
                break;
            }
        }
        if (straight)
            return BRepBuilderAPI_MakeEdge(points.front(), points.back()).Edge();
    }
    const bool closed = points.size() > 3 && points.front().Distance(points.back()) < 1e-8;
    Handle(TColgp_HArray1OfPnt) p = new TColgp_HArray1OfPnt(1, int(points.size()) - (closed ? 1 : 0));
    for (int i = 1; i <= p->Length(); ++i)
        p->SetValue(i, points[i - 1]);
    GeomAPI_Interpolate fit(p, closed, tol * 0.01);
    fit.Perform();
    if (!fit.IsDone())
        throw FeatureError("Curve interpolation failed; check for coincident points");
    return BRepBuilderAPI_MakeEdge(fit.Curve()).Edge();
}

void composite(BuildContext& ctx)
{
    const auto& refs = required(ctx.feature.data, "curves");
    TopoDS_Wire wire = chainWire(ctx, refs, "curves");
    std::vector<TopoDS_Edge> edges;
    for (BRepTools_WireExplorer ex(wire); ex.More(); ex.Next())
        edges.push_back(ex.Current());
    publish(ctx, edges);
    ctx.record.details["segments"] = edges.size();
}

void pointCurve(BuildContext& ctx, bool reference)
{
    const auto& d = ctx.feature.data;
    const auto& input = required(d, "points");
    if (!input.is_array() || input.size() < 2 || input.size() > 500)
        throw FeatureError("A point curve needs 2–500 ordered points");
    const double tol = positive(ctx, d, "tolerance", 0.01);
    const auto frame = ctx.plane(d.value("plane", Json("XY")));
    std::vector<gp_Pnt> points;
    for (const auto& item : input) {
        auto p = ctx.point(item, "points");
        if (!reference)
            p = frame.Location().Translated(gp_Vec(frame.XDirection()) * p.X() +
                                            gp_Vec(frame.YDirection()) * p.Y() +
                                            gp_Vec(frame.Direction()) * p.Z());
        if (!std::isfinite(p.X()) || !std::isfinite(p.Y()) || !std::isfinite(p.Z()))
            throw FeatureError("Curve coordinates must be finite");
        if (!points.empty() && points.back().Distance(p) < 1e-8)
            throw FeatureError("Adjacent curve points must be distinct");
        points.push_back(p);
    }
    const bool closed = d.value("closed", false);
    if (closed && points.front().Distance(points.back()) < 1e-8)
        points.pop_back();
    if (closed && points.size() < 3)
        throw FeatureError("A closed point curve needs at least three distinct points");
    if (!closed && points.front().Distance(points.back()) < 1e-8)
        throw FeatureError("Coincident first/last points require Closed");
    if (d.value("interpolation", "spline") == "polyline") {
        BRepBuilderAPI_MakePolygon polygon;
        for (const auto& p : points)
            polygon.Add(p);
        if (closed)
            polygon.Close();
        std::vector<TopoDS_Edge> edges;
        for (BRepTools_WireExplorer ex(polygon.Wire()); ex.More(); ex.Next())
            edges.push_back(ex.Current());
        publish(ctx, edges);
    } else if (d.value("interpolation", "spline") == "spline") {
        if (closed)
            points.push_back(points.front());
        publish(ctx, {interpolate(points, tol)});
    } else {
        throw FeatureError("Interpolation must be spline or polyline");
    }
    ctx.record.details["point_count"] = input.size();
}

void equation(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    double a = ctx.number(d.value("start", Json(0))), b = ctx.number(d.value("end", Json(1)));
    if (!std::isfinite(a) || !std::isfinite(b) || b <= a)
        throw FeatureError("The end parameter must be greater than the start");
    double tol = positive(ctx, d, "tolerance", 0.01);
    std::array<Expression, 3> expr{Expression::parse(d.value("x", "t")), Expression::parse(d.value("y", "0")),
                                   Expression::parse(d.value("z", "0"))};
    gp_Ax3 frame = ctx.plane(d.value("plane", Json("XY")));
    auto at = [&](double t) {
        NameLookup lookup = [&](std::string_view name) -> std::optional<Quantity> {
            if (name == "t")
                return Quantity{t, {}, true};
            auto p = ctx.def.params.find(name);
            auto v = ctx.values.find(name);
            if (!p || v == ctx.values.end() || !v->second.ok())
                return std::nullopt;
            return Quantity{v->second.value, Dim::of(p->unit), false};
        };
        std::array<double, 3> q;
        for (int i = 0; i < 3; ++i) {
            const Quantity value = expr[i].evaluate(lookup, true);
            if (!value.dim.dimensionless() && value.dim != Dim::of(UnitKind::Length))
                throw FeatureError("Curve coordinates must evaluate to lengths or unitless millimetres");
            q[i] = value.value;
            if (!std::isfinite(q[i]) || std::abs(q[i]) > 1e8)
                throw FeatureError("The equation has a singularity or exceeds the modelling range");
        }
        return frame.Location().Translated(gp_Vec(frame.XDirection()) * q[0] + gp_Vec(frame.YDirection()) * q[1] +
                                           gp_Vec(frame.Direction()) * q[2]);
    };
    // Refine against the actual equation at quarter points, including between interpolation knots.
    int n = count(ctx, d, "samples", 65, 5, 4097);
    for (;;) {
        std::vector<gp_Pnt> p;
        for (int i = 0; i < n; ++i)
            p.push_back(at(a + (b - a) * i / (n - 1)));
        const auto edge = interpolate(p, tol);
        BRepAdaptor_Curve c(edge);
        // Chordal sampling bounds the input discretization; interpolation is subsequently checked by point distance.
        double error = 0;
        for (int i = 0; i < n - 1; ++i)
            for (double f : {0.25, 0.5, 0.75}) {
                auto actual = at(a + (b - a) * (i + f) / (n - 1));
                auto chord = p[i].Translated(gp_Vec(p[i], p[i + 1]) * f);
                GeomAPI_ProjectPointOnCurve projected(actual, c.Curve().Curve(), c.FirstParameter(), c.LastParameter());
                if (!projected.NbPoints())
                    throw FeatureError("Could not verify equation curve accuracy");
                error = std::max({error, actual.Distance(chord), projected.LowerDistance()});
            }
        if (error <= tol) {
            publish(ctx, {edge});
            ctx.record.details["sampling_error"] = error;
            ctx.record.details["samples"] = n;
            return;
        }
        if (n >= 4097)
            throw FeatureError("Equation needs more resolution; shorten the parameter range or increase tolerance");
        n = std::min(4097, 2 * n - 1);
    }
}

void intersection(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    std::vector<TopoDS_Shape> a, b;
    for (auto& f : faces(ctx, required(d, "faces"), "faces"))
        a.push_back(f);
    for (auto& f : faces(ctx, required(d, "tools"), "tools"))
        b.push_back(f);
    BRepAlgoAPI_Section op(compound(a), compound(b), false);
    op.Approximation(true);
    op.ComputePCurveOn1(true);
    op.ComputePCurveOn2(true);
    op.Build();
    if (!op.IsDone())
        throw FeatureError("Surface intersection failed");
    std::vector<TopoDS_Edge> edges;
    for (TopExp_Explorer ex(op.Shape(), TopAbs_EDGE); ex.More(); ex.Next())
        edges.push_back(TopoDS::Edge(ex.Current()));
    publish(ctx, edges);
}

void faceCurves(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    const auto f = face(ctx, required(d, "face"));
    auto s = BRep_Tool::Surface(f);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(f, u0, u1, v0, v1);
    int nu = count(ctx, d, "u_count", 4, 0, 100), nv = count(ctx, d, "v_count", 4, 0, 100);
    std::vector<TopoDS_Edge> edges;
    auto clip = [&](const Handle(Geom_Curve) & c, double start, double end) {
        auto e = BRepBuilderAPI_MakeEdge(c, start, end).Edge();
        BRepAlgoAPI_Common op(e, f);
        op.Build();
        if (!op.IsDone())
            throw FeatureError("Could not trim the face curves");
        for (TopExp_Explorer ex(op.Shape(), TopAbs_EDGE); ex.More(); ex.Next())
            edges.push_back(TopoDS::Edge(ex.Current()));
    };
    for (int i = 1; i <= nu; ++i)
        clip(s->UIso(u0 + (u1 - u0) * i / (nu + 1)), v0, v1);
    for (int i = 1; i <= nv; ++i)
        clip(s->VIso(v0 + (v1 - v0) * i / (nv + 1)), u0, u1);
    publish(ctx, edges);
}

TopoDS_Edge onSurface(const TopoDS_Face& f, const std::vector<gp_Pnt2d>& points, double tol)
{
    if (points.size() < 2)
        throw FeatureError("Give at least two surface points");
    Handle(TColgp_HArray1OfPnt2d) p = new TColgp_HArray1OfPnt2d(1, int(points.size()));
    for (int i = 1; i <= p->Length(); ++i)
        p->SetValue(i, points[i - 1]);
    Geom2dAPI_Interpolate fit(p, false, 1e-10);
    fit.Perform();
    if (!fit.IsDone())
        throw FeatureError("Surface spline interpolation failed");
    auto c = fit.Curve();
    for (int i = 0; i <= 1024; ++i) {
        auto uv = c->Value(c->FirstParameter() + (c->LastParameter() - c->FirstParameter()) * i / 1024.0);
        BRepClass_FaceClassifier inside(f, uv, tol);
        if (inside.State() != TopAbs_IN && inside.State() != TopAbs_ON)
            throw FeatureError("The curve leaves the trimmed face; move the points or reduce the offset");
    }
    auto e = BRepBuilderAPI_MakeEdge(c, BRep_Tool::Surface(f)).Edge();
    if (!BRepLib::BuildCurve3d(e, tol))
        throw FeatureError("Could not fit the surface curve in 3D");
    return e;
}

void splineOnSurface(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    auto f = face(ctx, required(d, "face"));
    double u0, u1, v0, v1;
    BRepTools::UVBounds(f, u0, u1, v0, v1);
    std::vector<gp_Pnt2d> points;
    if (required(d, "points").size() > 512)
        throw FeatureError("A surface spline supports at most 512 control points");
    for (const auto& p : required(d, "points")) {
        if (!p.is_array() || p.size() != 2)
            throw FeatureError("Surface points are normalized [u,v] pairs");
        double u = ctx.number(p[0]), v = ctx.number(p[1]);
        if (u < 0 || u > 1 || v < 0 || v > 1)
            throw FeatureError("Surface coordinates must be between 0 and 1");
        points.emplace_back(u0 + (u1 - u0) * u, v0 + (v1 - v0) * v);
    }
    publish(ctx, {onSurface(f, points, positive(ctx, d, "tolerance", 0.01))});
}

// Geodesic exponential map. Integrate the metric's Christoffel equations in UV using RK4.
using State = std::array<double, 4>;
State derivative(const Handle(Geom_Surface) & s, const State& x)
{
    gp_Pnt p;
    gp_Vec u, v, uu, vv, uv;
    s->D2(x[0], x[1], p, u, v, uu, vv, uv);
    double e = u.Dot(u), f = u.Dot(v), g = v.Dot(v), det = e * g - f * f;
    if (det < 1e-20)
        throw FeatureError("Offset reaches a surface singularity");
    gp_Vec acc = uu * (x[2] * x[2]) + uv * (2 * x[2] * x[3]) + vv * (x[3] * x[3]);
    return {x[2], x[3], -(g * u.Dot(acc) - f * v.Dot(acc)) / det, -(e * v.Dot(acc) - f * u.Dot(acc)) / det};
}
State plus(const State& x, const State& d, double h)
{
    State r;
    for (int i = 0; i < 4; ++i)
        r[i] = x[i] + h * d[i];
    return r;
}
void offsetOnSurface(BuildContext& ctx)
{
    const auto& d = ctx.feature.data;
    auto f = face(ctx, required(d, "face"));
    auto s = BRep_Tool::Surface(f);
    double distance = ctx.length(required(d, "distance"));
    if (!std::isfinite(distance) || std::abs(distance) < 1e-9)
        throw FeatureError("Offset distance must be nonzero");
    double tol = positive(ctx, d, "tolerance", 0.01);
    std::vector<TopoDS_Edge> edges;
    for (const auto& ref : required(d, "curves"))
        for (auto& edge : edgesOf(ctx, ref, "curves")) {
            BRepAdaptor_Curve c(edge);
            std::vector<gp_Pnt2d> points;
            int samples = count(ctx, d, "samples", 129, 9, 1025);
            for (int i = 0; i < samples; ++i) {
                gp_Pnt p;
                gp_Vec tangent;
                c.D1(c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / (samples - 1), p, tangent);
                GeomAPI_ProjectPointOnSurf proj(p, s);
                if (!proj.NbPoints() || proj.LowerDistance() > tol)
                    throw FeatureError("The source curve must lie on the selected face");
                double u, v;
                proj.LowerDistanceParameters(u, v);
                gp_Pnt q;
                gp_Vec su, sv;
                s->D1(u, v, q, su, sv);
                gp_Vec normal = su.Crossed(sv);
                if (f.Orientation() == TopAbs_REVERSED)
                    normal.Reverse();
                if (normal.Magnitude() < 1e-12 || tangent.Magnitude() < 1e-12)
                    throw FeatureError("Offset starts at a singular point");
                gp_Vec side = normal.Normalized().Crossed(tangent.Normalized()).Normalized();
                double e = su.Dot(su), ff = su.Dot(sv), g = sv.Dot(sv), det = e * g - ff * ff;
                State x{u, v, (g * su.Dot(side) - ff * sv.Dot(side)) / det,
                        (e * sv.Dot(side) - ff * su.Dot(side)) / det};
                int steps = std::clamp(int(std::ceil(std::abs(distance) / std::max(tol * 10, 0.05))), 16, 4096);
                double h = distance / steps;
                for (int j = 0; j < steps; ++j) {
                    auto a = derivative(s, x), b = derivative(s, plus(x, a, h / 2)),
                         cc = derivative(s, plus(x, b, h / 2)), dd = derivative(s, plus(x, cc, h));
                    for (int k = 0; k < 4; ++k)
                        x[k] += h * (a[k] + 2 * b[k] + 2 * cc[k] + dd[k]) / 6;
                }
                points.emplace_back(x[0], x[1]);
            }
            edges.push_back(onSurface(f, points, tol));
        }
    publish(ctx, edges);
}
} // namespace

FeatureType makeCurveType()
{
    FeatureType t;
    t.type = "curve";
    t.namePrefix = "Curve";
    t.dimensions = {{"start", UnitKind::Unitless},
                    {"end", UnitKind::Unitless},
                    {"distance", UnitKind::Length},
                    {"tolerance", UnitKind::Length}};
    t.validate = [](const Json& d, const Definition&) { required(d, "kind"); };
    t.build = [](BuildContext& c) {
        auto kind = c.feature.data.value("kind", "");
        if (kind == "equation")
            equation(c);
        else if (kind == "intersection")
            intersection(c);
        else if (kind == "face")
            faceCurves(c);
        else if (kind == "spline_on_surface")
            splineOnSurface(c);
        else if (kind == "offset_on_surface")
            offsetOnSurface(c);
        else if (kind == "composite")
            composite(c);
        else if (kind == "xyz")
            pointCurve(c, false);
        else if (kind == "reference_points")
            pointCurve(c, true);
        else
            throw FeatureError("Unknown curve type");
    };
    t.references = [](const Json& d) {
        auto out = advanced::references(d);
        if (d.value("kind", "") == "reference_points" && d.contains("points"))
            for (const auto& point : d["points"])
                if (point.is_string() && point != "O")
                    out.push_back(point.get<std::string>());
        return out;
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const char* key : {"start", "end", "samples", "u_count", "v_count"})
            if (d.contains(key))
                visit(d[key], UnitKind::Unitless);
        for (const char* key : {"distance", "tolerance", "x", "y", "z"})
            if (d.contains(key))
                visit(d[key], UnitKind::Length);
        if (d.contains("points"))
            for (auto& p : d["points"])
                if (p.is_array())
                    for (auto& v : p)
                        visit(v, d.value("kind", "") == "spline_on_surface" ? UnitKind::Unitless : UnitKind::Length);
    };
    return t;
}
} // namespace cc::doc::features
