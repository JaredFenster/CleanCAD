#include "cc/doc/ChangeReview.h"
#include "cc/doc/Document.h"
#include "cc/doc/Interference.h"
#include <chrono>
#include <cmath>
#include <set>

namespace cc::doc {
uint64_t Document::rememberCheckpoint(DefinitionPtr def, std::string label)
{
    const Json lease = agentReservation(*this);
    const std::string actor = lease.is_object() ? lease.value("agent", std::string()) : std::string();
    std::lock_guard lock(m_checkpointsMutex);
    const auto id = ++m_nextCheckpoint;
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    m_checkpoints.push_back({id, std::move(def), std::move(label), actor, now});
    if (m_checkpoints.size() > 40) m_checkpoints.erase(m_checkpoints.begin());
    return id;
}
uint64_t Document::checkpoint(std::string label)
{
    requireWritable();
    if (elsewhere()) return onMain([&] { return checkpoint(std::move(label)); }, "checkpoint");
    if (m_txDepth) throw OpError("finish the transaction before creating a checkpoint");
    if (positionPending()) throw OpError("capture or revert positions before creating a checkpoint");
    return rememberCheckpoint(m_def, std::move(label));
}
Json Document::checkpoints() const
{
    std::lock_guard lock(m_checkpointsMutex);
    Json out = Json::array();
    for (const auto& c : m_checkpoints)
        out.push_back({{"id", c.id}, {"label", c.label}, {"agent", c.agent}, {"time", c.time}, {"session_only", true}});
    return out;
}
DefinitionPtr Document::checkpointDefinition(uint64_t id) const
{
    std::lock_guard lock(m_checkpointsMutex);
    for (const auto& c : m_checkpoints) if (c.id == id) return c.definition;
    throw OpError("checkpoint no longer available (the last 40 are retained for this session)");
}
RegenResultPtr Document::checkpointResult(uint64_t id, const std::atomic<uint64_t>* cancel) const
{
    if (readOnly()) throw OpError("an inspection snapshot has no checkpoint history");
    return regenerate(checkpointDefinition(id), 0, m_regen->cache(), cancel, false);
}
void Document::restoreCheckpoint(uint64_t id)
{
    requireWritable();
    if (elsewhere()) return onMain([&] { restoreCheckpoint(id); }, "restore checkpoint");
    if (m_txDepth) throw OpError("finish the transaction before restoring a checkpoint");
    std::string label = "checkpoint";
    for (const auto& c : checkpoints()) if (c.at("id") == id) label = c.at("label");
    apply("checkpoint.restore", {{"definition", checkpointDefinition(id)->toJson()}, {"label", label}});
}
Json compareDefinitions(const Definition& before, const Definition& after)
{
    Json out = {{"features", Json::array()}, {"parameters", Json::array()}, {"objects", Json::array()}};
    auto compare = [&](const char* key, const Json& a, const Json& b) {
        std::set<std::string> ids;
        for (auto it = a.begin(); it != a.end(); ++it) ids.insert(it.key());
        for (auto it = b.begin(); it != b.end(); ++it) ids.insert(it.key());
        for (const auto& id : ids) {
            const Json av = a.value(id, Json()), bv = b.value(id, Json());
            if (av != bv) out[key].push_back({{"id", id}, {"before", av}, {"after", bv},
                {"change", av.is_null() ? "added" : bv.is_null() ? "removed" : "changed"}});
        }
    };
    auto params = [](const Definition& d) {
        Json j = Json::object(); for (const auto& p : d.params.all()) j[p.name] = p.expression; return j;
    };
    // Inserted/imported features can contain enormous geometry blobs. Review returns field names, never duplicates
    // those blobs into the report or sends them to a text widget on the window thread.
    std::map<std::string, FeaturePtr> previous, current;
    for (const auto& f : before.features) previous[f->id] = f;
    for (const auto& f : after.features) current[f->id] = f;
    std::set<std::string> ids;
    for (const auto& [id, f] : previous) ids.insert(id);
    for (const auto& [id, f] : current) ids.insert(id);
    auto summary = [](const FeaturePtr& f) -> Json {
        if (!f) return nullptr;
        return {{"name", f->name}, {"type", f->type}, {"suppressed", f->suppressed}, {"component", f->component}, {"branch", f->branch}};
    };
    for (const auto& id : ids) {
        const auto a = previous.contains(id) ? previous.at(id) : FeaturePtr{};
        const auto b = current.contains(id) ? current.at(id) : FeaturePtr{};
        if (a == b) continue;
        const Json av = summary(a), bv = summary(b);
        if (a && b && av == bv && a->data == b->data) continue;
        Json fields = Json::array();
        std::set<std::string> keys;
        if (a && a->data.is_object()) for (auto it = a->data.begin(); it != a->data.end(); ++it) keys.insert(it.key());
        if (b && b->data.is_object()) for (auto it = b->data.begin(); it != b->data.end(); ++it) keys.insert(it.key());
        for (const auto& key : keys)
            if (!a || !b || !a->data.contains(key) || !b->data.contains(key) || a->data[key] != b->data[key]) fields.push_back(key);
        out["features"].push_back({{"id", id}, {"before", av}, {"after", bv}, {"fields", fields},
            {"change", !a ? "added" : !b ? "removed" : "changed"}});
    }
    compare("parameters", params(before), params(after));
    return out;
}
Json compareModels(const RegenResult& before, const RegenResult& after)
{
    Json out = compareDefinitions(*before.definition, *after.definition);
    std::map<std::string, InterferenceItem> old, now;
    for (auto& i : interferenceItems(before, nullptr)) old.emplace(i.object, std::move(i));
    for (auto& i : interferenceItems(after, nullptr)) now.emplace(i.object, std::move(i));
    for (const auto& [id, item] : now) {
        const auto it = old.find(id);
        std::string change = "added";
        if (it != old.end()) {
            if (!it->second.local.IsSame(item.local)) change = "changed";
            else {
                change = "unchanged";
                for (int row = 1; row <= 3; ++row) for (int col = 1; col <= 4; ++col)
                    if (std::abs(it->second.place.Value(row, col) - item.place.Value(row, col)) > 1e-9) change = "moved";
            }
            old.erase(it);
        }
        out["objects"].push_back({{"id", id}, {"body", item.body}, {"change", change}});
    }
    for (const auto& [id, item] : old) out["objects"].push_back({{"id", id}, {"body", item.body}, {"change", "removed"}});
    return out;
}
}
