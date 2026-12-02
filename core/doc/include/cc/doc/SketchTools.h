#pragma once
// Sketch tools for a dialog's live preview.

#include <cc/doc/Feature.h>
#include <cc/doc/Model.h>
#include <cc/sketch/Sketch.h>

#include <gp_Ax3.hxx>

namespace cc::doc {

struct Assembly;

// Bind topology and capture source-to-sketch-component placement for BOTH previews and edits.
// Pick ids may contain @occurrence; they must never be projected in their unplaced coordinates.
Json prepareProjection(const ModelState& before, const Json& projection, const Definition& definition,
                       const std::string& component, const Assembly* placed);

// What a sketch "make" tool (sketch.edit's "make" entry, e.g. {"type": "offset", ...}) would
// add to a sketch's data, without solving: {"data": the data with it made, "made": {"points",
// "curves", "dimensions"}}. Exact for the tools that place everything themselves (offset).
// Throws (std::exception) where the tool can't be made.
// context: the solved sketch's projected curves (projectedContext), so a make may take them (an offset of projection lines).
Json previewSketchMake(const Json& data, const Json& make, const Json& context = Json());

// The piece Trim would take away from a curve clicked at (u, v): {"line": [[x, y], [x, y]]} or
// {"arc": {"c": [x, y], "r", "a0", "a1"}} (counter-clockwise from a0 to a1); null if none.
// context: the sketch's projected curves ({"points", "curves"}, as projectedContext gives them),
// which cut it too.
Json trimPiece(const Json& data, const std::string& curve, double u, double v, const Json& context = nullptr);
// A solved sketch's projected curves, as trimPiece's context.
Json projectedContext(const cc::sketch::Sketch& solved);

// What a projection entry ({"body", "edges" | "face" | "vertices" | "whole" | "outline" | "intersect"}, indices or
// references) would put in a sketch on `frame`, `before` being the model before the sketch: its curves as stored curves
// ({"kind", "points", "center", "radius", ...}, sketch coordinates; "samples": points along it), for the Project tool's
// preview. Throws.
Json previewProjection(const ModelState& before, const Json& projection, const gp_Ax3& frame);
// True when everything the entry gives is in the solved sketch already (each curve, point by point, on one of the
// sketch's curves or at one of its points): the Project tool refuses it ("already projected").
bool alreadyProjected(const ModelState& before, const Json& projection, const gp_Ax3& frame, const cc::sketch::Sketch& solved);
// Projections worked out, and found ready in the cache, since the start: {"misses", "hits"} (for tests).
Json projectionStats();

} // namespace cc::doc
