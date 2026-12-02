#include "cc/doc/MainThread.h"
#include "cc/doc/AgentReservations.h"
#include "cc/doc/Document.h"

#include <atomic>
#include <memory>

namespace cc::doc {

namespace {

thread_local DocumentAccessHook documentAccess;

struct Runner {
    MainRunner run;
    MainPoster post;
    std::thread::id main;
};

// Set at the app's start (before any other thread asks) and cleared at its end (after they're gone); read lock-free.
std::atomic<std::shared_ptr<const Runner>>& runner()
{
    static std::atomic<std::shared_ptr<const Runner>> r;
    return r;
}

std::atomic<std::shared_ptr<const BlockingHook>>& blockingHook()
{
    static std::atomic<std::shared_ptr<const BlockingHook>> h;
    return h;
}

} // namespace

void setDocumentAccessHook(DocumentAccessHook hook)
{
    documentAccess = std::move(hook);
}

void accessDocument(const Document& document)
{
    if (document.readOnly())
        return;
    if (documentAccess)
        documentAccess(document);
    reserveAgentDocument(document);
}

void setMainRunner(MainRunner run, MainPoster post, std::thread::id mainThread)
{
    runner().store(run ? std::make_shared<const Runner>(Runner{std::move(run), std::move(post), mainThread}) : nullptr);
}

bool hasMainRunner()
{
    return runner().load() != nullptr;
}

bool onMainThread()
{
    const auto r = runner().load();
    return !r || std::this_thread::get_id() == r->main;
}

void runOnMain(const std::function<void()>& fn, const char* what)
{
    const auto r = runner().load();
    if (!r || std::this_thread::get_id() == r->main) {
        fn();
        return;
    }
    r->run(fn, what ? what : "");
}

void postOnMain(std::function<void()> fn)
{
    const auto r = runner().load();
    if (!r || std::this_thread::get_id() == r->main || !r->post) {
        fn();
        return;
    }
    r->post(std::move(fn));
}

void setBlockingHook(BlockingHook hook)
{
    blockingHook().store(hook ? std::make_shared<const BlockingHook>(std::move(hook)) : nullptr);
}

void blocking(const std::function<void()>& wait)
{
    const auto h = blockingHook().load();
    if (h && *h)
        (*h)(wait);
    else
        wait();
}

} // namespace cc::doc
