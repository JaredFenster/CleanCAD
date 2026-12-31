#include "SketchData.h"
#include "cc/doc/SketchFragment.h"

#include "Common.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace cc::doc::features {

namespace sk = cc::sketch;

namespace {

bool isInline(const Json& v) { return v.is_array(); }

sk::Orientation orientFrom(const std::string& s)
{
    if (s == "horizontal")
        return sk::Orientation::Horizontal;
    if (s == "vertical")
        return sk::Orientation::Vertical;
    if (s.empty() || s == "aligned")
        return sk::Orientation::Aligned;
    throw FeatureError("unknown dimension orientation '" + s + "'");
}

std::vector<std::string> refsOf(const Json& item, const std::string& id)
{
    const Json& r = required(item, "refs");
    if (!r.is_array())
        throw FeatureError(id + ": 'refs' must be a list of ids");
    std::vector<std::string> out;
    for (const Json& v : r) {
        if (!v.is_string())
            throw FeatureError(id + ": 'refs' must be a list of ids");
        out.push_back(v.get<std::string>());
    }
    return out;
}

} // namespace

UnitKind dimensionUnit(const Json& dim)
{
    const std::string t = dim.value("type", "");
    return t == "angle" ? UnitKind::Angle : t == "rho" ? UnitKind::Unitless : UnitKind::Length;
}

sk::Sketch parseSketch(const Json& data, const FieldEval& eval, bool structureOnly, const Projector* project,
                       std::vector<std::string>* skipped)
{
    sk::Sketch s;
    if (data.contains("points")) {
        const Json& pts = data["points"];
        if (!pts.is_object())
            throw FeatureError("'points' must map ids to [x, y]");
        for (auto it = pts.begin(); it != pts.end(); ++it) {
            const Json& v = it.value();
            if (!v.is_array() || v.size() != 2 || !v[0].is_number() || !v[1].is_number())
                throw FeatureError("point " + it.key() + " must be [x, y] (numbers, mm)");
            if (s.isBuiltin(it.key()))
                throw FeatureError("'" + it.key() + "' is reserved");
            s.points.push_back({it.key(), v[0].get<double>(), v[1].get<double>(), false});
        }
    }
    s.reindex();

    // Inline (legacy) coordinates: a fixed point per coordinate pair.
    auto inlinePoint = [&](const std::string& curveId, const char* key, const Json& v) {
        if (v.size() != 2)
            throw FeatureError(curveId + "." + key + " must be [x, y]");
        sk::Point p{curveId + "." + key, eval(v[0], UnitKind::Length), eval(v[1], UnitKind::Length), true};
        s.points.push_back(p);
        return p.id;
    };
    auto pointRef = [&](const Json& c, const std::string& id, const char* key) -> std::string {
        const Json& v = required(c, key);
        if (isInline(v))
            return inlinePoint(id, key, v);
        if (!v.is_string())
            throw FeatureError(id + "." + key + " must be a point id");
        return v.get<std::string>();
    };

    for (const Json& c : data.value("curves", Json::array())) {
        const std::string type = stringOr(c, "type", "");
        const std::string id = stringOr(c, "id", "");
        if (id.empty())
            throw FeatureError("every curve needs an 'id'");
        sk::Curve cv;
        cv.id = id;
        cv.centerline = c.value("centerline", false);
        cv.infinite = c.value("infinite", false) && cv.type == sk::CurveType::Line;
        cv.construction = c.value("construction", false) || cv.centerline || cv.infinite;
        if (type == "line") {
            cv.type = sk::CurveType::Line;
            cv.a = pointRef(c, id, "p0");
            cv.b = pointRef(c, id, "p1");
        } else if (type == "circle") {
            cv.type = sk::CurveType::Circle;
            const bool legacy = isInline(required(c, "center"));
            cv.center = pointRef(c, id, "center");
            const Json& r = required(c, "radius");
            if (r.is_number() && !legacy) {
                cv.radius = r.get<double>();
            } else {
                cv.radius = eval(r, UnitKind::Length);
                cv.fixedRadius = true;   // an expression radius (legacy form) is held
            }
        } else if (type == "arc") {
            cv.type = sk::CurveType::Arc;
            cv.center = pointRef(c, id, "center");
            cv.a = pointRef(c, id, "start");
            cv.b = pointRef(c, id, "end");
            if (isInline(required(c, "end")) && !structureOnly) {
                // Legacy: the end point only gave the end angle. Put it on the circle.
                s.reindex();
                sk::Point* ctr = s.point(cv.center);
                sk::Point* st = s.point(cv.a);
                sk::Point* en = s.point(cv.b);
                const double r = std::hypot(st->x - ctr->x, st->y - ctr->y);
                const double l = std::hypot(en->x - ctr->x, en->y - ctr->y);
                if (r <= 0 || l <= 0)
                    throw FeatureError("arc " + id + " has zero radius");
                en->x = ctr->x + (en->x - ctr->x) * r / l;
                en->y = ctr->y + (en->y - ctr->y) * r / l;
            }
        } else if (type == "arc3") {
            // Legacy three-point arc: the arc through them, as centre, start and end.
            const auto P = [&](const char* key) {
                const Json& v = required(c, key);
                if (!isInline(v) || v.size() != 2)
                    throw FeatureError(id + "." + key + " must be [x, y]");
                return std::pair<double, double>{eval(v[0], UnitKind::Length), eval(v[1], UnitKind::Length)};
            };
            const auto [ax, ay] = P("p0");
            const auto [mx, my] = P("mid");
            const auto [bx, by] = P("p1");
            const double d = structureOnly ? 1.0 : 2 * (ax * (my - by) + mx * (by - ay) + bx * (ay - my));
            if (std::abs(d) < 1e-12)
                throw FeatureError("arc " + id + ": the three points are collinear or coincident");
            const double a2 = ax * ax + ay * ay, m2 = mx * mx + my * my, b2 = bx * bx + by * by;
            const double cx = (a2 * (my - by) + m2 * (by - ay) + b2 * (ay - my)) / d;
            const double cy = (a2 * (bx - mx) + m2 * (ax - bx) + b2 * (mx - ax)) / d;
            // Counter-clockwise from a to b through m, or the other way round.
            // cross(m - a, b - a) > 0: m is left of a -> b, so a -> m -> b turns counter-clockwise.
            const double cr = (mx - ax) * (by - ay) - (my - ay) * (bx - ax);
            const bool ccw = cr > 0;
            cv.type = sk::CurveType::Arc;
            s.points.push_back({id + ".center", cx, cy, true});
            s.points.push_back({id + ".p0", ax, ay, true});
            s.points.push_back({id + ".p1", bx, by, true});
            cv.center = id + ".center";
            cv.a = ccw ? id + ".p0" : id + ".p1";
            cv.b = ccw ? id + ".p1" : id + ".p0";
        } else if (type == "ellipse") {
            cv.type = sk::CurveType::Ellipse;
            cv.center = pointRef(c, id, "center");
            cv.a = pointRef(c, id, "major");
            const Json& r = required(c, "minor");
            if (r.is_number()) {
                cv.radius = r.get<double>();
            } else {
                cv.radius = eval(r, UnitKind::Length);
                cv.fixedRadius = true;
            }
        } else if (type == "spline" || type == "fit_spline") {
            cv.type = type == "spline" ? sk::CurveType::Spline : sk::CurveType::FitSpline;
            const Json& pts = required(c, "points");
            if (!pts.is_array() || pts.size() < 2)
                throw FeatureError(id + ": a spline needs at least two points");
            for (const Json& v : pts) {
                if (!v.is_string())
                    throw FeatureError(id + ": spline points are point ids");
                cv.poles.push_back(v.get<std::string>());
            }
            cv.a = cv.poles.front();
            cv.b = cv.poles.back();
            // A copied projected B-spline keeps its exact parameterization
            // while its poles become ordinary editable sketch points.
            if (cv.type == sk::CurveType::Spline && c.contains("knots")) {
                cv.degree = c.at("degree").get<int>();
                cv.knots = c.at("knots").get<std::vector<double>>();
                cv.weights = c.value("weights", std::vector<double>{});
                if (cv.degree < 1 || cv.degree > 25 || size_t(cv.degree) >= cv.poles.size() ||
                    cv.knots.size() != cv.poles.size() + size_t(cv.degree) + 1 ||
                    !std::is_sorted(cv.knots.begin(), cv.knots.end()) ||
                    cv.knots[size_t(cv.degree)] >= cv.knots[cv.poles.size()] ||
                    (!cv.weights.empty() && cv.weights.size() != cv.poles.size()) ||
                    std::any_of(cv.weights.begin(), cv.weights.end(), [](double w) { return !(w > 0); }))
                    throw FeatureError(id + ": invalid spline degree, knots or weights");
            }
            if (cv.type == sk::CurveType::FitSpline) {
                cv.handle0 = c.value("handle0", std::string());
                cv.handle1 = c.value("handle1", std::string());
            }
        } else if (type == "conic") {
            cv.type = sk::CurveType::Conic;
            cv.a = pointRef(c, id, "start");
            cv.b = pointRef(c, id, "end");
            cv.apex = pointRef(c, id, "apex");
            cv.rho = c.contains("rho") ? (structureOnly ? 0.5 : eval(c["rho"], UnitKind::Unitless)) : 0.5;
            if (!structureOnly && (cv.rho <= 0 || cv.rho >= 1))
                throw FeatureError(id + ": a conic's rho is between 0 and 1");
        } else if (type == "point") {
            continue;   // legacy standalone point: no part in profiles
        } else {
            throw FeatureError("curve " + id + ": unknown type '" + type + "'");
        }
        s.curves.push_back(cv);
    }
    // Projected geometry: fixed points and curves, ids "<projection>.<k>" and "<projection>.<k>.<i>".
    for (const Json& pj : data.value("projections", Json::array())) {
        const std::string jid = stringOr(pj, "id", "");
        if (jid.empty())
            throw FeatureError("every projection needs an 'id'");
        if (!project || structureOnly)
            continue;
        const std::vector<ProjectedCurve> curves = (*project)(pj);
        // Where curves of this projection meet, one point: the first curve's (by id) owns it, the others' names for it
        // are aliases of it.
        std::map<std::pair<long long, long long>, std::string> at;
        auto fixedPoint = [&](const std::string& pid, std::array<double, 2> p) {
            const std::pair<long long, long long> key{std::llround(p[0] * 1e9), std::llround(p[1] * 1e9)};
            if (auto it = at.find(key); it != at.end()) {
                if (it->second != pid)
                    s.aliases[pid] = it->second;
                return it->second;
            }
            s.points.push_back({pid, p[0], p[1], true});
            at[key] = pid;
            return pid;
        };
        for (size_t k = 0; k < curves.size(); ++k) {
            const ProjectedCurve& pc = curves[k];
            const std::string cid = jid + "." + std::to_string(pc.k >= 0 ? size_t(pc.k) : k);
            for (const auto& [from, to] : pc.aliases)
                s.aliases[cid + "." + from] = cid + "." + to;
            if (pc.kind == "point") {
                fixedPoint(cid, pc.points[0]);   // (a point alone: no curve)
                continue;
            }
            sk::Curve cv;
            cv.id = cid;
            cv.projected = true;
            cv.construction = pc.construction || pj.value("construction", false);   // (Project's / Intersect's Construction)
            // One curve's own line type (X / M on it, as any curve's): "styles": {"<k>": {"construction": bool} |
            // {"centerline": true}} (a midline: a line, construction, drawn dash-dot in the projection's purple).
            if (const Json st = pj.contains("styles") && pj["styles"].is_object()
                                    ? pj["styles"].value(cid.substr(jid.size() + 1), Json::object())
                                    : Json::object();
                st.is_object() && !st.empty()) {
                if (st.contains("construction") && st["construction"].is_boolean())
                    cv.construction = st["construction"].get<bool>();
                if (pc.kind == "line" && st.value("centerline", false)) {
                    cv.centerline = true;
                    cv.construction = true;
                }
            }
            if (pc.kind == "line") {
                cv.type = sk::CurveType::Line;
                cv.a = fixedPoint(cid + ".0", pc.points[0]);
                cv.b = fixedPoint(cid + ".1", pc.points[1]);
            } else if (pc.kind == "circle" || pc.kind == "arc") {
                cv.type = pc.kind == "circle" ? sk::CurveType::Circle : sk::CurveType::Arc;
                cv.center = fixedPoint(cid + ".c", pc.center);
                cv.radius = pc.radius;
                cv.fixedRadius = true;
                if (pc.kind == "arc") {
                    cv.a = fixedPoint(cid + ".0", pc.points[0]);
                    cv.b = fixedPoint(cid + ".1", pc.points[1]);
                }
            } else if (pc.kind == "ellipse") {
                cv.type = sk::CurveType::Ellipse;
                cv.center = fixedPoint(cid + ".c", pc.center);
                cv.a = fixedPoint(cid + ".m", pc.major);
                cv.radius = pc.radius;
                cv.fixedRadius = true;
            } else if (pc.kind == "conic") {
                cv.type = sk::CurveType::Conic;
                cv.a = fixedPoint(cid + ".0", pc.points[0]);
                cv.b = fixedPoint(cid + ".1", pc.points[1]);
                cv.apex = fixedPoint(cid + ".x", pc.apex);
                cv.rho = pc.rho;
            } else if (pc.kind == "bspline") {
                // Its own B-spline, exactly: poles ".0", ".p1", ..., ".1" (the ends are on it; the others aren't).
                cv.type = sk::CurveType::Spline;
                for (size_t i = 0; i < pc.points.size(); ++i) {
                    const std::string name = i == 0 ? ".0" : i + 1 == pc.points.size() ? ".1" : ".p" + std::to_string(i);
                    cv.poles.push_back(fixedPoint(cid + name, pc.points[i]));
                }
                cv.degree = pc.degree;
                cv.knots = pc.knots;
                cv.weights = pc.weights;
                cv.a = cv.poles.front();
                cv.b = cv.poles.back();
            } else {
                cv.type = sk::CurveType::FitSpline;
                for (size_t i = 0; i < pc.points.size(); ++i) {
                    // A closed curve ends where it starts: the same point.
                    if (i + 1 == pc.points.size() && i > 0 && pc.points[i] == pc.points[0]) {
                        cv.poles.push_back(cv.poles.front());
                        break;
                    }
                    cv.poles.push_back(fixedPoint(cid + "." + std::to_string(i), pc.points[i]));
                }
                cv.a = cv.poles.front();
                cv.b = cv.poles.back();
            }
            s.curves.push_back(cv);
        }
    }
    s.reindex();
    // Without the bodies (validation), projected points aren't there yet: their ids pass.
    std::vector<std::string> projected;
    if (!project || structureOnly)
        for (const Json& pj : data.value("projections", Json::array()))
            projected.push_back(pj.value("id", std::string()) + ".");
    auto known = [&](const std::string& id) {
        if (s.point(id))
            return true;
        for (const auto& prefix : projected)
            if (id.rfind(prefix, 0) == 0)
                return true;
        return false;
    };
    for (const sk::Curve& c : s.curves) {
        for (const std::string* p : {&c.a, &c.b, &c.center, &c.handle0, &c.handle1, &c.apex})
            if (!p->empty() && !known(*p))
                throw FeatureError("curve " + c.id + " uses '" + *p + "', which isn't a point of this sketch");
        for (const std::string& p : c.poles)
            if (!known(p))
                throw FeatureError("curve " + c.id + " uses '" + p + "', which isn't a point of this sketch");
    }

    // On projected geometry that isn't there now (the model before the sketch changed): left out, said, kept in the data.
    std::vector<std::string> projectedPrefixes;
    if (project && !structureOnly)
        for (const Json& pj : data.value("projections", Json::array()))
            projectedPrefixes.push_back(pj.value("id", std::string()) + ".");
    auto vanished = [&](const std::vector<std::string>& refs) {
        for (const std::string& r : refs) {
            if (s.point(r) || s.curve(r))
                continue;
            for (const auto& prefix : projectedPrefixes)
                if (r.rfind(prefix, 0) == 0)
                    return true;
        }
        return false;
    };

    for (const Json& k : data.value("constraints", Json::array())) {
        const std::string id = stringOr(k, "id", "");
        if (id.empty())
            throw FeatureError("every constraint needs an 'id'");
        const auto t = sk::constraintTypeFromName(stringOr(k, "type", ""));
        if (!t)
            throw FeatureError(id + ": unknown constraint '" + stringOr(k, "type", "") + "'");
        sk::Constraint con{id, *t, refsOf(k, id), k.value("flip", 0)};
        if (*t == sk::ConstraintType::Pierce) {
            if (con.refs.size() != 1 || !known(con.refs[0]))
                throw FeatureError(id + ": Pierce needs one point in this sketch");
            if (!k.contains("source") || !k["source"].is_object() || !k["source"].value("pierce", false))
                throw FeatureError(id + ": Pierce needs an external curve or axis source");
            if (!structureOnly && project) {
                try {
                    const auto hit = (*project)(k["source"]);
                    if (hit.size() != 1 || hit[0].points.size() != 1)
                        throw FeatureError("the curve has no isolated crossing of the sketch plane");
                    con.value = hit[0].points[0][0];
                    con.value2 = hit[0].points[0][1];
                } catch (const std::exception& e) {
                    throw FeatureError(id + ": Pierce: " + e.what());
                }
                s.constraints.push_back(con);
            }
            continue;
        }
        if (vanished(con.refs)) {
            if (skipped)
                skipped->push_back(id);
            continue;
        }
        if (con.type == sk::ConstraintType::Symmetric && k.contains("half"))
            con.half = k["half"] == "middle" ? 2 : 1;   // "across" (or true): square across the line
        const UnitKind vu = *t == sk::ConstraintType::Rotated ? UnitKind::Angle : UnitKind::Length;
        if (k.contains("value"))
            con.value = structureOnly ? 0.0 : eval(k["value"], vu);
        if (k.contains("value2"))
            con.value2 = structureOnly ? 0.0 : eval(k["value2"], vu);
        s.constraints.push_back(con);
    }
    // Patterns: each copy of each point held by a rotation / translation of the original.
    for (const Json& pat : data.value("patterns", Json::array())) {
        const std::string id = stringOr(pat, "id", "");
        const std::string kind = stringOr(pat, "type", "");
        const int count = pat.contains("count") && pat["count"].is_number() ? pat["count"].get<int>() : 2;
        if (id.empty() || (kind != "circular" && kind != "rectangular"))
            throw FeatureError("a pattern needs an id and a type (circular, rectangular)");
        for (const Json& copy : pat.value("copies", Json::array())) {
            const Json& map = required(copy, "points");
            if (kind == "circular") {
                // Copies spread over the angle: a full turn has count equal steps; less, count - 1.
                const double total = structureOnly ? 2 * 3.14159265358979323846 : eval(required(pat, "angle"), UnitKind::Angle);
                const bool full = std::abs(std::abs(total) - 2 * 3.14159265358979323846) < 1e-9;
                const int k = copy.value("k", 1);
                const double step = total / (full ? count : std::max(1, count - 1));
                for (auto it = map.begin(); it != map.end(); ++it) {
                    sk::Constraint con{id, sk::ConstraintType::Rotated,
                                       {required(pat, "center").get<std::string>(), it.key(), it.value().get<std::string>()}, 0};
                    con.value = step * k;
                    s.constraints.push_back(con);
                }
            } else {
                const int i = copy.value("i", 0), j = copy.value("j", 0);
                const Json& sp = required(pat, "spacing");
                const double dx = structureOnly ? 1.0 : eval(sp.at(0), UnitKind::Length);
                const double dy = structureOnly ? 1.0 : eval(sp.at(1), UnitKind::Length);
                for (auto it = map.begin(); it != map.end(); ++it) {
                    sk::Constraint con{id, sk::ConstraintType::Translated, {it.key(), it.value().get<std::string>()}, 0};
                    if (pat.contains("direction") && pat["direction"].is_string() && pat["direction"] != "X")
                        con.refs.push_back(pat["direction"].get<std::string>());
                    con.value = dx * i;
                    con.value2 = dy * j;
                    s.constraints.push_back(con);
                }
            }
        }
    }

    // A text's construction box: each corner held where the letters' extent puts it from the anchor, turned with it.
    if (!structureOnly)
        for (const Json& tx : data.value("texts", Json::array())) {
            if (!tx.contains("box_points") || !tx["box_points"].is_array() || tx["box_points"].size() != 4 || tx.contains("path"))
                continue;
            const std::string at = stringOr(tx, "at", "");
            const std::string str = stringOr(tx, "text", "");
            if (at.empty() || str.empty() || !tx.contains("height"))
                continue;
            const double h = eval(tx["height"], UnitKind::Length);
            const double ang = tx.contains("angle") ? eval(tx["angle"], UnitKind::Angle) : 0.0;
            if (!(h > 0))
                continue;
            std::array<double, 4> e;
            try {
                e = textExtent(str, stringOr(tx, "font", "Arial"), tx.value("bold", false), tx.value("italic", false), h);
            } catch (const std::exception&) {
                continue;
            }
            const double local[4][2] = {{e[0], e[1]}, {e[2], e[1]}, {e[2], e[3]}, {e[0], e[3]}};
            const double ca = std::cos(ang), sa = std::sin(ang);
            for (int k = 0; k < 4; ++k) {
                const std::string corner = tx["box_points"][size_t(k)].is_string() ? tx["box_points"][size_t(k)].get<std::string>() : std::string();
                if (corner.empty() || !s.point(corner))
                    continue;
                sk::Constraint con{stringOr(tx, "id", "") + ".box" + std::to_string(k), sk::ConstraintType::Translated, {at, corner}, 0};
                con.value = local[k][0] * ca - local[k][1] * sa;
                con.value2 = local[k][0] * sa + local[k][1] * ca;
                s.constraints.push_back(con);
            }
        }

    for (const Json& d : data.value("dimensions", Json::array())) {
        const std::string id = stringOr(d, "id", "");
        if (id.empty())
            throw FeatureError("every dimension needs an 'id'");
        const auto t = sk::dimensionTypeFromName(stringOr(d, "type", ""));
        if (!t)
            throw FeatureError(id + ": unknown dimension '" + stringOr(d, "type", "") + "'");
        sk::Dimension dim;
        dim.id = id;
        dim.type = *t;
        dim.refs = refsOf(d, id);
        if (vanished(dim.refs)) {
            if (skipped)
                skipped->push_back(id);
            continue;
        }
        dim.orient = orientFrom(d.value("orient", ""));
        dim.driven = d.value("driven", false);
        dim.flip = d.value("flip", 0);
        dim.doubled = dim.type == sk::DimensionType::Distance && d.value("doubled", false);
        dim.midpoint = dim.type == sk::DimensionType::Distance && d.value("midpoint", false);
        if (dim.type == sk::DimensionType::Distance && d.contains("edge")) {
            const std::string e = d.value("edge", "");
            if (e != "center" && e != "tangent" && e != "tangent_close" && e != "tangent_far")
                throw FeatureError(id + ": 'edge' is center, tangent_close (or tangent), or tangent_far");
            // Explicit API modes and saved sketch menu choices share the same solver representation.
            dim.edge = e == "center" ? 1 : 2;
            dim.side = e == "tangent_far" ? sk::Dimension::OutsideSpan : d.value("side", 0);
            if (e == "center" || (e == "tangent_close" && dim.side == sk::Dimension::OutsideSpan))
                dim.side = 0;
        }
        dim.hidden = d.value("hidden", false);
        if (dim.type == sk::DimensionType::Angle && d.contains("vertex") && d["vertex"].is_string() &&
            s.point(d["vertex"].get<std::string>()))
            dim.vertex = d["vertex"].get<std::string>();   // drawn there (a line's end, to an axis' direction)
        if (!dim.driven)
            dim.value = eval(required(d, "value"), dimensionUnit(d));
        if (dim.type == sk::DimensionType::Rho) {
            // A conic's rho: set it here (it shapes the curve; nothing for the solver to solve).
            sk::Curve* c = dim.refs.size() == 1 ? s.curve(dim.refs[0]) : nullptr;
            if (!c || c->type != sk::CurveType::Conic)
                throw FeatureError(id + ": rho needs a conic");
            if (!dim.driven && !structureOnly) {
                if (!(dim.value > 0 && dim.value < 1))
                    throw FeatureError(id + ": rho must be between 0 and 1");
                for (const sk::Dimension& other : s.dimensions)
                    if (other.type == sk::DimensionType::Rho && !other.driven && other.refs == dim.refs)
                        throw FeatureError(id + ": conic " + dim.refs[0] + " already has a rho dimension (" + other.id + ")");
                c->rho = dim.value;
            }
        }
        s.dimensions.push_back(dim);
    }
    return s;
}

void storeSolution(Json& data, const sk::Sketch& s)
{
    if (data.contains("points"))
        for (auto it = data["points"].begin(); it != data["points"].end(); ++it)
            if (const sk::Point* p = s.point(it.key()))
                it.value() = Json::array({p->x, p->y});
    if (data.contains("curves"))
        for (Json& c : data["curves"]) {
            if (c.value("type", "") != "circle" || !c.contains("radius") || !c["radius"].is_number())
                continue;
            if (const sk::Curve* cv = s.curve(c.value("id", "")))
                c["radius"] = cv->radius;
        }
    if (data.contains("curves"))
        for (Json& c : data["curves"]) {
            if (c.value("type", "") != "ellipse" || !c.contains("minor") || !c["minor"].is_number())
                continue;
            if (const sk::Curve* cv = s.curve(c.value("id", "")))
                c["minor"] = cv->radius;
        }
    auto flips = [&](const char* key, auto&& flipOf) {
        if (!data.contains(key))
            return;
        for (Json& item : data[key]) {
            const int f = flipOf(item.value("id", ""));
            if (f != 0)
                item["flip"] = f;
        }
    };
    flips("constraints", [&](const std::string& id) {
        for (const auto& k : s.constraints)
            if (k.id == id)
                return k.flip;
        return 0;
    });
    flips("dimensions", [&](const std::string& id) {
        for (const auto& d : s.dimensions)
            if (d.id == id)
                return d.flip;
        return 0;
    });
    if (data.contains("dimensions"))
        for (Json& item : data["dimensions"])
            for (const auto& d : s.dimensions)
                if (d.id == item.value("id", "") && d.edge == 2 && d.side != 0)
                    item["side"] = d.side;
}

std::set<std::string> sketchIds(const Json& data)
{
    std::set<std::string> ids;
    if (data.contains("points") && data["points"].is_object())
        for (auto it = data["points"].begin(); it != data["points"].end(); ++it)
            ids.insert(it.key());
    for (const char* key : {"curves", "constraints", "dimensions", "patterns", "projections", "texts"})
        for (const Json& item : data.value(key, Json::array()))
            if (item.contains("id") && item["id"].is_string())
                ids.insert(item["id"].get<std::string>());
    return ids;
}

// ---- Editing ------------------------------------------------------------------------------

namespace {

const char* const kPointKeys[] = {"p0", "p1", "center", "start", "end", "major", "apex", "handle0", "handle1"};

std::vector<std::string> curvePoints(const Json& c)
{
    std::vector<std::string> out;
    for (const char* key : kPointKeys)
        if (c.contains(key) && c[key].is_string())
            out.push_back(c[key].get<std::string>());
    for (const Json& v : c.value("points", Json::array()))
        if (v.is_string())
            out.push_back(v.get<std::string>());
    return out;
}

} // namespace

sk::Sketch parseSketchFragment(const Json& add)
{
    auto require = [](bool ok) {
        if (!ok)
            throw FeatureError("Invalid sketch clipboard data");
    };
    require(add.is_object() && add.contains("points") && add["points"].is_object() && !add["points"].empty());
    std::set<std::string> ids, points, curves;
    auto unique = [&](const std::string& id) {
        require(id.size() > 1 && id.front() == '$' && ids.insert(id).second);
    };
    for (const auto& [id, xy] : add["points"].items()) {
        unique(id);
        points.insert(id);
    }
    for (const auto& [key, items] : add.items()) {
        if (key == "points")
            continue;
        require(items.is_array() && (key == "curves" || key == "dimensions" || key == "constraints" || key == "texts"));
        for (const auto& item : items) {
            const std::string id = item.at("id").get<std::string>();
            unique(id);
            if (key == "curves") {
                curves.insert(id);
                for (const auto* field : kPointKeys)
                    if (item.contains(field))
                        require(item[field].is_string());
                for (const auto& point : curvePoints(item))
                    require(points.count(point));
            }
            for (const auto* field : {"value", "value2", "radius", "minor", "rho", "height", "angle"})
                if (item.contains(field))
                    require(item[field].is_number());
        }
    }
    for (const char* key : {"constraints", "dimensions"})
        for (const auto& item : add.value(key, Json::array())) {
            require(!item.contains("source") && !item.contains("infer") && item.at("refs").is_array());
            const bool angle = item.value("type", "") == "angle";
            for (const auto& r : item["refs"])
                require(points.count(r.get<std::string>()) || curves.count(r.get<std::string>()) ||
                        (angle && (r == sk::kAxisX || r == sk::kAxisY)));
            if (item.contains("vertex"))
                require(points.count(item["vertex"].get<std::string>()));
            for (const auto* field : {"at", "off"})
                if (item.contains(field)) {
                    const auto& a = item[field];
                    require(a.is_array() && a.size() == 2 && a[0].is_number() && a[1].is_number());
                }
        }
    for (const auto& tx : add.value("texts", Json::array())) {
        require(points.count(tx.at("at").get<std::string>()) && tx.at("height").get<double>() > 0 &&
                tx.at("text").is_string());
        if (tx.contains("path"))
            require(curves.count(tx["path"].get<std::string>()));
        for (const auto& r : tx.value("box_points", Json::array()))
            require(points.count(r.get<std::string>()));
    }
    return parseSketch(add, [](const Json& field, UnitKind unit) {
        return field.get<double>() * (unit == UnitKind::Angle ? 3.14159265358979323846 / 180 : 1.);
    });
}

SketchEdit applySketchEdit(const Json& data, const Json& args)
{
    SketchEdit out;
    Json d = data;
    for (const char* key : {"curves", "constraints", "dimensions"})
        if (!d.contains(key))
            d[key] = Json::array();
    if (!d.contains("points"))
        d["points"] = Json::object();
    const std::set<std::string> existing = sketchIds(d);
    int next = d.value("nextId", 1);
    std::set<std::string> taken = existing;
    auto fresh = [&](const char* prefix) {
        std::string id;
        do
            id = prefix + std::to_string(next++);
        while (taken.count(id));
        taken.insert(id);
        return id;
    };

    // Removal, with its cascade.
    if (args.contains("remove")) {
        std::set<std::string> gone;
        for (const Json& v : args["remove"]) {
            if (!v.is_string())
                throw FeatureError("'remove' takes ids");
            const std::string id = v.get<std::string>();
            for (const Json& pj : d.value("projections", Json::array())) {
                const std::string pid = pj.value("id", std::string());
                if (pj.value("locked", false) && !pid.empty() && (id == pid || id.rfind(pid + ".", 0) == 0))
                    throw FeatureError("that's the assembly's sketch: it can't be deleted here (it's updated from the assembly; "
                                       "delete the sketch to be rid of it)");
            }
            if (!existing.count(id))
                throw FeatureError("no '" + id + "' in this sketch");
            for (const Json& pj : d.value("projections", Json::array()))
                if (pj.value("id", std::string()) == id && pj.value("locked", false))
                    throw FeatureError("'" + id + "' is the assembly's sketch: it can't be deleted here (it's updated from the assembly; "
                                       "delete the sketch to be rid of it)");
            gone.insert(id);
        }
        // Curves on removed points go; points that only removed curves used go.
        std::map<std::string, int> uses;
        for (const Json& c : d["curves"])
            for (const auto& p : curvePoints(c))
                ++uses[p];
        // Texts on removed points go; a text's anchor goes with it if nothing else uses it.
        if (d.contains("texts")) {
            for (const Json& tx : d["texts"])
                ++uses[tx.value("at", "")];
            Json kept = Json::array();
            for (const Json& tx : d["texts"]) {
                const std::string at = tx.value("at", "");
                if (gone.count(tx.value("id", "")) || gone.count(at)) {
                    gone.insert(tx.value("id", ""));
                    if (--uses[at] == 0)
                        gone.insert(at);
                    for (const Json& corner : tx.value("box_points", Json::array()))   // its box with it (its lines follow)
                        if (corner.is_string())
                            gone.insert(corner.get<std::string>());
                } else {
                    kept.push_back(tx);
                }
            }
            d["texts"] = kept;
        }
        Json curves = Json::array();
        for (const Json& c : d["curves"]) {
            const std::string id = c.value("id", "");
            bool drop = gone.count(id) > 0;
            for (const auto& p : curvePoints(c))
                drop = drop || gone.count(p) > 0;
            if (drop) {
                gone.insert(id);
                for (const auto& p : curvePoints(c))
                    if (--uses[p] == 0)
                        gone.insert(p);
            } else {
                curves.push_back(c);
            }
        }
        d["curves"] = curves;
        Json pts = Json::object();
        for (auto it = d["points"].begin(); it != d["points"].end(); ++it)
            if (!gone.count(it.key()))
                pts[it.key()] = it.value();
        d["points"] = pts;
        for (const char* key : {"constraints", "dimensions"}) {
            Json kept = Json::array();
            for (const Json& k : d[key]) {
                bool drop = gone.count(k.value("id", "")) > 0;
                for (const Json& r : k.value("refs", Json::array()))
                    drop = drop || (r.is_string() && gone.count(r.get<std::string>()));
                if (!drop)
                    kept.push_back(k);
            }
            d[key] = kept;
        }
        // A pattern goes with its id; a copy whose points went drops out of it.
        if (d.contains("patterns")) {
            Json kept = Json::array();
            for (Json pat : d["patterns"]) {
                if (gone.count(pat.value("id", "")) || gone.count(pat.value("center", "")))
                    continue;
                Json copies = Json::array();
                for (const Json& copy : pat.value("copies", Json::array())) {
                    bool ok = true;
                    for (auto it = copy["points"].begin(); it != copy["points"].end(); ++it)
                        ok = ok && !gone.count(it.key()) && !gone.count(it.value().get<std::string>());
                    if (ok)
                        copies.push_back(copy);
                }
                pat["copies"] = copies;
                if (!copies.empty())
                    kept.push_back(pat);
            }
            d["patterns"] = kept;
        }
    }

    // Tools that add and reshape (they see the removals, not the additions).
    if (args.contains("make")) {
        const Json context = args.value("_context", Json());
        addContext(d, context);
        try {
            applySketchMakes(d, args["make"], fresh, out);
        } catch (...) {
            dropContext(d, context);
            throw;
        }
        dropContext(d, context);
    }

    // Additions: ids first, then references.
    if (args.contains("add")) {
        const Json& add = args["add"];
        auto idFor = [&](const Json& item, const char* prefix) {
            const std::string want = item.is_object() && item.contains("id") && item["id"].is_string()
                ? item["id"].get<std::string>() : std::string();
            if (!want.empty() && want[0] != '$') {
                if (taken.count(want))
                    throw FeatureError("'" + want + "' is already used in this sketch");
                taken.insert(want);
                return want;
            }
            const std::string id = fresh(prefix);
            if (!want.empty())
                out.ids[want] = id;
            return id;
        };
        auto mapRef = [&](const Json& v) -> Json {
            if (v.is_string()) {
                const std::string s = v.get<std::string>();
                if (!s.empty() && s[0] == '$') {
                    if (!out.ids.contains(s))
                        throw FeatureError("'" + s + "' isn't one of the added items");
                    return out.ids[s];
                }
            }
            return v;
        };
        if (add.contains("points")) {
            const Json& pts = add["points"];
            if (!pts.is_object())
                throw FeatureError("add.points must map ids to [x, y]");
            for (auto it = pts.begin(); it != pts.end(); ++it) {
                const Json item = {{"id", it.key()}};
                d["points"][idFor(item, "p")] = it.value();
            }
        }
        std::map<std::vector<std::string>, std::string> relations;
        auto keyOf = [&](const Json& k) {
            const auto type = sk::constraintTypeFromName(k.value("type", ""));
            if (!type)
                return std::vector<std::string>{};
            const int half = !k.contains("half") ? 0 : k["half"] == "middle" ? 2 : 1;
            return sk::relationKey(*type, refsOf(k, k.value("id", "")), half);
        };
        if (add.contains("constraints"))
            for (const auto& k : d["constraints"])
                relations.emplace(keyOf(k), k.value("id", ""));
        for (const char* key : {"curves", "constraints", "dimensions", "projections", "texts"}) {
            if (!add.contains(key))
                continue;
            const bool isCurve = std::strcmp(key, "curves") == 0;
            const bool isText = std::strcmp(key, "texts") == 0;
            const bool isProjection = std::strcmp(key, "projections") == 0 || isText;
            if (!d.contains(key))
                d[key] = Json::array();
            for (const Json& item : add[key]) {
                if (!item.is_object())
                    throw FeatureError(std::string("add.") + key + " takes objects");
                Json it = item;
                if (std::strcmp(key, "constraints") == 0) {
                    // Points and curves already have their real ids. Match
                    // both existing relations and earlier ones in this batch.
                    for (auto& ref : it.at("refs"))
                        ref = mapRef(ref);
                    const auto identity = keyOf(it);
                    if (!identity.empty()) {
                        auto found = relations.find(identity);
                        if (found != relations.end()) {
                            const auto want = item.value("id", "");
                            if (!want.empty() && want.front() == '$')
                                out.ids[want] = found->second;
                            continue;
                        }
                    }
                }
                it["id"] = idFor(item, isCurve ? "c" : isText ? "t" : isProjection ? "j" : "k");
                if (!isCurve && !isProjection)
                    out.added.push_back(it["id"].get<std::string>());
                if (std::strcmp(key, "constraints") == 0) {
                    const bool infer = it.value("infer", false) == true;
                    it.erase("infer");   // (only how it's to be added: not stored)
                    // The same thing twice ("coincident" of a point with itself) means nothing.
                    std::set<std::string> seen;
                    bool twice = false;
                    for (const Json& r : it.value("refs", Json::array()))
                        if (r.is_string() && !seen.insert(r.get<std::string>()).second) {
                            if (!infer)
                                throw FeatureError("a constraint between '" + r.get<std::string>() + "' and itself means nothing");
                            twice = true;
                        }
                    if (twice) {   // inferred: just left out
                        out.added.pop_back();
                        continue;
                    }
                    relations.emplace(keyOf(it), it["id"].get<std::string>());
                    if (infer)
                        out.inferred.push_back(it["id"].get<std::string>());
                }
                d[key].push_back(it);
            }
        }
        // Every new item has its id now: resolve the "$" references.
        for (Json& c : d["curves"]) {
            for (const char* k : kPointKeys)
                if (c.contains(k))
                    c[k] = mapRef(c[k]);
            if (c.contains("points") && c["points"].is_array())
                for (Json& v : c["points"])
                    v = mapRef(v);
        }
        for (const char* key : {"constraints", "dimensions"})
            for (Json& k : d[key])
                if (k.contains("refs") && k["refs"].is_array())
                    for (Json& r : k["refs"])
                        r = mapRef(r);
        for (Json& dim : d["dimensions"])
            if (dim.contains("vertex"))
                dim["vertex"] = mapRef(dim["vertex"]);
        if (d.contains("texts"))
            for (Json& tx : d["texts"]) {
                if (tx.contains("at"))
                    tx["at"] = mapRef(tx["at"]);
                if (tx.contains("path"))
                    tx["path"] = mapRef(tx["path"]);
                if (tx.contains("box_points") && tx["box_points"].is_array())
                    for (Json& c : tx["box_points"])
                        c = mapRef(c);
            }
    }
    d["nextId"] = next;

    auto findItem = [&](const std::string& id) -> Json* {
        for (const char* key : {"curves", "constraints", "dimensions", "texts"})
            if (d.contains(key))
                for (Json& item : d[key])
                    if (item.value("id", "") == id)
                        return &item;
        return nullptr;
    };
    if (args.contains("move")) {
        for (auto it = args["move"].begin(); it != args["move"].end(); ++it) {
            if (!d["points"].contains(it.key()))
                throw FeatureError("no point '" + it.key() + "'");
            const Json& v = it.value();
            if (!v.is_array() || v.size() != 2 || !v[0].is_number() || !v[1].is_number())
                throw FeatureError("move: " + it.key() + " needs [x, y]");
            d["points"][it.key()] = v;
        }
    }
    if (args.contains("patch")) {
        for (auto it = args["patch"].begin(); it != args["patch"].end(); ++it) {
            Json* item = findItem(it.key());
            // A projected curve "<projection>.<k>": its line type kept on the projection ("styles"), the rest of it fixed.
            bool projected = false;
            if (!item && d.contains("projections"))
                for (Json& pj : d["projections"]) {
                    const std::string jid = pj.value("id", std::string());
                    const std::string& key = it.key();
                    if (jid.empty() || key.size() <= jid.size() + 1 || key.compare(0, jid.size() + 1, jid + ".") != 0 ||
                        key.find('.', jid.size() + 1) != std::string::npos)
                        continue;
                    Json& st = pj["styles"][key.substr(jid.size() + 1)];
                    if (!st.is_object())
                        st = Json::object();
                    for (auto f = it.value().begin(); f != it.value().end(); ++f) {
                        if (f.key() != "construction" && f.key() != "centerline")
                            throw FeatureError(key + " is projected: only its line type changes (construction, centerline)");
                        if (f.value().is_null())
                            st.erase(f.key());
                        else
                            st[f.key()] = f.value();
                    }
                    if (st.empty())
                        pj["styles"].erase(key.substr(jid.size() + 1));
                    if (pj["styles"].empty())
                        pj.erase("styles");
                    projected = true;
                    break;
                }
            if (projected)
                continue;
            if (!item)
                throw FeatureError("no curve, constraint, dimension or text '" + it.key() + "'");
            for (auto f = it.value().begin(); f != it.value().end(); ++f) {
                // (A radius and a diameter dimension may turn into each other.)
                const std::string was = item->value("type", "");
                const bool radial = f.key() == "type" && f.value().is_string() && item->contains("refs") &&
                                    (was == "radius" || was == "diameter") &&
                                    (f.value() == "radius" || f.value() == "diameter");
                if (f.key() == "id" || (f.key() == "type" && !radial))
                    throw FeatureError("an item keeps its id and type");
                if (f.value().is_null())
                    item->erase(f.key());
                else
                    (*item)[f.key()] = f.value();
            }
            if (item->value("driven", false))
                item->erase("value");
        }
    }
    if (args.contains("values")) {
        for (auto it = args["values"].begin(); it != args["values"].end(); ++it) {
            Json* item = findItem(it.key());
            if (!item || !item->contains("refs") || item->value("driven", false) ||
                !sketch::dimensionTypeFromName(item->value("type", "")))
                throw FeatureError("no driving dimension '" + it.key() + "'");
            (*item)["value"] = it.value();
        }
    }
    out.data = std::move(d);
    return out;
}

namespace {

std::string joined(const std::vector<std::string>& ids)
{
    std::string out;
    for (const auto& id : ids)
        out += (out.empty() ? "" : ", ") + id;
    return out;
}

// Ids with what each is, for a message a person (or an agent) reads: "k9 (horizontal c2), k12 (distance d1 on c3)".
std::string described(const Json& data, const std::vector<std::string>& ids)
{
    std::string out;
    for (const auto& id : ids) {
        std::string what;
        for (const char* key : {"constraints", "dimensions"})
            for (const Json& k : data.value(key, Json::array()))
                if (what.empty() && k.value("id", "") == id) {
                    what = k.value("type", std::string(key == std::string("constraints") ? "constraint" : "dimension"));
                    if (k.contains("value") && k["value"].is_string())
                        what += " " + k["value"].get<std::string>();
                    std::string refs;
                    for (const Json& r : k.value("refs", Json::array()))
                        if (r.is_string())
                            refs += (refs.empty() ? "" : " ") + r.get<std::string>();
                    if (!refs.empty())
                        what += (key == std::string("dimensions") ? " on " : " ") + refs;
                }
        out += (out.empty() ? "" : ", ") + id + (what.empty() ? "" : " (" + what + ")");
    }
    return out;
}

bool isDimensionOf(const Json& data, const std::string& id)
{
    for (const Json& dm : data.value("dimensions", Json::array()))
        if (dm.value("id", "") == id)
            return true;
    return false;
}

// The data without one constraint or dimension.
Json without(const Json& data, const std::string& id)
{
    Json d = data;
    for (const char* key : {"constraints", "dimensions"}) {
        if (!d.contains(key))
            continue;
        Json kept = Json::array();
        for (const Json& k : d[key])
            if (k.value("id", "") != id)
                kept.push_back(k);
        d[key] = kept;
    }
    return d;
}

// Seed a new size from the free section containing the measurement. Previously
// sized geometry, the origin and fixed geometry act as boundaries. This changes
// only the candidate supplied to the solver, never the stored parameter values.
bool seedSection(sk::Sketch& s, const std::vector<std::string>& added)
{
    using DT = sk::DimensionType;
    const sk::Dimension* target = nullptr;
    std::set<std::string> held;
    std::map<std::string, std::vector<std::string>> graph;
    auto connect = [&](const std::string& a, const std::string& b) {
        if (a.empty() || b.empty())
            return;
        graph[a].push_back(b);
        graph[b].push_back(a);
    };
    for (const auto& p : s.points)
        if (p.fixed)
            held.insert(p.id);
    for (const auto& c : s.curves) {
        if (s.isBuiltin(c.id) || c.projected)
            held.insert(c.id);
        for (auto id : {&c.a, &c.b, &c.center, &c.apex, &c.handle0, &c.handle1})
            connect(c.id, *id);
        for (const auto& p : c.poles)
            connect(c.id, p);
    }
    bool sized = false;
    for (const auto& d : s.dimensions) {
        if (d.driven)
            continue;
        if (std::find(added.begin(), added.end(), d.id) != added.end()) {
            if (target || (d.type != DT::Distance && d.type != DT::Diameter && d.type != DT::Radius))
                return false;
            target = &d;
        } else if (d.type != DT::Angle) {
            sized = true;
            held.insert(d.refs.begin(), d.refs.end());
        }
    }
    if (!target || !sized || target->refs.empty() || target->edge || target->midpoint)
        return false;
    for (const auto& k : s.constraints) {
        if (k.type == sk::ConstraintType::Fix)
            held.insert(k.refs.begin(), k.refs.end());
        else
            for (size_t i = 1; i < k.refs.size(); ++i)
                connect(k.refs.front(), k.refs[i]);
    }
    // Do not walk across a dimensioned line through its shared endpoints.
    for (const auto& c : s.curves)
        if (held.count(c.id))
            for (const auto& p : graph[c.id])
                if (s.point(p))
                    held.insert(p);
    std::vector<std::string> queue(target->refs);
    std::set<std::string> visited;
    std::vector<const sk::Point*> anchors;
    const sk::Point* first = nullptr;
    bool axial = true;
    for (size_t i = 0; i < queue.size(); ++i) {
        const auto id = queue[i];
        if (!visited.insert(id).second)
            continue;
        const auto* p = s.point(id);
        if (held.count(id)) {
            if (!p)
                return false;
            anchors.push_back(p);
            continue;
        }
        if (p && !first)
            first = p;
        if (const auto* c = s.curve(id)) {
            const auto *a = s.point(c->a), *b = s.point(c->b);
            if (c->type != sk::CurveType::Line || !a || !b ||
                (std::abs(a->x-b->x) > 1e-7 && std::abs(a->y-b->y) > 1e-7))
                axial = false;
        }
        for (const auto& next : graph[id])
            queue.push_back(next);
    }
    if (!first)
        return false;
    const auto& pivot = anchors.empty() ? *first : *anchors.front();
    bool scaleX = true, scaleY = true;
    for (const auto* anchor : anchors) {
        scaleX &= std::abs(anchor->x - pivot.x) < 1e-8;
        scaleY &= std::abs(anchor->y - pivot.y) < 1e-8;
    }
    if ((!scaleX && !scaleY) || ((!scaleX || !scaleY) && !axial))
        return false;
    const double current = sk::measure(s, *target);
    if (current <= 1e-8 || target->value <= 1e-8)
        return false;
    const double factor = target->value / current, x = pivot.x, y = pivot.y;
    if (!std::isfinite(factor) || std::abs(factor-1) < 1e-8)
        return false;
    for (auto& p : s.points)
        if (visited.count(p.id) && !held.count(p.id)) {
            if (scaleX)
                p.x = x + (p.x-x) * factor;
            if (scaleY)
                p.y = y + (p.y-y) * factor;
        }
    for (auto& c : s.curves)
        if (visited.count(c.id) && !held.count(c.id) && !c.fixedRadius)
            c.radius *= factor;
    return std::abs(sk::measure(s, *target) - target->value) < 1e-7 * (1 + target->value);
}

} // namespace

SketchSolveReport solveSketchEdit(Json& data, const FieldEval& eval, const std::vector<std::string>& added,
                                  const std::vector<sketch::DragTarget>& drag, bool redundantToDriven,
                                  const std::set<std::string>& before, const Projector* project,
                                  const std::vector<std::string>& inferred, bool valueEdit)
{
    namespace s = cc::sketch;
    SketchSolveReport rep;
    const std::set<std::string> inferredSet(inferred.begin(), inferred.end());
    std::vector<std::string> live = inferred;   // the inferred constraints still in
    std::set<std::string> gone;                 // ... and the ones dropped
    bool drivenDone = false;
    // What's new where the rest are already: did it fail to hold (`fails`), not counting what failed
    // before the edit or a drag's (that takes the closest it gets)?
    auto newlyFailed = [&](const s::SolveResult& r) {
        std::vector<std::string> out;
        if (drag.empty())
            for (const auto& id : r.failed)
                if (!before.count(id) && !gone.count(id))
                    out.push_back(id);
        return out;
    };
    for (int round = 0; round < 8 + int(inferred.size()) * 2; ++round) {
        s::Sketch sk = parseSketch(data, eval, false, project);
        s::SolveOptions opt;
        opt.drag = drag;
        opt.continuation = drag.empty();   // new values reached step by step if need be, the sketch kept as it is
        // What was added is checked last (of two that say the same, it's the redundant one), and of
        // that the inferred last of all.
        for (const auto& id : added)
            if (!inferredSet.count(id))
                opt.checkLast.push_back(id);
        opt.checkLast.insert(opt.checkLast.end(), live.begin(), live.end());
        bool seeded = false;
        if (drag.empty() && !added.empty() && sk.dimensions.size() > 1) {
            s::Sketch candidate = sk;
            try {
                if (seedSection(candidate, added)) {
                    auto result = s::solve(candidate, opt);
                    if (result.ok && !result.flipped && result.collapsed.empty() && !s::changesTangent(sk, candidate)) {
                        sk = std::move(candidate);
                        rep.result = std::move(result);
                        seeded = true;
                    }
                }
            } catch (const std::exception&) {
                // Unsupported measurements take the ordinary continuation path.
            }
        }
        if (!seeded)
            rep.result = s::solve(sk, opt);
        if (!rep.result.error.empty())
            throw FeatureError(rep.result.error);
        const std::set<std::string> red(rep.result.redundant.begin(), rep.result.redundant.end());
        const std::set<std::string> fail(rep.result.failed.begin(), rep.result.failed.end());
        const std::vector<std::string> newly = newlyFailed(rep.result);

        // An inferred constraint that adds nothing, or doesn't hold, goes (the latest first), and
        // the rest are tried again; one in conflict that the solve didn't single out, likewise.
        std::string drop;
        for (auto it = live.rbegin(); it != live.rend() && drop.empty(); ++it)
            if (red.count(*it) || fail.count(*it))
                drop = *it;
        // An added dimension the sketch already determines (and holds to): a reference dimension.
        std::vector<std::string> dims;
        // A collapsed trial can lose rank. Never turn the user's input into a
        // reference dimension on the strength of that degenerate solution.
        if (drop.empty() && !drivenDone && redundantToDriven && rep.result.collapsed.empty())
            for (const auto& id : added)
                if (red.count(id) && !fail.count(id) && isDimensionOf(data, id))
                    dims.push_back(id);
        if (drop.empty() && dims.empty() && !newly.empty() && !live.empty())
            drop = live.back();
        if (!drop.empty()) {
            data = without(data, drop);
            live.erase(std::find(live.begin(), live.end(), drop));
            gone.insert(drop);
            rep.dropped.push_back(drop);
            continue;
        }
        if (!dims.empty()) {
            for (Json& dm : data["dimensions"])
                if (std::find(dims.begin(), dims.end(), dm.value("id", "")) != dims.end()) {
                    dm["driven"] = true;
                    dm.erase("value");
                }
            rep.madeDriven = dims;
            drivenDone = true;
            continue;
        }

        // What's added and can't hold with the rest: a conflict. The edit is refused, naming
        // what it conflicts with: what the solve found it follows from, and what fails now.
        std::vector<std::string> culprits;
        for (const auto& id : added)
            if (!gone.count(id) && (fail.count(id) || (red.count(id) && !newly.empty())))
                culprits.push_back(id);
        if (!culprits.empty() || !newly.empty()) {
            std::set<std::string> addedSet(added.begin(), added.end());
            std::vector<std::string> with;
            auto name = [&](const std::string& id) {
                if (!addedSet.count(id) && std::find(with.begin(), with.end(), id) == with.end())
                    with.push_back(id);
            };
            for (const auto& c : culprits)
                if (auto it = rep.result.impliedBy.find(c); it != rep.result.impliedBy.end())
                    for (const auto& id : it->second)
                        name(id);
            for (const auto& id : newly)
                name(id);
            // Nothing named: which of the others, taken out, lets it hold (a small sketch only).
            if (with.empty()) {
                std::vector<std::string> others;
                for (const char* key : {"constraints", "dimensions"})
                    for (const Json& k : data.value(key, Json::array()))
                        if (const std::string id = k.value("id", ""); !id.empty() && !addedSet.count(id) &&
                            std::find(others.begin(), others.end(), id) == others.end())
                            others.push_back(id);
                if (others.size() <= 64)
                    for (const auto& id : others) {
                        try {
                            s::Sketch probe = parseSketch(without(data, id), eval, false, project);
                            s::SolveOptions po;
                            po.analyze = false;
                            const s::SolveResult r = s::solve(probe, po);
                            bool holds = r.error.empty();
                            for (const auto& f : r.failed)
                                holds = holds && (before.count(f) || gone.count(f));
                            if (holds)
                                with.push_back(id);
                        } catch (const std::exception&) {
                        }
                    }
            }
            const bool adds = std::any_of(added.begin(), added.end(), [&](const std::string& id) { return !gone.count(id); });
            if (culprits.empty() && !adds)   // nothing added: a value it can't reach
                throw FeatureError("the sketch can't be solved like that (" + joined(newly) + ")", with);
            if (with.empty())
                throw FeatureError("not added: that would over-constrain the sketch (it can't hold with the rest)");
            throw FeatureError("not added: that would over-constrain the sketch: it conflicts with " + described(data, with), with);
        }
        // Added, adds nothing, and holds: kept (as SolidCraft: drawn dimmed, what it follows from
        // said), unless it's a dimension and the caller wants those refused.
        for (const auto& id : added) {
            if (gone.count(id) || !red.count(id))
                continue;
            if (isDimensionOf(data, id) && !redundantToDriven) {
                std::vector<std::string> by;
                if (auto it = rep.result.impliedBy.find(id); it != rep.result.impliedBy.end())
                    by = it->second;
                throw FeatureError("not added: that would over-constrain the sketch (it already follows from " +
                                       (by.empty() ? std::string("what's there") : joined(by)) + ")",
                                   by);
            }
            rep.redundant.push_back(id);
        }
        // Solved only by a line shrinking to nothing (horizontal and vertical at once): as good as unsolvable.
        if (drag.empty() && data.contains("curves") && data.contains("points")) {
            const auto was = [&](const std::string& id, double& x, double& y) {
                if (id == "O") {
                    x = y = 0;
                    return true;
                }
                if (!data["points"].contains(id) || !data["points"][id].is_array())
                    return false;
                x = data["points"][id][0].get<double>();
                y = data["points"][id][1].get<double>();
                return true;
            };
            std::vector<std::string> shrunk;
            for (const Json& c : data["curves"]) {
                if (c.value("type", "") != "line")
                    continue;
                const std::string a = c.value("p0", ""), b = c.value("p1", "");
                double ax, ay, bx, by;
                const s::Point* pa = sk.point(a);
                const s::Point* pb = sk.point(b);
                if (!pa || !pb || !was(a, ax, ay) || !was(b, bx, by))
                    continue;
                if (std::hypot(ax - bx, ay - by) > 1e-6 && std::hypot(pa->x - pb->x, pa->y - pb->y) < 1e-7)
                    shrunk.push_back(c.value("id", ""));
            }
            for (const auto& id : rep.result.collapsed)   // (circles and arcs too)
                if (std::find(shrunk.begin(), shrunk.end(), id) == shrunk.end())
                    shrunk.push_back(id);
            // Points thrown far off (SolidCraft's): no solution near the sketch as it is.
            const bool flung = rep.result.extent > 0 && rep.result.moved > 1000 * rep.result.extent;
            if ((!shrunk.empty() || flung) && !live.empty()) {   // an inference did it, most likely: without the latest
                const std::string d = live.back();
                data = without(data, d);
                live.pop_back();
                gone.insert(d);
                rep.dropped.push_back(d);
                continue;
            }
            if (!shrunk.empty())
                throw FeatureError("that would shrink " + joined(shrunk) + " to nothing");
            if (flung)
                throw FeatureError("that would throw points of the sketch far away: its constraints have no solution near "
                                   "the sketch as it is");
            // Dimension values changed that only hold with the sketch turned over (a corner, a triangle, a
            // side), with no way there that keeps it the right way round (SolidCraft's).
            if (valueEdit && rep.result.flipped)
                throw FeatureError("not changed: the new values would flip the sketch over (" + joined(rep.result.flippedAt) +
                                   "); it stays as it was");
        }
        storeSolution(data, sk);
        return rep;
    }
    throw FeatureError("the sketch couldn't be settled with that");
}

} // namespace cc::doc::features
