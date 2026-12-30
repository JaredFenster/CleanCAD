#pragma once

#include "cc/doc/Model.h"

namespace cc::doc {

// The supporting face outside the selected sketches. Used for both the
// temporary operation probe and the final extrusion.
std::vector<TopoDS_Face> outsideProfiles(const ModelState& state, const TopoDS_Face& face, const Json& sketches);
gp_Dir extrudeFaceNormal(const TopoDS_Face& face);

} // namespace cc::doc
