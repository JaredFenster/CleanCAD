#pragma once

// What's being worked out in the background, for the window's progress board: any thread starts a task, says how far it
// has got, and ends it; the window reads a snapshot a few times a second. Nothing here waits on anything.
//
//   ProgressTask scope("Rebuilding Bracket", 12);   // ended when it goes out of scope
//   scope.update(3, "Fillet1");                     // 3 of 12 done, on Fillet1 now

#include <cstdint>
#include <string>
#include <memory>
#include <atomic>
#include <string_view>
#include <vector>

namespace cc::doc {

struct ProgressState {
    uint64_t id = 0;
    std::string label;    // "Rebuilding Bracket", "Previewing Fillet"
    std::string detail;   // what it's on now ("Fillet1")
    int done = 0, total = 0;   // total 0: no telling how far
    double seconds = 0;   // since it began
    std::string kind;            // what sort of step `detail` is ("fillet", "combine"), if said
    double stepSeconds = 0;      // on `detail` so far
    std::string slowest;         // the longest step done so far, and how long it took
    double slowestSeconds = 0;
    bool stoppable = false;      // its step can be stopped by hand (requestStop), and whether that's been asked
    bool stopping = false;
};

class ProgressTask {
public:
    explicit ProgressTask(std::string label, int total = 0);
    ~ProgressTask();
    ProgressTask(const ProgressTask&) = delete;
    ProgressTask& operator=(const ProgressTask&) = delete;
    void update(int done, std::string detail, std::string kind = {});
    void setTotal(int total);
    // The step it's on can be stopped by hand from now on: the flag the work watches (requestStop sets it).
    std::shared_ptr<std::atomic<bool>> enableStop();
    static bool requestStop(uint64_t id);   // (the board's Stop) false: no such job, or it can't be stopped

    // Everything running now, oldest first.
    static std::vector<ProgressState> snapshot();

private:
    uint64_t m_id;
};

// A label for what this thread's next rebuilds are for (a dialog's preview), instead of "Rebuilding <design>".
class ProgressLabel {
public:
    explicit ProgressLabel(std::string label);
    ~ProgressLabel();
    static const std::string* current();

private:
    std::string m_label;
    const std::string* m_before;
};

// What the watched thread (the app's main thread) is in, for the stall watchdog's log (app/main.cpp: "main thread stalled
// 1840 ms in: python entry > op feature.add > wait for rebuild"): cheap labels round the suspects. On any other thread a
// scope costs a thread id compare and is left out.
//
//   StallScope scope("op", "feature.add");   // "op feature.add" while it lives
class StallScope {
public:
    explicit StallScope(const char* label, std::string_view detail = {});
    ~StallScope();
    StallScope(const StallScope&) = delete;
    StallScope& operator=(const StallScope&) = delete;

    static void watchThisThread();   // the thread whose scopes count (once, at start-up)
    static std::string current();    // "a > b > c", outermost first; "" outside every scope

    // The stalls the watchdog saw (ui_state()["stalls"]: tests check a long wait has none).
    struct Stall {
        int n = 0;   // its number (1 the first)
        double ms = 0;
        std::string in;
    };
    struct Stats {
        int count = 0;
        double longestMs = 0, lastMs = 0;
        std::string longestIn, lastIn;
        std::vector<Stall> recent;   // the last 32
    };
    static void record(double ms, std::string where);
    static Stats stats();
    // The watchdog's beat on the main thread (every 50 ms its event loop turns): counted, for tests that the loop kept turning.
    static void beat();
    static int64_t beats();

private:
    bool m_pushed = false;
};

} // namespace cc::doc
