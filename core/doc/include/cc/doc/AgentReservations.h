#pragma once

#include <nlohmann/json.hpp>
#include <filesystem>
#include <cstdint>
#include <string>

namespace cc::doc {
class Document;

// REPL leases live between entries, but code still runs serially on the script thread.
void beginAgentEntry(const std::string& id, const std::string& name);
void endAgentEntry();
std::string currentAgent();
std::string runningAgent();
void nameAgent(const std::string& name);
void checkAgentPath(const std::filesystem::path& path);
void reserveAgentDocument(const Document& document, const std::filesystem::path& destination = {}, const std::string& owner = {});
void releaseAgentDocuments(const std::string& owner, const Document* document = nullptr);
// Call on the script thread after the disconnected client's final entry; rolls back unfinished transactions.
void disconnectAgent(const std::string& owner);
nlohmann::json agentReservations();
nlohmann::json agentReservation(const Document& document);
nlohmann::json agentSession();
uint64_t agentReservationRevision();
} // namespace cc::doc
