#include "cc/kernel/Query.h"

#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"

#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <Bnd_Box.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Pnt.hxx>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <numeric>
#include <random>
#include <unordered_map>

namespace cc::kernel {

namespace {

using P = std::array<double, 3>;

P sub(const P& a, const P& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
P add(const P& a, const P& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
P mul(const P& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double dot(const P& a, const P& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
P cross(const P& a, const P& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
P unit(const P& a)
{
    const double n = std::sqrt(dot(a, a));
    return n > 0 ? mul(a, 1 / n) : P{0, 0, 0};
}

// The point of triangle abc nearest p (Ericson, Real-Time Collision Detection 5.1.5), and where on it: 0 inside, 1 / 2 / 3 at
// corner a / b / c, 4 / 5 / 6 on edge ab / bc / ca.
P closestOnTriangle(const P& p, const P& a, const P& b, const P& c, int& feature)
{
    const P ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) {
        feature = 1;
        return a;
    }
    const P bp = sub(p, b);
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) {
        feature = 2;
        return b;
    }
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        feature = 4;
        return add(a, mul(ab, d1 / (d1 - d3)));
    }
    const P cp = sub(p, c);
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) {
        feature = 3;
        return c;
    }
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        feature = 6;
        return add(a, mul(ac, d2 / (d2 - d6)));
    }
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        feature = 5;
        return add(b, mul(sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
    }
    const double den = 1 / (va + vb + vc);
    feature = 0;
    return add(a, add(mul(ab, vb * den), mul(ac, vc * den)));
}

uint64_t edgeKey(int a, int b)
{
    if (a > b)
        std::swap(a, b);
    return (uint64_t(uint32_t(a)) << 32) | uint32_t(b);
}

// Triangles in a bounding volume hierarchy: the nearest one to a point, and all of them within a distance.
class Bvh {
public:
    void build(const TriMesh& mesh)
    {
        m = &mesh;
        order.resize(mesh.tris.size());
        std::iota(order.begin(), order.end(), 0);
        centre.resize(mesh.tris.size());
        for (size_t t = 0; t < mesh.tris.size(); ++t) {
            const auto& q = mesh.tris[t];
            centre[t] = mul(add(add(mesh.points[size_t(q[0])], mesh.points[size_t(q[1])]), mesh.points[size_t(q[2])]), 1.0 / 3);
        }
        nodes.clear();
        if (!order.empty())
            node(0, int(order.size()));
    }

    // The nearest point (`best`, squared distance `bestD2`, its triangle and feature); bestD2 may come in as a bound.
    void closest(const P& p, P& best, double& bestD2, int& tri, int& feature) const
    {
        if (nodes.empty())
            return;
        int stack[128];
        int top = 0;
        stack[top++] = 0;
        while (top) {
            const Node& n = nodes[size_t(stack[--top])];
            if (boxD2(n, p) >= bestD2)
                continue;
            if (n.left < 0) {
                for (int i = n.first; i < n.first + n.count; ++i) {
                    const int t = order[size_t(i)];
                    const auto& q = m->tris[size_t(t)];
                    int f = 0;
                    const P c = closestOnTriangle(p, m->points[size_t(q[0])], m->points[size_t(q[1])], m->points[size_t(q[2])], f);
                    const P e = sub(p, c);
                    const double d2 = dot(e, e);
                    if (d2 < bestD2) {
                        bestD2 = d2;
                        best = c;
                        tri = t;
                        feature = f;
                    }
                }
                continue;
            }
            // The nearer child last, so it's looked at first.
            const double dl = boxD2(nodes[size_t(n.left)], p), dr = boxD2(nodes[size_t(n.right)], p);
            if (top + 2 > 128)
                continue;   // (a hierarchy this deep can't happen with median splits of up to 2^60 triangles)
            if (dl < dr) {
                stack[top++] = n.right;
                stack[top++] = n.left;
            } else {
                stack[top++] = n.left;
                stack[top++] = n.right;
            }
        }
    }

    // Each triangle within sqrt(r2) of p: visit(triangle, squared distance).
    template <class F>
    void within(const P& p, double r2, F&& visit) const
    {
        if (nodes.empty())
            return;
        std::vector<int> stack{0};
        while (!stack.empty()) {
            const Node& n = nodes[size_t(stack.back())];
            stack.pop_back();
            if (boxD2(n, p) > r2)
                continue;
            if (n.left >= 0) {
                stack.push_back(n.left);
                stack.push_back(n.right);
                continue;
            }
            for (int i = n.first; i < n.first + n.count; ++i) {
                const int t = order[size_t(i)];
                const auto& q = m->tris[size_t(t)];
                int f = 0;
                const P c = closestOnTriangle(p, m->points[size_t(q[0])], m->points[size_t(q[1])], m->points[size_t(q[2])], f);
                const P e = sub(p, c);
                const double d2 = dot(e, e);
                if (d2 <= r2)
                    visit(t, d2);
            }
        }
    }

private:
    struct Node {
        P lo, hi;
        int left = -1, right = -1, first = 0, count = 0;
    };
    const TriMesh* m = nullptr;
    std::vector<int> order;
    std::vector<P> centre;
    std::vector<Node> nodes;

    static double boxD2(const Node& n, const P& p)
    {
        double d2 = 0;
        for (size_t k = 0; k < 3; ++k) {
            const double v = p[k] < n.lo[k] ? n.lo[k] - p[k] : p[k] > n.hi[k] ? p[k] - n.hi[k] : 0;
            d2 += v * v;
        }
        return d2;
    }

    int node(int first, int count)
    {
        Node n;
        n.lo = {1e300, 1e300, 1e300};
        n.hi = {-1e300, -1e300, -1e300};
        for (int i = first; i < first + count; ++i)
            for (int v : m->tris[size_t(order[size_t(i)])])
                for (size_t k = 0; k < 3; ++k) {
                    n.lo[k] = std::min(n.lo[k], m->points[size_t(v)][k]);
                    n.hi[k] = std::max(n.hi[k], m->points[size_t(v)][k]);
                }
        const int at = int(nodes.size());
        nodes.push_back(n);
        if (count <= 4) {
            nodes[size_t(at)].first = first;
            nodes[size_t(at)].count = count;
            return at;
        }
        size_t axis = 0;
        for (size_t k = 1; k < 3; ++k)
            if (n.hi[k] - n.lo[k] > n.hi[axis] - n.lo[axis])
                axis = k;
        const int mid = first + count / 2;
        std::nth_element(order.begin() + first, order.begin() + mid, order.begin() + first + count,
                         [&](int a, int b) { return centre[size_t(a)][axis] < centre[size_t(b)][axis]; });
        const int left = node(first, mid - first);
        const int right = node(mid, first + count - mid);
        nodes[size_t(at)].left = left;
        nodes[size_t(at)].right = right;
        return at;
    }
};

} // namespace

struct ShapeQuery::Impl {
    TopoDS_Shape shape;
    std::vector<TopoDS_Shape> faces;
    TriMesh mesh;
    std::vector<int> faceOf;
    Bvh bvh;
    // Pseudo-normals (angle weighted at corners, summed along edges): which side of the surface a point is, from its nearest
    // point on the triangles, rightly round edges and corners too.
    std::vector<P> faceN, vertexN;
    std::unordered_map<uint64_t, P> edgeN;
    std::vector<TopoDS_Solid> solids;
    mutable std::vector<std::unique_ptr<BRepClass3d_SolidClassifier>> classifiers;
    std::vector<double> cumArea;
    bool isMesh = false, hasInside = false;
    double defl = 0, sz = 0;
    double margin = 0;   // how far the triangles may be from the surface: past it, they say which side for sure

    struct Hit {
        P point{0, 0, 0};
        double d2 = std::numeric_limits<double>::infinity();
        int tri = -1, feature = 0;
    };

    Hit onMesh(const P& p) const
    {
        Hit h;
        bvh.closest(p, h.point, h.d2, h.tri, h.feature);
        return h;
    }

    // -1 inside (by the pseudo-normal where the nearest point is), +1 outside.
    double side(const P& p, const Hit& h) const
    {
        if (h.tri < 0)
            return 1;
        const auto& q = mesh.tris[size_t(h.tri)];
        P n = faceN[size_t(h.tri)];
        switch (h.feature) {
        case 1: n = vertexN[size_t(q[0])]; break;
        case 2: n = vertexN[size_t(q[1])]; break;
        case 3: n = vertexN[size_t(q[2])]; break;
        case 4: n = edgeN.at(edgeKey(q[0], q[1])); break;
        case 5: n = edgeN.at(edgeKey(q[1], q[2])); break;
        case 6: n = edgeN.at(edgeKey(q[2], q[0])); break;
        default: break;
        }
        return dot(sub(p, h.point), n) < 0 ? -1 : 1;
    }

    // The solid, exactly: 1 in, 0 on, -1 out.
    int exactSide(const P& p, double tol) const
    {
        if (classifiers.empty())
            for (const TopoDS_Solid& s : solids)
                classifiers.push_back(std::make_unique<BRepClass3d_SolidClassifier>(s));
        int out = -1;
        for (auto& c : classifiers) {
            c->Perform(gp_Pnt(p[0], p[1], p[2]), tol);
            const TopAbs_State st = c->State();
            if (st == TopAbs_IN)
                return 1;
            if (st == TopAbs_ON)
                out = 0;
        }
        return out;
    }
};

ShapeQuery::ShapeQuery(const TopoDS_Shape& shape, const std::vector<TopoDS_Shape>& faces, double deflection) : m(std::make_unique<Impl>())
{
    Impl& q = *m;
    q.shape = shape;
    q.faces = faces;
    q.isMesh = isMeshShape(shape);
    Bnd_Box box;
    BRepBndLib::Add(shape, box);
    q.sz = box.IsVoid() ? 0.0 : std::sqrt(box.SquareExtent());
    q.defl = deflection > 0 ? deflection : std::max(1e-4, q.sz * 1e-3);
    q.mesh = meshOfFaces(shape, faces, q.faceOf, q.isMesh ? 0 : q.defl);
    q.bvh.build(q.mesh);
    q.faceN.resize(q.mesh.tris.size());
    q.vertexN.assign(q.mesh.points.size(), P{0, 0, 0});
    q.cumArea.reserve(q.mesh.tris.size());
    double area = 0;
    for (size_t t = 0; t < q.mesh.tris.size(); ++t) {
        const auto& tri = q.mesh.tris[t];
        const P& a = q.mesh.points[size_t(tri[0])];
        const P n = cross(sub(q.mesh.points[size_t(tri[1])], a), sub(q.mesh.points[size_t(tri[2])], a));
        area += std::sqrt(dot(n, n)) / 2;
        q.cumArea.push_back(area);
        q.faceN[t] = unit(n);
        for (int k = 0; k < 3; ++k) {
            const P& v = q.mesh.points[size_t(tri[size_t(k)])];
            const P e1 = unit(sub(q.mesh.points[size_t(tri[size_t((k + 1) % 3)])], v));
            const P e2 = unit(sub(q.mesh.points[size_t(tri[size_t((k + 2) % 3)])], v));
            const double angle = std::acos(std::clamp(dot(e1, e2), -1.0, 1.0));
            q.vertexN[size_t(tri[size_t(k)])] = add(q.vertexN[size_t(tri[size_t(k)])], mul(q.faceN[t], angle));
            P& en = q.edgeN[edgeKey(tri[size_t(k)], tri[size_t((k + 1) % 3)])];
            en = add(en, q.faceN[t]);
        }
    }
    if (q.isMesh) {
        q.hasInside = !q.mesh.tris.empty() && inspectMesh(q.mesh).closed;
        q.margin = 0;
    } else {
        for (TopExp_Explorer ex(shape, TopAbs_SOLID); ex.More(); ex.Next())
            q.solids.push_back(TopoDS::Solid(ex.Current()));
        q.hasInside = !q.solids.empty();
        // (BRepMesh keeps its chord error near the deflection asked, not always under it: three times it, to be sure.)
        q.margin = 3 * q.defl + 1e-7 * q.sz;
    }
}

ShapeQuery::~ShapeQuery() = default;

bool ShapeQuery::solid() const { return m->hasInside; }
double ShapeQuery::deflection() const { return m->defl; }
double ShapeQuery::size() const { return m->sz; }
size_t ShapeQuery::triangles() const { return m->mesh.tris.size(); }

std::vector<signed char> ShapeQuery::classify(const std::vector<std::array<double, 3>>& points, double tol) const
{
    const Impl& q = *m;
    std::vector<signed char> out(points.size(), -1);
    tol = std::max(tol, 0.0);
    for (size_t i = 0; i < points.size(); ++i) {
        const P& p = points[i];
        const Impl::Hit h = q.onMesh(p);
        if (h.tri < 0)
            continue;
        const double d = std::sqrt(h.d2);
        if (d > q.margin + tol) {   // clearly off the surface: the triangles say which side
            out[i] = q.hasInside && q.side(p, h) < 0 ? 1 : -1;
            continue;
        }
        if (q.isMesh || q.solids.empty()) {
            out[i] = d <= tol ? 0 : (q.hasInside && q.side(p, h) < 0 ? 1 : -1);
            if (!q.isMesh && out[i] != 0) {   // a surface body: on it only within tol of the real surface
                BRepExtrema_DistShapeShape ext(BRepBuilderAPI_MakeVertex(gp_Pnt(p[0], p[1], p[2])).Vertex(), q.shape);
                out[i] = ext.IsDone() && ext.NbSolution() > 0 && ext.Value() <= tol ? 0 : -1;
            }
            continue;
        }
        out[i] = static_cast<signed char>(q.exactSide(p, std::max(tol, 1e-9 * q.sz)));
    }
    return out;
}

ShapeQuery::Nearest ShapeQuery::nearest(const std::vector<std::array<double, 3>>& points, bool exact) const
{
    const Impl& q = *m;
    Nearest out;
    out.points.assign(points.size() * 3, 0.0);
    out.distances.assign(points.size(), std::numeric_limits<double>::quiet_NaN());
    out.faces.assign(points.size(), -1);
    const double onTol = std::max(1e-7, 1e-9 * q.sz);
    for (size_t i = 0; i < points.size(); ++i) {
        const P& p = points[i];
        const Impl::Hit h = q.onMesh(p);
        if (h.tri < 0)
            continue;
        const double dm = std::sqrt(h.d2);
        P at = h.point;
        double d = dm;
        int face = h.tri < int(q.faceOf.size()) ? q.faceOf[size_t(h.tri)] : -1;
        if (exact && !q.isMesh && !q.faces.empty()) {
            // Every face with a triangle within the nearest's distance and the triangles' error: the nearest point is on one of
            // them, found on each face exactly (nearest first; one whose triangles are further than the best so far can't win).
            const double reach = dm + 2 * q.margin;
            std::map<int, double> near;
            q.bvh.within(p, reach * reach, [&](int t, double d2) {
                const int f = q.faceOf[size_t(t)];
                auto it = near.find(f);
                if (it == near.end() || d2 < it->second)
                    near[f] = d2;
            });
            std::vector<std::pair<double, int>> order;
            for (const auto& [f, d2] : near)
                order.push_back({std::sqrt(d2), f});
            std::sort(order.begin(), order.end());
            const TopoDS_Vertex v = BRepBuilderAPI_MakeVertex(gp_Pnt(p[0], p[1], p[2])).Vertex();
            double best = std::numeric_limits<double>::infinity();
            for (const auto& [dmesh, f] : order) {
                if (dmesh - 2 * q.margin > best)
                    break;
                BRepExtrema_DistShapeShape ext(v, q.faces[size_t(f)]);
                if (!ext.IsDone() || ext.NbSolution() < 1)
                    continue;
                if (ext.Value() < best) {
                    best = ext.Value();
                    const gp_Pnt c = ext.PointOnShape2(1);
                    at = {c.X(), c.Y(), c.Z()};
                    face = f;
                }
            }
            if (std::isfinite(best))
                d = best;
        }
        // Which side: the triangles' say when the point is clearly away from them; near the surface, the solid's own.
        double sign = 1;
        if (q.hasInside) {
            if (dm > q.margin || q.isMesh)
                sign = q.side(p, h);
            else if (d > onTol)
                sign = q.exactSide(p, onTol) > 0 ? -1 : 1;
        }
        for (size_t k = 0; k < 3; ++k)
            out.points[i * 3 + k] = at[k];
        out.distances[i] = sign * d;
        out.faces[i] = face;
    }
    return out;
}

std::vector<double> ShapeQuery::samples(int n, unsigned seed, std::vector<double>* normals) const
{
    const Impl& q = *m;
    std::vector<double> out;
    if (n <= 0 || q.cumArea.empty() || q.cumArea.back() <= 0)
        return out;
    out.reserve(size_t(n) * 3);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    const double total = q.cumArea.back();
    for (int i = 0; i < n; ++i) {
        const double at = u01(rng) * total;
        const size_t t = std::min(q.cumArea.size() - 1, size_t(std::upper_bound(q.cumArea.begin(), q.cumArea.end(), at) - q.cumArea.begin()));
        double u = u01(rng), v = u01(rng);
        if (u + v > 1) {
            u = 1 - u;
            v = 1 - v;
        }
        const auto& tri = q.mesh.tris[t];
        const P& a = q.mesh.points[size_t(tri[0])];
        const P p = add(a, add(mul(sub(q.mesh.points[size_t(tri[1])], a), u), mul(sub(q.mesh.points[size_t(tri[2])], a), v)));
        out.insert(out.end(), p.begin(), p.end());
        if (normals)
            normals->insert(normals->end(), q.faceN[t].begin(), q.faceN[t].end());
    }
    return out;
}

} // namespace cc::kernel
