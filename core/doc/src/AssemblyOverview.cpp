#include "cc/doc/AssemblyOverview.h"
#include "cc/doc/Project.h"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <functional>
#include <map>
#include <set>

namespace cc::doc {
namespace {
std::string key(const std::filesystem::path& path, bool canonical) {
    if (path.empty()) return {};
    auto p = path;
    if (canonical) { std::error_code ec; auto resolved = std::filesystem::weakly_canonical(path, ec); if (!ec) p = std::move(resolved); }
    auto s = p.lexically_normal().generic_string();
#ifdef _WIN32
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
    return s;
}
}
Json openDesignMetadata(const std::vector<std::shared_ptr<Document>>& documents) {
    Json out = Json::array();
    for (const auto& doc : documents) if (doc) {
        const auto def = doc->definition();
        out.push_back({{"path", doc->path().generic_string()}, {"uuid", def->uuid}, {"scope", doc->checkScope()},
                       {"name", def->name}, {"modified", doc->modified()}, {"generation", doc->generation()}});
    }
    return out;
}
void overlayAssemblyAgents(Json& report, const Json& open, const Json& reservations) {
    if (!report.contains("files")) return;
    for (auto& row : report["files"]) {
        const auto path = row.value("path_key", std::string());
        row["open"] = false; row["modified"] = false; row["agent"] = nullptr;
        auto matches = [&](const Json& item) {
            const auto candidate = key(item.value("path", std::string()), false);
            if (item.contains("paths")) for (const auto& alias : item["paths"])
                if (!path.empty() && alias.is_string() && key(alias.get<std::string>(), false) == path) return true;
            if (item.contains("scope") && row.value("open_scope", std::string()) == item["scope"].get<std::string>()) return true;
            return (!path.empty() && candidate == path) ||
                   (path.empty() && row.value("uuid", std::string()) == item.value("uuid", std::string()));
        };
        for (const auto& item : open) if (matches(item)) {
            row["open"] = true; row["modified"] = item.value("modified", false); row["generation"] = item.value("generation", uint64_t(0));
            row["open_scope"] = item.value("scope", std::string());
        }
        for (const auto& lease : reservations) if (matches(lease)) {
            row["agent"] = lease;
            // Save As retains ownership of the old path too. Dirty edits now belong to the new file, not that alias.
            const bool sameFile = path.empty() || key(lease.value("path", std::string()), false) == path;
            row["modified"] = row["modified"].get<bool>() || (sameFile && lease.value("modified", false));
        }
        row["edit_state"] = row["modified"].get<bool>() ? "unsaved" : path.empty() ? "not_saved" :
            row.value("reference_state", std::string()) == "missing" || row.value("reference_state", std::string()) == "unreadable" ? "unavailable" : "saved";
    }
}
Json assemblyAgentOverview(DefinitionPtr root, const std::filesystem::path& path, const Json& open,
                           const std::atomic<bool>* cancel) {
    const auto started = std::chrono::steady_clock::now();
    Json report = {{"state", "complete"}, {"files", Json::array()}, {"source_uuid", root->uuid}};
    std::map<std::string, size_t> visited;
    std::function<size_t(DefinitionPtr, const std::filesystem::path&, size_t)> visit;
    visit = [&](DefinitionPtr def, const std::filesystem::path& file, size_t depth) -> size_t {
        const auto id = key(file, true);
        if (const auto found = visited.find(id); found != visited.end()) return found->second;
        if ((cancel && cancel->load()) || visited.size() >= 512 || depth >= 64) {
            report["state"] = cancel && cancel->load() ? "cancelled" : "limited";
            return size_t(-1);
        }
        const auto index = report["files"].size(); visited[id] = index;
        report["files"].push_back({{"name", def ? def->name : file.stem().string()}, {"uuid", def ? def->uuid : ""},
            {"path", file.generic_string()}, {"path_key", id}, {"depth", depth}, {"used_by", Json::array()},
            {"reference_state", depth ? "current" : "root"}});
        if (!def) return index;
        // Use shallow status here: this bounded walk discovers descendants once, then propagates their staleness.
        // Project still supplies pinning and legacy version aliases. It must not start its own unbounded recursion.
        for (const auto& ref : listReferences(*def, file, false)) {
            if (cancel && cancel->load()) { report["state"] = "cancelled"; break; }
            const std::filesystem::path child = ref.at("path").get<std::string>();
            const auto childKey = key(child, true);
            size_t childIndex;
            if (const auto found = visited.find(childKey); found != visited.end()) childIndex = found->second;
            else {
                if (visited.size() >= 512 || depth + 1 >= 64) { report["state"] = "limited"; break; }
                DefinitionPtr linked;
                std::string error;
                try { linked = Document::readDefinition(child); } catch (const std::exception& e) { error = e.what(); }
                childIndex = visit(linked, child, depth + 1);
                if (childIndex == size_t(-1)) continue;
                if (!error.empty()) { report["files"][childIndex]["error"] = error; report["files"][childIndex]["reference_state"] = "unreadable"; }
            }
            auto& row = report["files"][childIndex];
            row["used_by"].push_back({{"owner", file.generic_string()}, {"feature", ref["id"]}, {"name", ref["name"]},
                {"owner_index", index}, {"type", ref["type"]}, {"state", ref["state"]}, {"version", ref["version"]}, {"current", ref["current"]}});
            const auto state = ref.value("state", std::string());
            if (state == "missing" || (row["reference_state"] != "missing" && state == "out_of_date") ||
                (row["reference_state"] == "current" && (state == "pinned" || state == "linked"))) row["reference_state"] = state;
        }
        return index;
    };
    visit(std::move(root), path, 0);
    // Propagate changed saved descendants through ordinary, unpinned inserts. Missing files remain explicit rows;
    // assembly-sketch back references do not form update dependencies. Finite relaxation also handles shared/cyclic graphs.
    std::vector<bool> stale(report["files"].size(), false);
    for (size_t pass = 0; pass < stale.size(); ++pass) {
        bool changed = false;
        for (size_t i = 0; i < stale.size(); ++i) for (auto& use : report["files"][i]["used_by"]) {
            if (use["type"] == "assembly_sketch" || use["state"] == "pinned" || use["state"] == "missing") continue;
            if (use["state"] == "out_of_date" || stale[i]) {
                use["state"] = "out_of_date";
                const auto owner = use["owner_index"].get<size_t>();
                if (!stale[owner]) { stale[owner] = true; changed = true; }
            }
        }
        if (!changed) break;
    }
    for (auto& row : report["files"]) if (row["depth"] != 0) {
        std::set<std::string> states;
        for (const auto& use : row["used_by"]) states.insert(use["state"].get<std::string>());
        if (states.contains("missing")) row["reference_state"] = "missing";
        else if (row.contains("error")) row["reference_state"] = "unreadable";
        else if (states.contains("out_of_date")) row["reference_state"] = "out_of_date";
        else if (states.size() > 1) row["reference_state"] = "mixed";
        else if (!states.empty()) row["reference_state"] = *states.begin();
    }
    auto metadata = open;
    for (auto& row : metadata) row["path"] = key(row.value("path", std::string()), true);
    Json leases = agentReservations();
    for (auto& row : leases) row["path"] = key(row.value("path", std::string()), true);
    overlayAssemblyAgents(report, metadata, leases);
    report["seconds"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return report;
}
}
