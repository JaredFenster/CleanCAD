#include "cc/kernel/Proximity.h"

#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepBndLib.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GCPnts_TangentialDeflection.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Vertex.hxx>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <numeric>
#include <unordered_map>

namespace cc::kernel {

namespace {

using P = Vec3d;
constexpr double kInf = std::numeric_limits<double>::infinity();

P sub(const P& a, const P& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
P add(const P& a, const P& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
P mul(const P& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double dot(const P& a, const P& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
P cross(const P& a, const P& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double d2(const P& a, const P& b)
{
    const P e = sub(a, b);
    return dot(e, e);
}
P unit(const P& a)
{
    const double n = std::sqrt(dot(a, a));
    return n > 0 ? mul(a, 1 / n) : P{0, 0, 0};
}
P mid(const P& a, const P& b) { return mul(add(a, b), 0.5); }
P add3(const P& a, const P& b, const P& c) { return add(add(a, b), c); }

// A rigid transform as 3 x 4 numbers (row-major), applied to points.
struct Xf {
    double m[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    static Xf of(const gp_Trsf& t)
    {
        Xf x;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                x.m[r][c] = t.Value(r + 1, c + 1);
        return x;
    }
    P operator()(const P& p) const
    {
        return {m[0][0] * p[0] + m[0][1] * p[1] + m[0][2] * p[2] + m[0][3], m[1][0] * p[0] + m[1][1] * p[1] + m[1][2] * p[2] + m[1][3],
                m[2][0] * p[0] + m[2][1] * p[1] + m[2][2] * p[2] + m[2][3]};
    }
    P dir(const P& v) const
    {
        return {m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2], m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
                m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2]};
    }
    bool identity() const
    {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                if (std::abs(m[r][c] - (r == c ? 1.0 : 0.0)) > 1e-15)
                    return false;
        return true;
    }
};

// ---- primitives: a triangle, a segment, a point (a segment of no length) ----

// The points of segments p1q1 and p2q2 nearest each other (Ericson 5.1.9; either may have no length). Squared distance.
double segSeg(const P& p1, const P& q1, const P& p2, const P& q2, P& c1, P& c2)
{
    const P d1 = sub(q1, p1), d2v = sub(q2, p2), r = sub(p1, p2);
    const double a = dot(d1, d1), e = dot(d2v, d2v), f = dot(d2v, r);
    constexpr double eps = 1e-300;
    double s = 0, t = 0;
    if (a <= eps && e <= eps) {
        c1 = p1;
        c2 = p2;
        return d2(c1, c2);
    }
    if (a <= eps) {
        s = 0;
        t = std::clamp(f / e, 0.0, 1.0);
    } else {
        const double c = dot(d1, r);
        if (e <= eps) {
            t = 0;
            s = std::clamp(-c / a, 0.0, 1.0);
        } else {
            const double b = dot(d1, d2v), denom = a * e - b * b;
            s = denom > 1e-18 * a * e ? std::clamp((b * f - c * e) / denom, 0.0, 1.0) : 0.0;
            t = (b * s + f) / e;
            if (t < 0) {
                t = 0;
                s = std::clamp(-c / a, 0.0, 1.0);
            } else if (t > 1) {
                t = 1;
                s = std::clamp((b - c) / a, 0.0, 1.0);
            }
        }
    }
    c1 = add(p1, mul(d1, s));
    c2 = add(p2, mul(d2v, t));
    return d2(c1, c2);
}

// The point of triangle abc nearest p (Ericson 5.1.5); a triangle of no area by its sides.
P closestOnTri(const P& p, const P& a, const P& b, const P& c)
{
    const P ab = sub(b, a), ac = sub(c, a);
    const P n = cross(ab, ac);
    if (dot(n, n) <= 1e-24 * dot(ab, ab) * dot(ac, ac)) {
        P best = a, x, y;
        double bd = kInf;
        const P* v[3] = {&a, &b, &c};
        for (int i = 0; i < 3; ++i) {
            const double dd = segSeg(p, p, *v[i], *v[(i + 1) % 3], x, y);
            if (dd < bd) {
                bd = dd;
                best = y;
            }
        }
        return best;
    }
    const P ap = sub(p, a);
    const double d1 = dot(ab, ap), d2v = dot(ac, ap);
    if (d1 <= 0 && d2v <= 0)
        return a;
    const P bp = sub(p, b);
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3)
        return b;
    const double vc = d1 * d4 - d3 * d2v;
    if (vc <= 0 && d1 >= 0 && d3 <= 0)
        return add(a, mul(ab, d1 / (d1 - d3)));
    const P cp = sub(p, c);
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6)
        return c;
    const double vb = d5 * d2v - d1 * d6;
    if (vb <= 0 && d2v >= 0 && d6 <= 0)
        return add(a, mul(ac, d2v / (d2v - d6)));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0)
        return add(b, mul(sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
    const double den = 1 / (va + vb + vc);
    return add(a, add(mul(ab, vb * den), mul(ac, vc * den)));
}

// Does segment pq pass through triangle abc (Moller-Trumbore, t in [0, 1])? Where, in `at`.
bool segThroughTri(const P& p, const P& q, const P& a, const P& b, const P& c, P& at)
{
    const P dir = sub(q, p), e1 = sub(b, a), e2 = sub(c, a);
    const P h = cross(dir, e2);
    const double det = dot(e1, h);
    const double scale = std::sqrt(dot(dir, dir) * dot(e1, e1) * dot(e2, e2));
    if (std::abs(det) <= 1e-12 * scale || scale == 0)
        return false;   // parallel to its plane (in it: the sides' distances say)
    const double f = 1 / det;
    const P s = sub(p, a);
    const double u = f * dot(s, h);
    if (u < 0 || u > 1)
        return false;
    const P qv = cross(s, e1);
    const double v = f * dot(dir, qv);
    if (v < 0 || u + v > 1)
        return false;
    const double t = f * dot(e2, qv);
    if (t < 0 || t > 1)
        return false;
    at = add(p, mul(dir, t));
    return true;
}

struct Prim {
    P v[3];
    int n = 3;   // 3 a triangle, 2 a segment (a point: both ends the same)
};

// The nearest points of two primitives; squared distance.
double primDist(const Prim& A, const Prim& B, P& pa, P& pb)
{
    double best = kInf;
    P x, y;
    auto take = [&](double dd, const P& a, const P& b) {
        if (dd < best) {
            best = dd;
            pa = a;
            pb = b;
        }
    };
    if (A.n == 3 && B.n == 3) {
        for (int i = 0; i < 3; ++i) {
            if (segThroughTri(A.v[i], A.v[(i + 1) % 3], B.v[0], B.v[1], B.v[2], x)) {
                pa = pb = x;
                return 0;
            }
            if (segThroughTri(B.v[i], B.v[(i + 1) % 3], A.v[0], A.v[1], A.v[2], x)) {
                pa = pb = x;
                return 0;
            }
        }
        for (int i = 0; i < 3; ++i) {
            x = closestOnTri(A.v[i], B.v[0], B.v[1], B.v[2]);
            take(d2(A.v[i], x), A.v[i], x);
            x = closestOnTri(B.v[i], A.v[0], A.v[1], A.v[2]);
            take(d2(B.v[i], x), x, B.v[i]);
            for (int j = 0; j < 3; ++j) {
                const double dd = segSeg(A.v[i], A.v[(i + 1) % 3], B.v[j], B.v[(j + 1) % 3], x, y);
                take(dd, x, y);
            }
        }
        return best;
    }
    if (A.n == 3 || B.n == 3) {
        const Prim& T = A.n == 3 ? A : B;
        const Prim& S = A.n == 3 ? B : A;
        const bool tFirst = A.n == 3;
        auto takeTS = [&](double dd, const P& onT, const P& onS) {
            if (tFirst)
                take(dd, onT, onS);
            else
                take(dd, onS, onT);
        };
        if (segThroughTri(S.v[0], S.v[1], T.v[0], T.v[1], T.v[2], x)) {
            pa = pb = x;
            return 0;
        }
        for (int i = 0; i < 2; ++i) {
            x = closestOnTri(S.v[i], T.v[0], T.v[1], T.v[2]);
            takeTS(d2(S.v[i], x), x, S.v[i]);
        }
        for (int j = 0; j < 3; ++j) {
            const double dd = segSeg(T.v[j], T.v[(j + 1) % 3], S.v[0], S.v[1], x, y);
            takeTS(dd, x, y);
        }
        return best;
    }
    const double dd = segSeg(A.v[0], A.v[1], B.v[0], B.v[1], x, y);
    take(dd, x, y);
    return best;
}

uint64_t edgeKey(int a, int b)
{
    if (a > b)
        std::swap(a, b);
    return (uint64_t(uint32_t(a)) << 32) | uint32_t(b);
}

struct Node {
    P lo, hi;
    int left = -1, right = -1, first = 0, count = 0;
};

double boxD2(const P& alo, const P& ahi, const P& blo, const P& bhi)
{
    double s = 0;
    for (size_t k = 0; k < 3; ++k) {
        const double g = std::max({blo[k] - ahi[k], alo[k] - bhi[k], 0.0});
        s += g * g;
    }
    return s;
}

double pointBoxD2(const P& p, const P& lo, const P& hi)
{
    double s = 0;
    for (size_t k = 0; k < 3; ++k) {
        const double g = p[k] < lo[k] ? lo[k] - p[k] : p[k] > hi[k] ? p[k] - hi[k] : 0;
        s += g * g;
    }
    return s;
}

} // namespace

struct ProxSet::Impl {
    TopoDS_Shape shape;
    std::vector<TopoDS_Shape> subs;
    std::vector<P> pts;
    std::vector<std::array<int, 3>> prims;   // [2] < 0: a segment [0]-[1]
    std::vector<int> subOf;
    std::vector<int> order;
    std::vector<Node> nodes;
    std::vector<P> faceN, vertexN;
    std::vector<std::array<int, 3>> across;
    std::unordered_map<uint64_t, P> edgeN;

    P edgeNormal(int t, int k) const
    {
        const int o = across[size_t(t)][size_t(k)];
        if (o >= 0)
            return add(faceN[size_t(t)], faceN[size_t(o)]);
        if (o == -2) {
            const auto& q = prims[size_t(t)];
            const auto it = edgeN.find(edgeKey(q[size_t(k)], q[size_t((k + 1) % 3)]));
            if (it != edgeN.end())
                return it->second;
        }
        return faceN[size_t(t)];
    }
    bool closed = false, brep = false, isMesh = false, tris = false;
    double margin = 0, radius = 0, defl = 0, volume = 0;

    Prim prim(int i) const
    {
        Prim p;
        const auto& q = prims[size_t(i)];
        p.v[0] = pts[size_t(q[0])];
        p.v[1] = pts[size_t(q[1])];
        if (q[2] >= 0) {
            p.v[2] = pts[size_t(q[2])];
            p.n = 3;
        } else {
            p.v[2] = p.v[1];
            p.n = 2;
        }
        return p;
    }
    Prim prim(int i, const Xf& x) const
    {
        Prim p = prim(i);
        for (int k = 0; k < p.n; ++k)
            p.v[k] = x(p.v[k]);
        if (p.n == 2)
            p.v[2] = p.v[1];
        return p;
    }

    void build()
    {
        const size_t n = prims.size();
        order.resize(n);
        std::iota(order.begin(), order.end(), 0);
        std::vector<P> centre(n);
        for (size_t i = 0; i < n; ++i) {
            const auto& q = prims[i];
            centre[i] = q[2] >= 0 ? mul(add(add(pts[size_t(q[0])], pts[size_t(q[1])]), pts[size_t(q[2])]), 1.0 / 3)
                                  : mid(pts[size_t(q[0])], pts[size_t(q[1])]);
        }
        nodes.clear();
        nodes.reserve(n / 2 + 2);
        if (n)
            node(0, int(n), centre);
    }

    int node(int first, int count, const std::vector<P>& centre)
    {
        Node nd;
        nd.lo = {kInf, kInf, kInf};
        nd.hi = {-kInf, -kInf, -kInf};
        for (int i = first; i < first + count; ++i) {
            const auto& q = prims[size_t(order[size_t(i)])];
            for (int k = 0; k < 3; ++k) {
                if (q[size_t(k)] < 0)
                    continue;
                const P& v = pts[size_t(q[size_t(k)])];
                for (size_t a = 0; a < 3; ++a) {
                    nd.lo[a] = std::min(nd.lo[a], v[a]);
                    nd.hi[a] = std::max(nd.hi[a], v[a]);
                }
            }
        }
        const int at = int(nodes.size());
        nodes.push_back(nd);
        if (count <= 4) {
            nodes[size_t(at)].first = first;
            nodes[size_t(at)].count = count;
            return at;
        }
        size_t axis = 0;
        for (size_t k = 1; k < 3; ++k)
            if (nd.hi[k] - nd.lo[k] > nd.hi[axis] - nd.lo[axis])
                axis = k;
        const int half = first + count / 2;
        std::nth_element(order.begin() + first, order.begin() + half, order.begin() + first + count,
                         [&](int a, int b) { return centre[size_t(a)][axis] < centre[size_t(b)][axis]; });
        const int l = node(first, half - first, centre);
        const int r = node(half, first + count - half, centre);
        nodes[size_t(at)].left = l;
        nodes[size_t(at)].right = r;
        return at;
    }

    void normals()
    {
        faceN.assign(prims.size(), P{0, 0, 0});
        vertexN.assign(pts.size(), P{0, 0, 0});
        for (size_t t = 0; t < prims.size(); ++t) {
            const auto& tri = prims[t];
            if (tri[2] < 0)
                continue;
            const P& a = pts[size_t(tri[0])];
            faceN[t] = unit(cross(sub(pts[size_t(tri[1])], a), sub(pts[size_t(tri[2])], a)));
            for (int k = 0; k < 3; ++k) {
                const P& v = pts[size_t(tri[size_t(k)])];
                const P e1 = unit(sub(pts[size_t(tri[size_t((k + 1) % 3)])], v));
                const P e2 = unit(sub(pts[size_t(tri[size_t((k + 2) % 3)])], v));
                const double angle = std::acos(std::clamp(dot(e1, e2), -1.0, 1.0));
                vertexN[size_t(tri[size_t(k)])] = add(vertexN[size_t(tri[size_t(k)])], mul(faceN[t], angle));
            }
        }
        // Each side's neighbour, by sorting the sides on their edge.
        across.assign(prims.size(), {-1, -1, -1});
        edgeN.clear();
        std::vector<std::pair<uint64_t, uint32_t>> sides;   // (edge, triangle * 3 + side)
        sides.reserve(prims.size() * 3);
        for (size_t t = 0; t < prims.size(); ++t)
            if (prims[t][2] >= 0)
                for (int k = 0; k < 3; ++k)
                    sides.push_back({edgeKey(prims[t][size_t(k)], prims[t][size_t((k + 1) % 3)]), uint32_t(t * 3 + size_t(k))});
        std::sort(sides.begin(), sides.end());
        for (size_t i = 0; i < sides.size();) {
            size_t j = i + 1;
            while (j < sides.size() && sides[j].first == sides[i].first)
                ++j;
            if (j - i == 2) {
                const uint32_t a = sides[i].second, b = sides[i + 1].second;
                across[a / 3][a % 3] = int(b / 3);
                across[b / 3][b % 3] = int(a / 3);
            } else if (j - i > 2) {
                P sum{0, 0, 0};
                for (size_t m = i; m < j; ++m)
                    sum = add(sum, faceN[sides[m].second / 3]);
                edgeN[sides[i].first] = sum;
                for (size_t m = i; m < j; ++m)
                    across[sides[m].second / 3][sides[m].second % 3] = -2;
            }
            i = j;
        }
    }

    // The nearest point of the primitives to p: squared distance, its primitive, and (triangles) the normal there that says
    // which side p is.
    double nearest(const P& p, P& at, int& which, P* side = nullptr) const
    {
        double best = kInf;
        which = -1;
        if (nodes.empty())
            return best;
        int stack[128];
        int top = 0;
        stack[top++] = 0;
        while (top) {
            const Node& nd = nodes[size_t(stack[--top])];
            if (pointBoxD2(p, nd.lo, nd.hi) >= best)
                continue;
            if (nd.left < 0) {
                for (int i = nd.first; i < nd.first + nd.count; ++i) {
                    const int t = order[size_t(i)];
                    const Prim q = prim(t);
                    P c;
                    if (q.n == 3) {
                        c = closestOnTri(p, q.v[0], q.v[1], q.v[2]);
                    } else {
                        P x;
                        segSeg(p, p, q.v[0], q.v[1], x, c);
                    }
                    const double dd = d2(p, c);
                    if (dd < best) {
                        best = dd;
                        at = c;
                        which = t;
                    }
                }
                continue;
            }
            const double dl = pointBoxD2(p, nodes[size_t(nd.left)].lo, nodes[size_t(nd.left)].hi);
            const double dr = pointBoxD2(p, nodes[size_t(nd.right)].lo, nodes[size_t(nd.right)].hi);
            if (top + 2 > 128)
                continue;
            if (dl < dr) {
                stack[top++] = nd.right;
                stack[top++] = nd.left;
            } else {
                stack[top++] = nd.left;
                stack[top++] = nd.right;
            }
        }
        if (side && which >= 0 && prims[size_t(which)][2] >= 0) {
            // Pseudo-normal of where it is on the triangle: a corner's, a side's, else the face's.
            const auto& q = prims[size_t(which)];
            const double tol = 1e-12 * std::max(1.0, std::sqrt(dot(at, at)));
            P n = faceN[size_t(which)];
            int corner = -1;
            for (int k = 0; k < 3; ++k)
                if (d2(at, pts[size_t(q[size_t(k)])]) <= tol * tol)
                    corner = k;
            if (corner >= 0) {
                n = vertexN[size_t(q[size_t(corner)])];
            } else {
                for (int k = 0; k < 3; ++k) {
                    P x, y;
                    if (segSeg(at, at, pts[size_t(q[size_t(k)])], pts[size_t(q[size_t((k + 1) % 3)])], x, y) <= tol * tol) {
                        n = edgeNormal(which, k);
                        break;
                    }
                }
            }
            *side = n;
        }
        return best;
    }

    bool insideOf(const P& p) const
    {
        if (!closed || !tris)
            return false;
        P at, n{0, 0, 0};
        int which = -1;
        nearest(p, at, which, &n);
        if (which < 0)
            return false;
        return dot(sub(p, at), n) < 0;
    }
};

struct ProxAccess {
    static const ProxSet::Impl& of(const ProxSet& s) { return *s.m; }
    static ProxSet::Impl& of(ProxSet& s) { return *s.m; }
    static std::shared_ptr<ProxSet> make() { return std::shared_ptr<ProxSet>(new ProxSet()); }
};

ProxSet::ProxSet() : m(std::make_unique<Impl>()) {}
ProxSet::~ProxSet() = default;

bool ProxSet::closed() const { return m->closed; }
bool ProxSet::brep() const { return m->brep; }
bool ProxSet::mesh() const { return m->isMesh; }
bool ProxSet::triangles() const { return m->tris; }
double ProxSet::margin() const { return m->margin; }
double ProxSet::radius() const { return m->radius; }
double ProxSet::deflection() const { return m->defl; }
size_t ProxSet::primitives() const { return m->prims.size(); }
const TopoDS_Shape& ProxSet::shape() const { return m->shape; }
const std::vector<TopoDS_Shape>& ProxSet::subShapes() const { return m->subs; }
int ProxSet::subShapeOf(int prim) const { return prim >= 0 && size_t(prim) < m->subOf.size() ? m->subOf[size_t(prim)] : -1; }
bool ProxSet::inside(const Vec3d& p) const { return m->insideOf(p); }
Vec3d ProxSet::anyPoint() const { return m->pts.empty() ? Vec3d{0, 0, 0} : m->pts[0]; }
double ProxSet::meshVolume() const { return m->volume; }
std::array<Vec3d, 2> ProxSet::box() const
{
    if (m->nodes.empty())
        return {Vec3d{0, 0, 0}, Vec3d{0, 0, 0}};
    return {m->nodes[0].lo, m->nodes[0].hi};
}

namespace {

std::shared_ptr<const ProxSet> buildOfShape(const TopoDS_Shape& shape, double deflection)
{
    auto set = ProxAccess::make();
    ProxSet::Impl& q = ProxAccess::of(*set);
    q.shape = shape;
    Bnd_Box bb;
    BRepBndLib::Add(shape, bb);
    const double size = bb.IsVoid() ? 0.0 : std::sqrt(bb.SquareExtent());
    q.defl = deflection > 0 ? deflection : std::clamp(size * 1e-3, 0.005, 0.1);
    q.isMesh = isMeshShape(shape);
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    if (faces.Extent() > 0) {
        std::vector<TopoDS_Shape> list;
        for (int i = 1; i <= faces.Extent(); ++i)
            list.push_back(faces(i));
        std::vector<int> faceOf;
        TriMesh mesh = meshOfFaces(shape, list, faceOf, q.isMesh ? 0 : q.defl, 0.35);
        q.pts = std::move(mesh.points);
        q.prims.reserve(mesh.tris.size());
        for (const auto& t : mesh.tris)
            q.prims.push_back({t[0], t[1], t[2]});
        q.subOf = std::move(faceOf);
        q.subs = std::move(list);
        q.tris = true;
        q.brep = !q.isMesh;
        if (q.isMesh) {
            TriMesh m2;
            m2.points = q.pts;
            for (const auto& t : q.prims)
                m2.tris.push_back({t[0], t[1], t[2]});
            q.closed = !m2.tris.empty() && inspectMesh(m2).closed;
            q.margin = 0;
        } else {
            TopExp_Explorer ex(shape, TopAbs_SOLID);
            q.closed = ex.More();
            // (BRepMesh keeps its chord error near the deflection asked, not always under it: three times it, to be sure.)
            q.margin = 3 * q.defl + 1e-7 * size;
        }
        q.normals();
        if (q.closed) {
            double v = 0;
            for (const auto& t : q.prims)
                v += dot(q.pts[size_t(t[0])], cross(q.pts[size_t(t[1])], q.pts[size_t(t[2])])) / 6;
            q.volume = std::abs(v);
        }
    } else {
        TopTools_IndexedMapOfShape edges;
        TopExp::MapShapes(shape, TopAbs_EDGE, edges);
        for (int i = 1; i <= edges.Extent(); ++i) {
            const TopoDS_Edge& e = TopoDS::Edge(edges(i));
            if (BRep_Tool::Degenerated(e))
                continue;
            q.subs.push_back(e);
            const int sub = int(q.subs.size()) - 1;
            try {
                BRepAdaptor_Curve c(e);
                GCPnts_TangentialDeflection d(c, 0.2, q.defl);
                int prev = -1;
                for (int k = 1; k <= d.NbPoints(); ++k) {
                    const gp_Pnt p = d.Value(k);
                    q.pts.push_back({p.X(), p.Y(), p.Z()});
                    const int at = int(q.pts.size()) - 1;
                    if (prev >= 0) {
                        q.prims.push_back({prev, at, -1});
                        q.subOf.push_back(sub);
                    }
                    prev = at;
                }
            } catch (const Standard_Failure&) {
            }
        }
        if (q.prims.empty()) {
            TopTools_IndexedMapOfShape vertices;
            TopExp::MapShapes(shape, TopAbs_VERTEX, vertices);
            for (int i = 1; i <= vertices.Extent(); ++i) {
                const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(vertices(i)));
                q.pts.push_back({p.X(), p.Y(), p.Z()});
                q.subs.push_back(vertices(i));
                q.prims.push_back({int(q.pts.size()) - 1, int(q.pts.size()) - 1, -1});
                q.subOf.push_back(int(q.subs.size()) - 1);
            }
        }
        q.brep = true;
        q.margin = 3 * q.defl + 1e-7 * size;
    }
    q.build();
    return set;
}

} // namespace

std::shared_ptr<const ProxSet> ProxSet::ofShape(const TopoDS_Shape& shape, double deflection)
{
    // Bodies' shapes are kept as they are between rebuilds: the sets of the last few hundred shapes (up to ~3 million
    // primitives), each held with its shape (so what it points at can't be freed and come back as another).
    struct Entry {
        TopoDS_Shape shape;
        double deflection;
        std::shared_ptr<const ProxSet> set;
    };
    static std::mutex mutex;
    static std::deque<Entry> cache;
    if (shape.IsNull())
        return buildOfShape(shape, deflection);
    {
        std::lock_guard lock(mutex);
        for (auto it = cache.begin(); it != cache.end(); ++it)
            if (it->deflection == deflection && it->shape.IsEqual(shape)) {
                Entry e = *it;
                cache.erase(it);
                cache.push_front(e);
                return e.set;
            }
    }
    auto set = buildOfShape(shape, deflection);
    std::lock_guard lock(mutex);
    cache.push_front({shape, deflection, set});
    size_t total = 0, kept = 0;
    for (const Entry& e : cache) {
        total += e.set->primitives();
        ++kept;
        if (kept > 1 && (total > 3'000'000 || kept > 600))
            break;
    }
    cache.resize(kept);
    return set;
}

std::shared_ptr<const ProxSet> ProxSet::ofPolyline(const std::vector<Vec3d>& points, double radius, bool closed)
{
    auto set = ProxAccess::make();
    ProxSet::Impl& q = ProxAccess::of(*set);
    q.pts = points;
    q.radius = std::max(0.0, radius);
    const int n = int(points.size());
    for (int i = 0; i + 1 < n; ++i)
        q.prims.push_back({i, i + 1, -1});
    if (closed && n > 2)
        q.prims.push_back({n - 1, 0, -1});
    if (n == 1)
        q.prims.push_back({0, 0, -1});
    q.subOf.assign(q.prims.size(), -1);
    q.build();
    return set;
}

namespace {

// Two sets, B carried into A's coordinates: B's points and its nodes' boxes there.
struct Pairing {
    const ProxSet::Impl& a;
    const ProxSet::Impl& b;
    Xf rel;            // B -> A
    std::vector<P> bPts;
    std::vector<P> bLo, bHi;

    Pairing(const ProxSet::Impl& A, const gp_Trsf& ta, const ProxSet::Impl& B, const gp_Trsf& tb) : a(A), b(B)
    {
        gp_Trsf r = ta.Inverted();
        r.Multiply(tb);
        rel = Xf::of(r);
        bPts.resize(B.pts.size());
        const bool same = rel.identity();
        for (size_t i = 0; i < B.pts.size(); ++i)
            bPts[i] = same ? B.pts[i] : rel(B.pts[i]);
        bLo.resize(B.nodes.size());
        bHi.resize(B.nodes.size());
        for (size_t i = 0; i < B.nodes.size(); ++i) {
            const Node& n = B.nodes[i];
            const P c = rel(mid(n.lo, n.hi));
            const P e = mul(sub(n.hi, n.lo), 0.5);
            P h;
            for (int r2 = 0; r2 < 3; ++r2)
                h[size_t(r2)] = std::abs(rel.m[r2][0]) * e[0] + std::abs(rel.m[r2][1]) * e[1] + std::abs(rel.m[r2][2]) * e[2];
            bLo[i] = sub(c, h);
            bHi[i] = add(c, h);
        }
    }

    Prim primB(int i) const
    {
        Prim p;
        const auto& q = b.prims[size_t(i)];
        p.v[0] = bPts[size_t(q[0])];
        p.v[1] = bPts[size_t(q[1])];
        if (q[2] >= 0) {
            p.v[2] = bPts[size_t(q[2])];
            p.n = 3;
        } else {
            p.v[2] = p.v[1];
            p.n = 2;
        }
        return p;
    }

    double lb(int na, int nb) const { return boxD2(a.nodes[size_t(na)].lo, a.nodes[size_t(na)].hi, bLo[size_t(nb)], bHi[size_t(nb)]); }

    static double extent(const P& lo, const P& hi) { return d2(lo, hi); }

    // Walks both hierarchies: leaf pairs nearer than `limit2` (which `leaf` may lower) go to leaf(primA, primB); it returns
    // false to stop.
    template <class F>
    void walk(double& limit2, bool inclusive, F&& leaf) const
    {
        if (a.nodes.empty() || b.nodes.empty())
            return;
        struct Item {
            int na, nb;
            double lb;
        };
        std::vector<Item> stack;
        stack.push_back({0, 0, lb(0, 0)});
        while (!stack.empty()) {
            const Item it = stack.back();
            stack.pop_back();
            if (inclusive ? it.lb > limit2 : it.lb >= limit2)
                continue;
            const Node& A = a.nodes[size_t(it.na)];
            const Node& B = b.nodes[size_t(it.nb)];
            const bool aLeaf = A.left < 0, bLeaf = B.left < 0;
            if (aLeaf && bLeaf) {
                for (int i = A.first; i < A.first + A.count; ++i) {
                    const int pa = a.order[size_t(i)];
                    const Prim qa = a.prim(pa);
                    for (int j = B.first; j < B.first + B.count; ++j) {
                        const int pb = b.order[size_t(j)];
                        if (!leaf(pa, qa, pb, primB(pb)))
                            return;
                    }
                }
                continue;
            }
            const bool splitA = bLeaf || (!aLeaf && extent(A.lo, A.hi) >= extent(bLo[size_t(it.nb)], bHi[size_t(it.nb)]));
            Item c1, c2;
            if (splitA) {
                c1 = {A.left, it.nb, lb(A.left, it.nb)};
                c2 = {A.right, it.nb, lb(A.right, it.nb)};
            } else {
                c1 = {it.na, B.left, lb(it.na, B.left)};
                c2 = {it.na, B.right, lb(it.na, B.right)};
            }
            // The nearer looked at first.
            if (c1.lb < c2.lb)
                std::swap(c1, c2);
            stack.push_back(c1);
            stack.push_back(c2);
        }
    }
};

} // namespace

ProxResult proxClosest(const ProxSet& A, const gp_Trsf& ta, const ProxSet& B, const gp_Trsf& tb, double upTo, double stopAt)
{
    const ProxSet::Impl& ia = ProxAccess::of(A);
    const ProxSet::Impl& ib = ProxAccess::of(B);
    ProxResult out;
    // The smaller carried into the other's coordinates.
    const bool swap = ib.pts.size() > ia.pts.size();
    const Pairing pr = swap ? Pairing(ib, tb, ia, ta) : Pairing(ia, ta, ib, tb);
    double best2 = std::isfinite(upTo) ? upTo * upTo : kInf;
    const double stop2 = stopAt >= 0 ? stopAt * stopAt : -1;
    P bestA{0, 0, 0}, bestB{0, 0, 0};
    int ba = -1, bb = -1;
    pr.walk(best2, true, [&](int pa, const Prim& qa, int pb, const Prim& qb) {
        P x, y;
        const double dd = primDist(qa, qb, x, y);
        if (dd < best2 || (ba < 0 && dd <= best2)) {
            best2 = dd;
            bestA = x;
            bestB = y;
            ba = pa;
            bb = pb;
            if (dd <= stop2)
                return false;
        }
        return true;
    });
    if (ba < 0)
        return out;
    const Xf world = Xf::of(swap ? tb : ta);
    out.distance = std::sqrt(best2);
    out.a = world(swap ? bestB : bestA);
    out.b = world(swap ? bestA : bestB);
    out.primA = swap ? bb : ba;
    out.primB = swap ? ba : bb;
    return out;
}

std::vector<std::pair<int, int>> proxNear(const ProxSet& A, const gp_Trsf& ta, const ProxSet& B, const gp_Trsf& tb, double within, size_t cap)
{
    std::vector<std::pair<int, int>> out;
    const Pairing pr(ProxAccess::of(A), ta, ProxAccess::of(B), tb);
    double limit2 = within * within;
    pr.walk(limit2, true, [&](int pa, const Prim& qa, int pb, const Prim& qb) {
        P x, y;
        if (primDist(qa, qb, x, y) <= limit2)
            out.push_back({pa, pb});
        return out.size() < cap;
    });
    return out;
}

namespace {

// x . n over the parts of `from`'s triangles inside `of` (whose coordinates `toOf` takes them to), in `from`'s coordinates
// about `origin`: a third of each piece's cone to the origin.
double fluxInside(const ProxSet::Impl& from, const ProxSet::Impl& of, const Xf& toOf, const Xf& toFrame, const P& origin, double resolution,
                  bool takeShared)
{
    const P lo = of.nodes.empty() ? P{0, 0, 0} : of.nodes[0].lo;
    const P hi = of.nodes.empty() ? P{0, 0, 0} : of.nodes[0].hi;
    const double res2 = resolution * resolution;
    const double on = 1e-9 * std::max(1.0, std::sqrt(d2(lo, hi)));   // on the other's surface
    double sum = 0;
    const auto take = [&](const P* f) {
        const P a = sub(f[0], origin), b = sub(f[1], origin), c = sub(f[2], origin);
        sum += dot(a, cross(b, c)) / 6;
    };
    // A piece of triangle (corners in `of`'s coordinates t, and in the frame's f).
    std::function<void(const P*, const P*, int)> piece = [&](const P* t, const P* f, int depth) {
        const P g = mul(add3(t[0], t[1], t[2]), 1.0 / 3);
        const double r2 = std::max({d2(g, t[0]), d2(g, t[1]), d2(g, t[2])});
        P at, n{0, 0, 0};
        int which = -1;
        const double dd = of.nearest(g, at, which, &n);
        if (which < 0)
            return;
        if (dd <= on * on) {
            // In the other's surface: where both have a face, facing the same way, the overlap's boundary is there once
            // (taken from the first's side); facing each other, they only touch.
            bool flat = true;
            for (int k = 0; k < 3 && flat; ++k) {
                P a2;
                int w2 = -1;
                flat = of.nearest(t[k], a2, w2) <= on * on;
            }
            if (flat || depth >= 7 || r2 <= res2) {
                if (takeShared && dot(cross(sub(t[1], t[0]), sub(t[2], t[0])), n) > 0)
                    take(f);
                return;
            }
        } else if (dd > r2 || depth >= 7 || r2 <= res2) {
            if (dot(sub(g, at), n) < 0)
                take(f);
            return;
        }
        const P tm[3] = {mid(t[0], t[1]), mid(t[1], t[2]), mid(t[2], t[0])};
        const P fm[3] = {mid(f[0], f[1]), mid(f[1], f[2]), mid(f[2], f[0])};
        const P t0[3] = {t[0], tm[0], tm[2]}, f0[3] = {f[0], fm[0], fm[2]};
        const P t1[3] = {tm[0], t[1], tm[1]}, f1[3] = {fm[0], f[1], fm[1]};
        const P t2[3] = {tm[2], tm[1], t[2]}, f2[3] = {fm[2], fm[1], f[2]};
        const P t3[3] = {tm[0], tm[1], tm[2]}, f3[3] = {fm[0], fm[1], fm[2]};
        piece(t0, f0, depth + 1);
        piece(t1, f1, depth + 1);
        piece(t2, f2, depth + 1);
        piece(t3, f3, depth + 1);
    };
    for (const auto& q : from.prims) {
        if (q[2] < 0)
            continue;
        P t[3], f[3];
        P tlo{kInf, kInf, kInf}, thi{-kInf, -kInf, -kInf};
        for (int k = 0; k < 3; ++k) {
            const P& v = from.pts[size_t(q[size_t(k)])];
            t[k] = toOf(v);
            f[k] = toFrame(v);
            for (size_t a = 0; a < 3; ++a) {
                tlo[a] = std::min(tlo[a], t[k][a]);
                thi[a] = std::max(thi[a], t[k][a]);
            }
        }
        if (boxD2(tlo, thi, lo, hi) > 0)
            continue;   // outside its box: outside it
        piece(t, f, 0);
    }
    return sum;
}

} // namespace

double proxOverlapVolume(const ProxSet& A, const gp_Trsf& ta, const ProxSet& B, const gp_Trsf& tb, double resolution)
{
    const ProxSet::Impl& ia = ProxAccess::of(A);
    const ProxSet::Impl& ib = ProxAccess::of(B);
    if (!ia.closed || !ib.closed || !ia.tris || !ib.tris || ia.nodes.empty() || ib.nodes.empty())
        return std::numeric_limits<double>::quiet_NaN();
    gp_Trsf aToB = tb.Inverted();
    aToB.Multiply(ta);
    gp_Trsf bToA = ta.Inverted();
    bToA.Multiply(tb);
    const Xf ab = Xf::of(aToB), ba = Xf::of(bToA), id;
    // About the middle of where their boxes meet (A's coordinates): the pieces cut short of the crossing don't quite close,
    // and nearer the origin that costs less.
    P lo = ia.nodes[0].lo, hi = ia.nodes[0].hi;
    {
        const Node& nb = ib.nodes[0];
        P blo{kInf, kInf, kInf}, bhi{-kInf, -kInf, -kInf};
        for (int c = 0; c < 8; ++c) {
            const P corner{(c & 1) ? nb.hi[0] : nb.lo[0], (c & 2) ? nb.hi[1] : nb.lo[1], (c & 4) ? nb.hi[2] : nb.lo[2]};
            const P w = ba(corner);
            for (size_t k = 0; k < 3; ++k) {
                blo[k] = std::min(blo[k], w[k]);
                bhi[k] = std::max(bhi[k], w[k]);
            }
        }
        for (size_t k = 0; k < 3; ++k) {
            lo[k] = std::max(lo[k], blo[k]);
            hi[k] = std::min(hi[k], bhi[k]);
        }
    }
    const P origin = mid(lo, hi);
    const double v = fluxInside(ia, ib, ab, id, origin, resolution, true) + fluxInside(ib, ia, ba, ba, origin, resolution, false);
    return std::max(0.0, v);
}

double proxPenetration(const ProxSet& A, const gp_Trsf& ta, const ProxSet& B, const gp_Trsf& tb)
{
    const ProxSet::Impl& ia = ProxAccess::of(A);
    const ProxSet::Impl& ib = ProxAccess::of(B);
    double deepest = 0;
    auto into = [&](const ProxSet::Impl& from, const gp_Trsf& tf, const ProxSet::Impl& of, const gp_Trsf& to) {
        if (!of.closed || !of.tris || of.nodes.empty())
            return;
        gp_Trsf t = to.Inverted();
        t.Multiply(tf);
        const Xf x = Xf::of(t);
        const auto probe = [&](const P& v0) {
            const P v = x(v0);
            if (pointBoxD2(v, of.nodes[0].lo, of.nodes[0].hi) > 0)
                return;
            P at, n{0, 0, 0};
            int which = -1;
            const double dd = of.nearest(v, at, which, &n);
            if (which >= 0 && dot(sub(v, at), n) < 0)
                deepest = std::max(deepest, std::sqrt(dd));
        };
        // Corners, and each triangle's middle (a box's face sunk in another has its corners on the other's faces).
        for (const P& v0 : from.pts)
            probe(v0);
        for (const auto& q : from.prims)
            if (q[2] >= 0)
                probe(mul(add(add(from.pts[size_t(q[0])], from.pts[size_t(q[1])]), from.pts[size_t(q[2])]), 1.0 / 3));
    };
    into(ia, ta, ib, tb);
    into(ib, tb, ia, ta);
    return deepest;
}

} // namespace cc::kernel
