#pragma once

#include "cc/doc/Assembly.h"
#include "cc/kernel/Mesh.h"

namespace cc::doc {

// Saved kinematic recipes. No OCCT, Python, solver or document mutations while sampling.
Json placedDeformation(const Json& recipe, const Assembly* assembly, const LiveAssembly* live = nullptr, bool provisional = false);
std::optional<Json> followDeformation(const FeatureDef& feature, const Assembly* assembly, bool provisional = false);
struct DeformationSample {
    std::shared_ptr<const cc::kernel::MeshData> mesh;
    std::vector<std::array<double, 3>> centerline;
    Json info;
};
DeformationSample sampleDeformation(const Json& worldRecipe);
TopoDS_Shape deformationShape(const cc::kernel::MeshData& mesh);

} // namespace cc::doc
