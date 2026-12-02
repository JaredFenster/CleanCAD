#include "cc/doc/AgentReservations.h"
#include "cc/doc/Document.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <map>
#include <mutex>
#include <set>

namespace cc::doc {
namespace {
struct Session { std::string name; bool running = false; };
struct Lease {
    std::weak_ptr<const Document> document;
    std::string owner;
    std::set<std::string> paths;
};
std::mutex mutex;
std::map<std::string, Session> sessions;
std::vector<Lease> leases;
std::atomic<uint64_t> revision{0};
thread_local std::string agent;
std::string active;

std::string pathKey(const std::filesystem::path& path)
{
    if (path.empty()) return {};
    std::error_code ec;
    auto p = std::filesystem::weakly_canonical(path, ec);
    if (ec) p = std::filesystem::absolute(path).lexically_normal();
    std::string key = p.generic_string();
#ifdef _WIN32
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
    return key;
}
void prune()
{
    const auto before = leases.size();
    std::erase_if(leases, [](const Lease& lease) { return lease.document.expired(); });
    if (leases.size() != before) ++revision;
}
bool matches(const Lease& lease, const Document& doc, const std::string& path)
{
    const auto held = lease.document.lock();
    return held && (held.get() == &doc || (!path.empty() && (lease.paths.count(path) || pathKey(held->path()) == path)));
}
nlohmann::json describe(const Lease& lease)
{
    const auto doc = lease.document.lock();
    if (!doc) return nullptr;
    const auto& session = sessions.at(lease.owner);
    return {{"owner",lease.owner},{"agent",session.name},{"running",session.running},
            {"name",doc->definition()->name},{"uuid",doc->definition()->uuid},{"path",doc->path().string()},
            {"paths",lease.paths},{"modified",doc->modified()},{"generation",doc->generation()}};
}
}

void beginAgentEntry(const std::string& id, const std::string& name)
{
    if (id.empty()) throw OpError("agent session needs an id");
    std::lock_guard lock(mutex);
    if (!active.empty()) throw OpError("another agent entry is already running");
    auto [it, inserted] = sessions.try_emplace(id, Session{name.empty() ? "Agent" : name, false});
    it->second.running = true;
    agent = active = id;
    ++revision;
}
void endAgentEntry()
{
    std::lock_guard lock(mutex);
    if (const auto it = sessions.find(agent); it != sessions.end()) it->second.running = false;
    if (active == agent) active.clear();
    agent.clear();
    ++revision;
}
std::string currentAgent() { return agent; }
std::string runningAgent() { std::lock_guard lock(mutex); return active; }
void nameAgent(const std::string& name)
{
    if (name.empty() || name.size() > 120 || std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; }))
        throw OpError("agent name needs 1 to 120 printable bytes");
    std::lock_guard lock(mutex);
    if (agent.empty()) throw OpError("this code is not running in an agent REPL session");
    sessions.at(agent).name = name;
    ++revision;
}
void reserveAgentDocument(const Document& doc, const std::filesystem::path& destination, const std::string& owner)
{
    if (doc.readOnly()) return;
    const std::string id = owner.empty() ? agent : owner;
    if (id.empty()) {
        // GUI Save As and reference-update writers have no REPL TLS. They must not overwrite another reserved document.
        // Saving the shown reserved document itself is already authorized by the UI's entry/close guards.
        if (!destination.empty()) {
            const auto to = pathKey(destination);
            std::lock_guard lock(mutex);
            prune();
            for (const auto& lease : leases)
                if (const auto held = lease.document.lock(); held && held.get() != &doc && matches(lease, doc, to))
                    throw OpError(destination.filename().string() + " is reserved by " + sessions.at(lease.owner).name +
                                  "; release it before saving over this file");
        }
        return; // Ordinary UI/scripts keep their existing per-entry protection.
    }
    if (destination.empty()) {
        std::lock_guard lock(mutex);
        // Geometry reads repeatedly visit the same document. Avoid filesystem canonicalization on that hot path.
        for (const auto& lease : leases)
            if (lease.owner == id && lease.document.lock().get() == &doc) return;
    }
    const std::string path = pathKey(doc.path()), to = pathKey(destination);
    std::lock_guard lock(mutex);
    prune();
    if (!sessions.count(id)) throw OpError("agent session has disconnected");
    for (const auto& lease : leases)
        if (lease.owner != id && (matches(lease, doc, path) || (!to.empty() && matches(lease, doc, to))))
            throw OpError(doc.definition()->name + " is reserved by " + sessions.at(lease.owner).name +
                          "; that agent must release it before another REPL can work on it");
    auto found = std::find_if(leases.begin(), leases.end(), [&](const Lease& lease) {
        return lease.owner == id && lease.document.lock().get() == &doc;
    });
    if (found == leases.end()) {
        if (doc.weak_from_this().expired()) return;
        leases.push_back({doc.weak_from_this(),id,{}});
        found = std::prev(leases.end());
        ++revision;
    }
    if (!path.empty() && found->paths.insert(path).second) ++revision;
    if (!to.empty() && found->paths.insert(to).second) ++revision;
}
void checkAgentPath(const std::filesystem::path& file)
{
    if (agent.empty()) return;
    const auto path = pathKey(file);
    std::lock_guard lock(mutex);
    prune();
    for (const auto& lease : leases)
        if (lease.owner != agent) if (const auto held = lease.document.lock(); held &&
            (lease.paths.count(path) || pathKey(held->path()) == path))
            throw OpError(file.filename().string() + " is reserved by " + sessions.at(lease.owner).name +
                          "; that agent must release it before another REPL can work on it");
}
void releaseAgentDocuments(const std::string& owner, const Document* document)
{
    const std::string id = owner.empty() ? agent : owner;
    if (id.empty()) throw OpError("this code is not running in an agent REPL session");
    if (document && document->readOnly()) return; // A snapshot's source path must not release an editable handle's lease.
    const std::string path = document ? pathKey(document->path()) : std::string();
    std::unique_lock lock(mutex);
    prune();
    const auto selected = [&](const Lease& lease) { return lease.owner == id && (!document || matches(lease,*document,path)); };
    if (const auto it = sessions.find(id); it != sessions.end() && it->second.running && agent != id)
        throw OpError("wait for this agent's entry to finish before releasing its reservation");
    std::vector<std::shared_ptr<const Document>> documents;
    for (const auto& lease : leases)
        if (selected(lease)) if (auto doc = lease.document.lock()) documents.push_back(std::move(doc));
    // Document queries may marshal to the window or re-enter the reservation guard. Never hold our lock over them.
    lock.unlock();
    for (const auto& doc : documents)
        if (doc->inTransaction()) throw OpError("finish the transaction/batch before releasing " + doc->definition()->name);
    lock.lock();
    if (const auto it = sessions.find(id); it != sessions.end() && it->second.running && agent != id)
        throw OpError("wait for this agent's entry to finish before releasing its reservation");
    std::erase_if(leases, selected);
    ++revision;
}
void disconnectAgent(const std::string& owner)
{
    std::vector<std::shared_ptr<Document>> documents;
    {
        std::lock_guard lock(mutex);
        const auto it = sessions.find(owner);
        if (it == sessions.end()) return;
        if (it->second.running) throw OpError("cannot disconnect a running agent until its entry ends");
        for (const auto& lease : leases)
            if (lease.owner == owner) if (auto doc = lease.document.lock()) documents.push_back(std::const_pointer_cast<Document>(doc));
    }
    const auto previous = agent;
    agent = owner;
    try {
        for (auto& doc : documents) if (doc->inTransaction()) doc->abortTransaction();
    } catch (...) {
        agent = previous;
        throw;
    }
    agent = previous;
    std::lock_guard lock(mutex);
    std::erase_if(leases,[&](const Lease& lease) { return lease.owner == owner; });
    sessions.erase(owner);
    ++revision;
}
nlohmann::json agentReservations()
{
    std::lock_guard lock(mutex);
    prune();
    auto out = nlohmann::json::array();
    for (const auto& lease : leases) out.push_back(describe(lease));
    return out;
}
nlohmann::json agentReservation(const Document& document)
{
    std::lock_guard lock(mutex);
    prune();
    if (leases.empty()) return nullptr;
    for (const auto& lease : leases) if (lease.document.lock().get() == &document) return describe(lease);
    const std::string path = pathKey(document.path());
    for (const auto& lease : leases) if (matches(lease,document,path)) return describe(lease);
    return nullptr;
}
nlohmann::json agentSession()
{
    std::lock_guard lock(mutex);
    if (agent.empty()) return nullptr;
    auto out = nlohmann::json{{"id",agent},{"name",sessions.at(agent).name},{"documents",nlohmann::json::array()}};
    prune();
    for (const auto& lease : leases) if (lease.owner == agent) out["documents"].push_back(describe(lease));
    return out;
}
uint64_t agentReservationRevision() { return revision.load(); }
} // namespace cc::doc
