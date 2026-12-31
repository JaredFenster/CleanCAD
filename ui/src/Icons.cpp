// CleanCAD's icons, drawn in code. The style is docs/solidcraft/theme.md section 9, after SolidCraft's "defined" icons:
//
// - Tools that make or change a body are solids, all in one isometric view (the canonical cube: kIso and kS below,
//   corners at (16, 2.5) back top and (16, 29.5) front bottom). Faces are filled far to near, top P1, left P2, right P3
//   in the body colour and never swapped; the faces a tool makes in the accent's ramp (A1 pale, A2, A3 strong, the same
//   light order). Then a dark outline 1.25 wide round the silhouette and along every crease, drawn after the fills: that
//   outline is what keeps a pale top face from melting into the toolbar. One base object plus one cue.
// - Sketch tools are flat: a closed shape washed with the accent and stroked 2 wide in it, points as dots in a knockout
//   (free ends dotted, joins not). Construct tools: grey references and one accent result. Utilities and navigation:
//   line art, at most one accent cue, never a filled cube.
// - Three weights: the outline 1.25, lines 2, heavy standalone glyphs 2.75, all with round caps and joins.
// - Drawn at the size asked for. At 40 px and under every width rounds to whole pixels and the ends of level and plumb
//   segments snap to them, so 16, 20, 24 and 32 stay crisp.
//
// An icon is text on a 32 x 32 grid: "class:path;class:path", drawn in order. A path is SVG's M L H V C A z, plus
// O cx cy r (a circle), E cx cy rx ry (an ellipse), R cx cy rx ry deg (a turned ellipse) and N x y (a 4 x 4 square).
// The classes:
//   lines   k ink   q dim   a accent   b B heavy ink / accent   x danger   ok done (Finish)
//           A K  an accent / ink line whose inside is cut out of what's under it first
//           d guide dashes (dim, 1.25)   D accent dashes   e the outline   ed the outline dashed
//   fills   h m l   a solid's top, left and right (P1 P2 P3)   g3 g g2   the same in the accent (A1 A2 A3)
//           f the accent's wash   s a sketch shape (wash, then an accent line)   i ink   n accent   u the outline's colour
//   cuts    v cut out   w a gap 1.2 wide round a 2-wide line   W a gap 1.2 wide round a shape
//           p pk  a point: an accent / ink dot in its own gap
//   bars    tA<w> tP<w>  a round bar w wide along the path, outlined and shaded, in the accent / the body colour

#include "cc/ui/Theme.h"

#include <QHash>
#include <QIconEngine>
#include <QImage>
#include <QLineF>
#include <QLinearGradient>
#include <QCoreApplication>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QSet>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <vector>

namespace cc::ui::theme {

namespace {

constexpr double kPi = 3.14159265358979;
constexpr double kCos30 = 0.8660254037844387;
// A circle of radius r on the ground is an ellipse r * kIsoA wide and r * kIsoB high in the view.
constexpr double kIsoA = 1.2247448713915890, kIsoB = 0.7071067811865476;

// ---- Paths ------------------------------------------------------------------------------------

// An SVG elliptical arc as cubics (the endpoint form, per the SVG spec's appendix).
void arcTo(QPainterPath& path, QPointF from, double rx, double ry, double degrees, bool large, bool sweep, QPointF to)
{
    if (rx <= 0 || ry <= 0 || from == to) {
        path.lineTo(to);
        return;
    }
    const double phi = degrees * kPi / 180, c = std::cos(phi), s = std::sin(phi);
    const double dx = (from.x() - to.x()) / 2, dy = (from.y() - to.y()) / 2;
    const double x1 = c * dx + s * dy, y1 = -s * dx + c * dy;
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
    const double cx = c * cx1 - s * cy1 + (from.x() + to.x()) / 2, cy = s * cx1 + c * cy1 + (from.y() + to.y()) / 2;
    const double t0 = std::atan2((y1 - cy1) / ry, (x1 - cx1) / rx);
    double dt = std::atan2((-y1 - cy1) / ry, (-x1 - cx1) / rx) - t0;
    if (sweep && dt < 0)
        dt += 2 * kPi;
    else if (!sweep && dt > 0)
        dt -= 2 * kPi;
    const int n = std::max(1, int(std::ceil(std::abs(dt) / (kPi / 2) - 1e-9)));
    const double step = dt / n, h = 4.0 / 3.0 * std::tan(step / 4);
    auto at = [&](double t, double ox, double oy) {
        const double ex = rx * (std::cos(t) + ox), ey = ry * (std::sin(t) + oy);
        return QPointF(cx + c * ex - s * ey, cy + s * ex + c * ey);
    };
    for (int i = 0; i < n; ++i) {
        const double a = t0 + i * step, b = a + step;
        path.cubicTo(at(a, -h * std::sin(a), h * std::cos(a)), at(b, h * std::sin(b), -h * std::cos(b)),
                     i == n - 1 ? to : at(b, 0, 0));
    }
}

QPainterPath parsePath(const QString& d)
{
    QPainterPath path;
    path.setFillRule(Qt::OddEvenFill);
    int i = 0;
    const int n = d.size();
    auto skip = [&] {
        while (i < n && (d[i] == ' ' || d[i] == ','))
            ++i;
    };
    auto number = [&] {
        skip();
        const int start = i;
        if (i < n && (d[i] == '-' || d[i] == '+'))
            ++i;
        while (i < n && (d[i].isDigit() || d[i] == '.'))
            ++i;
        return d.mid(start, i - start).toDouble();
    };
    auto more = [&] {
        skip();
        return i < n && (d[i].isDigit() || d[i] == '-' || d[i] == '.');
    };
    auto ellipse = [&](double x, double y, double a, double b, double degrees) {
        const double t = degrees * kPi / 180;
        const QPointF u(a * std::cos(t), a * std::sin(t)), c(x, y);
        path.moveTo(c + u);
        arcTo(path, c + u, a, b, degrees, true, false, c - u);
        arcTo(path, c - u, a, b, degrees, true, false, c + u);
        path.closeSubpath();
    };
    QPointF cur;
    QChar cmd;
    while (true) {
        skip();
        if (i >= n)
            break;
        if (d[i].isLetter())
            cmd = d[i++];
        switch (cmd.toLatin1()) {
        case 'M': {
            const double x = number(), y = number();
            cur = {x, y};
            path.moveTo(cur);
            cmd = QLatin1Char('L');
            break;
        }
        case 'L': {
            const double x = number(), y = number();
            cur = {x, y};
            path.lineTo(cur);
            break;
        }
        case 'H':
            cur.setX(number());
            path.lineTo(cur);
            break;
        case 'V':
            cur.setY(number());
            path.lineTo(cur);
            break;
        case 'C': {
            const double a = number(), b = number(), c = number(), e = number(), x = number(), y = number();
            path.cubicTo(a, b, c, e, x, y);
            cur = {x, y};
            break;
        }
        case 'A': {
            const double rx = number(), ry = number(), rot = number();
            const bool large = number() != 0, sweep = number() != 0;
            const double x = number(), y = number();
            arcTo(path, cur, rx, ry, rot, large, sweep, QPointF(x, y));
            cur = {x, y};
            break;
        }
        case 'z':
        case 'Z':
            path.closeSubpath();
            cur = path.currentPosition();
            break;
        case 'O': {
            const double x = number(), y = number(), r = number();
            ellipse(x, y, r, r, 0);
            cur = {x, y};
            break;
        }
        case 'E': {
            const double x = number(), y = number(), a = number(), b = number();
            ellipse(x, y, a, b, 0);
            cur = {x, y};
            break;
        }
        case 'R': {
            const double x = number(), y = number(), a = number(), b = number(), t = number();
            ellipse(x, y, a, b, t);
            cur = {x, y};
            break;
        }
        case 'N': {
            const double x = number(), y = number();
            path.addRect(x - 2, y - 2, 4, 4);
            cur = {x, y};
            break;
        }
        default:
            ++i;   // nothing we know: don't stick on it
            break;
        }
        if (!more() && i < n && !d[i].isLetter())
            ++i;
    }
    return path;
}

// ---- Writing paths ----------------------------------------------------------------------------

QString num(double v) { return QString::number(v, 'f', 2); }

struct Path {
    QString s;
    Path& cmd(char c, std::initializer_list<double> v)
    {
        s += QLatin1Char(c);
        bool first = true;
        for (double x : v) {
            if (!first)
                s += QLatin1Char(' ');
            s += num(x);
            first = false;
        }
        return *this;
    }
    Path& M(double x, double y) { return cmd('M', {x, y}); }
    Path& M(QPointF p) { return M(p.x(), p.y()); }
    Path& L(double x, double y) { return cmd('L', {x, y}); }
    Path& L(QPointF p) { return L(p.x(), p.y()); }
    Path& C(double a, double b, double c, double d, double x, double y) { return cmd('C', {a, b, c, d, x, y}); }
    Path& A(double rx, double ry, bool large, bool sweep, double x, double y)
    {
        return cmd('A', {rx, ry, 0, large ? 1.0 : 0.0, sweep ? 1.0 : 0.0, x, y});
    }
    Path& A(double rx, double ry, bool large, bool sweep, QPointF p) { return A(rx, ry, large, sweep, p.x(), p.y()); }
    Path& O(double x, double y, double r) { return cmd('O', {x, y, r}); }
    Path& E(double x, double y, double a, double b) { return cmd('E', {x, y, a, b}); }
    Path& R(double x, double y, double a, double b, double degrees) { return cmd('R', {x, y, a, b, degrees}); }
    Path& Z()
    {
        s += QLatin1Char('z');
        return *this;
    }
    Path& poly(const std::vector<QPointF>& ps, bool close = false)
    {
        for (size_t i = 0; i < ps.size(); ++i)
            i ? L(ps[i]) : M(ps[i]);
        return close ? Z() : *this;
    }
    operator QString() const { return s; }
};

QString part(const char* cls, const QString& d) { return QLatin1String(cls) + ':' + d; }
QString join(const QStringList& parts) { return parts.join(QLatin1Char(';')); }

// Points along an ellipse from t0 to t1 degrees (x = cx + a cos t, y = cy + b sin t; y runs down, so 90 is its front).
std::vector<QPointF> ellipsePts(double cx, double cy, double a, double b, double t0, double t1, int n = 24)
{
    std::vector<QPointF> ps;
    for (int i = 0; i <= n; ++i) {
        const double t = (t0 + (t1 - t0) * i / n) * kPi / 180;
        ps.push_back({cx + a * std::cos(t), cy + b * std::sin(t)});
    }
    return ps;
}

// Points round a circle from a0 to a1 (radians), the way that passes `through`.
std::vector<QPointF> arcPts(double cx, double cy, double r, double a0, double a1, double through, int n = 18)
{
    auto norm = [](double x) {
        while (x < 0)
            x += 2 * kPi;
        while (x >= 2 * kPi)
            x -= 2 * kPi;
        return x;
    };
    double span = norm(a1 - a0);
    if (norm(through - a0) > span)
        span -= 2 * kPi;
    std::vector<QPointF> ps;
    for (int i = 0; i <= n; ++i) {
        const double t = a0 + span * i / n;
        ps.push_back({cx + r * std::cos(t), cy + r * std::sin(t)});
    }
    return ps;
}

// What of a circle its copy moved by (dx, dy) doesn't cover: a crescent on the far side (a sphere's shadow).
std::vector<QPointF> lune(double cx, double cy, double r, double dx, double dy)
{
    const double d = std::hypot(dx, dy), h = std::sqrt(r * r - d * d / 4);
    const double mx = cx + dx / 2, my = cy + dy / 2, nx = -dy / d, ny = dx / d;
    const QPointF p(mx + h * nx, my + h * ny), q(mx - h * nx, my - h * ny);
    const double away = std::atan2(-dy, -dx);
    auto ang = [](QPointF a, double x, double y) { return std::atan2(a.y() - y, a.x() - x); };
    std::vector<QPointF> ps = arcPts(cx, cy, r, ang(p, cx, cy), ang(q, cx, cy), away);
    const std::vector<QPointF> back = arcPts(cx + dx, cy + dy, r, ang(q, cx + dx, cy + dy), ang(p, cx + dx, cy + dy), away);
    ps.insert(ps.end(), back.begin(), back.end());
    return ps;
}

// An arrow along `pts`: a line, and at its end a filled head 4.6 long and 5 wide with its base on the line. `knock`:
// a gap 1.2 wide is cut round it first (an arrow laid over a body). The cut and the drawing are apart so that two
// arrows can cut before either draws.
struct Arrow {
    QString cut, draw;
};
Arrow arrowParts(const std::vector<QPointF>& pts, bool knock, const char* line = "a", const char* head = "n", double len = 4.6,
                 double wide = 5.0)
{
    const QPointF tip = pts.back();
    QPointF from = pts[pts.size() - 2];
    for (int i = int(pts.size()) - 2; i >= 0; --i) {
        from = pts[size_t(i)];
        if (QLineF(from, tip).length() >= len * 0.6)
            break;
    }
    QPointF u = tip - from;
    u /= std::hypot(u.x(), u.y());
    const QPointF base = tip - u * len, n(-u.y(), u.x());
    std::vector<QPointF> shaft;
    for (const QPointF& q : pts) {
        if (QLineF(q, tip).length() <= len)
            break;
        shaft.push_back(q);
    }
    shaft.push_back(base + u * 0.6);   // into the head a little, so no gap shows at the join
    const QString sh = Path().poly(shaft), hd = Path().M(tip).L(base + n * wide / 2).L(base - n * wide / 2).Z();
    Arrow a;
    if (knock)
        a.cut = join({part("w", sh), part("W", hd)});
    a.draw = join({part(line, sh), part(head, hd)});
    return a;
}
QString arrowAlong(const std::vector<QPointF>& pts, bool knock = false, const char* line = "a", const char* head = "n")
{
    const Arrow a = arrowParts(pts, knock, line, head);
    return a.cut.isEmpty() ? a.draw : a.cut + ';' + a.draw;
}
QString arrow(double x1, double y1, double x2, double y2, bool knock = false, const char* line = "a", const char* head = "n")
{
    return arrowAlong({{x1, y1}, {x2, y2}}, knock, line, head);
}
// Both ways along one line.
QString arrow2(double x1, double y1, double x2, double y2, bool knock = false)
{
    const QPointF m((x1 + x2) / 2, (y1 + y2) / 2);
    const Arrow a = arrowParts({m, {x2, y2}}, knock), b = arrowParts({m, {x1, y1}}, knock);
    QStringList out;
    if (knock)
        out << a.cut << b.cut;
    out << a.draw << b.draw;
    return join(out);
}

// ---- The solids: one isometric view ------------------------------------------------------------

struct P3 {
    double x, y, z;
};

// x runs down-right, y down-left, z up: the view from (+x, +y, +z), so x + y + z is nearness.
struct Cam {
    double ox, oy;
    QPointF at(const P3& p) const { return {ox + (p.x - p.y) * kCos30, oy + (p.x + p.y) * 0.5 - p.z}; }
    QString poly(const std::vector<P3>& ps, bool close = true) const
    {
        std::vector<QPointF> q;
        for (const P3& p : ps)
            q.push_back(at(p));
        return Path().poly(q, close);
    }
};

// The canonical cube: x, y and z 0..kS seen through kIso. Its back top corner is at (16, 2.5), the left and right top
// at (4.31, 9.25) and (27.69, 9.25), the front top (16, 16), the front bottom (16, 29.5). Every solid is drawn on it, or
// on a uniformly smaller copy when a cue needs the room.
constexpr double kS = 13.5;
const Cam kIso{16, 16};

struct Tones {
    const char* top;
    const char* left;
    const char* right;
};
const Tones kGrey{"h", "m", "l"};
const Tones kAcc{"g3", "g", "g2"};

// The tone of a face from the way it faces: up is the top, +y the left, +x the right.
const char* toneFor(const Tones& t, double nx, double ny, double nz)
{
    if (nz >= nx - 1e-9 && nz >= ny - 1e-9)
        return t.top;
    return ny >= nx ? t.left : t.right;
}

// Segments as one outline path, each once.
struct Edges {
    QSet<QString> seen;
    Path path;
    void add(QPointF a, QPointF b)
    {
        QString ka = num(a.x()) + ',' + num(a.y()), kb = num(b.x()) + ',' + num(b.y());
        if (kb < ka)
            std::swap(ka, kb);
        if (ka == kb || seen.contains(ka + '|' + kb))
            return;
        seen.insert(ka + '|' + kb);
        path.M(a).L(b);
    }
    void poly(const std::vector<QPointF>& ps)
    {
        for (size_t i = 0; i < ps.size(); ++i)
            add(ps[i], ps[(i + 1) % ps.size()]);
    }
};

// A convex solid from its faces (any winding): those facing the eye filled far to near, each in its tone (or `t` by
// the way it faces), then the outline round each one.
struct Face {
    std::vector<P3> ps;
    const char* tone = nullptr;
};
QString convex(const Cam& c, const std::vector<Face>& faces, const Tones& t = kGrey, const char* outline = "e")
{
    P3 g{0, 0, 0};
    int count = 0;
    for (const Face& f : faces)
        for (const P3& p : f.ps) {
            g.x += p.x;
            g.y += p.y;
            g.z += p.z;
            ++count;
        }
    g = {g.x / count, g.y / count, g.z / count};
    struct Shown {
        double near;
        QString fill;
        std::vector<QPointF> outline;
    };
    std::vector<Shown> shown;
    for (const Face& f : faces) {
        double nx = 0, ny = 0, nz = 0;
        P3 fc{0, 0, 0};
        const size_t m = f.ps.size();
        for (size_t i = 0; i < m; ++i) {
            const P3 &a = f.ps[i], &b = f.ps[(i + 1) % m];
            nx += (a.y - b.y) * (a.z + b.z);
            ny += (a.z - b.z) * (a.x + b.x);
            nz += (a.x - b.x) * (a.y + b.y);
            fc = {fc.x + a.x / m, fc.y + a.y / m, fc.z + a.z / m};
        }
        if ((fc.x - g.x) * nx + (fc.y - g.y) * ny + (fc.z - g.z) * nz < 0) {
            nx = -nx;
            ny = -ny;
            nz = -nz;
        }
        const double l = std::sqrt(nx * nx + ny * ny + nz * nz);
        if ((nx + ny + nz) / l <= 1e-6)
            continue;
        std::vector<QPointF> q;
        for (const P3& p : f.ps)
            q.push_back(c.at(p));
        shown.push_back({fc.x + fc.y + fc.z, part(f.tone ? f.tone : toneFor(t, nx, ny, nz), Path().poly(q, true)), q});
    }
    std::stable_sort(shown.begin(), shown.end(), [](const Shown& a, const Shown& b) { return a.near < b.near; });
    QStringList out;
    Edges e;
    for (const Shown& s : shown) {
        out << s.fill;
        e.poly(s.outline);
    }
    if (outline)
        out << part(outline, e.path);
    return join(out);
}

std::vector<Face> boxFaces(double x0, double x1, double y0, double y1, double z0, double z1)
{
    return {{{{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}}}, {{{x0, y0, z0}, {x1, y0, z0}, {x1, y1, z0}, {x0, y1, z0}}},
            {{{x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}}}, {{{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}}},
            {{{x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}}}, {{{x0, y0, z0}, {x0, y1, z0}, {x0, y1, z1}, {x0, y0, z1}}}};
}
QString box(const Cam& c, double x0, double x1, double y0, double y1, double z0, double z1, const Tones& t = kGrey)
{
    return convex(c, boxFaces(x0, x1, y0, y1, z0, z1), t);
}
QString cube(const Tones& t) { return box(kIso, 0, kS, 0, kS, 0, kS, t); }

// A prism: a polygon across x, y or z swept from w0 to w1 along it. Its sides facing the eye are filled far to near by
// the way they face, then its cap at w1, then the outline: the cap's edges, the sides' far edges, and the lines along
// it at every corner. Runs of `round` vertices make one curved side: one tone, no creases inside it, outlined only where
// it turns away.
enum class Ax { X, Y, Z };
struct V2 {
    double u, v;
    bool round = false;
};
struct Prism {
    Ax ax;
    std::vector<V2> poly;
    double w0, w1;
    Tones tones = kGrey;
    const char* cap = nullptr;          // the cap's fill (null: by the way it faces)
    std::vector<int> accent{};          // sides (from vertex i to i + 1) in the accent: one tone, or by the way they face
    const char* accentFill = nullptr;
    Tones accentTones = kAcc;
};
P3 lift(Ax a, double u, double v, double w)
{
    switch (a) {
    case Ax::X: return {w, u, v};
    case Ax::Y: return {u, w, v};
    default: return {u, v, w};
    }
}
QString prism(const Cam& c, const Prism& pr)
{
    const auto& ps = pr.poly;
    const int n = int(ps.size());
    double area = 0;
    for (int i = 0; i < n; ++i) {
        const V2 &a = ps[size_t(i)], &b = ps[size_t((i + 1) % n)];
        area += a.u * b.v - b.u * a.v;
    }
    std::vector<P3> normal(static_cast<size_t>(n), P3{0, 0, 0});
    std::vector<bool> vis(static_cast<size_t>(n), false);
    for (int i = 0; i < n; ++i) {
        const V2 &a = ps[size_t(i)], &b = ps[size_t((i + 1) % n)];
        double nu = b.v - a.v, nv = a.u - b.u;   // outward for a counter-clockwise polygon
        if (area < 0) {
            nu = -nu;
            nv = -nv;
        }
        const double l = std::hypot(nu, nv);
        const P3 d = lift(pr.ax, nu / l, nv / l, 0);
        normal[size_t(i)] = d;
        vis[size_t(i)] = d.x + d.y + d.z > 1e-6;
    }
    // The sides in groups: a new one at each corner that isn't round.
    int start = 0;
    while (start < n && ps[size_t(start)].round)
        ++start;
    if (start == n)
        start = 0;
    std::vector<int> group(static_cast<size_t>(n), 0);
    int g = -1;
    for (int k = 0; k < n; ++k) {
        const int i = (start + k) % n;
        if (!ps[size_t(i)].round || g < 0)
            ++g;
        group[size_t(i)] = g;
    }
    std::vector<P3> gn(size_t(g + 1), P3{0, 0, 0});
    std::vector<bool> gacc(size_t(g + 1), false);
    for (int i = 0; i < n; ++i) {
        P3& s = gn[size_t(group[size_t(i)])];
        s = {s.x + normal[size_t(i)].x, s.y + normal[size_t(i)].y, s.z + normal[size_t(i)].z};
        if (std::find(pr.accent.begin(), pr.accent.end(), i) != pr.accent.end())
            gacc[size_t(group[size_t(i)])] = true;
    }
    auto at = [&](const V2& p, double w) { return lift(pr.ax, p.u, p.v, w); };
    struct Quad {
        double near;
        QString fill;
    };
    // Each run of seen sides in one group is one polygon (a curved side has no seams).
    std::vector<Quad> quads;
    std::vector<P3> farSide, nearSide;
    int runGroup = -1;
    auto flush = [&] {
        if (farSide.empty())
            return;
        const P3& gnk = gn[size_t(runGroup)];
        const char* tone = gacc[size_t(runGroup)] ? (pr.accentFill ? pr.accentFill : toneFor(pr.accentTones, gnk.x, gnk.y, gnk.z))
                                                  : toneFor(pr.tones, gnk.x, gnk.y, gnk.z);
        std::vector<P3> q = farSide;
        q.insert(q.end(), nearSide.rbegin(), nearSide.rend());
        double near = 0;
        for (const P3& p : q)
            near += (p.x + p.y + p.z) / double(q.size());
        quads.push_back({near, part(tone, c.poly(q))});
        farSide.clear();
        nearSide.clear();
    };
    for (int k = 0; k < n; ++k) {
        const int i = (start + k) % n;
        if (!vis[size_t(i)] || group[size_t(i)] != runGroup)
            flush();
        if (!vis[size_t(i)])
            continue;
        runGroup = group[size_t(i)];
        const V2 &a = ps[size_t(i)], &b = ps[size_t((i + 1) % n)];
        if (farSide.empty()) {
            farSide.push_back(at(a, pr.w0));
            nearSide.push_back(at(a, pr.w1));
        }
        farSide.push_back(at(b, pr.w0));
        nearSide.push_back(at(b, pr.w1));
    }
    flush();
    std::stable_sort(quads.begin(), quads.end(), [](const Quad& a, const Quad& b) { return a.near < b.near; });
    QStringList out;
    for (const Quad& q : quads)
        out << q.fill;
    std::vector<P3> capPts;
    for (const V2& p : ps)
        capPts.push_back(at(p, pr.w1));
    const P3 axis = lift(pr.ax, 0, 0, 1);
    out << part(pr.cap ? pr.cap : toneFor(pr.tones, axis.x, axis.y, axis.z), c.poly(capPts));
    Edges e;
    std::vector<QPointF> cap;
    for (const P3& p : capPts)
        cap.push_back(c.at(p));
    e.poly(cap);
    for (int i = 0; i < n; ++i) {
        const int prev = (i + n - 1) % n;
        const V2 &a = ps[size_t(i)], &b = ps[size_t((i + 1) % n)];
        if (vis[size_t(i)])
            e.add(c.at(at(a, pr.w0)), c.at(at(b, pr.w0)));
        const bool corner = !a.round && (vis[size_t(prev)] || vis[size_t(i)]);
        const bool turn = a.round && vis[size_t(prev)] != vis[size_t(i)];
        if (corner || turn)
            e.add(c.at(at(a, pr.w0)), c.at(at(a, pr.w1)));
    }
    out << part("e", e.path);
    return join(out);
}

// A cylinder standing at (x, y) from z0 to z1, radius r: its side in two tones (left and right of its middle), its top,
// then the outline (the silhouette and the top's front edge).
QString cylinder(const Cam& c, double x, double y, double r, double z0, double z1, const Tones& t = kGrey)
{
    const QPointF T = c.at({x, y, z1}), B = c.at({x, y, z0});
    const double a = r * kIsoA, b = r * kIsoB;
    const QString left = Path().M(T.x() - a, T.y()).A(a, b, false, false, T.x(), T.y() + b).L(B.x(), B.y() + b)
                             .A(a, b, false, true, B.x() - a, B.y()).Z();
    const QString right = Path().M(T.x() + a, T.y()).A(a, b, false, true, T.x(), T.y() + b).L(B.x(), B.y() + b)
                              .A(a, b, false, false, B.x() + a, B.y()).Z();
    const QString outline = Path().M(T.x() - a, T.y()).L(B.x() - a, B.y()).A(a, b, false, false, B.x() + a, B.y())
                                .L(T.x() + a, T.y()).A(a, b, false, false, T.x() - a, T.y()).Z()
                                .M(T.x() - a, T.y()).A(a, b, false, false, T.x() + a, T.y());
    return join({part(t.left, left), part(t.right, right), part(t.top, Path().E(T.x(), T.y(), a, b)), part("e", outline)});
}

// A ball: the mid tone, a shadow on its lower right, a light on its upper left, the outline.
QString sphere(double cx, double cy, double r, const Tones& t)
{
    return join({part(t.left, Path().O(cx, cy, r)), part(t.right, Path().poly(lune(cx, cy, r, -0.34 * r, -0.34 * r), true)),
                 part(t.top, Path().O(cx - 0.3 * r, cy - 0.32 * r, 0.36 * r)), part("e", Path().O(cx, cy, r))});
}

// A height arched along x: z0 + rise sin(pi x / span).
double archZ(double x, double z0, double rise, double span = kS) { return z0 + rise * std::sin(kPi * x / span); }

// The sheet the surface and mesh icons are drawn on: kE x kE, arched along x, filling the icon's width.
constexpr double kE = 16, kRise = 3.2;
const Cam kSheet{16, 8};
QPointF onSheet(double x, double y) { return kSheet.at({x, y, archZ(x, 0, kRise, kE)}); }
// The sheet's curve from (x0, y0) to (x1, y1), straight in plan.
std::vector<QPointF> sheetLine(double x0, double y0, double x1, double y1, int n = 12)
{
    std::vector<QPointF> ps;
    for (int i = 0; i <= n; ++i)
        ps.push_back(onSheet(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n));
    return ps;
}
// The outline of the part over x0..x1, y0..y1.
std::vector<QPointF> sheetLoop(double x0, double x1, double y0, double y1)
{
    std::vector<QPointF> ps = sheetLine(x0, y0, x1, y0), b = sheetLine(x1, y0, x1, y1, 1), c = sheetLine(x1, y1, x0, y1),
                         d = sheetLine(x0, y1, x0, y0, 1);
    for (const auto* q : {&b, &c, &d})
        ps.insert(ps.end(), q->begin() + 1, q->end());
    return ps;
}
// The part over x0..x1, y0..y1: the half rising away from the eye in `back`, the half falling towards it in `front`,
// then its edges.
QString sheet(const char* back, const char* front, double x0 = 0, double x1 = kE, double y0 = 0, double y1 = kE,
              const char* outline = "e")
{
    QStringList out;
    const double mid = std::clamp(kE / 2, x0, x1);
    if (mid > x0)
        out << part(back, Path().poly(sheetLoop(x0, mid, y0, y1), true));
    if (x1 > mid)
        out << part(front, Path().poly(sheetLoop(mid, x1, y0, y1), true));
    if (outline)
        out << part(outline, Path().poly(sheetLoop(x0, x1, y0, y1), true));
    return join(out);
}
// A mesh's lines over the sheet: n by n squares, each cut corner to corner.
QString sheetMesh(int n, const char* cls = "e")
{
    Path p;
    const double s = kE / n;
    for (int i = 1; i < n; ++i)
        p.poly(sheetLine(i * s, 0, i * s, kE, 1)).poly(sheetLine(0, i * s, kE, i * s));
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j)
            p.poly(sheetLine(i * s, (j + 1) * s, (i + 1) * s, j * s, 4));
    return part(cls, p);
}

// ---- The icons ---------------------------------------------------------------------------------

QString extrudeIcon()
{
    return join({box(kIso, 0, kS, 0, kS, 0, 3.4), box(kIso, 0, kS, 0, kS, 3.4, 9.8, kAcc), arrow(16, 12.95, 16, 1.8, true)});
}
QString pressPullIcon()
{
    const Cam c{16, 17.5};
    return join({box(c, 0, kS, 0, kS, 0, 6.8, {"g3", "m", "l"}), arrow2(16, 2.2, 16, 20.5, true)});
}
QString revolveIcon()
{
    const Cam c{16, 16.5};
    return join({part("D", Path().M(16, 2).L(16, 30)), cylinder(c, kS / 2, kS / 2, 6.4, 0, 11.5, kAcc),
                 arrowAlong(ellipsePts(16, 19.6, 13, 6.4, 168, -22), true)});
}
QString sweepIcon()
{
    // A round bar along an S from a grey profile to a lit end.
    const QString path = Path().M(6, 24).C(14, 24, 13, 10, 24, 10);
    return join({part("tA7", path), part("h", Path().R(6, 24, 1.6, 3.5, 0)),
                 part("e", Path().R(6, 24, 1.6, 3.5, 0)), part("g3", Path().R(24, 10, 1.6, 3.5, 0)), part("e", Path().R(24, 10, 1.6, 3.5, 0))});
}
QString pipeIcon()
{
    // A round bar along an elbow, its end hollow.
    const QString path = Path().M(9, 28.5).L(9, 19).A(8, 8, false, true, 17, 11).L(25.5, 11);
    return join({part("tA7", path), part("e", Path().M(4.6, 28.5).L(13.4, 28.5)), part("g3", Path().R(25.5, 11, 1.7, 3.5, 0)),
                 part("g2", Path().R(25.8, 11, 0.9, 2.0, 0)), part("e", Path().R(25.5, 11, 1.7, 3.5, 0)),
                 part("e", Path().R(25.8, 11, 0.9, 2.0, 0))});
}
QString loftIcon()
{
    // From a square to a circle.
    const Cam c{16, 14.5};
    const double s = kS, h = 14, r = 5.6, a = r * kIsoA, b = r * kIsoB;
    const QPointF L = c.at({0, s, 0}), F = c.at({s, s, 0}), R = c.at({s, 0, 0}), T = c.at({s / 2, s / 2, h});
    const QString left = Path().M(L).L(F).L(T.x(), T.y() + b).A(a, b, false, true, T.x() - a, T.y()).Z();
    const QString right = Path().M(F).L(R).L(T.x() + a, T.y()).A(a, b, false, true, T.x(), T.y() + b).Z();
    const QString outline = Path().M(L).L(F).L(R).L(T.x() + a, T.y()).A(a, b, false, false, T.x() - a, T.y()).Z()
                                .M(F).L(T.x(), T.y() + b).M(T.x() - a, T.y()).A(a, b, false, false, T.x() + a, T.y());
    return join({part("g", left), part("g2", right), part("g3", Path().E(T.x(), T.y(), a, b)), part("e", outline)});
}
QString holeIcon()
{
    // A block with a bore: the far wall in shade, the floor lit, the rim outlined.
    const Cam c{16, 15.5};
    const QPointF T = c.at({kS / 2, kS / 2, 8});
    const double a = 5.4 * kIsoA, b = 5.4 * kIsoB, dd = 3.6, x = a * std::sqrt(1 - std::pow(dd / (2 * b), 2));
    const QString floor = Path().M(T.x() - x, T.y() + dd / 2).A(a, b, false, true, T.x() + x, T.y() + dd / 2)
                              .A(a, b, false, true, T.x() - x, T.y() + dd / 2).Z();
    return join({box(c, 0, kS, 0, kS, 0, 8), part("g2", Path().E(T.x(), T.y(), a, b)), part("g", floor), part("e", Path().E(T.x(), T.y(), a, b))});
}
QString shellIcon()
{
    // The canonical cube hollowed from the top: floor and inner walls first, then the outside over them, the rim, the outline.
    const Cam& c = kIso;
    const double t = 2.3, p0 = t, p1 = kS - t, Z = kS, F = kS - 7.5;
    Edges inner;
    inner.add(c.at({p0, p0, F}), c.at({p0, p0, Z}));
    inner.add(c.at({p0, p0, F}), c.at({p1, p0, F}));
    inner.add(c.at({p0, p0, F}), c.at({p0, p1, F}));
    QStringList out{part("g3", c.poly({{p0, p0, F}, {p1, p0, F}, {p1, p1, F}, {p0, p1, F}})),
                    part("g", c.poly({{p0, p0, Z}, {p1, p0, Z}, {p1, p0, F}, {p0, p0, F}})),
                    part("g2", c.poly({{p0, p0, Z}, {p0, p1, Z}, {p0, p1, F}, {p0, p0, F}})), part("e", inner.path),
                    part("m", c.poly({{0, kS, 0}, {kS, kS, 0}, {kS, kS, Z}, {0, kS, Z}})),
                    part("l", c.poly({{kS, 0, 0}, {kS, kS, 0}, {kS, kS, Z}, {kS, 0, Z}})),
                    part("h", c.poly({{0, 0, Z}, {kS, 0, Z}, {kS, kS, Z}, {0, kS, Z}}) + c.poly({{p0, p0, Z}, {p1, p0, Z}, {p1, p1, Z}, {p0, p1, Z}}))};
    Edges e;
    e.poly({c.at({0, 0, Z}), c.at({kS, 0, Z}), c.at({kS, 0, 0}), c.at({kS, kS, 0}), c.at({0, kS, 0}), c.at({0, kS, Z})});
    e.add(c.at({0, kS, Z}), c.at({kS, kS, Z}));
    e.add(c.at({kS, 0, Z}), c.at({kS, kS, Z}));
    e.add(c.at({kS, kS, Z}), c.at({kS, kS, 0}));
    e.poly({c.at({p0, p0, Z}), c.at({p1, p0, Z}), c.at({p1, p1, Z}), c.at({p0, p1, Z})});
    out << part("e", e.path);
    return join(out);
}
// The block fillet, chamfer and draft share: the canonical cube with its top left edge worked, the right face the profile.
QString filletIcon()
{
    const double r = 6.5;
    std::vector<V2> ps{{0, 0}, {kS, 0}, {kS, kS - r}};
    for (int d = 10; d < 90; d += 10)
        ps.push_back({kS - r + r * std::cos(d * kPi / 180), kS - r + r * std::sin(d * kPi / 180), true});
    ps.push_back({kS - r, kS});
    ps.push_back({0, kS});
    return prism(kIso, {Ax::X, ps, 0, kS, kGrey, nullptr, {2, 3, 4, 5, 6, 7, 8, 9, 10}, "g"});
}
QString chamferIcon()
{
    const double r = 6.5;
    return prism(kIso, {Ax::X, {{0, 0}, {kS, 0}, {kS, kS - r}, {kS - r, kS}, {0, kS}}, 0, kS, kGrey, nullptr, {2}, "g"});
}
QString draftIcon()
{
    const double t = 4.5;
    return join({prism(kIso, {Ax::X, {{0, 0}, {kS, 0}, {kS - t, kS}, {0, kS}}, 0, kS, kGrey, nullptr, {1}, "g"}),
                 part("d", Path().M(kIso.at({kS, kS, 0})).L(kIso.at({kS, kS, kS})))});
}
QString mirrorIcon()
{
    // A stepped block and its mirror image either side of a plane seen edge on (x = y: the view's middle line).
    const std::vector<V2> step{{7.4, 0}, {kS, 0}, {kS, 5}, {10.5, 5}, {10.5, 12}, {7.4, 12}};
    return join({prism(kIso, {Ax::X, step, 0, 6.1}), prism(kIso, {Ax::Y, step, 0, 6.1, kAcc}), part("a", Path().M(16, 2).L(16, 30))});
}
QString patternRectIcon()
{
    const Cam c{16, 11.5};
    const double s = 6.4, p = 9;
    auto at = [&](int i, int j, const Tones& t = kGrey) { return box(c, i * p, i * p + s, j * p, j * p + s, 0, s, t); };
    return join({at(0, 0, kAcc), at(1, 0), at(0, 1), at(1, 1)});
}
QString patternCircIcon()
{
    // Six cubes round an axis, on a ring; the first in the accent.
    const Cam c{16, 15.5};
    const double s = 4.6, R = 9.6, h = s / 2;
    const QPointF mid = c.at({0, 0, 0});
    struct Q {
        double x, y;
        bool seed;
    };
    std::vector<Q> qs;
    for (int k = 0; k < 6; ++k) {
        const double t = (45 + 60 * k) * kPi / 180;
        qs.push_back({R * std::cos(t), R * std::sin(t), k == 0});
    }
    std::sort(qs.begin(), qs.end(), [](const Q& a, const Q& b) { return a.x + a.y < b.x + b.y; });
    QStringList out{part("q", Path().E(mid.x(), mid.y(), R * kIsoA, R * kIsoB)), part("p", Path().O(mid.x(), mid.y(), 1.7))};
    for (const Q& q : qs)
        out << box(c, q.x - h, q.x + h, q.y - h, q.y + h, 0, s, q.seed ? kAcc : kGrey);
    return join(out);
}
QString patternPathIcon()
{
    // Three cubes along a curve, the first in the accent.
    const double s = 6.2;
    QStringList out{part("q", Path().M(2.5, 29.5).C(9, 29, 10, 20, 16, 19).C(22, 18, 23, 9, 29.5, 8.5))};
    out << box({7, 17.5}, 0, s, 0, s, 0, s, kAcc) << box({16, 12}, 0, s, 0, s, 0, s) << box({25, 6.5}, 0, s, 0, s, 0, s);
    return join(out);
}
QString combineIcon()
{
    const Cam c{13.4, 14.5};
    return join({box(c, 0, 10, 0, 10, 0, 10), box(c, 6, 16, 0, 10, 0, 10, kAcc)});
}
QString splitBodyIcon()
{
    // Two halves apart, the cut face of the far one in the accent.
    return join({box(kIso, 0, 5.4, 0, kS, 0, kS, {"h", "m", "g"}), box(kIso, 8.1, kS, 0, kS, 0, kS)});
}
QString splitFaceIcon()
{
    const Cam& c = kIso;
    const double m = kS / 2;
    return join({cube(kGrey), part("g3", c.poly({{0, m, kS}, {kS, m, kS}, {kS, kS, kS}, {0, kS, kS}})),
                 part("e", c.poly({{0, m, kS}, {kS, m, kS}, {kS, kS, kS}, {0, kS, kS}})), part("a", Path().M(c.at({0, m, kS})).L(c.at({kS, m, kS})))});
}
QString offsetFaceIcon()
{
    // The top face lifted off its block.
    const Cam c{16, 16};
    const double z = 6, up = 12.5;
    Path guides;
    for (const P3& p : {P3{0, kS, 0}, P3{kS, kS, 0}, P3{kS, 0, 0}})
        guides.M(c.at({p.x, p.y, z})).L(c.at({p.x, p.y, up}));
    const std::vector<P3> face{{0, 0, up}, {kS, 0, up}, {kS, kS, up}, {0, kS, up}};
    return join({box(c, 0, kS, 0, kS, 0, z), part("d", guides), part("g3", c.poly(face)), part("e", c.poly(face))});
}
QString replaceFaceIcon()
{
    // The top replaced by a slanted one; where it was, dashed.
    const Cam& c = kIso;
    return join({prism(c, {Ax::X, {{0, 0}, {kS, 0}, {kS, 6}, {0, 12.5}}, 0, kS, kGrey, nullptr, {2}}),
                 part("ed", c.poly({{0, 0, kS}, {kS, 0, kS}, {kS, kS, kS}, {0, kS, kS}}))});
}
QString moveIcon()
{
    const Cam& c = kIso;
    const double a = 3.25, b = 10.25, m = (a + b) / 2;
    const QPointF top = c.at({m, m, b}), right = c.at({b, m, m}), left = c.at({m, b, m});
    const Arrow up = arrowParts({top, {16, 1.6}}, true), x = arrowParts({right, right + QPointF(kCos30, 0.5) * 11.5}, true),
                y = arrowParts({left, left + QPointF(-kCos30, 0.5) * 11.5}, true);
    return join({box(c, a, b, a, b, a, b), up.cut, x.cut, y.cut, up.draw, x.draw, y.draw});
}
QString scaleIcon()
{
    const Cam& c = kIso;
    const double s = 6.5;
    Path big;
    big.poly({c.at({0, 0, kS}), c.at({kS, 0, kS}), c.at({kS, 0, 0}), c.at({kS, kS, 0}), c.at({0, kS, 0}), c.at({0, kS, kS})}, true);
    return join({part("d", big), box(c, 0, s, 0, s, 0, s), arrow(c.at({s, 0, s}).x() + 0.8, c.at({s, 0, s}).y() - 0.5, 28.5, 8, true)});
}
QString alignIcon()
{
    // A short body raised to the top of a tall one: the level dashed across, an arrow up to it.
    const Cam c{16, 17};
    const double top = 12.5;
    const QPointF from = c.at({10.5, 3, 5.5}), to = c.at({10.5, 3, top});
    return join({box(c, 0, 6, 7.5, kS, 0, top), box(c, 7.5, kS, 0, 6, 0, 5.5, kAcc),
                 part("d", c.poly({{6, 0, top}, {kS, 0, top}, {kS, 6, top}, {7.5, 6, top}}, false)), arrow(from.x(), from.y(), to.x(), to.y(), true)});
}
QString primitiveBox() { return cube(kAcc); }
QString bodyIcon() { return cube(kGrey); }
QString ribIcon()
{
    // An L of a base and a back wall, and the rib between them.
    return join({prism(kIso, {Ax::Y, {{0, 0}, {kS, 0}, {kS, 3}, {3, 3}, {3, kS}, {0, kS}}, 0, kS}),
                 prism(kIso, {Ax::Y, {{3, 3}, {12.5, 3}, {3, 12.5}}, 5.9, 7.7, kAcc})});
}
QString webIcon()
{
    // Two thin walls standing on a slab.
    return join({box(kIso, 0, kS, 0, kS, 0, 3.4), box(kIso, 1, 12.5, 2.2, 4.4, 3.4, 10, kAcc), box(kIso, 1, 12.5, 9.1, 11.3, 3.4, 10, kAcc)});
}
QString embossIcon()
{
    // A raised letter L on a slab.
    const std::vector<V2> ell{{1.8, 1.8}, {6.2, 1.8}, {6.2, 7.3}, {11.7, 7.3}, {11.7, 11.7}, {1.8, 11.7}};
    return join({box(kIso, 0, kS, 0, kS, 0, 5), prism(kIso, {Ax::Z, ell, 5, 9, kAcc})});
}
QString threadIcon()
{
    // A grey rod with a helix round its front.
    const Cam c{16, 16};
    const double r = 6.6, a = r * kIsoA, b = r * kIsoB;
    QStringList out{cylinder(c, kS / 2, kS / 2, r, 0, kS, kGrey)};
    Path helix;
    for (int k = 0; k < 3; ++k) {
        const double y0 = 14.4 + k * 4.6;
        std::vector<QPointF> ps;
        for (int i = 0; i <= 16; ++i) {
            const double t = kPi * i / 16;
            ps.push_back({16 - a * std::cos(t), y0 + b * std::sin(t) - 2.3 * i / 16});
        }
        helix.poly(ps);
    }
    out << part("a", helix);
    return join(out);
}
QString coilIcon()
{
    // A spring: a round bar on a helix, the back of each turn first.
    const double a = 10.5, b = 4.6, pitch = 5.8, top = 8;
    auto turn = [&](int k, bool front) {
        std::vector<QPointF> ps;
        for (int i = 0; i <= 18; ++i) {
            const double t = (front ? 0 : kPi) + kPi * i / 18, u = k + (front ? 0.0 : 0.5) + 0.5 * i / 18;
            ps.push_back({16 + a * std::cos(t), top + pitch * u + b * std::sin(t)});
        }
        return Path().poly(ps);
    };
    QStringList out;
    for (int k = 0; k < 3; ++k)
        out << part("tA3.2", turn(k, false));
    for (int k = 0; k < 3; ++k)
        out << part("tA3.2", turn(k, true));
    return join(out);
}
QString spurGearIcon()
{
    // A spur gear lying flat, in the accent (what the tool makes): nine teeth, a bore through it.
    const double cx = kS / 2, cy = kS / 2, ro = 7.7, rr = 5.6, z0 = 4.2, z1 = 9;
    const int teeth = 9;
    std::vector<V2> ps;
    for (int k = 0; k < teeth; ++k) {
        const double a = 2 * kPi * k / teeth, p = 2 * kPi / teeth;
        for (const auto& [f, r] : {std::pair{-0.27, rr}, {-0.13, ro}, {0.13, ro}, {0.27, rr}})
            ps.push_back({cx + r * std::cos(a + f * p), cy + r * std::sin(a + f * p)});
    }
    const QPointF top = kIso.at({cx, cy, z1});
    const double hr = 2.2;
    const QString bore = Path().E(top.x(), top.y(), hr * kIsoA, hr * kIsoB);
    return join({prism(kIso, {Ax::Z, ps, z0, z1, kAcc}), part("v", bore), part("e", bore)});
}
QString helixIcon()
{
    // A helix as a curve (Construct's way: a grey reference, one accent result): round a dashed axis, the back of each
    // turn dim, the front in the accent.
    const double a = 9.5, b = 3.6, pitch = 6.6, top = 6.2;
    auto half = [&](int k, bool front) {
        std::vector<QPointF> ps;
        for (int i = 0; i <= 18; ++i) {
            const double t = (front ? 0 : kPi) + kPi * i / 18, u = k + (front ? 0.0 : 0.5) + 0.5 * i / 18;
            ps.push_back({16 + a * std::cos(t), top + pitch * u + b * std::sin(t)});
        }
        return Path().poly(ps);
    };
    QStringList out{part("d", Path().M(16, 2.5).L(16, 29.5))};
    for (int k = 0; k < 3; ++k)
        out << part("q", half(k, false));
    for (int k = 0; k < 3; ++k)
        out << part("a", half(k, true));
    return join(out);
}
QString projectedCurveIcon()
{
    return join({part("g2", Path().M(3, 16).L(18, 11).L(29, 20).L(14, 27).Z()),
                 part("e", Path().M(3, 16).L(18, 11).L(29, 20).L(14, 27).Z()),
                 part("q", Path().M(7, 5).C(12, 1, 19, 9, 25, 5)),
                 part("d", Path().M(7, 6).L(7, 17).M(25, 6).L(25, 20)),
                 part("a", Path().M(7, 18).C(12, 12, 19, 24, 25, 20))});
}
QString torusIcon()
{
    const double cx = 16, cy = 14, a = 13, b = 7.6, drop = 4, ha = 5.4, hb = 2.9;
    const QString band = Path().E(cx, cy + drop, a, b);
    const QString outline = Path().M(cx - a, cy).A(a, b, false, true, cx + a, cy).L(cx + a, cy + drop)
                                .A(a, b, false, true, cx - a, cy + drop).Z().E(cx, cy - 0.4, ha, hb);
    const double dd = 2.6, x = ha * std::sqrt(1 - std::pow(dd / (2 * hb), 2));
    const QString through = Path().M(cx - x, cy - 0.4 + dd / 2).A(ha, hb, false, true, cx + x, cy - 0.4 + dd / 2)
                                .A(ha, hb, false, true, cx - x, cy - 0.4 + dd / 2).Z();
    return join({part("g2", band), part("g", Path().E(cx, cy, a, b)), part("g3", Path().E(cx, cy - 1.2, a - 2.4, b - 1.6)),
                 part("g2", Path().E(cx, cy - 0.4, ha, hb)), part("v", through), part("e", outline)});
}
QString thickenIcon()
{
    // An arched sheet made thick, pushed out along its normal.
    const Cam c{16, 17};
    std::vector<V2> ps;
    for (int i = 0; i <= 10; ++i)
        ps.push_back({kS * i / 10, archZ(kS * i / 10, 0, 3), i > 0 && i < 10});
    for (int i = 10; i >= 0; --i)
        ps.push_back({kS * i / 10, archZ(kS * i / 10, 3.4, 3), i > 0 && i < 10});
    const QPointF top = c.at({kS / 2, kS / 2, 6.4});
    return join({prism(c, {Ax::Y, ps, 0, kS, kAcc}), arrow(top.x(), top.y(), top.x(), 2, true)});
}
QString boundaryFillIcon()
{
    // The body that fills between two plates.
    const Cam& c = kIso;
    return join({box(c, 0, kS, 0, kS, 0, 2.2), box(c, 2.2, 11.3, 2.2, 11.3, 2.2, 10.6, kAcc), box(c, 0, kS, 0, kS, 10.6, 12.8)});
}
QString baseFeatureIcon()
{
    // A body with no history: its creases dashed.
    const Cam& c = kIso;
    Path creases;
    creases.M(c.at({0, kS, kS})).L(c.at({kS, kS, kS})).L(c.at({kS, 0, kS})).M(c.at({kS, kS, kS})).L(c.at({kS, kS, 0}));
    Path hull;
    hull.poly({c.at({0, 0, kS}), c.at({kS, 0, kS}), c.at({kS, 0, 0}), c.at({kS, kS, 0}), c.at({0, kS, 0}), c.at({0, kS, kS})}, true);
    return join({convex(c, boxFaces(0, kS, 0, kS, 0, kS), kGrey, nullptr), part("e", hull), part("ed", creases)});
}
QString silhouetteIcon(bool split)
{
    if (!split)
        return join({sphere(16, 16, 12, kGrey), part("a", Path().O(16, 16, 12.6))});
    // The ball cut along its outline seen from above: the lower half in the accent.
    const double r = 12.5, b = 4.4;
    const QString lower = Path().M(16 - r, 16).A(r, b, false, false, 16 + r, 16).A(r, r, false, true, 16 - r, 16).Z();
    return join({sphere(16, 16, r, kGrey), part("g", lower), part("e", Path().O(16, 16, r).M(16 - r, 16).A(r, b, false, false, 16 + r, 16))});
}
QString physicalMaterialIcon()
{
    // A grey ball and a weight.
    return join({sphere(13.5, 13.5, 10.5, kGrey), part("W", Path().M(19, 19.5).L(27, 19.5).L(29.5, 29.5).L(16.5, 29.5).Z()),
                 part("g", Path().M(19, 19.5).L(27, 19.5).L(29.5, 29.5).L(16.5, 29.5).Z()),
                 part("e", Path().M(19, 19.5).L(27, 19.5).L(29.5, 29.5).L(16.5, 29.5).Z()), part("v", Path().O(23, 23.6, 1.4))});
}

// ---- Sheet metal: a sheet 2.2 thick -----------------------------------------------------------

constexpr double kT = 2.2;
std::vector<V2> slab(double x0, double x1, double z0 = 0) { return {{x0, z0}, {x1, z0}, {x1, z0 + kT}, {x0, z0 + kT}}; }

QString flangeIcon()
{
    // A plate and the flange standing up off its edge.
    return join({prism(kIso, {Ax::Y, slab(0, kS - kT), 0, kS}),
                 prism(kIso, {Ax::Y, {{kS - kT, 0}, {kS, 0}, {kS, kS}, {kS - kT, kS}}, 0, kS, kAcc})});
}
QString contourFlangeIcon()
{
    // A sheet along an open profile: a channel.
    const double t = kT, h = 10.5;
    return prism(kIso, {Ax::Y, {{0, 0}, {kS, 0}, {kS, h}, {kS - t, h}, {kS - t, t}, {t, t}, {t, h}, {0, h}}, 0, kS, kAcc});
}
// A sheet bent up off a grey plate (x from x0 to x0 + flat, z 0..kT): a round bend through `angle` degrees and a leg
// `leg` long beyond it, both in the accent, rising towards the back (-x) so that the leg's face is towards the eye.
QString bentSheet(const Cam& c, double x0, double flat, double angle, double leg, double r = 2.2)
{
    auto back = [&](std::vector<V2> ps) {
        for (V2& p : ps)
            p.u = 2 * x0 - p.u;
        return ps;
    };
    const double R = r + kT, end = -90 + angle;
    auto pt = [&](double rad, double deg) { return V2{x0 + rad * std::cos(deg * kPi / 180), R + rad * std::sin(deg * kPi / 180)}; };
    std::vector<V2> bend;
    for (int k = 0; k <= 8; ++k) {
        V2 p = pt(R, -90 + angle * k / 8);
        p.round = k > 0 && k < 8;
        bend.push_back(p);
    }
    for (int k = 8; k >= 0; --k) {
        V2 p = pt(r, -90 + angle * k / 8);
        p.round = k > 0 && k < 8;
        bend.push_back(p);
    }
    const double tx = -std::sin(end * kPi / 180), tz = std::cos(end * kPi / 180);
    const V2 po = pt(R, end), pi = pt(r, end);
    const std::vector<V2> legPts{po, {po.u + tx * leg, po.v + tz * leg}, {pi.u + tx * leg, pi.v + tz * leg}, pi};
    return join({prism(c, {Ax::Y, back(slab(x0 - flat, x0)), 0, kS}), prism(c, {Ax::Y, back(bend), 0, kS, kAcc}),
                 prism(c, {Ax::Y, back(legPts), 0, kS, kAcc})});
}
QString bendIcon()
{
    // A plate bent up 50 degrees along a line.
    return bentSheet({14, 15}, 6, 8, 50, 10);
}
QString unfoldIcon(bool refold)
{
    // Refold: the flange bent up, an arrow turning it up about the bend. Unfold: the flange laid flat, the arrow turning it down.
    const Cam c{14.5, 16.5};
    const double x0 = 6.5, r = 2.2, R = r + kT, rho = 7;
    std::vector<QPointF> path;
    for (int i = 0; i <= 14; ++i) {
        const double t = (12 + 70.0 * i / 14) * kPi / 180;
        path.push_back(c.at({x0 - 1 - rho * std::cos(t), kS * 0.55, R + 1 + rho * std::sin(t)}));
    }
    if (!refold) {
        std::reverse(path.begin(), path.end());
        return join({prism(c, {Ax::Y, slab(x0, kS), 0, kS}), prism(c, {Ax::Y, slab(-3.5, x0), 0, kS, kAcc}), arrowAlong(path, true)});
    }
    return join({bentSheet(c, x0, kS - x0, 90, 8.5, r), arrowAlong(path, true)});
}
QString flatPatternIcon()
{
    // The flat sheet of a box: a cross, its bends dashed.
    const double e1 = 16, a = 5.2, b = e1 - 5.2, z = 1.6;
    const std::vector<V2> cross{{a, 0}, {b, 0}, {b, a}, {e1, a}, {e1, b}, {b, b}, {b, e1}, {a, e1}, {a, b}, {0, b}, {0, a}, {a, a}};
    const Cam c{16, 9.6};
    return join({prism(c, {Ax::Z, cross, 0, z, kAcc}), part("D", c.poly({{a, a, z}, {b, a, z}, {b, b, z}, {a, b, z}}))});
}

// ---- Surfaces and meshes ------------------------------------------------------------------------

QString patchIcon() { return sheet("g", "g3"); }
QString surfaceTrimIcon()
{
    // A sheet with its near corner trimmed off along a line across it: where it was, dashed.
    const double a = kE * 0.38;
    std::vector<QPointF> cutLine = sheetLine(kE, a, a, kE), edges = sheetLine(a, kE, kE, kE, 8), side = sheetLine(kE, kE, kE, a, 1);
    edges.insert(edges.end(), side.begin() + 1, side.end());
    std::vector<QPointF> off = cutLine;
    off.insert(off.end(), edges.begin() + 1, edges.end());
    return join({sheet("m", "h"), part("W", Path().poly(off, true)), part("ed", Path().poly(edges)), part("a", Path().poly(cutLine))});
}
QString surfaceUntrimIcon()
{
    // A sheet whose hole is filled back.
    std::vector<QPointF> hole;
    for (int i = 0; i < 24; ++i) {
        const double t = 2 * kPi * i / 24;
        hole.push_back(onSheet(kE / 2 + 4.6 * std::cos(t), kE / 2 + 4.6 * std::sin(t)));
    }
    return join({sheet("m", "h"), part("g3", Path().poly(hole, true)), part("D", Path().poly(hole, true))});
}
QString surfaceExtendIcon()
{
    // A sheet and the strip it's extended by, outlined dashed, an arrow along it.
    const double x = kE * 0.6;
    std::vector<QPointF> path = sheetLine(x - 2.5, kE / 2, kE - 0.5, kE / 2, 8);
    for (QPointF& p : path)
        p.ry() -= 0.3;
    return join({sheet("g3", "g3", x, kE), sheet("m", "h", 0, x), arrowAlong(path, true)});
}
QString stitchIcon()
{
    // Two sheets with stitches across the seam between them.
    const double m = kE / 2;
    Path st;
    for (double y : {3.0, 8.0, 13.0})
        st.poly(sheetLine(m - 2.4, y, m + 2.4, y, 4));
    return join({sheet("m", "m", 0, m - 0.8), sheet("h", "h", m + 0.8, kE), part("w", st), part("a", st)});
}
// A cube of side s made of triangles: each face cut corner to corner.
QString meshCube(const Cam& c, double s, const Tones& t)
{
    Path d;
    d.M(c.at({0, 0, s})).L(c.at({s, s, s})).M(c.at({0, s, 0})).L(c.at({s, s, s})).M(c.at({s, s, s})).L(c.at({s, 0, 0}));
    return join({box(c, 0, s, 0, s, 0, s, t), part("e", d)});
}
QString tessellateIcon() { return meshCube(kIso, kS, kAcc); }
QString meshPatch(const char* back, const char* front, int n) { return join({sheet(back, front), sheetMesh(n)}); }
QString insertMeshIcon() { return join({meshCube({14, 18}, 11, kGrey), arrow(29.5, 2.5, 22.5, 9.5, true)}); }
QString meshRepairIcon()
{
    // A grey mesh with one triangle filled back in.
    const QString tri = Path().M(onSheet(kE, kE / 2)).L(onSheet(kE, kE)).L(onSheet(kE / 2, kE)).Z();
    return join({meshPatch("m", "h", 2), part("g", tri), part("e", tri)});
}
QString faceGroupsIcon()
{
    // A mesh in two groups: the far one in the accent, the line between them.
    return join({sheet("g", "g3", 0, kE, 0, kE / 2, nullptr), sheet("m", "h", 0, kE, kE / 2, kE, nullptr), sheetMesh(2),
                 part("e", Path().poly(sheetLoop(0, kE, 0, kE), true)), part("a", Path().poly(sheetLine(0, kE / 2, kE, kE / 2)))});
}
QString planeCutIcon()
{
    // A meshed cube cut by a plane.
    const Cam& c = kIso;
    const double z = 7;
    return join({meshCube(c, kS, kGrey), part("f", c.poly({{-3, -3, z}, {kS + 3, -3, z}, {kS + 3, kS + 3, z}, {-3, kS + 3, z}})),
                 part("a", c.poly({{-3, -3, z}, {kS + 3, -3, z}, {kS + 3, kS + 3, z}, {-3, kS + 3, z}}))});
}
QString convertMeshIcon()
{
    // Facets to a smooth body.
    const Cam c{9, 15};
    const double s = 7;
    Path t;
    t.M(c.at({0, 0, s})).L(c.at({s, s, s})).M(c.at({0, s, 0})).L(c.at({s, s, s})).M(c.at({s, s, s})).L(c.at({s, 0, 0}));
    return join({box(c, 0, s, 0, s, 0, s), part("e", t), arrow(14.5, 15, 19.5, 15), cylinder({25.2, 21}, 0, 0, 4.6, 0, 10, kAcc)});
}

QString curvatureCombIcon()
{
    // A curve with five teeth along its normal, as long as it is curved, and the envelope through their tips.
    const QPointF p0(4, 26), p1(14, 26), p2(22, 20), p3(28, 6);
    auto at = [&](double t) {
        const double m = 1 - t;
        return p0 * (m * m * m) + p1 * (3 * m * m * t) + p2 * (3 * m * t * t) + p3 * (t * t * t);
    };
    auto d1 = [&](double t) {
        const double m = 1 - t;
        return (p1 - p0) * (3 * m * m) + (p2 - p1) * (6 * m * t) + (p3 - p2) * (3 * t * t);
    };
    auto d2 = [&](double t) { return (p2 - p1 * 2 + p0) * (6 * (1 - t)) + (p3 - p2 * 2 + p1) * (6 * t); };
    Path teeth, env, curve;
    std::vector<QPointF> tips, line;
    for (int i = 0; i <= 20; ++i)
        line.push_back(at(i / 20.0));
    for (int i = 0; i < 5; ++i) {
        const double t = 0.1 + 0.2 * i;
        const QPointF d = d1(t), dd = d2(t);
        const double sp = std::hypot(d.x(), d.y()), k = std::abs(d.x() * dd.y() - d.y() * dd.x()) / (sp * sp * sp);
        const QPointF n(d.y() / sp, -d.x() / sp), base = at(t), tip = base + n * (3 + 260 * k);
        teeth.M(base).L(tip);
        tips.push_back(tip);
    }
    return join({part("q", teeth), part("k", curve.poly(line)), part("a", env.poly(tips))});
}

QHash<QString, QString>& icons()
{
    static QHash<QString, QString> m;
    if (!m.isEmpty())
        return m;

    // A plane as a diamond in the view's isometric.
    const QString lower = QStringLiteral("M16 14.5L29 22L16 29.5L3 22z"), upper = QStringLiteral("M16 2.5L29 10L16 17.5L3 10z");
    const QString midPlane = QStringLiteral("M16 8.5L29 16L16 23.5L3 16z");
    const QString cubeLines = QStringLiteral("M16 3L27 9.5V22.5L16 29L5 22.5V9.5zM5 9.5L16 16L27 9.5M16 16V29");
    // A drawing sheet with its title block.
    const QString sheet = QStringLiteral("k:M4 6H28V26H4zM19 26V22H28");

    // ======== Sketch: accent geometry, a wash inside closed shapes, points as dots ========
    m["line"] = "a:M7 25L25 7;p:O7 25 1.7 O25 7 1.7";
    m["line-mid"] = "a:M5 27L27 5;p:O16 16 2.6 O27 5 1.7";
    m["rect"] = "s:M6 9H26V23H6z;p:O6 23 1.7 O26 9 1.7";
    m["rect-center"] = "s:M6 9H26V23H6z;d:M6 9L26 23M6 23L26 9;p:O16 16 1.7 O26 9 1.7";
    m["rect3"] = "s:M4 19L18 5L28 15L14 29z;p:O4 19 1.7 O18 5 1.7 O28 15 1.7";
    m["circle"] = "s:O16 16 11;p:O16 16 1.7";
    m["circle2"] = "s:O16 16 11;d:M8.22 23.78L23.78 8.22;p:O8.22 23.78 1.7 O23.78 8.22 1.7";
    m["circle3"] = "s:O16 16 11;p:O16 5 1.7 O6.47 21.5 1.7 O25.53 21.5 1.7";
    m["circle-tangent"] = "k:M3 26H29M6 26L18 5.2;s:O15.53 20.5 5.5;p:O15.53 26 1.7 O10.76 17.75 1.7";
    m["arc3"] = "a:M5 23A11 11 0 0 1 27 23;p:O5 23 1.7 O16 12 1.7 O27 23 1.7";
    m["arc-center"] = "d:M7 25H26M7 25V6;a:M26 25A19 19 0 0 0 7 6;p:O7 25 1.7 O26 25 1.7 O7 6 1.7";
    m["arc-tangent"] = "k:M3 26H13;a:M13 26A13 13 0 0 0 26 13V6;p:O3 26 1.7 O26 6 1.7";
    m["polygon"] = "s:M16 4L26.39 10V22L16 28L5.61 22V10z;p:O16 16 1.7 O16 4 1.7";
    m["ellipse"] = "s:E16 16 12.5 7.5;d:M3.5 16H28.5;p:O16 16 1.7";
    m["slot"] = "s:M10 9H22A7 7 0 0 1 22 23H10A7 7 0 0 1 10 9z;d:M10 16H22;p:O10 16 1.7 O22 16 1.7";
    m["spline"] = "a:M5 25C11 4 21 28 27 7;p:O5 25 1.7 O27 7 1.7";
    m["spline-cv"] = "d:M5 25L11 6L21 26L27 7;a:M5 25C11 6 21 26 27 7;W:N11 6 N21 26;n:N11 6 N21 26;p:O5 25 1.7 O27 7 1.7";
    m["conic"] = "d:M5 25L16 6L27 25;a:M5 25C9.5 11 22.5 11 27 25;pk:O16 6 1.6;p:O5 25 1.7 O27 25 1.7";
    m["point"] = "q:M16 4V10M16 22V28M4 16H10M22 16H28;p:O16 16 2.8";
    m["text"] = "a:M7 27L16 5L25 27M10.6 19H21.4";
    m["mirror2d"] = "d:M16 3V29;k:M4 8L12 12V24H4z;s:M28 8L20 12V24H28z";
    m["pattern2d-circ"] = "q:M14.5 16H17.5M16 14.5V17.5;k:O24.23 11.25 2.6 O24.23 20.75 2.6 O16 25.5 2.6 O7.77 20.75 2.6 O7.77 11.25 2.6;s:O16 6.5 2.6";
    m["pattern2d-rect"] = "k:M13 6H19V12H13zM22.5 6H28.5V12H22.5zM3.5 18H9.5V24H3.5zM13 18H19V24H13zM22.5 18H28.5V24H22.5z;s:M3.5 6H9.5V12H3.5z";
    m["project"] = "d:M9.07 14V24M22.93 14V24M16 18V28;s:M16 20L22.93 24L16 28L9.07 24z;" + box({16, 10}, 0, 8, 0, 8, 0, 8);
    m["intersect"] = join({cube(kGrey), part("a", Path().M(kIso.at({kS / 2, 0, kS})).L(kIso.at({kS / 2, kS, kS})).L(kIso.at({kS / 2, kS, 0})))});
    m["dimension"] = "k:M5 7V25M27 7V25;a:M9 16H23;n:M6.5 16L11.5 13V19zM25.5 16L20.5 13V19z";
    m["fillet2d"] = "d:M6 16V6H16;k:M6 28V16M16 6H28;a:M6 16A10 10 0 0 1 16 6";
    m["chamfer2d"] = "d:M6 15V6H15;k:M6 28V15M15 6H28;a:M6 15L15 6";
    m["trim"] = "k:M4 26L28 4;a:M4 5L16 16;D:M16 16L28 27";
    m["extend"] = "k:M28 3V29;a:M4 16H12;D:M12 16H21;n:M26.5 16L21 12.8V19.2z";
    m["break"] = "k:M16 4V28;a:M3 16H12.5M19.5 16H29;p:O12.5 16 1.7 O19.5 16 1.7";
    m["offset2d"] = "k:M6 27V13A7 7 0 0 1 13 6H27;a:M12 27V15A3 3 0 0 1 15 12H27";
    m["move2d"] = "d:M4 16H14V26H4z;s:M18 6H28V16H18z;" + arrow(9, 21, 20.5, 9.5, true);
    m["copy2d"] = "k:M4 13H17V26H4z;s:M14 5H27V18H14z";
    m["rotate2d"] = "d:M9 9H23V23H9z;s:M16 6.5L25.5 16L16 25.5L6.5 16z;" + arrowAlong(ellipsePts(16, 16, 13, 13, -100, -25, 10));
    m["scale2d"] = "d:M4 4H24V24H4z;s:M4 14H14V24H4z;" + arrow(15, 13, 27, 3);
    m["construction"] = "D:M6 26L26 6;p:O6 26 1.7 O26 6 1.7";
    m["midline"] = "a:M4 16H11M14 16H16M19 16H28;k:M9 9L3 16L9 23M23 9L29 16L23 23";
    m["finish"] = "ok:M6 17L13 24L26 9";

    // ======== Constraints: ink line art with an accent cue ========
    m["c-coincident"] = "k:M4 22H14M14 22L26 9;p:O14 22 2.6";
    m["c-pierce"] = "k:M4 23H28;a:M16 29V4M10 10L16 4L22 10;p:O16 23 3";
    m["c-collinear"] = "k:M4 26L14 16;a:M18 12L28 2";
    m["c-concentric"] = "k:O16 16 11;a:O16 16 5";
    m["c-midpoint"] = "k:M4 24H28;W:M16 23L10.5 13H21.5z;n:M16 23L10.5 13H21.5z";
    m["c-fix"] = "k:M8 15H24V27H8zM11 15V10A5 5 0 0 1 21 10V15;a:M16 19V23";
    m["c-parallel"] = "k:M7 26L15 6;a:M17 26L25 6";
    m["c-perpendicular"] = "k:M4 26H28;a:M16 26V6;q:M16 20H22V26";
    m["c-hv"] = "k:M4 25H20;a:M26 5V21";
    m["c-tangent"] = "k:O16 17 8;a:M4 9H28";
    m["c-curvature"] = "k:M3 25H14;a:M14 25C21 25 26 18 28 5;p:O14 25 1.7";
    m["c-equal"] = "b:M6 11H26;B:M6 21H26";
    m["c-equal-length"] = "e:M3 25C9 4 23 29 29 8;b:M9 10H23;B:M9 16H23";
    m["path-length"] = "a:M4 23L11 10C17 1 24 10 28 22;d:M4 28H28;e:M4 25V31M28 25V31";
    m["c-symmetric"] = "d:M16 3V29;k:M6 8L12 24;a:M26 8L20 24";

    m["sketch"] = "s:M4 9H21V27H4z;p:O 4 9 1.6;p:O 21 27 1.6;p:O 4 27 1.6;"
                  "tA4.6:M28 4L18.2 13.8;h:M19.8 15.4L16.6 12.2L13.6 18.4z;e:M19.8 15.4L16.6 12.2L13.6 18.4z;"
                  "i:M15.1 16.6L14.6 17.5L13.6 18.4L14.5 17.4z";
    m["sketch-feature"] ="k:M2 19L16 11L30 19L16 27z;s:M9 19.5C9 16 18 13 21.5 16.5C24.5 19.5 17 23.5 13 22.5C11 22 9 21 9 19.5z";
    m["component"] = "k:" + cubeLines + ";a:M16 6.5V12.5M13 9.5H19";
    m["base-feature"] = baseFeatureIcon();
    m["extrude"] = extrudeIcon();
    m["revolve"] = revolveIcon();
    m["sweep"] = sweepIcon();
    m["loft"] = loftIcon();
    m["rib"] = ribIcon();
    m["web"] = webIcon();
    m["emboss"] = embossIcon();
    m["hole"] = holeIcon();
    m["thread"] = threadIcon();
    m["box"] = primitiveBox();
    m["cylinder"] = cylinder({16, 22.2}, 0, 0, 8.5, 0, 13.4, kAcc);
    m["sphere"] = sphere(16, 16, 12.5, kAcc);
    m["torus"] = torusIcon();
    m["coil"] = coilIcon();
    m["spur-gear"] = spurGearIcon();
    m["helix"] = helixIcon();
    m["projected_curve"] = projectedCurveIcon();
    m["curve"] = "a:M4 25C4 9 17 29 18 13C19 2 29 4 28 14;p:O4 25 1.6 O28 14 1.6";
    m["equation_curve"] = "q:M5 4V27H29;a:M5 19C9 3 13 3 17 16C21 29 25 29 29 10";
    m["composite_curve"] = "e:M3 25L11 13;a:M11 13C15 3 23 4 28 13;e:M28 13L24 27;p:O11 13 2 O28 13 2";
    m["curve_through_xyz"] = "q:M5 4V27H29;d:M5 27L16 16;a:M5 23C12 4 22 29 28 7;p:O5 23 2 O16 17 2 O28 7 2";
    m["curve_through_points"] = "a:M3 25C8 8 16 31 22 12L29 5;p:O3 25 2 O12 19 2 O22 12 2 O29 5 2";
    m["intersection_curve"] = "h:M3 10L17 3L28 17L14 24z;e:M3 10L17 3L28 17L14 24z;d:M4 25L18 18L28 24;A:M10 6L23 21";
    m["face_curves"] = "h:M3 13L18 5L29 19L14 27z;e:M3 13L18 5L29 19L14 27z;a:M7 18L22 10M10 23L26 15M8 10L19 24M13 7L24 22";
    m["spline_on_surface"] = "h:M3 13C12 4 18 16 29 7L28 23C18 31 12 19 4 27z;e:M3 13C12 4 18 16 29 7L28 23C18 31 12 19 4 27z;A:M7 23C9 9 21 25 25 12;p:O7 23 1.5 O25 12 1.5";
    m["offset_on_surface"] = "q:M3 12L17 4L29 20L15 28z;k:M7 15C13 6 18 23 24 17;a:M8 21C14 12 19 29 25 23;" + arrow(17, 16, 18, 23);
    m["boundary_surface"] = "g3:M3 11C11 16 16 3 24 6L29 21C19 18 16 31 8 27z;a:M3 11C11 16 16 3 24 6M8 27C16 31 19 18 29 21;k:M3 11L8 27M24 6L29 21M5 18C13 23 18 10 27 14";
    m["ruled_surface"] = "g3:M4 10C11 19 21 2 28 10L28 25C21 17 11 31 4 25z;e:M4 10C11 19 21 2 28 10L28 25C21 17 11 31 4 25z;a:M4 10V25M10 13V28M16 9V24M22 7V22M28 10V25";
    m["surface_advanced"] = "h:M3 12L16 4L29 12L16 29z;e:M3 12L16 4L29 12L16 29z;a:M4 12C12 20 20 1 28 12M9 22C12 12 22 22 24 19";
    m["surface_flatten"] = "h:M3 5C9 1 15 13 20 6L20 15C14 21 9 9 3 14z;e:M3 5C9 1 15 13 20 6L20 15C14 21 9 9 3 14z;g3:M9 23L21 17L30 23L18 29z;e:M9 23L21 17L30 23L18 29z;" + arrow(26, 7, 26, 18);
    m["mounting_boss"] = cylinder({16, 21}, 0, 0, 5.2, 0, 13, kAcc) + ";K:E16 8 2.5 1.5;tA2.5:M11 16L4 24M21 16L28 24M16 22V29";
    m["dome"] = "g3:M4 22C4 1 28 1 28 22C23 28 9 28 4 22z;e:M4 22C4 1 28 1 28 22C23 28 9 28 4 22z;q:M4 22C10 17 22 17 28 22;a:M16 6C10 12 10 21 16 26";
    m["vent"] = "h:M3 11L17 3L29 11L15 19z;l:M15 19L29 11V22L15 30z;m:M3 11L15 19V30L3 22z;e:M3 11L17 3L29 11V22L15 30L3 22zM3 11L15 19L29 11M15 19V30;k:M8 11L18 6M12 14L23 8M7 18L11 20M7 22L11 24M19 20L26 16M19 24L26 20";
    m["flex"] = "g3:M4 25C4 7 14 4 27 9L23 15C15 11 10 16 10 28z;e:M4 25C4 7 14 4 27 9L23 15C15 11 10 16 10 28z;q:M4 25L10 28M8 12L13 17M17 7L17 13;" + arrow(18, 24, 26, 19);
    m["freeform"] = "h:M3 24C5 14 10 27 16 9C20 0 25 11 29 15L25 28C16 25 12 34 3 24z;e:M3 24C5 14 10 27 16 9C20 0 25 11 29 15L25 28C16 25 12 34 3 24z;a:M7 25C12 21 15 30 20 12M15 28L25 23;p:O16 9 2 O20 12 2";
    m["indent"] = "h:M3 13L17 5L29 13L15 21z;m:M3 13L15 21V29L3 21z;l:M15 21L29 13V21L15 29z;e:M3 13L17 5L29 13V21L15 29L3 21zM3 13L15 21L29 13M15 21V29;g2:M10 13L17 9L23 13L16 17z;e:M10 13L17 9L23 13L16 17z;" + arrow(17, 2, 17, 12);
    m["lip_groove"] = "h:M3 10L17 3L29 10L15 17z;e:M3 10L17 3L29 10L15 17z;a:M8 10L17 6L24 10L15 14z;q:M3 22L17 15L29 22L15 29z;A:M8 22L17 18L24 22L15 26z;d:M3 12V20M29 12V20";
    m["snap_hook"] = "g:M8 28V8L20 2L27 10L19 15L16 12V24z;g2:M16 24L20 26L20 16L29 11L27 10L19 15L16 12z;e:M8 28V8L20 2L27 10L29 11L20 16V26L16 24zM8 8L16 12M16 12L19 15";
    m["enclosure"] = "h:M3 11L16 4L29 11L16 18z;m:M3 11V23L16 30V18z;l:M16 18L29 11V23L16 30z;e:M3 11L16 4L29 11V23L16 30L3 23zM3 11L16 18L29 11M16 18V30;A:M3 17L16 24L29 17";
    m["shape_tools"] = "h:M4 11L16 4L28 11L16 18z;m:M4 11V24L16 29V18z;l:M16 18L28 11V24L16 29z;e:M4 11L16 4L28 11V24L16 29L4 24zM4 11L16 18L28 11;A:M7 22C14 9 19 29 25 17";
    m["fill_pattern"] = "q:M3 3H29V29H3z;s:M7 7H12V12H7zM20 7H25V12H20zM13 14H18V19H13zM7 22H12V27H7zM20 22H25V27H20z";
    m["variable_pattern"] = "s:M3 22H9V28H3zM12 17H19V28H12zM22 9H30V28H22z;" + arrow(4, 15, 26, 3);
    m["sketch_pattern"] = "d:M5 24L12 8L26 17L19 27;k:M3 22H7V26H3z;a:M9 5H15V11H9zM23 14H29V20H23zM16 24H22V30H16z;p:O5 24 1 O12 8 1 O26 17 1 O19 27 1";
    m["table_pattern"] = "k:M3 3H22V20H3zM3 9H22M3 15H22M10 3V20M16 3V20;s:M13 23H19V29H13zM23 23H29V29H23z;a:M25 7L29 11L25 15";
    m["pipe"] = pipeIcon();
    m["pattern-rect"] = patternRectIcon();
    m["pattern-circ"] = patternCircIcon();
    m["pattern-path"] = patternPathIcon();
    m["mirror"] = mirrorIcon();
    m["thicken"] = thickenIcon();
    m["boundary-fill"] = boundaryFillIcon();

    // ======== Modify ========
    m["presspull"] = pressPullIcon();
    m["fillet"] = filletIcon();
    m["chamfer"] = chamferIcon();
    m["shell"] = shellIcon();
    m["draft"] = draftIcon();
    m["scale"] = scaleIcon();
    m["combine"] = combineIcon();
    m["offset-face"] = offsetFaceIcon();
    m["replace-face"] = replaceFaceIcon();
    m["split-face"] = splitFaceIcon();
    m["split-body"] = splitBodyIcon();
    m["silhouette-split"] = silhouetteIcon(true);
    m["move"] = moveIcon();
    m["align"] = alignIcon();
    m["delete"] = "x:M8 8L24 24M24 8L8 24";
    m["appearance"] = "k:M16 3C16 3 6 14 6 20A10 10 0 0 0 26 20C26 14 16 3 16 3z;a:M11 20A5 5 0 0 0 16 25";
    m["physical-material"] = physicalMaterialIcon();
    m["manage-materials"] = "k:O10 10 6.5 O22 10 6.5;a:O16 22 6.5";
    m["params"] = "k:M15 6C11 5 10 8 10 11V26M6 13H14;a:M18 15L27 26M27 15L18 26";
    m["compute"] = "k:M26 16A10 10 0 1 1 22 8;a:M22 3V9H16";

    // ======== Assemble ========
    m["joint"] = "k:M6 13A10 10 0 0 0 26 13M16 23V30M16 8V2;A:O16 13 5";
    m["joint-lock"] = "k:M9 14V9A7 7 0 0 1 23 9V14;A:M6 14H26V29H6z;k:O16 20 1.8 M16 22V25";
    m["joint-unlock"] = "k:M23 14V9A7 7 0 0 0 9 9;A:M6 14H26V29H6z;k:O16 20 1.8 M16 22V25";
    m["mate"] = "k:M4 6H18V14H4zM14 18H28V26H14z;A:M11 14V18M21 14V18";
    m["joint-asbuilt"] = "d:M6 13A10 10 0 0 0 26 13;k:M16 23V30M16 8V2;A:O16 13 5";
    m["joint-origin"] = "k:M16 16L16 4M16 16L27 22M16 16L5 22;p:O16 16 2.6";
    m["rigid-group"] = "k:M4 5H15V16H4zM17 16H28V27H17z;a:M15 16L17 16M12 19V24H17M15 8H20V13";
    m["drive-joints"] = "k:M6 15A10 10 0 0 0 26 15M16 25V30;A:O16 15 5;" + arrowAlong(ellipsePts(16, 9, 8, 5.5, 200, 340, 12));
    m["motion-link"] = "k:O9 19 6.5 O23 13 6.5;a:M9 19L23 13;p:O9 19 1.7 O23 13 1.7";
    m["contact-sets"] = "k:M4 9H15V23H4zM17 9H28V23H17z;a:M16 4V28";
    m["capture-position"] = "d:M4 12H15V23H4z;k:M17 6H28V17H17z;a:M15 17L19 13M17 21L21 25L28 18";
    m["revert-position"] = "d:M17 6H28V17H17z;k:M4 12H15V23H4z;a:M26 27H12M15 24L12 27L15 30M26 27V21";
    // The timeline's Position (a captured one): a part held where it was put, a pin on it.
    m["position"] = "k:M4 13H17V26H4z;a:M23 3A5.5 5.5 0 0 1 28.5 8.5C28.5 13 23 19 23 19C23 19 17.5 13 17.5 8.5A5.5 5.5 0 0 1 23 3z;p:O23 8.5 1.8";
    // Save Pose: a jointed arm, a bookmark kept on it.
    m["save-pose"] = "k:M5 27L13 17L25 21;p:O13 17 1.8 O5 27 1.8 O25 21 1.8;a:M19 3H28V13L23.5 10L19 13z";
    // Replace Component: one part out, another in its place.
    m["replace-component"] = "k:M4 4H14V14H4z;d:M18 18H28V28H18z;a:M17 9C21.5 9 23 10.5 23 15M15 23C10.5 23 9 21.5 9 17"
                             "M20.5 12.5L23 15.5L25.5 12.5M6.5 19.5L9 16.5L11.5 19.5";
    m["motion-study"] ="k:M4 26H28M4 26V4;a:M8 22C14 22 14 8 20 8C23 8 24 12 27 12;p:O8 22 1.7";

    // ======== Construct: grey references, one accent result ========
    m["plane"] = "s:" + midPlane;
    m["plane-offset"] = QStringLiteral("d:%1;s:%2").arg(lower, upper);
    m["plane-angle"] = "k:M3 23L16 16L29 23L16 30z;s:M16 23L27 14V3L16 12z;a:M21 26A8 8 0 0 0 24 19";
    m["plane-tangent"] = "k:E11 9 7 4 M4 9V23A7 4 0 0 0 18 23V9;s:M18 5L27 1V24L18 28z";
    m["plane-mid"] = QStringLiteral("d:M16 2L29 9L16 16L3 9zM16 16L29 23L16 30L3 23z;s:%1").arg(midPlane);
    m["plane-2edges"] = "s:M5 24L14 3L27 8L18 29z;k:M5 24L14 3M18 29L27 8";
    m["plane-3points"] = "s:M4 22L16 5L28 24z;p:O4 22 1.7 O16 5 1.7 O28 24 1.7";
    m["plane-path"] = "k:M3 28C8 14 18 8 29 6;s:M9 9L20 3V19L9 25z;p:O14.5 11.5 1.7";
    m["axis"] = "k:E16 9 8 4.6 M8 9V23A8 4.6 0 0 0 24 23V9;D:M16 2V30";
    m["axis-point"] = "k:M3 22L16 15L29 22L16 29z;a:M16 22V2;p:O16 22 1.7";
    m["axis-2planes"] = "k:M3 11L16 4L29 11L16 18zM3 22L16 15L29 22L16 29z;D:M3 16.5H29";
    m["axis-2points"] = "D:M5 27L27 5;p:O9 23 1.7 O23 9 1.7";
    m["axis-edge"] = "k:M16 3L27 9.5V22.5L16 29L5 22.5V9.5zM5 9.5L16 16L27 9.5;a:M16 16V29";
    m["point3d"] = "k:" + cubeLines + ";p:O16 16 2.6";
    m["point-2edges"] = "k:M4 26L28 6M4 6L28 26;p:O16 16 2.6";
    m["point-3planes"] = "k:M3 11L16 4L29 11L16 18zM16 4V30M3 22L16 29L29 22;p:O16 16 2.6";
    m["point-center"] = "k:E16 16 12 7.5;p:O16 16 2.6";
    m["point-path"] = "k:M3 26C9 26 12 8 29 6;p:O13.2 15.6 2.6";

    // ======== Inspect ========
    m["measure"] = "k:M4 21L21 4L28 11L11 28z;a:M9 16L12 19M13 12L17 16M17 8L20 11";
    {
        const Cam c{16, 15};
        m["interference"] = join({box(c, 0, 9, 0, 9, 3, 12), box(c, 4.5, 13.5, 4.5, 13.5, 0, 9), box(c, 4.5, 9, 4.5, 9, 3, 9, kAcc)});
    }
    m["curvature-comb"] = curvatureCombIcon();
    m["weld-member"] = "k:M4 22L22 4L28 10L10 28z;a:M9 20L20 9";
    m["weld-gusset"] = "k:M5 5V27H27;a:M5 27L5 11L21 27z";
    m["weld-cap"] = "k:M6 10H22V22H6z;a:M22 7H27V25H22z";
    m["mold-tool"] = "k:M4 5H28V27H4z;a:M4 16H28;n:O16 16 6";
    m["mold-undercut"] = "k:M6 26V6H26V26;a:M6 13H14V19H6;n:M16 3V9M13 6L16 3L19 6";
    m["sheet-check"] = "k:M4 9H28V26H4z;a:O11 17.5 3;n:M17 18L20.5 22L27 13";   // a plate, a hole, a tick: Sheet Metal Check
    m["timeline-flatten"] = "k:M4 22H28M4 27H28;a:M9 5V16M16 5V16M23 5V16";
    m["timeline-group"] = "k:M4 9H28V24H4z;a:M4 9V6H12L14 9";
    m["drawing"] = sheet + ";a:" + Path().poly({{10.5, 14}, {14, 12}, {17.5, 14}, {17.5, 18}, {14, 20}, {10.5, 18}}, true).s + "M10.5 14L14 16L17.5 14M14 16V20";
    m["drawing-base"] = sheet + ";a:M8 10H16V18H8z";
    m["drawing-projected"] = sheet + ";k:M7 9H13V15H7z;a:M17 9H23V15H17z;n:M16 12L14 10.5V13.5z";
    m["drawing-section"] = sheet + ";k:M8 10H17V20H8z;a:M12.5 8V22;n:M12.5 8H16.5L14.5 10z M12.5 22H16.5L14.5 20z";
    m["drawing-detail"] = sheet + ";k:M7 9H14V16H7z;a:O13 15 2.5;s:O21 13 4.5";
    m["drawing-dimension"] = sheet + ";k:M8 9V16M18 9V16;a:M10.5 12.5H15.5;n:M8.5 12.5L11 11V14zM17.5 12.5L15 11V14z";
    m["drawing-overall"] = sheet + ";k:M10 11H18V18H10z;a:M10 8.5H18M7.5 11V18";
    m["drawing-note"] = sheet + ";a:M8 10H17M8 13.5H15M8 17H13";
    m["drawing-balloon"] = sheet + ";k:M11 17L7.5 22;s:O14 13 4";
    m["drawing-bom"] = "k:M4 6H28V26H4z;a:M4 12H28M4 19H28M12 6V26";
    m["drawing-title"] = "k:M4 6H28V26H4z;s:M14 18H28V26H14z;a:M14 22H28M21 18V22";
    m["drawing-pdf"] = "k:M8 4H20L25 9V28H8zM20 4V9H25;" + arrow(16.5, 12, 16.5, 25);
    m["configurations"] = "k:M6 8H26V13H6zM6 19H26V24H6z;a:M10 8V13M10 19V24";
    m["deviation"] = "k:M4 24C10 10 22 10 28 24;a:M4 18C10 4 22 4 28 18;p:O16 11 1.7";
    m["zebra"] = "k:O16 16 12;a:M8 7C14 11 18 11 24 7M4.5 14C12 19 20 19 27.5 14M6 22C13 27 19 27 26 22";
    m["draft-analysis"] = "k:M6 27L10 5H26V27z;a:M10 5L6 27;q:M10 5V27";
    m["curvature-map"] = "k:O16 16 12;f:M16 4A12 12 0 0 1 28 16H16z;a:M16 4A12 12 0 0 1 28 16H16z;p:O16 16 1.7";
    m["accessibility"] = "k:M4 26H28V14H20V21H12V14H4z;" + arrow(16, 2, 16, 13);
    m["min-radius"] = "k:M4 26V16A12 12 0 0 1 16 4H28;" + arrow(16, 16, 8.2, 8.2) + ";p:O16 16 1.7";
    m["section"] = "k:M16 6H5V26H16;d:M16 6H27V26H16;a:M16 2V30";
    m["center-of-mass"] = "k:O16 16 11;g:M16 16V5A11 11 0 0 1 27 16zM16 16V27A11 11 0 0 1 5 16z;a:M16 16V5A11 11 0 0 1 27 16zM16 16V27A11 11 0 0 1 5 16z";
    m["component-colors"] = box({11, 9}, 0, 7, 0, 7, 0, 7, kAcc) + ';' + box({21, 15}, 0, 7, 0, 7, 0, 7) + ";k:M4 29H28";
    m["silhouette"] = silhouetteIcon(false);

    // ======== Insert ========
    m["insert"] = "k:M6 4H20L26 10V28H6zM20 4V10H26;" + arrow(16, 13, 16, 25);
    m["insert-derive"] = "k:M4 5H16V17H4z;" + arrowAlong({{16, 11}, {21, 11.6}, {23.5, 15}, {24, 22}}) + ";d:M16 27H28";
    m["insert-part"] = box({12, 11}, 0, 8, 0, 8, 0, 8) + ";" + arrow(18, 22, 29.5, 22);
    m["insert-mesh"] = insertMeshIcon();
    m["insert-svg"] = "k:M6 4H20L26 10V28H6zM20 4V10H26;a:M10 24C10 15 22 22 22 13";
    m["insert-dxf"] = "k:M6 4H20L26 10V28H6zM20 4V10H26;s:M10 15H22V24H10z";
    m["decal"] = "k:M5 5H27V27H5z;a:M5 22L12 15L18 21L22 17L27 22;p:O20 11 2";
    m["canvas"] = "k:M4 7H28V25H4z;a:M4 20L11 13L17 19L21 15L28 21";

    // ======== Select ========
    m["select"] = "K:M8 4V24L13.5 19L17 27L20.5 25.5L17 18H24z";
    m["select-window"] = "d:M3 3H29V29H3z;K:M11 9V24L15 20.5L18 27L20.5 26L17.5 19.5H22.5z";
    m["select-freeform"] = "d:M5 11C5 3 27 2 27 11C27 18 19 16 16 20C13 24 5 19 5 11z;K:M15 12V27L19 23.5L22 30L24.5 29L21.5 22.5H26.5z";
    m["select-paint"] = "a:M5 22C8 13 12 22 15 13C17 7 22 10 27 5;K:M12 12V27L16 23.5L19 30L21.5 29L18.5 22.5H23.5z";
    m["body"] = bodyIcon();
    // An open sheet, visibly different from the closed solid-body cube at 16 px.
    m["surface-object"] = "A:M3 11C10 2 19 17 29 8L27 24C17 32 9 17 3 26z;e:M3 11C10 2 19 17 29 8L27 24C17 32 9 17 3 26z;a:M3 18C10 9 18 24 28 16";
    m["face"] = "k:M16 3L27 9.5V22.5L16 29L5 22.5V9.5zM5 9.5L16 16L27 9.5M16 16V29;s:M16 3L27 9.5L16 16L5 9.5z";
    m["edge"] = "q:M16 3L27 9.5V22.5L16 29L5 22.5V9.5zM5 9.5L16 16L27 9.5;a:M16 16V29";
    m["select-filter"] = "k:M4 6H28L19 17V27L13 24V17z";
    m["selection-sets"] = "k:M5 4H20V19H5z;W:M12 13H27V28H12z;s:M12 13H27V28H12z";
    m["select-clear"] = "K:M6 4V22L10.5 18L13.5 25L16.5 23.5L13.5 17H19z;x:M20 20L28 28M28 20L20 28";

    // ======== Surface and mesh ========
    m["patch"] = patchIcon();
    m["surface-trim"] = surfaceTrimIcon();
    m["surface-untrim"] = surfaceUntrimIcon();
    m["surface-extend"] = surfaceExtendIcon();
    m["stitch"] = stitchIcon();
    m["tessellate"] = tessellateIcon();
    m["remesh"] = meshPatch("g", "g3", 2);
    m["mesh-repair"] = meshRepairIcon();
    m["face-groups"] = faceGroupsIcon();
    m["mesh-reduce"] = join({meshPatch("g", "g3", 1), arrow(2.5, 2.5, 8, 8), arrow(29.5, 2.5, 24, 8)});
    m["plane-cut"] = planeCutIcon();
    m["convert-mesh"] = convertMeshIcon();

    // ======== Small variants (theme.md 9.4): drawn instead at 20 px and under, where the full picture is busy ========
    // Fewer, bigger parts; the same idea.
    {
        const Cam c{16, 13};
        const double s = 8.5, p = 11;
        auto at = [&](int i, int j, const Tones& t = kGrey) { return box(c, i * p, i * p + s, j * p, j * p + s, 0, s, t); };
        m["pattern-rect@small"] = join({at(0, 0, kAcc), at(1, 0), at(0, 1), at(1, 1)});
    }
    // Seen from above: a ring and four squares round its centre, one in the accent (cubes in a ring crowd at 16).
    m["pattern-circ@small"] = "q:O 16 16 10.5;p:O 16 16 1.8;"
                              "h:M12.5 1.5H19.5V8.5H12.5z;e:M12.5 1.5H19.5V8.5H12.5z;"
                              "h:M1.5 12.5H8.5V19.5H1.5z;e:M1.5 12.5H8.5V19.5H1.5z;"
                              "h:M12.5 23.5H19.5V30.5H12.5z;e:M12.5 23.5H19.5V30.5H12.5z;"
                              "g:M23.5 12.5H30.5V19.5H23.5z;e:M23.5 12.5H30.5V19.5H23.5z";
    m["component-colors@small"] = box({10, 7}, 0, 9.5, 0, 9.5, 0, 9.5, kAcc) + ';' + box({22, 14}, 0, 9.5, 0, 9.5, 0, 9.5);
    {
        // A cube, an arrow, a cylinder: bigger, the facet lines left out.
        const Cam c{8, 14};
        m["convert-mesh@small"] = join({box(c, 0, 9, 0, 9, 0, 9), arrow(14, 16, 19, 16), cylinder({25.5, 22}, 0, 0, 5.2, 0, 12, kAcc)});
    }
    {
        // The two bodies, bigger; no dashed level.
        const Cam c{16, 17};
        const double top = 13;
        const QPointF from = c.at({10.5, 3, 6.5}), to = c.at({10.5, 3, top});
        m["align@small"] = join({box(c, 0, 6.5, 7, kS, 0, top), box(c, 7, kS, 0, 6.5, 0, 6.5, kAcc), arrow(from.x(), from.y(), to.x(), to.y(), true)});
    }

    // ======== Sheet metal ========
    m["flange"] = flangeIcon();
    m["contour-flange"] = contourFlangeIcon();
    m["bend"] = bendIcon();
    m["unfold"] = unfoldIcon(false);
    m["refold"] = unfoldIcon(true);
    m["flat-pattern"] = flatPatternIcon();

    // ======== App and navigation: line art ========
    m["print3d"] = "k:M5 4H27V28H5zM5 10H27;a:M11 24H21V21H11zM14 21V14H18V21;";
    m["scripts"] = "k:M4 6H28V26H4z;a:M9 11L14 16L9 21M16 21H23";
    m["agent"] = "k:M7 10H25V27H7z M16 4V10 M3 15V22 M29 15V22;a:O16 4 1.5 O12 16 1.2 O20 16 1.2;k:M12 22H20";
    m["data"] = "k:E16 8 11 4.5 M5 8V24A11 4.5 0 0 0 27 24V8;q:M5 16A11 4.5 0 0 0 27 16";
    m["file"] = "k:M4 26V7H12L15 10H26V14;a:M4 26L8 14H29L25 26z";
    m["save"] = "k:M5 5H23L27 9V27H5zM10 5V12H21V5;a:M10 27V18H22V27";
    m["camera"] = "k:M3 10H9L12 6H20L23 10H29V26H3z;a:O16 18 5;k:M25 13H26";
    m["undo"] = "k:M9 12H20A7 7 0 0 1 20 26H11;a:M14 7L9 12L14 17";
    m["redo"] = "k:M23 12H12A7 7 0 0 0 12 26H21;a:M18 7L23 12L18 17";
    m["plus"] = "k:M16 6V26M6 16H26";
    m["close"] = "k:M8 8L24 24M24 8L8 24";
    m["help"] = "k:O16 16 12;a:M11.5 12.5A4.5 4.5 0 1 1 18 16.5C16.5 17.3 16 18 16 20;n:O16 24 1.3";
    m["bell"] = "k:M16 4C10 4 9 9 9 14C9 19 6 21 6 23H26C26 21 23 19 23 14C23 9 22 4 16 4zM13 27H19";
    m["bell-active"] = "k:M16 4C10 4 9 9 9 14C9 19 6 21 6 23H26C26 21 23 19 23 14C23 9 22 4 16 4zM13 27H19;W:O24 8 4.5;n:O24 8 4.5";
    m["cloud"] = "k:M9 25A6 6 0 0 1 9 13A8 8 0 0 1 24 13A6 6 0 0 1 24 25z";
    m["search"] = "k:O13 13 8.5;a:M20 20L28 28";
    m["eye"] = "k:M3 16C9 6 23 6 29 16C23 26 9 26 3 16z;a:O16 16 3.8";
    m["eye-off"] = "q:M3 16C9 6 23 6 29 16C23 26 9 26 3 16z;k:M6 26L26 6";
    m["folder"] = "k:M4 26V7H12L15 10H28V26z";
    m["git-branch"] = "k:O9 7 3.5 O9 25 3.5 M9 10.5V21.5;a:O23 7 3.5 M23 10.5C23 20 9 14 9 21.5";
    m["up"] = "k:M16 27V6M7 15L16 6L25 15";
    m["refresh"] = "k:M26 16C26 22 21 26 16 26C10 26 6 21 6 16C6 10 11 6 16 6C20 6 23 8 25 11M25 4V11H18";
    m["gear"] = "k:O16 16 4;k:M14 3H18L19 7.5L22.5 9L26.5 6.5L29 9L26.5 13L28 16.5L29 18L24.5 19L23 22.5L25.5 26.5L23 29L19 26.5L18 29H14L13 24.5L9.5 23L5.5 25.5L3 23L5.5 19L4 15.5L3 14L7.5 13L9 9.5L6.5 5.5L9 3L13 5.5z";
    m["views"] = "k:M3 10H10L13 6H19L22 10H29V26H3z;a:O16 17 5";
    m["document"] = "k:M7 3H20L26 9V29H7zM20 3V9H26";
    m["document-assembly"] = "k:M7 3H20L26 9V29H7zM20 3V9H26;a:M16.5 12.5L22 15.6V21.9L16.5 25L11 21.9V15.6zM11 15.6L16.5 18.7L22 15.6M16.5 18.7V25";
    // The timeline's buttons: to the start, a step back, play, a step on, to the end.
    m["tl-first"] = "i:M5 6H8V26H5zM19 6V26L9 16zM29 6V26L19 16z";
    m["tl-prev"] = "i:M21 6V26L8 16zM22 6H25V26H22z";
    m["tl-play"] = "i:M9 5L25 16L9 27z";
    m["tl-next"] = "i:M7 6H10V26H7zM11 6L24 16L11 26z";
    m["tl-last"] = "i:M24 6H27V26H24zM3 6L13 16L3 26zM13 6L23 16L13 26z";
    m["orbit"] = "k:O16 16 5;a:M4 16A12 5 0 0 0 28 16M28 16L24 14M28 16L25 20;q:M28 16A12 5 0 0 0 4 16";
    m["lookat"] = "k:M3 11L16 4L29 11L16 18z;" + arrow(16, 30, 16, 18.5);
    m["pan"] = "k:M16 4V28M4 16H28;a:M12 8L16 4L20 8M12 24L16 28L20 24M8 12L4 16L8 20M24 12L28 16L24 20";
    m["zoom"] = "k:O13 13 8.5;k:M20 20L28 28;a:M13 9.5V16.5M9.5 13H16.5";
    m["fit"] = "k:M4 11V4H11M21 4H28V11M28 21V28H21M11 28H4V21;a:M11 11H21V21H11z";
    m["display"] = "k:M3 5H29V23H3zM11 28H21M16 23V28";
    m["grid"] = "k:M4 4H28V28H4zM12 4V28M20 4V28M4 12H28M4 20H28";
    m["viewports"] = "k:M4 4H28V28H4zM16 4V28M4 16H28;s:M4 4H16V16H4z";
    m["home"] = "k:M4 16L16 5L28 16M8 13V27H24V13;a:M13 27V19H19V27";
    return m;
}

// ---- Drawing ----------------------------------------------------------------------------------

struct Inks {
    QColor line, dim, outline, p1, p2, p3, a1, a2, a3, stroke, wash, danger;
};

// The colours of an icon: the body's three tones, and a ramp of three from its accent with the same light order.
// On a dark toolbar the accent's lines are the accent itself (its darkest step wouldn't show).
Inks inks(const QString& name)
{
    const Palette& pl = pal();
    const QColor acc = iconAccent(name);
    Inks k;
    k.line = pl.iconInk;
    k.dim = pl.iconDim;
    k.outline = pl.iconOutline;
    k.p1 = pl.bodyHi;
    k.p2 = pl.bodyMid;
    k.p3 = pl.bodyLo;
    k.danger = pl.iconDanger;
    if (dark()) {
        k.a1 = mixed(acc, Qt::white, 0.42);
        k.a2 = mixed(acc, Qt::black, 0.10);
        k.a3 = mixed(acc, Qt::black, 0.36);
        k.stroke = acc;
        k.wash = acc;
        k.wash.setAlphaF(0.30f);
    } else {
        k.a1 = mixed(acc, Qt::white, 0.62);
        k.a2 = acc;
        k.a3 = mixed(acc, Qt::black, 0.22);
        k.stroke = k.a3;
        k.wash = acc;
        k.wash.setAlphaF(0.22f);
    }
    return k;
}

// A path in device pixels. Hinted, the ends of its level and plumb segments move to where a line `width` pixels wide
// lands on whole pixels (centres on .5 for odd widths, on whole numbers for even), so they stay sharp.
QPainterPath toDevice(const QPainterPath& d, double scale, double width, bool hint)
{
    QPainterPath out = QTransform::fromScale(scale, scale).map(d);
    if (!hint)
        return out;
    const double off = (int(std::lround(width)) % 2) ? 0.5 : 0.0;
    auto snap = [&](double v) { return std::floor(v - off + 0.5) + off; };
    for (int i = 1; i < out.elementCount(); ++i) {
        const QPainterPath::Element e = out.elementAt(i), q = out.elementAt(i - 1);
        if (e.type != QPainterPath::LineToElement)
            continue;
        if (std::abs(e.x - q.x) < 0.02) {
            const double x = snap(e.x);
            out.setElementPositionAt(i - 1, x, q.y);
            out.setElementPositionAt(i, x, e.y);
        } else if (std::abs(e.y - q.y) < 0.02) {
            const double y = snap(e.y);
            out.setElementPositionAt(i - 1, q.x, y);
            out.setElementPositionAt(i, e.x, y);
        }
    }
    return out;
}

void drawIcon(QPainter& p, const QString& name, const QString& source, int px)
{
    const Inks ink = inks(name);
    const double k = px / 32.0;
    const bool hint = px <= 40;
    // A width in device pixels: whole ones when hinted, never under one, a little over a half rounded up (so the heavy
    // weight, 1.4 px at 16, is 2 and stays heavier than the line's 1).
    auto devW = [&](double w) { return hint ? std::max(1.0, std::round(w * k + 0.15)) : w * k; };
    const double edgeW = devW(1.25);
    auto pen = [&](const QColor& c, double wd, Qt::PenCapStyle cap = Qt::RoundCap) { return QPen(c, wd, Qt::SolidLine, cap, Qt::RoundJoin); };
    auto stroke = [&](const QPainterPath& d, const QColor& c, double w) {
        const double wd = devW(w);
        p.setBrush(Qt::NoBrush);
        p.setPen(pen(c, wd));
        p.drawPath(toDevice(d, k, wd, hint));
    };
    // Dashes with flat ends (round ones would close the gaps); the pattern in grid units.
    auto dashed = [&](const QPainterPath& d, const QColor& c, double w, double on, double off) {
        const double wd = devW(w);
        QPen q = pen(c, wd, Qt::FlatCap);
        q.setDashPattern({on * k / wd, off * k / wd});
        p.setBrush(Qt::NoBrush);
        p.setPen(q);
        p.drawPath(toDevice(d, k, wd, hint));
    };
    auto fill = [&](const QPainterPath& d, const QColor& c, bool shaded = false) {
        const QPainterPath device = toDevice(d, k, edgeW, hint);
        if (shaded && px > 20) {
            const QRectF bounds = device.boundingRect();
            QLinearGradient light(bounds.topLeft(), bounds.bottomRight());
            light.setColorAt(0, mixed(c, Qt::white, 0.18));
            light.setColorAt(0.45, c);
            light.setColorAt(1, mixed(c, Qt::black, 0.13));
            p.setBrush(light);
        } else {
            p.setBrush(c);
        }
        // An opaque face gets a hair of its own colour round it, which closes the seams between faces.
        p.setPen(c.alpha() == 255 ? pen(c, 0.3 * k) : QPen(Qt::NoPen));
        p.drawPath(device);
    };
    // Cuts clear to transparency: the shape grown by `grow`, or only a band `band` wide along the path.
    auto cut = [&](const QPainterPath& d, double grow, double band = 0) {
        p.setCompositionMode(QPainter::CompositionMode_Clear);
        p.setBrush(band > 0 ? QBrush(Qt::NoBrush) : QBrush(Qt::black));
        const double w = band > 0 ? band : 2 * grow;
        p.setPen(w > 0 ? pen(Qt::black, w * k) : QPen(Qt::NoPen));
        p.drawPath(toDevice(d, k, edgeW, hint));
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    };
    // A round bar along the path: the outline, then the dark, mid and light tones each a little narrower and nearer
    // the light (up and to the left).
    auto bar = [&](const QPainterPath& d, double w, const QColor& c1, const QColor& c2, const QColor& c3) {
        const QPainterPath dd = QTransform::fromScale(k, k).map(d);
        p.setBrush(Qt::NoBrush);
        auto pass = [&](const QColor& c, double width, double shift) {
            p.setPen(pen(c, width * k, Qt::FlatCap));
            p.drawPath(dd.translated(-shift * k, -shift * k));
        };
        pass(ink.outline, w + 2.5, 0);
        pass(c3, w, 0);
        pass(c2, w * 0.62, w * 0.12);
        pass(c1, w * 0.24, w * 0.25);
    };

    for (const QString& entry : source.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const int at = entry.indexOf(QLatin1Char(':'));
        if (at < 0)
            continue;
        const QString cls = entry.left(at);
        const QPainterPath d = parsePath(entry.mid(at + 1));
        if (cls == QLatin1String("k")) stroke(d, ink.line, 2);
        else if (cls == QLatin1String("q")) stroke(d, ink.dim, 2);
        else if (cls == QLatin1String("a")) stroke(d, ink.stroke, 2);
        else if (cls == QLatin1String("A")) { cut(d, 0); stroke(d, ink.stroke, 2); }
        else if (cls == QLatin1String("K")) { cut(d, 0); stroke(d, ink.line, 2); }
        else if (cls == QLatin1String("e")) stroke(d, ink.outline, 1.25);
        else if (cls == QLatin1String("ed")) dashed(d, ink.outline, 1.25, 1.8, 1.6);
        else if (cls == QLatin1String("d")) dashed(d, ink.dim, 1.25, 2.0, 1.5);
        else if (cls == QLatin1String("D")) dashed(d, ink.stroke, 2.0, 2.4, 2.0);
        else if (cls == QLatin1String("b")) stroke(d, ink.line, 2.75);
        else if (cls == QLatin1String("B")) stroke(d, ink.stroke, 2.75);
        else if (cls == QLatin1String("x")) stroke(d, ink.danger, 2.75);
        else if (cls == QLatin1String("ok")) stroke(d, kFinish, 2.75);
        else if (cls == QLatin1String("h")) fill(d, ink.p1, true);
        else if (cls == QLatin1String("m")) fill(d, ink.p2, true);
        else if (cls == QLatin1String("l")) fill(d, ink.p3, true);
        else if (cls == QLatin1String("g3")) fill(d, ink.a1, true);
        else if (cls == QLatin1String("g")) fill(d, ink.a2, true);
        else if (cls == QLatin1String("g2")) fill(d, ink.a3, true);
        else if (cls == QLatin1String("f")) fill(d, ink.wash);
        else if (cls == QLatin1String("s")) { fill(d, ink.wash); stroke(d, ink.stroke, 2); }
        else if (cls == QLatin1String("i")) fill(d, ink.line);
        else if (cls == QLatin1String("n")) fill(d, ink.stroke);
        else if (cls == QLatin1String("u")) fill(d, ink.outline);
        else if (cls == QLatin1String("v")) cut(d, 0);
        else if (cls == QLatin1String("w")) cut(d, 0, 2 + 2 * 1.2);
        else if (cls == QLatin1String("W")) cut(d, 1.2);
        else if (cls == QLatin1String("p")) { cut(d, 1.2); fill(d, ink.stroke); }
        else if (cls == QLatin1String("pk")) { cut(d, 1.2); fill(d, ink.line); }
        else if (cls.startsWith(QLatin1String("tA"))) bar(d, cls.mid(2).toDouble(), ink.a1, ink.a2, ink.a3);
        else if (cls.startsWith(QLatin1String("tP"))) bar(d, cls.mid(2).toDouble(), ink.p1, ink.p2, ink.p3);
    }
}

struct ArtworkCache {
    QHash<QString, QPixmap> icons, cursors;
    bool stopping = false;
};

ArtworkCache& artworkCache()
{
    static ArtworkCache cache;
    static const bool connected = [] {
        QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, [] {
            cache.stopping = true;
            cache.icons.clear();
            cache.cursors.clear();
        });
        return true;
    }();
    (void)connected;
    return cache;
}

// Draws an icon when it is painted, in the theme of the moment (so switching themes needs no
// new icons), caching pixmaps per theme, size, scale and mode.
class DrawnIconEngine : public QIconEngine {
public:
    explicit DrawnIconEngine(QString name) : m_name(std::move(name)) {}
    QIconEngine* clone() const override { return new DrawnIconEngine(m_name); }
    QString key() const override { return QStringLiteral("cleancad-drawn"); }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override
    {
        const qreal dpr = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
        painter->drawPixmap(rect, scaledPixmap(rect.size(), mode, state, dpr));
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        return scaledPixmap(size, mode, state, 1.0);
    }
    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State, qreal scale) override
    {
        const int s = std::max(1, std::min(size.width(), size.height()));
        const int px = std::max(1, int(std::lround(s * scale)));
        const ThemeChoice& t = currentTheme();
        const QString key = QStringLiteral("%1/%2/%3/%4/%5/%6/%7/%8")
                                .arg(m_name)
                                .arg(int(t.mode))
                                .arg(t.body, t.accent, t.usage)
                                .arg(px)
                                .arg(int(mode)).arg(t.profile);
        auto& artwork = artworkCache();
        auto& cache = artwork.icons;
        if (auto it = cache.find(key); it != cache.end())
            return *it;
        QImage img(px, px, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        {
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing);
            auto it = icons().end();
            if (s <= 20)
                it = icons().find(m_name + QStringLiteral("@small"));   // (a simpler picture where the full one is busy)
            if (it == icons().end())
                it = icons().find(m_name);
            drawIcon(p, m_name, it != icons().end() ? *it : bodyIcon(), px);   // a command without its own icon yet: a body
        }
        if (mode == QIcon::Disabled) {
            const QColor base = pal().textDim;
            QImage g = img.convertToFormat(QImage::Format_ARGB32);
            for (int y = 0; y < g.height(); ++y) {
                QRgb* row = reinterpret_cast<QRgb*>(g.scanLine(y));
                for (int x = 0; x < g.width(); ++x)
                    row[x] = qRgba(base.red(), base.green(), base.blue(), qAlpha(row[x]) * 3 / 5);
            }
            img = g;
        }
        QPixmap pm = QPixmap::fromImage(img);
        pm.setDevicePixelRatio(scale);
        if (!artwork.stopping) cache.insert(key, pm);
        return pm;
    }
    QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override { return size; }

private:
    QString m_name;
};

} // namespace

bool hasIcon(const QString& name) { return icons().contains(name); }

QStringList iconNames()
{
    QStringList n = icons().keys();
    n.erase(std::remove_if(n.begin(), n.end(), [](const QString& k) { return k.contains(QLatin1Char('@')); }), n.end());   // (variants)
    n.sort();
    return n;
}

QIcon icon(const QString& name)
{
    if (name.isEmpty())
        return QIcon();
    return QIcon(new DrawnIconEngine(name));
}

QCursor cursor(const QString& hint, qreal dpr)
{
    if (hint == QLatin1String("grab")) return QCursor(Qt::OpenHandCursor);
    if (hint == QLatin1String("grabbing")) return QCursor(Qt::ClosedHandCursor);
    if (hint == QLatin1String("sketch")) return QCursor(Qt::CrossCursor);
    if (!interfaceOptions().cursorBadges || hint.isEmpty()) {
        if (hint == QLatin1String("orbit") || hint == QLatin1String("pan")) return QCursor(Qt::OpenHandCursor);
        if (hint == QLatin1String("zoom")) return QCursor(Qt::SizeVerCursor);
        return QCursor(Qt::ArrowCursor);
    }
    const auto& t = currentTheme();
    const QString key = QStringLiteral("%1/%2/%3/%4/%5/%6/%7").arg(hint).arg(dpr).arg(int(t.mode)).arg(t.body, t.accent, t.usage).arg(t.profile);
    // Cache artwork, never platform cursor objects: those must die before QApplication during shutdown.
    auto& artwork = artworkCache();
    auto& cache = artwork.cursors;
    if (auto it = cache.constFind(key); it != cache.cend()) return QCursor(*it, 2, 2);
    QPixmap pixmap(QSize(qRound(36 * dpr), qRound(36 * dpr)));
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    // A high-contrast pointer, with its tip at the exact pick point; the badge is offset from it.
    p.setPen(QPen(Qt::white, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::black);
    p.drawPolygon(QPolygonF{{2, 2}, {2, 21}, {7, 17}, {11, 25}, {14, 23}, {10, 15}, {17, 15}});
    const QRect badge(19, 19, 15, 15);
    p.setPen(QPen(pal().text, 1.2));
    p.setBrush(pal().card);
    p.drawRoundedRect(badge, 2, 2);
    QString name = hint.startsWith(QLatin1String("tool:")) ? hint.mid(5) : hint;
    if (name == QLatin1String("face")) {
        p.setBrush(pal().accent);
        p.drawPolygon(QPolygonF{{22, 25}, {29, 22}, {31, 28}, {24, 31}});
    } else if (name == QLatin1String("edge")) {
        p.setPen(QPen(pal().accent, 2));
        p.drawLine(QPointF(22, 30), QPointF(31, 23));
    } else if (name == QLatin1String("vertex")) {
        p.setBrush(pal().accent);
        p.drawEllipse(QPointF(26.5, 26.5), 2.5, 2.5);
    } else {
        if (!hasIcon(name)) name = QStringLiteral("select");
        icon(name).paint(&p, badge.adjusted(1, 1, -1, -1));
    }
    p.end();
    if (!artwork.stopping) cache.insert(key, pixmap);
    return QCursor(pixmap, 2, 2);
}

} // namespace cc::ui::theme
