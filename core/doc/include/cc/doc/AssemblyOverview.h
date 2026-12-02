#pragma once
#include "cc/doc/Document.h"
namespace cc::doc {
// Metadata only: taking this list does not claim documents or wait for geometry.
Json openDesignMetadata(const std::vector<std::shared_ptr<Document>>& documents);
// Reads linked definitions/file versions, never regenerates, reserves, saves or updates a design. Call off the UI thread.
Json assemblyAgentOverview(DefinitionPtr root, const std::filesystem::path& path, const Json& open,
                           const std::atomic<bool>* cancel = nullptr);
// Refresh ownership/dirty flags on an existing report; no file IO. Paths in a completed report are canonical.
void overlayAssemblyAgents(Json& report, const Json& open, const Json& reservations);
}
