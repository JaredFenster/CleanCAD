#pragma once
#include "cc/doc/Regen.h"
namespace cc::doc {
// Explain actual build failures and their declared dependencies. Does not mutate or rebuild.
Json repairReport(const RegenResult& model);
// Replace exactly one stored geometric reference, addressed by JSON pointer in feature data.
// Returns changed top-level fields; feature.edit validates/binds them at that timeline position.
Json replacementReference(const FeatureDef& feature, const std::string& pointer, const Json& replacement);
}
