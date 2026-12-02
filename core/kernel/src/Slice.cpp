#include "cc/kernel/Slice.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <tuple>
#include <vector>

namespace cc::kernel {

namespace {

struct P3 {
    double x, y, z;
};
struct P2 {
    double x, y;
};

P3 sub(P3 a, P3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double dot3(P3 a, P3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
P3 cross3(P3 a, P3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
P3 unit(P3 a)
{
    const double l = std::sqrt(dot3(a, a));
    return l > 0 ? P3{a.x / l, a.y / l, a.z / l} : a;
}

// The point where a line of the mesh crosses the plane. Always worked out from its two ends in
// the same order, so the triangles either side of an edge get exactly the same point.
struct Crossing {
    float p[3];
    float n[3];
};

Crossing crossingOf(const MeshData::Vertex& a0, double d0, const MeshData::Vertex& b0, double d1)
{
    const bool swap = std::tie(a0.px, a0.py, a0.pz) > std::tie(b0.px, b0.py, b0.pz);
    const MeshData::Vertex& a = swap ? b0 : a0;
    const MeshData::Vertex& b = swap ? a0 : b0;
    const double da = swap ? d1 : d0, db = swap ? d0 : d1;
    const double t = da / (da - db);
    Crossing c;
    c.p[0] = float(a.px + (b.px - a.px) * t);
    c.p[1] = float(a.py + (b.py - a.py) * t);
    c.p[2] = float(a.pz + (b.pz - a.pz) * t);
    const P3 n = unit({a.nx + (b.nx - a.nx) * t, a.ny + (b.ny - a.ny) * t, a.nz + (b.nz - a.nz) * t});
    c.n[0] = float(n.x);
    c.n[1] = float(n.y);
    c.n[2] = float(n.z);
    return c;
}

double signedArea(const std::vector<P2>& loop)
{
    double a = 0;
    for (size_t i = 0, n = loop.size(); i < n; ++i) {
        const P2& p = loop[i];
        const P2& q = loop[(i + 1) % n];
        a += p.x * q.y - q.x * p.y;
    }
    return a * 0.5;
}

bool inside(const std::vector<P2>& loop, P2 p)
{
    bool in = false;
    for (size_t i = 0, n = loop.size(), j = n - 1; i < n; j = i++) {
        const P2& a = loop[i];
        const P2& b = loop[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
            in = !in;
    }
    return in;
}

double orient(P2 a, P2 b, P2 c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }

bool inTriangle(P2 a, P2 b, P2 c, P2 p)
{
    return orient(a, b, p) >= 0 && orient(b, c, p) >= 0 && orient(c, a, p) >= 0;
}

// Joins a hole to the loop round it, by a cut from the hole's rightmost point to a point of the
// loop it can see. Both are counted by their indices into `points`.
void bridgeHole(std::vector<uint32_t>& outer, const std::vector<uint32_t>& hole, const std::vector<P2>& points)
{
    size_t start = 0;
    for (size_t i = 1; i < hole.size(); ++i)
        if (points[hole[i]].x > points[hole[start]].x)
            start = i;
    const P2 m = points[hole[start]];
    // The nearest edge to the right.
    double best = std::numeric_limits<double>::max();
    size_t hit = outer.size();
    P2 at{};
    for (size_t i = 0, n = outer.size(); i < n; ++i) {
        const P2 a = points[outer[i]], b = points[outer[(i + 1) % n]];
        if ((a.y <= m.y && b.y >= m.y) || (b.y <= m.y && a.y >= m.y)) {
            if (a.y == b.y)
                continue;
            const double x = a.x + (m.y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (x >= m.x && x - m.x < best) {
                best = x - m.x;
                at = {x, m.y};
                hit = a.x > b.x ? i : (i + 1) % n;
            }
        }
    }
    if (hit == outer.size())
        return;   // (not inside after all: left out)
    // That edge's right end, or a point inside the triangle to it that's nearer the ray.
    size_t join = hit;
    P2 p = points[outer[hit]];
    double bestAngle = std::numeric_limits<double>::max(), bestDist = std::numeric_limits<double>::max();
    const P2 t0 = m.y < p.y ? m : at, t1 = m.y < p.y ? at : m;
    for (size_t i = 0, n = outer.size(); i < n; ++i) {
        const P2 q = points[outer[i]];
        if (i == hit || q.x < m.x || !inTriangle(t0, t1, p, q))
            continue;
        const double angle = std::abs(q.y - m.y) / std::max(q.x - m.x, 1e-12);
        const double dist = (q.x - m.x) * (q.x - m.x) + (q.y - m.y) * (q.y - m.y);
        if (angle < bestAngle || (angle == bestAngle && dist < bestDist)) {
            bestAngle = angle;
            bestDist = dist;
            join = i;
        }
    }
    // outer ... J, M, the hole round to M, J, ... outer
    std::vector<uint32_t> merged;
    merged.reserve(outer.size() + hole.size() + 2);
    merged.insert(merged.end(), outer.begin(), outer.begin() + std::ptrdiff_t(join) + 1);
    for (size_t i = 0; i <= hole.size(); ++i)
        merged.push_back(hole[(start + i) % hole.size()]);
    merged.insert(merged.end(), outer.begin() + std::ptrdiff_t(join), outer.end());
    outer.swap(merged);
}

// Ear clipping of one counter-clockwise polygon; triangles as indices into `points`.
void clipEars(std::vector<uint32_t> poly, const std::vector<P2>& points, std::vector<uint32_t>& out)
{
    size_t i = 0;
    const auto clip = [&](size_t at) {
        const size_t n = poly.size();
        out.push_back(poly[(at + n - 1) % n]);
        out.push_back(poly[at]);
        out.push_back(poly[(at + 1) % n]);
        poly.erase(poly.begin() + std::ptrdiff_t(at));
        i = at == 0 ? 0 : at - 1;
    };
    while (poly.size() > 3) {
        const size_t n = poly.size();
        bool clipped = false;
        for (size_t tries = 0; tries < n && !clipped; ++tries, i = (i + 1) % n) {
            const size_t at = i % n;
            const uint32_t ia = poly[(at + n - 1) % n], ib = poly[at], ic = poly[(at + 1) % n];
            const P2 a = points[ia], b = points[ib], c = points[ic];
            if (orient(a, b, c) <= 0)
                continue;
            bool ear = true;
            for (size_t k = 0; k < n; ++k) {
                const uint32_t iq = poly[k];
                if (iq == ia || iq == ib || iq == ic)
                    continue;
                const P2 q = points[iq];
                if ((q.x == a.x && q.y == a.y) || (q.x == b.x && q.y == b.y) || (q.x == c.x && q.y == c.y))
                    continue;   // (a bridge's own twin)
                if (inTriangle(a, b, c, q)) {
                    ear = false;
                    break;
                }
            }
            if (ear) {
                clip(at);
                clipped = true;
                break;
            }
        }
        if (clipped)
            continue;
        // No ear with any area: only then three in a line go, kept as a triangle with none. Taken early they'd leave the
        // point in the middle joined to one side of the outline only, and a cap that doesn't meet what it closes.
        double flattest = 1e300;
        size_t best = n;
        for (size_t k = 0; k < n; ++k) {
            const double area = std::abs(orient(points[poly[(k + n - 1) % n]], points[poly[k]], points[poly[(k + 1) % n]]));
            if (area < flattest) {
                flattest = area;
                best = k;
            }
        }
        if (best == n)
            break;
        clip(best);
    }
    if (poly.size() == 3 && orient(points[poly[0]], points[poly[1]], points[poly[2]]) >= 0)
        out.insert(out.end(), poly.begin(), poly.end());
}

using Key = std::tuple<int64_t, int64_t, int64_t>;

} // namespace

SliceResult sliceMesh(const MeshData& mesh, const std::array<double, 3>& point, const std::array<double, 3>& normal, bool finish)
{
    SliceResult result;
    const P3 o{point[0], point[1], point[2]};
    const P3 n = unit({normal[0], normal[1], normal[2]});
    // The box first: most bodies aren't touched at all.
    {
        double lo = std::numeric_limits<double>::max(), hi = -lo;
        for (int ix = 0; ix < 2; ++ix)
            for (int iy = 0; iy < 2; ++iy)
                for (int iz = 0; iz < 2; ++iz) {
                    const P3 c{ix ? mesh.boundsMax[0] : mesh.boundsMin[0], iy ? mesh.boundsMax[1] : mesh.boundsMin[1],
                               iz ? mesh.boundsMax[2] : mesh.boundsMin[2]};
                    const double d = dot3(sub(c, o), n);
                    lo = std::min(lo, d);
                    hi = std::max(hi, d);
                }
        if (hi <= 0)
            return result;
        if (lo > 0) {
            result.state = SliceResult::State::Removed;
            return result;
        }
    }

    const P3 size{mesh.boundsMax[0] - mesh.boundsMin[0], mesh.boundsMax[1] - mesh.boundsMin[1], mesh.boundsMax[2] - mesh.boundsMin[2]};
    const double diag = std::max(std::sqrt(dot3(size, size)), 1e-9);
    // A point on the plane counts as just on the kept side, so every triangle crossed has two
    // crossings and the cut's outlines close.
    const double eps = diag * 1e-7;
    auto distance = [&](float x, float y, float z) {
        const double d = (double(x) - o.x) * n.x + (double(y) - o.y) * n.y + (double(z) - o.z) * n.z;
        return std::abs(d) < eps ? -eps : d;
    };

    std::vector<double> dist(mesh.vertices.size());
    bool anyKept = false, anyCut = false;
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const auto& v = mesh.vertices[i];
        dist[i] = distance(v.px, v.py, v.pz);
        (dist[i] > 0 ? anyCut : anyKept) = true;
    }
    if (!anyCut)
        return result;
    if (!anyKept) {
        result.state = SliceResult::State::Removed;
        return result;
    }

    auto kept = std::make_shared<MeshData>();
    kept->vertices = mesh.vertices;
    kept->indices.reserve(mesh.indices.size());
    kept->faces.reserve(mesh.faces.size());
    kept->deflection = mesh.deflection;

    // The cut's segments.
    std::vector<std::array<float, 6>> segments;
    auto newVertex = [&](const Crossing& c) {
        kept->vertices.push_back({c.p[0], c.p[1], c.p[2], c.n[0], c.n[1], c.n[2]});
        return uint32_t(kept->vertices.size() - 1);
    };
    for (const MeshData::FaceRange& face : mesh.faces) {
        MeshData::FaceRange out = face;
        out.firstIndex = uint32_t(kept->indices.size());
        for (uint32_t t = face.firstIndex; t + 2 < face.firstIndex + face.indexCount; t += 3) {
            const uint32_t ids[3] = {mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2]};
            const double d[3] = {dist[ids[0]], dist[ids[1]], dist[ids[2]]};
            const int above = int(d[0] > 0) + int(d[1] > 0) + int(d[2] > 0);
            if (above == 0) {
                kept->indices.insert(kept->indices.end(), ids, ids + 3);
                continue;
            }
            if (above == 3)
                continue;
            // The odd one out: alone on its side.
            const bool loneAbove = above == 1;
            int lone = 0;
            for (int i = 0; i < 3; ++i)
                if ((d[i] > 0) == loneAbove)
                    lone = i;
            const int a = lone, b = (lone + 1) % 3, c = (lone + 2) % 3;
            const Crossing ab = crossingOf(mesh.vertices[ids[a]], d[a], mesh.vertices[ids[b]], d[b]);
            const Crossing ca = crossingOf(mesh.vertices[ids[c]], d[c], mesh.vertices[ids[a]], d[a]);
            const uint32_t vab = newVertex(ab), vca = newVertex(ca);
            if (loneAbove) {   // kept: the quad b, c, ca, ab
                for (uint32_t x : {ids[b], ids[c], vca, ids[b], vca, vab})
                    kept->indices.push_back(x);
            } else {           // kept: the corner a, ab, ca
                for (uint32_t x : {ids[a], vab, vca})
                    kept->indices.push_back(x);
            }
            segments.push_back({ab.p[0], ab.p[1], ab.p[2], ca.p[0], ca.p[1], ca.p[2]});
        }
        out.indexCount = uint32_t(kept->indices.size()) - out.firstIndex;
        kept->faces.push_back(out);
    }

    // The edges, cut too.
    kept->edgeLines.reserve(mesh.edgeLines.size());
    kept->edges.reserve(mesh.edges.size());
    for (const MeshData::EdgeRange& edge : mesh.edges) {
        MeshData::EdgeRange out = edge;
        out.firstSegment = uint32_t(kept->edgeLines.size() / 6);
        for (uint32_t s = edge.firstSegment; s < edge.firstSegment + edge.segmentCount; ++s) {
            const float* p = &mesh.edgeLines[size_t(s) * 6];
            const double d0 = distance(p[0], p[1], p[2]), d1 = distance(p[3], p[4], p[5]);
            if (d0 > 0 && d1 > 0)
                continue;
            float q[6] = {p[0], p[1], p[2], p[3], p[4], p[5]};
            if (d0 > 0 || d1 > 0) {
                const double t = d0 / (d0 - d1);
                const float x = float(p[0] + (p[3] - p[0]) * t), y = float(p[1] + (p[4] - p[1]) * t), z = float(p[2] + (p[5] - p[2]) * t);
                const int at = d0 > 0 ? 0 : 3;
                q[at] = x;
                q[at + 1] = y;
                q[at + 2] = z;
            }
            kept->edgeLines.insert(kept->edgeLines.end(), q, q + 6);
        }
        out.segmentCount = uint32_t(kept->edgeLines.size() / 6) - out.firstSegment;
        kept->edges.push_back(out);
    }

    // The outlines of curved faces: those wholly kept.
    kept->silhouettes.reserve(mesh.silhouettes.size());
    for (const MeshData::SilCluster& c : mesh.silClusters) {
        MeshData::SilCluster out = c;
        out.first = uint32_t(kept->silhouettes.size() / 12);
        for (uint32_t s = c.first; s < c.first + c.count; ++s) {
            const float* p = &mesh.silhouettes[size_t(s) * 12];
            if (distance(p[0], p[1], p[2]) <= 0 && distance(p[3], p[4], p[5]) <= 0)
                kept->silhouettes.insert(kept->silhouettes.end(), p, p + 12);
        }
        out.count = uint32_t(kept->silhouettes.size() / 12) - out.first;
        if (out.count > 0)
            kept->silClusters.push_back(out);
    }

    // Only the vertices still used (the bounds count them all).
    {
        std::vector<uint32_t> remap(kept->vertices.size(), ~0u);
        std::vector<MeshData::Vertex> used;
        used.reserve(kept->vertices.size());
        for (uint32_t& i : kept->indices) {
            if (remap[i] == ~0u) {
                remap[i] = uint32_t(used.size());
                used.push_back(kept->vertices[i]);
            }
            i = remap[i];
        }
        kept->vertices = std::move(used);
    }
    kept->computeBounds();
    if (finish) {
        kept->buildSilhouetteGroups();
        kept->buildPickData();
    }
    result.state = SliceResult::State::Cut;
    result.kept = kept;

    // ---- The cap: the segments chained into closed loops, nested, triangulated.
    const double grid = std::max(diag * 1e-6, 1e-5);
    auto keyOf = [&](const float* p) {
        return Key{std::llround(p[0] / grid), std::llround(p[1] / grid), std::llround(p[2] / grid)};
    };
    std::map<Key, std::vector<std::pair<uint32_t, bool>>> ends;   // segment, its far end is the other one
    for (uint32_t s = 0; s < segments.size(); ++s) {
        ends[keyOf(&segments[s][0])].push_back({s, true});
        ends[keyOf(&segments[s][3])].push_back({s, false});
    }
    std::vector<char> used(segments.size(), 0);
    // A frame in the plane.
    const P3 refAxis = std::abs(n.x) < 0.7 ? P3{1, 0, 0} : P3{0, 1, 0};
    const P3 u = unit(cross3(refAxis, n)), v = cross3(n, u);
    std::vector<std::vector<P2>> loops;
    std::vector<std::vector<std::array<float, 3>>> loops3;
    for (uint32_t first = 0; first < segments.size(); ++first) {
        if (used[first])
            continue;
        used[first] = 1;
        std::vector<std::array<float, 3>> chain;
        chain.push_back({segments[first][0], segments[first][1], segments[first][2]});
        const float* tip = &segments[first][3];
        const Key start = keyOf(&segments[first][0]);
        bool closed = false;
        for (size_t guard = 0; guard <= segments.size(); ++guard) {
            const Key k = keyOf(tip);
            if (k == start) {
                closed = true;
                break;
            }
            chain.push_back({tip[0], tip[1], tip[2]});
            const float* next = nullptr;
            for (const auto& [s, nearEnd] : ends[k]) {
                if (used[s])
                    continue;
                used[s] = 1;
                next = nearEnd ? &segments[s][3] : &segments[s][0];
                break;
            }
            if (!next)
                break;
            tip = next;
        }
        if (!closed || chain.size() < 3)
            continue;   // (the mesh doesn't close here: no cap for this piece)
        std::vector<P2> loop;
        loop.reserve(chain.size());
        for (const auto& p : chain) {
            const P3 r = sub({p[0], p[1], p[2]}, o);
            loop.push_back({dot3(r, u), dot3(r, v)});
        }
        loops.push_back(std::move(loop));
        loops3.push_back(std::move(chain));
    }
    if (loops.empty())
        return result;

    // Every point of every loop, in one list; a loop by its indices, outers anticlockwise (as
    // u x v = n sees them) and holes clockwise.
    auto cap = std::make_shared<MeshData>();
    std::vector<P2> points;
    std::vector<std::vector<uint32_t>> rings(loops.size());
    std::vector<int> depth(loops.size(), 0);
    for (size_t i = 0; i < loops.size(); ++i)
        for (size_t j = 0; j < loops.size(); ++j)
            if (i != j && inside(loops[j], loops[i][0]))
                ++depth[i];
    for (size_t i = 0; i < loops.size(); ++i) {
        const bool ccw = signedArea(loops[i]) > 0;
        const bool outer = depth[i] % 2 == 0;
        std::vector<uint32_t>& ring = rings[i];
        for (size_t k = 0; k < loops[i].size(); ++k) {
            const size_t at = ccw == outer ? k : loops[i].size() - 1 - k;
            ring.push_back(uint32_t(points.size()));
            points.push_back(loops[i][at]);
            const auto& p = loops3[i][at];
            cap->vertices.push_back({p[0], p[1], p[2], float(n.x), float(n.y), float(n.z)});
        }
    }
    // Each hole to the outer it's directly inside, rightmost hole first.
    std::vector<size_t> order(loops.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    auto maxX = [&](size_t i) {
        double x = -std::numeric_limits<double>::max();
        for (const P2& p : loops[i])
            x = std::max(x, p.x);
        return x;
    };
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return maxX(a) > maxX(b); });
    for (size_t i = 0; i < loops.size(); ++i) {
        if (depth[i] % 2 != 0)
            continue;
        std::vector<uint32_t> poly = rings[i];
        for (size_t h : order)
            if (depth[h] == depth[i] + 1 && inside(loops[i], loops[h][0]))
                bridgeHole(poly, rings[h], points);
        clipEars(std::move(poly), points, cap->indices);
    }
    MeshData::FaceRange face{};
    face.firstIndex = 0;
    face.indexCount = uint32_t(cap->indices.size());
    cap->faces.push_back(face);
    // Its outline.
    MeshData::EdgeRange edge{};
    for (const auto& chain : loops3)
        for (size_t k = 0; k < chain.size(); ++k) {
            const auto& a = chain[k];
            const auto& b = chain[(k + 1) % chain.size()];
            cap->edgeLines.insert(cap->edgeLines.end(), {a[0], a[1], a[2], b[0], b[1], b[2]});
        }
    edge.segmentCount = uint32_t(cap->edgeLines.size() / 6);
    cap->edges.push_back(edge);
    cap->computeBounds();
    cap->buildSilhouetteGroups();
    cap->buildPickData();
    result.cap = cap;
    return result;
}

// ---- Several planes ------------------------------------------------------------------------------

namespace {

using Cap = std::pair<int, std::shared_ptr<const MeshData>>;
struct Node {
    uint32_t cell = 0;
    std::shared_ptr<const MeshData> piece;
    std::vector<Cap> caps;
};

// A node's two sides of plane i: want[0] the side away from its normal (bit i clear), want[1] the other.
void splitNode(const Node& node, int i, const SlicePlane& p, const bool want[2], std::vector<Node>& out)
{
    const uint32_t bit = 1u << i;
    const SliceResult minus = sliceMesh(*node.piece, p.point, p.normal, false);
    if (minus.state == SliceResult::State::Whole) {
        if (want[0])
            out.push_back(node);
        return;
    }
    if (minus.state == SliceResult::State::Removed) {
        if (want[1]) {
            Node n = node;
            n.cell |= bit;
            out.push_back(std::move(n));
        }
        return;
    }
    // The piece with its caps closes: the next cap is cut from that (sliceMesh's of the piece alone, while there are none).
    std::shared_ptr<MeshData> closed;
    if (!node.caps.empty()) {
        closed = std::make_shared<MeshData>();
        closed->append(*node.piece);
        for (const Cap& c : node.caps)
            closed->append(*c.second);
        closed->computeBounds();
    }
    for (int side = 0; side < 2; ++side) {
        if (!want[side])
            continue;
        const std::array<double, 3> normal = side == 0 ? p.normal : std::array<double, 3>{-p.normal[0], -p.normal[1], -p.normal[2]};
        const SliceResult s = side == 0 ? minus : sliceMesh(*node.piece, p.point, normal, false);
        if (s.state == SliceResult::State::Removed)
            continue;
        Node n;
        n.cell = side == 0 ? node.cell : node.cell | bit;
        if (s.state == SliceResult::State::Whole) {
            n.piece = node.piece;
            n.caps = node.caps;
            out.push_back(std::move(n));
            continue;
        }
        n.piece = s.kept;
        for (const Cap& c : node.caps) {
            const SliceResult sc = sliceMesh(*c.second, p.point, normal);
            if (sc.state == SliceResult::State::Whole)
                n.caps.push_back(c);
            else if (sc.state == SliceResult::State::Cut)
                n.caps.push_back({c.first, sc.kept});
        }
        std::shared_ptr<const MeshData> cap = s.cap;
        if (closed)
            cap = sliceMesh(*closed, p.point, normal, false).cap;
        if (cap)
            n.caps.push_back({i, cap});
        out.push_back(std::move(n));
    }
}

// The pieces as one mesh numbered as `source` (face k of each in face k), with the source's outlines of curved faces whose
// ends are both kept.
std::shared_ptr<const MeshData> mergePieces(const MeshData& source, const std::vector<const MeshData*>& pieces,
                                            const std::function<bool(const float*)>& keptAt)
{
    auto out = std::make_shared<MeshData>();
    out->deflection = source.deflection;
    std::vector<uint32_t> base;
    size_t nv = 0, ni = 0, ne = 0;
    for (const MeshData* m : pieces) {
        nv += m->vertices.size();
        ni += m->indices.size();
        ne += m->edgeLines.size();
    }
    out->vertices.reserve(nv);
    out->indices.reserve(ni);
    out->edgeLines.reserve(ne);
    for (const MeshData* m : pieces) {
        base.push_back(uint32_t(out->vertices.size()));
        out->vertices.insert(out->vertices.end(), m->vertices.begin(), m->vertices.end());
    }
    out->faces.reserve(source.faces.size());
    for (size_t k = 0; k < source.faces.size(); ++k) {
        MeshData::FaceRange f = source.faces[k];
        f.firstIndex = uint32_t(out->indices.size());
        for (size_t j = 0; j < pieces.size(); ++j) {
            if (k >= pieces[j]->faces.size())
                continue;
            const MeshData::FaceRange& g = pieces[j]->faces[k];
            for (uint32_t t = g.firstIndex; t < g.firstIndex + g.indexCount; ++t)
                out->indices.push_back(base[j] + pieces[j]->indices[t]);
        }
        f.indexCount = uint32_t(out->indices.size()) - f.firstIndex;
        out->faces.push_back(f);
    }
    out->edges.reserve(source.edges.size());
    for (size_t k = 0; k < source.edges.size(); ++k) {
        MeshData::EdgeRange e = source.edges[k];
        e.firstSegment = uint32_t(out->edgeLines.size() / 6);
        for (const MeshData* m : pieces) {
            if (k >= m->edges.size())
                continue;
            const MeshData::EdgeRange& g = m->edges[k];
            out->edgeLines.insert(out->edgeLines.end(), m->edgeLines.begin() + std::ptrdiff_t(g.firstSegment) * 6,
                                  m->edgeLines.begin() + std::ptrdiff_t(g.firstSegment + g.segmentCount) * 6);
        }
        e.segmentCount = uint32_t(out->edgeLines.size() / 6) - e.firstSegment;
        out->edges.push_back(e);
    }
    for (const MeshData::SilCluster& c : source.silClusters) {
        MeshData::SilCluster o = c;
        o.first = uint32_t(out->silhouettes.size() / 12);
        for (uint32_t s = c.first; s < c.first + c.count; ++s) {
            const float* q = &source.silhouettes[size_t(s) * 12];
            if (keptAt(q) && keptAt(q + 3))
                out->silhouettes.insert(out->silhouettes.end(), q, q + 12);
        }
        o.count = uint32_t(out->silhouettes.size() / 12) - o.first;
        if (o.count > 0)
            out->silClusters.push_back(o);
    }
    out->computeBounds();
    out->buildSilhouetteGroups();
    out->buildPickData();
    return out;
}

} // namespace

std::vector<CellPiece> sliceCells(const MeshData& mesh, const std::vector<SlicePlane>& planes)
{
    std::vector<CellPiece> out;
    if (mesh.empty() || planes.size() > kMaxSlicePlanes)
        return out;
    // (The mesh isn't ours to hold: copied only if it's handed on whole.)
    std::vector<Node> level{Node{0, std::shared_ptr<const MeshData>(&mesh, [](const MeshData*) {}), {}}};
    const bool want[2] = {true, true};
    for (size_t i = 0; i < planes.size(); ++i) {
        std::vector<Node> next;
        for (const Node& n : level)
            splitNode(n, int(i), planes[i], want, next);
        level = std::move(next);
    }
    for (Node& n : level) {
        CellPiece c;
        c.cell = n.cell;
        c.piece = n.piece.get() == &mesh ? std::make_shared<MeshData>(mesh) : n.piece;
        c.caps = std::move(n.caps);
        out.push_back(std::move(c));
    }
    return out;
}

SectionMesh sectionMesh(const MeshData& mesh, const std::vector<SlicePlane>& planes, const std::vector<char>& kept)
{
    SectionMesh out;
    const size_t n = planes.size();
    if (n == 0 || n > kMaxSlicePlanes || kept.size() != (size_t(1) << n) || mesh.empty())
        return out;
    // any[d][prefix] / all[d][prefix]: some / every cell whose first d signs are the prefix's is kept.
    std::vector<std::vector<char>> any(n + 1), all(n + 1);
    any[n] = kept;
    all[n] = kept;
    for (size_t d = n; d-- > 0;) {
        any[d].resize(size_t(1) << d);
        all[d].resize(size_t(1) << d);
        for (size_t p = 0; p < any[d].size(); ++p) {
            any[d][p] = any[d + 1][p] || any[d + 1][p | (size_t(1) << d)];
            all[d][p] = all[d + 1][p] && all[d + 1][p | (size_t(1) << d)];
        }
    }
    if (!any[0][0]) {
        out.state = SliceResult::State::Removed;
        return out;
    }
    if (all[0][0])
        return out;
    const auto source = std::shared_ptr<const MeshData>(&mesh, [](const MeshData*) {});
    std::vector<std::pair<Node, size_t>> leaves;   // a node and the depth it stopped at
    std::vector<std::pair<Node, size_t>> todo;
    todo.push_back({Node{0, source, {}}, 0});
    while (!todo.empty()) {
        auto [node, d] = std::move(todo.back());
        todo.pop_back();
        if (!any[d][node.cell])
            continue;
        bool settled = d == n;
        if (!settled && all[d][node.cell]) {
            // Everything under it kept: only its caps could still change further down (each shown where the cell beyond it
            // is removed); settled when each is the same all along.
            settled = true;
            for (const Cap& c : node.caps) {
                const uint32_t beyond = node.cell ^ (1u << c.first);
                if (any[d][beyond] && !all[d][beyond])
                    settled = false;
            }
        }
        if (settled) {
            leaves.push_back({std::move(node), d});
            continue;
        }
        const bool want[2] = {bool(any[d + 1][node.cell]), bool(any[d + 1][node.cell | (1u << d)])};
        std::vector<Node> next;
        splitNode(node, int(d), planes[d], want, next);
        for (Node& c : next)
            todo.push_back({std::move(c), d + 1});
    }
    if (leaves.empty()) {
        out.state = SliceResult::State::Removed;
        return out;
    }
    if (leaves.size() == 1 && leaves[0].first.piece.get() == &mesh)
        return out;   // (the planes cut through none of what's kept)
    std::vector<const MeshData*> pieces;
    for (const auto& [node, d] : leaves) {
        pieces.push_back(node.piece.get());
        for (const Cap& c : node.caps)
            if (!any[d][node.cell ^ (1u << c.first)])
                out.caps.push_back(c.second);
    }
    out.state = SliceResult::State::Cut;
    if (leaves.size() == 1) {
        // One piece, made here and held nowhere else: finished as sliceMesh would have.
        auto* piece = const_cast<MeshData*>(leaves[0].first.piece.get());
        piece->buildSilhouetteGroups();
        piece->buildPickData();
        out.kept = leaves[0].first.piece;
        return out;
    }
    const P3 size{mesh.boundsMax[0] - mesh.boundsMin[0], mesh.boundsMax[1] - mesh.boundsMin[1], mesh.boundsMax[2] - mesh.boundsMin[2]};
    const double eps = std::max(std::sqrt(dot3(size, size)), 1e-9) * 1e-7;
    std::vector<P3> normals;
    for (const SlicePlane& p : planes)
        normals.push_back(unit({p.normal[0], p.normal[1], p.normal[2]}));
    const auto keptAt = [&](const float* q) {
        uint32_t cell = 0;
        for (size_t i = 0; i < n; ++i)
            if (dot3(sub({q[0], q[1], q[2]}, {planes[i].point[0], planes[i].point[1], planes[i].point[2]}), normals[i]) > eps)
                cell |= 1u << i;
        return bool(kept[cell]);
    };
    out.kept = mergePieces(mesh, pieces, keptAt);
    return out;
}

double meshVolume(const MeshData& m, std::array<double, 3>* moment)
{
    double v = 0, mx = 0, my = 0, mz = 0;
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const auto& a = m.vertices[m.indices[t]];
        const auto& b = m.vertices[m.indices[t + 1]];
        const auto& c = m.vertices[m.indices[t + 2]];
        const P3 pa{a.px, a.py, a.pz}, pb{b.px, b.py, b.pz}, pc{c.px, c.py, c.pz};
        const double dv = dot3(pa, cross3(pb, pc)) / 6.0;
        v += dv;
        mx += dv * (pa.x + pb.x + pc.x) / 4;
        my += dv * (pa.y + pb.y + pc.y) / 4;
        mz += dv * (pa.z + pb.z + pc.z) / 4;
    }
    if (moment)
        *moment = {mx, my, mz};
    return v;
}

} // namespace cc::kernel
