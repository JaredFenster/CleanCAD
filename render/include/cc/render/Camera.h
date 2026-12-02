#pragma once

#include <QMatrix4x4>
#include <QPointF>
#include <QSize>
#include <QVector3D>

#include <algorithm>
#include <utility>

namespace cc::render {

// Orbit camera with Fusion semantics. World is Z-up, in millimetres.
//   orbit: constrained (turntable) about world Z through the pivot
//   pan:   the point under the cursor stays under the cursor
//   zoom:  towards the point under the cursor
class Camera {
public:
    enum class Projection { Perspective, Orthographic };

    void setViewport(QSize pixels) { m_viewport = pixels; }
    QSize viewport() const { return m_viewport; }

    // Pixel deltas from the mouse.
    void orbit(QPointF deltaPixels);
    // The same turn (still a turntable about world Z, the same degrees per pixel) about a world point instead of the
    // target (Fusion's: the point on the model under the cursor where the orbit started): that point stays where it is
    // on screen, the target turns round it.
    void orbitAbout(const QVector3D& pivot, QPointF deltaPixels);
    void pan(QPointF fromPixel, QPointF toPixel);
    void zoomAt(QPointF pixel, float wheelSteps); // positive = in
    // The view of everything scaled by k about a world point (what was there looks the same).
    void scaleAbout(const QVector3D& anchor, float k)
    {
        m_target = anchor + (m_target - anchor) * k;
        m_distance *= k;
    }

    // Frame an axis-aligned box; keeps the current view direction.
    void fit(const QVector3D& boxMin, const QVector3D& boxMax);
    void setStandardView(float yawDeg, float pitchDeg);   // e.g. home iso = (-45, 30); no roll
    // Square-on from the nearer side, world Z up. Near horizontal planes, where Z cannot
    // define screen-up, use the nearest quarter turn of the plane's axes to the current view.
    // Only orientation changes; target, zoom and projection are retained.
    void alignToPlane(const QVector3D& normal, const QVector3D& planeUp);
    // A turn of the view about its own axis (degrees; the right and up vectors turned towards each
    // other): a horizontal sketch aligned to a nearby sketch axis. Orbiting takes it back out,
    // as it goes; the standard views have none.
    void setRoll(float rollDeg) { m_roll = rollDeg; }
    float roll() const { return m_roll; }
    void setPose(const QVector3D& target, float distance, float yawDeg, float pitchDeg)
    {
        m_target = target;
        m_distance = distance;
        setStandardView(yawDeg, pitchDeg);
    }

    // The target moved along the view to `depth` in front of the eye (perspective: nothing seen changes, the eye stays):
    // what zooming and panning then go by. A wheel at the model, the target on the surface under the cursor, zooms in
    // towards it without ever passing through it (with the target deep behind it the eye went through the near parts,
    // and their near plane, a share of the distance to the target, cut what came close).
    void setTargetDepth(float depth)
    {
        if (m_projection != Projection::Perspective || !(depth > 0.f))
            return;
        const QVector3D e = eye();
        m_distance = std::max(depth, 1e-3f);
        m_target = e + forward() * m_distance;
    }

    void setProjection(Projection p) { m_projection = p; }
    Projection projection() const { return m_projection; }

    QMatrix4x4 view() const;
    QMatrix4x4 projectionMatrix(float sceneRadius) const;  // near/far from scene size
    QVector3D eye() const;
    QVector3D forward() const;   // unit, from eye towards target
    QVector3D up() const;
    QVector3D right() const;
    QVector3D target() const { return m_target; }
    float distance() const { return m_distance; }
    float yaw() const { return m_yaw; }
    float pitch() const { return m_pitch; }

    // Part way (t in 0..1) from `a` to `b`: the turn the short way round, the pivot along a
    // line, the distance geometrically (zooming feels even). `a`'s viewport. shortestOrientation
    // uses one quaternion arc, avoiding compensating yaw/roll spins near a sketch plane's pole.
    static Camera blend(const Camera& a, const Camera& b, float t, bool shortestOrientation = false);

    // World point on the plane through the target facing the camera, under a pixel.
    QVector3D pointOnTargetPlane(QPointF pixel) const;
    // The ray through a pixel (device pixels): origin and unit direction.
    void rayAt(QPointF pixel, QVector3D& origin, QVector3D& dir) const;
    // A pixel's size in world units: perspective = perUnitDepth * depth, orthographic = constant.
    // Returns (constant, perUnitDepth).
    std::pair<float, float> worldPerPixel() const;
    // Projects a world point to device pixels; false if it is behind the camera.
    bool project(const QVector3D& world, QPointF& pixel) const;
    QMatrix4x4 viewProjection(float sceneRadius) const { return projectionMatrix(sceneRadius) * view(); }

private:
    float viewHeightAtTarget() const;  // world units visible vertically at the target depth

    QSize m_viewport{1, 1};
    QVector3D m_target{0, 0, 0};
    float m_distance = 300.f;
    float m_yaw = -45.f;   // degrees about world Z
    float m_pitch = 35.264f;  // degrees above the XY plane (a true isometric, as SolidWorks')
    float m_roll = 0.f;       // degrees about the view direction (0: world Z as up as it can be)
    float m_fovY = 30.f;
    Projection m_projection = Projection::Perspective;
};

} // namespace cc::render
