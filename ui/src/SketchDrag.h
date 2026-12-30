#pragma once

#include "cc/doc/Feature.h"
#include "cc/sketch/Solver.h"

#include <cmath>

namespace cc::ui::sketchdrag {

// A free handle follows the mouse exactly. A constrained one can slide along
// its remaining freedom, but must not gain speed from the previous solve.
inline bool advance(sketch::Sketch& shown, sketch::SolveOptions options, double travel, double leverage = 1)
{
    if (!(travel > 1e-10) || !std::isfinite(travel))
        return false;
    const double limit = travel + 1e-7;
    auto plausible = [&](const sketch::Sketch& next) {
        for (const auto& p : next.points) {
            const auto* q = shown.point(p.id);
            if (!q || !std::isfinite(p.x) || !std::isfinite(p.y) ||
                std::hypot(p.x - q->x, p.y - q->y) > 3 * limit)
                return false;
        }
        for (const auto& t : options.drag) {
            const auto* q = shown.point(t.point);
            const auto* p = next.point(t.point);
            if (!p || !q)
                continue;   // a circle's rim
            if (std::hypot(p->x - q->x, p->y - q->y) > leverage * limit ||
                std::hypot(p->x - t.x, p->y - t.y) > std::hypot(q->x - t.x, q->y - t.y) + 1e-7)
                return false;
        }
        for (const auto& c : next.curves) {
            if (next.isBuiltin(c.id))
                continue;
            const auto* old = shown.curve(c.id);
            if (!old)
                return false;
            if (c.type == sketch::CurveType::Circle || c.type == sketch::CurveType::Ellipse) {
                if (!std::isfinite(c.radius) || (c.radius < 1e-5 && old->radius >= 1e-5) ||
                    std::abs(c.radius - old->radius) > 3 * limit)
                    return false;
            } else if (c.type == sketch::CurveType::Line || c.type == sketch::CurveType::Arc) {
                const auto* a = next.point(c.a);
                const auto* b = next.point(c.b);
                if (a && b && std::hypot(a->x - b->x, a->y - b->y) < 1e-5) {
                    const auto* u = shown.point(c.a);
                    const auto* v = shown.point(c.b);
                    if (u && v && std::hypot(u->x - v->x, u->y - v->y) >= 1e-5)
                        return false;
                }
            }
        }
        return true;
    };
    // A linkage near a singularity can satisfy all equations by flinging a
    // different vertex away. Back off from that target, keeping the last
    // accepted geometry if even a small step would jump.
    for (int attempt = 0; attempt < 6; ++attempt) {
        auto trial = shown;
        const auto result = sketch::solve(trial, options);
        if (result.ok && result.maxResidual <= 1e-6 && plausible(trial)) {
            shown = std::move(trial);
            return true;
        }
        for (auto& t : options.drag) {
            if (const auto* p = shown.point(t.point)) {
                t.x = (p->x + t.x) * 0.5;
                t.y = (p->y + t.y) * 0.5;
            } else if (const auto* c = shown.curve(t.point)) {
                const auto* center = shown.point(c->center);
                if (!center)
                    return false;
                const double angle = std::atan2(t.y - center->y, t.x - center->x);
                t.x = (center->x + c->radius * std::cos(angle) + t.x) * 0.5;
                t.y = (center->y + c->radius * std::sin(angle) + t.y) * 0.5;
            }
        }
    }
    return false;
}

// A second drag from the document's old coordinates can settle on a different
// solution. Seed the edit with every changed degree of freedom in the displayed
// solution, leaving projected geometry and parameter expressions alone.
inline doc::Json edit(const doc::Json& data, const sketch::Sketch& preview)
{
    using doc::Json;
    Json args = Json::object();
    if (data.contains("points"))
        for (const auto& [id, xy] : data.at("points").items())
            if (const auto* p = preview.point(id); p && !p->fixed && xy.is_array() && xy.size() == 2 &&
                (xy[0] != p->x || xy[1] != p->y))
                args["move"][id] = Json::array({p->x, p->y});
    if (data.contains("curves"))
        for (const auto& raw : data.at("curves")) {
            const auto* c = preview.curve(raw.value("id", ""));
            if (!c || (c->type != sketch::CurveType::Circle && c->type != sketch::CurveType::Ellipse))
                continue;
            const char* field = c->type == sketch::CurveType::Circle ? "radius" : "minor";
            if (raw.contains(field) && raw[field].is_number() && raw[field] != c->radius)
                args["patch"][c->id][field] = c->radius;
        }
    return args;
}

}   // namespace cc::ui::sketchdrag
