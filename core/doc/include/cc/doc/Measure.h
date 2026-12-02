#pragma once

// Measuring what's in a model (Inspect > Measure, d.measure). Nothing here changes it. What's
// measured is given as JSON, the view's picks and scripts' alike:
//   {"body": id}                                a body
//   {"body": id, "kind": "face" | "edge" | "vertex", "topo": i}   part of one (topology index)
//   {"reference": "sketch:<id>/curve:<c>" | "sketch:<id>/point:<p>" | "plane:<id>" | "axis:<id>" |
//                 "point:<id>" | "origin:O" | "origin:X" ... | "origin:XY" ...}
//
// A body's shape is in its component's coordinates: for one placed elsewhere add
//   "transform": [r00, r01, r02, x, r10, r11, r12, y, r20, r21, r22, z]   (where it is in the world)
//
// measureItem says what one thing is and its size, in mm, mm^2, mm^3, degrees:
//   {"kind", "type": "plane" | "cylinder" | "cone" | "sphere" | "torus" | "surface" | "line" |
//    "circle" | "arc" | "curve" | "point" | "body", "area"?, "volume"?, "length"?, "radius"?,
//    "diameter"?, "position"?, "centroid"?, "center"?, "normal"?, "axis"?, "direction"?, "bbox"?,
//    "start"? / "end"? / "midpoint"? (an edge's ends, in its direction, and the point halfway along it)}
// measureBetween gives the minimum distance and where it is, its X / Y / Z parts, and where they
// apply the angle between them (flat faces, straight edges, axes: 0 to 90) and the distance
// between their centres (circles, cylinders: between their axes when those are parallel):
//   {"distance", "a": [x, y, z], "b": [x, y, z], "dx", "dy", "dz", "angle"?, "center_distance"?}

#include "cc/doc/Model.h"

namespace cc::doc {

Json measureItem(const ModelState& state, const Json& item);
Json measureBetween(const ModelState& state, const Json& a, const Json& b);
// The shape an item stands for, in the world (what d.clearance takes a curve or an edge as).
TopoDS_Shape measuredShape(const ModelState& state, const Json& item);

} // namespace cc::doc
