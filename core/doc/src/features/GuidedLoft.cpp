#include "GuidedLoft.h"
#include "LoftNetwork.h"
#include <BRepAdaptor_Curve.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepLib.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <GeomAPI_Interpolate.hxx>
#include <GeomAPI_ProjectPointOnCurve.hxx>
#include <Geom_BSplineCurve.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <ShapeFix_Shell.hxx>
#include <TColgp_HArray1OfPnt.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace cc::doc::features {
namespace {
struct Segment {
    TopoDS_Edge edge;
    Handle(Geom_Curve) curve;
    double a, b, start, end;
};

// A finite, oriented connected chain. Its parameter apportions each edge its
// length; inside an edge it retains the exact kernel parameterization.
struct Path {
    TopoDS_Wire wire;
    std::vector<Segment> edges;
    bool closed = false;
    explicit Path(const TopoDS_Wire& w) : wire(w)
    {
        double total = 0;
        for (BRepTools_WireExplorer ex(w); ex.More(); ex.Next()) {
            auto edge = ex.Current();
            BRepAdaptor_Curve ac(edge);
            double length = GCPnts_AbscissaPoint::Length(ac);
            if (length < 1e-9)
                throw FeatureError("Loft curves contain a zero-length edge");
            double a, b;
            auto curve = BRep_Tool::Curve(edge, a, b);
            if (curve.IsNull())
                throw FeatureError("Loft curves require three-dimensional edges");
            if (edge.Orientation() == TopAbs_REVERSED)
                std::swap(a, b);
            edges.push_back({edge, curve, a, b, total, total + length});
            total += length;
        }
        if (edges.empty())
            throw FeatureError("Loft curves cannot be empty");
        for (auto& e : edges) {
            e.start /= total;
            e.end /= total;
        }
        closed = at(0).Distance(at(1)) < 1e-6;
    }
    gp_Pnt at(double t) const
    {
        t = std::clamp(t, 0.0, 1.0);
        for (const auto& e : edges)
            if (t <= e.end + 1e-12)
                return e.curve->Value(e.a + (e.b - e.a) * (t - e.start) / (e.end - e.start));
        return edges.back().curve->Value(edges.back().b);
    }
    double parameter(const gp_Pnt& p, double tol) const
    {
        double best = 1e100, result = 0;
        for (const auto& e : edges) {
            GeomAPI_ProjectPointOnCurve proj(p, e.curve, std::min(e.a, e.b), std::max(e.a, e.b));
            if (proj.NbPoints() && proj.LowerDistance() < best) {
                best = proj.LowerDistance();
                result = e.start + (e.end - e.start) * (proj.LowerDistanceParameter() - e.a) / (e.b - e.a);
            }
        }
        if (best > tol)
            throw FeatureError("A loft intersection could not be located on its curve");
        return std::clamp(result, 0.0, 1.0);
    }
    TopoDS_Wire part(double from, double to, double tolerance) const
    {
        bool reverse = to < from;
        if (reverse)
            std::swap(from, to);
        BRepBuilderAPI_MakeWire mk;
        for (int turn = int(std::floor(from)); turn <= int(std::floor(to)); ++turn)
            for (const auto& e : edges) {
                double l = std::max(from - turn, e.start), h = std::min(to - turn, e.end);
                if (h - l < 1e-10)
                    continue;
                double a = e.a + (e.b - e.a) * (l - e.start) / (e.end - e.start);
                double b = e.a + (e.b - e.a) * (h - e.start) / (e.end - e.start);
                TopoDS_Edge edge = BRepBuilderAPI_MakeEdge(e.curve, std::min(a, b), std::max(a, b)).Edge();
                if (b < a)
                    edge.Reverse();
                mk.Add(edge);
            }
        if (!mk.IsDone())
            throw FeatureError("A loft guide or section contains a disconnected chain");
        auto out = mk.Wire();
        // Crossings are accepted within the model's intersection tolerance. Give
        // newly created trim vertices that same tolerance for the network builder.
        ShapeFix_ShapeTolerance().SetTolerance(out, tolerance, TopAbs_VERTEX);
        if (reverse)
            out.Reverse();
        return out;
    }
};

std::pair<double, double> crossing(const Path& section, const Path& guide, double tol, size_t g, size_t s)
{
    std::vector<gp_Pnt> points;
    for (const auto& edge : guide.edges) {
        BRepExtrema_DistShapeShape distance(section.wire, edge.edge);
        if (!distance.IsDone() || distance.Value() > tol)
            continue;
        for (int i = 1; i <= distance.NbSolution(); ++i) {
            auto p = distance.PointOnShape1(i);
            if (std::none_of(points.begin(), points.end(), [&](const gp_Pnt& q) { return p.Distance(q) < tol; }))
                points.push_back(p);
        }
    }
    const std::string label = "Guide " + std::to_string(g + 1) + ", section " + std::to_string(s + 1);
    if (points.empty())
        throw FeatureError(label + ": every guide must intersect every section (use Pierce to connect them)");
    if (points.size() != 1)
        throw FeatureError(label + ": the guide must cross the section once, without overlapping it");
    return {section.parameter(points[0], tol), guide.parameter(points[0], tol)};
}

TopoDS_Wire through(const std::vector<gp_Pnt>& points)
{
    auto ps = new TColgp_HArray1OfPnt(1, int(points.size()));
    for (int i = 1; i <= ps->Length(); ++i)
        ps->SetValue(i, points[i - 1]);
    GeomAPI_Interpolate fit(ps, false, 1e-8);
    fit.Perform();
    if (!fit.IsDone())
        throw FeatureError("The loft's implicit boundary could not be interpolated");
    return BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(fit.Curve()).Edge()).Wire();
}

struct Rail {
    TopoDS_Wire wire;
    std::vector<double> onSection;
    size_t guide = 0; // One-based user selection; zero is a generated boundary.
};
} // namespace

bool hasLoftGuides(const Json& d)
{
    return (d.contains("guides") && !d["guides"].empty()) || (d.contains("rails") && !d["rails"].empty());
}

NamedShape guidedLoft(BuildContext& ctx, const std::vector<TopoDS_Wire>& wires, bool solid)
{
    const auto& d = ctx.feature.data;
    if (d.contains("centerline") && !d["centerline"].empty())
        throw FeatureError("Choose guide curves or a centerline for a loft, not both");
    if (d.value("closed", false))
        throw FeatureError("Closed-around lofts currently use sections only; turn off Closed when using guides");
    if (d.value("ruled", false))
        throw FeatureError("Guide curves control the transitions; turn off Ruled when using guides");
    if (d.contains("fit"))
        throw FeatureError("Guided lofts use Guide Tolerance; remove the separate Fit Tolerance");
    if (d.contains("guides") && d.contains("rails") && !d["guides"].empty() && !d["rails"].empty())
        throw FeatureError("Use guides or its rails alias, not both");
    const Json& refs = d.contains("guides") && !d["guides"].empty() ? d["guides"] : d["rails"];
    if (!refs.is_array() || refs.empty() || refs.size() > 32 || wires.size() < 2 || wires.size() > 64)
        throw FeatureError("Guided lofts take 1–32 guide chains and 2–64 sections");
    double tol = d.contains("guide_tolerance") ? ctx.length(d["guide_tolerance"]) : 0.01;
    if (!std::isfinite(tol) || tol < 1e-6 || tol > 1)
        throw FeatureError("Guide Tolerance must be between 0.000001 and 1 mm");
    const double intersectTol = std::min(tol, 1e-5);
    std::vector<Path> sections;
    for (const auto& w : wires)
        sections.emplace_back(w);
    const bool closed = sections.front().closed;
    for (const auto& s : sections)
        if (s.closed != closed)
            throw FeatureError("All guided loft sections must be open, or all must be closed");
    if (solid && !closed)
        throw FeatureError("A solid loft needs closed section profiles");
    std::vector<Rail> rails;
    for (size_t g = 0; g < refs.size(); ++g) {
        Path path(chainWire(ctx, refs[g], "guides"));
        Rail r;
        r.guide = g + 1;
        std::vector<double> positions;
        for (size_t s = 0; s < sections.size(); ++s) {
            auto [onSection, onGuide] = crossing(sections[s], path, intersectTol, g, s);
            r.onSection.push_back(onSection);
            positions.push_back(onGuide);
        }
        const bool forward = positions.back() > positions.front();
        for (size_t s = 1; s < positions.size(); ++s)
            if ((positions[s] - positions[s - 1]) * (forward ? 1 : -1) <= 1e-8)
                throw FeatureError("Guide " + std::to_string(g + 1) + ": sections must follow the guide in order");
        r.wire = path.part(positions.front(), positions.back(), intersectTol);
        rails.push_back(std::move(r));
    }
    std::sort(rails.begin(), rails.end(), [](const Rail& a, const Rail& b) { return a.onSection[0] < b.onSection[0]; });
    // With closed profiles choose the first guide as the seam. Reverse individual
    // section traversal if needed, rather than twisting an otherwise valid network.
    for (size_t s = 0; s < sections.size(); ++s) {
        auto ordered = [&](bool reverse) {
            double first = rails[0].onSection[s], previous = -1;
            for (const auto& r : rails) {
                double p = reverse ? first - r.onSection[s] : r.onSection[s] - first;
                if (closed && p < -1e-8)
                    p += 1;
                if (p <= previous + 1e-8)
                    return false;
                previous = p;
            }
            return true;
        };
        // One guide cannot establish an ordering by itself. For an open section,
        // match its side to the first section (especially a guide at an endpoint).
        bool singleReverse = false;
        if (!closed && rails.size() == 1) {
            const double same = std::abs(rails[0].onSection[s] - rails[0].onSection[0]);
            const double reversed = std::abs(1 - rails[0].onSection[s] - rails[0].onSection[0]);
            singleReverse = reversed + 1e-8 < same;
            if (std::abs(same - reversed) < 1e-8)
                singleReverse = gp_Vec(sections[0].at(0), sections[0].at(1))
                                    .Dot(gp_Vec(sections[s].at(0), sections[s].at(1))) < 0;
        }
        if (singleReverse || !ordered(false)) {
            if (!ordered(true))
                throw FeatureError("Guide curves change order or meet on a section; use a non-crossing guide network");
            auto w = sections[s].wire;
            w.Reverse();
            sections[s] = Path(w);
            for (auto& r : rails)
                r.onSection[s] = 1 - r.onSection[s];
        }
    }
    auto implicitRail = [&](std::vector<double> params) {
        // Carry the nearest guide's bend to the missing boundary. A straight
        // interpolation through section endpoints can cut across the user's sole
        // curved guide, then falsely report two intersecting guide curves.
        const auto& reference = *std::min_element(rails.begin(), rails.end(), [&](const Rail& a, const Rail& b) {
            auto score = [&](const Rail& r) {
                double sum = 0;
                for (size_t s = 0; s < sections.size(); ++s) {
                    double gap = std::abs(params[s] - r.onSection[s]);
                    sum += closed ? std::min(gap, 1 - gap) : gap;
                }
                return sum;
            };
            return score(a) < score(b);
        });
        Path path(reference.wire);
        std::vector<double> stations;
        std::vector<gp_Vec> offsets;
        for (size_t s = 0; s < sections.size(); ++s) {
            const auto origin = sections[s].at(reference.onSection[s]);
            stations.push_back(path.parameter(origin, intersectTol));
            offsets.emplace_back(origin, sections[s].at(params[s]));
        }
        if (std::all_of(offsets.begin(), offsets.end(), [&](const gp_Vec& v) {
                return (v - offsets.front()).Magnitude() < 1e-8;
            })) {
            gp_Trsf move;
            move.SetTranslation(offsets.front());
            return Rail{TopoDS::Wire(BRepBuilderAPI_Transform(reference.wire, move, true).Shape()), std::move(params)};
        }
        std::vector<gp_Pnt> points;
        for (size_t s = 0; s + 1 < sections.size(); ++s) {
            // Include every segment boundary so a multi-edge guide keeps its
            // full route. These free boundaries are interpolated, not constraints.
            std::vector<double> cuts{stations[s], stations[s + 1]};
            for (const auto& edge : path.edges)
                if (edge.end > stations[s] && edge.end < stations[s + 1])
                    cuts.push_back(edge.end);
            std::sort(cuts.begin(), cuts.end());
            for (size_t c = 0; c + 1 < cuts.size(); ++c)
                for (int k = 0; k < 16; ++k) {
                    double t = cuts[c] + (cuts[c + 1] - cuts[c]) * k / 16.0;
                    double u = (t - stations[s]) / (stations[s + 1] - stations[s]);
                    points.push_back(path.at(t).Translated(offsets[s] * (1 - u) + offsets[s + 1] * u));
                }
        }
        points.push_back(sections.back().at(params.back()));
        return Rail{through(points), std::move(params)};
    };
    if (closed && rails.size() == 1) {
        auto params = rails[0].onSection;
        for (auto& p : params)
            p = std::fmod(p + 0.5, 1.0);
        rails.push_back(implicitRail(std::move(params)));
    } else if (!closed) {
        auto boundary = [&](const Rail& r, double at) {
            return std::all_of(r.onSection.begin(), r.onSection.end(),
                               [&](double t) { return std::abs(t - at) < 1e-7; });
        };
        if (!boundary(rails.front(), 0))
            rails.insert(rails.begin(), implicitRail(std::vector<double>(sections.size(), 0)));
        if (!boundary(rails.back(), 1))
            rails.push_back(implicitRail(std::vector<double>(sections.size(), 1)));
    }
    BRepBuilderAPI_Sewing sew(std::max(1e-6, tol));
    for (size_t a = 0; a < rails.size(); ++a)
        for (size_t b = a + 1; b < rails.size(); ++b) {
            BRepExtrema_DistShapeShape distance(rails[a].wire, rails[b].wire);
            if (distance.IsDone() && distance.Value() < intersectTol) {
                if (rails[a].guide && rails[b].guide)
                    throw FeatureError("Guide " + std::to_string(rails[a].guide) + " and guide " +
                                       std::to_string(rails[b].guide) + ": loft guide curves intersect or overlap between sections");
                throw FeatureError("The loft's generated boundary meets a guide; add another guide to control that side");
            }
        }
    std::vector<std::pair<TopoDS_Shape, std::string>> named;
    std::vector<TopoDS_Wire> sectionWires, railWires;
    std::vector<std::vector<gp_Pnt>> crossings;
    for (size_t s = 0; s < sections.size(); ++s) {
        sectionWires.push_back(sections[s].wire);
        std::vector<gp_Pnt> row;
        for (const auto& rail : rails)
            row.push_back(sections[s].at(rail.onSection[s]));
        crossings.push_back(std::move(row));
    }
    for (const auto& rail : rails)
        railWires.push_back(rail.wire);
    const auto network = loftNetwork(sectionWires, railWires, crossings, closed, tol);
    const size_t patches = closed ? rails.size() : rails.size() - 1;
    for (size_t span = 0; span + 1 < sections.size(); ++span)
        for (size_t k = 0; k < patches; ++k) {
            const double u0 = network.guides[k], u1 = k + 1 < rails.size() ? network.guides[k + 1] : 1;
            BRepBuilderAPI_MakeFace face(network.surface, u0, u1, network.sections[span], network.sections[span + 1], 1e-7);
            if (!face.IsDone())
                throw FeatureError("The guided loft could not trim a network patch");
            sew.Add(face.Face());
            named.emplace_back(face.Face(), "side." + std::to_string(k) + "." + std::to_string(span));
        }
    if (solid)
        for (size_t i : {size_t(0), sections.size() - 1}) {
            BRepBuilderAPI_MakeFace cap(sections[i].wire, true);
            if (!cap.IsDone())
                throw FeatureError("Solid guided lofts require planar end sections");
            sew.Add(cap.Face());
            named.emplace_back(cap.Face(), i == 0 ? "start" : "end");
        }
    sew.Perform();
    TopoDS_Shape shape = sew.SewedShape();
    if (!shape.IsNull() && shape.ShapeType() == TopAbs_FACE) {
        TopoDS_Shell shell;
        BRep_Builder builder;
        builder.MakeShell(shell);
        builder.Add(shell, shape);
        shape = shell;
    }
    if (shape.IsNull() || shape.ShapeType() != TopAbs_SHELL)
        throw FeatureError("The guided loft patches did not join into one shell");
    ShapeFix_Shell fix(TopoDS::Shell(shape));
    fix.Perform();
    shape = fix.Shell();
    if (solid) {
        if (!BRep_Tool::IsClosed(shape))
            throw FeatureError("The guided loft is not watertight; check its guide/profile intersections");
        auto body = BRepBuilderAPI_MakeSolid(TopoDS::Shell(shape)).Solid();
        BRepLib::OrientClosedSolid(body);
        shape = body;
    }
    if (!BRepCheck_Analyzer(shape).IsValid())
        throw FeatureError("The guided loft produced invalid geometry; check for crossing or overlapping curves");
    auto names = std::make_shared<FaceNames>();
    for (const auto& [face, label] : named) {
        auto modified = sew.IsModified(face) ? sew.Modified(face) : face;
        names->add(modified, ctx.feature.id + ":" + label);
    }
    ctx.record.details["guided_loft"] = {{"guides", refs.size()},
                                         {"patches", patches * (sections.size() - 1)},
                                         {"maximum_constraint_error", network.error},
                                         {"tolerance", tol},
                                         {"method", "gordon"},
                                         {"control_points", {network.surface->NbUPoles(), network.surface->NbVPoles()}},
                                         {"continuity", "tangent on smooth input curves"}};
    return {shape, names};
}
} // namespace cc::doc::features
