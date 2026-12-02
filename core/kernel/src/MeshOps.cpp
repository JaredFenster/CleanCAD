#include "cc/kernel/MeshOps.h"

#include "cc/kernel/Exchange.h"
#include "cc/kernel/Faults.h"
#include "cc/kernel/Mesh.h"

#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <BRepBndLib.hxx>
#include <Poly_Triangulation.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS_Wire.hxx>
#include <Geom_BSplineSurface.hxx>
#include <TColStd_Array1OfInteger.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TColgp_Array2OfPnt.hxx>
#include <gp_GTrsf.hxx>
#include <gp_Pln.hxx>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <unordered_map>

namespace cc::kernel {

namespace {

using P = std::array<double, 3>;

P sub(const P& a, const P& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
P add(const P& a, const P& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
P mul(const P& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double dot(const P& a, const P& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
P cross(const P& a, const P& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double norm(const P& a) { return std::sqrt(dot(a, a)); }
P unit(const P& a)
{
    const double n = norm(a);
    return n > 1e-300 ? mul(a, 1.0 / n) : P{0, 0, 0};
}
P normalOf(const TriMesh& m, const std::array<int, 3>& t)
{
    return cross(sub(m.points[size_t(t[1])], m.points[size_t(t[0])]), sub(m.points[size_t(t[2])], m.points[size_t(t[0])]));
}

uint64_t edgeKey(int a, int b)
{
    if (a > b)
        std::swap(a, b);
    return (uint64_t(uint32_t(a)) << 32) | uint32_t(b);
}

double sizeOf(const TriMesh& m)
{
    P lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
    for (const P& p : m.points)
        for (size_t k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], p[k]);
            hi[k] = std::max(hi[k], p[k]);
        }
    return m.points.empty() ? 0 : std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
}

// Each edge with the triangles using it.
std::unordered_map<uint64_t, std::vector<int>> edgeMap(const TriMesh& m)
{
    std::unordered_map<uint64_t, std::vector<int>> out;
    out.reserve(m.tris.size() * 2);
    for (size_t t = 0; t < m.tris.size(); ++t)
        for (int k = 0; k < 3; ++k)
            out[edgeKey(m.tris[t][size_t(k)], m.tris[t][size_t((k + 1) % 3)])].push_back(int(t));
    return out;
}

void dropUnused(TriMesh& m)
{
    std::vector<int> map(m.points.size(), -1);
    std::vector<P> kept;
    kept.reserve(m.points.size());
    for (auto& t : m.tris)
        for (int& v : t) {
            if (map[size_t(v)] < 0) {
                map[size_t(v)] = int(kept.size());
                kept.push_back(m.points[size_t(v)]);
            }
            v = map[size_t(v)];
        }
    m.points = std::move(kept);
}

// Pieces: a number per triangle, across edges.
std::vector<int> piecesOf(const TriMesh& m, int* count)
{
    const auto edges = edgeMap(m);
    std::vector<int> piece(m.tris.size(), -1);
    int n = 0;
    std::vector<int> stack;
    for (size_t s = 0; s < m.tris.size(); ++s) {
        if (piece[s] >= 0)
            continue;
        piece[s] = n;
        stack.push_back(int(s));
        while (!stack.empty()) {
            const int t = stack.back();
            stack.pop_back();
            for (int k = 0; k < 3; ++k) {
                const auto& around = edges.at(edgeKey(m.tris[size_t(t)][size_t(k)], m.tris[size_t(t)][size_t((k + 1) % 3)]));
                for (int o : around)
                    if (piece[size_t(o)] < 0) {
                        piece[size_t(o)] = n;
                        stack.push_back(o);
                    }
            }
        }
        ++n;
    }
    if (count)
        *count = n;
    return piece;
}

// Boundary loops: chains of edges used once, directed as the triangle uses them.
std::vector<std::vector<int>> boundaryLoops(const TriMesh& m)
{
    const auto edges = edgeMap(m);
    std::unordered_map<int, std::vector<int>> next;
    std::set<std::pair<int, int>> directed;
    for (const auto& t : m.tris)
        for (int k = 0; k < 3; ++k) {
            const int a = t[size_t(k)], b = t[size_t((k + 1) % 3)];
            if (edges.at(edgeKey(a, b)).size() == 1) {
                next[a].push_back(b);
                next[b].push_back(a);
                directed.insert({a, b});
            }
        }
    std::vector<std::vector<int>> loops;
    std::set<uint64_t> used;
    for (const auto& [start, nexts] : next)
        for (int first : nexts) {
            if (used.count(edgeKey(start, first)))
                continue;
            std::vector<int> loop{start};
            int at = first;
            used.insert(edgeKey(start, first));
            bool closed = false;
            while (loop.size() < m.points.size() + 1) {
                if (at == start) {
                    closed = true;
                    break;
                }
                loop.push_back(at);
                const auto it = next.find(at);
                if (it == next.end())
                    break;
                int step = -1;
                for (int c : it->second)
                    if (!used.count(edgeKey(at, c))) {
                        step = c;
                        break;
                    }
                if (step < 0)
                    break;
                used.insert(edgeKey(at, step));
                at = step;
            }
            if (closed && loop.size() >= 3) {
                // As the triangle beside its first edge runs (the rest agree, once wound).
                if (!directed.count({loop[0], loop[1]}))
                    std::reverse(loop.begin(), loop.end());
                loops.push_back(std::move(loop));
            }
        }
    return loops;
}

// A loop of points closed with triangles (seen from the side its own winding faces): ears clipped in its best plane, a
// fan about its centre if it folds too much for that.
void fillLoop(TriMesh& m, std::vector<int> loop)
{
    P c{0, 0, 0};
    for (int v : loop)
        c = add(c, m.points[size_t(v)]);
    c = mul(c, 1.0 / double(loop.size()));
    P n{0, 0, 0};   // Newell
    for (size_t i = 0; i < loop.size(); ++i)
        n = add(n, cross(sub(m.points[size_t(loop[i])], c), sub(m.points[size_t(loop[(i + 1) % loop.size()])], c)));
    n = unit(n);
    P u = std::abs(n[0]) < 0.8 ? P{1, 0, 0} : P{0, 1, 0};
    u = unit(sub(u, mul(n, dot(u, n))));
    const P w = cross(n, u);
    const auto flat = [&](int v) {
        const P d = sub(m.points[size_t(v)], c);
        return std::array<double, 2>{dot(d, u), dot(d, w)};
    };
    const auto turn = [&](int a, int b, int d) {
        const auto pa = flat(a), pb = flat(b), pd = flat(d);
        return (pb[0] - pa[0]) * (pd[1] - pa[1]) - (pb[1] - pa[1]) * (pd[0] - pa[0]);
    };
    std::vector<std::array<int, 3>> made;
    std::vector<int> left = loop;
    int guard = int(left.size()) * int(left.size()) + 8;
    while (left.size() > 3 && guard-- > 0) {
        bool clipped = false;
        size_t best = left.size();
        double bestQuality = -1;
        for (size_t i = 0; i < left.size(); ++i) {
            const int a = left[(i + left.size() - 1) % left.size()], b = left[i], d = left[(i + 1) % left.size()];
            if (turn(a, b, d) <= 1e-14)
                continue;
            bool empty = true;
            for (int o : left) {
                if (o == a || o == b || o == d)
                    continue;
                if (turn(a, b, o) >= 0 && turn(b, d, o) >= 0 && turn(d, a, o) >= 0) {
                    empty = false;
                    break;
                }
            }
            if (!empty)
                continue;
            // The fairest ear first, so a hole doesn't fill with slivers (a long loop: the first, or it would take all day).
            if (left.size() > 300) {
                best = i;
                break;
            }
            const double area = turn(a, b, d);
            const double ab = norm(sub(m.points[size_t(a)], m.points[size_t(b)])), bd = norm(sub(m.points[size_t(b)], m.points[size_t(d)])),
                         da = norm(sub(m.points[size_t(d)], m.points[size_t(a)]));
            const double q = area / std::max(1e-30, ab * ab + bd * bd + da * da);
            if (q > bestQuality) {
                bestQuality = q;
                best = i;
            }
        }
        if (best < left.size()) {
            const size_t i = best;
            made.push_back({left[(i + left.size() - 1) % left.size()], left[i], left[(i + 1) % left.size()]});
            left.erase(left.begin() + std::ptrdiff_t(i));
            clipped = true;
        }
        if (!clipped)
            break;
    }
    if (left.size() == 3) {
        made.push_back({left[0], left[1], left[2]});
        m.tris.insert(m.tris.end(), made.begin(), made.end());
        return;
    }
    // Folded: a fan.
    const int centre = int(m.points.size());
    m.points.push_back(c);
    for (size_t i = 0; i < loop.size(); ++i)
        m.tris.push_back({loop[i], loop[(i + 1) % loop.size()], centre});
}

// ---- Edge collapse, shared by Reduce and Remesh

class Collapser {
public:
    explicit Collapser(TriMesh& mesh) : m(mesh), alive(mesh.tris.size(), 1), around(mesh.points.size())
    {
        for (size_t t = 0; t < m.tris.size(); ++t)
            for (int v : m.tris[t])
                around[size_t(v)].push_back(int(t));
    }

    TriMesh& m;
    std::vector<char> alive;
    std::vector<std::vector<int>> around;
    int live() const { return int(std::count(alive.begin(), alive.end(), 1)); }

    bool isBoundary(int a, int b) const
    {
        int n = 0;
        for (int t : around[size_t(a)])
            if (alive[size_t(t)] && has(t, b))
                ++n;
        return n == 1;
    }
    bool has(int t, int v) const
    {
        const auto& q = m.tris[size_t(t)];
        return q[0] == v || q[1] == v || q[2] == v;
    }
    std::vector<int> neighbours(int v) const
    {
        std::vector<int> out;
        for (int t : around[size_t(v)])
            if (alive[size_t(t)])
                for (int o : m.tris[size_t(t)])
                    if (o != v)
                        out.push_back(o);
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    // Would moving a and b together at `to` keep the surface a surface, with nothing turned over?
    bool can(int a, int b, const P& to) const
    {
        int shared = 0;
        for (int t : around[size_t(a)])
            if (alive[size_t(t)] && has(t, b))
                ++shared;
        if (shared == 0 || shared > 2)
            return false;
        const auto na = neighbours(a), nb = neighbours(b);
        std::vector<int> common;
        std::set_intersection(na.begin(), na.end(), nb.begin(), nb.end(), std::back_inserter(common));
        if (int(common.size()) != shared)
            return false;
        const auto keeps = [&](int v, int other) {
            for (int t : around[size_t(v)]) {
                if (!alive[size_t(t)] || has(t, other))
                    continue;
                const auto& q = m.tris[size_t(t)];
                P pts[3];
                for (int k = 0; k < 3; ++k)
                    pts[k] = q[size_t(k)] == v ? to : m.points[size_t(q[size_t(k)])];
                const P before = normalOf(m, q);
                const P after = cross(sub(pts[1], pts[0]), sub(pts[2], pts[0]));
                const double lb = norm(before), la = norm(after);
                if (la < 1e-12 * std::max(1.0, lb) || (lb > 0 && dot(before, after) < 0.2 * la * lb))
                    return false;
            }
            return true;
        };
        return keeps(a, b) && keeps(b, a);
    }

    void collapse(int a, int b, const P& to)
    {
        m.points[size_t(a)] = to;
        for (int t : around[size_t(b)]) {
            if (!alive[size_t(t)])
                continue;
            if (has(t, a)) {
                alive[size_t(t)] = 0;
            } else {
                for (int& v : m.tris[size_t(t)])
                    if (v == b)
                        v = a;
                around[size_t(a)].push_back(t);
            }
        }
        around[size_t(b)].clear();
        auto& list = around[size_t(a)];
        list.erase(std::remove_if(list.begin(), list.end(), [&](int t) { return !alive[size_t(t)]; }), list.end());
    }

    void finish()
    {
        std::vector<std::array<int, 3>> kept;
        kept.reserve(m.tris.size());
        for (size_t t = 0; t < m.tris.size(); ++t)
            if (alive[t])
                kept.push_back(m.tris[t]);
        m.tris = std::move(kept);
        dropUnused(m);
    }
};

// A symmetric 4x4 quadric.
struct Quadric {
    double a2 = 0, ab = 0, ac = 0, ad = 0, b2 = 0, bc = 0, bd = 0, c2 = 0, cd = 0, d2 = 0;
    void addPlane(const P& n, double d, double weight)
    {
        a2 += weight * n[0] * n[0];
        ab += weight * n[0] * n[1];
        ac += weight * n[0] * n[2];
        ad += weight * n[0] * d;
        b2 += weight * n[1] * n[1];
        bc += weight * n[1] * n[2];
        bd += weight * n[1] * d;
        c2 += weight * n[2] * n[2];
        cd += weight * n[2] * d;
        d2 += weight * d * d;
    }
    Quadric operator+(const Quadric& q) const
    {
        Quadric r = *this;
        r.a2 += q.a2; r.ab += q.ab; r.ac += q.ac; r.ad += q.ad; r.b2 += q.b2;
        r.bc += q.bc; r.bd += q.bd; r.c2 += q.c2; r.cd += q.cd; r.d2 += q.d2;
        return r;
    }
    double error(const P& p) const
    {
        const double x = p[0], y = p[1], z = p[2];
        return a2 * x * x + 2 * ab * x * y + 2 * ac * x * z + 2 * ad * x + b2 * y * y + 2 * bc * y * z + 2 * bd * y + c2 * z * z + 2 * cd * z + d2;
    }
    bool optimum(P& out) const
    {
        const double det = a2 * (b2 * c2 - bc * bc) - ab * (ab * c2 - bc * ac) + ac * (ab * bc - b2 * ac);
        const double scale = a2 * b2 * c2;
        if (std::abs(det) < 1e-9 * std::max(std::abs(scale), 1e-30))
            return false;
        out[0] = (-ad * (b2 * c2 - bc * bc) + bd * (ab * c2 - ac * bc) - cd * (ab * bc - ac * b2)) / det;
        out[1] = (a2 * (-bd * c2 + bc * cd) - ab * (-ad * c2 + ac * cd) + ac * (-ad * bc + ac * bd)) / det;
        out[2] = (a2 * (-b2 * cd + bd * bc) - ab * (-ab * cd + bd * ac) + ad * (ab * bc - b2 * ac)) / det;
        return true;
    }
};

// ---- Closest point on a triangle mesh (for Remesh's projection)

class Nearest {
public:
    explicit Nearest(const TriMesh& mesh) : m(mesh), order(mesh.tris.size())
    {
        std::iota(order.begin(), order.end(), 0);
        if (!order.empty())
            build(0, int(order.size()));
    }

    P closest(const P& p, int* triangle = nullptr) const
    {
        P best = p;
        double bestD = 1e300;
        int tri = -1;
        if (!nodes.empty())
            walk(0, p, best, bestD, tri);
        if (triangle)
            *triangle = tri;
        return best;
    }

    // A distance bound needs only one triangle inside the radius, not the exact nearest point. Use the same triangle
    // calculation and final square root as closest(), so remeshing keeps its original acceptance threshold.
    bool within(const P& p, double distance) const
    {
        return !nodes.empty() && withinNode(0, p, distance,
            std::nextafter(distance * distance, std::numeric_limits<double>::infinity()));
    }

private:
    struct Node {
        P lo, hi;
        int left = -1, right = -1, first = 0, count = 0;
    };
    const TriMesh& m;
    std::vector<int> order;
    std::vector<Node> nodes;

    int build(int first, int count)
    {
        Node n;
        n.lo = {1e300, 1e300, 1e300};
        n.hi = {-1e300, -1e300, -1e300};
        for (int i = first; i < first + count; ++i)
            for (int v : m.tris[size_t(order[size_t(i)])])
                for (size_t k = 0; k < 3; ++k) {
                    n.lo[k] = std::min(n.lo[k], m.points[size_t(v)][k]);
                    n.hi[k] = std::max(n.hi[k], m.points[size_t(v)][k]);
                }
        const int at = int(nodes.size());
        nodes.push_back(n);
        if (count <= 6) {
            nodes[size_t(at)].first = first;
            nodes[size_t(at)].count = count;
            return at;
        }
        const P e = sub(n.hi, n.lo);
        const size_t axis = e[0] > e[1] && e[0] > e[2] ? 0 : e[1] > e[2] ? 1 : 2;
        const auto mid = order.begin() + first + count / 2;
        std::nth_element(order.begin() + first, mid, order.begin() + first + count, [&](int x, int y) {
            const auto& a = m.tris[size_t(x)];
            const auto& b = m.tris[size_t(y)];
            return m.points[size_t(a[0])][axis] + m.points[size_t(a[1])][axis] + m.points[size_t(a[2])][axis] <
                   m.points[size_t(b[0])][axis] + m.points[size_t(b[1])][axis] + m.points[size_t(b[2])][axis];
        });
        const int l = build(first, count / 2), r = build(first + count / 2, count - count / 2);
        nodes[size_t(at)].left = l;
        nodes[size_t(at)].right = r;
        return at;
    }

    static double boxDistance(const Node& n, const P& p)
    {
        double d = 0;
        for (size_t k = 0; k < 3; ++k) {
            const double e = std::max({n.lo[k] - p[k], 0.0, p[k] - n.hi[k]});
            d += e * e;
        }
        return d;
    }

    // Ericson's closest point on a triangle.
    static P onTriangle(const P& p, const P& a, const P& b, const P& c)
    {
        const P ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
        const double d1 = dot(ab, ap), d2 = dot(ac, ap);
        if (d1 <= 0 && d2 <= 0)
            return a;
        const P bp = sub(p, b);
        const double d3 = dot(ab, bp), d4 = dot(ac, bp);
        if (d3 >= 0 && d4 <= d3)
            return b;
        const double vc = d1 * d4 - d3 * d2;
        if (vc <= 0 && d1 >= 0 && d3 <= 0)
            return add(a, mul(ab, d1 / (d1 - d3)));
        const P cp = sub(p, c);
        const double d5 = dot(ab, cp), d6 = dot(ac, cp);
        if (d6 >= 0 && d5 <= d6)
            return c;
        const double vb = d5 * d2 - d1 * d6;
        if (vb <= 0 && d2 >= 0 && d6 <= 0)
            return add(a, mul(ac, d2 / (d2 - d6)));
        const double va = d3 * d6 - d5 * d4;
        if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0)
            return add(b, mul(sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
        const double denom = 1.0 / (va + vb + vc);
        return add(a, add(mul(ab, vb * denom), mul(ac, vc * denom)));
    }

    bool withinNode(int at, const P& p, double distance, double distanceSquared) const
    {
        const Node& n = nodes[size_t(at)];
        if (n.left < 0) {
            for (int i = n.first; i < n.first + n.count; ++i) {
                const auto& t = m.tris[size_t(order[size_t(i)])];
                const P q = onTriangle(p, m.points[size_t(t[0])], m.points[size_t(t[1])], m.points[size_t(t[2])]);
                if (norm(sub(q, p)) <= distance)
                    return true;
            }
            return false;
        }
        const double dl = boxDistance(nodes[size_t(n.left)], p), dr = boxDistance(nodes[size_t(n.right)], p);
        const int first = dl < dr ? n.left : n.right, second = dl < dr ? n.right : n.left;
        return (std::min(dl, dr) <= distanceSquared && withinNode(first, p, distance, distanceSquared)) ||
               (std::max(dl, dr) <= distanceSquared && withinNode(second, p, distance, distanceSquared));
    }

    void walk(int at, const P& p, P& best, double& bestD, int& bestTri) const
    {
        const Node& n = nodes[size_t(at)];
        if (n.left < 0) {
            for (int i = n.first; i < n.first + n.count; ++i) {
                const auto& t = m.tris[size_t(order[size_t(i)])];
                const P q = onTriangle(p, m.points[size_t(t[0])], m.points[size_t(t[1])], m.points[size_t(t[2])]);
                const P e = sub(q, p);
                const double d = dot(e, e);
                if (d < bestD) {
                    bestD = d;
                    best = q;
                    bestTri = order[size_t(i)];
                }
            }
            return;
        }
        const double dl = boxDistance(nodes[size_t(n.left)], p), dr = boxDistance(nodes[size_t(n.right)], p);
        const int firstChild = dl < dr ? n.left : n.right, second = dl < dr ? n.right : n.left;
        if (std::min(dl, dr) < bestD)
            walk(firstChild, p, best, bestD, bestTri);
        if (std::max(dl, dr) < bestD)
            walk(second, p, best, bestD, bestTri);
    }
};

} // namespace

// ---- To and from shapes

TriMesh meshOf(const TopoDS_Shape& shapeIn, double deflection, double angle)
{
    TriMesh out;
    TopoDS_Shape shape = shapeIn;
    const bool mesh = isMeshShape(shape);
    if (!mesh) {
        shape = BRepBuilderAPI_Copy(shapeIn, true, false).Shape();
        if (deflection <= 0) {
            Bnd_Box box;
            BRepBndLib::Add(shape, box);
            deflection = box.IsVoid() ? 0.1 : std::max(1e-4, std::sqrt(box.SquareExtent()) * 1e-3);
        }
        BRepMesh_IncrementalMesh mesher(shape, deflection, false, angle, false);
    }
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face& face = TopoDS::Face(ex.Current());
        TopLoc_Location loc;
        const Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
        if (tri.IsNull())
            continue;
        const gp_Trsf trsf = loc.Transformation();
        const bool reversed = !mesh && face.Orientation() == TopAbs_REVERSED;
        const int base = int(out.points.size());
        for (int i = 1; i <= tri->NbNodes(); ++i) {
            const gp_Pnt p = tri->Node(i).Transformed(trsf);
            out.points.push_back({p.X(), p.Y(), p.Z()});
        }
        for (int i = 1; i <= tri->NbTriangles(); ++i) {
            int a, b, c;
            tri->Triangle(i).Get(a, b, c);
            if (reversed)
                std::swap(b, c);
            out.tris.push_back({base + a - 1, base + b - 1, base + c - 1});
        }
    }
    weldMesh(out);
    return out;
}

TopoDS_Shape meshShapeOf(const TriMesh& m, const std::vector<int>* groups)
{
    if (m.tris.empty())
        throw ExchangeError("the mesh has no triangles left");
    if (!groups) {
        return meshShape(m.points, m.tris);
    }
    std::map<int, std::vector<std::array<int, 3>>> byGroup;
    for (size_t t = 0; t < m.tris.size(); ++t)
        byGroup[(*groups)[t]].push_back(m.tris[t]);
    if (byGroup.size() == 1)
        return meshShape(m.points, m.tris);
    BRep_Builder b;
    TopoDS_Compound all;
    b.MakeCompound(all);
    for (const auto& [g, tris] : byGroup) {
        std::vector<int> map(m.points.size(), -1);
        std::vector<P> pts;
        std::vector<std::array<int, 3>> own;
        own.reserve(tris.size());
        for (auto t : tris) {
            for (int& v : t) {
                if (map[size_t(v)] < 0) {
                    map[size_t(v)] = int(pts.size());
                    pts.push_back(m.points[size_t(v)]);
                }
                v = map[size_t(v)];
            }
            own.push_back(t);
        }
        const TopoDS_Shape one = meshShape(pts, own);
        for (TopExp_Explorer ex(one, TopAbs_FACE); ex.More(); ex.Next())
            b.Add(all, ex.Current());
    }
    return all;
}

void weldMesh(TriMesh& m)
{
    if (m.points.empty())
        return;
    P lo{1e300, 1e300, 1e300};
    for (const P& p : m.points)
        for (size_t k = 0; k < 3; ++k)
            lo[k] = std::min(lo[k], p[k]);
    const double cell = std::max(sizeOf(m), 1e-9) * 1e-6;
    std::map<std::array<int64_t, 3>, int> at;
    std::vector<P> unique;
    std::vector<int> map(m.points.size());
    for (size_t i = 0; i < m.points.size(); ++i) {
        const P& v = m.points[i];
        const std::array<int64_t, 3> key{int64_t(std::llround((v[0] - lo[0]) / cell)), int64_t(std::llround((v[1] - lo[1]) / cell)),
                                         int64_t(std::llround((v[2] - lo[2]) / cell))};
        const auto [it, fresh] = at.emplace(key, int(unique.size()));
        if (fresh)
            unique.push_back(v);
        map[i] = it->second;
    }
    m.points = std::move(unique);
    std::vector<std::array<int, 3>> kept;
    kept.reserve(m.tris.size());
    for (const auto& t : m.tris) {
        const std::array<int, 3> q{map[size_t(t[0])], map[size_t(t[1])], map[size_t(t[2])]};
        if (q[0] != q[1] && q[1] != q[2] && q[0] != q[2])
            kept.push_back(q);
    }
    m.tris = std::move(kept);
    dropUnused(m);
}

TopoDS_Shape transformMeshShape(const TopoDS_Shape& shape, const gp_GTrsf& t)
{
    const auto image = [&](double x, double y, double z) {
        gp_XYZ p(x, y, z);
        t.Transforms(p);
        return p;
    };
    const gp_XYZ o = image(0, 0, 0);
    const bool mirrors = (image(1, 0, 0) - o).Crossed(image(0, 1, 0) - o).Dot(image(0, 0, 1) - o) < 0;
    BRep_Builder b;
    TopoDS_Compound all;
    b.MakeCompound(all);
    int faces = 0;
    TopoDS_Shape last;
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face& face = TopoDS::Face(ex.Current());
        TopLoc_Location loc;
        const Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
        if (tri.IsNull())
            continue;
        const gp_Trsf at = loc.Transformation();
        std::vector<P> points(size_t(tri->NbNodes()));
        for (int i = 1; i <= tri->NbNodes(); ++i) {
            gp_XYZ p = tri->Node(i).Transformed(at).XYZ();
            t.Transforms(p);
            points[size_t(i - 1)] = {p.X(), p.Y(), p.Z()};
        }
        std::vector<std::array<int, 3>> tris(size_t(tri->NbTriangles()));
        for (int i = 1; i <= tri->NbTriangles(); ++i) {
            int x, y, z;
            tri->Triangle(i).Get(x, y, z);
            tris[size_t(i - 1)] = mirrors ? std::array<int, 3>{x - 1, z - 1, y - 1} : std::array<int, 3>{x - 1, y - 1, z - 1};
        }
        last = meshShape(points, tris);
        for (TopExp_Explorer one(last, TopAbs_FACE); one.More(); one.Next())
            b.Add(all, one.Current());
        ++faces;
    }
    if (faces == 0)
        throw ExchangeError("the mesh has no triangles");
    return faces == 1 ? last : TopoDS_Shape(all);
}

// ---- Inspect and repair

MeshReport inspectMesh(const TriMesh& m)
{
    MeshReport r;
    r.points = int(m.points.size());
    r.triangles = int(m.tris.size());
    const auto edges = edgeMap(m);
    for (const auto& [key, tris] : edges) {
        if (tris.size() == 1)
            ++r.boundaryEdges;
        else if (tris.size() > 2)
            ++r.nonManifoldEdges;
        else {
            // The two should run opposite ways along it.
            const int a = int(key >> 32);
            const int b = int(key & 0xffffffffu);
            const auto runs = [&](int t) {
                const auto& q = m.tris[size_t(t)];
                for (int k = 0; k < 3; ++k)
                    if (q[size_t(k)] == a && q[size_t((k + 1) % 3)] == b)
                        return true;
                return false;
            };
            if (runs(tris[0]) == runs(tris[1]))
                r.consistent = false;
        }
    }
    piecesOf(m, &r.components);
    r.holes = int(boundaryLoops(m).size());
    r.closed = !m.tris.empty() && r.boundaryEdges == 0 && r.nonManifoldEdges == 0;
    for (const auto& t : m.tris) {
        const P n = normalOf(m, t);
        r.area += 0.5 * norm(n);
        r.volume += dot(m.points[size_t(t[0])], n) / 6.0;
    }
    return r;
}

MeshReport repairMesh(TriMesh& m, const RepairOptions& options)
{
    MeshReport did;
    const size_t before = m.tris.size();
    weldMesh(m);
    const double size = std::max(sizeOf(m), 1e-9);
    // No area to speak of (three points on a line).
    {
        std::vector<std::array<int, 3>> kept;
        kept.reserve(m.tris.size());
        for (const auto& t : m.tris)
            if (norm(normalOf(m, t)) > size * size * 1e-14)
                kept.push_back(t);
        m.tris = std::move(kept);
    }
    did.degenerate = int(before - m.tris.size());
    // The same triangle twice.
    {
        std::set<std::array<int, 3>> seen;
        std::vector<std::array<int, 3>> kept;
        kept.reserve(m.tris.size());
        for (const auto& t : m.tris) {
            std::array<int, 3> s = t;
            std::sort(s.begin(), s.end());
            if (seen.insert(s).second)
                kept.push_back(t);
            else
                ++did.duplicates;
        }
        m.tris = std::move(kept);
    }
    // Pieces too small to be anything.
    if (options.removeSmall > 0) {
        int n = 0;
        const auto piece = piecesOf(m, &n);
        std::vector<int> count(size_t(n), 0);
        for (int p : piece)
            ++count[size_t(p)];
        std::vector<std::array<int, 3>> kept;
        kept.reserve(m.tris.size());
        for (size_t t = 0; t < m.tris.size(); ++t)
            if (count[size_t(piece[t])] >= options.removeSmall)
                kept.push_back(m.tris[t]);
        for (int c : count)
            did.removedComponents += c < options.removeSmall;
        m.tris = std::move(kept);
        dropUnused(m);
    }
    // Winding: each triangle agreeing with the one it was reached from.
    if (options.orient && !m.tris.empty()) {
        const auto edges = edgeMap(m);
        std::vector<char> done(m.tris.size(), 0);
        std::vector<int> stack;
        for (size_t s = 0; s < m.tris.size(); ++s) {
            if (done[s])
                continue;
            done[s] = 1;
            stack.push_back(int(s));
            while (!stack.empty()) {
                const int t = stack.back();
                stack.pop_back();
                for (int k = 0; k < 3; ++k) {
                    const int a = m.tris[size_t(t)][size_t(k)], b = m.tris[size_t(t)][size_t((k + 1) % 3)];
                    const auto& around = edges.at(edgeKey(a, b));
                    if (around.size() != 2)
                        continue;
                    for (int o : around) {
                        if (o == t || done[size_t(o)])
                            continue;
                        auto& q = m.tris[size_t(o)];
                        bool same = false;
                        for (int j = 0; j < 3; ++j)
                            same = same || (q[size_t(j)] == a && q[size_t((j + 1) % 3)] == b);
                        if (same) {
                            std::swap(q[1], q[2]);
                            ++did.flipped;
                        }
                        done[size_t(o)] = 1;
                        stack.push_back(o);
                    }
                }
            }
        }
    }
    if (options.fillHoles) {
        const auto loops = boundaryLoops(m);
        for (auto loop : loops) {
            // The hole's triangles run opposite to the boundary's edges.
            std::reverse(loop.begin(), loop.end());
            fillLoop(m, std::move(loop));
            ++did.filled;
        }
    }
    // Each closed piece outwards (only now that holes are filled can its inside be told).
    if (options.orient && !m.tris.empty()) {
        int n = 0;
        const auto piece = piecesOf(m, &n);
        std::vector<double> volume(size_t(n), 0);
        for (size_t t = 0; t < m.tris.size(); ++t)
            volume[size_t(piece[t])] += dot(m.points[size_t(m.tris[t][0])], normalOf(m, m.tris[t]));
        const auto edges = edgeMap(m);
        std::vector<char> closed(size_t(n), 1);
        for (const auto& [key, tris] : edges)
            if (tris.size() != 2)
                closed[size_t(piece[size_t(tris[0])])] = 0;
        for (size_t t = 0; t < m.tris.size(); ++t)
            if (closed[size_t(piece[t])] && volume[size_t(piece[t])] < 0) {
                std::swap(m.tris[t][1], m.tris[t][2]);
                ++did.flipped;
            }
    }
    const MeshReport now = inspectMesh(m);
    MeshReport out = now;
    out.degenerate = did.degenerate;
    out.duplicates = did.duplicates;
    out.flipped = did.flipped;
    out.filled = did.filled;
    out.removedComponents = did.removedComponents;
    return out;
}

// ---- Reduce

void reduceMesh(TriMesh& m, int target)
{
    target = std::max(4, target);
    if (int(m.tris.size()) <= target)
        return;
    Collapser c(m);
    std::vector<Quadric> q(m.points.size());
    const auto edges = edgeMap(m);
    const double size = std::max(sizeOf(m), 1e-9);
    for (size_t t = 0; t < m.tris.size(); ++t) {
        const P raw = normalOf(m, m.tris[t]);
        const double area = norm(raw);
        if (area < 1e-30)
            continue;
        const P n = mul(raw, 1.0 / area);
        const double d = -dot(n, m.points[size_t(m.tris[t][0])]);
        for (int v : m.tris[t])
            q[size_t(v)].addPlane(n, d, area);
    }
    // Open boundaries held by planes square to them.
    for (const auto& [key, tris] : edges) {
        if (tris.size() != 1)
            continue;
        const int a = int(key >> 32), b = int(key & 0xffffffffu);
        const P e = sub(m.points[size_t(b)], m.points[size_t(a)]);
        const P n = unit(cross(e, normalOf(m, m.tris[size_t(tris[0])])));
        const double d = -dot(n, m.points[size_t(a)]);
        const double w = dot(e, e) * 100;
        q[size_t(a)].addPlane(n, d, w);
        q[size_t(b)].addPlane(n, d, w);
    }
    struct Item {
        double cost;
        int a, b;
        int va, vb;
        P to;
        bool operator<(const Item& o) const { return cost > o.cost; }
    };
    std::vector<int> version(m.points.size(), 0);
    std::priority_queue<Item> heap;
    const auto push = [&](int a, int b) {
        const Quadric sum = q[size_t(a)] + q[size_t(b)];
        P to;
        const P pa = m.points[size_t(a)], pb = m.points[size_t(b)];
        P mid = mul(add(pa, pb), 0.5);
        if (!sum.optimum(to) || norm(sub(to, mid)) > 2.0 * norm(sub(pa, pb)))
            to = mid;
        double best = sum.error(to);
        for (const P& other : {pa, pb, mid}) {
            const double e = sum.error(other);
            if (e < best) {
                best = e;
                to = other;
            }
        }
        // A tie-break on length, or a flat region would collapse any old way.
        heap.push({best + 1e-9 * dot(sub(pa, pb), sub(pa, pb)) / (size * size), a, b, version[size_t(a)], version[size_t(b)], to});
    };
    for (const auto& [key, tris] : edges)
        push(int(key >> 32), int(key & 0xffffffffu));
    int live = int(m.tris.size());
    while (live > target && !heap.empty()) {
        const Item it = heap.top();
        heap.pop();
        if (it.va != version[size_t(it.a)] || it.vb != version[size_t(it.b)])
            continue;
        if (!c.can(it.a, it.b, it.to))
            continue;
        int shared = 0;
        for (int t : c.around[size_t(it.a)])
            if (c.alive[size_t(t)] && c.has(t, it.b))
                ++shared;
        c.collapse(it.a, it.b, it.to);
        live -= shared;
        q[size_t(it.a)] = q[size_t(it.a)] + q[size_t(it.b)];
        ++version[size_t(it.a)];
        version[size_t(it.b)] = -1;
        for (int n : c.neighbours(it.a)) {
            ++version[size_t(n)];
            for (int o : c.neighbours(n))
                if (o > n || o == it.a)
                    push(n, o);
        }
    }
    c.finish();
}

// ---- Remesh

void remeshMesh(TriMesh& m, double target, int iterations, double featureAngle)
{
    if (m.tris.empty())
        return;
    auto phaseStarted = std::chrono::steady_clock::now();
    std::array<double, 5> phaseMs{};
    const auto phaseDone = [&](size_t phase) {
        const auto now = std::chrono::steady_clock::now();
        phaseMs[phase] += std::chrono::duration<double, std::milli>(now - phaseStarted).count();
        phaseStarted = now;
    };
    size_t work = 0;
    const auto checkStop = [&] {
        if ((work++ & 63) == 0 && cancelRequested())
            throw Cancelled();
    };
    checkStop();
    if (target <= 0) {
        const auto edges = edgeMap(m);
        double sum = 0;
        for (const auto& [key, tris] : edges)
            sum += norm(sub(m.points[size_t(key >> 32)], m.points[size_t(key & 0xffffffffu)]));
        target = sum / double(edges.size());
    }
    const TriMesh reference = m;
    const Nearest nearest(reference);
    const double high = target * 4.0 / 3.0, low = target * 4.0 / 5.0;
    const double cosFeature = std::cos(featureAngle);
    // How far a triangle's middle is off the surface. A triangle across a notch of a flat face (corners on the two
    // edges of a reflex corner) turns nothing over, yet its middle is in thin air: a flip, a collapse or a move that
    // makes one is refused.
    // (The middle, the edges' middles and a point towards each corner: a triangle across a reflex corner can keep its
    // centre on the face.)
    const auto middleOff = [&](const P& a, const P& b, const P& c) {
        double worst = 0;
        for (const auto& w : {std::array<double, 3>{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {1, 0, 1}, {4, 1, 1}, {1, 4, 1}, {1, 1, 4}}) {
            const P q = mul(add(add(mul(a, w[0]), mul(b, w[1])), mul(c, w[2])), 1.0 / (w[0] + w[1] + w[2]));
            worst = std::max(worst, norm(sub(nearest.closest(q), q)));
        }
        return worst;
    };
    const bool fullDistances = std::getenv("CLEANCAD_TEST_REMESH_FULL_DISTANCES") != nullptr;
    const auto middleWithin = [&](const P& a, const P& b, const P& c, double limit) {
        if (fullDistances)
            return middleOff(a, b, c) <= limit;
        for (const auto& w : {std::array<double, 3>{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {1, 0, 1}, {4, 1, 1}, {1, 4, 1}, {1, 1, 4}}) {
            const P q = mul(add(add(mul(a, w[0]), mul(b, w[1])), mul(c, w[2])), 1.0 / (w[0] + w[1] + w[2]));
            if (!nearest.within(q, limit))
                return false;
        }
        return true;
    };
    // A triangle's old deviation is shared by all candidate moves that inspect it. Invalidate it whenever any vertex or
    // its connectivity changes; splitting/compacting starts a new index space.
    std::vector<double> deviations;
    const auto oldDeviation = [&](size_t index) {
        double& value = deviations[index];
        if (value < 0 || fullDistances) {
            const auto& t = m.tris[index];
            value = middleOff(m.points[size_t(t[0])], m.points[size_t(t[1])], m.points[size_t(t[2])]);
        }
        return value;
    };
    const double gapSlack = 0.02 * target;
    const auto withinOldDeviation = [&](const P& a, const P& b, const P& c, size_t oldTriangle) {
        // The old deviation is nonnegative. A candidate already inside gapSlack passes for every possible old value;
        // only candidates outside that bound need the much more expensive exact distances of the old triangle.
        if (!fullDistances && middleWithin(a, b, c, gapSlack))
            return true;
        return middleWithin(a, b, c, oldDeviation(oldTriangle) + gapSlack);
    };

    // Sharp or open edges, and the points on them: what stays put.
    std::set<uint64_t> sharp;
    std::vector<int> sharpCount;
    const auto findFeatures = [&] {
        sharp.clear();
        sharpCount.assign(m.points.size(), 0);
        for (const auto& [key, tris] : edgeMap(m)) {
            checkStop();
            bool isSharp = tris.size() != 2;
            if (!isSharp) {
                const P na = unit(normalOf(m, m.tris[size_t(tris[0])])), nb = unit(normalOf(m, m.tris[size_t(tris[1])]));
                isSharp = dot(na, nb) < cosFeature;
            }
            if (isSharp) {
                sharp.insert(key);
                ++sharpCount[size_t(key >> 32)];
                ++sharpCount[size_t(key & 0xffffffffu)];
            }
        }
    };

    phaseDone(0);
    for (int iter = 0; iter < iterations; ++iter) {
        if (cancelRequested())
            throw Cancelled();
        // Split: each long edge at its middle, each triangle by which of its edges split.
        {
            std::unordered_map<uint64_t, int> mid;
            for (const auto& [key, tris] : edgeMap(m)) {
                checkStop();
                const int a = int(key >> 32), b = int(key & 0xffffffffu);
                if (norm(sub(m.points[size_t(a)], m.points[size_t(b)])) > high) {
                    mid[key] = int(m.points.size());
                    m.points.push_back(mul(add(m.points[size_t(a)], m.points[size_t(b)]), 0.5));
                }
            }
            if (!mid.empty()) {
                std::vector<std::array<int, 3>> out;
                out.reserve(m.tris.size() * 2);
                for (const auto& t : m.tris) {
                    checkStop();
                    int ms[3];
                    int n = 0;
                    for (int k = 0; k < 3; ++k) {
                        const auto it = mid.find(edgeKey(t[size_t(k)], t[size_t((k + 1) % 3)]));
                        ms[k] = it == mid.end() ? -1 : it->second;
                        n += ms[k] >= 0;
                    }
                    if (n == 0) {
                        out.push_back(t);
                    } else if (n == 3) {
                        out.push_back({t[0], ms[0], ms[2]});
                        out.push_back({ms[0], t[1], ms[1]});
                        out.push_back({ms[2], ms[1], t[2]});
                        out.push_back({ms[0], ms[1], ms[2]});
                    } else if (n == 1) {
                        const int k = ms[0] >= 0 ? 0 : ms[1] >= 0 ? 1 : 2;
                        const int a = t[size_t(k)], b = t[size_t((k + 1) % 3)], c = t[size_t((k + 2) % 3)];
                        out.push_back({a, ms[k], c});
                        out.push_back({ms[k], b, c});
                    } else {
                        // Two: the one not split is k.
                        const int k = ms[0] < 0 ? 0 : ms[1] < 0 ? 1 : 2;
                        const int a = t[size_t(k)], b = t[size_t((k + 1) % 3)], c = t[size_t((k + 2) % 3)];
                        const int mbc = ms[(k + 1) % 3], mca = ms[(k + 2) % 3];
                        out.push_back({a, b, mbc});
                        out.push_back({a, mbc, mca});
                        out.push_back({mca, mbc, c});
                    }
                }
                m.tris = std::move(out);
            }
        }
        findFeatures();
        deviations.assign(m.tris.size(), -1);
        phaseDone(1);
        // Collapse: short edges away, unless that makes a long one or moves a sharp point.
        {
            Collapser c(m);
            std::vector<std::pair<double, uint64_t>> shortEdges;
            for (const auto& [key, tris] : edgeMap(m)) {
                const double len = norm(sub(m.points[size_t(key >> 32)], m.points[size_t(key & 0xffffffffu)]));
                if (len < low)
                    shortEdges.push_back({len, key});
            }
            std::sort(shortEdges.begin(), shortEdges.end());
            for (const auto& [len, key] : shortEdges) {
                checkStop();
                int a = int(key >> 32), b = int(key & 0xffffffffu);
                if (c.around[size_t(a)].empty() || c.around[size_t(b)].empty())
                    continue;
                const int fa = sharpCount[size_t(a)], fb = sharpCount[size_t(b)];
                // Corners never go; a sharp edge's points go only along it.
                if ((fa > 2 && fb > 2) || (fa && fb && !sharp.count(key)))
                    continue;
                if (fb > fa)
                    std::swap(a, b);
                const P to = sharpCount[size_t(a)] ? m.points[size_t(a)] : mul(add(m.points[size_t(a)], m.points[size_t(b)]), 0.5);
                bool tooLong = false;
                for (int n : c.neighbours(b))
                    tooLong = tooLong || norm(sub(m.points[size_t(n)], to)) > high;
                for (int n : c.neighbours(a))
                    tooLong = tooLong || norm(sub(m.points[size_t(n)], to)) > high;
                if (tooLong || !c.can(a, b, to))
                    continue;
                bool spans = false;
                for (int v : {a, b})
                    for (int t : c.around[size_t(v)]) {
                        if (spans || !c.alive[size_t(t)] || (c.has(t, a) && c.has(t, b)))
                            continue;
                        const auto& q = m.tris[size_t(t)];
                        P now[3], was[3];
                        for (int k = 0; k < 3; ++k) {
                            was[k] = m.points[size_t(q[size_t(k)])];
                            now[k] = q[size_t(k)] == a || q[size_t(k)] == b ? to : was[k];
                        }
                        spans = !withinOldDeviation(now[0], now[1], now[2], size_t(t));
                    }
                if (spans)
                    continue;
                for (int v : {a, b})
                    for (int t : c.around[size_t(v)])
                        deviations[size_t(t)] = -1;
                c.collapse(a, b, to);
            }
            c.finish();
        }
        findFeatures();
        deviations.assign(m.tris.size(), -1);
        phaseDone(2);
        // Flip: towards six neighbours everywhere.
        {
            const auto edges = edgeMap(m);
            std::vector<int> valence(m.points.size(), 0);
            for (const auto& [key, tris] : edges) {
                ++valence[size_t(key >> 32)];
                ++valence[size_t(key & 0xffffffffu)];
            }
            std::vector<char> touched(m.tris.size(), 0);
            std::set<uint64_t> present;
            for (const auto& [key, tris] : edges)
                present.insert(key);
            for (const auto& [key, tris] : edges) {
                checkStop();
                if (tris.size() != 2 || sharp.count(key) || touched[size_t(tris[0])] || touched[size_t(tris[1])])
                    continue;
                const int a = int(key >> 32), b = int(key & 0xffffffffu);
                const auto other = [&](int t) {
                    for (int v : m.tris[size_t(t)])
                        if (v != a && v != b)
                            return v;
                    return -1;
                };
                const int c = other(tris[0]), d = other(tris[1]);
                if (c < 0 || d < 0 || c == d || present.count(edgeKey(c, d)))
                    continue;
                const auto dev = [](int v) { return (v - 6) * (v - 6); };
                const int before = dev(valence[size_t(a)]) + dev(valence[size_t(b)]) + dev(valence[size_t(c)]) + dev(valence[size_t(d)]);
                const int after = dev(valence[size_t(a)] - 1) + dev(valence[size_t(b)] - 1) + dev(valence[size_t(c)] + 1) + dev(valence[size_t(d)] + 1);
                if (after >= before)
                    continue;
                // Keep a's order in the first triangle so the winding stays.
                auto& t0 = m.tris[size_t(tris[0])];
                int k0 = 0;
                while (k0 < 3 && t0[size_t(k0)] != c)
                    ++k0;
                const int p = t0[size_t((k0 + 1) % 3)], q = t0[size_t((k0 + 2) % 3)];
                const std::array<int, 3> n0{c, p, d}, n1{c, d, q};
                const P o0 = normalOf(m, t0), o1 = normalOf(m, m.tris[size_t(tris[1])]);
                const P f0 = normalOf(m, n0), f1 = normalOf(m, n1);
                const double l0 = norm(f0), l1 = norm(f1);
                const P ref = add(o0, o1);
                if (dot(f0, ref) <= 0.3 * l0 * norm(ref) || dot(f1, ref) <= 0.3 * l1 * norm(ref))
                    continue;
                {
                    const auto at = [&](int v) { return m.points[size_t(v)]; };
                    if (fullDistances || !middleWithin(at(n0[0]), at(n0[1]), at(n0[2]), gapSlack) ||
                        !middleWithin(at(n1[0]), at(n1[1]), at(n1[2]), gapSlack)) {
                        const double limit = std::max(oldDeviation(size_t(tris[0])), oldDeviation(size_t(tris[1]))) + gapSlack;
                        if (!middleWithin(at(n0[0]), at(n0[1]), at(n0[2]), limit) ||
                            !middleWithin(at(n1[0]), at(n1[1]), at(n1[2]), limit))
                            continue;
                    }
                }
                t0 = n0;
                m.tris[size_t(tris[1])] = n1;
                deviations[size_t(tris[0])] = deviations[size_t(tris[1])] = -1;
                touched[size_t(tris[0])] = touched[size_t(tris[1])] = 1;
                --valence[size_t(a)];
                --valence[size_t(b)];
                ++valence[size_t(c)];
                ++valence[size_t(d)];
                present.erase(key);
                present.insert(edgeKey(c, d));
            }
        }
        findFeatures();
        phaseDone(3);
        // Relax in the tangent plane, then back onto the surface.
        {
            std::vector<P> normal(m.points.size(), P{0, 0, 0});
            std::vector<P> sum(m.points.size(), P{0, 0, 0});
            std::vector<int> count(m.points.size(), 0);
            for (const auto& t : m.tris) {
                const P n = normalOf(m, t);
                for (int v : t)
                    normal[size_t(v)] = add(normal[size_t(v)], n);
            }
            for (const auto& [key, tris] : edgeMap(m)) {
                const int a = int(key >> 32), b = int(key & 0xffffffffu);
                sum[size_t(a)] = add(sum[size_t(a)], m.points[size_t(b)]);
                sum[size_t(b)] = add(sum[size_t(b)], m.points[size_t(a)]);
                ++count[size_t(a)];
                ++count[size_t(b)];
            }
            std::vector<std::vector<int>> around(m.points.size());
            for (size_t t = 0; t < m.tris.size(); ++t)
                for (int v : m.tris[t])
                    around[size_t(v)].push_back(int(t));
            const auto withinSurface = [&](const std::array<int, 3>& t, size_t v, const P& at, size_t oldTriangle) {
                const auto pt = [&](int k) { return size_t(k) == v ? at : m.points[size_t(k)]; };
                return withinOldDeviation(pt(t[0]), pt(t[1]), pt(t[2]), oldTriangle);
            };
            for (size_t v = 0; v < m.points.size(); ++v) {
                checkStop();
                if (sharpCount[v] || !count[v])
                    continue;
                const P n = unit(normal[v]);
                const P to = sub(mul(sum[v], 1.0 / count[v]), m.points[v]);
                const P aim = add(m.points[v], sub(to, mul(n, dot(to, n))));
                const P onto = nearest.closest(aim);
                // Off the surface by more than a curve's sag would put it: it left its face (past an edge, into a
                // notch); a triangle of it with its middle off the surface more than before: it now spans a gap.
                if (norm(sub(onto, aim)) > 0.25 * target)
                    continue;
                bool spans = false;
                for (int t : around[v]) {
                    const auto& tri = m.tris[size_t(t)];
                    if (!withinSurface(tri, v, onto, size_t(t))) {
                        spans = true;
                        break;
                    }
                }
                // At once (each judged against its neighbours as they now are: two moves fine alone can span a gap
                // together).
                if (!spans) {
                    m.points[v] = onto;
                    for (int t : around[v])
                        deviations[size_t(t)] = -1;
                }
            }
        }
        phaseDone(4);
    }
    dropUnused(m);
    if (std::getenv("CLEANCAD_TIMING"))
        std::fprintf(stderr, "TIMING remesh prepare %.1f ms, split %.1f ms, collapse %.1f ms, flip %.1f ms, relax %.1f ms\n",
                     phaseMs[0], phaseMs[1], phaseMs[2], phaseMs[3], phaseMs[4]);
}

// ---- Face groups

std::vector<int> faceGroupsOf(const TriMesh& m, double angle)
{
    const auto edges = edgeMap(m);
    std::vector<P> normals(m.tris.size());
    for (size_t t = 0; t < m.tris.size(); ++t)
        normals[t] = unit(normalOf(m, m.tris[t]));
    const double limit = std::cos(angle);
    std::vector<int> group(m.tris.size(), -1);
    int n = 0;
    std::vector<int> stack;
    for (size_t s = 0; s < m.tris.size(); ++s) {
        if (group[s] >= 0)
            continue;
        group[s] = n;
        stack.push_back(int(s));
        while (!stack.empty()) {
            const int t = stack.back();
            stack.pop_back();
            for (int k = 0; k < 3; ++k) {
                const auto& around = edges.at(edgeKey(m.tris[size_t(t)][size_t(k)], m.tris[size_t(t)][size_t((k + 1) % 3)]));
                if (around.size() != 2)
                    continue;
                for (int o : around)
                    if (group[size_t(o)] < 0 && dot(normals[size_t(t)], normals[size_t(o)]) >= limit) {
                        group[size_t(o)] = n;
                        stack.push_back(o);
                    }
            }
        }
        ++n;
    }
    // A speck (a triangle or two a remesh or a cut left folded, under half a percent of the area) with one group all round
    // it is part of that group: not a face of its own. (A real small facet, a corner's chamfer, meets several groups.)
    std::vector<double> area(size_t(n), 0.0);
    std::vector<int> count(size_t(n), 0);
    double total = 0;
    for (size_t t = 0; t < m.tris.size(); ++t) {
        const double a = 0.5 * std::sqrt(dot(normalOf(m, m.tris[t]), normalOf(m, m.tris[t])));
        area[size_t(group[t])] += a;
        ++count[size_t(group[t])];
        total += a;
    }
    std::vector<int> into(size_t(n), -1);
    for (int g = 0; g < n; ++g) {
        if (count[size_t(g)] > 2 || area[size_t(g)] >= 0.005 * total)
            continue;
        int only = -1;
        bool one = true;
        for (size_t t = 0; t < m.tris.size() && one; ++t) {
            if (group[t] != g)
                continue;
            for (int k = 0; k < 3 && one; ++k)
                for (int o : edges.at(edgeKey(m.tris[t][size_t(k)], m.tris[t][size_t((k + 1) % 3)])))
                    if (group[size_t(o)] != g) {
                        if (only < 0)
                            only = group[size_t(o)];
                        else if (only != group[size_t(o)])
                            one = false;
                    }
        }
        if (one && only >= 0 && count[size_t(only)] > 2)
            into[size_t(g)] = only;
    }
    std::vector<int> renumber(size_t(n), -1);
    int kept = 0;
    for (int g = 0; g < n; ++g)
        if (into[size_t(g)] < 0)
            renumber[size_t(g)] = kept++;
    for (int& g : group)
        g = renumber[size_t(into[size_t(g)] >= 0 ? into[size_t(g)] : g)];
    return group;
}

// ---- Plane cut

namespace {

// One or more loops in a plane, outers and the holes in them, as triangles. Each loop runs as the triangles closing it
// must: an outer counter-clockwise seen from its outside, a hole the other way.
void fillNested(TriMesh& m, std::vector<std::vector<int>> loops, const P& normal)
{
    P u = std::abs(normal[0]) < 0.8 ? P{1, 0, 0} : P{0, 1, 0};
    u = unit(sub(u, mul(normal, dot(u, normal))));
    const P w = cross(normal, u);
    const auto flat = [&](int v) { return std::array<double, 2>{dot(m.points[size_t(v)], u), dot(m.points[size_t(v)], w)}; };
    const auto inside = [&](const std::vector<int>& loop, const std::array<double, 2>& q) {
        bool in = false;
        for (size_t i = 0, j = loop.size() - 1; i < loop.size(); j = i++) {
            const auto a = flat(loop[i]), b = flat(loop[j]);
            if ((a[1] > q[1]) != (b[1] > q[1]) && q[0] < (b[0] - a[0]) * (q[1] - a[1]) / (b[1] - a[1]) + a[0])
                in = !in;
        }
        return in;
    };
    std::vector<int> depth(loops.size(), 0);
    for (size_t i = 0; i < loops.size(); ++i)
        for (size_t j = 0; j < loops.size(); ++j)
            if (i != j && inside(loops[j], flat(loops[i][0])))
                ++depth[i];
    const auto crossesAny = [&](const std::array<double, 2>& a, const std::array<double, 2>& b, int va, int vb, const std::vector<const std::vector<int>*>& rings) {
        const auto side = [](const std::array<double, 2>& p, const std::array<double, 2>& q, const std::array<double, 2>& r) {
            return (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0]);
        };
        for (const auto* ring : rings)
            for (size_t i = 0; i < ring->size(); ++i) {
                const int c = (*ring)[i], d = (*ring)[(i + 1) % ring->size()];
                if (c == va || c == vb || d == va || d == vb)
                    continue;
                const auto pc = flat(c), pd = flat(d);
                if (side(a, b, pc) * side(a, b, pd) < 0 && side(pc, pd, a) * side(pc, pd, b) < 0)
                    return true;
            }
        return false;
    };
    for (size_t o = 0; o < loops.size(); ++o) {
        if (depth[o] % 2)
            continue;
        std::vector<int> ring = loops[o];
        std::vector<size_t> holes;
        for (size_t h = 0; h < loops.size(); ++h)
            if (depth[h] == depth[o] + 1 && inside(loops[o], flat(loops[h][0])))
                holes.push_back(h);
        // Rightmost first, each joined by a bridge to the nearest point it can see.
        std::sort(holes.begin(), holes.end(), [&](size_t x, size_t y) {
            double mx = -1e300, my = -1e300;
            for (int v : loops[x])
                mx = std::max(mx, flat(v)[0]);
            for (int v : loops[y])
                my = std::max(my, flat(v)[0]);
            return mx > my;
        });
        for (size_t hi = 0; hi < holes.size(); ++hi) {
            const std::vector<int>& hole = loops[holes[hi]];
            size_t right = 0;
            for (size_t i = 0; i < hole.size(); ++i)
                if (flat(hole[i])[0] > flat(hole[right])[0])
                    right = i;
            const auto from = flat(hole[right]);
            std::vector<const std::vector<int>*> rings{&ring};
            for (size_t k = hi; k < holes.size(); ++k)
                rings.push_back(&loops[holes[k]]);
            size_t best = ring.size();
            double bestD = 1e300;
            for (size_t i = 0; i < ring.size(); ++i) {
                const auto q = flat(ring[i]);
                const double dd = (q[0] - from[0]) * (q[0] - from[0]) + (q[1] - from[1]) * (q[1] - from[1]);
                if (dd < bestD && !crossesAny(from, q, hole[right], ring[i], rings)) {
                    bestD = dd;
                    best = i;
                }
            }
            if (best == ring.size())
                continue;   // (nowhere it can see: left open rather than made wrong)
            std::vector<int> merged(ring.begin(), ring.begin() + std::ptrdiff_t(best) + 1);
            for (size_t i = 0; i <= hole.size(); ++i)
                merged.push_back(hole[(right + i) % hole.size()]);
            merged.insert(merged.end(), ring.begin() + std::ptrdiff_t(best), ring.end());
            ring = std::move(merged);
        }
        fillLoop(m, std::move(ring));
    }
}

} // namespace

std::array<TriMesh, 2> planeCutMesh(const TriMesh& m, const P& point, const P& normalIn, bool cap)
{
    std::array<TriMesh, 2> out;
    const P normal = unit(normalIn);
    const double eps = std::max(sizeOf(m), 1e-9) * 1e-7;
    std::vector<double> dist(m.points.size());
    for (size_t i = 0; i < m.points.size(); ++i) {
        const double d = dot(sub(m.points[i], point), normal);
        dist[i] = std::abs(d) < eps ? 0 : d;
    }
    // Where it crosses an edge: one point, whichever side or triangle asks.
    std::vector<P> points = m.points;
    std::unordered_map<uint64_t, int> crossing;
    const auto cross3 = [&](int a, int b) {
        const uint64_t key = edgeKey(a, b);
        const auto it = crossing.find(key);
        if (it != crossing.end())
            return it->second;
        // The same way round whichever triangle asks, so the same point exactly.
        const int lo = std::min(a, b), hi = std::max(a, b);
        const double s = dist[size_t(lo)] / (dist[size_t(lo)] - dist[size_t(hi)]);
        points.push_back(add(m.points[size_t(lo)], mul(sub(m.points[size_t(hi)], m.points[size_t(lo)]), s)));
        crossing[key] = int(points.size()) - 1;
        return int(points.size()) - 1;
    };
    for (int s = 0; s < 2; ++s) {
        const double sign = s == 0 ? 1 : -1;
        TriMesh& kept = out[size_t(s)];
        for (const auto& t : m.tris) {
            const double d[3] = {dist[size_t(t[0])] * sign, dist[size_t(t[1])] * sign, dist[size_t(t[2])] * sign};
            if (d[0] == 0 && d[1] == 0 && d[2] == 0) {
                // Lying in the plane: on the side it closes, its back to the solid.
                if (dot(normalOf(m, t), normal) * sign < 0)
                    kept.tris.push_back(t);
                continue;
            }
            int poly[4];
            int n = 0;
            for (int k = 0; k < 3; ++k) {
                const int j = (k + 1) % 3;
                if (d[k] >= 0 && n < 4)
                    poly[n++] = t[size_t(k)];
                if (d[k] * d[j] < 0 && n < 4)
                    poly[n++] = cross3(t[size_t(k)], t[size_t(j)]);
            }
            // Only points in the plane left of it: nothing on this side.
            if (n < 3 || (d[0] <= 0 && d[1] <= 0 && d[2] <= 0))
                continue;
            kept.tris.push_back({poly[0], poly[1], poly[2]});
            if (n == 4)
                kept.tris.push_back({poly[0], poly[2], poly[3]});
        }
    }
    for (int s = 0; s < 2; ++s) {
        TriMesh& kept = out[size_t(s)];
        kept.points = points;
        if (cap && !kept.tris.empty() && !out[size_t(1 - s)].tris.empty()) {
            std::vector<std::vector<int>> onPlane;
            for (auto& loop : boundaryLoops(kept)) {
                bool flat = true;
                for (int v : loop)
                    flat = flat && std::abs(dot(sub(kept.points[size_t(v)], point), normal)) < eps * 2;
                if (flat) {
                    std::reverse(loop.begin(), loop.end());
                    onPlane.push_back(std::move(loop));
                }
            }
            if (!onPlane.empty())
                fillNested(kept, std::move(onPlane), s == 0 ? mul(normal, -1.0) : normal);
        }
        dropUnused(kept);
    }
    return out;
}

// ---- Reading a scan

namespace {

// The direction a symmetric 3x3 matrix squeezes most: its smallest eigenvector, by Jacobi.
P smallestEigen(double a[3][3])
{
    double v[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (int sweep = 0; sweep < 12; ++sweep)
        for (int p = 0; p < 2; ++p)
            for (int q = p + 1; q < 3; ++q) {
                if (std::abs(a[p][q]) < 1e-18)
                    continue;
                const double theta = (a[q][q] - a[p][p]) / (2 * a[p][q]);
                const double t = (theta >= 0 ? 1 : -1) / (std::abs(theta) + std::sqrt(theta * theta + 1));
                const double c = 1 / std::sqrt(t * t + 1), s = t * c;
                for (int k = 0; k < 3; ++k) {
                    const double akp = a[k][p], akq = a[k][q];
                    a[k][p] = c * akp - s * akq;
                    a[k][q] = s * akp + c * akq;
                }
                for (int k = 0; k < 3; ++k) {
                    const double apk = a[p][k], aqk = a[q][k];
                    a[p][k] = c * apk - s * aqk;
                    a[q][k] = s * apk + c * aqk;
                }
                for (int k = 0; k < 3; ++k) {
                    const double vkp = v[k][p], vkq = v[k][q];
                    v[k][p] = c * vkp - s * vkq;
                    v[k][q] = s * vkp + c * vkq;
                }
            }
    int least = 0;
    for (int i = 1; i < 3; ++i)
        if (a[i][i] < a[least][least])
            least = i;
    return {v[0][least], v[1][least], v[2][least]};
}

// A plane through points, weighted: its centre and normal; rms of what's off it.
void fitPlane(const std::vector<P>& points, const std::vector<double>& weight, P& centre, P& normal, double& rms)
{
    centre = {0, 0, 0};
    double total = 0;
    for (size_t i = 0; i < points.size(); ++i) {
        centre = add(centre, mul(points[i], weight[i]));
        total += weight[i];
    }
    centre = mul(centre, 1.0 / std::max(total, 1e-30));
    double m[3][3] = {};
    for (size_t i = 0; i < points.size(); ++i) {
        const P d = sub(points[i], centre);
        for (size_t r = 0; r < 3; ++r)
            for (size_t c = 0; c < 3; ++c)
                m[r][c] += weight[i] * d[r] * d[c];
    }
    normal = unit(smallestEigen(m));
    double sum = 0;
    for (size_t i = 0; i < points.size(); ++i) {
        const double e = dot(sub(points[i], centre), normal);
        sum += weight[i] * e * e;
    }
    rms = std::sqrt(sum / std::max(total, 1e-30));
}

} // namespace

namespace {

// A symmetric positive definite system in place: true if it is.
bool solveCholesky(std::vector<double>& a, std::vector<double>& b, int n)
{
    const auto at = [&](int r, int c) -> double& { return a[size_t(r) * size_t(n) + size_t(c)]; };
    for (int j = 0; j < n; ++j) {
        double d = at(j, j);
        for (int k = 0; k < j; ++k)
            d -= at(j, k) * at(j, k);
        if (d <= 0)
            return false;
        d = std::sqrt(d);
        at(j, j) = d;
        for (int i = j + 1; i < n; ++i) {
            double s = at(i, j);
            for (int k = 0; k < j; ++k)
                s -= at(i, k) * at(j, k);
            at(i, j) = s / d;
        }
    }
    for (int i = 0; i < n; ++i) {
        double s = b[size_t(i)];
        for (int k = 0; k < i; ++k)
            s -= at(i, k) * b[size_t(k)];
        b[size_t(i)] = s / at(i, i);
    }
    for (int i = n - 1; i >= 0; --i) {
        double s = b[size_t(i)];
        for (int k = i + 1; k < n; ++k)
            s -= at(k, i) * b[size_t(k)];
        b[size_t(i)] = s / at(i, i);
    }
    return true;
}

struct PlaneRegion {
    std::vector<int> tris;
    P sum{0, 0, 0};    // area-weighted normal
    double area = 0;
};

// Triangles grown from the biggest outwards: neighbours within `angle`, and within a looser bound of the region's own mean
// normal, so a gentle curve doesn't creep round into one "plane".
std::vector<PlaneRegion> growRegions(const TriMesh& m, double angle)
{
    const auto edges = edgeMap(m);
    std::vector<P> normals(m.tris.size());
    std::vector<double> areas(m.tris.size());
    for (size_t t = 0; t < m.tris.size(); ++t) {
        const P n = normalOf(m, m.tris[t]);
        areas[t] = 0.5 * norm(n);
        normals[t] = unit(n);
    }
    const double limit = std::cos(angle), loose = std::cos(std::min(angle * 4, 0.5));
    std::vector<int> seeds(m.tris.size());
    std::iota(seeds.begin(), seeds.end(), 0);
    std::sort(seeds.begin(), seeds.end(), [&](int a, int b) { return areas[size_t(a)] > areas[size_t(b)]; });
    std::vector<char> used(m.tris.size(), 0);
    std::vector<PlaneRegion> out;
    for (int seed : seeds) {
        if (used[size_t(seed)] || areas[size_t(seed)] <= 0)
            continue;
        PlaneRegion r;
        r.sum = mul(normals[size_t(seed)], areas[size_t(seed)]);
        r.area = areas[size_t(seed)];
        r.tris.push_back(seed);
        used[size_t(seed)] = 1;
        std::vector<int> stack{seed};
        while (!stack.empty()) {
            const int t = stack.back();
            stack.pop_back();
            for (int k = 0; k < 3; ++k) {
                const auto& around = edges.at(edgeKey(m.tris[size_t(t)][size_t(k)], m.tris[size_t(t)][size_t((k + 1) % 3)]));
                if (around.size() != 2)
                    continue;
                for (int o : around) {
                    if (used[size_t(o)] || dot(normals[size_t(t)], normals[size_t(o)]) < limit || dot(unit(r.sum), normals[size_t(o)]) < loose)
                        continue;
                    used[size_t(o)] = 1;
                    r.sum = add(r.sum, mul(normals[size_t(o)], areas[size_t(o)]));
                    r.area += areas[size_t(o)];
                    r.tris.push_back(o);
                    stack.push_back(o);
                }
            }
        }
        out.push_back(std::move(r));
    }
    std::sort(out.begin(), out.end(), [](const PlaneRegion& a, const PlaneRegion& b) { return a.area > b.area; });
    return out;
}

} // namespace

std::vector<MeshPlane> meshPlanes(const TriMesh& m, double angle)
{
    std::vector<MeshPlane> out;
    for (const PlaneRegion& r : growRegions(m, angle)) {
        std::vector<P> pts;
        std::vector<double> weight;
        for (int t : r.tris) {
            const double a = 0.5 * norm(normalOf(m, m.tris[size_t(t)]));
            for (int v : m.tris[size_t(t)]) {
                pts.push_back(m.points[size_t(v)]);
                weight.push_back(a);
            }
        }
        MeshPlane plane;
        plane.area = r.area;
        P centre, normal;
        fitPlane(pts, weight, centre, normal, plane.rms);
        if (dot(normal, r.sum) < 0)
            normal = mul(normal, -1.0);
        plane.origin = centre;
        plane.normal = normal;
        out.push_back(plane);
    }
    return out;
}

std::vector<float> meshNoise(const TriMesh& m, int samples)
{
    // A point's scatter is measured against a plane through its neighbours, but only across smooth ground: a point on a sharp
    // edge says nothing about noise. A mesh that's all edges (a CAD part meshed coarsely has no point inside a flat) is judged
    // by its flat regions instead.
    std::vector<std::vector<int>> trisAt(m.points.size());
    std::vector<P> normals(m.tris.size());
    for (size_t t = 0; t < m.tris.size(); ++t) {
        normals[t] = unit(normalOf(m, m.tris[t]));
        for (int v : m.tris[t])
            trisAt[size_t(v)].push_back(int(t));
    }
    const double smooth = std::cos(25.0 * 3.14159265358979323846 / 180.0);
    std::vector<float> out;
    const size_t step = std::max<size_t>(1, m.points.size() / size_t(std::max(1, samples)));
    size_t tried = 0;
    std::vector<P> pts;
    std::vector<double> weight;
    for (size_t v = 0; v < m.points.size(); v += step) {
        ++tried;
        P mean{0, 0, 0};
        for (int t : trisAt[v])
            mean = add(mean, normals[size_t(t)]);
        mean = unit(mean);
        bool sharp = trisAt[v].empty();
        for (int t : trisAt[v])
            sharp = sharp || dot(mean, normals[size_t(t)]) < smooth;
        if (sharp)
            continue;
        // Three rings out, across smooth ground only.
        std::set<int> near{int(v)};
        std::vector<int> ring{int(v)};
        for (int step3 = 0; step3 < 3; ++step3) {
            std::vector<int> next;
            for (int a : ring)
                for (int o : trisAt[size_t(a)])
                    if (dot(mean, normals[size_t(o)]) >= smooth)
                        for (int b : m.tris[size_t(o)])
                            if (near.insert(b).second)
                                next.push_back(b);
            ring = std::move(next);
        }
        if (near.size() < 16)
            continue;
        // A quadric through them, not a plane, so a curved surface's own bend isn't read as scatter; the patch is big enough that
        // six numbers can't follow the scan's roughness too. Scatter: the rms left, allowing for those six.
        pts.clear();
        for (int n : near)
            pts.push_back(m.points[size_t(n)]);
        P x = std::abs(mean[0]) < 0.8 ? P{1, 0, 0} : P{0, 1, 0};
        x = unit(sub(x, mul(mean, dot(x, mean))));
        const P y = cross(mean, x);
        double reach = 0;
        for (const P& q : pts)
            reach = std::max(reach, norm(sub(q, m.points[v])));
        if (reach <= 0)
            continue;
        std::vector<double> a(36, 0.0), rhs(6, 0.0);
        for (const P& q : pts) {
            const P d = sub(q, m.points[v]);
            const double u = dot(d, x) / reach, w = dot(d, y) / reach, h = dot(d, mean);
            const double row[6] = {1, u, w, u * u, u * w, w * w};
            for (size_t r = 0; r < 6; ++r) {
                rhs[r] += row[r] * h;
                for (size_t c = 0; c < 6; ++c)
                    a[r * 6 + c] += row[r] * row[c];
            }
        }
        for (size_t r = 0; r < 6; ++r)
            a[r * 6 + r] += 1e-9;
        if (!solveCholesky(a, rhs, 6))
            continue;
        double sum = 0;
        for (const P& q : pts) {
            const P d = sub(q, m.points[v]);
            const double u = dot(d, x) / reach, w = dot(d, y) / reach, h = dot(d, mean);
            const double e = h - (rhs[0] + rhs[1] * u + rhs[2] * w + rhs[3] * u * u + rhs[4] * u * w + rhs[5] * w * w);
            sum += e * e;
        }
        out.push_back(float(std::sqrt(sum / double(pts.size() - 6))));
    }
    if (out.size() >= 50 && out.size() * 5 >= tried)
        return out;
    out.clear();
    const auto regions = growRegions(m, 3.0 * 3.14159265358979323846 / 180.0);
    for (const PlaneRegion& r : regions) {
        if (regions.empty() || r.area < regions.front().area / 100)
            break;
        std::set<int> vs;
        for (int t : r.tris)
            for (int v : m.tris[size_t(t)])
                vs.insert(v);
        if (vs.size() < 8)
            continue;
        pts.clear();
        for (int v : vs)
            pts.push_back(m.points[size_t(v)]);
        weight.assign(pts.size(), 1.0);
        P centre, normal;
        double rms = 0;
        fitPlane(pts, weight, centre, normal, rms);
        for (const P& p : pts)
            out.push_back(float(std::abs(dot(sub(p, centre), normal))));
    }
    return out;
}

SectionLoops meshSection(const TriMesh& m, const P& origin, const P& x, const P& y)
{
    const P n = unit(cross(x, y));
    const double eps = std::max(sizeOf(m), 1e-9) * 1e-9;
    std::vector<double> dist(m.points.size());
    for (size_t i = 0; i < m.points.size(); ++i) {
        const double d = dot(sub(m.points[i], origin), n);
        dist[i] = std::abs(d) < eps ? eps : d;   // on the plane: a hair above, so every crossing is of an edge
    }
    std::unordered_map<uint64_t, int> crossing;
    std::vector<std::array<double, 2>> points;
    const auto cross3 = [&](int a, int b) {
        const uint64_t key = edgeKey(a, b);
        const auto it = crossing.find(key);
        if (it != crossing.end())
            return it->second;
        const int lo = std::min(a, b), hi = std::max(a, b);
        const double s = dist[size_t(lo)] / (dist[size_t(lo)] - dist[size_t(hi)]);
        const P q = sub(add(m.points[size_t(lo)], mul(sub(m.points[size_t(hi)], m.points[size_t(lo)]), s)), origin);
        points.push_back({dot(q, x), dot(q, y)});
        crossing[key] = int(points.size()) - 1;
        return int(points.size()) - 1;
    };
    // Each triangle crossed: a segment from where the surface goes under to where it comes up, so loops run one way.
    std::unordered_map<int, std::vector<int>> next;
    std::unordered_map<int, int> incoming;
    int total = 0;
    for (const auto& t : m.tris) {
        const bool s[3] = {dist[size_t(t[0])] > 0, dist[size_t(t[1])] > 0, dist[size_t(t[2])] > 0};
        if (s[0] == s[1] && s[1] == s[2])
            continue;
        int from = -1, to = -1;
        for (int k = 0; k < 3; ++k) {
            const int j = (k + 1) % 3;
            if (s[k] && !s[j])
                from = cross3(t[size_t(k)], t[size_t(j)]);
            else if (!s[k] && s[j])
                to = cross3(t[size_t(k)], t[size_t(j)]);
        }
        if (from >= 0 && to >= 0 && from != to) {
            next[from].push_back(to);
            ++incoming[to];
            ++total;
        }
    }
    SectionLoops out;
    std::set<std::pair<int, int>> used;
    const auto walk = [&](int start, bool fromOpenEnd) {
        std::vector<std::array<double, 2>> loop{points[size_t(start)]};
        int at = start;
        bool closed = false;
        for (int guard = 0; guard <= total; ++guard) {
            const auto it = next.find(at);
            if (it == next.end())
                break;
            int step = -1;
            for (int c : it->second)
                if (!used.count({at, c})) {
                    step = c;
                    break;
                }
            if (step < 0)
                break;
            used.insert({at, step});
            at = step;
            if (at == start) {
                closed = true;
                break;
            }
            loop.push_back(points[size_t(at)]);
        }
        (void)fromOpenEnd;
        if (loop.size() >= 2) {
            out.loops.push_back(std::move(loop));
            out.closed.push_back(closed ? 1 : 0);
        }
    };
    // Open chains from their ends first, then what's left is closed.
    for (const auto& [from, tos] : next)
        if (!incoming.count(from))
            walk(from, true);
    for (const auto& [from, tos] : next)
        for (int to : tos)
            if (!used.count({from, to}))
                walk(from, false);
    return out;
}

SampledDistances sampleDistances(const TriMesh& from, const TriMesh& to, int samples, unsigned seed)
{
    SampledDistances out;
    if (from.tris.empty() || to.tris.empty())
        return out;
    // Low-discrepancy enough, and the same each time: a triangle gets points by its area.
    std::vector<double> cum(from.tris.size());
    double total = 0;
    for (size_t t = 0; t < from.tris.size(); ++t) {
        total += 0.5 * norm(normalOf(from, from.tris[t]));
        cum[t] = total;
    }
    if (total <= 0)
        return out;
    const Nearest nearest(to);
    std::vector<P> normals(to.tris.size());
    for (size_t t = 0; t < to.tris.size(); ++t)
        normals[t] = unit(normalOf(to, to.tris[t]));
    uint64_t state = 0x9E3779B97F4A7C15ULL ^ seed;
    const auto rnd = [&] {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return double(state >> 11) * (1.0 / 9007199254740992.0);
    };
    out.points.reserve(size_t(samples) * 3);
    out.distances.reserve(size_t(samples));
    for (int i = 0; i < samples; ++i) {
        const double pick = rnd() * total;
        const size_t t = size_t(std::lower_bound(cum.begin(), cum.end(), pick) - cum.begin());
        const auto& q = from.tris[std::min(t, from.tris.size() - 1)];
        double u = rnd(), v = rnd();
        if (u + v > 1) {
            u = 1 - u;
            v = 1 - v;
        }
        const P a = from.points[size_t(q[0])], b = from.points[size_t(q[1])], c = from.points[size_t(q[2])];
        const P p = add(a, add(mul(sub(b, a), u), mul(sub(c, a), v)));
        int tri = -1;
        const P near = nearest.closest(p, &tri);
        const P e = sub(p, near);
        const double d = norm(e);
        const double sign = tri >= 0 && dot(e, normals[size_t(tri)]) < 0 ? -1 : 1;
        out.points.insert(out.points.end(), {float(p[0]), float(p[1]), float(p[2])});
        out.distances.push_back(float(d * sign));
    }
    return out;
}

std::vector<float> distancesTo(const TriMesh& to, const std::vector<std::array<double, 3>>& points)
{
    std::vector<float> out(points.size(), 0.f);
    if (to.tris.empty())
        return out;
    const Nearest nearest(to);
    std::vector<P> normals(to.tris.size());
    for (size_t t = 0; t < to.tris.size(); ++t)
        normals[t] = unit(normalOf(to, to.tris[t]));
    for (size_t i = 0; i < points.size(); ++i) {
        int tri = -1;
        const P e = sub(points[i], nearest.closest(points[i], &tri));
        out[i] = float(norm(e) * (tri >= 0 && dot(e, normals[size_t(tri)]) < 0 ? -1 : 1));
    }
    return out;
}

ClosestPoints closestPoints(const TriMesh& to, const std::vector<std::array<double, 3>>& points)
{
    ClosestPoints out;
    out.points.assign(points.size() * 3, 0.0);
    out.tris.assign(points.size(), -1);
    out.distances.assign(points.size(), 0.0);
    if (to.tris.empty())
        return out;
    const Nearest nearest(to);
    // Pseudo-normals: each triangle's, each vertex's weighted by the angle it has there, each edge's the sum of its two.
    std::vector<P> faceN(to.tris.size()), vertexN(to.points.size(), P{0, 0, 0});
    std::unordered_map<uint64_t, P> edgeN;
    for (size_t t = 0; t < to.tris.size(); ++t) {
        const auto& q = to.tris[t];
        faceN[t] = unit(normalOf(to, q));
        for (int k = 0; k < 3; ++k) {
            const P& a = to.points[size_t(q[size_t(k)])];
            const P e1 = unit(sub(to.points[size_t(q[size_t((k + 1) % 3)])], a)), e2 = unit(sub(to.points[size_t(q[size_t((k + 2) % 3)])], a));
            const double angle = std::acos(std::clamp(dot(e1, e2), -1.0, 1.0));
            vertexN[size_t(q[size_t(k)])] = add(vertexN[size_t(q[size_t(k)])], mul(faceN[t], angle));
            P& en = edgeN[edgeKey(q[size_t(k)], q[size_t((k + 1) % 3)])];
            en = add(en, faceN[t]);
        }
    }
    for (size_t i = 0; i < points.size(); ++i) {
        int tri = -1;
        const P& p = points[i];
        const P c = nearest.closest(p, &tri);
        const P e = sub(p, c);
        P n = tri >= 0 ? faceN[size_t(tri)] : P{0, 0, 1};
        if (tri >= 0) {
            // Where on the triangle: a corner, an edge or inside (barycentric weights near zero).
            const auto& q = to.tris[size_t(tri)];
            const P a = to.points[size_t(q[0])], b = to.points[size_t(q[1])], cc = to.points[size_t(q[2])];
            const P v0 = sub(b, a), v1 = sub(cc, a), v2 = sub(c, a);
            const double d00 = dot(v0, v0), d01 = dot(v0, v1), d11 = dot(v1, v1), d20 = dot(v2, v0), d21 = dot(v2, v1);
            const double den = d00 * d11 - d01 * d01;
            if (den > 0) {
                const double wb = (d11 * d20 - d01 * d21) / den, wc = (d00 * d21 - d01 * d20) / den, wa = 1 - wb - wc;
                const double eps = 1e-7;
                const bool za = wa < eps, zb = wb < eps, zc = wc < eps;
                if (za + zb + zc >= 2)
                    n = vertexN[size_t(!za ? q[0] : !zb ? q[1] : q[2])];
                else if (za)
                    n = edgeN[edgeKey(q[1], q[2])];
                else if (zb)
                    n = edgeN[edgeKey(q[2], q[0])];
                else if (zc)
                    n = edgeN[edgeKey(q[0], q[1])];
            }
        }
        for (size_t k = 0; k < 3; ++k)
            out.points[i * 3 + k] = c[k];
        out.tris[i] = tri;
        out.distances[i] = norm(e) * (dot(e, n) < 0 ? -1 : 1);
    }
    return out;
}

TriMesh meshOfFaces(const TopoDS_Shape& shapeIn, const std::vector<TopoDS_Shape>& faces, std::vector<int>& faceOf, double deflection, double angle)
{
    TriMesh out;
    faceOf.clear();
    const bool mesh = isMeshShape(shapeIn);
    // Each face of the copy, by the index of the face it was copied from.
    std::vector<std::pair<TopoDS_Face, int>> work;
    if (mesh) {
        for (size_t i = 0; i < faces.size(); ++i)
            work.push_back({TopoDS::Face(faces[i]), int(i)});
    } else {
        BRepBuilderAPI_Copy copier(shapeIn, true, false);
        const TopoDS_Shape shape = copier.Shape();
        if (deflection <= 0) {
            Bnd_Box box;
            BRepBndLib::Add(shape, box);
            deflection = box.IsVoid() ? 0.1 : std::max(1e-4, std::sqrt(box.SquareExtent()) * 1e-3);
        }
        BRepMesh_IncrementalMesh mesher(shape, deflection, false, angle, false);
        for (size_t i = 0; i < faces.size(); ++i) {
            const TopoDS_Shape copied = copier.ModifiedShape(faces[i]);
            // The copy's face as the solid has it (its orientation), found among the copy's faces.
            for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next())
                if (ex.Current().IsSame(copied)) {
                    work.push_back({TopoDS::Face(ex.Current()), int(i)});
                    break;
                }
        }
    }
    for (const auto& [face, index] : work) {
        TopLoc_Location loc;
        const Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
        if (tri.IsNull())
            continue;
        const gp_Trsf trsf = loc.Transformation();
        const bool reversed = !mesh && face.Orientation() == TopAbs_REVERSED;
        const int base = int(out.points.size());
        for (int i = 1; i <= tri->NbNodes(); ++i) {
            const gp_Pnt p = tri->Node(i).Transformed(trsf);
            out.points.push_back({p.X(), p.Y(), p.Z()});
        }
        for (int i = 1; i <= tri->NbTriangles(); ++i) {
            int a, b, c;
            tri->Triangle(i).Get(a, b, c);
            if (reversed)
                std::swap(b, c);
            out.tris.push_back({base + a - 1, base + b - 1, base + c - 1});
            faceOf.push_back(index);
        }
    }
    // Welded as weldMesh does, keeping each triangle's face.
    if (out.points.empty())
        return out;
    P lo{1e300, 1e300, 1e300};
    for (const P& p : out.points)
        for (size_t k = 0; k < 3; ++k)
            lo[k] = std::min(lo[k], p[k]);
    const double cell = std::max(sizeOf(out), 1e-9) * 1e-6;
    std::map<std::array<int64_t, 3>, int> at;
    std::vector<P> unique;
    std::vector<int> map(out.points.size());
    for (size_t i = 0; i < out.points.size(); ++i) {
        const P& v = out.points[i];
        const std::array<int64_t, 3> key{int64_t(std::llround((v[0] - lo[0]) / cell)), int64_t(std::llround((v[1] - lo[1]) / cell)),
                                         int64_t(std::llround((v[2] - lo[2]) / cell))};
        const auto [it, fresh] = at.emplace(key, int(unique.size()));
        if (fresh)
            unique.push_back(v);
        map[i] = it->second;
    }
    out.points = std::move(unique);
    std::vector<std::array<int, 3>> kept;
    std::vector<int> keptFace;
    for (size_t t = 0; t < out.tris.size(); ++t) {
        const auto& q0 = out.tris[t];
        const std::array<int, 3> q{map[size_t(q0[0])], map[size_t(q0[1])], map[size_t(q0[2])]};
        if (q[0] != q[1] && q[1] != q[2] && q[0] != q[2]) {
            kept.push_back(q);
            keptFace.push_back(faceOf[t]);
        }
    }
    out.tris = std::move(kept);
    faceOf = std::move(keptFace);
    return out;
}

double mirrorError(const TriMesh& m, int axis, double at, int samples)
{
    if (m.points.empty())
        return 0;
    const Nearest nearest(m);
    const size_t step = std::max<size_t>(1, m.points.size() / size_t(std::max(1, samples)));
    double sum = 0;
    size_t n = 0;
    for (size_t i = 0; i < m.points.size(); i += step) {
        P p = m.points[i];
        p[size_t(axis)] = 2 * at - p[size_t(axis)];
        const P e = sub(nearest.closest(p), p);
        sum += dot(e, e);
        ++n;
    }
    return std::sqrt(sum / double(std::max<size_t>(n, 1)));
}

TriMesh meshRegion(const TopoDS_Shape& shape, const std::array<P, 2>* box, int face)
{
    TopoDS_Shape part = shape;
    if (face >= 0) {
        int k = 0;
        bool found = false;
        for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next(), ++k)
            if (k == face) {
                part = ex.Current();
                found = true;
                break;
            }
        if (!found)
            throw ExchangeError("no such face on the mesh");
    }
    TriMesh out = meshOf(part);
    if (box) {
        const auto inside = [&](const P& p) {
            for (size_t k = 0; k < 3; ++k)
                if (p[k] < (*box)[0][k] || p[k] > (*box)[1][k])
                    return false;
            return true;
        };
        std::vector<std::array<int, 3>> kept;
        for (const auto& t : out.tris)
            if (inside(out.points[size_t(t[0])]) && inside(out.points[size_t(t[1])]) && inside(out.points[size_t(t[2])]))
                kept.push_back(t);
        out.tris = std::move(kept);
        dropUnused(out);
    }
    if (out.tris.empty())
        throw ExchangeError("there's nothing of the mesh in that region");
    return out;
}

namespace {

// The four cubic basis functions alive at s in [0, n - 3] on a clamped uniform knot vector with n control points: *first is the
// first of them. By de Boor-Cox.
void cubicBasis(double s, int n, int* first, double w[4])
{
    const auto knot = [n](int i) { return double(std::clamp(i - 3, 0, n - 3)); };
    const int span = std::clamp(int(std::floor(s)), 0, n - 4) + 3;
    double left[4], right[4];
    w[0] = 1;
    for (int j = 1; j <= 3; ++j) {
        left[j] = s - knot(span + 1 - j);
        right[j] = knot(span + j) - s;
        double saved = 0;
        for (int r = 0; r < j; ++r) {
            const double t = w[r] / (right[r + 1] + left[j - r]);
            w[r] = saved + right[r + 1] * t;
            saved = left[j - r] * t;
        }
        w[j] = saved;
    }
    *first = span - 3;
}

struct HeightSample {
    double u, v, h;   // u, v in 0..1
};

// Control heights of an n x n bicubic net by least squares, with second differences of the net held down by `smooth` (which also
// fills what has no data under it). Returns the rms of the fit.
double fitHeights(const std::vector<HeightSample>& samples, int n, double smooth, std::vector<double>& heights)
{
    const int count = n * n;
    std::vector<double> a(size_t(count) * size_t(count), 0.0), b(size_t(count), 0.0);
    const double scale = double(n - 3);
    for (const HeightSample& q : samples) {
        int fu, fv;
        double wu[4], wv[4];
        cubicBasis(q.u * scale, n, &fu, wu);
        cubicBasis(q.v * scale, n, &fv, wv);
        int index[16];
        double w[16];
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i) {
                index[j * 4 + i] = (fv + j) * n + fu + i;
                w[j * 4 + i] = wu[i] * wv[j];
            }
        for (int r = 0; r < 16; ++r) {
            b[size_t(index[r])] += w[r] * q.h;
            for (int c = 0; c < 16; ++c)
                a[size_t(index[r]) * size_t(count) + size_t(index[c])] += w[r] * w[c];
        }
    }
    double trace = 0;
    for (int i = 0; i < count; ++i)
        trace += a[size_t(i) * size_t(count) + size_t(i)];
    const double lambda = std::max(smooth, 1e-6) * trace / count;
    const auto fair = [&](int p, int q, int r) {
        const int index[3] = {p, q, r};
        const double w[3] = {1, -2, 1};
        for (int x = 0; x < 3; ++x)
            for (int y = 0; y < 3; ++y)
                a[size_t(index[x]) * size_t(count) + size_t(index[y])] += lambda * w[x] * w[y];
    };
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            if (i + 2 < n)
                fair(j * n + i, j * n + i + 1, j * n + i + 2);
            if (j + 2 < n)
                fair(j * n + i, (j + 1) * n + i, (j + 2) * n + i);
        }
    // (The second differences have a null space of planes; data under it, or a hair on the diagonal.)
    for (int i = 0; i < count; ++i)
        a[size_t(i) * size_t(count) + size_t(i)] += 1e-9 * trace / count;
    if (!solveCholesky(a, b, count))
        throw ExchangeError("the surface wouldn't fit");
    heights = b;
    double sum = 0;
    for (const HeightSample& q : samples) {
        int fu, fv;
        double wu[4], wv[4];
        cubicBasis(q.u * scale, n, &fu, wu);
        cubicBasis(q.v * scale, n, &fv, wv);
        double h = 0;
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i)
                h += wu[i] * wv[j] * heights[size_t((fv + j) * n + fu + i)];
        sum += (h - q.h) * (h - q.h);
    }
    return std::sqrt(sum / double(std::max<size_t>(samples.size(), 1)));
}

} // namespace

TopoDS_Shape heightFieldSurface(const TriMesh& m, int grid, double smooth, double extend)
{
    // Both the points and the triangles' middles, so a coarse mesh still says where it is between its points.
    std::vector<P> pts = m.points;
    std::vector<double> weight(pts.size(), 1.0);
    P centre, normal;
    double rms = 0;
    fitPlane(pts, weight, centre, normal, rms);
    P mean{0, 0, 0};
    for (const auto& t : m.tris)
        mean = add(mean, normalOf(m, t));
    if (dot(mean, normal) < 0)
        normal = mul(normal, -1.0);
    // A height field or nothing: how much faces away from this plane, or nearly side on to it?
    double area = 0, steep = 0, away = 0;
    const double steepCos = std::cos(70.0 * 3.14159265358979323846 / 180.0);
    for (const auto& t : m.tris) {
        const P n = normalOf(m, t);
        const double a = norm(n);
        area += a;
        const double c = a > 0 ? dot(n, normal) / a : 1;
        if (c < 0)
            away += a;
        if (c < steepCos)
            steep += a;
    }
    if (away > 0.25 * area || steep > 0.2 * area)
        throw ExchangeError("this region folds over its own best plane, so it can't be a height field: take a smaller part of it");
    for (const auto& t : m.tris)
        pts.push_back(mul(add(add(m.points[size_t(t[0])], m.points[size_t(t[1])]), m.points[size_t(t[2])]), 1.0 / 3));
    if (pts.size() > 200000) {
        std::vector<P> fewer;
        const size_t step = pts.size() / 200000 + 1;
        for (size_t i = 0; i < pts.size(); i += step)
            fewer.push_back(pts[i]);
        pts = std::move(fewer);
    }
    // Square to the region: the turn that gives it the smallest bounding rectangle, so no corner of the net hangs out past the data.
    P x = std::abs(normal[0]) < 0.8 ? P{1, 0, 0} : P{0, 1, 0};
    x = unit(sub(x, mul(normal, dot(x, normal))));
    P y = cross(normal, x);
    {
        std::vector<std::array<double, 2>> flat;
        const size_t stride = std::max<size_t>(1, pts.size() / 5000);
        for (size_t i = 0; i < pts.size(); i += stride) {
            const P d = sub(pts[i], centre);
            flat.push_back({dot(d, x), dot(d, y)});
        }
        double bestArea = 1e300, bestTurn = 0;
        for (int degrees = 0; degrees < 90; ++degrees) {
            const double a = degrees * 3.14159265358979323846 / 180.0, c = std::cos(a), s = std::sin(a);
            double lo0 = 1e300, hi0 = -1e300, lo1 = 1e300, hi1 = -1e300;
            for (const auto& q : flat) {
                const double p0 = c * q[0] + s * q[1], p1 = c * q[1] - s * q[0];
                lo0 = std::min(lo0, p0);
                hi0 = std::max(hi0, p0);
                lo1 = std::min(lo1, p1);
                hi1 = std::max(hi1, p1);
            }
            const double rect = (hi0 - lo0) * (hi1 - lo1);
            if (rect < bestArea * (1 - 1e-9)) {
                bestArea = rect;
                bestTurn = a;
            }
        }
        x = unit(add(mul(x, std::cos(bestTurn)), mul(y, std::sin(bestTurn))));
        y = cross(normal, x);
    }
    double u0 = 1e300, u1 = -1e300, v0 = 1e300, v1 = -1e300;
    for (const P& p : pts) {
        const P d = sub(p, centre);
        u0 = std::min(u0, dot(d, x));
        u1 = std::max(u1, dot(d, x));
        v0 = std::min(v0, dot(d, y));
        v1 = std::max(v1, dot(d, y));
    }
    if (u1 - u0 <= 0 || v1 - v0 <= 0)
        throw ExchangeError("the region is a line, not a surface");
    const double grow = std::max(extend, 0.0);
    const double eu = (u1 - u0) * grow, ev = (v1 - v0) * grow;
    u0 -= eu;
    u1 += eu;
    v0 -= ev;
    v1 += ev;
    std::vector<HeightSample> samples;
    samples.reserve(pts.size());
    for (const P& p : pts) {
        const P d = sub(p, centre);
        samples.push_back({(dot(d, x) - u0) / (u1 - u0), (dot(d, y) - v0) / (v1 - v0), dot(d, normal)});
    }
    // A net growing till the fit stops gaining, or it's down in the scan's own scatter.
    std::vector<float> scatter = meshNoise(m);
    double sigma = 0;
    if (!scatter.empty()) {
        std::nth_element(scatter.begin(), scatter.begin() + std::ptrdiff_t(scatter.size() / 2), scatter.end());
        sigma = double(scatter[scatter.size() / 2]);
    }
    const double good = std::max(1.5 * sigma, 1e-4 * std::max(u1 - u0, v1 - v0));
    int n = grid >= 4 ? std::min(grid, 30) : 4;
    std::vector<double> heights;
    double best = fitHeights(samples, n, smooth, heights);
    if (grid < 4) {
        for (int next = 6; next <= 20 && best > good; next += 2) {
            std::vector<double> trial;
            const double e = fitHeights(samples, next, smooth, trial);
            if (e > 0.9 * best)
                break;
            best = e;
            heights = std::move(trial);
            n = next;
        }
    }
    // Control points over the Greville abscissae, so the surface is exactly a graph over the plane.
    TColgp_Array2OfPnt poles(1, n, 1, n);
    const auto greville = [n](int i) {
        const auto knot = [n](int k) { return double(std::clamp(k - 3, 0, n - 3)); };
        return (knot(i + 1) + knot(i + 2) + knot(i + 3)) / (3.0 * double(n - 3));
    };
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const P q = add(centre, add(add(mul(x, u0 + greville(i) * (u1 - u0)), mul(y, v0 + greville(j) * (v1 - v0))), mul(normal, heights[size_t(j * n + i)])));
            poles(i + 1, j + 1) = gp_Pnt(q[0], q[1], q[2]);
        }
    TColStd_Array1OfReal knots(1, n - 2);
    TColStd_Array1OfInteger mults(1, n - 2);
    for (int i = 1; i <= n - 2; ++i) {
        knots(i) = double(i - 1);
        mults(i) = i == 1 || i == n - 2 ? 4 : 1;
    }
    Handle(Geom_BSplineSurface) surface = new Geom_BSplineSurface(poles, knots, knots, mults, mults, 3, 3);
    BRepBuilderAPI_MakeFace face(surface, 1e-6);
    if (!face.IsDone())
        throw ExchangeError("the surface wouldn't make a face");
    return face.Face();
}

// ---- Convert

TopoDS_Shape convertMesh(const TriMesh& m, bool prismatic, int limit)
{
    if (m.tris.empty())
        throw ExchangeError("the mesh has no triangles");
    if (int(m.tris.size()) > limit)
        throw ExchangeError("the mesh has " + std::to_string(m.tris.size()) + " triangles, and a body of that many faces is no use: Reduce it below " +
                            std::to_string(limit) + " first");
    const MeshReport report = inspectMesh(m);
    if (report.nonManifoldEdges)
        throw ExchangeError("the mesh has " + std::to_string(report.nonManifoldEdges) + " edges used by more than two triangles: it can't be a body");
    if (!report.consistent)
        throw ExchangeError("the mesh's triangles disagree which way is out: Repair it first");
    BRep_Builder b;
    std::vector<TopoDS_Vertex> vertices(m.points.size());
    for (size_t i = 0; i < m.points.size(); ++i)
        vertices[i] = BRepBuilderAPI_MakeVertex(gp_Pnt(m.points[i][0], m.points[i][1], m.points[i][2])).Vertex();
    std::unordered_map<uint64_t, TopoDS_Edge> edges;
    edges.reserve(m.tris.size() * 2);
    const auto edgeOf = [&](int from, int to) -> TopoDS_Edge {
        const uint64_t key = edgeKey(from, to);
        auto it = edges.find(key);
        if (it == edges.end()) {
            const int lo = std::min(from, to), hi = std::max(from, to);
            BRepBuilderAPI_MakeEdge make(vertices[size_t(lo)], vertices[size_t(hi)]);
            if (!make.IsDone())
                throw ExchangeError("the mesh has an edge with no length: Repair it first");
            it = edges.emplace(key, make.Edge()).first;
        }
        return TopoDS::Edge(from < to ? it->second : it->second.Reversed());
    };
    TopoDS_Shell shell;
    b.MakeShell(shell);
    for (const auto& t : m.tris) {
        TopoDS_Wire wire;
        b.MakeWire(wire);
        for (int k = 0; k < 3; ++k)
            b.Add(wire, edgeOf(t[size_t(k)], t[size_t((k + 1) % 3)]));
        wire.Closed(true);
        const P n = normalOf(m, t);
        if (norm(n) < 1e-30)
            throw ExchangeError("the mesh has a triangle with no area: Repair it first");
        const P& a = m.points[size_t(t[0])];
        const gp_Pln plane(gp_Pnt(a[0], a[1], a[2]), gp_Dir(n[0], n[1], n[2]));
        BRepBuilderAPI_MakeFace make(plane, wire, true);
        if (!make.IsDone())
            throw ExchangeError("a triangle wouldn't make a face");
        b.Add(shell, make.Face());
    }
    TopoDS_Shape result;
    if (report.closed) {
        shell.Closed(true);
        BRepBuilderAPI_MakeSolid solid(shell);
        if (!solid.IsDone())
            throw ExchangeError("the mesh wouldn't close into a solid");
        result = solid.Solid();
        BRepClass3d_SolidClassifier c(result);
        c.PerformInfinitePoint(1e-7);
        if (c.State() == TopAbs_IN)
            result = BRepBuilderAPI_MakeSolid(TopoDS::Shell(shell.Reversed())).Solid();
    } else {
        result = shell;
    }
    if (prismatic) {
        ShapeUpgrade_UnifySameDomain unify(result, true, true, false);
        unify.Build();
        result = unify.Shape();
    }
    return result;
}

} // namespace cc::kernel
