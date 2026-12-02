#pragma once

// CPU picking: bounding volume hierarchies over a mesh's triangles and edge segments.
// Queries take microseconds, need no GPU round trip, and work the same for hover, click,
// window/crossing selection and scripts.

#include "cc/kernel/Mesh.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace cc::kernel {

struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3 operator+(Vec3 o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(Vec3 o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    float operator[](int i) const { return i == 0 ? x : i == 1 ? y : z; }
    float& operator[](int i) { return i == 0 ? x : i == 1 ? y : z; }
};
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(Vec3 a) { return std::sqrt(dot(a, a)); }

struct Aabb {
    Vec3 lo{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    Vec3 hi{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
    void add(Vec3 p);
    void add(const Aabb& b);
    Vec3 centre() const { return (lo + hi) * 0.5f; }
    bool empty() const { return lo.x > hi.x; }
    // Slab test; entry/exit distances along the ray (dir need not be normalised).
    bool intersect(Vec3 origin, Vec3 invDir, float tMax, float& tEnter) const;
};

class Bvh {
public:
    struct Node {
        Aabb box;
        uint32_t first = 0;   // leaf: first index into prims; inner: index of the left child (right = left + 1)
        uint32_t count = 0;   // > 0: leaf with `count` prims
    };
    void build(const std::vector<Aabb>& primBoxes, uint32_t leafSize = 4);
    bool empty() const { return nodes.empty(); }

    std::vector<Node> nodes;
    std::vector<uint32_t> prims;
};

struct MeshPickData {
    Bvh triangles;
    Bvh segments;
};

struct Ray {
    Vec3 origin;
    Vec3 dir;   // normalised
};

struct TriangleHit {
    float t = std::numeric_limits<float>::infinity();
    uint32_t triangle = ~0u;
    bool hit() const { return triangle != ~0u; }
};

// The closest triangle the ray hits before tMax (both sides of a triangle count).
TriangleHit raycast(const MeshData& mesh, const Ray& ray, float tMax = std::numeric_limits<float>::infinity());

struct SegmentHit {
    float t = 0;        // along the ray, to the closest point
    float distance = 0; // between the ray and the segment there
    uint32_t segment = ~0u;
};

// The edge segment closest to the ray (relative to the allowed radius), among those whose
// distance from the ray is within radius(t) = r0 + k * t and that lie before tMax.
// For a pixel tolerance: perspective r0 = 0, k = pixels * worldPerPixelPerUnitDepth;
// orthographic r0 = pixels * worldPerPixel, k = 0.
std::optional<SegmentHit> nearestSegment(const MeshData& mesh, const Ray& ray, float r0, float k,
                                         float tMax = std::numeric_limits<float>::infinity());

// Every edge segment within radius(t) = r0 + k * t of the ray (before tMax), each with where on the ray it comes
// closest and how close (unsorted). For listing all that is under the cursor (Select Other, a pick's candidates).
void segmentsNear(const MeshData& mesh, const Ray& ray, float r0, float k, std::vector<SegmentHit>& out,
                  float tMax = std::numeric_limits<float>::infinity());

// Closest points between a ray (t >= 0) and a segment: returns the distance, sets t and s (0..1).
float raySegmentDistance(const Ray& ray, Vec3 a, Vec3 b, float& t, float& s);

} // namespace cc::kernel
