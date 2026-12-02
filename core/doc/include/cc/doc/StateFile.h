#pragma once


#include "cc/doc/Feature.h"
#include "cc/doc/Model.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cc::doc {

struct RegenResult;
struct Definition;

struct SavedState {
    uint64_t key = 0;                                  // the chain key of the last feature built
    bool legacyKey = false;                            // kept before keys were kStateKeys 2 (legacyChainEnd)
    std::shared_ptr<const ModelState> state;           // the state after it
    std::vector<FeatureRecord> records;                // every feature's, up to and including it
};

// The result's final state as {"json": ..., "shapes": ...} text and binary; nullopt when it can't be kept (see above).
struct StateText {
    std::string json, shapes;
};
std::optional<StateText> writeState(const RegenResult& r);
// Read back; nullopt when it doesn't (another version, damaged): built as before.
std::optional<SavedState> readState(const std::string& json, const std::string& shapes);

// The chain key a regeneration of `def` ends on (the last feature built), and its index; nullopt when nothing's built
// or it's one regenerate wouldn't skip ahead on (assemblies, followed projections).
struct ChainEnd {
    uint64_t key = 0;
    size_t index = 0;
};
std::optional<ChainEnd> chainEnd(const Definition& def);
// The same as files kept before kStateKeys 2 have it (their state found by it on open: Document::seedFromFile).
std::optional<ChainEnd> legacyChainEnd(const Definition& def);

} // namespace cc::doc
