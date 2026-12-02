// Design-for-manufacture checks on a sheet metal part (d.sheet_check, Inspect > Sheet Metal Check). Done on the flat pattern,
// where every rule is a distance in the plane: the part's cut outline (what goes right through: flatOutline) as polygons,
// each bend a centre line with its flat zone either side. What's found is mapped back onto the part as it is (folded: through
// the flat stretch it lies on) to say where, and which faces and edges to show.
//
// limits {rule: [a, b, c]}: the rule's limit is a T + b R + c (T the sheet's thickness, R the bend's inside radius: the rule's
// for rules that aren't about a bend). A rule left out isn't checked. Rules:
//   hole_diameter  a round hole's diameter                         slot_width   a hole's narrowest width (not round)
//   tab_width      the material's width between parts of the outline (a tab, a neck)
//   hole_edge      a hole's edge to the outline                    hole_hole    hole edge to hole edge
//   hole_bend      a hole's edge to the nearer line where a bend starts (its flat zone's edge: the tangent line)
//   flange_length  a flange's length past a bend, outside (the straight past the bend plus (R + T) tan(angle / 2))
//   relief_width / relief_depth: the notch where a bend ends against material that carries on (none: a tear), its width
//                  along the bend and how far past the bend's tangent line it goes
//   ear_web        a hole in an ear: more than half its rim nearer the outline than this
// Each finding: {"rule", "message", "value", "limit", "severity": "warning" | "error" (overlapping, none at all), "at": [x, y,
// z] (on the part), "flat_at": [u, v] (on the flat, as the DXF has it), "faces", "edges" (topology indices on the part)}.

#include "Common.h"

#include "cc/doc/Definition.h"
#include "cc/doc/SheetMetal.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GCPnts_TangentialDeflection.hxx>
#include <ShapeFix_Face.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iomanip>
#include <limits>
#include <sstream>

namespace cc::doc {

const std::vector<SheetCheckRule>& sheetCheckRules()
{
    // (Python's SHEET_CHECK_RULES says the same: tests/python/test_sheet_check.py holds them together.)
    static const std::vector<SheetCheckRule> rules = {
        {"hole_diameter", "t", "a round hole's diameter, at least"},
        {"slot_width", "t", "a cut-out's (not round) narrowest width, at least"},
        {"tab_width", "2*t", "the material's width between parts of the outline (a tab, a neck), at least"},
        {"hole_edge", "2*t", "a hole's edge to the part's edge, at least"},
        {"hole_hole", "2*t", "hole edge to hole edge, at least"},
        {"hole_bend", "2*t + r", "a hole's edge to where a bend starts (its tangent line, the flat zone's edge), at least"},
        {"flange_length", "4*t", "a flange's length past its bend, outside (straight + (r + t) tan(angle / 2)), at least"},
        {"relief_width", "t", "a bend relief's width (where a bend ends against material: none at all is an error), at least"},
        {"relief_depth", "t", "how far a bend relief goes past the bend's tangent line, at least"},
        {"ear_web", "2*t", "a hole in an ear: more than half its rim nearer the outline than this"},
    };
    return rules;
}

double sheetCheckLimit(const std::string& text, double t, double r)
{
    // + - * / ( ), numbers, t, r; "mm" after a number is the unit (nothing to do).
    size_t i = 0;
    const auto skip = [&] {
        while (i < text.size() && (std::isspace(static_cast<unsigned char>(text[i])) || text.compare(i, 2, "mm") == 0))
            i += text.compare(i, 2, "mm") == 0 ? 2 : 1;
    };
    std::function<double()> expr;
    const std::function<double()> factor = [&]() -> double {
        skip();
        if (i >= text.size())
            throw std::runtime_error("'" + text + "' ends too soon");
        const char c = text[i];
        if (c == '-') {
            ++i;
            return -factor();
        }
        if (c == '+') {
            ++i;
            return factor();
        }
        if (c == '(') {
            ++i;
            const double v = expr();
            skip();
            if (i >= text.size() || text[i] != ')')
                throw std::runtime_error("'" + text + "': a ( without its )");
            ++i;
            return v;
        }
        if (c == 't' || c == 'r') {
            ++i;
            return c == 't' ? t : r;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
            size_t used = 0;
            const double v = std::stod(text.substr(i), &used);
            i += used;
            return v;
        }
        throw std::runtime_error("'" + text + "' isn't an expression in t and r (or mm)");
    };
    const auto term = [&]() -> double {
        double v = factor();
        for (;;) {
            skip();
            if (i < text.size() && (text[i] == '*' || text[i] == '/')) {
                const char op = text[i++];
                const double w = factor();
                v = op == '*' ? v * w : v / w;
            } else {
                return v;
            }
        }
    };
    expr = [&]() -> double {
        double v = term();
        for (;;) {
            skip();
            if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
                const char op = text[i++];
                const double w = term();
                v = op == '+' ? v + w : v - w;
            } else {
                return v;
            }
        }
    };
    const double v = expr();
    skip();
    if (i != text.size())
        throw std::runtime_error("'" + text + "' isn't an expression in t and r (or mm)");
    return v;
}

Json sheetCheckLimits(const Definition& def)
{
    Json out = Json::object();
    for (const SheetCheckRule& r : sheetCheckRules())
        out[r.name] = r.fallback;
    for (const FeaturePtr& f : def.features)
        if (f && f->type == "sheet_rule" && !f->suppressed && f->data.contains("checks") && f->data["checks"].is_object())
            for (const auto& [k, v] : f->data["checks"].items())
                out[k] = v;
    for (auto it = out.begin(); it != out.end();)
        it = it.value().is_null() || (it.value().is_boolean() && !it.value().get<bool>()) ? out.erase(it) : std::next(it);
    return out;
}

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kInf = std::numeric_limits<double>::infinity();

struct P2 {
    double x = 0, y = 0;
};
P2 operator+(P2 a, P2 b) { return {a.x + b.x, a.y + b.y}; }
P2 operator-(P2 a, P2 b) { return {a.x - b.x, a.y - b.y}; }
P2 operator*(P2 a, double s) { return {a.x * s, a.y * s}; }
double dot(P2 a, P2 b) { return a.x * b.x + a.y * b.y; }
double cross(P2 a, P2 b) { return a.x * b.y - a.y * b.x; }
double norm(P2 a) { return std::hypot(a.x, a.y); }

double segDist(P2 p, P2 a, P2 b, P2* foot = nullptr)
{
    const P2 ab = b - a;
    const double l2 = dot(ab, ab);
    const double t = l2 > 0 ? std::clamp(dot(p - a, ab) / l2, 0.0, 1.0) : 0.0;
    const P2 f = a + ab * t;
    if (foot)
        *foot = f;
    return norm(p - f);
}

// A loop of the outline: outer ones counter-clockwise, holes clockwise, so the material is always on the left.
struct Loop {
    std::vector<P2> pts;
    bool outer = false;
    bool circle = false;
    P2 centre;
    double radius = 0;
    P2 lo{kInf, kInf}, hi{-kInf, -kInf};
    size_t face = 0;   // which profile face it bounds
    P2 at(size_t i) const { return pts[i % pts.size()]; }
};

double signedArea(const std::vector<P2>& p)
{
    double a = 0;
    for (size_t i = 0; i < p.size(); ++i)
        a += cross(p[i], p[(i + 1) % p.size()]);
    return a / 2;
}

bool inside(P2 p, const Loop& l)
{
    if (p.x < l.lo.x || p.x > l.hi.x || p.y < l.lo.y || p.y > l.hi.y)
        return false;
    bool in = false;
    for (size_t i = 0, j = l.pts.size() - 1; i < l.pts.size(); j = i++) {
        const P2 a = l.pts[i], b = l.pts[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
            in = !in;
    }
    return in;
}

double loopDist(P2 p, const Loop& l, P2* foot = nullptr)
{
    double best = kInf;
    for (size_t i = 0; i < l.pts.size(); ++i) {
        P2 f;
        const double d = segDist(p, l.at(i), l.at(i + 1), &f);
        if (d < best) {
            best = d;
            if (foot)
                *foot = f;
        }
    }
    return best;
}

// The nearest crossing of the ray p + t u (t > minT) with the loop; skip: a segment not to count (the one it leaves from).
double rayHit(P2 p, P2 u, const Loop& l, double minT = 1e-6, size_t skip = size_t(-1))
{
    double best = kInf;
    for (size_t i = 0; i < l.pts.size(); ++i) {
        if (i == skip)
            continue;
        const P2 a = l.at(i), b = l.at(i + 1), e = b - a;
        const double den = cross(u, e);
        if (std::abs(den) < 1e-14)
            continue;
        const P2 ap = a - p;
        const double t = cross(ap, e) / den, s = cross(ap, u) / den;
        if (t > minT && s >= -1e-9 && s <= 1 + 1e-9)
            best = std::min(best, t);
    }
    return best;
}

double loopsDist(const Loop& a, const Loop& b, P2* fa = nullptr, P2* fb = nullptr)
{
    // A round hole: from its centre, less its radius (exactly, not its polygon's).
    if (a.circle || b.circle) {
        const Loop& c = a.circle ? a : b;
        const Loop& o = a.circle ? b : a;
        P2 f;
        double d;
        if (o.circle) {
            const P2 u = o.centre - c.centre;
            const double n = norm(u);
            d = n - c.radius - o.radius;
            f = n > 0 ? c.centre + u * ((n - o.radius) / n) : o.centre;
        } else {
            d = loopDist(c.centre, o, &f) - c.radius;
        }
        const P2 u = f - c.centre;
        const double n = norm(u);
        const P2 onC = n > 0 ? c.centre + u * (c.radius / n) : c.centre;
        if (fa)
            *fa = a.circle ? onC : f;
        if (fb)
            *fb = a.circle ? f : onC;
        return d;
    }
    double best = kInf;
    for (const P2& p : a.pts) {
        P2 f;
        const double d = loopDist(p, b, &f);
        if (d < best) {
            best = d;
            if (fa)
                *fa = p;
            if (fb)
                *fb = f;
        }
    }
    for (const P2& p : b.pts) {
        P2 f;
        const double d = loopDist(p, a, &f);
        if (d < best) {
            best = d;
            if (fa)
                *fa = f;
            if (fb)
                *fb = p;
        }
    }
    return best;
}

// Points along a loop at most `step` apart (each segment's middle at least), with the segment each is on.
std::vector<std::pair<P2, size_t>> samples(const Loop& l, double step)
{
    std::vector<std::pair<P2, size_t>> out;
    for (size_t i = 0; i < l.pts.size(); ++i) {
        const P2 a = l.at(i), b = l.at(i + 1);
        const double len = norm(b - a);
        const int n = std::max(1, int(std::ceil(len / step)));
        for (int k = 0; k < n; ++k)
            out.push_back({a + (b - a) * ((k + 0.5) / n), i});
    }
    return out;
}

P2 leftOf(const Loop& l, size_t seg)
{
    const P2 d = l.at(seg + 1) - l.at(seg);
    const double n = norm(d);
    return n > 0 ? P2{-d.y / n, d.x / n} : P2{0, 0};
}

std::string mm(double v)
{
    std::ostringstream s;
    s << std::fixed << std::setprecision(2) << v;
    return s.str();
}

struct Checker {
    const TopoDS_Shape& part;
    const SheetInfo& info;
    double t = 0, k = 0.44;
    // The flat, and how to get back onto the part from it.
    bool folded = false;
    FlatResult flatResult;
    std::vector<SheetBend> bends;
    std::vector<TopoDS_Face> bendFaces;
    FlatOutline fo;
    std::vector<Loop> loops;
    std::vector<std::vector<size_t>> faceLoops;   // per profile face: its loops (outer first)
    std::vector<std::pair<TopoDS_Face, gp_Trsf>> flatPieces;   // filled, on the stationary plane; and back onto the part
    TopTools_IndexedMapOfShape faces, edges;
    Json findings = Json::array();

    P2 flatten(const gp_Pnt& p) const
    {
        const gp_Vec d(fo.frame.Location(), p);
        return {d.Dot(gp_Vec(fo.frame.XDirection())), d.Dot(gp_Vec(fo.frame.YDirection()))};
    }
    gp_Pnt lift(P2 p) const
    {
        return fo.frame.Location().Translated(gp_Vec(fo.frame.XDirection()) * p.x + gp_Vec(fo.frame.YDirection()) * p.y);
    }

    bool material(P2 p) const
    {
        for (const auto& fl : faceLoops) {
            if (fl.empty() || !inside(p, loops[fl[0]]))
                continue;
            bool hole = false;
            for (size_t i = 1; i < fl.size() && !hole; ++i)
                hole = inside(p, loops[fl[i]]);
            if (!hole)
                return true;
        }
        return false;
    }

    void loopFrom(const TopoDS_Wire& w, const TopoDS_Face& f, bool outer, size_t face)
    {
        Loop l;
        l.outer = outer;
        l.face = face;
        size_t edgesSeen = 0, arcs = 0;
        double sweep = 0;
        for (BRepTools_WireExplorer ex(w, f); ex.More(); ex.Next()) {
            ++edgesSeen;
            BRepAdaptor_Curve c(ex.Current());
            std::vector<gp_Pnt> pts;
            if (c.GetType() == GeomAbs_Line) {
                pts = {c.Value(c.FirstParameter()), c.Value(c.LastParameter())};
            } else {
                GCPnts_TangentialDeflection d(c, 0.05, 0.0005, 4);
                for (int i = 1; i <= d.NbPoints(); ++i)
                    pts.push_back(d.Value(i));
                if (c.GetType() == GeomAbs_Circle) {
                    // (a round hole may be two or more arcs of one circle)
                    const P2 centre = flatten(c.Circle().Location());
                    const double radius = c.Circle().Radius();
                    if (arcs == 0 || (norm(centre - l.centre) < 1e-6 && std::abs(radius - l.radius) < 1e-6)) {
                        ++arcs;
                        sweep += c.LastParameter() - c.FirstParameter();
                    }
                    l.centre = centre;
                    l.radius = radius;
                }
            }
            if (ex.Current().Orientation() == TopAbs_REVERSED)
                std::reverse(pts.begin(), pts.end());
            for (const gp_Pnt& p : pts) {
                const P2 q = flatten(p);
                if (l.pts.empty() || norm(q - l.pts.back()) > 1e-7)
                    l.pts.push_back(q);
            }
        }
        l.circle = arcs == edgesSeen && arcs > 0 && std::abs(sweep - 2 * kPi) < 1e-6;
        if (l.pts.size() > 1 && norm(l.pts.front() - l.pts.back()) < 1e-7)
            l.pts.pop_back();
        if (l.pts.size() < 3)
            return;
        const double a = signedArea(l.pts);
        if ((outer && a < 0) || (!outer && a > 0))
            std::reverse(l.pts.begin(), l.pts.end());
        for (const P2& p : l.pts) {
            l.lo = {std::min(l.lo.x, p.x), std::min(l.lo.y, p.y)};
            l.hi = {std::max(l.hi.x, p.x), std::max(l.hi.y, p.y)};
        }
        if (!l.circle) {
            P2 c;
            for (const P2& p : l.pts)
                c = c + p;
            l.centre = c * (1.0 / double(l.pts.size()));
            l.radius = 0;
            for (const P2& p : l.pts)
                l.radius = std::max(l.radius, norm(p - l.centre));
        }
        faceLoops[face].push_back(loops.size());
        loops.push_back(std::move(l));
    }

    void prepare()
    {
        TopExp::MapShapes(part, TopAbs_FACE, faces);
        TopExp::MapShapes(part, TopAbs_EDGE, edges);
        k = info.k;
        TopoDS_Shape flat = part;
        if (info.flat || info.isPattern) {
            bends = info.bends;
            t = info.thickness;
        } else {
            folded = true;
            flatResult = flattenSheet(part, TopoDS_Face(), info.thickness, info.k);
            flat = flatResult.shape;
            bends = flatResult.bends;
            bendFaces = flatResult.bendFaces;
            t = flatResult.thickness;
            for (const auto& p : flatResult.pieces) {
                if (!p.plane)
                    continue;
                const TopoDS_Face filled = filledFace(p.flat);
                if (!filled.IsNull())
                    flatPieces.emplace_back(filled, p.trsf.Inverted());
            }
        }
        fo = flatOutline(flat);
        if (t <= 0)
            t = fo.thickness;
        faceLoops.resize(fo.profile.size());
        for (size_t i = 0; i < fo.profile.size(); ++i) {
            const TopoDS_Face& f = fo.profile[i];
            const TopoDS_Wire outer = outerWireOf(f);
            loopFrom(outer, f, true, i);
            for (TopExp_Explorer wx(f, TopAbs_WIRE); wx.More(); wx.Next())
                if (!wx.Current().IsSame(outer))
                    loopFrom(TopoDS::Wire(wx.Current()), f, false, i);
        }
        // (a bend split in two faces at a seam is one bend)
        std::vector<SheetBend> unique;
        std::vector<TopoDS_Face> uniqueFaces;
        for (size_t i = 0; i < bends.size(); ++i) {
            const bool seen = std::any_of(unique.begin(), unique.end(), [&](const SheetBend& u) {
                return std::abs(u.radius - bends[i].radius) < 1e-6 && segDist(flatten(bends[i].a), flatten(u.a), flatten(u.b)) < 1e-4 &&
                       segDist(flatten(bends[i].b), flatten(u.a), flatten(u.b)) < 1e-4;
            });
            if (seen)
                continue;
            unique.push_back(bends[i]);
            uniqueFaces.push_back(i < bendFaces.size() ? bendFaces[i] : TopoDS_Face());
        }
        bends = unique;
        bendFaces = uniqueFaces;
    }

    // A flat point back on the part (folded: through the flat stretch it lies on, or the nearest).
    gp_Pnt onPart(P2 p) const
    {
        const gp_Pnt q = lift(p);
        if (!folded)
            return q;
        const gp_Vec n(flatResult.normal);
        const gp_Pnt s = q.Translated(n * -gp_Vec(flatResult.origin, q).Dot(n));
        const std::pair<TopoDS_Face, gp_Trsf>* best = nullptr;
        double bestD = kInf;
        for (const auto& fp : flatPieces) {
            BRepClass_FaceClassifier cls(fp.first, s, 1e-6);
            if (cls.State() == TopAbs_IN || cls.State() == TopAbs_ON)
                return s.Transformed(fp.second);
            BRepExtrema_DistShapeShape dist(BRepBuilderAPI_MakeVertex(s).Vertex(), fp.first);
            if (dist.IsDone() && dist.Value() < bestD) {
                bestD = dist.Value();
                best = &fp;
            }
        }
        return best ? s.Transformed(best->second) : s;
    }

    int faceIndex(const TopoDS_Shape& f) const { return faces.FindIndex(f) - 1; }

    // The part's faces round a hole of the flat (its walls, a countersink's cone, a counterbore's floor).
    std::vector<int> facesRound(const Loop& l) const
    {
        const gp_Pnt c = onPart(l.centre);
        const double reach = l.radius + 2 * t + 1e-3;
        std::vector<int> out;
        for (int i = 1; i <= faces.Extent(); ++i) {
            Bnd_Box b;
            BRepBndLib::Add(faces(i), b);
            if (b.IsVoid())
                continue;
            double x0, y0, z0, x1, y1, z1;
            b.Get(x0, y0, z0, x1, y1, z1);
            const gp_Pnt mid((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2);
            if (gp_Pnt(x0, y0, z0).Distance(gp_Pnt(x1, y1, z1)) <= 2 * reach && mid.Distance(c) <= reach)
                out.push_back(i - 1);
        }
        return out;
    }

    int edgeNear(const gp_Pnt& p) const
    {
        const TopoDS_Vertex v = BRepBuilderAPI_MakeVertex(p).Vertex();
        int best = -1;
        double bestD = kInf;
        for (int i = 1; i <= edges.Extent(); ++i) {
            const TopoDS_Edge e = TopoDS::Edge(edges(i));
            if (BRep_Tool::Degenerated(e))
                continue;
            BRepExtrema_DistShapeShape dist(v, e);
            if (dist.IsDone() && dist.Value() < bestD) {
                bestD = dist.Value();
                best = i - 1;
            }
        }
        return best;
    }

    std::string where(P2 p) const
    {
        const gp_Pnt q = onPart(p);
        std::ostringstream s;
        s << std::fixed << std::setprecision(1) << "(" << q.X() << ", " << q.Y() << ", " << q.Z() << ")";
        return s.str();
    }

    std::string holeName(const Loop& l) const
    {
        return l.circle ? "hole Ø" + mm(2 * l.radius) : "cut-out";
    }

    void add(const std::string& rule, const std::string& message, double value, double limit, P2 at, std::vector<int> fs,
             std::vector<int> es, bool error = false)
    {
        const gp_Pnt q = onPart(at);
        std::sort(fs.begin(), fs.end());
        fs.erase(std::unique(fs.begin(), fs.end()), fs.end());
        std::sort(es.begin(), es.end());
        es.erase(std::unique(es.begin(), es.end()), es.end());
        findings.push_back({{"rule", rule},
                            {"message", message + " at " + where(at)},
                            {"value", value},
                            {"limit", limit},
                            {"severity", error ? "error" : "warning"},
                            {"at", Json::array({q.X(), q.Y(), q.Z()})},
                            {"flat_at", Json::array({at.x, at.y})},
                            {"faces", fs},
                            {"edges", es}});
    }

    double limitOf(const Json& limits, const char* rule, double r) const
    {
        const Json& l = limits[rule];
        if (l.is_number())
            return l.get<double>();
        if (l.is_string())
            return sheetCheckLimit(l.get<std::string>(), t, r);
        return l[0].get<double>() * t + l[1].get<double>() * r + l[2].get<double>();
    }

    void run(const Json& limits)
    {
        const auto has = [&](const char* rule) {
            if (!limits.contains(rule))
                return false;
            const Json& l = limits[rule];
            return l.is_number() || l.is_string() || (l.is_array() && l.size() == 3);
        };
        const double R = info.radius;
        std::vector<size_t> holes, outers;
        for (size_t i = 0; i < loops.size(); ++i)
            (loops[i].outer ? outers : holes).push_back(i);
        const double step = std::max(0.05, std::min(0.5, t / 4));

        // ---- Holes: their size.
        for (size_t h : holes) {
            const Loop& l = loops[h];
            if (l.circle && has("hole_diameter")) {
                const double lim = limitOf(limits, "hole_diameter", R), dia = 2 * l.radius;
                if (dia < lim - 1e-6)
                    add("hole_diameter", "hole Ø" + mm(dia) + " is smaller than " + mm(lim) + " (thinner than the sheet: it won't punch or cut clean)",
                        dia, lim, l.centre, facesRound(l), {});
            } else if (!l.circle && has("slot_width")) {
                const double lim = limitOf(limits, "slot_width", R);
                double best = kInf;
                P2 at;
                for (const auto& [p, seg] : samples(l, step)) {
                    const P2 into = leftOf(l, seg) * -1.0;
                    const double w = rayHit(p, into, l, 1e-6, seg);
                    if (w < best) {
                        best = w;
                        at = p + into * (w / 2);
                    }
                }
                if (best < lim - 1e-6)
                    add("slot_width", "a cut-out " + mm(best) + " wide, narrower than " + mm(lim), best, lim, at, facesRound(l), {});
            }
        }
        // ---- Holes against the outline, each other, the bends.
        for (size_t h : holes) {
            const Loop& l = loops[h];
            const Loop* outer = nullptr;
            for (size_t o : outers)
                if (loops[o].face == l.face)
                    outer = &loops[o];
            if (outer && has("hole_edge")) {
                const double lim = limitOf(limits, "hole_edge", R);
                P2 fa, fb;
                const double web = loopsDist(l, *outer, &fa, &fb);
                if (web < lim - 1e-6) {
                    std::vector<int> es;
                    const int e = edgeNear(onPart(fb));
                    if (e >= 0)
                        es.push_back(e);
                    add("hole_edge", holeName(l) + " is " + mm(web) + " from the edge (at least " + mm(lim) + ")", web, lim, (fa + fb) * 0.5,
                        facesRound(l), es, web < 1e-6);
                }
            }
            if (outer && has("ear_web") && l.circle) {
                const double lim = limitOf(limits, "ear_web", R);
                const int n = 24;
                int thin = 0;
                double narrow = kInf;
                for (int i = 0; i < n; ++i) {
                    const double a = 2 * kPi * i / n;
                    const P2 u{std::cos(a), std::sin(a)};
                    const double hit = rayHit(l.centre, u, *outer);
                    const double web = hit - l.radius;
                    if (web < lim) {
                        ++thin;
                        narrow = std::min(narrow, web);
                    }
                }
                if (thin * 2 > n)
                    add("ear_web", holeName(l) + " is in an ear: the material round it is under " + mm(lim) + " on " +
                                       std::to_string(thin * 100 / n) + "% of its rim (" + mm(narrow) + " at the narrowest)",
                        narrow, lim, l.centre, facesRound(l), {});
            }
            if (has("hole_hole"))
                for (size_t g : holes) {
                    if (g <= h)
                        continue;
                    const Loop& m = loops[g];
                    const double lim = limitOf(limits, "hole_hole", R);
                    if (l.lo.x - m.hi.x > lim || m.lo.x - l.hi.x > lim || l.lo.y - m.hi.y > lim || m.lo.y - l.hi.y > lim)
                        continue;
                    P2 fa, fb;
                    const double gap = loopsDist(l, m, &fa, &fb);
                    if (gap < lim - 1e-6) {
                        std::vector<int> fs = facesRound(l), more = facesRound(m);
                        fs.insert(fs.end(), more.begin(), more.end());
                        add("hole_hole", holeName(l) + " and " + holeName(m) + " are " + mm(gap) + " apart (at least " + mm(lim) + ")", gap, lim,
                            (fa + fb) * 0.5, fs, {});
                    }
                }
            if (has("hole_bend"))
                for (size_t b = 0; b < bends.size(); ++b) {
                    const SheetBend& bd = bends[b];
                    const double lim = limitOf(limits, "hole_bend", bd.radius);
                    const P2 a = flatten(bd.a), e = flatten(bd.b);
                    const double len = norm(e - a);
                    if (len < 1e-9)
                        continue;
                    const P2 dir = (e - a) * (1 / len), across{-dir.y, dir.x};
                    const double half = 0.5 * bd.angle * (bd.radius + k * t);
                    double best = kInf, into = 0;
                    P2 at;
                    for (const P2& p : l.pts) {
                        const double u = dot(p - a, dir), v = dot(p - a, across);
                        if (u > 0 && u < len && std::abs(v) < half - 1e-9)
                            into = std::max(into, half - std::abs(v));
                        for (const double sgn : {-1.0, 1.0}) {
                            P2 f;
                            const double dd = segDist(p, a + across * (sgn * half), e + across * (sgn * half), &f);
                            if (dd < best) {
                                best = dd;
                                at = (p + f) * 0.5;
                            }
                        }
                    }
                    std::vector<int> fs = facesRound(l);
                    if (b < bendFaces.size() && !bendFaces[b].IsNull() && faceIndex(bendFaces[b]) >= 0)
                        fs.push_back(faceIndex(bendFaces[b]));
                    if (into > 0)
                        add("hole_bend", holeName(l) + " runs " + mm(into) + " into a bend (it should be at least " + mm(lim) + " clear of it)", -into,
                            lim, l.centre, fs, {}, true);
                    else if (best < lim - 1e-6)
                        add("hole_bend", holeName(l) + " is " + mm(best) + " from where a bend starts (at least " + mm(lim) + ")", best, lim, at, fs, {});
                }
        }
        // ---- Narrow material between parts of the outline (a tab, a neck).
        if (has("tab_width"))
            for (size_t o : outers) {
                const Loop& l = loops[o];
                const double lim = limitOf(limits, "tab_width", R);
                // Runs of samples where it's narrow, each said once at its narrowest.
                struct Run {
                    double w = kInf;
                    P2 at, foot;
                };
                std::vector<Run> runs;
                bool open = false;
                for (const auto& [p, seg] : samples(l, step)) {
                    const P2 in = leftOf(l, seg);
                    const double w = rayHit(p, in, l, 1e-6, seg);
                    double nearestHole = kInf;
                    for (size_t h : holes)
                        if (loops[h].face == l.face)
                            nearestHole = std::min(nearestHole, rayHit(p, in, loops[h]));
                    const bool narrow = w < lim - 1e-6 && w < nearestHole;
                    if (narrow) {
                        if (!open)
                            runs.push_back({});
                        open = true;
                        if (w < runs.back().w)
                            runs.back() = {w, p + in * (w / 2), p};
                    } else {
                        open = false;
                    }
                }
                for (const Run& r : runs) {
                    std::vector<int> es;
                    const int e = edgeNear(onPart(r.foot));
                    if (e >= 0)
                        es.push_back(e);
                    add("tab_width", "the material is " + mm(r.w) + " wide here, under " + mm(lim), r.w, lim, r.at, {}, es);
                }
            }
        // ---- Bends: their flanges' lengths, and relief where they end against material.
        for (size_t b = 0; b < bends.size(); ++b) {
            const SheetBend& bd = bends[b];
            const P2 a = flatten(bd.a), e = flatten(bd.b);
            const double len = norm(e - a);
            if (len < 1e-9)
                continue;
            const P2 dir = (e - a) * (1 / len), across{-dir.y, dir.x};
            const double half = 0.5 * bd.angle * (bd.radius + k * t);
            std::vector<int> fs;
            if (b < bendFaces.size() && !bendFaces[b].IsNull() && faceIndex(bendFaces[b]) >= 0)
                fs.push_back(faceIndex(bendFaces[b]));
            if (has("flange_length")) {
                const double lim = limitOf(limits, "flange_length", bd.radius);
                const double sharp = bd.angle < kPi * 0.75 ? (bd.radius + t) * std::tan(bd.angle / 2) : bd.radius + t;
                for (const double sgn : {-1.0, 1.0}) {
                    double longest = 0;
                    P2 at = a + dir * (len / 2) + across * (sgn * half);
                    const int n = std::max(3, int(len / 1.0));
                    for (int i = 0; i <= n; ++i) {
                        const double u = std::min(len - std::min(t, len / 4), std::max(std::min(t, len / 4), len * i / n));
                        const P2 p = a + dir * u + across * (sgn * (half + 1e-6));
                        double hit = kInf;
                        for (size_t o : outers)
                            hit = std::min(hit, rayHit(p, across * sgn, loops[o]));
                        if (hit < kInf && hit > longest) {
                            longest = hit;
                            at = p + across * (sgn * hit / 2);
                        }
                    }
                    const double outside = longest + sharp;
                    if (longest > 0 && outside < lim - 1e-6)
                        add("flange_length", "a flange " + mm(outside) + " long past its bend (outside; " + mm(longest) +
                                                 " straight) is shorter than " + mm(lim) + ": too short to bend on a brake",
                            outside, lim, at, fs, {});
                }
            }
            if (has("relief_width") || has("relief_depth")) {
                const double wLim = has("relief_width") ? limitOf(limits, "relief_width", bd.radius) : 0;
                const double dLim = has("relief_depth") ? limitOf(limits, "relief_depth", bd.radius) : 0;
                const double eps = std::max(1e-3, t * 1e-3);
                // Material further off than this is something else (another flange), not what the bend tears out of.
                const double reach = 3 * std::max({dLim, wLim, t}) + bd.radius;
                for (const auto& [end, out] : {std::pair<P2, P2>{a, dir * -1.0}, std::pair<P2, P2>{e, dir}}) {
                    const bool zoneGoesOn = material(end + out * eps);
                    for (const double sgn : {-1.0, 1.0}) {
                        // Past the bend's end, next to it on this side: how far out before the material carries on.
                        double s = -1;
                        for (double x = eps; x <= reach; x += std::min(step, 0.1)) {
                            if (material(end + out * eps + across * (sgn * (half + x)))) {
                                s = x;
                                break;
                            }
                        }
                        if (s < 0)
                            continue;   // a free edge here: nothing to tear
                        const P2 corner = end + across * (sgn * half);
                        if (s <= 2 * std::min(step, 0.1) + eps) {
                            add("relief_width", std::string(zoneGoesOn ? "a bend ends inside the material (it would tear)"
                                                                       : "a bend ends against material with no relief") +
                                                    " (needs a notch at least " + mm(wLim) + " wide, " + mm(dLim) + " past the bend)",
                                0, wLim, corner, fs, {}, true);
                            continue;
                        }
                        // Exactly: the first of the outline across from the corner, and along the bend from its end halfway
                        // into the notch.
                        const auto firstHit = [&](P2 from, P2 dirn) {
                            double hit = kInf;
                            for (const Loop& l : loops)
                                hit = std::min(hit, rayHit(from, dirn, l, 1e-9));
                            return hit;
                        };
                        const double sx = firstHit(end + out * eps + across * (sgn * half), across * sgn);
                        if (sx < kInf && std::abs(sx - s) < 3 * std::min(step, 0.1))
                            s = sx;
                        const P2 mid = end + across * (sgn * (half + s / 2));
                        double w = firstHit(mid, out);
                        if (w == kInf)
                            w = reach;   // (open along the bend: as wide as it gets)
                        if (has("relief_depth") && s < dLim - 1e-6)
                            add("relief_depth", "a bend relief only " + mm(s) + " past the bend (at least " + mm(dLim) + ")", s, dLim, corner, fs, {});
                        if (has("relief_width") && w < wLim - 1e-6)
                            add("relief_width", "a bend relief " + mm(w) + " wide (at least " + mm(wLim) + ")", w, wLim, corner, fs, {});
                    }
                }
            }
        }
    }
};

} // namespace

Json checkSheet(const TopoDS_Shape& part, const SheetInfo& info, const Json& limits)
{
    try {
        Checker c{part, info};
        c.prepare();
        c.run(limits);
        return c.findings;
    } catch (const Standard_Failure& e) {
        throw std::runtime_error(std::string("the check failed in the kernel: ") + e.GetMessageString());
    }
}

} // namespace cc::doc
