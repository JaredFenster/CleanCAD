#include "cc/render/Camera.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

using cc::render::Camera;
using Catch::Approx;

namespace {
double rotation(const Camera& a, const Camera& b)
{
    const double trace = QVector3D::dotProduct(a.right(), b.right()) + QVector3D::dotProduct(a.up(), b.up()) +
                         QVector3D::dotProduct(a.forward(), b.forward());
    return std::acos(std::clamp((trace - 1) * .5, -1., 1.)) * 180. / 3.141592653589793;
}
}

TEST_CASE("sketch alignment keeps world Z up and the nearer side of vertical and tilted planes")
{
    for (const QVector3D n0 : {QVector3D(1, 0, 0), QVector3D(0, -1, 0), QVector3D(.2f, -.8f, .3f)})
        for (float yaw : {-135.f, -45.f, 45.f, 135.f})
            for (float pitch : {-65.f, 35.f}) {
                Camera camera;
                camera.setPose({4, 8, 12}, 123, yaw, pitch);
                camera.setRoll(35);
                camera.setProjection(Camera::Projection::Perspective);
                const auto before = camera;
                const QVector3D n = n0.normalized();
                camera.alignToPlane(n, {1, 0, 0});  // arbitrary face axes must not set screen-up
                CHECK(std::abs(QVector3D::dotProduct(camera.forward(), n)) > .99999f);
                CHECK(QVector3D::dotProduct(camera.forward(), before.forward()) >= -1e-5f);
                const QVector3D zUp = (QVector3D(0, 0, 1) - n * n.z()).normalized();
                CHECK(QVector3D::dotProduct(camera.up(), zUp) > .99999f);
                CHECK(camera.target() == before.target());
                CHECK(camera.distance() == before.distance());
                CHECK(camera.projection() == before.projection());
                const auto aligned = camera;
                camera.alignToPlane(n, {0, 1, 0});
                CHECK(rotation(aligned, camera) < .05);
            }
}

TEST_CASE("horizontal sketch alignment chooses a nearby quarter turn rather than a half turn")
{
    for (const QVector3D normal : {QVector3D(0, 0, 1), QVector3D(.002f, -.001f, 1)})
        for (float yaw : {-170.f, -100.f, -45.f, 10.f, 80.f, 135.f})
            for (float pitch : {-80.f, -20.f, 20.f, 80.f}) {
                Camera from;
                from.setStandardView(yaw, pitch);
                const QVector3D n = normal.normalized(), planeUp(0, 1, 0);
                Camera goal = from;
                goal.alignToPlane(n, planeUp);
                CHECK(std::abs(QVector3D::dotProduct(goal.forward(), n)) > .99999f);
                CHECK(QVector3D::dotProduct(goal.forward(), from.forward()) > 0);
                CHECK(rotation(from, goal) < 100.);
                const QVector3D y = (planeUp - n * QVector3D::dotProduct(planeUp, n)).normalized();
                const QVector3D x = QVector3D::crossProduct(y, n).normalized();
                CHECK(std::max(std::abs(QVector3D::dotProduct(goal.up(), y)),
                               std::abs(QVector3D::dotProduct(goal.up(), x))) > .99999f);
                Camera reversed = from;
                reversed.alignToPlane(-n, planeUp);
                CHECK(rotation(goal, reversed) < .05);
                const auto aligned = goal;
                goal.alignToPlane(n, planeUp);
                CHECK(rotation(goal, aligned) < .05);
            }
}

TEST_CASE("sketch camera flights take the short orientation arc across the horizontal pole")
{
    Camera start;
    start.setPose({1, 2, 3}, 100, 175, 30);
    Camera goal = start;
    goal.alignToPlane({.02f, 0, 1}, {0, 1, 0});
    goal.fit({-10, -20, -30}, {10, 20, 30});
    const double full = rotation(start, goal);
    REQUIRE(full < 90);
    for (int i = 0; i <= 10; ++i) {
        const float t = float(i) / 10;
        const auto frame = Camera::blend(start, goal, t, true);
        CHECK(rotation(start, frame) == Approx(full * t).margin(.06));
        CHECK(rotation(frame, goal) == Approx(full * (1 - t)).margin(.06));
        CHECK(QVector3D::dotProduct(frame.up(), start.up()) > 0);
    }
}

TEST_CASE("invalid plane directions do not damage the camera")
{
    Camera camera;
    const auto before = camera;
    camera.alignToPlane({}, {0, 1, 0});
    CHECK(camera.forward() == before.forward());
    CHECK(camera.up() == before.up());
}
