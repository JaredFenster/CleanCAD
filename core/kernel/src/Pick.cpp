#include "cc/kernel/Pick.h"

#include <algorithm>
#include <numeric>

namespace cc::kernel {

// ---- Aabb ------------------------------------------------------------------------------

void Aabb::add(Vec3 p)
{
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
}

void Aabb::add(const Aabb& b)
{
    if (b.empty())
        return;
    add(b.lo);
    add(b.hi);
}

bool Aabb::intersect(Vec3 o, Vec3 inv, float tMax, float& tEnter) const
{
    float t0 = 0.f, t1 = tMax;
    for (int a = 0; a < 3; ++a) {
        float tn = (lo[a] - o[a]) * inv[a];
        float tf = (hi[a] - o[a]) * inv[a];
        if (tn > tf)
            std::swap(tn, tf);
        // NaN (0 * inf, a ray in the slab's plane) must not reject: fmax/fmin skip NaNs.
        t0 = std::fmax(t0, tn);
        t1 = std::fmin(t1, tf);
        if (t0 > t1)
            return false;
    }
    tEnter = t0;
    return true;
}

// ---- Bvh -------------------------------------------------------------------------------

void Bvh::build(const std::vector<Aabb>& boxes, uint32_t leafSize)
{
    nodes.clear();
    prims.resize(boxes.size());
    std::iota(prims.begin(), prims.end(), 0u);
    if (boxes.empty())
        return;
    std::vector<Vec3> centres(boxes.size());
    for (size_t i = 0; i < boxes.size(); ++i)
        centres[i] = boxes[i].centre();

    nodes.reserve(2 * boxes.size() / leafSize + 1);
    nodes.push_back({});
    struct Task {
        uint32_t node, begin, end;
    };
    std::vector<Task> stack{{0, 0, uint32_t(boxes.size())}};
    while (!stack.empty()) {
        const Task task = stack.back();
        stack.pop_back();
        Aabb box, cbox;
        for (uint32_t i = task.begin; i < task.end; ++i) {
            box.add(boxes[prims[i]]);
            cbox.add(centres[prims[i]]);
        }
        nodes[task.node].box = box;
        const uint32_t n = task.end - task.begin;
        const Vec3 ext = cbox.hi - cbox.lo;
        const int axis = ext.x >= ext.y && ext.x >= ext.z ? 0 : (ext.y >= ext.z ? 1 : 2);
        if (n <= leafSize || ext[axis] <= 0.f) {
            nodes[task.node].first = task.begin;
            nodes[task.node].count = n;
            continue;
        }
        // Median split along the longest axis of the centres.
        const uint32_t mid = task.begin + n / 2;
        std::nth_element(prims.begin() + task.begin, prims.begin() + mid, prims.begin() + task.end,
                         [&](uint32_t a, uint32_t b) { return centres[a][axis] < centres[b][axis]; });
        const uint32_t left = uint32_t(nodes.size());
        nodes.push_back({});
        nodes.push_back({});
        nodes[task.node].first = left;
        nodes[task.node].count = 0;
        stack.push_back({left, task.begin, mid});
        stack.push_back({left + 1, mid, task.end});
    }
}

// ---- Mesh pick data --------------------------------------------------------------------

namespace {

Vec3 vertex(const MeshData& m, uint32_t i)
{
    const auto& v = m.vertices[i];
    return {v.px, v.py, v.pz};
}

Vec3 segPoint(const MeshData& m, uint32_t seg, int end)
{
    const float* p = &m.edgeLines[size_t(seg) * 6 + size_t(end) * 3];
    return {p[0], p[1], p[2]};
}

Vec3 inverse(Vec3 d)
{
    return {1.f / d.x, 1.f / d.y, 1.f / d.z};   // +-inf for zero components is what the slab test wants
}

} // namespace

void MeshData::buildPickData()
{
    auto p = std::make_shared<MeshPickData>();
    std::vector<Aabb> boxes(triangleCount());
    for (size_t t = 0; t < boxes.size(); ++t)
        for (int k = 0; k < 3; ++k)
            boxes[t].add(vertex(*this, indices[t * 3 + size_t(k)]));
    p->triangles.build(boxes);
    boxes.assign(edgeSegmentCount(), Aabb{});
    for (size_t s = 0; s < boxes.size(); ++s) {
        boxes[s].add(segPoint(*this, uint32_t(s), 0));
        boxes[s].add(segPoint(*this, uint32_t(s), 1));
    }
    p->segments.build(boxes);
    pick = std::move(p);
}

int MeshData::faceOfTriangle(uint32_t triangle) const
{
    const uint32_t index = triangle * 3;
    auto it = std::upper_bound(faces.begin(), faces.end(), index,
                               [](uint32_t v, const FaceRange& f) { return v < f.firstIndex; });
    if (it == faces.begin())
        return -1;
    --it;
    return index < it->firstIndex + it->indexCount ? int(it - faces.begin()) : -1;
}

int MeshData::edgeOfSegment(uint32_t segment) const
{
    auto it = std::upper_bound(edges.begin(), edges.end(), segment,
                               [](uint32_t v, const EdgeRange& e) { return v < e.firstSegment; });
    if (it == edges.begin())
        return -1;
    --it;
    return segment < it->firstSegment + it->segmentCount ? int(it - edges.begin()) : -1;
}

// ---- Queries ---------------------------------------------------------------------------

TriangleHit raycast(const MeshData& mesh, const Ray& ray, float tMax)
{
    TriangleHit best;
    best.t = tMax;
    if (!mesh.pick || mesh.pick->triangles.empty())
        return {};
    const Bvh& bvh = mesh.pick->triangles;
    const Vec3 inv = inverse(ray.dir);
    uint32_t stack[64];
    int sp = 0;
    stack[sp++] = 0;
    while (sp) {
        const Bvh::Node& node = bvh.nodes[stack[--sp]];
        float tEnter;
        if (!node.box.intersect(ray.origin, inv, best.t, tEnter))
            continue;
        if (node.count == 0) {
            if (sp + 2 > 64)
                continue;   // can't happen with a median-split tree of < 2^60 prims
            stack[sp++] = node.first;
            stack[sp++] = node.first + 1;
            continue;
        }
        for (uint32_t i = node.first; i < node.first + node.count; ++i) {
            const uint32_t tri = bvh.prims[i];
            const Vec3 a = vertex(mesh, mesh.indices[size_t(tri) * 3]);
            const Vec3 b = vertex(mesh, mesh.indices[size_t(tri) * 3 + 1]);
            const Vec3 c = vertex(mesh, mesh.indices[size_t(tri) * 3 + 2]);
            // Moller-Trumbore, two-sided.
            const Vec3 e1 = b - a, e2 = c - a;
            const Vec3 pv = cross(ray.dir, e2);
            const float det = dot(e1, pv);
            if (std::abs(det) < 1e-12f)
                continue;
            const float invDet = 1.f / det;
            const Vec3 tv = ray.origin - a;
            // A little over the edge counts: on the line between two triangles, rounding can put a ray outside both, and
            // a click there would find nothing.
            constexpr float kSlop = 1e-4f;
            const float u = dot(tv, pv) * invDet;
            if (u < -kSlop || u > 1.f + kSlop)
                continue;
            const Vec3 qv = cross(tv, e1);
            const float v = dot(ray.dir, qv) * invDet;
            if (v < -kSlop || u + v > 1.f + kSlop)
                continue;
            const float t = dot(e2, qv) * invDet;
            if (t > 0.f && t < best.t) {
                best.t = t;
                best.triangle = tri;
            }
        }
    }
    return best.hit() ? best : TriangleHit{};
}

float raySegmentDistance(const Ray& ray, Vec3 a, Vec3 b, float& t, float& s)
{
    // Closest points between P(t) = o + t*d (t >= 0, |d| = 1) and Q(s) = a + s*e (0 <= s <= 1).
    // With r = o - a, minimise |r + t*d - s*e|^2:
    //   d/dt = 0  ->  t = s*(d.e) - d.r
    //   d/ds = 0  ->  s = (e.r - (d.r)(d.e)) / (e.e - (d.e)^2)
    const Vec3 e = b - a;
    const Vec3 r = ray.origin - a;
    const float de = dot(ray.dir, e);
    const float dr = dot(ray.dir, r);
    const float ee = dot(e, e);
    const float er = dot(e, r);
    if (ee < 1e-20f) {   // degenerate segment: a point
        s = 0.f;
        t = std::max(0.f, -dr);
    } else {
        const float denom = ee - de * de;    // 0 when the ray and segment are parallel
        s = denom > 1e-12f * ee ? std::clamp((er - dr * de) / denom, 0.f, 1.f) : 0.f;
        t = s * de - dr;
        if (t < 0.f) {   // the closest point would be behind the ray's start
            t = 0.f;
            s = std::clamp(er / ee, 0.f, 1.f);
        }
    }
    const Vec3 p = ray.origin + ray.dir * t;
    const Vec3 q = a + e * s;
    return length(p - q);
}

std::optional<SegmentHit> nearestSegment(const MeshData& mesh, const Ray& ray, float r0, float k, float tMax)
{
    if (!mesh.pick || mesh.pick->segments.empty())
        return std::nullopt;
    const Bvh& bvh = mesh.pick->segments;
    const Vec3 inv = inverse(ray.dir);
    std::optional<SegmentHit> best;
    float bestScore = std::numeric_limits<float>::infinity();   // distance / allowed radius
    uint32_t stack[64];
    int sp = 0;
    stack[sp++] = 0;
    while (sp) {
        const Bvh::Node& node = bvh.nodes[stack[--sp]];
        // Grow the box by the largest radius allowed anywhere in it, then a plain slab test.
        float far = 0.f;
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 p{corner & 1 ? node.box.hi.x : node.box.lo.x, corner & 2 ? node.box.hi.y : node.box.lo.y,
                         corner & 4 ? node.box.hi.z : node.box.lo.z};
            far = std::max(far, length(p - ray.origin));
        }
        const float grow = r0 + k * std::min(far, tMax);
        Aabb box = node.box;
        box.lo = box.lo - Vec3{grow, grow, grow};
        box.hi = box.hi + Vec3{grow, grow, grow};
        float tEnter;
        if (!box.intersect(ray.origin, inv, tMax + grow, tEnter))
            continue;
        if (node.count == 0) {
            if (sp + 2 > 64)
                continue;
            stack[sp++] = node.first;
            stack[sp++] = node.first + 1;
            continue;
        }
        for (uint32_t i = node.first; i < node.first + node.count; ++i) {
            const uint32_t seg = bvh.prims[i];
            float t, s;
            const float d = raySegmentDistance(ray, segPoint(mesh, seg, 0), segPoint(mesh, seg, 1), t, s);
            if (t > tMax)
                continue;
            const float allowed = r0 + k * t;
            if (allowed <= 0.f || d > allowed)
                continue;
            const float score = d / allowed;
            if (score < bestScore || (score == bestScore && best && t < best->t)) {
                bestScore = score;
                best = SegmentHit{t, d, seg};
            }
        }
    }
    return best;
}

void segmentsNear(const MeshData& mesh, const Ray& ray, float r0, float k, std::vector<SegmentHit>& out, float tMax)
{
    if (!mesh.pick || mesh.pick->segments.empty())
        return;
    const Bvh& bvh = mesh.pick->segments;
    const Vec3 inv = inverse(ray.dir);
    uint32_t stack[64];
    int sp = 0;
    stack[sp++] = 0;
    while (sp) {
        const Bvh::Node& node = bvh.nodes[stack[--sp]];
        float far = 0.f;
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 p{corner & 1 ? node.box.hi.x : node.box.lo.x, corner & 2 ? node.box.hi.y : node.box.lo.y,
                         corner & 4 ? node.box.hi.z : node.box.lo.z};
            far = std::max(far, length(p - ray.origin));
        }
        const float grow = r0 + k * std::min(far, tMax);
        Aabb box = node.box;
        box.lo = box.lo - Vec3{grow, grow, grow};
        box.hi = box.hi + Vec3{grow, grow, grow};
        float tEnter;
        if (!box.intersect(ray.origin, inv, tMax + grow, tEnter))
            continue;
        if (node.count == 0) {
            if (sp + 2 > 64)
                continue;
            stack[sp++] = node.first;
            stack[sp++] = node.first + 1;
            continue;
        }
        for (uint32_t i = node.first; i < node.first + node.count; ++i) {
            const uint32_t seg = bvh.prims[i];
            float t, s;
            const float d = raySegmentDistance(ray, segPoint(mesh, seg, 0), segPoint(mesh, seg, 1), t, s);
            if (t > tMax)
                continue;
            const float allowed = r0 + k * t;
            if (allowed > 0.f && d <= allowed)
                out.push_back(SegmentHit{t, d, seg});
        }
    }
}

} // namespace cc::kernel
