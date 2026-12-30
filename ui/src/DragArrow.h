#pragma once

#include "cc/render/ViewWindow.h"
#include "cc/ui/Theme.h"

#include <algorithm>
#include <cmath>

namespace cc::ui::dragarrow {

// Logical pixels at the handle. The value point stays at the foot of the shaft.
inline constexpr float shaft = 22.f, head = 21.f, stemRadius = 6.f, headRadius = 13.f;

inline bool hit(QPointF p, QPointF from, QPointF to, float scale = 1.f)
{
    const QPointF ab = to - from;
    const double len2 = QPointF::dotProduct(ab, ab);
    const double t = len2 > 0 ? std::clamp(QPointF::dotProduct(p - from, ab) / len2, 0., 1.) : 0.;
    const QPointF delta = p - (from + ab * t);
    // End-on, keep the small marker from swallowing nearby profile picks.
    const bool shoulder = std::abs(t - shaft / (shaft + head)) < 0.19;
    const double radius = len2 < 4 ? 4 : (shoulder ? headRadius * scale + 1 : 9);
    return QPointF::dotProduct(delta, delta) <= radius * radius;
}

// Lay the arrow flat in the screen plane through the value point. Only the
// projected direction changes with the camera. The drag still uses the model axis.
inline bool draw(const render::ViewWindow& view, render::Overlay* overlay, QVector3D base, QVector3D dir,
                 QColor color, QPointF& from, QPointF& to, float scale = 1.f)
{
    if (!view.toPixels(base, from))
        return false;
    const auto& camera = view.camera();
    const QVector3D forward = camera.forward();
    const QVector3D offset = base - camera.eye();
    const float depth = QVector3D::dotProduct(offset, forward);
    const bool perspective = camera.projection() == render::Camera::Projection::Perspective;
    // Subtract the component along the viewing ray to preserve the direction
    // even for a handle far from the centre of a perspective view.
    const QVector3D ray = perspective ? offset / depth : forward;
    dir.normalize();
    const QVector3D tangent = dir - ray * QVector3D::dotProduct(dir, forward);
    if (tangent.lengthSquared() < 0.0025f) {
        to = from;
        if (overlay)
            overlay->points.push_back({base, color, 9.f, true, true, theme::pal().pointFill});
        return true;
    }
    const auto [constant, perDepth] = camera.worldPerPixel();
    const float pixel = (constant + perDepth * depth) * float(view.devicePixelRatio()) * scale;
    const QVector3D along = tangent.normalized() * pixel;
    const QVector3D across = QVector3D::crossProduct(forward, along);
    const QVector3D neck = base + along * shaft, tip = neck + along * head;
    if (!view.toPixels(tip, to))
        return false;
    if (!overlay)
        return true;

    // A single flat fill with a narrow white keyline keeps the handle readable
    // on selected edges and on both light and dark bodies.
    auto silhouette = [&](float rim, QColor fill) {
        const auto foot = base - along * rim;
        const auto shoulder = neck - along * rim;
        const auto stem = across * (stemRadius + rim);
        const auto wing = across * (headRadius + 1.8f * rim);
        // Round the tip, shoulders and flat tail in logical pixels. A fan
        // from the neck fills both halves without seams at the narrow joins.
        const QVector3D corners[] = {foot - stem, foot + stem, shoulder + stem, shoulder + wing,
                                     tip + along * (1.9f * rim), shoulder - wing, shoulder - stem};
        const float inset[] = {3.f + rim, 3.f + rim, 1.25f, 3.4f + rim, 4.2f + rim, 3.4f + rim, 1.25f};
        const auto origin = shoulder + along;
        QVector3D first, previous;
        auto vertex = [&](const QVector3D& p) {
            overlay->triangles.push_back({origin, previous, p, fill});
            previous = p;
        };
        for (int i = 0; i < 7; ++i) {
            const auto& c = corners[i];
            const auto a = c + (corners[(i + 6) % 7] - c).normalized() * (pixel * inset[i]);
            const auto b = c + (corners[(i + 1) % 7] - c).normalized() * (pixel * inset[i]);
            if (i == 0)
                first = previous = a;
            else
                vertex(a);
            for (int j = 1; j <= 4; ++j) {
                const float t = j / 4.f, u = 1.f - t;
                vertex(a * (u * u) + c * (2.f * u * t) + b * (t * t));
            }
        }
        vertex(first);
    };
    silhouette(1.1f, theme::kCoverage);
    silhouette(0.f, color);
    return true;
}

}   // namespace cc::ui::dragarrow
