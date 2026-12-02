// Contact sets: parts that stop when they run into each other, while they're driven or dragged.
//
// Each body's triangles (its tessellation) go in a box tree once; moving a part only changes where it's looked at
// from. Two parts collide when triangles of theirs properly cross: faces that only lie against each other don't count
// (mated parts touch all the time), and a pair already overlapping when the contact set starts is left alone, or
// nothing touching at the start could ever move.

#include "cc/doc/Contact.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Definition.h"
#include "cc/doc/Regen.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace cc::doc {

namespace as = cc::assembly;

namespace {

using as::Vec3;
using as::Xform;

struct Box {
    Vec3 lo = Vec3::Constant(1e300), hi = Vec3::Constant(-1e300);
    void add(const Vec3& p)
    {
        lo = lo.cwiseMin(p);
        hi = hi.cwiseMax(p);
    }
    void add(const Box& b)
    {
        lo = lo.cwiseMin(b.lo);
        hi = hi.cwiseMax(b.hi);
    }
    bool overlaps(const Box& b) const
    {
        return lo.x() <= b.hi.x() && hi.x() >= b.lo.x() && lo.y() <= b.hi.y() && hi.y() >= b.lo.y() && lo.z() <= b.hi.z() && hi.z() >= b.lo.z();
    }
};

// A box in a part's coordinates, as a box in the world's.
Box moved(const Box& b, const Xform& x)
{
    Box out;
    for (int i = 0; i < 8; ++i)
        out.add(x.apply(Vec3(i & 1 ? b.hi.x() : b.lo.x(), i & 2 ? b.hi.y() : b.lo.y(), i & 4 ? b.hi.z() : b.lo.z())));
    return out;
}

// Do two triangles properly cross? Each must have corners clearly either side of the other's plane, and their spans on
// the line the planes share must overlap by more than the slack: coplanar and just-touching triangles don't.
bool trianglesCross(const std::array<Vec3, 3>& a, const std::array<Vec3, 3>& b, double slack)
{
    const Vec3 na = (a[1] - a[0]).cross(a[2] - a[0]), nb = (b[1] - b[0]).cross(b[2] - b[0]);
    const double la = na.norm(), lb = nb.norm();
    if (la < 1e-14 || lb < 1e-14)
        return false;
    const Vec3 ua = na / la, ub = nb / lb;
    std::array<double, 3> db, da;
    for (int i = 0; i < 3; ++i) {
        db[size_t(i)] = ua.dot(b[size_t(i)] - a[0]);
        da[size_t(i)] = ub.dot(a[size_t(i)] - b[0]);
    }
    const auto clear = [&](const std::array<double, 3>& d) {
        const double lo = std::min({d[0], d[1], d[2]}), hi = std::max({d[0], d[1], d[2]});
        return lo < -slack && hi > slack;
    };
    if (!clear(db) || !clear(da))
        return false;
    const Vec3 line = ua.cross(ub);
    if (line.norm() < 1e-9)
        return false;
    const auto span = [&](const std::array<Vec3, 3>& t, const std::array<double, 3>& d, double& lo, double& hi) {
        lo = 1e300;
        hi = -1e300;
        for (int i = 0; i < 3; ++i) {
            const int j = (i + 1) % 3;
            if ((d[size_t(i)] > 0) != (d[size_t(j)] > 0)) {
                const double s = d[size_t(i)] / (d[size_t(i)] - d[size_t(j)]);
                const Vec3 p = t[size_t(i)] + (t[size_t(j)] - t[size_t(i)]) * s;
                const double v = line.dot(p);
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        }
    };
    double alo, ahi, blo, bhi;
    span(a, da, alo, ahi);
    span(b, db, blo, bhi);
    const double unit = line.norm();
    return std::min(ahi, bhi) - std::max(alo, blo) > slack * unit;
}

} // namespace

struct ContactMesh {
    struct Node {
        Box box;
        int left = -1, right = -1, first = 0, count = 0;
    };
    std::vector<std::array<Vec3, 3>> triangles;
    std::vector<Node> nodes;
    double size = 0;

    int build(std::vector<int>& order, int first, int count)
    {
        Node n;
        for (int i = first; i < first + count; ++i)
            for (const Vec3& p : triangles[size_t(order[size_t(i)])])
                n.box.add(p);
        const int at = int(nodes.size());
        nodes.push_back(n);
        if (count <= 8) {
            nodes[size_t(at)].first = first;
            nodes[size_t(at)].count = count;
            return at;
        }
        const Vec3 extent = n.box.hi - n.box.lo;
        int axis = 0;
        extent.maxCoeff(&axis);
        const auto centre = [&](int t) {
            const auto& q = triangles[size_t(t)];
            return q[0][axis] + q[1][axis] + q[2][axis];
        };
        std::nth_element(order.begin() + first, order.begin() + first + count / 2, order.begin() + first + count,
                         [&](int x, int y) { return centre(x) < centre(y); });
        const int left = build(order, first, count / 2);
        const int right = build(order, first + count / 2, count - count / 2);
        nodes[size_t(at)].left = left;
        nodes[size_t(at)].right = right;
        return at;
    }
    std::vector<int> leafOrder;

    explicit ContactMesh(const cc::kernel::MeshData& m)
    {
        triangles.reserve(m.indices.size() / 3);
        Box all;
        for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
            std::array<Vec3, 3> q;
            for (int k = 0; k < 3; ++k) {
                const auto& v = m.vertices[m.indices[t + size_t(k)]];
                q[size_t(k)] = Vec3(v.px, v.py, v.pz);
                all.add(q[size_t(k)]);
            }
            triangles.push_back(q);
        }
        size = triangles.empty() ? 0 : (all.hi - all.lo).norm();
        leafOrder.resize(triangles.size());
        for (size_t i = 0; i < leafOrder.size(); ++i)
            leafOrder[i] = int(i);
        if (!triangles.empty())
            build(leafOrder, 0, int(triangles.size()));
    }
};

namespace {

bool meshesCross(const ContactMesh& a, const Xform& xa, const ContactMesh& b, const Xform& xb, int na, int nb, double slack)
{
    const auto& A = a.nodes[size_t(na)];
    const auto& B = b.nodes[size_t(nb)];
    if (!moved(A.box, xa).overlaps(moved(B.box, xb)))
        return false;
    const bool leafA = A.left < 0, leafB = B.left < 0;
    if (leafA && leafB) {
        for (int i = A.first; i < A.first + A.count; ++i) {
            const auto& ta = a.triangles[size_t(a.leafOrder[size_t(i)])];
            const std::array<Vec3, 3> wa{xa.apply(ta[0]), xa.apply(ta[1]), xa.apply(ta[2])};
            for (int j = B.first; j < B.first + B.count; ++j) {
                const auto& tb = b.triangles[size_t(b.leafOrder[size_t(j)])];
                const std::array<Vec3, 3> wb{xb.apply(tb[0]), xb.apply(tb[1]), xb.apply(tb[2])};
                if (trianglesCross(wa, wb, slack))
                    return true;
            }
        }
        return false;
    }
    if (leafB || (!leafA && (A.box.hi - A.box.lo).squaredNorm() >= (B.box.hi - B.box.lo).squaredNorm()))
        return meshesCross(a, xa, b, xb, A.left, nb, slack) || meshesCross(a, xa, b, xb, A.right, nb, slack);
    return meshesCross(a, xa, b, xb, na, B.left, slack) || meshesCross(a, xa, b, xb, na, B.right, slack);
}

} // namespace

ContactSet::ContactSet(const RegenResult& r, const std::vector<std::string>& paths)
{
    if (!r.assembly || !r.finalState)
        return;
    std::map<std::string, std::shared_ptr<const ContactMesh>> built;
    for (const PlacedBody& p : placedBodies(r)) {
        if (!paths.empty() && std::find(paths.begin(), paths.end(), p.path) == paths.end())
            continue;
        const auto m = r.meshFor(p.body);
        if (!m)
            continue;
        auto& mesh = built[p.body];
        if (!mesh)
            mesh = std::make_shared<const ContactMesh>(*m);
        if (!mesh->triangles.empty())
            m_parts.push_back({p.part, mesh});
    }
    // Slack: small against the parts, so that faces lying on each other don't count and a real overlap does.
    double size = 0;
    for (const Part& part : m_parts)
        size = std::max(size, part.mesh->size);
    m_slack = std::max(1e-6, size * 2e-5);
}

ContactSet::~ContactSet() = default;

bool ContactSet::pairCrosses(const Part& a, const Part& b, const std::vector<Xform>& poses) const
{
    return meshesCross(*a.mesh, poses[size_t(a.instance)], *b.mesh, poses[size_t(b.instance)], 0, 0, m_slack);
}

void ContactSet::baseline(const std::vector<Xform>& poses)
{
    m_ignored.clear();
    for (size_t i = 0; i < m_parts.size(); ++i)
        for (size_t j = i + 1; j < m_parts.size(); ++j)
            if (m_parts[i].instance != m_parts[j].instance && pairCrosses(m_parts[i], m_parts[j], poses))
                m_ignored.insert({i, j});
}

bool ContactSet::collides(const std::vector<Xform>& poses, const std::vector<int>& changed) const
{
    const auto movedPart = [&](int instance) { return std::find(changed.begin(), changed.end(), instance) != changed.end(); };
    for (size_t i = 0; i < m_parts.size(); ++i)
        for (size_t j = i + 1; j < m_parts.size(); ++j) {
            if (m_parts[i].instance == m_parts[j].instance || m_ignored.count({i, j}))
                continue;
            if (!movedPart(m_parts[i].instance) && !movedPart(m_parts[j].instance))
                continue;
            if (pairCrosses(m_parts[i], m_parts[j], poses))
                return true;
        }
    return false;
}

} // namespace cc::doc
