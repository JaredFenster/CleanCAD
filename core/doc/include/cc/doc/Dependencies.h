#pragma once

#include "cc/doc/Document.h"
#include <filesystem>

namespace cc::doc {
// Include a pending live position in the copy without capturing/changing the original document.
std::shared_ptr<const Definition> portableSnapshot(Document& doc);
// Immutable snapshots; file reading/search/copying belongs off the window thread.
Json dependencyTree(const Definition& root, const std::filesystem::path& rootPath);
// Only unique filename matches are proposed. Ambiguous candidates are returned for explicit selection.
Json findMissingReferences(const Definition& root, const std::filesystem::path& rootPath, const std::filesystem::path& folder);
// {old absolute path: new absolute path}. Validates every replacement before applying one undoable transaction.
int repairReferences(Document& doc, const Json& replacements);
// A new, self-contained folder. Existing destinations are refused; originals are never written.
// All linked designs (including assembly-sketch back references) are included, with relative paths inside the folder.
// Git projects use the same graph and staging, with a persistent save policy and no machine-specific inventory.
Json portableCopy(const Definition& root, const std::filesystem::path& rootPath, const std::filesystem::path& folder,
                  bool gitProject = false);
std::filesystem::path gitProjectRoot(const std::filesystem::path& file, bool validate = true);
// Keep absolute targets while editing, so a subsequent Save As cannot reinterpret the old relative links.
void openProjectLinks(Json& definition, const std::filesystem::path& owner);
// Normalize links in the serialized copy only. The open document and its undo history stay untouched.
void projectLinks(Json& definition, const std::filesystem::path& owner, const std::filesystem::path& destination,
                  const std::filesystem::path& project);
}
