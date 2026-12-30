// Fillet and chamfer: features on edges, run in the guard process (an OCCT crash there makes the
// feature red instead of killing the app).
//
// Fillet:
//   {"edges": [<edge ref>, ...], "faces": [<face ref>, ...],    // a face: all its edges
//    "radius": <length>,                                        // the first set (Fusion's dialog)
//    "kind": "constant" | "chord" | "variable" | "spline",      // chord: the radius is the chord length
//    "radius2": <length>,                                       // variable / spline: the radius at the far end
//    "points": [{"at": 0..1, "radius": <length>}, ...],         // variable: radii along each edge
//    "radii": [<length>, ...],                                  // spline: its control radii between radius and
//                                                               // radius2 (SolidCraft's Control Radius rows; three: a
//                                                               // cubic of two spans). The radius along each edge is
//                                                               // the uniform clamped B-spline (degree min(3, n - 1))
//                                                               // on [radius, radii..., radius2], sampled for OCCT's law
//    "swap_ends": false,                                        // spline: radius at the edges' far ends instead
//    "sets": [{"edges", "faces", "radius", "kind", "radius2", "points", "radii", "swap_ends"}, ...],   // more sets
//    "rule": {"type": "all" | "between",                        // rule fillet: edges found each regen
//             "bodies": [<body>], "faces": [<face ref>], "features": [<feature>],
//             "faces2": [...], "features2": [...],              // "between": edges from set 1 to set 2
//             "topology": "all" | "concave" | "convex"},
//    "corners": "rolling_ball" | "setback",                     // setback: not in OCCT (rolling ball, warned)
//    "tangent_chain": true}                                     // tangent edges join (OCCT always does)
//
// Chamfer:
//   {"edges": [...], "faces": [...],
//    "type": "equal" | "two_distances" | "distance_angle",
//    "distance": <length>, "distance2": <length>, "angle": <angle>,
//    "flip": false,                                             // which face distance 1 is on
//    "sets": [{"edges", "faces", "type", "distance", "distance2", "angle", "flip"}, ...],
//    "corners": "chamfer" | "setback"}
//
// Faces they make are named "<f>:fillet(<edge key>)" / "<f>:chamfer(<edge key>)".

#include "Common.h"

#include "cc/doc/Definition.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepLProp_SLProps.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <GeomLProp_SLProps.hxx>
#include <ShapeAnalysis_Surface.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <set>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

// Outward normal of a face at the point nearest p.
gp_Dir normalAt(const TopoDS_Face& f, const gp_Pnt& p)
{
    Handle(Geom_Surface) s = BRep_Tool::Surface(f);
    ShapeAnalysis_Surface sas(s);
    const gp_Pnt2d uv = sas.ValueOfUV(p, 1e-6);
    GeomLProp_SLProps props(s, uv.X(), uv.Y(), 1, 1e-9);
    gp_Dir n = props.IsNormalDefined() ? props.Normal() : gp_Dir(0, 0, 1);
    if (f.Orientation() == TopAbs_REVERSED)
        n.Reverse();
    return n;
}

struct EdgeInfo {
    double angle = kPi / 2;   // between the face normals (90 deg at a box edge)
    int convexity = 0;        // +1 convex, -1 concave, 0 smooth / unknown
};

EdgeInfo analyzeEdge(const Topology& t, int edge)
{
    EdgeInfo info;
    const auto& fs = t.edgeFaces[size_t(edge)];
    if (fs.size() != 2 || fs[0] == fs[1])
        return info;
    const TopoDS_Edge e = TopoDS::Edge(t.edges(edge + 1));
    if (BRep_Tool::Degenerated(e))
        return info;
    BRepAdaptor_Curve c(e);
    const double tm = 0.5 * (c.FirstParameter() + c.LastParameter());
    gp_Pnt p;
    gp_Vec tan;
    c.D1(tm, p, tan);
    if (tan.Magnitude() < 1e-12)
        return info;
    const TopoDS_Face f1 = TopoDS::Face(t.faces(fs[0] + 1)), f2 = TopoDS::Face(t.faces(fs[1] + 1));
    const gp_Dir n1 = normalAt(f1, p), n2 = normalAt(f2, p);
    info.angle = std::acos(std::clamp(n1.Dot(n2), -1.0, 1.0));
    if (info.angle < 1e-3)
        return info;   // tangent: smooth
    // The edge as face 1 holds it: material lies to the left of its direction (seen from outside).
    for (TopExp_Explorer ex(f1, TopAbs_EDGE); ex.More(); ex.Next())
        if (ex.Current().IsSame(e)) {
            if (ex.Current().Orientation() == TopAbs_REVERSED)
                tan.Reverse();
            break;
        }
    const gp_Vec into1 = gp_Vec(n1).Crossed(tan);   // from the edge into face 1
    info.convexity = gp_Vec(n2).Dot(into1) < 0 ? 1 : -1;
    return info;
}

// A spline fillet's radius at t (0..1): the uniform clamped B-spline on the control radii (de Boor).
double splineRadius(const std::vector<double>& c, double t)
{
    const int n = int(c.size());
    if (n == 1)
        return c[0];
    const int p = std::min(3, n - 1), spans = n - p;
    std::vector<double> knots;
    for (int i = 0; i <= p; ++i)
        knots.push_back(0);
    for (int i = 1; i < spans; ++i)
        knots.push_back(double(i) / spans);
    for (int i = 0; i <= p; ++i)
        knots.push_back(1);
    t = std::clamp(t, 0.0, 1.0);
    int k = p;   // the span holding t
    while (k < n - 1 && t >= knots[size_t(k + 1)])
        ++k;
    std::vector<double> d(size_t(p + 1));
    for (int j = 0; j <= p; ++j)
        d[size_t(j)] = c[size_t(j + k - p)];
    for (int r = 1; r <= p; ++r)
        for (int j = p; j >= r; --j) {
            const double lo = knots[size_t(j + k - p)], hi = knots[size_t(j + 1 + k - r)];
            const double a = hi > lo ? (t - lo) / (hi - lo) : 0;
            d[size_t(j)] = (1 - a) * d[size_t(j - 1)] + a * d[size_t(j)];
        }
    return d[size_t(p)];
}

// ---- Why a fillet won't build, in numbers (a knife edge's round sits far back from it)

// How far into face f, from p along dir (in the face's tangent plane, square to the edge), it goes on: at most cap.
double roomInto(const TopoDS_Face& f, const gp_Pnt& p, const gp_Vec& dir, double cap)
{
    auto inside = [&](double t) {
        BRepClass_FaceClassifier fc(f, p.Translated(dir * t), 1e-6);
        return fc.State() == TopAbs_IN || fc.State() == TopAbs_ON;
    };
    const int n = 24;
    double lo = 0;
    for (int k = 1; k <= n; ++k) {
        const double t = cap * k / n;
        if (!inside(t)) {
            double hi = t;
            for (int i = 0; i < 6; ++i) {
                const double m = 0.5 * (lo + hi);
                (inside(m) ? lo : hi) = m;
            }
            return lo;
        }
        lo = t;
    }
    return cap;
}

// An edge's faces: the narrowest wedge between them along it (inside the material for a convex edge, outside for a
// concave one: pi less the angle between their normals), the angle between the normals there, and, over its middle,
// the least room into either face square to the edge (up to cap).
struct EdgeFit {
    bool known = false;
    double wedge = kPi;
    double normals = 0;
    double room = 1e300;
};

EdgeFit fitOf(const Topology& t, int edge, const std::function<double(double wedge)>& capOf)
{
    EdgeFit fit;
    // A periodic face can occur twice along its seam.
    const auto& adjacent = t.edgeFaces[size_t(edge)];
    const std::set<int> unique(adjacent.begin(), adjacent.end());
    const std::vector<int> fs(unique.begin(), unique.end());
    if (fs.size() != 2)
        return fit;
    const TopoDS_Edge e = TopoDS::Edge(t.edges(edge + 1));
    if (BRep_Tool::Degenerated(e))
        return fit;
    const TopoDS_Face f[2] = {TopoDS::Face(t.faces(fs[0] + 1)), TopoDS::Face(t.faces(fs[1] + 1))};
    BRepAdaptor_Curve c(e);
    struct Sample {
        gp_Pnt p;
        gp_Vec tan;
        gp_Dir n[2];
    };
    std::vector<Sample> mid;
    for (int k = 1; k <= 9; ++k) {
        const double u = c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * k / 10.0;
        Sample s;
        c.D1(u, s.p, s.tan);
        if (s.tan.Magnitude() < 1e-12)
            continue;
        s.tan.Normalize();
        s.n[0] = normalAt(f[0], s.p);
        s.n[1] = normalAt(f[1], s.p);
        const double between = std::acos(std::clamp(s.n[0].Dot(s.n[1]), -1.0, 1.0));
        if (kPi - between < fit.wedge) {
            fit.wedge = kPi - between;
            fit.normals = between;
        }
        fit.known = true;
        if (k >= 3 && k <= 7)
            mid.push_back(s);
    }
    if (!fit.known)
        return fit;
    const double cap = capOf(fit.wedge);
    for (const Sample& s : mid)
        for (int i = 0; i < 2; ++i) {
            gp_Vec v = gp_Vec(s.n[i]).Crossed(s.tan);
            if (v.Magnitude() < 1e-12)
                continue;
            v.Normalize();
            const double eps = std::max(1e-4, 1e-3 * cap);
            BRepClass_FaceClassifier fc(f[i], s.p.Translated(v * eps), 1e-6);
            if (fc.State() != TopAbs_IN)
                v.Reverse();
            fit.room = std::min(fit.room, roomInto(f[i], s.p, v, cap));
        }
    return fit;
}

// A length for a message: two significant figures (down, when it's a radius said to fit).
std::string mmText(double v, bool down = false)
{
    if (!(v > 0))
        return "0";
    const double e = std::floor(std::log10(v)) - 1, q = std::pow(10.0, e);
    const double r = (down ? std::floor(v / q + 1e-9) : std::round(v / q)) * q;
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", std::max(0, int(-e)), r);
    std::string out = buf;
    if (out.find('.') != std::string::npos) {
        while (out.back() == '0')
            out.pop_back();
        if (out.back() == '.')
            out.pop_back();
    }
    return out;
}

std::string degText(double rad)
{
    const double deg = rad * 180 / kPi;
    char buf[64];
    std::snprintf(buf, sizeof buf, deg < 10 ? "%.1f" : "%.0f", deg);
    return buf;
}

// The fillet failed: why, in numbers, and what would build instead (each suggestion built quickly first; only what
// builds is offered). Throws the FeatureError to show; the kernel's own words if there's nothing to add.
[[noreturn]] void explainFilletFailure(const Topology& t, const cc::kernel::OpRequest& req, const std::string& kernelSays)
{
    // The edge whose round sits furthest back from it for its room, among those with one radius.
    const Json& edges = req.params.at("edges");
    struct Worst {
        int edge = -1;
        double r = 0, setback = 0, ratio = 0;
        EdgeFit fit;
    } worst;
    for (const Json& e : edges) {
        if (!e.contains("r"))
            continue;
        const int edge = e.at("index").get<int>();
        const double r = e["r"].get<double>();
        const EdgeFit fit = fitOf(t, edge, [&](double w) { return 1.2 * r / std::tan(std::max(w, 1e-4) / 2); });
        if (!fit.known)
            continue;
        if (fit.wedge >= kPi - 1e-6)
            throw FeatureError("The faces are already tangent along this edge. Pick a sharp edge to round.");
        const double setback = r / std::tan(std::max(fit.wedge, 1e-4) / 2);
        const double ratio = setback / std::max(fit.room, 1e-9);
        if (worst.edge < 0 || ratio > worst.ratio)
            worst = {edge, r, setback, ratio, fit};
    }
    if (worst.edge < 0)
        throw FeatureError(kernelSays);
    const bool fits = worst.fit.room >= worst.setback;

    // What builds instead: probes, one try each, within a few seconds in all.
    const auto start = std::chrono::steady_clock::now();
    auto timeLeft = [&] { return std::chrono::steady_clock::now() - start < std::chrono::seconds(5); };
    auto builds = [&](const cc::kernel::OpRequest& q) {
        try {
            cc::kernel::runGuarded(q, 30);
            return true;
        } catch (const std::exception&) {
            return false;
        }
    };
    auto scaled = [&](double f) {
        cc::kernel::OpRequest q = req;
        q.params["quick"] = true;
        for (auto& e : q.params["edges"]) {
            for (const char* k : {"r", "r1", "r2"})
                if (e.contains(k))
                    e[k] = e[k].get<double>() * f;
            if (e.contains("law"))
                for (auto& p : e["law"])
                    p[1] = p[1].get<double>() * f;
        }
        return q;
    };
    // A smaller radius: where the room says it would fit, then halves.
    std::vector<double> tries;
    const double geo = worst.fit.room * std::tan(worst.fit.wedge / 2) / worst.r;
    if (geo > 0.07 && geo < 0.95)
        tries.push_back(0.95 * geo);
    for (double f : {0.5, 0.25, 0.125, 0.0625})
        if (tries.empty() || f < tries.back() * 0.9)
            tries.push_back(f);
    double ok = 0;
    for (double f : tries) {
        if (!timeLeft())
            break;
        if (builds(scaled(f))) {
            ok = f;
            break;
        }
    }
    bool sameRadius = true;
    for (const Json& e : edges)
        sameRadius = sameRadius && e.contains("r") && std::abs(e["r"].get<double>() - worst.r) < 1e-9;
    std::vector<std::string> offer;
    if (ok > 0)
        offer.push_back(sameRadius ? "a smaller radius (up to " + mmText(worst.r * ok, true) + " mm fits)"
                                   : "smaller radii (" + mmText(100 * ok, true) + "% of these fit)");
    // A chamfer as far back as the radius.
    if (timeLeft()) {
        cc::kernel::OpRequest q;
        q.op = "chamfer";
        q.shapes = req.shapes;
        Json ce = Json::array();
        for (const Json& e : edges)
            ce.push_back({{"index", e.at("index")}, {"d", e.contains("r") ? e["r"].get<double>() : worst.r}});
        q.params = {{"edges", ce}};
        if (builds(q))
            offer.push_back("a chamfer");
    }
    // A chord-length fillet of the same size (its radius, on a thin wedge, about half).
    if (timeLeft() && !req.params.value("chord", false)) {
        cc::kernel::OpRequest q = req;
        q.params["quick"] = true;
        bool any = false;
        for (auto& e : q.params["edges"])
            if (e.contains("r")) {
                const EdgeFit f = fitOf(t, e.at("index").get<int>(), [](double) { return 1e-3; });
                const double s = std::sin(std::max(f.known ? f.normals : kPi / 2, 1e-3) / 2);
                e["r"] = e["r"].get<double>() / (2 * s);
                any = true;
            }
        if (any && builds(q))
            offer.push_back("a chord-length fillet");
    }
    std::string msg = "The faces meet at " + degText(worst.fit.wedge) + "° here: a round of radius " + mmText(worst.r) +
                      " mm sits " + mmText(worst.setback) + " mm back from the edge, " +
                      (fits ? "within its faces, but the kernel can't build it." : "past the faces next to it.");
    if (offer.empty()) {
        msg += " No smaller radius, chamfer or chord-length fillet builds there either.";
    } else {
        msg += " Try ";
        for (size_t i = 0; i < offer.size(); ++i)
            msg += (i == 0 ? "" : i + 1 == offer.size() ? (offer.size() > 2 ? ", or " : " or ") : ", ") + offer[i];
        msg += ".";
    }
    throw FeatureError(msg);
}

// Faces of features (by name prefix "<f>:") and faces by reference, as face indices of a body.
std::set<int> faceSet(BuildContext& ctx, const Body& b, const Json& rule, const char* facesKey, const char* featuresKey)
{
    std::set<int> out;
    const auto t = b.topology();
    if (rule.contains(facesKey))
        for (const auto& h : ctx.resolve(rule[facesKey], std::string("rule.") + facesKey))
            if (h.body == &b)
                out.insert(h.topo.begin(), h.topo.end());
    if (rule.contains(featuresKey))
        for (const Json& fr : rule[featuresKey]) {
            const std::string id = fr.is_string() ? resolveFeatureId(ctx.def, fr.get<std::string>()) : "";
            if (id.empty())
                throw FeatureError(std::string("'rule.") + featuresKey + "': no feature " + fr.dump());
            const std::string prefix = id + ":";
            for (int f = 0; f < int(t->faceNames.size()); ++f)
                for (const auto& n : t->faceNames[size_t(f)])
                    if (n.rfind(prefix, 0) == 0)
                        out.insert(f);
        }
    return out;
}

// One edge to treat, with its set.
struct EdgeJob {
    int edge;
    size_t set;
};

// The edges of each body that a set's edges / faces / rule pick.
std::map<const Body*, std::vector<EdgeJob>> collectEdges(BuildContext& ctx, const std::vector<Json>& sets, const Json& d)
{
    std::map<const Body*, std::vector<EdgeJob>> out;
    std::map<const Body*, std::set<int>> seen;
    auto add = [&](const Body* b, int e, size_t set) {
        ctx.refuseSurface(*b, "edges");
        if (seen[b].insert(e).second)
            out[b].push_back({e, set});
    };
    for (size_t s = 0; s < sets.size(); ++s) {
        const Json& set = sets[s];
        const std::string prefix = s == 0 ? std::string() : "sets." + std::to_string(s) + ".";
        if (set.contains("edges"))
            for (const auto& h : ctx.resolve(set["edges"], prefix + "edges"))
                for (int e : h.topo)
                    add(h.body, e, s);
        if (set.contains("faces"))
            for (const auto& h : ctx.resolve(set["faces"], prefix + "faces")) {
                ctx.refuseSurface(*h.body, prefix + "faces");
                const auto t = h.body->topology();
                for (int f : h.topo)
                    for (int e = 0; e < int(t->edgeFaces.size()); ++e) {
                        const auto& fs = t->edgeFaces[size_t(e)];
                        if (std::find(fs.begin(), fs.end(), f) != fs.end() && fs.size() == 2 && fs[0] != fs[1])
                            add(h.body, e, s);
                    }
            }
    }
    if (d.contains("rule")) {
        const Json& rule = d["rule"];
        const std::string type = stringOr(rule, "type", "all");
        const std::string topo = stringOr(rule, "topology", "all");
        for (const Body* b : participants(ctx, rule)) {
            const auto t = b->topology();
            std::set<int> a, c;
            if (type == "between") {
                a = faceSet(ctx, *b, rule, "faces", "features");
                c = faceSet(ctx, *b, rule, "faces2", "features2");
            }
            for (int e = 0; e < int(t->edgeFaces.size()); ++e) {
                const auto& fs = t->edgeFaces[size_t(e)];
                if (fs.size() != 2 || fs[0] == fs[1])
                    continue;
                if (type == "between" && !((a.count(fs[0]) && c.count(fs[1])) || (a.count(fs[1]) && c.count(fs[0]))))
                    continue;
                const EdgeInfo info = analyzeEdge(*t, e);
                if (info.convexity == 0)
                    continue;   // smooth: nothing to round
                if ((topo == "convex" && info.convexity < 0) || (topo == "concave" && info.convexity > 0))
                    continue;
                add(b, e, 0);
            }
        }
    }
    return out;
}

std::vector<Json> setsOf(const Json& d, std::initializer_list<const char*> keys)
{
    std::vector<Json> sets;
    Json first = Json::object();
    for (const char* k : keys)
        if (d.contains(k))
            first[k] = d[k];
    sets.push_back(first);
    for (const Json& s : d.value("sets", Json::array()))
        sets.push_back(s);
    return sets;
}

void validateRefsList(const Json& d, const char* key)
{
    if (d.contains(key) && !d[key].is_array())
        throw FeatureError(std::string("'") + key + "' must be a list of references");
}

void edgeExpressions(Json& d, const FeatureType::ExprVisitor& visit, std::initializer_list<const char*> lengths,
                     std::initializer_list<const char*> angles)
{
    auto one = [&](Json& s, bool top) {
        for (const char* k : lengths)
            if (s.contains(k) && !(top && false))
                visit(s[k], UnitKind::Length);
        for (const char* k : angles)
            if (s.contains(k))
                visit(s[k], UnitKind::Angle);
        if (s.contains("points"))
            for (Json& p : s["points"]) {
                if (p.contains("radius"))
                    visit(p["radius"], UnitKind::Length);
                if (p.contains("at"))
                    visit(p["at"], UnitKind::Unitless);
            }
        if (s.contains("radii") && s["radii"].is_array())
            for (Json& r : s["radii"])
                visit(r, UnitKind::Length);
    };
    one(d, true);
    if (d.contains("sets"))
        for (Json& s : d["sets"])
            one(s, false);
}

void edgeSlots(Json& d, const FeatureType::DimSlotVisitor& visit, std::initializer_list<const char*> lengths,
               std::initializer_list<const char*> angles)
{
    // The first set's values are top-level dimensions; the others' are slots.
    if (d.contains("points"))
        for (size_t j = 0; j < d["points"].size(); ++j)
            if (d["points"][j].contains("radius"))
                visit("points." + std::to_string(j) + ".radius", d["points"][j]["radius"], UnitKind::Length);
    if (d.contains("radii") && d["radii"].is_array())
        for (size_t j = 0; j < d["radii"].size(); ++j)
            visit("radii." + std::to_string(j), d["radii"][j], UnitKind::Length);
    if (!d.contains("sets"))
        return;
    for (size_t i = 0; i < d["sets"].size(); ++i) {
        Json& s = d["sets"][i];
        const std::string p = "sets." + std::to_string(i) + ".";
        for (const char* k : lengths)
            if (s.contains(k))
                visit(p + k, s[k], UnitKind::Length);
        for (const char* k : angles)
            if (s.contains(k))
                visit(p + k, s[k], UnitKind::Angle);
        if (s.contains("points"))
            for (size_t j = 0; j < s["points"].size(); ++j)
                if (s["points"][j].contains("radius"))
                    visit(p + "points." + std::to_string(j) + ".radius", s["points"][j]["radius"], UnitKind::Length);
        if (s.contains("radii") && s["radii"].is_array())
            for (size_t j = 0; j < s["radii"].size(); ++j)
                visit(p + "radii." + std::to_string(j), s["radii"][j], UnitKind::Length);
    }
}

} // namespace

FeatureType makeFilletType()
{
    FeatureType t;
    t.type = "fillet";
    t.namePrefix = "Fillet";
    t.dimensions = {{"radius", UnitKind::Length}, {"radius2", UnitKind::Length}};
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError("fillet data must be an object");
        validateRefsList(d, "edges");
        validateRefsList(d, "faces");
        const bool any = d.contains("edges") || d.contains("faces") || d.contains("rule") || d.contains("sets");
        if (!any)
            throw FeatureError("'edges': a fillet needs edges, faces, sets or a rule");
        if (!d.contains("radius"))
            throw FeatureError("missing 'radius'");
        const std::string kind = stringOr(d, "kind", "constant");
        if (kind != "constant" && kind != "chord" && kind != "variable" && kind != "spline")
            throw FeatureError("'kind' must be constant, chord, variable or spline");
        auto splineOk = [](const Json& s, const std::string& where) {
            if (!s.contains("radii") || !s["radii"].is_array() || s["radii"].empty())
                throw FeatureError("'" + where + "radii': a spline fillet needs its control radii (a list)");
        };
        if (kind == "spline")
            splineOk(d, "");
        int si = 0;
        for (const Json& s : d.value("sets", Json::array())) {
            const std::string k = stringOr(s, "kind", "constant");
            if (k != "constant" && k != "chord" && k != "variable" && k != "spline")
                throw FeatureError("'sets." + std::to_string(si) + ".kind' must be constant, chord, variable or spline");
            if (k == "spline")
                splineOk(s, "sets." + std::to_string(si) + ".");
            ++si;
        }
        if (d.contains("rule")) {
            const std::string type = stringOr(d["rule"], "type", "all");
            if (type != "all" && type != "between")
                throw FeatureError("'rule.type' must be all or between");
            const std::string topo = stringOr(d["rule"], "topology", "all");
            if (topo != "all" && topo != "concave" && topo != "convex")
                throw FeatureError("'rule.topology' must be all, concave or convex");
        }
        const std::string corners = stringOr(d, "corners", "rolling_ball");
        if (corners != "rolling_ball" && corners != "setback")
            throw FeatureError("'corners' must be rolling_ball or setback");
        for (const Json& s : d.value("sets", Json::array()))
            if (!s.contains("radius"))
                throw FeatureError("'sets': every set needs a 'radius'");
    };
    t.references = [](const Json& d) {
        std::vector<std::string> refs;
        if (d.contains("rule"))
            for (const char* k : {"features", "features2"})
                for (const Json& f : d["rule"].value(k, Json::array()))
                    if (f.is_string())
                        refs.push_back(f.get<std::string>());
        return refs;
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        edgeExpressions(d, visit, {"radius", "radius2"}, {});
    };
    t.dimensionSlots = [](Json& d, const FeatureType::DimSlotVisitor& visit) {
        edgeSlots(d, visit, {"radius", "radius2"}, {});
    };
    t.build = [](BuildContext& ctx) {
        const Json& d = ctx.feature.data;
        if (stringOr(d, "corners", "rolling_ball") == "setback")
            ctx.warn("setback corners aren't in the kernel yet: rolling-ball corners used");
        const auto sets = setsOf(d, {"edges", "faces", "radius", "kind", "radius2", "points", "radii", "swap_ends"});
        const auto jobs = collectEdges(ctx, sets, d);
        if (jobs.empty())
            throw FeatureError("'edges': no edges to fillet");
        // Copy the bodies first: setBody replaces the state's pointers.
        for (const auto& [bodyPtr, list] : jobs) {
            const Body body = *bodyPtr;
            const auto t = body.topology();
            cc::kernel::OpRequest req;
            req.op = "fillet";
            req.shapes = {body.shape};
            Json edges = Json::array();
            bool anyChord = false;
            for (const EdgeJob& job : list) {
                const Json& set = sets[job.set];
                const std::string kind = stringOr(set, "kind", job.set == 0 ? stringOr(d, "kind", "constant") : "constant");
                double r = ctx.length(set.contains("radius") ? set["radius"] : d["radius"]);
                if (!(r > 0))
                    throw FeatureError("'radius' must be above 0");
                Json e{{"index", job.edge}};
                if (kind == "chord") {
                    anyChord = true;
                    const EdgeInfo info = analyzeEdge(*t, job.edge);
                    const double s = std::sin(std::max(info.angle, 1e-3) / 2);
                    r = r / (2 * s);
                    e["r"] = r;
                } else if (kind == "variable") {
                    const double r2 = set.contains("radius2") ? ctx.length(set["radius2"]) : r;
                    if (set.contains("points") && !set["points"].empty()) {
                        Json law = Json::array({Json::array({0.0, r})});
                        for (const Json& p : set["points"]) {
                            const double at = ctx.number(p.at("at"));
                            if (at <= 0 || at >= 1)
                                throw FeatureError("'points': 'at' must be between 0 and 1");
                            law.push_back(Json::array({at, ctx.length(p.at("radius"))}));
                        }
                        law.push_back(Json::array({1.0, r2}));
                        e["law"] = law;
                    } else {
                        e["r1"] = r;
                        e["r2"] = r2;
                    }
                } else if (kind == "spline") {
                    // A smooth spline through the control radii, sampled into the (parameter, radius) law OCCT
                    // interpolates (enough points that its curve is the spline's).
                    std::vector<double> c{r};
                    for (const Json& cr : set.at("radii")) {
                        const double v = ctx.length(cr);
                        if (!(v > 0))
                            throw FeatureError("'radii': every control radius must be above 0");
                        c.push_back(v);
                    }
                    c.push_back(set.contains("radius2") ? ctx.length(set["radius2"]) : r);
                    if (!(c.back() > 0))
                        throw FeatureError("'radius2' must be above 0");
                    const bool swap = set.value("swap_ends", false);
                    const int spans = std::max(1, int(c.size()) - 3);
                    const int n = std::max(8, 6 * spans);
                    Json law = Json::array();
                    for (int k = 0; k <= n; ++k) {
                        const double at = double(k) / n;
                        const double rr = splineRadius(c, swap ? 1 - at : at);
                        if (!(rr > 1e-6))
                            throw FeatureError("'radii': the spline's radius must stay above 0 along the edge");
                        law.push_back(Json::array({at, rr}));
                    }
                    e["law"] = law;
                } else {
                    e["r"] = r;
                }
                edges.push_back(std::move(e));
            }
            req.params = {{"edges", edges}};
            if (anyChord)
                req.params["chord"] = true;
            NamedShape out;
            try {
                out = kernelOp(req, {body.named()}, ctx.feature.id, "fillet", true);
            } catch (const FeatureError& e) {
                // Why, in numbers, and what builds instead.
                if (std::string(e.what()).find("can't be built") == std::string::npos)
                    throw;
                explainFilletFailure(*t, req, e.what());
            }
            replaceWithSolids(ctx, body, out, "fillet", true);
        }
    };
    return t;
}

FeatureType makeChamferType()
{
    FeatureType t;
    t.type = "chamfer";
    t.namePrefix = "Chamfer";
    t.dimensions = {{"distance", UnitKind::Length}, {"distance2", UnitKind::Length}, {"angle", UnitKind::Angle}};
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError("chamfer data must be an object");
        validateRefsList(d, "edges");
        validateRefsList(d, "faces");
        if (!d.contains("edges") && !d.contains("faces") && !d.contains("sets"))
            throw FeatureError("'edges': a chamfer needs edges, faces or sets");
        auto check = [](const Json& s, const std::string& where) {
            const std::string type = stringOr(s, "type", "equal");
            if (type != "equal" && type != "two_distances" && type != "distance_angle")
                throw FeatureError("'" + where + "type' must be equal, two_distances or distance_angle");
            if (!s.contains("distance"))
                throw FeatureError("missing '" + where + "distance'");
            if (type == "two_distances" && !s.contains("distance2"))
                throw FeatureError("'" + where + "distance2': two distances need it");
            if (type == "distance_angle" && !s.contains("angle"))
                throw FeatureError("'" + where + "angle': distance and angle need it");
        };
        check(d, "");
        int i = 0;
        for (const Json& s : d.value("sets", Json::array()))
            check(s, "sets." + std::to_string(i++) + ".");
        const std::string corners = stringOr(d, "corners", "chamfer");
        if (corners != "chamfer" && corners != "setback")
            throw FeatureError("'corners' must be chamfer or setback");
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        edgeExpressions(d, visit, {"distance", "distance2"}, {"angle"});
    };
    t.dimensionSlots = [](Json& d, const FeatureType::DimSlotVisitor& visit) {
        edgeSlots(d, visit, {"distance", "distance2"}, {"angle"});
    };
    t.build = [](BuildContext& ctx) {
        const Json& d = ctx.feature.data;
        if (stringOr(d, "corners", "chamfer") == "setback")
            ctx.warn("setback corners aren't in the kernel yet: chamfered corners used");
        const auto sets = setsOf(d, {"edges", "faces", "type", "distance", "distance2", "angle", "flip"});
        const auto jobs = collectEdges(ctx, sets, d);
        if (jobs.empty())
            throw FeatureError("'edges': no edges to chamfer");
        for (const auto& [bodyPtr, list] : jobs) {
            const Body body = *bodyPtr;
            const auto t = body.topology();
            cc::kernel::OpRequest req;
            req.op = "chamfer";
            req.shapes = {body.shape};
            Json edges = Json::array();
            for (const EdgeJob& job : list) {
                const Json& set = sets[job.set];
                const std::string type = stringOr(set, "type", "equal");
                Json e{{"index", job.edge}, {"d", ctx.length(set["distance"])}};
                if (!(e["d"].get<double>() > 0))
                    throw FeatureError("'distance' must be above 0");
                if (type != "equal") {
                    // Distance 1 is on the face whose name sorts first (stable across edits); flip: the other.
                    const auto& fs = t->edgeFaces[size_t(job.edge)];
                    if (fs.size() == 2) {
                        const int a = fs[0], b = fs[1];
                        int face = t->primary(a) <= t->primary(b) ? a : b;
                        if (set.value("flip", false))
                            face = face == a ? b : a;
                        e["face"] = face;
                    }
                    if (type == "two_distances")
                        e["d2"] = ctx.length(set["distance2"]);
                    else
                        e["angle"] = ctx.angle(set["angle"]);
                }
                edges.push_back(std::move(e));
            }
            req.params = {{"edges", edges}};
            const NamedShape out = kernelOp(req, {body.named()}, ctx.feature.id, "chamfer", true);
            replaceWithSolids(ctx, body, out, "chamfer", true);
        }
    };
    return t;
}

} // namespace cc::doc::features

namespace cc::doc {

double filletSplineRadius(const std::vector<double>& controls, double t)
{
    return controls.empty() ? 0.0 : features::splineRadius(controls, t);
}

} // namespace cc::doc
