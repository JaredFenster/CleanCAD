#pragma once

#include "Common.h"

namespace cc::doc::features {

// The connected piece nearest the start along the sweep, or a null shape on a miss.
TopoDS_Shape firstPiece(const TopoDS_Shape& split, const gp_Pnt& start, const gp_Vec& direction);

// Limit a drill by a face's supporting surface, a plane, or a plane through a point.
NamedShape holeDepthLimit(BuildContext& ctx, const Json& to, const gp_Pnt& start, const gp_Dir& dir, double reach);

} // namespace cc::doc::features
