#pragma once

// The app's main thread owns what its window shows. A design the window shows (Document::setMainOwned) is changed only there:
// a call from another thread (a script's entry, on the app's script thread: cc/py/Embed.h) that changes it, or reads what only
// the main thread keeps (the undo history, the live assembly), is carried to the main thread and waited for; reading what it
// has built (definition(), result(), a RegenResult's shapes) goes on where it's asked, the main thread free meanwhile. The app
// sets the runner; without one (headless, tests, the Python extension) everything runs where it's called.

#include <exception>
#include <functional>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>

namespace cc::doc {

class Document;
// An entry may reserve the shown documents it works on. Thread-local: regeneration workers and the user's UI do not
// acquire reservations. Called before an off-thread document operation (and before waiting for its geometry).
using DocumentAccessHook = std::function<void(const Document&)>;
void setDocumentAccessHook(DocumentAccessHook hook);
void accessDocument(const Document& document);

// Runs fn on the main thread and returns once it has (what it throws is thrown here). `what` names it for the stall watchdog.
using MainRunner = std::function<void(const std::function<void()>& fn, const char* what)>;
// Runs fn on the main thread soon, in order with what the runner carries there; returns at once.
using MainPoster = std::function<void(std::function<void()> fn)>;
void setMainRunner(MainRunner run, MainPoster post, std::thread::id mainThread);
bool hasMainRunner();
// Is this the main thread (or is there no runner: then every thread is)?
bool onMainThread();
// fn on the main thread: here if this is it (or there's no runner), else carried there and waited for.
void runOnMain(const std::function<void()>& fn, const char* what = "");
// fn on the main thread: here and now if this is it (or there's no runner), else soon there, not waited for (nothing comes back:
// what it throws is dropped).
void postOnMain(std::function<void()> fn);

// A thread off the main one about to block (a rebuild waited for: Regenerator::waitFor): the app lets that thread's other
// claims go meanwhile (the Python GIL: other Python threads, and the main thread, may need it). Set once by the app.
using BlockingHook = std::function<void(const std::function<void()>& wait)>;
void setBlockingHook(BlockingHook hook);
void blocking(const std::function<void()>& wait);   // wait() through the hook, if any

template <typename F>
auto onMain(F&& fn, const char* what = "") -> decltype(fn())
{
    using R = decltype(fn());
    if (onMainThread())
        return fn();
    if constexpr (std::is_void_v<R>) {
        runOnMain(fn, what);
    } else {
        std::optional<std::decay_t<R>> out;
        runOnMain([&] { out.emplace(fn()); }, what);
        return std::move(*out);
    }
}

} // namespace cc::doc
