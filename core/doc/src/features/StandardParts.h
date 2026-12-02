#pragma once

// The standard parts library's shapes and the holes they cut (StandardParts.cpp). The feature is "standard_part"
// (Picture.cpp registers it); the hole it cuts is a Hole feature of its own, {"part": <its id>} (Hole.cpp), that the
// document adds beside it when its data has "cut" (Document.cpp: one op, one undo step).

#include "Common.h"

#include <gp_Ax3.hxx>

#include <string>

namespace cc::doc::features {

// The part in its own frame: its plane z = 0, +z the plane's normal (a screw's head above it, the shank below; a seated
// part (insert, bearing in its seat, flush clinch nut, flat head) below it). Throws FeatureError for an unknown family /
// size or a bad length.
TopoDS_Shape standardPartShape(BuildContext& ctx, const Json& data);
// Where its frame is: the plane (default the component's XY), moved by "center" [u, v] in it or to "at" (a point,
// taken square onto the plane), turned "rotation" about its normal.
gp_Ax3 standardPartFrame(BuildContext& ctx, const Json& data);
// The Hole feature's data for the part's cut (type, size / diameter, counterbore / countersink, depth or "all", bodies),
// all but its placement, which is the part's frame. Empty (null) when the part has no "cut".
Json standardPartHole(BuildContext& ctx, const Json& partData, const std::string& partId);

// Hole.cpp's ISO tables: false for a size it hasn't.
bool metricHoleSize(const std::string& size, double& d, double& pitch, double& normalClearance, double& cboreD, double& cboreH);

} // namespace cc::doc::features
