#include "cc/render/Camera.h"

#include <QVector4D>
#include <QQuaternion>

#include <algorithm>
#include <cmath>

namespace cc::render {

namespace {
constexpr float kDeg = 3.14159265358979f / 180.f;
constexpr float kOrbitDegPerPixel = 0.35f;
}

QVector3D Camera::forward() const
{
    // Eye sits at target - forward * distance. yaw/pitch describe where the eye is.
    const float cy = std::cos(m_yaw * kDeg), sy = std::sin(m_yaw * kDeg);
    const float cp = std::cos(m_pitch * kDeg), sp = std::sin(m_pitch * kDeg);
    const QVector3D toEye(cp * cy, cp * sy, sp);
    return -toEye;
}

namespace {
// The turntable's right and up (no roll).
void unrolled(const QVector3D& f, float yawDeg, QVector3D& r, QVector3D& u)
{
    r = QVector3D::crossProduct(f, QVector3D(0, 0, 1));
    if (r.lengthSquared() < 1e-8f) // looking straight up/down
        r = QVector3D(-std::sin(yawDeg * kDeg), std::cos(yawDeg * kDeg), 0);
    r.normalize();
    u = QVector3D::crossProduct(r, f).normalized();
}
} // namespace

QVector3D Camera::right() const
{
    QVector3D r, u;
    unrolled(forward(), m_yaw, r, u);
    if (m_roll == 0.f)
        return r;
    const float c = std::cos(m_roll * kDeg), s = std::sin(m_roll * kDeg);
    return (r * c + u * s).normalized();
}

QVector3D Camera::up() const
{
    QVector3D r, u;
    unrolled(forward(), m_yaw, r, u);
    if (m_roll == 0.f)
        return u;
    const float c = std::cos(m_roll * kDeg), s = std::sin(m_roll * kDeg);
    return (u * c - r * s).normalized();
}

QVector3D Camera::eye() const
{
    return m_target - forward() * m_distance;
}

QMatrix4x4 Camera::view() const
{
    QMatrix4x4 v;
    v.lookAt(eye(), m_target, up());
    return v;
}

float Camera::viewHeightAtTarget() const
{
    return 2.f * m_distance * std::tan(0.5f * m_fovY * kDeg);
}

QMatrix4x4 Camera::projectionMatrix(float sceneRadius) const
{
    const float aspect = float(std::max(1, m_viewport.width())) / float(std::max(1, m_viewport.height()));
    // Scene is assumed to be within sceneRadius of the target (callers pass a generous bound).
    const float radius = std::max(sceneRadius, 1.f);
    QMatrix4x4 p;
    if (m_projection == Projection::Perspective) {
        const float nearZ = std::max(m_distance - radius, m_distance * 0.002f);
        const float farZ = m_distance + radius;
        p.perspective(m_fovY, aspect, nearZ, farZ);
    } else {
        const float h = 0.5f * viewHeightAtTarget();
        const float w = h * aspect;
        p.ortho(-w, w, -h, h, -radius - m_distance, m_distance + radius);
    }
    return p;
}

void Camera::orbit(QPointF d)
{
    // A roll (a tilted sketch seen square-on) eases out as the view is orbited: back on the turntable.
    if (m_roll != 0.f) {
        const float step = float(std::abs(d.x()) + std::abs(d.y())) * kOrbitDegPerPixel;
        m_roll = std::abs(m_roll) <= step ? 0.f : m_roll - std::copysign(step, m_roll);
    }
    m_yaw -= float(d.x()) * kOrbitDegPerPixel;
    m_pitch = std::clamp(m_pitch + float(d.y()) * kOrbitDegPerPixel, -89.9f, 89.9f);
    m_yaw = std::fmod(m_yaw, 360.f);
}

void Camera::orbitAbout(const QVector3D& pivot, QPointF d)
{
    // The view's frame turns rigidly (yaw about Z, pitch about the right, the roll easing out): the target, taken in the
    // old frame relative to the pivot and put back in the new one, has turned with it, so the pivot is where it was in
    // the camera's own coordinates (the eye keeps its distance from the target), hence on screen.
    const QVector3D f0 = forward(), r0 = right(), u0 = up();
    const QVector3D rel = m_target - pivot;
    const float a = QVector3D::dotProduct(rel, r0), b = QVector3D::dotProduct(rel, u0), c = QVector3D::dotProduct(rel, f0);
    orbit(d);
    m_target = pivot + right() * a + up() * b + forward() * c;
}

QVector3D Camera::pointOnTargetPlane(QPointF pixel) const
{
    const float w = float(std::max(1, m_viewport.width()));
    const float h = float(std::max(1, m_viewport.height()));
    // Normalised device coords, y up.
    const float nx = 2.f * float(pixel.x()) / w - 1.f;
    const float ny = 1.f - 2.f * float(pixel.y()) / h;
    const float halfH = 0.5f * viewHeightAtTarget();
    const float halfW = halfH * w / h;
    // In both projections the target plane spans +-halfW, +-halfH at the target depth.
    return m_target + right() * (nx * halfW) + up() * (ny * halfH);
}

void Camera::rayAt(QPointF pixel, QVector3D& origin, QVector3D& dir) const
{
    const QVector3D onPlane = pointOnTargetPlane(pixel);
    if (m_projection == Projection::Perspective) {
        origin = eye();
        dir = (onPlane - origin).normalized();
    } else {
        dir = forward();
        origin = onPlane - dir * (m_distance * 4.f + 1e4f);   // well behind everything visible
    }
}

std::pair<float, float> Camera::worldPerPixel() const
{
    const float h = float(std::max(1, m_viewport.height()));
    if (m_projection == Projection::Perspective)
        return {0.f, 2.f * std::tan(0.5f * m_fovY * kDeg) / h};
    return {viewHeightAtTarget() / h, 0.f};
}

bool Camera::project(const QVector3D& world, QPointF& pixel) const
{
    const QVector4D c = projectionMatrix(1.f) * view() * QVector4D(world, 1.f);
    if (c.w() <= 1e-6f)
        return false;
    const float w = float(std::max(1, m_viewport.width()));
    const float h = float(std::max(1, m_viewport.height()));
    pixel = QPointF((c.x() / c.w() * 0.5f + 0.5f) * w, (0.5f - c.y() / c.w() * 0.5f) * h);
    return true;
}

void Camera::pan(QPointF from, QPointF to)
{
    m_target += pointOnTargetPlane(from) - pointOnTargetPlane(to);
}

void Camera::zoomAt(QPointF pixel, float steps)
{
    const float factor = std::pow(0.85f, steps);
    const QVector3D anchor = pointOnTargetPlane(pixel);
    m_target = anchor + (m_target - anchor) * factor;
    m_distance = std::clamp(m_distance * factor, 1e-3f, 1e7f);
}

void Camera::fit(const QVector3D& bmin, const QVector3D& bmax)
{
    m_target = 0.5f * (bmin + bmax);
    const float radius = std::max(0.5f * (bmax - bmin).length(), 1e-3f);
    const float aspect = float(std::max(1, m_viewport.width())) / float(std::max(1, m_viewport.height()));
    const float halfFov = 0.5f * m_fovY * kDeg;
    const float fitV = radius / std::sin(halfFov);
    const float fitH = radius / std::sin(std::atan(std::tan(halfFov) * aspect));
    m_distance = 1.1f * std::max(fitV, fitH);
}

Camera Camera::blend(const Camera& a, const Camera& b, float t, bool shortestOrientation)
{
    Camera c = b;
    c.m_viewport = a.m_viewport;
    const float turn = std::remainder(b.m_yaw - a.m_yaw, 360.f);   // -180..180
    c.m_yaw = a.m_yaw + turn * t;
    c.m_pitch = a.m_pitch + (b.m_pitch - a.m_pitch) * t;
    c.m_roll = a.m_roll + std::remainder(b.m_roll - a.m_roll, 360.f) * t;
    if (shortestOrientation) {
        auto orientation = [](const Camera& camera) {
            QMatrix3x3 basis;
            const QVector3D axes[] = {camera.right(), camera.up(), -camera.forward()};
            for (int column = 0; column < 3; ++column)
                for (int row = 0; row < 3; ++row)
                    basis(row, column) = axes[column][row];
            return QQuaternion::fromRotationMatrix(basis);
        };
        const QQuaternion q = QQuaternion::slerp(orientation(a), orientation(b), t);
        const QVector3D n = q.rotatedVector(QVector3D(0, 0, 1)), u = q.rotatedVector(QVector3D(0, 1, 0));
        const float yaw = std::hypot(n.x(), n.y()) > 1e-6f ? std::atan2(n.y(), n.x()) / kDeg : c.m_yaw;
        c.setStandardView(yaw, std::asin(std::clamp(n.z(), -1.f, 1.f)) / kDeg);
        c.m_roll = std::atan2(-QVector3D::dotProduct(u, c.right()), QVector3D::dotProduct(u, c.up())) / kDeg;
    }
    c.m_target = a.m_target + (b.m_target - a.m_target) * t;
    c.m_distance = a.m_distance * std::pow(b.m_distance / std::max(a.m_distance, 1e-6f), t);
    return c;
}

void Camera::setStandardView(float yawDeg, float pitchDeg)
{
    m_roll = 0.f;
    m_yaw = yawDeg;
    m_pitch = std::clamp(pitchDeg, -89.9f, 89.9f);
}

void Camera::alignToPlane(const QVector3D& normal, const QVector3D& planeUp)
{
    if (!std::isfinite(normal.lengthSquared()) || normal.lengthSquared() < 1e-12f)
        return;
    QVector3D n = normal.normalized();
    const QVector3D wasForward = forward(), wasUp = up();
    if (QVector3D::dotProduct(n, -wasForward) < -1e-6f)
        n = -n;
    const float horizontal = std::hypot(n.x(), n.y());
    const float yaw = horizontal > 1e-6f ? std::atan2(n.y(), n.x()) / kDeg : m_yaw;
    setStandardView(yaw, std::asin(std::clamp(n.z(), -1.f, 1.f)) / kDeg);
    if (horizontal >= std::sin(5.f * kDeg))
        return;   // the turntable's up is exactly the projection of world Z onto this plane

    // A shallow tilt must not let the stored face normal choose an arbitrary heading or
    // force a half-turn. Transport the old screen frame by the shortest rotation, then
    // choose the nearest sketch-axis quarter turn (so horizontal drawing stays useful).
    const QVector3D transported = QQuaternion::rotationTo(wasForward, forward()).rotatedVector(wasUp);
    QVector3D y = planeUp - n * QVector3D::dotProduct(planeUp, n);
    if (!std::isfinite(y.lengthSquared()) || y.lengthSquared() < 1e-8f)
        y = QVector3D(0, 1, 0) - n * n.y();
    y.normalize();
    const QVector3D x = QVector3D::crossProduct(y, n).normalized();
    QVector3D best = y;
    float score = QVector3D::dotProduct(y, transported);
    for (const QVector3D& candidate : {-y, x, -x}) {
        const float next = QVector3D::dotProduct(candidate, transported);
        if (next > score + 1e-5f) {
            best = candidate;
            score = next;
        }
    }
    m_roll = std::atan2(-QVector3D::dotProduct(best, right()), QVector3D::dotProduct(best, up())) / kDeg;
}

} // namespace cc::render
