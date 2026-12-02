#pragma once

// Saved tendon features. Analytic routes build B-rep tubes at regeneration;
// animation samples the same route into a tube mesh without running OCCT.
#include "cc/doc/Assembly.h"
#include "cc/kernel/Mesh.h"

namespace cc::doc {
Json placedTendon(const Json& route, const Assembly* assembly, const LiveAssembly* live = nullptr);
std::optional<Json> followTendon(const FeatureDef& feature, const Assembly* assembly);
std::shared_ptr<const cc::kernel::MeshData> tendonMesh(const Json& worldRoute);
// Analytic length and optional reference-pose display values (mm and turns).
Json tendonReadout(const Json& worldRoute, const Json& settings);
Json tendonDisplay(const Definition& definition);
}
