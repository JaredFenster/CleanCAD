#include "cc/doc/Progress.h"

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>

namespace cc::doc {

namespace {

struct Entry {
    std::string label, detail;
    int done = 0, total = 0;
    std::chrono::steady_clock::time_point started;
    std::string kind;
    std::chrono::steady_clock::time_point stepStarted;
    std::string slowest;
    double slowestSeconds = 0;
    std::shared_ptr<std::atomic<bool>> stop;
};

std::mutex g_mutex;
std::map<uint64_t, Entry> g_tasks;
std::atomic<uint64_t> g_next{1};
thread_local const std::string* t_label = nullptr;

} // namespace

ProgressTask::ProgressTask(std::string label, int total)
    : m_id(g_next++)
{
    std::lock_guard lock(g_mutex);
    const auto now = std::chrono::steady_clock::now();
    Entry e;
    e.label = std::move(label);
    e.total = total;
    e.started = now;
    e.stepStarted = now;
    g_tasks[m_id] = std::move(e);
}

ProgressTask::~ProgressTask()
{
    std::lock_guard lock(g_mutex);
    g_tasks.erase(m_id);
}

void ProgressTask::update(int done, std::string detail, std::string kind)
{
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(g_mutex);
    if (auto it = g_tasks.find(m_id); it != g_tasks.end()) {
        Entry& e = it->second;
        if (detail != e.detail || done != e.done) {
            // The step before is done: the slowest so far?
            const double took = std::chrono::duration<double>(now - e.stepStarted).count();
            if (!e.detail.empty() && took > e.slowestSeconds) {
                e.slowestSeconds = took;
                e.slowest = e.detail;
            }
            e.stepStarted = now;
        }
        e.done = done;
        e.detail = std::move(detail);
        e.kind = std::move(kind);
    }
}

std::shared_ptr<std::atomic<bool>> ProgressTask::enableStop()
{
    std::lock_guard lock(g_mutex);
    auto it = g_tasks.find(m_id);
    if (it == g_tasks.end())
        return std::make_shared<std::atomic<bool>>(false);
    if (!it->second.stop)
        it->second.stop = std::make_shared<std::atomic<bool>>(false);
    return it->second.stop;
}

bool ProgressTask::requestStop(uint64_t id)
{
    std::lock_guard lock(g_mutex);
    const auto it = g_tasks.find(id);
    if (it == g_tasks.end() || !it->second.stop)
        return false;
    *it->second.stop = true;
    return true;
}

void ProgressTask::setTotal(int total)
{
    std::lock_guard lock(g_mutex);
    if (auto it = g_tasks.find(m_id); it != g_tasks.end())
        it->second.total = total;
}

std::vector<ProgressState> ProgressTask::snapshot()
{
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(g_mutex);
    std::vector<ProgressState> out;
    for (const auto& [id, e] : g_tasks)
        out.push_back({id, e.label, e.detail, e.done, e.total, std::chrono::duration<double>(now - e.started).count(), e.kind,
                       std::chrono::duration<double>(now - e.stepStarted).count(), e.slowest, e.slowestSeconds,
                       static_cast<bool>(e.stop), e.stop && e.stop->load()});
    return out;
}

ProgressLabel::ProgressLabel(std::string label)
    : m_label(std::move(label))
    , m_before(t_label)
{
    t_label = &m_label;
}

ProgressLabel::~ProgressLabel()
{
    t_label = m_before;
}

const std::string* ProgressLabel::current()
{
    return t_label;
}

namespace {
std::mutex g_stallMutex;
std::vector<std::string> g_stallStack;
thread_local bool t_stallWatched = false;
} // namespace

void StallScope::watchThisThread()
{
    t_stallWatched = true;
}

StallScope::StallScope(const char* label, std::string_view detail)
{
    if (!t_stallWatched)
        return;
    std::string text(label);
    if (!detail.empty()) {
        text += ' ';
        text.append(detail.substr(0, 120));
    }
    std::lock_guard lock(g_stallMutex);
    g_stallStack.push_back(std::move(text));
    m_pushed = true;
}

StallScope::~StallScope()
{
    if (!m_pushed)
        return;
    std::lock_guard lock(g_stallMutex);
    if (!g_stallStack.empty())
        g_stallStack.pop_back();
}

namespace {
StallScope::Stats g_stallStats;
std::atomic<int64_t> g_beats{0};
} // namespace

void StallScope::beat()
{
    ++g_beats;
}

int64_t StallScope::beats()
{
    return g_beats;
}

void StallScope::record(double ms, std::string where)
{
    std::lock_guard lock(g_stallMutex);
    ++g_stallStats.count;
    g_stallStats.lastMs = ms;
    g_stallStats.lastIn = where;
    g_stallStats.recent.push_back({g_stallStats.count, ms, where});
    if (g_stallStats.recent.size() > 32)
        g_stallStats.recent.erase(g_stallStats.recent.begin());
    if (ms > g_stallStats.longestMs) {
        g_stallStats.longestMs = ms;
        g_stallStats.longestIn = std::move(where);
    }
}

StallScope::Stats StallScope::stats()
{
    std::lock_guard lock(g_stallMutex);
    return g_stallStats;
}

std::string StallScope::current()
{
    std::lock_guard lock(g_stallMutex);
    std::string out;
    for (const std::string& s : g_stallStack) {
        if (!out.empty())
            out += " > ";
        out += s;
    }
    return out;
}

} // namespace cc::doc
