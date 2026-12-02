#include "cc/kernel/DemoParts.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/Pick.h"
#include "cc/render/Scene.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <memory>
#include <random>

using namespace cc::kernel;
using Catch::Approx;

namespace {

std::shared_ptr<MeshData> bracketMesh()
{
    static std::shared_ptr<MeshData> m = [] {
        auto mesh = std::make_shared<MeshData>(tessellate(makeDemoBracket()));
        mesh->buildPickData();
        return mesh;
    }();
    return m;
}

Ray down(float x, float y) { return {{x, y, 100.f}, {0.f, 0.f, -1.f}}; }

// Every triangle, no BVH: the reference.
TriangleHit bruteForce(const MeshData& m, const Ray& r)
{
    TriangleHit best;
    for (uint32_t t = 0; t < m.triangleCount(); ++t) {
        auto v = [&](int k) { const auto& p = m.vertices[m.indices[t * 3 + k]]; return Vec3{p.px, p.py, p.pz}; };
        const Vec3 e1 = v(1) - v(0), e2 = v(2) - v(0), pv = cross(r.dir, e2);
        const float det = dot(e1, pv);
        if (std::abs(det) < 1e-12f) continue;
        const Vec3 tv = r.origin - v(0);
        const float u = dot(tv, pv) / det;
        if (u < 0 || u > 1) continue;
        const Vec3 qv = cross(tv, e1);
        const float w = dot(r.dir, qv) / det;
        if (w < 0 || u + w > 1) continue;
        const float tt = dot(e2, qv) / det;
        if (tt > 0 && tt < best.t) { best.t = tt; best.triangle = t; }
    }
    return best;
}

} // namespace

TEST_CASE("raycast hits the right face of the bracket")
{
    const auto m = bracketMesh();
    const auto top = raycast(*m, down(-30.f, 0.f));        // plate top, z = 10
    REQUIRE(top.hit());
    CHECK(top.t == Approx(90.f).margin(1e-3));
    const int face = m->faceOfTriangle(top.triangle);
    CHECK(face >= 0);

    const auto boss = raycast(*m, down(10.f, 0.f));         // boss top at z = 30 (outside the R7 bore)
    REQUIRE(boss.hit());
    CHECK(boss.t == Approx(70.f).margin(1e-3));
    CHECK(m->faceOfTriangle(boss.triangle) != face);

    CHECK_FALSE(raycast(*m, down(0.f, 0.f)).hit());         // straight down the bore
    CHECK_FALSE(raycast(*m, down(30.5f, 15.5f)).hit());     // down a mounting hole
    CHECK_FALSE(raycast(*m, down(60.f, 0.f)).hit());        // beside the part
}

TEST_CASE("BVH raycasts agree with brute force")
{
    const auto m = bracketMesh();
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.f, 1.f);
    int hits = 0;
    for (int i = 0; i < 2000; ++i) {
        Vec3 o{u(rng) * 80, u(rng) * 80, u(rng) * 80};
        Vec3 target{u(rng) * 40, u(rng) * 25, 5 + u(rng) * 15};
        Vec3 d = target - o;
        d = d * (1.f / length(d));
        const Ray r{o, d};
        const auto a = raycast(*m, r);
        const auto b = bruteForce(*m, r);
        REQUIRE(a.hit() == b.hit());
        if (a.hit()) {
            ++hits;
            CHECK(a.t == Approx(b.t).margin(1e-3));
        }
    }
    CHECK(hits > 500);
}

TEST_CASE("ray to segment distance")
{
    float t, s;
    const Ray r{{0, 0, 0}, {1, 0, 0}};
    CHECK(raySegmentDistance(r, {5, 2, -1}, {5, 2, 1}, t, s) == Approx(2.f));
    CHECK(t == Approx(5.f));
    CHECK(s == Approx(0.5f));
    // Behind the ray's start: the distance is to the origin.
    CHECK(raySegmentDistance(r, {-5, 3, 0}, {-5, 4, 0}, t, s) == Approx(std::sqrt(25.f + 9.f)));
    CHECK(t == Approx(0.f));
    // Parallel.
    CHECK(raySegmentDistance(r, {1, 1, 0}, {3, 1, 0}, t, s) == Approx(1.f));
}

TEST_CASE("edges are picked within the tolerance, the nearest one first")
{
    const auto m = bracketMesh();
    // The plate's top outline at x = 40 (between the corner fillets), seen from above.
    auto near = nearestSegment(*m, down(40.3f, 0.f), 0.5f, 0.f);
    REQUIRE(near);
    CHECK(near->distance == Approx(0.3f).margin(1e-3));
    const int edge = m->edgeOfSegment(near->segment);
    REQUIRE(edge >= 0);
    CHECK(m->edges[size_t(edge)].segmentCount >= 1);
    CHECK_FALSE(nearestSegment(*m, down(42.f, 0.f), 0.5f, 0.f));
    // A radius growing with distance (perspective) reaches it from further away.
    CHECK(nearestSegment(*m, down(42.f, 0.f), 0.f, 0.03f));
}

TEST_CASE("scene picking and window / crossing selection through a camera")
{
    using namespace cc::render;
    Scene scene;
    SceneObject a, b;
    a.id = "a";
    a.mesh = bracketMesh();
    b.id = "b";
    b.mesh = bracketMesh();
    b.transform.translate(200.f, 0.f, 0.f);
    scene.setObjects({a, b});

    Camera cam;
    cam.setViewport({1000, 800});
    cam.setStandardView(-90.f, 89.9f);   // looking straight down
    const auto box = scene.bounds();
    cam.fit({box.lo.x, box.lo.y, box.lo.z}, {box.hi.x, box.hi.y, box.hi.z});

    // Plate top of object a, away from edges.
    QPointF px;
    REQUIRE(cam.project({-30.f, 0.f, 10.f}, px));
    PickResult r = scene.pick(cam, px, 5.f, {});
    REQUIRE(r.hit());
    CHECK(r.item.object == "a");
    CHECK(r.item.kind == PickKind::Face);
    CHECK(r.point.z() == Approx(10.f).margin(0.05));

    // Faces off, bodies on: the body.
    SelectionFilter bodiesOnly{true, false, false};
    CHECK(scene.pick(cam, px, 5.f, bodiesOnly).item.kind == PickKind::Body);

    // On the plate's outer edge of object b: the edge wins over the face.
    REQUIRE(cam.project({240.f, 0.f, 10.f}, px));
    r = scene.pick(cam, px, 5.f, {});
    CHECK(r.item.object == "b");
    CHECK(r.item.kind == PickKind::Edge);

    // Window around object a only: a. Window around both: both.
    QPointF lo, hi;
    REQUIRE(cam.project({-45.f, -30.f, 0.f}, lo));
    REQUIRE(cam.project({45.f, 30.f, 0.f}, hi));
    auto sel = scene.boxSelect(cam, QRectF(lo, hi), false, {});
    REQUIRE(sel.size() == 1);
    CHECK(sel[0].object == "a");
    CHECK(sel[0].kind == PickKind::Body);
    QPointF far;
    REQUIRE(cam.project({245.f, 30.f, 0.f}, far));
    CHECK(scene.boxSelect(cam, QRectF(lo, far), false, {}).size() == 2);

    // A small box on a's plate: window selects nothing, crossing selects a.
    QPointF c0, c1;
    REQUIRE(cam.project({-32.f, -2.f, 10.f}, c0));
    REQUIRE(cam.project({-28.f, 2.f, 10.f}, c1));
    CHECK(scene.boxSelect(cam, QRectF(c0, c1), false, {}).empty());
    sel = scene.boxSelect(cam, QRectF(c0, c1), true, {});
    REQUIRE(sel.size() == 1);
    CHECK(sel[0].object == "a");

    // Faces filter: box selection goes through the part (as in Fusion): seen from above, the
    // box touches the plate's top and bottom faces.
    sel = scene.boxSelect(cam, QRectF(c0, c1), true, SelectionFilter{false, true, false});
    REQUIRE(sel.size() == 2);
    for (const auto& s : sel) {
        CHECK(s.kind == PickKind::Face);
        CHECK(s.object == "a");
    }

    // Moving an object moves where it is picked; nothing else changes.
    QMatrix4x4 moved;
    moved.translate(0.f, 300.f, 0.f);
    scene.setTransform(0, moved);
    REQUIRE(cam.project({-30.f, 0.f, 10.f}, px));
    r = scene.pick(cam, px, 5.f, {});
    CHECK((!r.hit() || r.item.object != "a"));
}
