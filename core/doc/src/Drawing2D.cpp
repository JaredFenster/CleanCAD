#include "cc/doc/Drawing2D.h"

#include "cc/kernel/Exchange.h"

#include <BRepAdaptor_Curve.hxx>
#include <GCPnts_TangentialDeflection.hxx>
#include <gp_Circ.hxx>
#include <gp_Pnt.hxx>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>

namespace fs = std::filesystem;

namespace cc::doc {

namespace {

using cc::kernel::ExchangeError;
using Pt = std::array<double, 2>;
constexpr double kPi = 3.14159265358979323846;

DrawingCurve lineOf(Pt a, Pt b)
{
    DrawingCurve c;
    c.kind = DrawingCurve::Kind::Line;
    c.points = {a, b};
    return c;
}
DrawingCurve arcOf(Pt center, double r, double a0, double a1)
{
    // Counter-clockwise from a0 to a1 (radians).
    DrawingCurve c;
    c.kind = DrawingCurve::Kind::Arc;
    c.center = center;
    c.radius = r;
    c.points = {Pt{center[0] + r * std::cos(a0), center[1] + r * std::sin(a0)}, Pt{center[0] + r * std::cos(a1), center[1] + r * std::sin(a1)}};
    return c;
}
DrawingCurve circleOf(Pt center, double r)
{
    DrawingCurve c;
    c.kind = DrawingCurve::Kind::Circle;
    c.center = center;
    c.radius = r;
    return c;
}
DrawingCurve throughOf(std::vector<Pt> pts)
{
    DrawingCurve c;
    c.kind = DrawingCurve::Kind::Through;
    c.points = std::move(pts);
    return c;
}
DrawingCurve bezierOf(Pt a, Pt b, Pt e, Pt d)
{
    DrawingCurve c;
    c.kind = DrawingCurve::Kind::Bezier;
    c.points = {a, b, e, d};
    return c;
}

// The transform a block or an SVG group puts on what's in it: x' = a x + c y + e, y' = b x + d y + f.
struct Affine {
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    Pt apply(const Pt& p) const { return {a * p[0] + c * p[1] + e, b * p[0] + d * p[1] + f}; }
    Affine then(const Affine& o) const   // this first, then o
    {
        return {o.a * a + o.c * b, o.b * a + o.d * b, o.a * c + o.c * d, o.b * c + o.d * d, o.a * e + o.c * f + o.e, o.b * e + o.d * f + o.f};
    }
    bool mirrors() const { return a * d - b * c < 0; }
    bool uniform() const
    {
        const double sx = std::hypot(a, b), sy = std::hypot(c, d);
        return std::abs(sx - sy) < 1e-9 * std::max(sx, 1e-12) && std::abs(a * c + b * d) < 1e-9 * std::max(sx * sy, 1e-12);
    }
    double scale() const { return std::hypot(a, b); }
};

// An ellipse (or part of one) through a transform, as points on it.
std::vector<Pt> ellipsePoints(Pt center, double rx, double ry, double rot, double t0, double dt, const Affine& at)
{
    const int n = std::clamp(int(std::ceil(std::abs(dt) / (kPi / 12))), 4, 96);
    std::vector<Pt> out;
    for (int i = 0; i <= n; ++i) {
        const double t = t0 + dt * i / n, x = rx * std::cos(t), y = ry * std::sin(t);
        out.push_back(at.apply({center[0] + x * std::cos(rot) - y * std::sin(rot), center[1] + x * std::sin(rot) + y * std::cos(rot)}));
    }
    return out;
}

// A circular arc through a transform: still an arc if the transform is uniform, else points on what it became.
void addArc(std::vector<DrawingCurve>& out, Pt center, double r, double a0, double a1, const Affine& at)
{
    while (a1 <= a0)
        a1 += 2 * kPi;
    if (!at.uniform()) {
        out.push_back(throughOf(ellipsePoints(center, r, r, 0, a0, a1 - a0, at)));
        return;
    }
    const double turn = std::atan2(at.b, at.a);
    const Pt c = at.apply(center);
    const double R = r * at.scale();
    if (at.mirrors()) {
        // Mirrored, the arc runs the other way round: its old end is the new start.
        const Affine linear{at.a, at.b, at.c, at.d, 0, 0};
        const Pt s = linear.apply({std::cos(a1), std::sin(a1)}), e = linear.apply({std::cos(a0), std::sin(a0)});
        out.push_back(arcOf(c, R, std::atan2(s[1], s[0]), std::atan2(e[1], e[0])));
    } else {
        out.push_back(arcOf(c, R, a0 + turn, a1 + turn));
    }
}

// ---- DXF --------------------------------------------------------------------------------------

struct DxfPair {
    int code;
    std::string value;
};

std::vector<DxfPair> dxfPairs(const fs::path& path)
{
    std::ifstream in(path);
    if (!in)
        throw ExchangeError("can't open " + path.string());
    std::vector<DxfPair> out;
    std::string a, b;
    auto trim = [](std::string& s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
            s.pop_back();
        size_t i = 0;
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
            ++i;
        s.erase(0, i);
    };
    while (std::getline(in, a) && std::getline(in, b)) {
        trim(a);
        trim(b);
        char* end = nullptr;
        const long code = std::strtol(a.c_str(), &end, 10);
        if (end == a.c_str() || *end != '\0')
            throw ExchangeError(path.filename().string() + " isn't a DXF file this can read");
        out.push_back({int(code), b});
    }
    return out;
}

// One entity: its pairs up to the next code 0.
struct DxfEntity {
    std::string type;
    std::vector<DxfPair> pairs;
    double number(int code, double fallback = 0) const
    {
        for (const DxfPair& p : pairs)
            if (p.code == code)
                return std::atof(p.value.c_str());
        return fallback;
    }
    std::string text(int code) const
    {
        for (const DxfPair& p : pairs)
            if (p.code == code)
                return p.value;
        return {};
    }
};

// A bulge between two points (DXF's arc in a polyline): the arc, or a line if it's straight.
void addBulge(std::vector<DrawingCurve>& out, Pt a, Pt b, double bulge, const Affine& at)
{
    if (std::abs(bulge) < 1e-9) {
        out.push_back(lineOf(at.apply(a), at.apply(b)));
        return;
    }
    const double dx = b[0] - a[0], dy = b[1] - a[1], chord = std::hypot(dx, dy);
    if (chord < 1e-12)
        return;
    const double sag = bulge * chord / 2, r = (chord * chord / 4 + sag * sag) / (2 * std::abs(sag));
    // The centre: from the chord's middle, across it (the bulge's side is its sign).
    const double mx = (a[0] + b[0]) / 2, my = (a[1] + b[1]) / 2;
    const double h = r - std::abs(sag);
    const double sign = bulge > 0 ? 1 : -1;
    const Pt c{mx - sign * h * dy / chord, my + sign * h * dx / chord};
    const double a0 = std::atan2(a[1] - c[1], a[0] - c[0]), a1 = std::atan2(b[1] - c[1], b[0] - c[0]);
    if (bulge > 0)
        addArc(out, c, r, a0, a1, at);
    else
        addArc(out, c, r, a1, a0, at);
}

// De Boor: a B-spline's point at t.
Pt bsplineAt(const std::vector<Pt>& ctrl, const std::vector<double>& w, const std::vector<double>& knots, int degree, double t)
{
    const int n = int(ctrl.size());
    int k = degree;
    while (k < n - 1 && t >= knots[size_t(k + 1)])
        ++k;
    std::vector<std::array<double, 3>> d(size_t(degree + 1));
    for (int j = 0; j <= degree; ++j) {
        const int i = k - degree + j;
        const double wi = w.empty() ? 1.0 : w[size_t(i)];
        d[size_t(j)] = {ctrl[size_t(i)][0] * wi, ctrl[size_t(i)][1] * wi, wi};
    }
    for (int r = 1; r <= degree; ++r)
        for (int j = degree; j >= r; --j) {
            const int i = k - degree + j;
            const double den = knots[size_t(i + degree - r + 1)] - knots[size_t(i)];
            const double alpha = den > 1e-14 ? (t - knots[size_t(i)]) / den : 0;
            for (int c = 0; c < 3; ++c)
                d[size_t(j)][size_t(c)] = (1 - alpha) * d[size_t(j - 1)][size_t(c)] + alpha * d[size_t(j)][size_t(c)];
        }
    return {d[size_t(degree)][0] / d[size_t(degree)][2], d[size_t(degree)][1] / d[size_t(degree)][2]};
}

// An entity's own coordinate system (OCS), seen from +Z: DXF's arbitrary-axis algorithm on its extrusion direction
// (210 / 220 / 230, default +Z), the point's z its elevation (`zCode`: 30 for a centre or insertion point, 38 for an
// LWPOLYLINE). (0, 0, -1), Fusion's flat patterns' holes: x mirrored. `edgeOn`: the plane is seen edge on from +Z
// (nothing of it to draw in plan).
Affine ocsOf(const DxfEntity& e, int zCode, bool& edgeOn)
{
    edgeOn = false;
    double n[3] = {e.number(210, 0), e.number(220, 0), e.number(230, 1)};
    const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (len < 1e-12)
        return {};
    for (double& v : n)
        v /= len;
    if (std::abs(n[0]) < 1e-12 && std::abs(n[1]) < 1e-12 && n[2] > 0)
        return {};   // (the plain case: the OCS is the world's)
    const auto cross = [](const double* a, const double* b, double* o) {
        o[0] = a[1] * b[2] - a[2] * b[1];
        o[1] = a[2] * b[0] - a[0] * b[2];
        o[2] = a[0] * b[1] - a[1] * b[0];
        const double l = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
        for (int k = 0; k < 3; ++k)
            o[k] /= l;
    };
    static const double wy[3] = {0, 1, 0}, wz[3] = {0, 0, 1};
    double ax[3], ay[3];
    cross(std::abs(n[0]) < 1.0 / 64 && std::abs(n[1]) < 1.0 / 64 ? wy : wz, n, ax);
    cross(n, ax, ay);
    const double z = e.number(zCode, 0);
    const Affine o{ax[0], ax[1], ay[0], ay[1], z * n[0], z * n[1]};
    edgeOn = std::abs(o.a * o.d - o.b * o.c) < 1e-9;
    return o;
}

void dxfEntities(const std::vector<DxfEntity>& entities, const std::map<std::string, std::vector<DxfEntity>>& blocks,
                 const Affine& world, std::vector<DrawingCurve>& out, int depth, const std::string& inheritLayer)
{
    if (depth > 8)
        throw ExchangeError("the drawing's blocks are nested too deep");
    for (size_t i = 0; i < entities.size(); ++i) {
        const DxfEntity& e = entities[i];
        const Pt p10{e.number(10), e.number(20)}, p11{e.number(11), e.number(21)};
        // A block's entities on layer 0 take the INSERT's layer.
        std::string layer = e.text(8);
        if ((layer.empty() || layer == "0") && !inheritLayer.empty())
            layer = inheritLayer;
        const size_t before = out.size();
        // What's drawn in the entity's own coordinate system: CIRCLE, ARC, LWPOLYLINE, a 2D POLYLINE, INSERT. (LINE,
        // ELLIPSE, SPLINE and 3D polylines are in the world's.)
        const bool polyline3d = e.type == "POLYLINE" && (int(e.number(70)) & (8 | 16 | 64)) != 0;
        const bool planar = e.type == "CIRCLE" || e.type == "ARC" || e.type == "LWPOLYLINE" || e.type == "INSERT" ||
                            (e.type == "POLYLINE" && !polyline3d);
        bool edgeOn = false;
        const Affine at = planar ? ocsOf(e, e.type == "LWPOLYLINE" ? 38 : 30, edgeOn).then(world) : world;
        if (edgeOn && e.type != "POLYLINE")
            continue;
        if (e.type == "LINE") {
            out.push_back(lineOf(at.apply(p10), at.apply(p11)));
        } else if (e.type == "CIRCLE") {
            const double r = e.number(40);
            if (at.uniform())
                out.push_back(circleOf(at.apply(p10), r * at.scale()));
            else
                out.push_back(throughOf(ellipsePoints(p10, r, r, 0, 0, 2 * kPi, at)));
        } else if (e.type == "ARC") {
            addArc(out, p10, e.number(40), e.number(50) * kPi / 180, e.number(51) * kPi / 180, at);
        } else if (e.type == "ELLIPSE") {
            const double mx = e.number(11), my = e.number(21), ratio = e.number(40, 1);
            const double rx = std::hypot(mx, my), rot = std::atan2(my, mx);
            double t0 = e.number(41, 0), t1 = e.number(42, 2 * kPi);
            const bool whole = std::abs(t1 - t0 - 2 * kPi) < 1e-9;
            if (whole && at.uniform()) {
                DrawingCurve c;
                c.kind = DrawingCurve::Kind::Ellipse;
                c.center = at.apply(p10);
                c.points = {at.apply({p10[0] + mx, p10[1] + my})};
                c.radius = rx * ratio * at.scale();
                out.push_back(std::move(c));
            } else {
                while (t1 <= t0)
                    t1 += 2 * kPi;
                out.push_back(throughOf(ellipsePoints(p10, rx, rx * ratio, rot, t0, t1 - t0, at)));
            }
        } else if (e.type == "LWPOLYLINE") {
            std::vector<Pt> pts;
            std::vector<double> bulges;
            for (const DxfPair& p : e.pairs) {
                if (p.code == 10) {
                    pts.push_back({std::atof(p.value.c_str()), 0});
                    bulges.push_back(0);
                } else if (p.code == 20 && !pts.empty()) {
                    pts.back()[1] = std::atof(p.value.c_str());
                } else if (p.code == 42 && !bulges.empty()) {
                    bulges.back() = std::atof(p.value.c_str());
                }
            }
            const bool closed = (int(e.number(70)) & 1) != 0;
            for (size_t k = 0; k + 1 < pts.size(); ++k)
                addBulge(out, pts[k], pts[k + 1], bulges[k], at);
            if (closed && pts.size() > 2)
                addBulge(out, pts.back(), pts.front(), bulges.back(), at);
        } else if (e.type == "POLYLINE") {
            std::vector<Pt> pts;
            std::vector<double> bulges;
            size_t k = i + 1;
            for (; k < entities.size() && entities[k].type == "VERTEX"; ++k) {
                pts.push_back({entities[k].number(10), entities[k].number(20)});
                bulges.push_back(entities[k].number(42));
            }
            const bool closed = (int(e.number(70)) & 1) != 0;
            for (size_t m = 0; !edgeOn && m + 1 < pts.size(); ++m)
                addBulge(out, pts[m], pts[m + 1], bulges[m], at);
            if (!edgeOn && closed && pts.size() > 2)
                addBulge(out, pts.back(), pts.front(), bulges.back(), at);
            i = k;   // (past the vertices; SEQEND is passed over)
            if (i < entities.size() && entities[i].type != "SEQEND")
                --i;
        } else if (e.type == "SPLINE") {
            const int degree = int(e.number(71, 3));
            std::vector<double> knots, weights;
            std::vector<Pt> ctrl, fit;
            for (const DxfPair& p : e.pairs) {
                if (p.code == 40)
                    knots.push_back(std::atof(p.value.c_str()));
                else if (p.code == 41)
                    weights.push_back(std::atof(p.value.c_str()));
                else if (p.code == 10)
                    ctrl.push_back({std::atof(p.value.c_str()), 0});
                else if (p.code == 20 && !ctrl.empty())
                    ctrl.back()[1] = std::atof(p.value.c_str());
                else if (p.code == 11)
                    fit.push_back({std::atof(p.value.c_str()), 0});
                else if (p.code == 21 && !fit.empty())
                    fit.back()[1] = std::atof(p.value.c_str());
            }
            std::vector<Pt> through;
            if (!fit.empty()) {
                through = fit;
            } else if (ctrl.size() >= 2 && int(knots.size()) == int(ctrl.size()) + degree + 1 && degree >= 1) {
                const double t0 = knots[size_t(degree)], t1 = knots[knots.size() - size_t(degree) - 1];
                const int n = std::max(16, int(ctrl.size()) * 6);
                for (int s = 0; s <= n; ++s)
                    through.push_back(bsplineAt(ctrl, weights.size() == ctrl.size() ? weights : std::vector<double>{}, knots, degree, t0 + (t1 - t0) * s / n));
            } else {
                through = ctrl;
            }
            for (Pt& p : through)
                p = at.apply(p);
            if (through.size() >= 2)
                out.push_back(throughOf(std::move(through)));
        } else if (e.type == "INSERT") {
            const auto b = blocks.find(e.text(2));
            if (b == blocks.end())
                continue;
            const double sx = e.number(41, 1), sy = e.number(42, 1), rot = e.number(50) * kPi / 180;
            Affine place;
            place.a = sx * std::cos(rot);
            place.b = sx * std::sin(rot);
            place.c = -sy * std::sin(rot);
            place.d = sy * std::cos(rot);
            place.e = p10[0];
            place.f = p10[1];
            // (Placed in the INSERT's own coordinate system: `at` has it.)
            dxfEntities(b->second, blocks, place.then(at), out, depth + 1, layer);
            continue;   // (its curves have their layers)
        }
        for (size_t k = before; k < out.size(); ++k)
            out[k].layer = layer;
    }
}

std::vector<DrawingCurve> readDxf(const fs::path& path)
{
    const std::vector<DxfPair> pairs = dxfPairs(path);
    double unit = 1;
    std::vector<DxfEntity> entities;
    std::map<std::string, std::vector<DxfEntity>> blocks;
    std::string section;
    std::vector<DxfEntity>* into = nullptr;
    std::vector<DxfEntity> pendingBlock;
    std::string blockName;
    bool inBlock = false;
    for (size_t i = 0; i < pairs.size(); ++i) {
        const DxfPair& p = pairs[i];
        if (p.code == 0 && p.value == "SECTION" && i + 1 < pairs.size()) {
            section = pairs[i + 1].value;
            continue;
        }
        if (p.code == 0 && p.value == "ENDSEC") {
            section.clear();
            continue;
        }
        if (section == "HEADER" && p.code == 9 && p.value == "$INSUNITS" && i + 1 < pairs.size()) {
            switch (std::atoi(pairs[i + 1].value.c_str())) {
            case 1: unit = 25.4; break;
            case 2: unit = 304.8; break;
            case 5: unit = 10; break;
            case 6: unit = 1000; break;
            case 8: unit = 25.4e-6; break;
            case 9: unit = 0.0254; break;
            case 13: unit = 1e-3; break;
            case 14: unit = 100; break;
            default: break;   // (4 is millimetres; 0 says nothing, and millimetres is the likely answer)
            }
            continue;
        }
        if (section != "ENTITIES" && section != "BLOCKS")
            continue;
        if (p.code != 0)
            continue;
        if (p.value == "BLOCK") {
            inBlock = true;
            pendingBlock.clear();
            blockName.clear();
            for (size_t k = i + 1; k < pairs.size() && pairs[k].code != 0; ++k)
                if (pairs[k].code == 2)
                    blockName = pairs[k].value;
            continue;
        }
        if (p.value == "ENDBLK") {
            blocks[blockName] = pendingBlock;
            inBlock = false;
            continue;
        }
        into = inBlock ? &pendingBlock : &entities;
        DxfEntity e;
        e.type = p.value;
        for (size_t k = i + 1; k < pairs.size() && pairs[k].code != 0; ++k)
            e.pairs.push_back(pairs[k]);
        into->push_back(std::move(e));
    }
    Affine at;
    at.a = at.d = unit;
    std::vector<DrawingCurve> out;
    dxfEntities(entities, blocks, at, out, 0, std::string());
    if (out.empty())
        throw ExchangeError(path.filename().string() + " holds no curves this can read");
    return out;
}

// ---- SVG --------------------------------------------------------------------------------------

std::string attr(const std::string& tag, const char* name)
{
    const std::string key = name;
    for (size_t pos = tag.find(key); pos != std::string::npos; pos = tag.find(key, pos + 1)) {
        if (pos > 0 && (std::isalnum(static_cast<unsigned char>(tag[pos - 1])) || tag[pos - 1] == '-' || tag[pos - 1] == ':'))
            continue;
        size_t i = pos + key.size();
        while (i < tag.size() && std::isspace(static_cast<unsigned char>(tag[i])))
            ++i;
        if (i >= tag.size() || tag[i] != '=')
            continue;
        ++i;
        while (i < tag.size() && std::isspace(static_cast<unsigned char>(tag[i])))
            ++i;
        if (i >= tag.size() || (tag[i] != '"' && tag[i] != '\''))
            continue;
        const char q = tag[i];
        const size_t end = tag.find(q, i + 1);
        if (end == std::string::npos)
            return {};
        return tag.substr(i + 1, end - i - 1);
    }
    return {};
}

// A length with its unit, in px (SVG's user unit): 1 in = 96 px.
double svgLength(const std::string& s)
{
    if (s.empty())
        return 0;
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    std::string u(end);
    if (u == "mm") return v * 96 / 25.4;
    if (u == "cm") return v * 96 / 2.54;
    if (u == "in") return v * 96;
    if (u == "pt") return v * 96 / 72;
    if (u == "pc") return v * 16;
    return v;
}

Affine svgTransform(const std::string& text)
{
    Affine total;
    static const std::regex fn(R"(([a-zA-Z]+)\s*\(([^)]*)\))");
    for (std::sregex_iterator it(text.begin(), text.end(), fn), end; it != end; ++it) {
        const std::string name = (*it)[1];
        std::vector<double> v;
        std::string args = (*it)[2];
        std::replace(args.begin(), args.end(), ',', ' ');
        std::istringstream in(args);
        double x;
        while (in >> x)
            v.push_back(x);
        Affine m;
        if (name == "translate" && !v.empty()) {
            m.e = v[0];
            m.f = v.size() > 1 ? v[1] : 0;
        } else if (name == "scale" && !v.empty()) {
            m.a = v[0];
            m.d = v.size() > 1 ? v[1] : v[0];
        } else if (name == "rotate" && !v.empty()) {
            const double t = v[0] * kPi / 180, c = std::cos(t), s = std::sin(t);
            m.a = c, m.b = s, m.c = -s, m.d = c;
            if (v.size() > 2) {
                m.e = v[1] - c * v[1] + s * v[2];
                m.f = v[2] - s * v[1] - c * v[2];
            }
        } else if (name == "matrix" && v.size() == 6) {
            m = {v[0], v[1], v[2], v[3], v[4], v[5]};
        } else if (name == "skewX" && !v.empty()) {
            m.c = std::tan(v[0] * kPi / 180);
        } else if (name == "skewY" && !v.empty()) {
            m.b = std::tan(v[0] * kPi / 180);
        }
        // In the attribute, the leftmost applies last.
        total = m.then(total);
    }
    return total;
}

// SVG's path mini-language.
void svgPath(const std::string& d, const Affine& at, std::vector<DrawingCurve>& out)
{
    size_t i = 0;
    auto skip = [&] {
        while (i < d.size() && (std::isspace(static_cast<unsigned char>(d[i])) || d[i] == ','))
            ++i;
    };
    auto hasNumber = [&] {
        skip();
        return i < d.size() && (std::isdigit(static_cast<unsigned char>(d[i])) || d[i] == '-' || d[i] == '+' || d[i] == '.');
    };
    auto number = [&] {
        skip();
        char* end = nullptr;
        const double v = std::strtod(d.c_str() + i, &end);
        if (end == d.c_str() + i)
            throw ExchangeError("an SVG path that doesn't read");
        i = size_t(end - d.c_str());
        return v;
    };
    auto flag = [&] {
        skip();
        if (i < d.size() && (d[i] == '0' || d[i] == '1'))
            return d[i++] == '1';
        throw ExchangeError("an SVG arc that doesn't read");
    };
    Pt cur{0, 0}, start{0, 0}, lastCtrl{0, 0};
    char prev = 0, cmd = 0;
    auto lineTo = [&](Pt p) {
        if (std::hypot(p[0] - cur[0], p[1] - cur[1]) > 1e-12)
            out.push_back(lineOf(at.apply(cur), at.apply(p)));
        cur = p;
    };
    while (true) {
        skip();
        if (i >= d.size())
            break;
        if (std::isalpha(static_cast<unsigned char>(d[i])))
            cmd = d[i++];
        else if (!cmd)
            throw ExchangeError("an SVG path that doesn't read");
        const bool rel = std::islower(static_cast<unsigned char>(cmd)) != 0;
        const char c = char(std::toupper(static_cast<unsigned char>(cmd)));
        auto P = [&] {
            const double x = number(), y = number();
            return rel ? Pt{cur[0] + x, cur[1] + y} : Pt{x, y};
        };
        switch (c) {
        case 'M':
            cur = P();
            start = cur;
            cmd = rel ? 'l' : 'L';
            break;
        case 'L':
            lineTo(P());
            break;
        case 'H': {
            const double x = number();
            lineTo({rel ? cur[0] + x : x, cur[1]});
            break;
        }
        case 'V': {
            const double y = number();
            lineTo({cur[0], rel ? cur[1] + y : y});
            break;
        }
        case 'Z':
            lineTo(start);
            break;
        case 'C': case 'S': {
            Pt c1;
            if (c == 'S')
                c1 = (prev == 'C' || prev == 'S') ? Pt{2 * cur[0] - lastCtrl[0], 2 * cur[1] - lastCtrl[1]} : cur;
            else
                c1 = P();
            const Pt c2 = P(), e = P();
            out.push_back(bezierOf(at.apply(cur), at.apply(c1), at.apply(c2), at.apply(e)));
            lastCtrl = c2;
            cur = e;
            break;
        }
        case 'Q': case 'T': {
            Pt q;
            if (c == 'T')
                q = (prev == 'Q' || prev == 'T') ? Pt{2 * cur[0] - lastCtrl[0], 2 * cur[1] - lastCtrl[1]} : cur;
            else
                q = P();
            const Pt e = P();
            const Pt c1{cur[0] + (q[0] - cur[0]) * 2 / 3, cur[1] + (q[1] - cur[1]) * 2 / 3};
            const Pt c2{e[0] + (q[0] - e[0]) * 2 / 3, e[1] + (q[1] - e[1]) * 2 / 3};
            out.push_back(bezierOf(at.apply(cur), at.apply(c1), at.apply(c2), at.apply(e)));
            lastCtrl = q;
            cur = e;
            break;
        }
        case 'A': {
            double rx = std::abs(number()), ry = std::abs(number());
            const double rot = number() * kPi / 180;
            const bool large = flag(), sweep = flag();
            const Pt e = P();
            if (rx < 1e-12 || ry < 1e-12) {
                lineTo(e);
                break;
            }
            const double cs = std::cos(rot), sn = std::sin(rot);
            const double dx = (cur[0] - e[0]) / 2, dy = (cur[1] - e[1]) / 2;
            const double x1 = cs * dx + sn * dy, y1 = -sn * dx + cs * dy;
            const double lambda = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
            if (lambda > 1) {
                rx *= std::sqrt(lambda);
                ry *= std::sqrt(lambda);
            }
            const double num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1;
            const double den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
            double k = den > 0 ? std::sqrt(std::max(0.0, num / den)) : 0;
            if (large == sweep)
                k = -k;
            const double cx1 = k * rx * y1 / ry, cy1 = -k * ry * x1 / rx;
            const Pt center{cs * cx1 - sn * cy1 + (cur[0] + e[0]) / 2, sn * cx1 + cs * cy1 + (cur[1] + e[1]) / 2};
            const double t0 = std::atan2((y1 - cy1) / ry, (x1 - cx1) / rx);
            double dt = std::atan2((-y1 - cy1) / ry, (-x1 - cx1) / rx) - t0;
            if (sweep && dt < 0)
                dt += 2 * kPi;
            else if (!sweep && dt > 0)
                dt -= 2 * kPi;
            if (std::abs(rx - ry) < 1e-9 * rx) {
                if (dt > 0)
                    addArc(out, center, rx, t0, t0 + dt, at);
                else
                    addArc(out, center, rx, t0 + dt, t0, at);
            } else {
                out.push_back(throughOf(ellipsePoints(center, rx, ry, rot, t0, dt, at)));
            }
            cur = e;
            break;
        }
        default:
            throw ExchangeError(std::string("an SVG path with an unknown command '") + cmd + "'");
        }
        prev = c;
        if (c == 'Z')
            cmd = 0;
        if (cmd && !hasNumber() && i < d.size() && !std::isalpha(static_cast<unsigned char>(d[i])))
            throw ExchangeError("an SVG path that doesn't read");
    }
}

std::vector<DrawingCurve> readSvg(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw ExchangeError("can't open " + path.string());
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    if (text.find("<svg") == std::string::npos)
        throw ExchangeError(path.filename().string() + " isn't an SVG file");

    std::vector<DrawingCurve> out;
    std::vector<Affine> stack{Affine{}};
    std::vector<bool> hidden{false};
    Affine root;
    root.d = -1;   // SVG's y runs down; a sketch's up
    root.a = root.d = 1;
    bool haveRoot = false;
    size_t pos = 0;
    while ((pos = text.find('<', pos)) != std::string::npos) {
        if (text.compare(pos, 4, "<!--") == 0) {
            const size_t end = text.find("-->", pos);
            if (end == std::string::npos)
                break;
            pos = end + 3;
            continue;
        }
        const size_t end = text.find('>', pos);
        if (end == std::string::npos)
            break;
        std::string tag = text.substr(pos + 1, end - pos - 1);
        pos = end + 1;
        if (tag.empty() || tag[0] == '?' || tag[0] == '!')
            continue;
        if (tag[0] == '/') {
            const std::string name = tag.substr(1);
            if (name.rfind("g", 0) == 0 || name.rfind("defs", 0) == 0 || name.rfind("symbol", 0) == 0 || name.rfind("clipPath", 0) == 0 || name.rfind("mask", 0) == 0) {
                if (stack.size() > 1) {
                    stack.pop_back();
                    hidden.pop_back();
                }
            }
            continue;
        }
        const bool selfClosed = !tag.empty() && tag.back() == '/';
        size_t nameEnd = 0;
        while (nameEnd < tag.size() && !std::isspace(static_cast<unsigned char>(tag[nameEnd])) && tag[nameEnd] != '/')
            ++nameEnd;
        const std::string name = tag.substr(0, nameEnd);
        if (name == "svg" && !haveRoot) {
            haveRoot = true;
            // Its size in px, and how its viewBox maps onto that.
            double scaleX = 1, scaleY = 1, ox = 0, oy = 0, height = svgLength(attr(tag, "height"));
            const std::string box = attr(tag, "viewBox");
            if (!box.empty()) {
                std::string b = box;
                std::replace(b.begin(), b.end(), ',', ' ');
                std::istringstream is(b);
                double vx, vy, vw, vh;
                if (is >> vx >> vy >> vw >> vh && vw > 0 && vh > 0) {
                    const double width = svgLength(attr(tag, "width"));
                    scaleX = width > 0 ? width / vw : 1;
                    scaleY = height > 0 ? height / vh : scaleX;
                    ox = -vx * scaleX;
                    oy = -vy * scaleY;
                    if (height <= 0)
                        height = vh;
                }
            }
            const double mm = 25.4 / 96;
            root = Affine{scaleX * mm, 0, 0, -scaleY * mm, ox * mm, (height - oy) * mm};
            continue;
        }
        const bool container = name == "g" || name == "defs" || name == "symbol" || name == "clipPath" || name == "mask";
        const Affine local = svgTransform(attr(tag, "transform"));
        if (container) {
            if (!selfClosed) {
                stack.push_back(local.then(stack.back()));
                hidden.push_back(hidden.back() || name != "g" || attr(tag, "display") == "none");
            }
            continue;
        }
        if (hidden.back() || attr(tag, "display") == "none")
            continue;
        const Affine at = local.then(stack.back()).then(root);
        const auto num = [&](const char* k) { return svgLength(attr(tag, k)); };
        if (name == "path") {
            svgPath(attr(tag, "d"), at, out);
        } else if (name == "line") {
            out.push_back(lineOf(at.apply({num("x1"), num("y1")}), at.apply({num("x2"), num("y2")})));
        } else if (name == "rect") {
            const double x = num("x"), y = num("y"), w = num("width"), h = num("height");
            double rx = num("rx"), ry = num("ry");
            if (rx > 0 && ry <= 0) ry = rx;
            if (ry > 0 && rx <= 0) rx = ry;
            rx = std::min(rx, w / 2);
            ry = std::min(ry, h / 2);
            if (rx > 0) {
                std::ostringstream p;
                p << "M" << x + rx << " " << y << "H" << x + w - rx << "A" << rx << " " << ry << " 0 0 1 " << x + w << " " << y + ry << "V" << y + h - ry << "A" << rx
                  << " " << ry << " 0 0 1 " << x + w - rx << " " << y + h << "H" << x + rx << "A" << rx << " " << ry << " 0 0 1 " << x << " " << y + h - ry << "V" << y + ry
                  << "A" << rx << " " << ry << " 0 0 1 " << x + rx << " " << y << "Z";
                svgPath(p.str(), at, out);
            } else {
                const Pt a = at.apply({x, y}), b = at.apply({x + w, y}), c = at.apply({x + w, y + h}), d = at.apply({x, y + h});
                out.push_back(lineOf(a, b));
                out.push_back(lineOf(b, c));
                out.push_back(lineOf(c, d));
                out.push_back(lineOf(d, a));
            }
        } else if (name == "circle") {
            const Pt c{num("cx"), num("cy")};
            const double r = num("r");
            if (at.uniform())
                out.push_back(circleOf(at.apply(c), r * at.scale()));
            else
                out.push_back(throughOf(ellipsePoints(c, r, r, 0, 0, 2 * kPi, at)));
        } else if (name == "ellipse") {
            const Pt c{num("cx"), num("cy")};
            const double rx = num("rx"), ry = num("ry");
            if (at.uniform() && rx > 0 && ry > 0) {
                DrawingCurve e;
                e.kind = DrawingCurve::Kind::Ellipse;
                e.center = at.apply(c);
                e.points = {at.apply(rx >= ry ? Pt{c[0] + rx, c[1]} : Pt{c[0], c[1] + ry})};
                e.radius = std::min(rx, ry) * at.scale();
                out.push_back(std::move(e));
            } else {
                out.push_back(throughOf(ellipsePoints(c, rx, ry, 0, 0, 2 * kPi, at)));
            }
        } else if (name == "polyline" || name == "polygon") {
            std::string points = attr(tag, "points");
            std::replace(points.begin(), points.end(), ',', ' ');
            std::istringstream is(points);
            std::vector<Pt> pts;
            double x, y;
            while (is >> x >> y)
                pts.push_back(at.apply({x, y}));
            for (size_t k = 0; k + 1 < pts.size(); ++k)
                out.push_back(lineOf(pts[k], pts[k + 1]));
            if (name == "polygon" && pts.size() > 2)
                out.push_back(lineOf(pts.back(), pts.front()));
        }
    }
    if (out.empty())
        throw ExchangeError(path.filename().string() + " holds no curves this can read");
    return out;
}

// ---- Writing ----------------------------------------------------------------------------------

struct OutCurve {
    enum class Kind { Line, Arc, Circle, Polyline } kind = Kind::Line;
    std::vector<Pt> points;
    Pt center{};
    double radius = 0, a0 = 0, a1 = 0;   // degrees, counter-clockwise from a0 to a1
};

std::vector<OutCurve> outCurves(const SketchGeometry& sk)
{
    std::vector<OutCurve> out;
    const gp_Ax3& f = sk.frame;
    auto toSketch = [&](const gp_Pnt& p) {
        const gp_Vec v(f.Location(), p);
        return Pt{v.Dot(gp_Vec(f.XDirection())), v.Dot(gp_Vec(f.YDirection()))};
    };
    for (const TopoDS_Edge& e : sk.edges) {
        BRepAdaptor_Curve c(e);
        OutCurve o;
        const double t0 = c.FirstParameter(), t1 = c.LastParameter();
        if (c.GetType() == GeomAbs_Line) {
            o.kind = OutCurve::Kind::Line;
            o.points = {toSketch(c.Value(t0)), toSketch(c.Value(t1))};
        } else if (c.GetType() == GeomAbs_Circle) {
            const gp_Circ circ = c.Circle();
            o.center = toSketch(circ.Location());
            o.radius = circ.Radius();
            if (std::abs(t1 - t0 - 2 * kPi) < 1e-9) {
                o.kind = OutCurve::Kind::Circle;
            } else {
                o.kind = OutCurve::Kind::Arc;
                Pt a = toSketch(c.Value(t0)), b = toSketch(c.Value(t1));
                // Which way it runs in the sketch: the arc's middle tells, whatever the edge's orientation.
                const Pt m = toSketch(c.Value((t0 + t1) / 2));
                const double cross = (m[0] - a[0]) * (b[1] - a[1]) - (m[1] - a[1]) * (b[0] - a[0]);
                if (cross > 0)   // the middle lies to the right of a -> b: it runs clockwise from a
                    std::swap(a, b);
                o.a0 = std::atan2(a[1] - o.center[1], a[0] - o.center[0]) * 180 / kPi;
                o.a1 = std::atan2(b[1] - o.center[1], b[0] - o.center[0]) * 180 / kPi;
            }
        } else {
            o.kind = OutCurve::Kind::Polyline;
            GCPnts_TangentialDeflection d(c, 0.1, 0.005);
            for (int i = 1; i <= d.NbPoints(); ++i)
                o.points.push_back(toSketch(d.Value(i)));
        }
        out.push_back(std::move(o));
    }
    return out;
}

void writeDxf(const fs::path& path, const std::vector<OutCurve>& curves)
{
    std::ofstream f(path);
    if (!f)
        throw ExchangeError("can't write " + path.string());
    f.precision(12);
    f << "0\nSECTION\n2\nHEADER\n9\n$INSUNITS\n70\n4\n0\nENDSEC\n0\nSECTION\n2\nENTITIES\n";
    const auto head = [&](const char* type) { f << "0\n" << type << "\n8\n0\n"; };
    for (const OutCurve& c : curves) {
        switch (c.kind) {
        case OutCurve::Kind::Line:
            head("LINE");
            f << "10\n" << c.points[0][0] << "\n20\n" << c.points[0][1] << "\n30\n0\n11\n" << c.points[1][0] << "\n21\n" << c.points[1][1] << "\n31\n0\n";
            break;
        case OutCurve::Kind::Circle:
            head("CIRCLE");
            f << "10\n" << c.center[0] << "\n20\n" << c.center[1] << "\n30\n0\n40\n" << c.radius << "\n";
            break;
        case OutCurve::Kind::Arc:
            head("ARC");
            f << "10\n" << c.center[0] << "\n20\n" << c.center[1] << "\n30\n0\n40\n" << c.radius << "\n50\n" << c.a0 << "\n51\n" << c.a1 << "\n";
            break;
        case OutCurve::Kind::Polyline:
            head("POLYLINE");
            f << "66\n1\n70\n0\n";
            for (const Pt& p : c.points) {
                head("VERTEX");
                f << "10\n" << p[0] << "\n20\n" << p[1] << "\n30\n0\n";
            }
            head("SEQEND");
            break;
        }
    }
    f << "0\nENDSEC\n0\nEOF\n";
    if (!f)
        throw ExchangeError("writing " + path.string() + " failed");
}

void writeSvg(const fs::path& path, const std::vector<OutCurve>& curves)
{
    double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    auto grow = [&](double x, double y) {
        lo[0] = std::min(lo[0], x);
        lo[1] = std::min(lo[1], y);
        hi[0] = std::max(hi[0], x);
        hi[1] = std::max(hi[1], y);
    };
    for (const OutCurve& c : curves) {
        for (const Pt& p : c.points)
            grow(p[0], p[1]);
        if (c.kind == OutCurve::Kind::Circle || c.kind == OutCurve::Kind::Arc) {
            grow(c.center[0] - c.radius, c.center[1] - c.radius);
            grow(c.center[0] + c.radius, c.center[1] + c.radius);
        }
    }
    if (curves.empty())
        lo[0] = lo[1] = hi[0] = hi[1] = 0;
    const double margin = 1, w = hi[0] - lo[0] + 2 * margin, h = hi[1] - lo[1] + 2 * margin;
    auto X = [&](double x) { return x - lo[0] + margin; };
    auto Y = [&](double y) { return hi[1] - y + margin; };
    std::ofstream f(path);
    if (!f)
        throw ExchangeError("can't write " + path.string());
    f.precision(12);
    f << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << w << "mm\" height=\"" << h << "mm\" viewBox=\"0 0 " << w << " " << h
      << "\">\n<g fill=\"none\" stroke=\"black\" stroke-width=\"0.1\">\n";
    for (const OutCurve& c : curves) {
        switch (c.kind) {
        case OutCurve::Kind::Line:
            f << "<line x1=\"" << X(c.points[0][0]) << "\" y1=\"" << Y(c.points[0][1]) << "\" x2=\"" << X(c.points[1][0]) << "\" y2=\"" << Y(c.points[1][1]) << "\"/>\n";
            break;
        case OutCurve::Kind::Circle:
            f << "<circle cx=\"" << X(c.center[0]) << "\" cy=\"" << Y(c.center[1]) << "\" r=\"" << c.radius << "\"/>\n";
            break;
        case OutCurve::Kind::Arc: {
            const double a0 = c.a0 * kPi / 180, a1 = c.a1 * kPi / 180;
            double sweep = c.a1 - c.a0;
            while (sweep <= 0)
                sweep += 360;
            // (Y is flipped, so counter-clockwise in the sketch is sweep-flag 0.)
            f << "<path d=\"M" << X(c.center[0] + c.radius * std::cos(a0)) << " " << Y(c.center[1] + c.radius * std::sin(a0)) << "A" << c.radius << " " << c.radius << " 0 "
              << (sweep > 180 ? 1 : 0) << " 0 " << X(c.center[0] + c.radius * std::cos(a1)) << " " << Y(c.center[1] + c.radius * std::sin(a1)) << "\"/>\n";
            break;
        }
        case OutCurve::Kind::Polyline:
            f << "<polyline points=\"";
            for (const Pt& p : c.points)
                f << X(p[0]) << "," << Y(p[1]) << " ";
            f << "\"/>\n";
            break;
        }
    }
    f << "</g>\n</svg>\n";
    if (!f)
        throw ExchangeError("writing " + path.string() + " failed");
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

} // namespace

std::vector<DrawingCurve> readDrawing(const fs::path& path)
{
    if (!fs::exists(path))
        throw ExchangeError("no file " + path.string());
    const std::string ext = lower(path.extension().string());
    if (ext == ".dxf")
        return readDxf(path);
    if (ext == ".svg")
        return readSvg(path);
    throw ExchangeError("can't read " + ext + " drawings (DXF and SVG only)");
}

Json drawingAdd(const std::vector<DrawingCurve>& curves, double scale, const Pt& at)
{
    // Ends that meet are one point, so what the file drew joined is joined here.
    double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    auto move = [&](const Pt& p) { return Pt{p[0] * scale + at[0], p[1] * scale + at[1]}; };
    for (const DrawingCurve& c : curves)
        for (const Pt& p : c.points) {
            const Pt q = move(p);
            for (int k = 0; k < 2; ++k) {
                lo[k] = std::min(lo[k], q[size_t(k)]);
                hi[k] = std::max(hi[k], q[size_t(k)]);
            }
        }
    const double size = std::max({hi[0] - lo[0], hi[1] - lo[1], 1.0});
    const double cell = size * 1e-7;
    std::map<std::pair<long long, long long>, std::string> ids;
    Json points = Json::object(), out = Json::array();
    int n = 0;
    auto point = [&](const Pt& raw) {
        const Pt p = move(raw);
        const std::pair<long long, long long> key{std::llround(p[0] / cell), std::llround(p[1] / cell)};
        auto it = ids.find(key);
        if (it != ids.end())
            return it->second;
        const std::string id = "$p" + std::to_string(++n);
        ids[key] = id;
        points[id] = Json::array({p[0], p[1]});
        return id;
    };
    auto fresh = [&](const Pt& raw) {   // (a centre, a control point: its own, even if another lands there)
        const Pt p = move(raw);
        const std::string id = "$p" + std::to_string(++n);
        points[id] = Json::array({p[0], p[1]});
        return id;
    };
    int k = 0;
    for (const DrawingCurve& c : curves) {
        const std::string cid = "$c" + std::to_string(++k);
        switch (c.kind) {
        case DrawingCurve::Kind::Line: {
            const std::string a = point(c.points[0]), b = point(c.points[1]);
            if (a != b)
                out.push_back({{"id", cid}, {"type", "line"}, {"p0", a}, {"p1", b}});
            break;
        }
        case DrawingCurve::Kind::Arc:
            out.push_back({{"id", cid}, {"type", "arc"}, {"center", fresh(c.center)}, {"start", point(c.points[0])}, {"end", point(c.points[1])}});
            break;
        case DrawingCurve::Kind::Circle:
            out.push_back({{"id", cid}, {"type", "circle"}, {"center", fresh(c.center)}, {"radius", c.radius * scale}});
            break;
        case DrawingCurve::Kind::Ellipse:
            out.push_back({{"id", cid}, {"type", "ellipse"}, {"center", fresh(c.center)}, {"major", fresh(c.points[0])}, {"minor", c.radius * scale}});
            break;
        case DrawingCurve::Kind::Bezier:
            out.push_back({{"id", cid}, {"type", "spline"},
                           {"points", Json::array({point(c.points[0]), fresh(c.points[1]), fresh(c.points[2]), point(c.points[3])})}});
            break;
        case DrawingCurve::Kind::Through: {
            Json pts = Json::array();
            for (size_t i = 0; i < c.points.size(); ++i)
                pts.push_back(i == 0 || i + 1 == c.points.size() ? point(c.points[i]) : fresh(c.points[i]));
            out.push_back({{"id", cid}, {"type", "fit_spline"}, {"points", pts}});
            break;
        }
        }
        if (!out.empty() && out.back().value("id", std::string()) == cid) {
            if (!c.layer.empty())
                out.back()["layer"] = c.layer;
            if (c.construction)
                out.back()["construction"] = true;
        }
    }
    return {{"points", points}, {"curves", out}};
}

std::vector<std::string> drawingLayers(const std::vector<DrawingCurve>& curves)
{
    std::vector<std::string> out;
    for (const DrawingCurve& c : curves)
        if (std::find(out.begin(), out.end(), c.layer) == out.end())
            out.push_back(c.layer);
    return out;
}

std::vector<DrawingCurve> filterLayers(std::vector<DrawingCurve> curves, const std::vector<std::string>& only,
                                       const std::vector<std::string>& skip, const std::vector<std::string>& construction)
{
    const auto in = [](const std::vector<std::string>& names, const std::string& layer) {
        const std::string l = lower(layer);
        return std::any_of(names.begin(), names.end(), [&](const std::string& n) { return lower(n) == l; });
    };
    const std::vector<std::string> there = drawingLayers(curves);
    std::vector<DrawingCurve> kept;
    for (DrawingCurve& c : curves) {
        if ((!only.empty() && !in(only, c.layer)) || in(skip, c.layer))
            continue;
        if (in(construction, c.layer))
            c.construction = true;
        kept.push_back(std::move(c));
    }
    if (kept.empty()) {
        std::string names;
        for (const std::string& l : there)
            names += (names.empty() ? "" : ", ") + (l.empty() ? std::string("(none)") : l);
        throw ExchangeError("no curves on those layers (the drawing's layers: " + names + ")");
    }
    return kept;
}

void writeDrawing(const fs::path& path, const SketchGeometry& sketch)
{
    const std::string ext = lower(path.extension().string());
    fs::path tmp = path;
    tmp.replace_filename(path.stem().string() + ".tmp" + path.extension().string());
    const auto curves = outCurves(sketch);
    if (ext == ".dxf")
        writeDxf(tmp, curves);
    else if (ext == ".svg")
        writeSvg(tmp, curves);
    else
        throw ExchangeError("can't write " + ext + " drawings (DXF and SVG only)");
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        throw ExchangeError("can't replace " + path.string());
    }
}

} // namespace cc::doc
