// Sketch tools that make or reshape several things at once (sketch.edit's "make" list):
// slot, polygon, tangent arc, fillet, trim, mirror, offset. They read the stored (last solved)
// positions, add geometry with the constraints Fusion's tools add, and leave the solve to the op.

#include "SketchData.h"

#include <cc/doc/SketchTools.h>

#include "Common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <sstream>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEps = 1e-9;

using P2 = std::array<double, 2>;
P2 operator-(P2 a, P2 b) { return {a[0] - b[0], a[1] - b[1]}; }
P2 operator+(P2 a, P2 b) { return {a[0] + b[0], a[1] + b[1]}; }
P2 operator*(P2 a, double k) { return {a[0] * k, a[1] * k}; }
double dot(P2 a, P2 b) { return a[0] * b[0] + a[1] * b[1]; }
double cross(P2 a, P2 b) { return a[0] * b[1] - a[1] * b[0]; }
double norm(P2 a) { return std::hypot(a[0], a[1]); }
P2 unit(P2 a)
{
    const double l = norm(a);
    return l > 0 ? a * (1 / l) : P2{1, 0};
}
P2 left(P2 a) { return {-a[1], a[0]}; }
double angleOf(P2 v) { return std::atan2(v[1], v[0]); }
double wrap(double a)   // to [0, 2 pi)
{
    a = std::fmod(a, 2 * kPi);
    return a < 0 ? a + 2 * kPi : a;
}

class Maker {
public:
    Maker(Json& d, std::function<std::string(const char*)> fresh, SketchEdit& out)
        : d(d), fresh(std::move(fresh)), out(out) {}

    Json& d;
    std::function<std::string(const char*)> fresh;
    SketchEdit& out;
    Json made = Json::object();   // what this make added: points, curves

    P2 pos(const std::string& id) const
    {
        if (id == sketch::kOrigin)
            return {0, 0};
        if (!d["points"].contains(id))
            throw FeatureError("no point '" + id + "'");
        const Json& p = d["points"][id];
        return {p[0].get<double>(), p[1].get<double>()};
    }
    std::string newPoint(P2 p)
    {
        const std::string id = fresh("p");
        d["points"][id] = Json::array({p[0], p[1]});
        made["points"].push_back(id);
        return id;
    }
    // A point spec: an existing id, or [x, y].
    std::string point(const Json& spec)
    {
        if (spec.is_string()) {
            const std::string id = spec.get<std::string>();
            pos(id);   // exists
            return id;
        }
        if (spec.is_array() && spec.size() == 2 && spec[0].is_number() && spec[1].is_number()) {
            const P2 p{spec[0].get<double>(), spec[1].get<double>()};
            if (std::abs(p[0]) < kEps && std::abs(p[1]) < kEps)
                return sketch::kOrigin;
            return newPoint(p);
        }
        throw FeatureError("a point is an id or [x, y] (mm)");
    }
    P2 at(const Json& spec) const
    {
        if (spec.is_string())
            return pos(spec.get<std::string>());
        if (spec.is_array() && spec.size() == 2)
            return {spec[0].get<double>(), spec[1].get<double>()};
        throw FeatureError("a position is [x, y] (mm) or a point id");
    }
    Json* curve(const std::string& id)
    {
        for (Json& c : d["curves"])
            if (c.value("id", "") == id)
                return &c;
        return nullptr;
    }
    Json& curveOrThrow(const std::string& id)
    {
        Json* c = curve(id);
        if (!c)
            throw FeatureError("no curve '" + id + "'");
        return *c;
    }
    std::string addCurve(Json c)
    {
        const std::string id = fresh("c");
        c["id"] = id;
        d["curves"].push_back(c);
        made["curves"].push_back(id);
        return id;
    }
    std::string line(const std::string& a, const std::string& b, bool construction = false)
    {
        Json c = {{"type", "line"}, {"p0", a}, {"p1", b}};
        if (construction)
            c["construction"] = true;
        return addCurve(c);
    }
    std::string arc(const std::string& c, const std::string& s, const std::string& e, bool construction = false)
    {
        Json j = {{"type", "arc"}, {"center", c}, {"start", s}, {"end", e}};
        if (construction)
            j["construction"] = true;
        return addCurve(j);
    }
    std::string circle(const std::string& c, double r, bool construction = false)
    {
        Json j = {{"type", "circle"}, {"center", c}, {"radius", r}};
        if (construction)
            j["construction"] = true;
        return addCurve(j);
    }
    // checked: refused if it adds nothing (false: a tool's own, known to agree, e.g. the tangents
    // that close a loop of offsets, which the rest already holds but which keep it well defined).
    std::string con(const std::string& type, std::vector<std::string> refs, bool checked = true)
    {
        const std::string id = fresh("k");
        d["constraints"].push_back({{"id", id}, {"type", type}, {"refs", refs}});
        if (checked)
            out.added.push_back(id);
        return id;
    }
    std::string dim(const std::string& type, std::vector<std::string> refs, const Json& value, const std::string& orient = "")
    {
        const std::string id = fresh("k");
        Json j = {{"id", id}, {"type", type}, {"refs", refs}, {"value", value}};
        if (!orient.empty())
            j["orient"] = orient;
        d["dimensions"].push_back(j);
        out.added.push_back(id);
        made["dimensions"].push_back(id);
        return id;
    }
    double radiusOf(const Json& c) const
    {
        if (c["type"] == "circle")
            return c["radius"].get<double>();
        return norm(pos(c["start"]) - pos(c["center"]));
    }
    std::vector<std::string> curvesAt(const std::string& p) const
    {
        std::vector<std::string> out;
        for (const Json& c : d["curves"]) {
            bool at = false;
            for (const char* k : {"p0", "p1", "start", "end"})
                at = at || (c.contains(k) && c[k] == p);
            const Json pts = c.value("points", Json::array());
            at = at || (!pts.empty() && (pts.front() == p || pts.back() == p));
            if (at)
                out.push_back(c["id"].get<std::string>());
        }
        return out;
    }
    // Every point a curve uses.
    std::vector<std::string> pointsOf(const Json& c) const
    {
        std::vector<std::string> out;
        for (const char* k : {"p0", "p1", "center", "start", "end", "major", "apex", "handle0", "handle1"})
            if (c.contains(k) && c[k].is_string())
                out.push_back(c[k].get<std::string>());
        for (const Json& v : c.value("points", Json::array()))
            out.push_back(v.get<std::string>());
        return out;
    }
    // A copy of a curve with its points renamed.
    Json renamed(Json c, const std::map<std::string, std::string>& to) const
    {
        for (const char* k : {"p0", "p1", "center", "start", "end", "major", "apex", "handle0", "handle1"})
            if (c.contains(k) && c[k].is_string()) {
                auto it = to.find(c[k].get<std::string>());
                if (it != to.end())
                    c[k] = it->second;
            }
        if (c.contains("points"))
            for (Json& v : c["points"]) {
                auto it = to.find(v.get<std::string>());
                if (it != to.end())
                    v = it->second;
            }
        c.erase("id");
        return c;
    }
    std::string pattern(Json pat)
    {
        const std::string id = fresh("k");
        pat["id"] = id;
        if (!d.contains("patterns"))
            d["patterns"] = Json::array();
        d["patterns"].push_back(pat);
        out.added.push_back(id);
        return id;
    }
    // A corner's two sides: the curves ending there, construction left out when that leaves two
    // (a centre rectangle's diagonal ends on two of its corners).
    std::vector<std::string> cornerCurves(const std::string& p) const
    {
        const auto all = curvesAt(p);
        if (all.size() == 2)
            return all;
        std::vector<std::string> drawn;
        for (const std::string& id : all)
            for (const Json& c : d["curves"])
                if (c["id"] == id && !c.value("construction", false))
                    drawn.push_back(id);
        return drawn.size() == 2 ? drawn : all;
    }
    bool referenced(const std::string& id) const
    {
        for (const char* key : {"constraints", "dimensions"})
            for (const Json& k : d[key])
                for (const Json& r : k.value("refs", Json::array()))
                    if (r == id)
                        return true;
        return false;
    }
};

// ---- Intersections (sketch coordinates) ----------------------------------------------------

struct Shape {   // a curve's geometry
    std::string type;   // line | circle | arc
    P2 a{}, b{}, c{};
    double r = 0, a0 = 0, sweep = 0;   // arc: start angle, sweep (ccw)
};

Shape shapeOf(const Maker& m, const Json& c)
{
    Shape s;
    s.type = c["type"].get<std::string>();
    if (s.type == "line") {
        s.a = m.pos(c["p0"]);
        s.b = m.pos(c["p1"]);
    } else if (s.type == "circle") {
        s.c = m.pos(c["center"]);
        s.r = c["radius"].get<double>();
        s.sweep = 2 * kPi;
    } else if (s.type == "arc") {
        s.c = m.pos(c["center"]);
        const P2 st = m.pos(c["start"]), en = m.pos(c["end"]);
        s.r = norm(st - s.c);
        s.a0 = angleOf(st - s.c);
        s.sweep = wrap(angleOf(en - s.c) - s.a0);
        if (s.sweep < kEps)
            s.sweep = 2 * kPi;
    } else {
        throw FeatureError("can't use a " + s.type + " here");
    }
    return s;
}

// Parameter along a shape of a point on it: line 0..1, circle/arc: angle from the start.
double paramOf(const Shape& s, P2 p)
{
    if (s.type == "line") {
        const P2 d = s.b - s.a;
        return dot(p - s.a, d) / std::max(dot(d, d), 1e-300);
    }
    return wrap(angleOf(p - s.c) - s.a0);
}
P2 pointAt(const Shape& s, double t)
{
    if (s.type == "line")
        return s.a + (s.b - s.a) * t;
    const double a = s.a0 + t;
    return {s.c[0] + s.r * std::cos(a), s.c[1] + s.r * std::sin(a)};
}
bool onShape(const Shape& s, P2 p, double tol)
{
    if (s.type == "line") {
        const double t = paramOf(s, p);
        return t >= -tol && t <= 1 + tol;
    }
    if (s.type == "circle")
        return true;
    return paramOf(s, p) <= s.sweep + tol;
}

// On a shape within a distance (mm) past its ends; an arc's start is at angle 0, so a point just
// before it is at nearly 2 pi.
bool onShapeLen(const Shape& s, P2 p, double len)
{
    if (s.type == "line") {
        const double t = paramOf(s, p), e = len / std::max(norm(s.b - s.a), 1e-12);
        return t >= -e && t <= 1 + e;
    }
    if (s.type == "circle")
        return true;
    const double t = paramOf(s, p), e = len / std::max(s.r, 1e-12);
    return t <= s.sweep + e || t >= 2 * kPi - e;
}

// Where two shapes meet. lenTol > 0: touching counts within that distance (mm): a line ending on
// a curve, a line or circle tangent to a circle (as the solver leaves them, not to the last digit).
std::vector<P2> intersect(const Shape& x, const Shape& y, double lenTol = 0)
{
    std::vector<P2> out;
    auto lineLine = [&](const Shape& l, const Shape& k) {
        const P2 d1 = l.b - l.a, d2 = k.b - k.a;
        const double den = cross(d1, d2);
        if (std::abs(den) < 1e-12)
            return;
        const double t = cross(k.a - l.a, d2) / den;
        out.push_back(l.a + d1 * t);
    };
    auto lineCircle = [&](const Shape& l, const Shape& c) {
        const P2 d = l.b - l.a, f = l.a - c.c;
        const double A = dot(d, d), B = 2 * dot(f, d), C = dot(f, f) - c.r * c.r;
        const double disc = B * B - 4 * A * C;
        if (A < 1e-300)
            return;
        if (disc < 0) {
            const P2 foot = l.a + d * (-B / (2 * A));   // tangent, near enough?
            if (lenTol > 0 && std::abs(norm(foot - c.c) - c.r) < lenTol)
                out.push_back(foot);
            return;
        }
        const double sq = std::sqrt(disc);
        out.push_back(l.a + d * ((-B - sq) / (2 * A)));
        if (sq > 1e-12)
            out.push_back(l.a + d * ((-B + sq) / (2 * A)));
    };
    auto circleCircle = [&](const Shape& p, const Shape& q) {
        const P2 dv = q.c - p.c;
        const double dd = norm(dv);
        const double e = std::max(1e-12, lenTol);   // tangent within it: one point
        if (dd < 1e-12 || dd > p.r + q.r + e || dd < std::abs(p.r - q.r) - e)
            return;
        const double a = (p.r * p.r - q.r * q.r + dd * dd) / (2 * dd);
        const double h = std::sqrt(std::max(0.0, p.r * p.r - a * a));
        const P2 m = p.c + unit(dv) * a, n = left(unit(dv));
        out.push_back(m + n * h);
        if (h > 1e-12)
            out.push_back(m - n * h);
    };
    if (x.type == "line" && y.type == "line")
        lineLine(x, y);
    else if (x.type == "line")
        lineCircle(x, y);
    else if (y.type == "line")
        lineCircle(y, x);
    else
        circleCircle(x, y);
    std::vector<P2> kept;
    for (const P2& p : out)
        if (lenTol > 0 ? onShapeLen(x, p, lenTol) && onShapeLen(y, p, lenTol)
                       : onShape(x, p, 1e-9) && onShape(y, p, 1e-9))
            kept.push_back(p);
    return kept;
}

// ---- The tools -----------------------------------------------------------------------------

// A UI slot may name its generated geometry for inferred constraints in
// the same sketch.edit. These temporary names never enter the saved sketch.
void bindSlot(Maker& m, const Json& t, std::initializer_list<std::pair<const char*, std::string>> roles)
{
    if (!t.contains("bind"))
        return;
    const std::string prefix = t.at("bind").get<std::string>();
    if (prefix.empty() || prefix.front() != '$')
        throw FeatureError("slot bindings need a temporary name beginning with $");
    for (const auto& [role, id] : roles) {
        const auto name = prefix + "." + role;
        if (m.out.ids.contains(name))
            throw FeatureError("duplicate slot binding " + name);
        m.out.ids[name] = id;
    }
}

// Center-to-center slot: two half circles joined by lines, all tangent; the arcs equal; a
// construction line between the centres; "width" (optional) a dimension across.
void makeSlot(Maker& m, const Json& t)
{
    const std::string c0 = m.point(required(t, "center0")), c1 = m.point(required(t, "center1"));
    const P2 a = m.pos(c0), b = m.pos(c1);
    const P2 dir = unit(b - a), n = left(dir);
    double w = 10;
    if (t.contains("width") && t["width"].is_number())
        w = t["width"].get<double>();
    else if (t.contains("radius_guess"))
        w = 2 * t["radius_guess"].get<double>();
    const double r = w / 2;
    if (norm(b - a) < kEps || r <= 0)
        throw FeatureError("a slot needs two different centres and a width");
    const std::string p0 = m.newPoint(a - n * r), p1 = m.newPoint(b - n * r), p2 = m.newPoint(b + n * r),
                      p3 = m.newPoint(a + n * r);
    const std::string bottom = m.line(p0, p1);
    const std::string right = m.arc(c1, p1, p2);
    const std::string top = m.line(p2, p3);
    const std::string leftArc = m.arc(c0, p3, p0);
    const std::string axis = m.line(c0, c1, true);
    if (t.contains("length"))
        m.dim("distance", {axis}, t["length"]);
    bindSlot(m, t, {{"a", c0}, {"b", c1}, {"axis", axis}, {"cap0", leftArc}, {"cap1", right},
                    {"top", top}, {"bottom", bottom}});
    if (t.contains("center")) {
        const auto center = m.point(t["center"]);
        m.con("midpoint", {center, axis});
        bindSlot(m, t, {{"center", center}});
    }
    m.con("tangent", {bottom, right});
    m.con("tangent", {right, top});
    m.con("tangent", {top, leftArc});
    m.con("tangent", {leftArc, bottom});
    m.con("equal", {leftArc, right});
    if (t.contains("width"))
        m.dim("distance", {bottom, top}, t["width"]);
}

// Arc slot (Fusion's three-point / centre point arc slots): a construction arc down its middle
// (centre, radius, from "start" (radians) through "sweep" (signed)), the two sides concentric
// with it, half-circle ends tangent to both; "width" (optional) the ends' diameter.
void makeArcSlot(Maker& m, const Json& t)
{
    const std::string c = m.point(required(t, "center"));
    const P2 cp = m.pos(c);
    const double R = required(t, "radius").get<double>(), a0 = required(t, "start").get<double>(),
                 sw = required(t, "sweep").get<double>();
    double w = t.contains("width") && t["width"].is_number() ? t["width"].get<double>() : t.value("width_guess", 4.0);
    const double r = w / 2;
    if (!(R > 0) || !(r > 0) || r >= R || std::abs(sw) < 1e-6 || std::abs(sw) >= 2 * kPi - 1e-6)
        throw FeatureError("an arc slot needs a radius bigger than half its width and a sweep under a full turn");
    auto at = [&](double rr, double a) { return P2{cp[0] + rr * std::cos(a), cp[1] + rr * std::sin(a)}; };
    const double a1 = a0 + sw;
    const std::string e0 = m.newPoint(at(R, a0)), e1 = m.newPoint(at(R, a1));
    const std::string o0 = m.newPoint(at(R + r, a0)), o1 = m.newPoint(at(R + r, a1));
    const std::string i0 = m.newPoint(at(R - r, a0)), i1 = m.newPoint(at(R - r, a1));
    const bool ccw = sw > 0;
    const auto axis = m.arc(c, ccw ? e0 : e1, ccw ? e1 : e0, true);   // down its middle
    const std::string outer = ccw ? m.arc(c, o0, o1) : m.arc(c, o1, o0);
    const std::string inner = ccw ? m.arc(c, i0, i1) : m.arc(c, i1, i0);
    // The ends bulge away from the slot: back at its start, on past its end.
    const std::string cap0 = ccw ? m.arc(e0, i0, o0) : m.arc(e0, o0, i0);
    const std::string cap1 = ccw ? m.arc(e1, o1, i1) : m.arc(e1, i1, o1);
    bindSlot(m, t, {{"a", e0}, {"b", e1}, {"center", c}, {"axis", axis}, {"cap0", cap0},
                    {"cap1", cap1}, {"inner", inner}, {"outer", outer}});
    m.con("tangent", {outer, cap0});
    m.con("tangent", {inner, cap0});
    m.con("tangent", {outer, cap1});
    m.con("tangent", {inner, cap1});   // (the ends equal then: both span the same gap)
    if (t.contains("width"))
        m.dim("diameter", {cap0}, t["width"]);
}

// Regular polygon about a centre through a vertex: inscribed in (vertices on) or circumscribed
// about (sides tangent to) a construction circle; equal sides.
void makePolygon(Maker& m, const Json& t)
{
    const int n = t.value("sides", 6);
    if (n < 3 || n > 200)
        throw FeatureError("a polygon has 3 to 200 sides");
    const bool inscribed = t.value("inscribed", true);
    const std::string c = m.point(required(t, "center"));
    const P2 cp = m.pos(c), v = m.at(required(t, "vertex"));
    double R = norm(v - cp);
    if (R < kEps)
        throw FeatureError("the vertex is at the centre");
    const double a0 = angleOf(v - cp);
    const double vr = inscribed ? R : R / std::cos(kPi / n);   // vertex radius
    std::vector<std::string> pts, sides;
    for (int i = 0; i < n; ++i) {
        const double a = a0 + 2 * kPi * i / n + (inscribed ? 0 : kPi / n);
        pts.push_back(m.newPoint({cp[0] + vr * std::cos(a), cp[1] + vr * std::sin(a)}));
    }
    for (int i = 0; i < n; ++i)
        sides.push_back(m.line(pts[size_t(i)], pts[size_t((i + 1) % n)]));
    const std::string circ = m.circle(c, R, true);
    if (t.contains("radius"))
        m.dim("radius", {circ}, t["radius"]);
    if (t.contains("edge"))   // an edge polygon's side length
        m.dim("distance", {sides[0]}, t["edge"]);
    if (inscribed) {
        // Vertices on the circle, sides equal: regular.
        for (int i = 0; i < n; ++i) {
            m.con("coincident", {pts[size_t(i)], circ});
            if (i > 0)
                m.con("equal", {sides[0], sides[size_t(i)]});
        }
    } else {
        // Sides tangent to the circle, vertices on a concentric one: every side is then the same
        // chord of the outer circle, so the polygon is regular.
        const std::string vc = m.circle(c, vr, true);
        for (int i = 0; i < n; ++i) {
            m.con("tangent", {sides[size_t(i)], circ});
            m.con("coincident", {pts[size_t(i)], vc});
        }
    }
}

// Arc tangent to a curve at one of its ends, to a point.
void makeTangentArc(Maker& m, const Json& t)
{
    const std::string from = required(t, "from").get<std::string>();
    const Json& c = m.curveOrThrow(from);
    // Which end: the one given, else the nearer to the target.
    const P2 to = m.at(required(t, "to"));
    std::vector<std::string> ends;
    for (const char* k : {"p0", "p1", "start", "end"})
        if (c.contains(k))
            ends.push_back(c[k].get<std::string>());
    if (ends.size() != 2)
        throw FeatureError("a tangent arc starts at the end of a line or an arc");
    std::string at = t.value("at", std::string());
    if (at.empty())
        at = norm(m.pos(ends[0]) - to) < norm(m.pos(ends[1]) - to) ? ends[0] : ends[1];
    const P2 p = m.pos(at);
    // Tangent direction at that end, pointing out of the curve.
    P2 dir;
    if (c["type"] == "line") {
        const P2 o = m.pos(at == ends[0] ? ends[1] : ends[0]);
        dir = unit(p - o);
    } else {
        const P2 ctr = m.pos(c["center"]);
        const P2 radial = unit(p - ctr);
        dir = at == c["end"].get<std::string>() ? left(radial) : left(radial) * -1.0;
    }
    const P2 chord = to - p;
    const double side = cross(dir, chord);
    if (norm(chord) < kEps || std::abs(side) < 1e-9 * norm(chord))
        throw FeatureError("the end point is straight ahead: that's a line, not an arc");
    // Centre on the normal at p, as far from p as from the target.
    const P2 nrm = side > 0 ? left(dir) : left(dir) * -1.0;
    const double k = dot(chord, chord) / (2 * dot(nrm, chord));
    const std::string ctr = m.newPoint(p + nrm * k);
    const std::string end = t.contains("to") && t["to"].is_string() ? t["to"].get<std::string>() : m.newPoint(to);
    const bool construction = t.value("construction", false);
    const std::string a = side > 0 ? m.arc(ctr, at, end, construction) : m.arc(ctr, end, at, construction);
    m.con("tangent", {from, a});
}

// Fillet the corner where two curves (lines or arcs) meet: they end at the new arc, which is
// tangent to both, with a radius dimension. A corner something else refers to stays where it
// was, on both curves (the virtual sharp); lengths of filleted lines keep measuring to it.
// One corner's fillet (its arc); `dimension`: the radius dimension too.
std::string filletCorner(Maker& m, const Json& t, const std::string& p, bool dimension)
{
    const auto at = m.cornerCurves(p);
    if (at.size() != 2)
        throw FeatureError("a fillet goes where exactly two curves meet");
    struct Side {
        std::string id, type;
        std::string far;    // a line's other end
        P2 a{}, c{};        // line: the far end; arc: the centre
        double R = 0;
        Shape shape;        // the curve as it is now
    };
    Side sd[2];
    for (int i = 0; i < 2; ++i) {
        const Json& c = m.curveOrThrow(at[size_t(i)]);
        sd[i].id = at[size_t(i)];
        sd[i].type = c["type"].get<std::string>();
        if (sd[i].type == "line") {
            sd[i].far = c["p0"] == p ? c["p1"].get<std::string>() : c["p0"].get<std::string>();
            sd[i].a = m.pos(sd[i].far);
        } else if (sd[i].type == "arc") {
            sd[i].c = m.pos(c["center"]);
            sd[i].R = norm(m.pos(c["start"]) - sd[i].c);
        } else {
            throw FeatureError("fillets are between lines and arcs");
        }
        sd[i].shape = shapeOf(m, c);
    }
    double r = 1;
    if (t.contains("radius") && t["radius"].is_number())
        r = t["radius"].get<double>();
    else if (t.contains("radius_guess"))
        r = t["radius_guess"].get<double>();
    if (r <= 0)
        throw FeatureError("a fillet needs a positive radius");
    const P2 corner = m.pos(p);

    // Candidate centres: where the curves' offsets by r cross.
    auto offsets = [&](const Side& x) {
        std::vector<Shape> out;
        if (x.type == "line") {
            const P2 n = left(unit(corner - x.a)) * r;
            for (double sg : {1.0, -1.0}) {
                Shape l;
                l.type = "line";
                l.a = x.a + n * sg;
                l.b = corner + n * sg;
                out.push_back(l);
            }
        } else {
            for (double rr : {x.R + r, x.R - r})
                if (rr > 1e-9) {
                    Shape c;
                    c.type = "circle";
                    c.c = x.c;
                    c.r = rr;
                    c.sweep = 2 * kPi;
                    out.push_back(c);
                }
        }
        return out;
    };
    auto crossings = [](const Shape& x, const Shape& y) {
        std::vector<P2> out;
        if (x.type == "line" && y.type == "line") {
            const P2 d1 = x.b - x.a, d2 = y.b - y.a;
            const double den = cross(d1, d2);
            if (std::abs(den) > 1e-12)
                out.push_back(x.a + d1 * (cross(y.a - x.a, d2) / den));
            return out;
        }
        // Infinite lines here: intersect() bounds them, so stretch them first.
        Shape xx = x, yy = y;
        for (Shape* l : {&xx, &yy})
            if (l->type == "line") {
                const P2 d = l->b - l->a;
                l->a = l->a - d * 1e3;
                l->b = l->b + d * 1e3;
            }
        return intersect(xx, yy);
    };
    // The tangent point on a side for a centre, and whether it lies on what stays of the curve.
    auto touch = [&](const Side& x, P2 centre, P2& tp) {
        if (x.type == "line") {
            const P2 d = corner - x.a;
            const double k = dot(centre - x.a, d) / dot(d, d);
            tp = x.a + d * k;
            return k > 1e-9 && k < 1 - 1e-9;
        }
        tp = x.c + unit(centre - x.c) * x.R;
        return onShape(x.shape, tp, 1e-9);
    };
    double best = 1e300;
    P2 centre{}, t1{}, t2{};
    for (const Shape& o0 : offsets(sd[0]))
        for (const Shape& o1 : offsets(sd[1]))
            for (const P2& c : crossings(o0, o1)) {
                P2 q1, q2;
                if (!touch(sd[0], c, q1) || !touch(sd[1], c, q2))
                    continue;
                const double dist = norm(c - corner);
                if (dist < best) {
                    best = dist;
                    centre = c;
                    t1 = q1;
                    t2 = q2;
                }
            }
    if (best == 1e300)
        throw FeatureError("a fillet of that radius doesn't fit here");

    const std::string q1 = m.newPoint(t1), q2 = m.newPoint(t2), ctr = m.newPoint(centre);
    for (int i = 0; i < 2; ++i) {
        Json& c = m.curveOrThrow(at[size_t(i)]);
        for (const char* k : {"p0", "p1", "start", "end"})
            if (c.contains(k) && c[k] == p)
                c[k] = i == 0 ? q1 : q2;
    }
    // The short way round from one tangent point to the other, counter-clockwise.
    const bool ccw = cross(t1 - centre, t2 - centre) > 0;
    const std::string arc = ccw ? m.arc(ctr, q1, q2) : m.arc(ctr, q2, q1);
    m.con("tangent", {at[0], arc});
    m.con("tangent", {at[1], arc});
    // A length on a filleted line keeps measuring to the corner (Fusion's virtual sharp).
    for (Json& dm : m.d["dimensions"]) {
        if (dm.value("type", "") != "distance" || dm["refs"].size() != 1)
            continue;
        const std::string lid = dm["refs"][0].get<std::string>();
        for (const Side& x : sd)
            if (x.type == "line" && x.id == lid) {
                dm["refs"] = Json::array({x.far, p});
                dm.erase("flip");
            }
    }
    // The corner kept where something still holds it (a dimension, a construction line ending
    // there): at the sides' virtual sharp, on both.
    if (p == sketch::kOrigin || m.referenced(p) || !m.curvesAt(p).empty()) {
        m.con("coincident", {p, at[0]});
        m.con("coincident", {p, at[1]});
    } else {
        m.d["points"].erase(p);
    }
    if (dimension && t.contains("radius"))
        m.dim("radius", {arc}, t["radius"]);
    return arc;
}

// Fillet a corner ("point"), or several ("points": SolidWorks' similar corners, filleted at once):
// the first gets the radius dimension, the others are held equal to it (one value for all).
void makeFillet(Maker& m, const Json& t)
{
    if (!t.contains("points")) {
        filletCorner(m, t, required(t, "point").get<std::string>(), true);
        return;
    }
    std::string first;
    for (const Json& v : t["points"]) {
        const std::string arc = filletCorner(m, t, v.get<std::string>(), first.empty());
        if (first.empty())
            first = arc;
        else
            m.con("equal", {first, arc});
    }
    if (first.empty())
        throw FeatureError("no corners to fillet");
}

// Extend: the end of a line or arc nearer to `at` runs on to the nearest curve it meets.
void makeExtend(Maker& m, const Json& t)
{
    const std::string id = required(t, "curve").get<std::string>();
    Json& c = m.curveOrThrow(id);
    const std::string type = c["type"].get<std::string>();
    if (type != "line" && type != "arc")
        throw FeatureError("extend works on lines and arcs");
    const P2 click = m.at(required(t, "at"));
    const char* k0 = type == "line" ? "p0" : "start";
    const char* k1 = type == "line" ? "p1" : "end";
    const std::string e0 = c[k0].get<std::string>(), e1 = c[k1].get<std::string>();
    const bool atEnd = norm(m.pos(e1) - click) <= norm(m.pos(e0) - click);
    const Shape s0 = shapeOf(m, c);
    // Beyond that end: the curve continued (a long line, or the rest of the circle).
    Shape beyond = s0;
    if (type == "line") {
        const P2 d = s0.b - s0.a;
        beyond.a = atEnd ? s0.b : s0.a;
        beyond.b = atEnd ? s0.b + d * 1e4 : s0.a - d * 1e4;
    } else {
        beyond.a0 = atEnd ? s0.a0 + s0.sweep : s0.a0 + s0.sweep;
        beyond.sweep = 2 * kPi - s0.sweep;
        if (!atEnd) {
            beyond.a0 = s0.a0 + s0.sweep;   // same piece; the nearest from the other side
        }
    }
    struct Hit {
        double d;
        P2 p;
        std::string by;
    };
    std::vector<Hit> hits;
    const P2 from = m.pos(atEnd ? e1 : e0);
    for (const Json& o : m.d["curves"]) {
        if (o["id"] == id)
            continue;
        try {
            for (const P2& q : intersect(beyond, shapeOf(m, o))) {
                // Distance along the way out from the end (arcs: the angle turned).
                double dist;
                if (type == "line") {
                    dist = norm(q - from);
                } else {
                    const double a = wrap(angleOf(q - s0.c) - angleOf(from - s0.c));
                    dist = atEnd ? a : 2 * kPi - a;
                }
                if (dist > 1e-9)
                    hits.push_back({dist, q, o["id"].get<std::string>()});
            }
        } catch (const FeatureError&) {
        }
    }
    if (hits.empty())
        throw FeatureError("nothing to extend to");
    const Hit h = *std::min_element(hits.begin(), hits.end(), [](const Hit& x, const Hit& y) { return x.d < y.d; });
    // The end moves there; one other curves share gets a new point for this one instead.
    const std::string endId = atEnd ? e1 : e0;
    std::string q = endId;
    if (m.curvesAt(endId).size() > 1 || m.referenced(endId) || endId == sketch::kOrigin)
        q = m.newPoint(h.p);
    else
        m.d["points"][endId] = Json::array({h.p[0], h.p[1]});
    m.curveOrThrow(id)[atEnd ? k1 : k0] = q;
    m.con("coincident", {q, h.by});
}

// Circular pattern: copies of curves turned about a centre, count in all over `angle`
// (360 deg: equal steps round; less: from the first to the last).
void makeCircularPattern(Maker& m, const Json& t)
{
    const std::string centre = m.point(required(t, "center"));
    const int count = t.value("count", 3);
    if (count < 2 || count > 500)
        throw FeatureError("a pattern has 2 to 500 copies");
    double total = 2 * kPi;
    if (t.contains("angle_guess"))
        total = t["angle_guess"].get<double>();
    else if (t.contains("angle") && t["angle"].is_number())
        total = t["angle"].get<double>() * kPi / 180;
    const bool full = std::abs(std::abs(total) - 2 * kPi) < 1e-9;
    const double step = total / (full ? count : count - 1);
    const P2 cp = m.pos(centre);
    std::vector<std::string> items;
    for (const Json& v : required(t, "items"))
        items.push_back(v.get<std::string>());
    std::set<std::string> pts;
    for (const auto& id : items)
        for (const auto& pp : m.pointsOf(m.curveOrThrow(id)))
            if (pp != centre)
                pts.insert(pp);
    Json copies = Json::array();
    std::vector<std::pair<std::string, std::string>> circles;   // original, copy (equal radii)
    for (int k = 1; k < count; ++k) {
        const double a = step * k, ca = std::cos(a), sa = std::sin(a);
        std::map<std::string, std::string> to;
        Json map = Json::object();
        for (const auto& pp : pts) {
            const P2 d = m.pos(pp) - cp;
            to[pp] = m.newPoint({cp[0] + d[0] * ca - d[1] * sa, cp[1] + d[0] * sa + d[1] * ca});
            map[pp] = to[pp];
        }
        for (const auto& id : items) {
            const Json c = m.curveOrThrow(id);
            const std::string nc = m.addCurve(m.renamed(c, to));
            if (c["type"] == "circle")
                circles.push_back({id, nc});
        }
        copies.push_back({{"k", k}, {"points", map}});
    }
    Json pat = {{"type", "circular"}, {"center", centre}, {"count", count},
                {"angle", t.contains("angle") ? t["angle"] : Json("360 deg")}, {"copies", copies}};
    m.pattern(pat);
    for (const auto& [a, b] : circles)
        m.con("equal", {a, b});
}

// Rectangular pattern: copies of curves in a grid along a direction (a line, or the x axis)
// and across it.
void makeRectangularPattern(Maker& m, const Json& t)
{
    const Json& cnt = required(t, "count");
    const int nx = cnt.at(0).get<int>(), ny = cnt.size() > 1 ? cnt.at(1).get<int>() : 1;
    if (nx < 1 || ny < 1 || nx * ny < 2 || nx * ny > 2000)
        throw FeatureError("a rectangular pattern has 2 to 2000 copies");
    const Json spacing = required(t, "spacing");
    std::array<double, 2> g{10, 10};
    for (int i = 0; i < 2; ++i) {
        if (t.contains("spacing_guess"))
            g[size_t(i)] = t["spacing_guess"].at(size_t(i)).get<double>();
        else if (spacing.at(size_t(i)).is_number())
            g[size_t(i)] = spacing.at(size_t(i)).get<double>();
    }
    P2 u{1, 0};
    std::string direction = "X";
    if (t.contains("direction") && t["direction"].is_string() && t["direction"] != "X") {
        direction = t["direction"].get<std::string>();
        const Json& l = m.curveOrThrow(direction);
        if (l["type"] != "line")
            throw FeatureError("a pattern direction is a line");
        u = unit(m.pos(l["p1"]) - m.pos(l["p0"]));
    }
    const P2 n = left(u);
    std::vector<std::string> items;
    for (const Json& v : required(t, "items"))
        items.push_back(v.get<std::string>());
    std::set<std::string> pts;
    for (const auto& id : items)
        for (const auto& pp : m.pointsOf(m.curveOrThrow(id)))
            pts.insert(pp);
    Json copies = Json::array();
    std::vector<std::pair<std::string, std::string>> circles;
    for (int i = 0; i < nx; ++i)
        for (int j = 0; j < ny; ++j) {
            if (i == 0 && j == 0)
                continue;
            std::map<std::string, std::string> to;
            Json map = Json::object();
            for (const auto& pp : pts) {
                to[pp] = m.newPoint(m.pos(pp) + u * (g[0] * i) + n * (g[1] * j));
                map[pp] = to[pp];
            }
            for (const auto& id : items) {
                const Json c = m.curveOrThrow(id);
                const std::string nc = m.addCurve(m.renamed(c, to));
                if (c["type"] == "circle")
                    circles.push_back({id, nc});
            }
            copies.push_back({{"i", i}, {"j", j}, {"points", map}});
        }
    Json pat = {{"type", "rectangular"}, {"count", Json::array({nx, ny})}, {"spacing", spacing},
                {"direction", direction}, {"copies", copies}};
    m.pattern(pat);
    for (const auto& [a, b] : circles)
        m.con("equal", {a, b});
}

// Trim: remove the piece of a curve between the intersections either side of a point on it.
// Where every other curve crosses a curve, inside it (not at its ends, where curves merely
// touch), in order along it.
//
// Curves drawn onto a curve end on it only as nearly as the solver puts them, so where they meet
// is found to a distance (kCutTol), not to the last digit: else a line ending on a circle may or
// may not cut it, and a circle cut by fewer than two goes whole. A curve's end on the curve is a
// cut at that very point ("point"), which the trimmed curve then shares.
constexpr double kCutTol = 1e-5;   // mm
struct Cut {
    double t;
    P2 p;
    std::string by;
    std::string point;   // the end of `by` there, if it ends there
};
std::vector<Cut> innerCuts(Maker& m, const std::string& id, const Shape& s)
{
    std::vector<Cut> cuts;
    std::set<std::string> own;
    for (const std::string& p : m.pointsOf(m.curveOrThrow(id)))
        own.insert(p);
    const double scale = s.type == "line" ? std::max(norm(s.b - s.a), 1e-12) : std::max(s.r, 1e-12);
    // Other curves the arithmetic below doesn't know, as polylines (the sketch parsed once).
    std::optional<cc::sketch::Sketch> parsed;
    auto sampled = [&](const std::string& cid) -> std::vector<std::array<double, 2>> {
        try {
            if (!parsed)
                parsed = parseSketch(m.d, [](const Json& j, UnitKind) { return j.is_number() ? j.get<double>() : 1.0; });
            if (const auto* c = parsed->curve(cid))
                return cc::sketch::sampleCurve(*parsed, *c, 720);
        } catch (const std::exception&) {
        }
        return {};
    };
    // Distance from the shape (within its extent) of a point.
    auto distTo = [&](P2 p) {
        if (s.type == "line") {
            const double t = std::clamp(paramOf(s, p), 0.0, 1.0);
            return norm(pointAt(s, t) - p);
        }
        if (!onShapeLen(s, p, kCutTol))
            return 1e300;
        return std::abs(norm(p - s.c) - s.r);
    };
    for (const Json& o : m.d["curves"]) {
        if (o["id"] == id)
            continue;
        const std::string by = o["id"].get<std::string>();
        // Its ends on this curve (not a projected curve's: those are the body's, not to share).
        std::vector<std::string> ends;
        if (o.value("_context", false))
            goto crossings;
        for (const char* k : {"p0", "p1", "start", "end"})
            if (o.contains(k) && o[k].is_string())
                ends.push_back(o[k].get<std::string>());
        if (o.contains("points") && o["points"].is_array() && !o["points"].empty()) {
            ends.push_back(o["points"].front().get<std::string>());
            ends.push_back(o["points"].back().get<std::string>());
        }
        for (const std::string& e : ends) {
            if (own.count(e))
                continue;   // where they're already joined
            P2 q;
            try {
                q = m.pos(e);
            } catch (const FeatureError&) {
                continue;
            }
            if (distTo(q) < kCutTol)
                cuts.push_back({paramOf(s, q), q, by, e});
        }
    crossings:
        try {
            for (const P2& p : intersect(s, shapeOf(m, o), kCutTol))
                cuts.push_back({paramOf(s, p), p, by, ""});
        } catch (const FeatureError&) {
            // A spline, ellipse or conic: where its fine polyline crosses (the cut's new point is
            // then held on the curve itself, so the solver puts it exactly there).
            const auto pts = sampled(by);
            for (size_t i = 1; i < pts.size(); ++i) {
                Shape seg;
                seg.type = "line";
                seg.a = {pts[i - 1][0], pts[i - 1][1]};
                seg.b = {pts[i][0], pts[i][1]};
                if (norm(seg.b - seg.a) < 1e-12)
                    continue;
                for (const P2& p : intersect(s, seg, kCutTol))
                    cuts.push_back({paramOf(s, p), p, by, ""});
            }
        }
    }
    const bool closed = s.type == "circle";   // no ends: a crossing at angle 0 counts too
    const double end = s.type == "line" ? 1.0 : s.sweep;
    const double tol = kCutTol / scale;   // as a parameter
    for (Cut& k : cuts)
        if (!closed && s.type != "line" && k.t > end + tol)
            k.t -= 2 * kPi;   // just before an arc's start
    std::sort(cuts.begin(), cuts.end(), [](const Cut& x, const Cut& y) { return x.t < y.t; });
    std::vector<Cut> inner;
    for (const Cut& k : cuts) {
        if (!(closed || (k.t > tol && k.t < end - tol)))
            continue;
        if (!inner.empty() && k.t - inner.back().t <= tol) {
            if (inner.back().point.empty() && !k.point.empty())
                inner.back() = k;   // the same place: a curve's end there wins (it's shared)
            continue;
        }
        inner.push_back(k);
    }
    if (closed && inner.size() > 1 && inner.front().t + end - inner.back().t <= tol) {
        // The same crossing either side of angle 0 (a curve ending there, a tangent touching
        // there): one, kept first in order (a shared point wins, its angle just below 0, not
        // near 2 pi, else every click would fall before it).
        if (inner.front().point.empty() && !inner.back().point.empty()) {
            inner.front() = inner.back();
            inner.front().t -= 2 * kPi;
        }
        inner.pop_back();
    }
    return inner;
}

// The point a trimmed curve ends at a cut: another curve's end there (shared, and no longer held
// onto this curve, which now ends there), or a new point held on the curve that crosses.
std::string endAt(Maker& m, const Cut& k, const std::string& self)
{
    if (k.point.empty()) {
        const std::string q = m.newPoint(k.p);
        m.con("coincident", {q, k.by});
        return q;
    }
    Json kept = Json::array();
    for (const Json& c : m.d.value("constraints", Json::array())) {
        const Json refs = c.value("refs", Json::array());
        const bool onSelf = c.value("type", "") == "coincident" && refs.size() == 2 &&
                            ((refs[0] == k.point && refs[1] == self) || (refs[1] == k.point && refs[0] == self));
        if (!onSelf)
            kept.push_back(c);
    }
    m.d["constraints"] = kept;
    return k.point;
}

// A length on a curve that was cut no longer means what it did.
void dropLengths(Maker& m, const std::string& id)
{
    Json kept = Json::array();
    for (const Json& dm : m.d["dimensions"])
        if (!(dm["refs"].size() == 1 && dm["refs"][0] == id && dm.value("type", "") == "distance"))
            kept.push_back(dm);
    m.d["dimensions"] = kept;
}

void makeTrim(Maker& m, const Json& t)
{
    // The curve, or (no "curve") the line / circle / arc nearest "at" now, within "reach": a drag
    // across several trims them in turn, each finding its piece as the ones before left it.
    std::string id;
    if (t.contains("curve") && t["curve"].is_string()) {
        id = t["curve"].get<std::string>();
    } else {
        const P2 click = m.at(required(t, "at"));
        double best = t.value("reach", 1e300);
        for (const Json& o : m.d.value("curves", Json::array())) {
            if (o.value("_context", false))
                continue;   // (projected: the body's, not trimmed)
            Shape s;
            try {
                s = shapeOf(m, o);
            } catch (const std::exception&) {
                continue;
            }
            double tp = paramOf(s, click);
            if (s.type == "line")
                tp = std::clamp(tp, 0.0, 1.0);
            else if (s.type == "arc" && tp > s.sweep)
                tp = tp - s.sweep < 2 * kPi - tp ? s.sweep : 0.0;
            const double d = norm(pointAt(s, tp) - click);
            if (d < best) {
                best = d;
                id = o.value("id", "");
            }
        }
        if (id.empty())
            return;   // nothing there (any more)
    }
    Json& c = m.curveOrThrow(id);
    // Its points: those no curve uses after the trim go too (with what holds them).
    std::set<std::string> itsPoints;
    for (const char* k : {"p0", "p1", "center", "start", "end"})
        if (c.contains(k) && c[k].is_string())
            itsPoints.insert(c[k].get<std::string>());
    const Shape s = shapeOf(m, c);
    const P2 click = m.at(required(t, "at"));
    const double tc = paramOf(s, click);
    const std::vector<Cut> inner = innerCuts(m, id, s);
    std::vector<std::string> remove;
    auto dropCurve = [&] { remove.push_back(id); };
    if (s.type == "circle") {
        if (inner.size() < 2) {
            dropCurve();
        } else {
            // The circle becomes the arc that is left: from the cut after the click round to the
            // one before it.
            const Cut* before = &inner.back();
            const Cut* after = &inner.front();
            for (const Cut& k : inner) {
                if (k.t < tc)
                    before = &k;
                else if (k.t > tc) {
                    after = &k;
                    break;
                }
            }
            if (tc < inner.front().t)
                before = &inner.back();
            const Cut ka = *after, kb = *before;
            const std::string pa = endAt(m, ka, id), pb = endAt(m, kb, id);
            Json& cc = m.curveOrThrow(id);
            cc["type"] = "arc";
            cc["start"] = pa;
            cc["end"] = pb;
            cc.erase("radius");
        }
    } else {
        const Cut* lo = nullptr;
        const Cut* hi = nullptr;
        for (const Cut& k : inner) {
            if (k.t < tc)
                lo = &k;
            else if (!hi)
                hi = &k;
        }
        const char* k0 = s.type == "line" ? "p0" : "start";
        const char* k1 = s.type == "line" ? "p1" : "end";
        if (!lo && !hi) {
            dropCurve();
        } else if (!lo) {   // from the start to the first cut: the curve now starts there
            const std::string q = endAt(m, *hi, id);
            m.curveOrThrow(id)[k0] = q;
        } else if (!hi) {   // from the last cut to the end
            const std::string q = endAt(m, *lo, id);
            m.curveOrThrow(id)[k1] = q;
        } else {            // in the middle: two pieces
            const std::string qa = endAt(m, *lo, id), qb = endAt(m, *hi, id);
            Json& cc = m.curveOrThrow(id);
            Json piece = cc;
            piece.erase("id");
            piece[k0] = qb;
            const std::string oldEnd = cc[k1].get<std::string>();
            piece[k1] = oldEnd;
            cc[k1] = qa;
            const std::string second = m.addCurve(piece);
            if (s.type == "line")
                m.con("collinear", {id, second});
            else
                m.con("equal", {id, second});   // one centre already: the same circle
        }
        dropLengths(m, id);
    }
    if (!remove.empty()) {
        Json curves = Json::array();
        for (const Json& o : m.d["curves"])
            if (!(o["id"] == id))
                curves.push_back(o);
        m.d["curves"] = curves;
        for (const char* key : {"constraints", "dimensions"}) {
            Json kept = Json::array();
            for (const Json& k : m.d[key]) {
                bool uses = false;
                for (const Json& r : k.value("refs", Json::array()))
                    uses = uses || r == id;
                if (!uses)
                    kept.push_back(k);
            }
            m.d[key] = kept;
        }
    }
    // Points left on no curve (the trimmed-off end, a deleted circle's centre): gone, with the
    // constraints and dimensions on them (Fusion leaves no stray points).
    std::set<std::string> used;
    std::function<void(const Json&)> collect = [&](const Json& j) {
        if (j.is_string())
            used.insert(j.get<std::string>());
        else if (j.is_structured())
            for (const Json& v : j)
                collect(v);
    };
    for (const Json& o : m.d.value("curves", Json::array()))
        collect(o);
    for (const Json& o : m.d.value("texts", Json::array()))
        collect(o);
    for (const Json& o : m.d.value("patterns", Json::array()))
        collect(o);
    std::set<std::string> orphans;
    for (const std::string& p : itsPoints)
        if (p != "O" && !used.count(p) && m.d.contains("points") && m.d["points"].contains(p))
            orphans.insert(p);
    if (!orphans.empty()) {
        for (const std::string& p : orphans)
            m.d["points"].erase(p);
        for (const char* key : {"constraints", "dimensions"}) {
            Json kept = Json::array();
            for (const Json& k : m.d.value(key, Json::array())) {
                bool uses = false;
                for (const Json& r : k.value("refs", Json::array()))
                    uses = uses || (r.is_string() && orphans.count(r.get<std::string>()));
                if (!uses)
                    kept.push_back(k);
            }
            m.d[key] = kept;
        }
    }
}

// The piece a trim at `click` would take away (its line ends, or its arc's centre, radius and
// angles counter-clockwise), for the tool's hover: what makeTrim removes.
Json trimPieceOf(Maker& m, const std::string& id, P2 click)
{
    const Json& c = m.curveOrThrow(id);
    const Shape s = shapeOf(m, c);
    const double tc = paramOf(s, click);
    const std::vector<Cut> inner = innerCuts(m, id, s);
    auto P = [](P2 p) { return Json::array({p[0], p[1]}); };
    auto arc = [&](double t0, double t1) {
        return Json{{"arc", {{"c", P(s.c)}, {"r", s.r}, {"a0", s.a0 + t0}, {"a1", s.a0 + t1}}}};
    };
    if (s.type == "circle") {
        if (inner.size() < 2)
            return arc(0, 2 * kPi);
        const Cut* before = &inner.back();
        const Cut* after = &inner.front();
        for (const Cut& k : inner) {
            if (k.t < tc)
                before = &k;
            else if (k.t > tc) {
                after = &k;
                break;
            }
        }
        if (tc < inner.front().t)
            before = &inner.back();
        double t1 = after->t;
        while (t1 <= before->t)
            t1 += 2 * kPi;
        return arc(before->t, t1);
    }
    const Cut* lo = nullptr;
    const Cut* hi = nullptr;
    for (const Cut& k : inner) {
        if (k.t < tc)
            lo = &k;
        else if (!hi)
            hi = &k;
    }
    const double end = s.type == "line" ? 1.0 : s.sweep;
    const double t0 = lo ? lo->t : 0.0, t1 = hi ? hi->t : end;
    if (s.type == "line")
        return {{"line", Json::array({P(pointAt(s, t0)), P(pointAt(s, t1))})}};
    return arc(t0, t1);
}

// Mirror curves about a line: copies held symmetric (points on the line are shared).
void makeMirror(Maker& m, const Json& t)
{
    // "constrain": false: free copies (no symmetric / equal constraints back to the originals).
    const bool tie = t.value("constrain", true);
    const std::string axisId = required(t, "line").get<std::string>();
    P2 la, lb;
    if (axisId == sketch::kAxisX) {
        la = {0, 0};
        lb = {1, 0};
    } else if (axisId == sketch::kAxisY) {
        la = {0, 0};
        lb = {0, 1};
    } else {
        const Json& ax = m.curveOrThrow(axisId);
        if (ax["type"] != "line")
            throw FeatureError("mirror about a line");
        la = m.pos(ax["p0"]);
        lb = m.pos(ax["p1"]);
    }
    const P2 u = unit(lb - la);
    auto mirror = [&](P2 p) {
        const P2 d = p - la;
        return la + u * (2 * dot(d, u)) - d;
    };
    std::map<std::string, std::string> copyOf;   // original point -> its mirror
    std::map<std::string, std::string> tieOf;    // a mirror point -> its symmetric constraint
    std::vector<std::array<std::string, 3>> arcsTied;   // mirrored arcs: centre, start, end
    auto mirrored = [&](const std::string& pid) {
        auto it = copyOf.find(pid);
        if (it != copyOf.end())
            return it->second;
        const P2 p = m.pos(pid);
        std::string q;
        // On the line (held there, one of its ends, or as near as the solver puts it): shared. (A
        // copy a hair away, held symmetric to it, says what "on the line" says: refused as
        // over-constraining, the mirror didn't go through.)
        bool held = false;
        for (const Json& k : m.d.value("constraints", Json::array())) {
            const Json r = k.value("refs", Json::array());
            held = held || (k.value("type", "") == "coincident" && r.size() == 2 &&
                            ((r[0] == pid && r[1] == axisId) || (r[1] == pid && r[0] == axisId)));
        }
        if (axisId != sketch::kAxisX && axisId != sketch::kAxisY) {
            const Json& ax = m.curveOrThrow(axisId);
            held = held || ax["p0"] == pid || ax["p1"] == pid;
        }
        const double span = std::max(1.0, norm(lb - la));
        if (held || std::abs(cross(u, p - la)) < 1e-6 * span) {
            q = pid;   // on the line: shared
        } else {
            q = m.newPoint(mirror(p));
            if (tie)
                tieOf[q] = m.con("symmetric", {pid, q, axisId});
        }
        copyOf[pid] = q;
        return q;
    };
    for (const Json& idv : required(t, "items")) {
        const std::string id = idv.get<std::string>();
        if (id == axisId)
            continue;   // the mirror line among them (a box round everything): it stays itself
        const Json c = m.curveOrThrow(id);
        const std::string type = c["type"].get<std::string>();
        if (type == "line") {
            // A line along the mirror line is its own mirror: no copy over it.
            const P2 a = m.pos(c["p0"]), b = m.pos(c["p1"]);
            const double span = std::max(1.0, norm(lb - la));
            if (std::abs(cross(u, a - la)) < 1e-6 * span && std::abs(cross(u, b - la)) < 1e-6 * span)
                continue;
            m.line(mirrored(c["p0"]), mirrored(c["p1"]), c.value("construction", false));
        } else if (type == "circle") {
            const std::string ctr = mirrored(c["center"]);
            const std::string nc = m.circle(ctr, c["radius"].get<double>(), c.value("construction", false));
            if (tie)
                m.con("equal", {id, nc});
        } else if (type == "arc") {
            // A mirror image runs the other way: its start is the image of the end.
            const std::string qc = mirrored(c["center"]), qs = mirrored(c["end"]), qe = mirrored(c["start"]);
            m.arc(qc, qs, qe, c.value("construction", false));
            arcsTied.push_back({qc, qs, qe});
        }
    }
    // An arc holds its ends at one radius from its centre: its centre and ends all tied symmetric
    // say that once too often (the sketch refused the mirror as over-constraining). One tie per
    // arc keeps only its square-across half: an end's (not one another arc already has), else its
    // centre's.
    // Which half: the one whose line crosses what the arc already holds the point to (its
    // circle, for an end; for the centre, square across its two ends on the line), not one that
    // only touches it there (an end at the circle's top: a double root, singular again).
    std::set<std::string> halved;
    const P2 nrm = left(u);
    for (const auto& pts : arcsTied)
        for (const std::string& q : {pts[2], pts[1], pts[0]}) {
            auto it = tieOf.find(q);
            if (it == tieOf.end() || halved.count(q))
                continue;
            std::string half = "middle";
            if (q != pts[0]) {
                const P2 radial = unit(m.pos(q) - m.pos(pts[0]));
                // (Square across holds it to a line across the mirror line: it only touches the circle
                // where the radius runs along the mirror line; the middle one, across it.)
                half = std::abs(dot(radial, nrm)) >= std::abs(dot(radial, u)) ? "across" : "middle";
            }
            for (Json& k : m.d["constraints"])
                if (k.value("id", "") == it->second)
                    k["half"] = half;
            halved.insert(q);
            break;
        }
}

// Offset lines (a chain, or single lines) and circles by a distance (positive: to the left of
// each line, outwards for circles): parallel lines meeting at offset corners, concentric
// circles. One parameter drives every offset distance (the others are linked to the first).
// Offset (Fusion's): chains of lines and arcs, and circles, to one side by one distance. The
// chosen curves joined end to end are offset as chains: corners where neighbours' offsets meet
// (sharp, as Fusion's), a round corner about the vertex where they don't; tangent neighbours stay
// tangent. Which side: a closed chain outwards, an open one to the right going from its first
// end (or a lone line from p0 to p1); "flip": the other side. One parameter drives every offset
// ("distance", an expression, a positive length).
void makeOffset(Maker& m, const Json& t)
{
    double dist = 5;
    if (t.contains("distance") && t["distance"].is_number())
        dist = t["distance"].get<double>();
    else if (t.contains("distance_guess"))
        dist = t["distance_guess"].get<double>();
    const Json value = t.contains("distance") ? t["distance"] : Json(std::abs(dist));
    dist = std::abs(dist);
    if (dist < 1e-12)
        throw FeatureError("an offset needs a distance above 0");
    const double side = t.value("flip", false) ? -1.0 : 1.0;
    const double s = side * dist;   // to the right of the travel

    struct Seg {
        std::string id;
        bool line = true;
        bool ccw = true;           // an arc's travel about its centre
        std::string pa, pb, pc;    // travel start / end, centre
        P2 a{}, b{}, c{};
        double r = 0;
        P2 oa{}, ob{};             // the offset's ends
        double orr = 0;            // the offset arc's radius
        std::string na, nb;        // their points
        std::string made;          // the offset curve
    };
    std::vector<Seg> segs;
    std::vector<std::string> circles;
    std::string first;   // the first offset dimension: the others follow its parameter (unseen)
    auto offsetDim = [&](const std::vector<std::string>& refs) {
        const std::string k = m.dim("distance", refs, value);
        if (first.empty()) {
            first = k;
        } else {
            m.out.linked.push_back({k, first});
            m.d["dimensions"].back()["hidden"] = true;
        }
    };
    for (const Json& v : required(t, "items")) {
        const std::string id = v.get<std::string>();
        const Json& c = m.curveOrThrow(id);
        const std::string type = c["type"].get<std::string>();
        if (type == "circle") {
            circles.push_back(id);
            continue;
        }
        if (type != "line" && type != "arc")
            throw FeatureError("offset lines, arcs and circles (not a " + type + ")");
        Seg g;
        g.id = id;
        g.line = type == "line";
        g.pa = c[g.line ? "p0" : "start"].get<std::string>();
        g.pb = c[g.line ? "p1" : "end"].get<std::string>();
        g.a = m.pos(g.pa);
        g.b = m.pos(g.pb);
        if (!g.line) {
            g.pc = c["center"].get<std::string>();
            g.c = m.pos(g.pc);
            g.r = norm(g.a - g.c);
        }
        segs.push_back(g);
    }
    auto reverse = [](Seg& g) {
        std::swap(g.pa, g.pb);
        std::swap(g.a, g.b);
        g.ccw = !g.ccw;
    };

    // Chains: curves joined end to end (a point shared, or ends at one place).
    std::map<std::string, std::vector<size_t>> at;   // point -> the segments ending there
    auto key = [&](const std::string& pid) {
        // Points at one place are one vertex (curves joined by a coincident, not a shared point).
        const P2 q = m.pos(pid);
        for (auto& [k, list] : at)
            if (norm(m.pos(k) - q) < 1e-7)
                return k;
        return pid;
    };
    std::vector<std::string> ka(segs.size()), kb(segs.size());
    for (size_t i = 0; i < segs.size(); ++i) {
        ka[i] = key(segs[i].pa);
        at[ka[i]].push_back(i);
        kb[i] = key(segs[i].pb);
        at[kb[i]].push_back(i);
    }
    bool branched = false;
    for (const auto& [k, list] : at)
        branched = branched || list.size() > 2;
    std::vector<std::vector<size_t>> chains;
    std::vector<bool> closed;
    std::vector<bool> used(segs.size(), false);
    auto walk = [&](size_t i0, const std::string& from) {
        std::vector<size_t> chain;
        size_t i = i0;
        std::string v = from;
        while (true) {
            used[i] = true;
            if (ka[i] != v) {   // travel from v
                reverse(segs[i]);
                std::swap(ka[i], kb[i]);
            }
            chain.push_back(i);
            v = kb[i];
            if (branched)
                break;   // where three or more meet: each curve on its own
            size_t next = segs.size();
            for (size_t j : at[v])
                if (!used[j])
                    next = j;
            if (next == segs.size())
                break;
            i = next;
        }
        chains.push_back(chain);
        closed.push_back(!branched && chain.size() > 1 && kb[chain.back()] == ka[chain.front()]);
    };
    for (size_t i = 0; i < segs.size(); ++i)   // open chains from an end
        if (!used[i]) {
            if (!branched && at[ka[i]].size() == 1)
                walk(i, ka[i]);
            else if (!branched && at[kb[i]].size() == 1)
                walk(i, kb[i]);
        }
    for (size_t i = 0; i < segs.size(); ++i)   // the rest: loops (or every curve, branched)
        if (!used[i])
            walk(i, ka[i]);

    auto right = [](P2 u) { return P2{u[1], -u[0]}; };
    // Where two offsets' carriers (whole lines, whole circles) cross, nearest `near`.
    auto meet = [&](const Seg& x, const Seg& y, P2 near, P2& out) {
        Shape sx, sy;
        auto shape = [&](const Seg& g, Shape& sh) {
            if (g.line) {
                sh.type = "line";
                const P2 u = unit(g.ob - g.oa);
                const double big = 1e6;
                sh.a = g.oa - u * big;
                sh.b = g.ob + u * big;
            } else {
                sh.type = "circle";
                sh.c = g.c;
                sh.r = g.orr;
                sh.sweep = 2 * kPi;
            }
        };
        shape(x, sx);
        shape(y, sy);
        double best = 1e300;
        for (const P2& q : intersect(sx, sy, 1e-9))
            if (norm(q - near) < best) {
                best = norm(q - near);
                out = q;
            }
        return best < 1e299;
    };

    for (size_t ci = 0; ci < chains.size(); ++ci) {
        std::vector<size_t>& chain = chains[ci];
        if (closed[ci]) {
            // Counter-clockwise, so the right is outwards.
            double area = 0;
            for (size_t i : chain) {
                const Seg& g = segs[i];
                if (g.line) {
                    area += cross(g.a, g.b) / 2;
                } else {
                    double a0 = angleOf(g.a - g.c), sw = wrap(angleOf(g.b - g.c) - a0);
                    if (!g.ccw)
                        sw = sw - 2 * kPi;
                    P2 prev = g.a;
                    for (int k = 1; k <= 24; ++k) {
                        const double a = a0 + sw * k / 24;
                        const P2 q{g.c[0] + g.r * std::cos(a), g.c[1] + g.r * std::sin(a)};
                        area += cross(prev, q) / 2;
                        prev = q;
                    }
                }
            }
            if (area < 0) {
                std::reverse(chain.begin(), chain.end());
                for (size_t i : chain) {
                    reverse(segs[i]);
                    std::swap(ka[i], kb[i]);
                }
            }
        }
        // Each one offset on its own.
        for (size_t i : chain) {
            Seg& g = segs[i];
            if (g.line) {
                const P2 n = right(unit(g.b - g.a)) * s;
                g.oa = g.a + n;
                g.ob = g.b + n;
            } else {
                g.orr = g.ccw ? g.r + s : g.r - s;
                if (g.orr <= 1e-9)
                    throw FeatureError("the offset is bigger than arc " + g.id);
                g.oa = g.c + unit(g.a - g.c) * g.orr;
                g.ob = g.c + unit(g.b - g.c) * g.orr;
            }
        }
        // Joins: tangent ones meet already; corners where the offsets cross (else a round one).
        struct Corner {
            P2 e{}, st{};
            std::string centre;
        };
        std::vector<Corner> rounds;
        std::vector<std::pair<size_t, size_t>> tangents;
        const size_t n = chain.size();
        const size_t joins = closed[ci] ? n : n - 1;
        for (size_t k = 0; k < joins; ++k) {
            Seg& x = segs[chain[k]];
            Seg& y = segs[chain[(k + 1) % n]];
            const P2 vtx = x.b;
            if (norm(x.ob - y.oa) < 1e-7 * (1 + dist)) {
                x.nb = y.na = m.newPoint(x.ob);
                if (!(x.line && y.line))
                    tangents.push_back({chain[k], chain[(k + 1) % n]});
                continue;
            }
            P2 q;
            if (meet(x, y, vtx, q) && norm(q - vtx) < 50 * dist + 1e-9) {
                x.ob = y.oa = q;
                x.nb = y.na = m.newPoint(q);
            } else {
                x.nb = m.newPoint(x.ob);
                y.na = m.newPoint(y.oa);
                rounds.push_back({x.ob, y.oa, x.pb});
            }
        }
        if (!closed[ci]) {
            Seg& f = segs[chain.front()];
            Seg& l = segs[chain.back()];
            if (f.na.empty())
                f.na = m.newPoint(f.oa);
            if (l.nb.empty())
                l.nb = m.newPoint(l.ob);
        }
        // The curves, held to the originals: parallel (lines) or on the same centre (arcs), at
        // the offset distance; one tangent to the one before it takes its distance from that
        // (a dimension too would be one too many). The chain's first always has one.
        std::set<size_t> fromTangent;
        for (const auto& [i, j] : tangents)
            if (j != chain.front())
                fromTangent.insert(j);
        for (size_t i : chain) {
            Seg& g = segs[i];
            const bool construction = m.curveOrThrow(g.id).value("construction", false);
            if (g.line) {
                g.made = m.line(g.na, g.nb, construction);
                m.con("parallel", {g.id, g.made}, false);   // (between tangent arcs: held already)
            } else {
                g.made = g.ccw ? m.arc(g.pc, g.na, g.nb, construction) : m.arc(g.pc, g.nb, g.na, construction);
            }
            if (!fromTangent.count(i))
                offsetDim({g.id, g.made});
        }
        for (const auto& [i, j] : tangents)
            m.con("tangent", {segs[i].made, segs[j].made}, false);
        for (const Corner& k : rounds) {
            // About the vertex, from one offset's end to the next's: tangent to both.
            const P2 cv = m.pos(k.centre);
            const bool ccw = cross(k.e - cv, k.st - cv) >= 0;
            std::string pe, ps;
            for (size_t i : chain) {
                if (norm(segs[i].ob - k.e) < 1e-9)
                    pe = segs[i].nb;
                if (norm(segs[i].oa - k.st) < 1e-9)
                    ps = segs[i].na;
            }
            const std::string arc = ccw ? m.arc(k.centre, pe, ps) : m.arc(k.centre, ps, pe);
            for (size_t i : chain)
                if (segs[i].nb == pe || segs[i].na == ps)
                    m.con("tangent", {segs[i].made, arc}, false);
        }
    }
    for (const std::string& id : circles) {
        const Json c = m.curveOrThrow(id);
        const double r = c["radius"].get<double>() + s;
        if (r <= 1e-9)
            throw FeatureError("the offset is bigger than circle " + id);
        const std::string nc = m.circle(c["center"], r, c.value("construction", false));
        offsetDim({id, nc});
    }
}

// Break a curve where the curves nearest the click on either side cross it (Fusion's Break):
// the piece clicked becomes a curve of its own, joined to the rest at shared points.
void makeBreak(Maker& m, const Json& t)
{
    const std::string id = required(t, "curve").get<std::string>();
    Json& c = m.curveOrThrow(id);
    const Shape s = shapeOf(m, c);
    const double tc = paramOf(s, m.at(required(t, "at")));
    const std::vector<Cut> inner = innerCuts(m, id, s);
    if (s.type == "circle") {
        if (inner.size() < 2)
            throw FeatureError("break a circle where two curves cross it");
        const Cut* before = &inner.back();
        const Cut* after = &inner.front();
        for (const Cut& k : inner) {
            if (k.t < tc)
                before = &k;
            else if (k.t > tc) {
                after = &k;
                break;
            }
        }
        if (tc < inner.front().t)
            before = &inner.back();
        // The circle becomes the rest (after the clicked piece round to its start); the clicked
        // piece is a new arc on the same centre, sharing both ends.
        const Cut ka = *after, kb = *before;
        const std::string pa = endAt(m, ka, id), pb = endAt(m, kb, id);
        Json& cc = m.curveOrThrow(id);
        const std::string centre = cc["center"].get<std::string>();
        const bool construction = cc.value("construction", false);
        cc["type"] = "arc";
        cc["start"] = pa;
        cc["end"] = pb;
        cc.erase("radius");
        m.arc(centre, pb, pa, construction);
        return;
    }
    const Cut* lo = nullptr;
    const Cut* hi = nullptr;
    for (const Cut& k : inner) {
        if (k.t < tc)
            lo = &k;
        else if (!hi)
            hi = &k;
    }
    if (!lo && !hi)
        throw FeatureError("nothing crosses " + id + " to break it at");
    const char* k0 = s.type == "line" ? "p0" : "start";
    const char* k1 = s.type == "line" ? "p1" : "end";
    // Split the curve at a cut: it ends there, and a new piece runs from there to its old end.
    auto split = [&](const Cut& at) {
        const std::string q = endAt(m, at, id);
        Json& cur = m.curveOrThrow(id);
        Json piece = cur;
        piece.erase("id");
        piece[k0] = q;
        cur[k1] = q;
        const std::string pieceId = m.addCurve(piece);
        // Joined at q: parallel keeps lines in line; arcs on one centre through q are one circle.
        if (s.type == "line")
            m.con("parallel", {id, pieceId});
        return pieceId;
    };
    // Cut from the far end first, so the original keeps the start piece.
    if (hi)
        split(*hi);
    if (lo)
        split(*lo);
    dropLengths(m, id);
}

// Move, copy, rotate or scale curves and points (Fusion's Move/Copy and Sketch Scale). Scaled
// about the centre, then rotated about it, then moved. Moving keeps every constraint (so
// geometry tied to what doesn't move follows its constraints); rotating drops horizontal /
// vertical constraints on what turns (or swaps them, for a quarter turn); scaling scales the
// lengths of the dimensions wholly inside the selection. A copy gets the constraints wholly
// inside the selection (not fixes) and no dimensions.
void makeTransform(Maker& m, const Json& t)
{
    const bool copy = t.value("copy", false);
    P2 move{0, 0};
    if (t.contains("move")) {
        const Json& mv = t["move"];
        if (!mv.is_array() || mv.size() != 2 || !mv[0].is_number() || !mv[1].is_number())
            throw FeatureError("move is [dx, dy] (mm)");
        move = {mv[0].get<double>(), mv[1].get<double>()};
    }
    const double angle = t.contains("rotate") ? t["rotate"].get<double>() : 0.0;
    const double k = t.contains("scale") ? t["scale"].get<double>() : 1.0;
    if (!(k > 0))
        throw FeatureError("scale by a factor above 0");
    const P2 centre = t.contains("center") ? m.at(t["center"]) : P2{0, 0};
    const double ca = std::cos(angle), sa = std::sin(angle);
    auto place = [&](P2 p) {
        const P2 d = (p - centre) * k;
        return centre + P2{d[0] * ca - d[1] * sa, d[0] * sa + d[1] * ca} + move;
    };

    // What is selected: curves (with all their points), points and texts (with their anchors).
    std::set<std::string> curves, points, texts;
    auto textOf = [&](const std::string& id) -> Json* {
        if (m.d.contains("texts"))
            for (Json& tx : m.d["texts"])
                if (tx.value("id", "") == id)
                    return &tx;
        return nullptr;
    };
    for (const Json& v : required(t, "items")) {
        const std::string id = v.get<std::string>();
        if (id == sketch::kOrigin || id == sketch::kAxisX || id == sketch::kAxisY)
            continue;
        if (const Json* tx = textOf(id)) {
            texts.insert(id);
            const std::string at = tx->value("at", "");
            if (at != sketch::kOrigin)
                points.insert(at);
        } else if (const Json* c = m.curve(id)) {
            curves.insert(id);
            for (const std::string& p : m.pointsOf(*c))
                if (p != sketch::kOrigin)
                    points.insert(p);
        } else if (m.d["points"].contains(id)) {
            points.insert(id);
        } else {
            throw FeatureError("no curve or point '" + id + "' to move (projected geometry stays put)");
        }
    }
    if (curves.empty() && points.empty() && texts.empty())
        throw FeatureError("nothing to move");
    // A text turns with what turns: its angle field gains the rotation.
    auto turned = [&](const Json& tx) -> Json {
        std::ostringstream deg;
        deg.precision(12);
        deg << angle * 180 / kPi << " deg";
        if (!tx.contains("angle"))
            return deg.str();
        if (tx["angle"].is_number())
            return Json((tx["angle"].get<double>() + angle * 180 / kPi));
        return "(" + tx["angle"].get<std::string>() + ") + " + deg.str();
    };
    for (const std::string& p : points)
        if (!m.d["points"].contains(p))
            throw FeatureError("point " + p + " can't move (projected geometry stays put)");
    auto inside = [&](const Json& item) {
        for (const Json& r : item.value("refs", Json::array())) {
            const std::string id = r.get<std::string>();
            if (!curves.count(id) && !points.count(id))
                return false;
        }
        return true;
    };
    auto touches = [&](const Json& item) {
        for (const Json& r : item.value("refs", Json::array()))
            if (curves.count(r.get<std::string>()) || points.count(r.get<std::string>()))
                return true;
        return false;
    };
    const double quarter = angle / (kPi / 2);
    const bool turns = std::abs(angle) > 1e-12;
    const bool quarterTurn = turns && std::abs(quarter - std::round(quarter)) < 1e-9;
    const bool swapHV = quarterTurn && (long long)std::llround(quarter) % 2 != 0;

    if (!copy) {
        for (const Json& kk : m.d["constraints"])
            if (kk.value("type", "") == "fix" && touches(kk))
                throw FeatureError("fixed geometry can't move (" + kk.value("id", "") + "): unfix it first");
        for (const std::string& p : points)
            m.d["points"][p] = Json::array({place(m.pos(p))[0], place(m.pos(p))[1]});
        if (turns) {
            Json kept = Json::array();
            for (Json kk : m.d["constraints"]) {
                const std::string type = kk.value("type", "");
                if ((type == "horizontal" || type == "vertical") && touches(kk)) {
                    if (!quarterTurn)
                        continue;
                    if (swapHV)
                        kk["type"] = type == "horizontal" ? "vertical" : "horizontal";
                }
                kept.push_back(kk);
            }
            m.d["constraints"] = kept;
        }
        if (std::abs(k - 1) > 1e-12)
            for (const Json& dm : m.d["dimensions"]) {
                const std::string type = dm.value("type", "");
                if (type != "angle" && type != "rho" && !dm.value("driven", false) && inside(dm))
                    m.out.scaled.push_back({dm["id"].get<std::string>(), k});
            }
        for (const std::string& id : texts) {
            if (turns)
                (*textOf(id))["angle"] = turned(*textOf(id));
            if (std::abs(k - 1) > 1e-12)
                m.out.scaled.push_back({id, k});   // its height
        }
        return;
    }

    // A copy: new points, curves and the constraints among them.
    std::map<std::string, std::string> to;
    for (const std::string& p : points)
        to[p] = m.newPoint(place(m.pos(p)));
    for (const std::string& id : curves) {
        Json c = m.renamed(m.curveOrThrow(id), to);
        if (c.contains("radius") && c["radius"].is_number())
            c["radius"] = c["radius"].get<double>() * k;
        if (c.contains("minor") && c["minor"].is_number())
            c["minor"] = c["minor"].get<double>() * k;
        to[id] = m.addCurve(c);
    }
    const Json constraints = m.d["constraints"];
    for (const Json& kk : constraints) {
        const std::string type = kk.value("type", "");
        if (type == "fix" || !inside(kk))
            continue;
        std::string ctype = type;
        if (turns && (type == "horizontal" || type == "vertical")) {
            if (!quarterTurn)
                continue;
            if (swapHV)
                ctype = type == "horizontal" ? "vertical" : "horizontal";
        }
        std::vector<std::string> refs;
        for (const Json& r : kk["refs"])
            refs.push_back(to.at(r.get<std::string>()));
        const std::string nid = m.con(ctype, refs);
        for (const char* key : {"value", "value2"})
            if (kk.contains(key))
                m.d["constraints"].back()[key] = kk[key];
        (void)nid;
    }
    // Copied texts: their height follows the original's parameter (scaled with the copy).
    for (const std::string& id : texts) {
        Json tx = *textOf(id);
        tx["id"] = m.fresh("t");
        const std::string at = tx.value("at", "");
        if (to.count(at))
            tx["at"] = to[at];
        // Its box: the copy's, if its corners were copied too; else the copy has none (the original's stays its own).
        if (tx.contains("box_points")) {
            bool all = tx["box_points"].is_array();
            for (const Json& c : tx["box_points"])
                all = all && c.is_string() && to.count(c.get<std::string>());
            if (all)
                for (Json& c : tx["box_points"])
                    c = to[c.get<std::string>()];
            else
                tx.erase("box_points");
        }
        if (turns)
            tx["angle"] = turned(tx);
        if (std::abs(k - 1) > 1e-12 && tx.contains("height") && tx["height"].is_string()) {
            std::ostringstream h;
            h.precision(12);
            h << "(" << tx["height"].get<std::string>() << ") * " << k;
            tx["height"] = h.str();
        }
        m.d["texts"].push_back(tx);
        m.made["texts"].push_back(tx["id"]);
    }
}

// The points a tool was given as existing ids sit on the curve it made.
void onCurve(Maker& m, const Json& spec, const std::string& curve)
{
    if (spec.is_string() && spec.get<std::string>() != "")
        m.con("coincident", {m.point(spec), curve});
}

// 3-point rectangle: p0 to p1 is one side, p2 how far the other side is (Fusion's 3-Point
// Rectangle): any angle, held square by a perpendicular and two parallels.
void makeRect3(Maker& m, const Json& t)
{
    const std::string a = m.point(required(t, "p0")), b = m.point(required(t, "p1"));
    const P2 pa = m.pos(a), pb = m.pos(b), pc = m.at(required(t, "p2"));
    const P2 u = unit(pb - pa);
    if (norm(pb - pa) < 1e-9)
        throw FeatureError("a rectangle's first side needs two different points");
    const double w = cross(u, pc - pa);
    if (std::abs(w) < 1e-9)
        throw FeatureError("the third point must be off the first side");
    const P2 n = left(u) * w;
    const std::string c = m.newPoint(pb + n), d = m.newPoint(pa + n);
    const std::string ab = m.line(a, b), bc = m.line(b, c), cd = m.line(c, d), da = m.line(d, a);
    m.con("perpendicular", {ab, bc});
    m.con("parallel", {ab, cd});
    m.con("parallel", {bc, da});
    if (t.contains("width"))
        m.dim("distance", {ab}, t["width"]);
    if (t.contains("height"))
        m.dim("distance", {bc}, t["height"]);
}

// 2-point circle (across a diameter) and 3-point circle (through three points).
void makeCircle2(Maker& m, const Json& t)
{
    const Json& sa = required(t, "p0");
    const Json& sb = required(t, "p1");
    const P2 a = m.at(sa), b = m.at(sb);
    const double r = norm(b - a) / 2;
    if (r < 1e-9)
        throw FeatureError("a 2-point circle needs two different points");
    const std::string c = m.circle(m.newPoint((a + b) * 0.5), r);
    if (t.contains("diameter"))
        m.dim("diameter", {c}, t["diameter"]);
    onCurve(m, sa, c);
    if (sa.is_string() && sb.is_string()) {
        // Across a diameter: the centre between them (then the second is on it too).
        const std::string chord = m.line(m.point(sa), m.point(sb), true);
        m.con("midpoint", {m.curveOrThrow(c)["center"].get<std::string>(), chord});
    } else {
        onCurve(m, sb, c);
    }
}

void makeCircle3(Maker& m, const Json& t)
{
    const Json& sa = required(t, "p0");
    const Json& sb = required(t, "p1");
    const Json& sc = required(t, "p2");
    const P2 a = m.at(sa), b = m.at(sb), c = m.at(sc);
    const double dd = 2 * (a[0] * (b[1] - c[1]) + b[0] * (c[1] - a[1]) + c[0] * (a[1] - b[1]));
    // In a line (to a part in a million of their spacing: clicks are never exactly in line).
    if (std::abs(cross(b - a, c - a)) <= 1e-6 * norm(b - a) * norm(c - a) + 1e-300)
        throw FeatureError("three points in a line make no circle");
    const double a2 = dot(a, a), b2 = dot(b, b), c2 = dot(c, c);
    const P2 o{(a2 * (b[1] - c[1]) + b2 * (c[1] - a[1]) + c2 * (a[1] - b[1])) / dd,
               (a2 * (c[0] - b[0]) + b2 * (a[0] - c[0]) + c2 * (b[0] - a[0])) / dd};
    const std::string circ = m.circle(m.newPoint(o), norm(a - o));
    onCurve(m, sa, circ);
    onCurve(m, sb, circ);
    onCurve(m, sc, circ);
}

// A circle tangent to two or three lines (Fusion's 2- and 3-Tangent Circle). Three lines: the
// circle in the triangle they make (or nearest `at`); two: of the given radius, nearest `at`.
void makeTangentCircle(Maker& m, const Json& t)
{
    std::vector<std::string> ids;
    for (const Json& v : required(t, "curves"))
        ids.push_back(v.get<std::string>());
    if (ids.size() != 2 && ids.size() != 3)
        throw FeatureError("a tangent circle touches two or three curves");
    std::vector<Shape> ls;
    bool allLines = true;
    for (const std::string& id : ids) {
        const Shape s = shapeOf(m, m.curveOrThrow(id));
        allLines = allLines && s.type == "line";
        ls.push_back(s);
    }
    if (!allLines) {
        // With circles / arcs (three curves): from "at" (near where it goes), the circle touching
        // each on the side "at" is (outside or inside a circle; a line's side), by Newton's
        // method; the tangent constraints then hold it.
        if (ids.size() != 3 || !t.contains("at"))
            throw FeatureError("a tangent circle to circles or arcs takes three curves and 'at'");
        P2 c = m.at(t["at"]);
        auto signedDist = [](const Shape& l, P2 p) { return cross(unit(l.b - l.a), p - l.a); };
        std::vector<double> side(3);
        double r = 0;
        for (size_t i = 0; i < 3; ++i) {
            if (ls[i].type == "line") {
                side[i] = signedDist(ls[i], c) >= 0 ? 1 : -1;
                r += std::abs(signedDist(ls[i], c)) / 3;
            } else {
                const double d = norm(c - ls[i].c);
                side[i] = d >= ls[i].r ? 1 : -1;   // outside it (or inside)
                r += std::abs(d - ls[i].r) / 3;
            }
        }
        auto f = [&](P2 cc, double rr, size_t i) {
            if (ls[i].type == "line")
                return side[i] * signedDist(ls[i], cc) - rr;
            return norm(cc - ls[i].c) - ls[i].r - side[i] * rr;
        };
        bool ok = false;
        for (int it = 0; it < 60; ++it) {
            double F[3], Jm[3][3];
            const double h = 1e-7 * std::max(1.0, r);
            for (size_t i = 0; i < 3; ++i) {
                F[i] = f(c, r, i);
                Jm[i][0] = (f(c + P2{h, 0}, r, i) - F[i]) / h;
                Jm[i][1] = (f(c + P2{0, h}, r, i) - F[i]) / h;
                Jm[i][2] = (f(c, r + h, i) - F[i]) / h;
            }
            const double det = Jm[0][0] * (Jm[1][1] * Jm[2][2] - Jm[1][2] * Jm[2][1]) -
                               Jm[0][1] * (Jm[1][0] * Jm[2][2] - Jm[1][2] * Jm[2][0]) +
                               Jm[0][2] * (Jm[1][0] * Jm[2][1] - Jm[1][1] * Jm[2][0]);
            if (std::abs(det) < 1e-14)
                break;
            double dx[3];
            for (int k = 0; k < 3; ++k) {   // Cramer's rule
                double M[3][3];
                for (int a = 0; a < 3; ++a)
                    for (int b = 0; b < 3; ++b)
                        M[a][b] = b == k ? -F[a] : Jm[a][b];
                dx[k] = (M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                         M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0])) /
                        det;
            }
            c = c + P2{dx[0], dx[1]};
            r += dx[2];
            if (std::abs(dx[0]) + std::abs(dx[1]) + std::abs(dx[2]) < 1e-10) {
                ok = true;
                break;
            }
        }
        if (!ok || !(r > 1e-9))
            throw FeatureError("no circle touches those three there");
        const std::string circ = m.circle(m.newPoint(c), r);
        for (const std::string& id : ids)
            m.con("tangent", {id, circ});
        return;
    }
    auto meet = [](const Shape& x, const Shape& y, P2& out) {
        const P2 d1 = x.b - x.a, d2 = y.b - y.a;
        const double den = cross(d1, d2);
        if (std::abs(den) < 1e-12)
            return false;
        out = x.a + d1 * (cross(y.a - x.a, d2) / den);
        return true;
    };
    auto distTo = [](const Shape& l, P2 p) { return std::abs(cross(unit(l.b - l.a), p - l.a)); };
    P2 centre{0, 0};
    double r = 1;
    const bool haveAt = t.contains("at");
    if (ids.size() == 3) {
        P2 A, B, C;
        if (!haveAt && meet(ls[1], ls[2], A) && meet(ls[2], ls[0], B) && meet(ls[0], ls[1], C)) {
            const double la = norm(B - C), lb = norm(C - A), lc = norm(A - B), sum = la + lb + lc;
            if (sum < 1e-9)
                throw FeatureError("those lines meet in one point");
            centre = (A * la + B * lb + C * lc) * (1 / sum);   // the incentre
        } else if (haveAt) {
            centre = m.at(t["at"]);
        } else {
            throw FeatureError("give 'at' (near the circle wanted) for lines that make no triangle");
        }
        r = (distTo(ls[0], centre) + distTo(ls[1], centre) + distTo(ls[2], centre)) / 3;
    } else {
        if (!haveAt)
            throw FeatureError("a 2-tangent circle needs 'at' (near where it goes) and a radius");
        r = t.contains("radius") && t["radius"].is_number() ? t["radius"].get<double>() : t.value("radius_guess", 5.0);
        // The centre a radius from both lines, on the side of each where `at` is.
        const P2 at = m.at(t["at"]);
        Shape off[2];
        for (int i = 0; i < 2; ++i) {
            const P2 n = left(unit(ls[size_t(i)].b - ls[size_t(i)].a));
            const double side = cross(unit(ls[size_t(i)].b - ls[size_t(i)].a), at - ls[size_t(i)].a) >= 0 ? 1 : -1;
            off[i] = ls[size_t(i)];
            off[i].a = off[i].a + n * (r * side);
            off[i].b = off[i].b + n * (r * side);
        }
        if (!meet(off[0], off[1], centre))
            throw FeatureError("parallel lines: no circle of that radius touches both");
    }
    const std::string circ = m.circle(m.newPoint(centre), r);
    for (const std::string& id : ids)
        m.con("tangent", {id, circ});
    if (t.contains("radius"))
        m.dim("radius", {circ}, t["radius"]);
}

// Chamfer where two lines meet: both cut back by a distance (equal, or a second one) and joined
// by a line. The corner stays as a point on both lines (the virtual sharp) that the distances
// and the lines' lengths measure to.
void makeChamfer(Maker& m, const Json& t)
{
    const std::string p = required(t, "point").get<std::string>();
    const auto at = m.cornerCurves(p);
    if (at.size() != 2)
        throw FeatureError("a chamfer goes where exactly two lines meet");
    auto num = [&](const char* key, const char* guess, double dflt) {
        if (t.contains(key) && t[key].is_number())
            return t[key].get<double>();
        return t.contains(guess) ? t[guess].get<double>() : dflt;
    };
    const double d1 = num("distance", "distance_guess", 1.0);
    double d2 = t.contains("distance2") ? num("distance2", "distance2_guess", d1) : d1;
    // Distance and angle (from the first line): the second distance follows (the sine rule in
    // the corner's triangle).
    const bool byAngle = t.contains("angle");
    double theta = 0;
    if (byAngle) {
        theta = t["angle"].is_number() ? t["angle"].get<double>() : t.value("angle_guess", kPi / 4);
        P2 u[2];
        for (int i = 0; i < 2; ++i) {
            const Json& c = m.curveOrThrow(at[size_t(i)]);
            const std::string f = c["p0"] == p ? c["p1"].get<std::string>() : c["p0"].get<std::string>();
            u[i] = unit(m.pos(f) - m.pos(p));
        }
        const double alpha = std::acos(std::clamp(dot(u[0], u[1]), -1.0, 1.0));
        if (!(theta > 0) || alpha + theta >= kPi)
            throw FeatureError("that chamfer angle doesn't fit the corner");
        d2 = d1 * std::sin(theta) / std::sin(alpha + theta);
    }
    if (d1 <= 0 || d2 <= 0)
        throw FeatureError("a chamfer needs positive distances");
    const P2 corner = m.pos(p);
    std::string far[2];
    P2 q[2];
    for (int i = 0; i < 2; ++i) {
        const Json& c = m.curveOrThrow(at[size_t(i)]);
        if (c["type"] != "line")
            throw FeatureError("chamfers are between lines");
        far[i] = c["p0"] == p ? c["p1"].get<std::string>() : c["p0"].get<std::string>();
        const P2 a = m.pos(far[i]);
        const double len = norm(a - corner), d = i == 0 ? d1 : d2;
        if (d >= len - 1e-9)
            throw FeatureError("the chamfer is longer than line " + at[size_t(i)]);
        q[i] = corner + unit(a - corner) * d;
    }
    const std::string q1 = m.newPoint(q[0]), q2 = m.newPoint(q[1]);
    for (int i = 0; i < 2; ++i) {
        Json& c = m.curveOrThrow(at[size_t(i)]);
        for (const char* k : {"p0", "p1"})
            if (c[k] == p)
                c[k] = i == 0 ? q1 : q2;
    }
    const std::string cut = m.line(q1, q2);
    // Lengths of the chamfered lines keep measuring to the corner.
    for (Json& dm : m.d["dimensions"]) {
        if (dm.value("type", "") != "distance" || dm["refs"].size() != 1)
            continue;
        for (int i = 0; i < 2; ++i)
            if (dm["refs"][0] == at[size_t(i)]) {
                dm["refs"] = Json::array({far[i], p});
                dm.erase("flip");
            }
    }
    m.con("coincident", {p, at[0]});
    m.con("coincident", {p, at[1]});
    const Json v1 = t.contains("distance") ? t["distance"] : Json(d1);
    const std::string k1 = m.dim("distance", {p, q1}, v1);
    if (byAngle) {
        m.dim("angle", {at[0], cut}, t["angle"]);
        return;
    }
    const std::string k2 = m.dim("distance", {p, q2}, t.contains("distance2") ? t["distance2"] : v1);
    if (!t.contains("distance2"))
        m.out.linked.push_back({k2, k1});   // equal: one parameter
}

} // namespace

} // namespace cc::doc::features

namespace cc::doc {
Json trimPiece(const Json& data, const std::string& curve, double u, double v, const Json& context)
{
    Json d = data;
    for (const char* k : {"constraints", "dimensions", "curves"})
        if (!d.contains(k))
            d[k] = Json::array();
    if (!d.contains("points"))
        d["points"] = Json::object();
    features::addContext(d, context);
    features::SketchEdit out;
    features::Maker m(d, [](const char*) { return std::string("~"); }, out);
    try {
        return features::trimPieceOf(m, curve, {u, v});
    } catch (const std::exception&) {
        return nullptr;
    }
}

Json projectedContext(const cc::sketch::Sketch& solved) { return features::projectedContext(solved); }

Json previewSketchMake(const Json& data, const Json& make, const Json& context)
{
    Json d = data;
    for (const char* k : {"constraints", "dimensions", "curves"})
        if (!d.contains(k))
            d[k] = Json::array();
    if (!d.contains("points"))
        d["points"] = Json::object();
    features::addContext(d, context);
    int n = 0;
    features::SketchEdit out;
    features::applySketchMakes(d, Json::array({make}), [&n](const char* kind) {
        return std::string("~") + kind + std::to_string(++n);
    }, out);
    return {{"data", d}, {"made", out.made.empty() ? Json::object() : out.made[0]}};
}
} // namespace cc::doc

namespace cc::doc::features {

void addContext(Json& d, const Json& context)
{
    if (!context.is_object())
        return;
    const Json points = context.value("points", Json::object());
    for (auto it = points.begin(); it != points.end(); ++it)
        if (!d["points"].contains(it.key()))
            d["points"][it.key()] = it.value();
    for (const Json& c : context.value("curves", Json::array())) {
        Json cc = c;
        cc["_context"] = true;
        d["curves"].push_back(cc);
    }
}

void dropContext(Json& d, const Json& context)
{
    if (!context.is_object())
        return;
    Json curves = Json::array();
    for (const Json& c : d["curves"])
        if (!c.value("_context", false))
            curves.push_back(c);
    d["curves"] = curves;
    const Json points = context.value("points", Json::object());
    for (auto it = points.begin(); it != points.end(); ++it)
        d["points"].erase(it.key());
}

Json projectedContext(const cc::sketch::Sketch& s)
{
    Json points = Json::object(), curves = Json::array();
    auto pt = [&](const std::string& id) {
        if (const auto* p = s.point(id))
            points[id] = Json::array({p->x, p->y});
        return id;
    };
    for (const auto& c : s.curves) {
        if (!c.projected)
            continue;
        if (c.type == cc::sketch::CurveType::Line)
            curves.push_back({{"id", c.id}, {"type", "line"}, {"p0", pt(c.a)}, {"p1", pt(c.b)}});
        else if (c.type == cc::sketch::CurveType::Circle)
            curves.push_back({{"id", c.id}, {"type", "circle"}, {"center", pt(c.center)}, {"radius", c.radius}});
        else if (c.type == cc::sketch::CurveType::Arc)
            curves.push_back({{"id", c.id}, {"type", "arc"}, {"center", pt(c.center)}, {"start", pt(c.a)}, {"end", pt(c.b)}});
    }
    return {{"points", points}, {"curves", curves}};
}

void applySketchMakes(Json& d, const Json& makes, const std::function<std::string(const char*)>& fresh, SketchEdit& out)
{
    if (!makes.is_array())
        throw FeatureError("'make' takes a list of tools");
    for (const Json& t : makes) {
        Maker m(d, fresh, out);
        const std::string type = stringOr(t, "type", "");
        if (type == "slot")
            makeSlot(m, t);
        else if (type == "polygon")
            makePolygon(m, t);
        else if (type == "arc_slot")
            makeArcSlot(m, t);
        else if (type == "tangent_arc")
            makeTangentArc(m, t);
        else if (type == "fillet")
            makeFillet(m, t);
        else if (type == "trim")
            makeTrim(m, t);
        else if (type == "mirror")
            makeMirror(m, t);
        else if (type == "offset")
            makeOffset(m, t);
        else if (type == "extend")
            makeExtend(m, t);
        else if (type == "circular_pattern")
            makeCircularPattern(m, t);
        else if (type == "rectangular_pattern")
            makeRectangularPattern(m, t);
        else if (type == "break")
            makeBreak(m, t);
        else if (type == "rect3")
            makeRect3(m, t);
        else if (type == "circle_2pt")
            makeCircle2(m, t);
        else if (type == "circle_3pt")
            makeCircle3(m, t);
        else if (type == "tangent_circle")
            makeTangentCircle(m, t);
        else if (type == "chamfer")
            makeChamfer(m, t);
        else if (type == "transform")
            makeTransform(m, t);
        else
            throw FeatureError("unknown sketch tool '" + type + "'");
        out.made.push_back(m.made);
    }
}

} // namespace cc::doc::features
