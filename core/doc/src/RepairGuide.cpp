#include "cc/doc/RepairGuide.h"
#include "cc/doc/Definition.h"
#include "cc/doc/Naming.h"
#include <set>

namespace cc::doc {
namespace {
bool geometricReference(const Json& j) {
    return j.is_object() && j.contains("body") && (j.contains("face") || j.contains("edge") || j.contains("vertex"));
}
std::string escaped(std::string s) {
    std::string out;
    for (char c : s) { if (c == '~') out += "~0"; else if (c == '/') out += "~1"; else out += c; }
    return out;
}
}
Json replacementReference(const FeatureDef& feature, const std::string& pointer, const Json& replacement) {
    Json data = feature.data;
    const Json::json_pointer path(pointer);
    if (pointer.empty() || !data.contains(path) || !geometricReference(data.at(path)))
        throw std::runtime_error("select a geometric reference field from the repair report");
    if (!geometricReference(replacement)) throw std::runtime_error("replacement must be a face, edge or vertex reference");
    const auto& previous = data.at(path);
    for (const char* kind : {"face", "edge", "vertex"})
        if (previous.contains(kind) && !replacement.contains(kind))
            throw std::runtime_error(std::string("this field requires a ") + kind + " reference");
    data[path] = replacement;
    // feature.edit replaces whole top-level fields. Send the changed container, preserving its other slots
    // while discarding obsolete occurrence/context/hints inside the replaced reference.
    Json patch = Json::object();
    for (auto it = data.begin(); it != data.end(); ++it)
        if (feature.data.at(it.key()) != it.value()) patch[it.key()] = it.value();
    return patch;
}
Json repairReport(const RegenResult& model) {
    const auto& def = *model.definition;
    Json out = {{"generation", model.generation}, {"first_failure", nullptr}, {"roots", Json::array()},
                {"features", Json::array()}, {"parameters", Json::array()}, {"dependency_scope", "declared inputs and observed body producers"}};
    std::map<std::string, std::set<std::string>> deps, causes;
    std::map<std::string, std::string> producer;
    std::map<std::string, size_t> indices;
    for (size_t i = 0; i < def.features.size(); ++i) indices[def.features[i]->id] = i;
    for (const auto& [name, value] : model.values)
        if (!value.ok()) out["parameters"].push_back({{"name", name}, {"message", value.error}});
    const ModelState empty;
    for (size_t i = 0; i < def.features.size() && i < model.records.size(); ++i) {
        const auto& f = *def.features[i]; const auto& record = model.records[i];
        const auto* before = i == 0 ? &empty : i - 1 < model.states.size() ? model.states[i - 1].get() : nullptr;
        Json refs = Json::array();
        auto dependency = [&](const std::string& id) {
            if (auto it = indices.find(id); it != indices.end() && it->second < i) deps[f.id].insert(id);
        };
        std::function<void(const Json&, const std::string&)> scan = [&](const Json& j, const std::string& path) {
            if (geometricReference(j)) {
                Json row = {{"pointer", path}, {"reference", j}, {"how", "unavailable"}, {"topo", Json::array()}, {"display_topo", Json::array()}};
                if (before) {
                    try {
                        const auto resolved = resolveReference(*before, j);
                        row["how"] = resolved.how; row["body"] = resolved.body; row["topo"] = resolved.topo;
                        row["message"] = resolved.message;
                    } catch (const std::exception& e) { row["how"] = "lost"; row["message"] = e.what(); }
                }
                try {
                    const auto display = resolveReference(*model.finalState, j);
                    row["display_body"] = display.body; row["display_topo"] = display.topo;
                } catch (const std::exception&) {}
                refs.push_back(std::move(row));
            }
            if (j.is_string()) {
                if (j.get_ref<const std::string&>().size() > 2048) return; // embedded geometry is not an expression/input id
                const auto text = j.get<std::string>();
                dependency(text);
                if (auto found = producer.find(text); found != producer.end()) dependency(found->second);
                if (const auto dot = text.find(".b"); dot != std::string::npos) dependency(text.substr(0, dot));
                try {
                    const auto expression = Expression::parse(text);
                    for (const auto& name : expression.names()) if (const auto* p = def.params.find(name)) dependency(p->owner);
                } catch (...) {} // identifiers/paths/labels are not necessarily expressions
            } else if (j.is_object()) {
                for (auto it = j.begin(); it != j.end(); ++it) scan(it.value(), path + "/" + escaped(it.key()));
            } else if (j.is_array()) {
                for (size_t k = 0; k < j.size(); ++k) scan(j[k], path + "/" + std::to_string(k));
            }
        };
        scan(f.data, "");
        // Operations with implicit targets consume the preceding bodies in their component.
        if (before && f.data.is_object() && f.data.contains("op") && f.data["op"].is_string() && f.data["op"] != "new")
            for (const auto& b : before->bodies) if (b->owner == f.component)
                if (auto it = producer.find(b->id); it != producer.end()) dependency(it->second);
        for (const auto& parent : deps[f.id]) causes[f.id].insert(causes[parent].begin(), causes[parent].end());
        const bool error = record.status == FeatureRecord::Status::Error;
        const bool root = error && causes[f.id].empty();
        if (root) { causes[f.id].insert(f.id); out["roots"].push_back(f.id); }
        if (error && out["first_failure"].is_null()) out["first_failure"] = f.id;
        Json row = {{"id", f.id}, {"name", f.name}, {"type", f.type}, {"status", statusName(record.status)},
                    {"messages", record.messages}, {"root", root}, {"depends_on", deps[f.id]},
                    {"causes", causes[f.id]}, {"references", refs}, {"affected", Json::array()}};
        out["features"].push_back(std::move(row));
        if (i < model.states.size() && model.states[i])
            for (const auto& b : model.states[i]->bodies) {
                const auto* old = before ? before->body(b->id) : nullptr;
                if (!old || !old->shape.IsSame(b->shape)) producer[b->id] = f.id;
            }
    }
    for (auto& row : out["features"]) {
        const auto id = row["id"].get<std::string>();
        std::set<std::string> affected{id};
        for (const auto& f : def.features)
            for (const auto& parent : deps[f->id]) if (affected.contains(parent)) { affected.insert(f->id); break; }
        affected.erase(id); row["affected"] = affected;
    }
    return out;
}
}
