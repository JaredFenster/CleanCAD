#include "cc/doc/DesignChecks.h"
#include "cc/doc/Assembly.h"
#include "cc/doc/Interference.h"
#include "cc/doc/Materials.h"
#include "cc/doc/Measure.h"
#include "cc/kernel/Exchange.h"
#include "cc/kernel/Faults.h"
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <algorithm>
#include <iomanip>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

namespace cc::doc {
namespace {
Json settings(const RegenResult& r) { return r.definition->extras.value("design_checks", Json::object()); }
Json rules(const RegenResult& r) { return settings(r).value("rules", Json::array()); }
const std::set<std::string> kinds{"parameter", "mass", "distance", "clearance", "fixed_geometry", "joint_reachable"};
std::string fingerprint(const std::string& bytes) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char c : bytes) { h ^= c; h *= 1099511628211ULL; }
    std::ostringstream out; out << std::hex << std::setw(16) << std::setfill('0') << h; return out.str();
}
std::vector<InterferenceItem> objects(const RegenResult& r) { return interferenceItems(r, nullptr); }
InterferenceItem object(const std::vector<InterferenceItem>& all, const std::string& id) {
    std::vector<InterferenceItem> found;
    for (const auto& item : all) if (item.object == id || item.body == id) found.push_back(item);
    if (found.size() != 1) throw std::runtime_error(found.empty() ? "object no longer exists: " + id : "use an occurrence-qualified object id: " + id);
    return found.front();
}
Json measurement(const RegenResult& r, const Json& ref) {
    if (!ref.is_object() || !ref.contains("body")) throw std::runtime_error("measurement needs a saved body/face/edge/vertex reference");
    const auto id = ref.at("body").get<std::string>();
    const auto target = object(objects(r), ref.contains("occurrence") ? id + "@" + ref.at("occurrence").get<std::string>() : id);
    Json picked = {{"body", target.body}};
    if (ref.contains("face") || ref.contains("edge") || ref.contains("vertex")) {
        auto stored = ref; stored["body"] = target.body;
        const auto resolved = resolveReference(*r.finalState, stored);
        if (!resolved.ok() || resolved.topo.size() != 1) throw std::runtime_error("saved measurement reference is lost or ambiguous");
        picked["kind"] = refKindName(resolved.kind); picked["topo"] = resolved.topo.front();
    }
    Json transform = Json::array();
    for (int row = 1; row <= 3; ++row) for (int col = 1; col <= 4; ++col) transform.push_back(target.place.Value(row, col));
    picked["transform"] = transform;
    return picked;
}
Json evaluate(const RegenResult& r, const Json& rule, const std::atomic<bool>* cancel) {
    const auto kind = rule.at("kind").get<std::string>();
    Json row = {{"name", rule.at("name")}, {"kind", kind}, {"status", "pass"}, {"cached", false}};
    if (!rule.value("enabled", true)) { row["status"] = "disabled"; return row; }
    if (cancel && cancel->load()) { row["status"] = "cancelled"; return row; }
    try {
        if (kind != "parameter" && r.errorCount()) throw std::runtime_error("model has build failures; geometry checks are incomplete");
        double value = 0;
        if (kind == "parameter") {
            const auto name = rule.at("parameter").get<std::string>();
            const auto it = r.values.find(name);
            if (it == r.values.end() || !it->second.ok()) throw std::runtime_error("parameter is missing or cannot be evaluated: " + name);
            value = it->second.value;
            const auto* p = r.definition->params.find(name);
            if (p && p->unit == UnitKind::Angle) value *= 180 / 3.14159265358979323846;
            row["unit"] = p && p->unit == UnitKind::Angle ? "deg" : p && p->unit == UnitKind::Length ? "mm" : "";
        } else if (kind == "mass") {
            for (const auto& id : rule.value("bodies", std::vector<std::string>{}))
                if (!r.finalState->body(id)) throw std::runtime_error("mass check body no longer exists: " + id);
            const auto mass = massProperties(r, rule.value("bodies", std::vector<std::string>{}), rule.value("fallback_density", 1.0));
            if (!rule.value("allow_assumed", false) && mass.contains("assumed") && !mass["assumed"].empty())
                throw std::runtime_error("assign materials before checking mass (or explicitly allow assumed density)");
            value = mass.at("mass"); row["unit"] = "g";
            row["assumed_bodies"] = mass.value("assumed", Json::array()).size();
        } else if (kind == "distance") {
            const auto answer = measureBetween(*r.finalState, measurement(r, rule.at("a")), measurement(r, rule.at("b")));
            const auto metric = rule.value("metric", std::string("distance"));
            if (!answer.contains(metric) || !answer[metric].is_number()) throw std::runtime_error("this geometry does not provide " + metric);
            value = answer[metric]; row["unit"] = metric == "angle" ? "deg" : "mm"; row["details"] = answer;
        } else if (kind == "clearance") {
            const auto all = objects(r);
            const auto a = object(all, rule.at("a")), b = object(all, rule.at("b"));
            if (a.object == b.object) throw std::runtime_error("clearance requires two distinct objects");
            ClearanceOptions options; options.withinParts = true; options.closest = 1; options.threads = 1; options.cancel = cancel; options.label.clear();
            const auto report = checkClearance({a, b}, options);
            if (report.cancelled) { row["status"] = "cancelled"; return row; }
            if (!report.failed.empty() || report.rows.empty()) throw std::runtime_error(report.failed.empty() ? "no clearance result" : report.failed.front().error);
            value = report.rows.front().distance; row["unit"] = "mm"; row["method"] = report.rows.front().method;
            if (report.rows.front().method == "mesh" && !rule.value("allow_approximate", false)) throw std::runtime_error("mesh clearance is approximate; opt in with allow_approximate or check exact solids");
        } else if (kind == "fixed_geometry") {
            const auto actual = checkedGeometryFingerprint(r, rule.at("body"));
            row["fingerprint"] = actual;
            if (actual != rule.at("fingerprint").get<std::string>()) { row["status"] = "fail"; row["message"] = "body geometry differs from the saved baseline"; }
            return row;
        } else if (kind == "joint_reachable") {
            if (!r.assembly) throw std::runtime_error("no assembly mechanism");
            const auto wanted = rule.at("joint").get<std::string>();
            std::vector<size_t> matches;
            for (size_t i = 0; i < r.assembly->joints.size(); ++i) {
                const auto& j = r.assembly->joints[i];
                if (wanted == j.key) { matches = {i}; break; }
                if (wanted == j.feature || wanted == j.name) matches.push_back(i);
            }
            if (matches.size() != 1) throw std::runtime_error("joint is missing or ambiguous; use its instance key");
            const auto index = matches.front();
            row["mode"] = "kinematic";
            if (r.assembly->model.joints[index].locked) {
                const auto names = jointValueNames(r.assembly->model.joints[index].type);
                if (names.empty()) throw std::runtime_error("a rigid joint has no target value");
                const Json targets = rule["value"].is_object() ? rule["value"] : Json{{names.front(), rule["value"]}};
                if (targets.empty()) throw std::runtime_error("joint target must specify a value");
                for (auto it = targets.begin(); it != targets.end(); ++it) {
                    const auto found = std::find(names.begin(), names.end(), it.key());
                    if (found == names.end() || !it.value().is_number()) throw std::runtime_error("invalid joint degree of freedom or target");
                    const double actual = r.assembly->values[index][size_t(found - names.begin())] * (it.key().starts_with("slide") ? 1.0 : 180 / 3.14159265358979323846);
                    if (std::abs(actual - it.value().get<double>()) > rule.value("tolerance", 1e-7)) {
                        row["status"] = "fail"; row["message"] = "joint is locked at a different value";
                    }
                }
                return row;
            }
            LiveAssembly copy(r.assembly);
            const auto reached = copy.drive(*r.definition, r.assembly->joints[index].key, rule.at("value"));
            row["details"] = reached;
            if (!reached.value("ok", false) || reached.value("limited", false)) {
                row["status"] = "fail"; row["message"] = reached.value("message", std::string("joint cannot reach the requested value"));
            }
            return row;
        } else throw std::runtime_error("unknown design check kind");
        if (!std::isfinite(value)) throw std::runtime_error("check produced a non-finite value");
        row["value"] = value;
        if (rule.contains("min")) row["min"] = rule["min"];
        if (rule.contains("max")) row["max"] = rule["max"];
        const auto tolerance = rule.value("tolerance", 1e-7);
        if ((rule.contains("min") && value < rule["min"].get<double>() - tolerance) ||
            (rule.contains("max") && value > rule["max"].get<double>() + tolerance)) {
            row["status"] = "fail"; row["message"] = "outside the saved limits";
        }
    } catch (const std::exception& e) { row["status"] = "error"; row["message"] = e.what(); }
    return row;
}
// Retain only the last checked model per open document. Shape identities remain alive while their cached answers
// exist, preventing a recycled shape address from being mistaken for unchanged geometry.
bool unaffected(const RegenResult& a, const RegenResult& b, const Json& rule) {
    if (a.errorCount() != b.errorCount()) return false;
    if (rule["kind"] == "parameter") {
        const auto name = rule.at("parameter").get<std::string>();
        const auto x = a.values.find(name), y = b.values.find(name);
        const auto* ap = a.definition->params.find(name); const auto* bp = b.definition->params.find(name);
        return ap && bp && ap->unit == bp->unit && x != a.values.end() && y != b.values.end() && x->second.value == y->second.value && x->second.error == y->second.error;
    }
    if (rule["kind"] == "joint_reachable") return a.definition == b.definition;
    if (rule["kind"] == "mass") {
        if (a.definition->bodyMaterial != b.definition->bodyMaterial || a.definition->customMaterials.size() != b.definition->customMaterials.size()) return false;
        for (size_t i = 0; i < a.definition->customMaterials.size(); ++i) {
            const auto& x = a.definition->customMaterials[i]; const auto& y = b.definition->customMaterials[i];
            if (x.name != y.name || x.density != y.density) return false;
        }
    }
    std::set<std::string> selected;
    if (rule.contains("bodies")) for (const auto& id : rule["bodies"]) selected.insert(id.get<std::string>());
    if (rule.contains("body")) selected.insert(rule["body"]);
    for (const char* side : {"a", "b"}) if (rule.contains(side)) {
        if (rule[side].is_string()) selected.insert(rule[side]);
        else if (rule[side].contains("body")) selected.insert(rule[side]["body"]);
    }
    std::map<std::string, InterferenceItem> old, now;
    for (const auto& i : objects(a)) if (selected.empty() || selected.contains(i.object) || selected.contains(i.body)) old[i.object] = i;
    for (const auto& i : objects(b)) if (selected.empty() || selected.contains(i.object) || selected.contains(i.body)) now[i.object] = i;
    if (old.size() != now.size() || old.empty()) return false;
    for (const auto& [id, item] : now) {
        const auto it = old.find(id); if (it == old.end() || !item.local.IsEqual(it->second.local)) return false;
        for (int row = 1; row <= 3; ++row) for (int col = 1; col <= 4; ++col)
            if (item.place.Value(row, col) != it->second.place.Value(row, col)) return false;
    }
    return true;
}
struct Runner;
std::atomic<Runner*> existingRunner{nullptr};
struct Runner {
    std::mutex mutex;
    std::condition_variable wake;
    bool stop = false;
    std::map<std::string, RegenResultPtr> pending, previous;
    std::deque<std::string> order;
    std::map<std::string, Json> reports;
    std::string active;
    std::atomic<bool> cancel{false};
    std::thread worker;
    Runner() : worker([this] { run(); }) { existingRunner = this; }
    ~Runner() { existingRunner = nullptr; { std::lock_guard lock(mutex); stop = true; cancel = true; pending.clear(); } wake.notify_all(); worker.join(); }
    void run() {
        for (;;) {
            std::string scope; RegenResultPtr model, before; Json old;
            {
                std::unique_lock lock(mutex); wake.wait(lock, [&] { return stop || !pending.empty(); }); if (stop) return;
                while (!order.empty() && !pending.contains(order.front())) order.pop_front();
                scope = order.front(); order.pop_front(); model = std::move(pending.at(scope)); pending.erase(scope);
                active = scope; cancel = false; before = previous[scope]; old = reports[scope];
                reports[scope] = {{"state", "running"}, {"generation", model->generation}};
            }
            Json report = {{"state", "complete"}, {"generation", model->generation}, {"checks", Json::array()}};
            const auto started = std::chrono::steady_clock::now();
            try {
                cc::kernel::catchingFaults([&] {
                    const auto rs = rules(*model); validateDesignChecks(settings(*model));
                    const auto oldRules = before ? rules(*before) : Json::array();
                    for (size_t i = 0; i < rs.size() && !cancel; ++i) {
                        if (before && old.value("checks", Json::array()).size() > i && oldRules.size() > i && rs[i] == oldRules[i] && unaffected(*before, *model, rs[i])) {
                            auto row = old["checks"][i]; row["cached"] = true; report["checks"].push_back(std::move(row));
                        } else report["checks"].push_back(evaluate(*model, rs[i], &cancel));
                    }
                });
            } catch (const std::exception& e) { report["state"] = "error"; report["message"] = e.what(); }
            report["seconds"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            {
                std::lock_guard lock(mutex);
                if (!cancel && reports.contains(scope)) { reports[scope] = std::move(report); previous[scope] = std::move(model); }
                active.clear();
            }
        }
    }
};
Runner& runner() { static Runner r; return r; }
}

void validateDesignChecks(const Json& settings) {
    if (!settings.is_object() || !settings.value("rules", Json::array()).is_array()) throw std::runtime_error("design checks need a rules array");
    const auto rs = settings.value("rules", Json::array());
    if (rs.size() > 128) throw std::runtime_error("at most 128 design checks per document");
    if (settings.contains("automatic") && !settings["automatic"].is_boolean()) throw std::runtime_error("automatic must be true or false");
    std::set<std::string> names;
    for (const auto& r : rs) {
        if (!r.is_object()) throw std::runtime_error("a design check must be an object");
        const auto name = r.value("name", std::string()), kind = r.value("kind", std::string());
        if (name.empty() || name.size() > 128 || !names.insert(name).second) throw std::runtime_error("check names must be unique, nonempty, and at most 128 characters");
        if (!kinds.contains(kind)) throw std::runtime_error("unknown design check kind: " + kind);
        for (const char* key : {"enabled", "allow_assumed", "allow_approximate"})
            if (r.contains(key) && !r[key].is_boolean()) throw std::runtime_error(std::string(key) + " must be true or false");
        auto text = [&](const char* key) {
            if (!r.contains(key) || !r[key].is_string() || r[key].get<std::string>().empty()) throw std::runtime_error(std::string("check needs ") + key);
        };
        if (kind == "parameter") text("parameter");
        if (kind == "fixed_geometry") { text("body"); text("fingerprint"); }
        if (kind == "joint_reachable") {
            text("joint");
            if (!r.contains("value") || (!r["value"].is_number() && !r["value"].is_object()) || r["value"].empty()) throw std::runtime_error("joint check needs a target value");
            auto number = [](const Json& value) { return value.is_number() && std::isfinite(value.get<double>()); };
            if (r["value"].is_object()) { for (const auto& v : r["value"]) if (!number(v)) throw std::runtime_error("joint targets must be finite numbers"); }
            else if (!number(r["value"])) throw std::runtime_error("joint target must be finite");
        }
        if (kind == "clearance") { text("a"); text("b"); }
        if (kind == "distance") {
            for (const char* side : {"a", "b"})
                if (!r.contains(side) || !r[side].is_object() || !r[side].contains("body") || !r[side]["body"].is_string() || r[side].contains("kind") || r[side].contains("topo"))
                    throw std::runtime_error("distance check needs two saved references; use d.ref for face/edge/vertex picks");
            const auto metric = r.value("metric", std::string("distance"));
            if (metric != "distance" && metric != "center_distance" && metric != "angle") throw std::runtime_error("distance metric is distance, center_distance or angle");
        }
        if (r.contains("bodies") && (!r["bodies"].is_array() || std::any_of(r["bodies"].begin(), r["bodies"].end(), [](const auto& x) { return !x.is_string(); }))) throw std::runtime_error("bodies must be a list of body ids");
        for (const char* key : {"min", "max", "tolerance", "fallback_density"})
            if (r.contains(key) && (!r[key].is_number() || !std::isfinite(r[key].get<double>()))) throw std::runtime_error(std::string(key) + " must be finite");
        if (r.value("tolerance", 0.0) < 0 || r.value("fallback_density", 1.0) <= 0) throw std::runtime_error("invalid tolerance/density");
        if (r.contains("min") && r.contains("max") && r["min"].get<double>() > r["max"].get<double>()) throw std::runtime_error("check minimum exceeds maximum");
        if (kind != "fixed_geometry" && kind != "joint_reachable" && !r.contains("min") && !r.contains("max")) throw std::runtime_error("a numeric check needs a minimum or maximum");
    }
}
std::string checkedGeometryFingerprint(const RegenResult& model, const std::string& body) {
    const auto* b = model.finalState->body(body);
    if (!b) throw std::runtime_error("body no longer exists: " + body);
    // Hash an independent copy with transient kernel flags normalized. Meshing, export and reading a saved
    // B-rep may change these flags without changing any geometry. Never clear flags on the live/shared shape.
    std::string result;
    cc::kernel::catchingFaults([&] {
        const auto stored = cc::kernel::shapeToBlob(b->shape);
        auto copy = cc::kernel::shapeFromBlob(stored);
        TopTools_IndexedMapOfShape topology; TopExp::MapShapes(copy, topology);
        for (int i = 1; i <= topology.Extent(); ++i) {
            auto item = topology(i);
            item.Free(false); item.Modified(false); item.Checked(false); item.Orientable(false);
            item.Closed(false); item.Infinite(false); item.Convex(false);
        }
        result = fingerprint(cc::kernel::shapeToBlob(copy));
    });
    return result;
}
Json evaluateDesignChecks(const RegenResult& model, const std::atomic<bool>* cancel) {
    validateDesignChecks(settings(model));
    Json out = {{"generation", model.generation}, {"state", "complete"}, {"checks", Json::array()}};
    const auto started = std::chrono::steady_clock::now();
    for (const auto& rule : rules(model)) {
        if (cancel && cancel->load()) { out["state"] = "cancelled"; break; }
        out["checks"].push_back(evaluate(model, rule, cancel));
    }
    out["seconds"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); return out;
}
void scheduleDesignChecks(const std::string& scope, RegenResultPtr model, bool force) {
    if (!model) return;
    const auto config = settings(*model);
    if (!config.is_object() || (!force && (!config.contains("automatic") || config["automatic"] != true)) || !config.contains("rules") || !config["rules"].is_array() || config["rules"].empty()) {
        forgetDesignChecks(scope); return;
    }
    auto& r = runner(); std::lock_guard lock(r.mutex);
    // Bound retained snapshots even if a script opens hundreds of unshown files. Explicit run_checks still works.
    std::set<std::string> retained;
    for (const auto& [id, _] : r.previous) retained.insert(id);
    for (const auto& [id, _] : r.pending) retained.insert(id);
    if (!r.active.empty()) retained.insert(r.active);
    if (!retained.contains(scope) && retained.size() >= 32) {
        r.reports[scope] = {{"state", "deferred"}, {"generation", model->generation}, {"message", "Background check capacity reached. Run checks explicitly or close unused documents."}};
        return;
    }
    if (r.active == scope) r.cancel = true;
    if (!r.pending.contains(scope)) r.order.push_back(scope);
    r.pending[scope] = std::move(model);
    if (!r.reports.contains(scope)) r.reports[scope] = {{"state", "queued"}};
    r.wake.notify_one();
}
Json designCheckStatus(const std::string& scope) {
    auto& r = runner(); std::lock_guard lock(r.mutex);
    auto out = r.reports.contains(scope) ? r.reports[scope] : Json{{"state", "not_run"}};
    if (r.pending.contains(scope)) { out["state"] = "queued"; out["pending_generation"] = r.pending.at(scope)->generation; }
    return out;
}
void forgetDesignChecks(const std::string& scope) {
    auto* running = existingRunner.load(); if (!running) return;
    auto& r = *running; std::lock_guard lock(r.mutex);
    r.pending.erase(scope); r.previous.erase(scope); r.reports.erase(scope); if (r.active == scope) r.cancel = true;
}
}
