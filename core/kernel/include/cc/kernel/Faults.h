#pragma once

// Keeping the app alive through the geometry kernel's own failures.
//
// OCCT sometimes faults outright on input it can't handle (an access violation inside BRepFill_Pipe on a sweep), and a fault
// on a regeneration thread ended the whole app: every unsaved design with it. catchingFaults() runs a piece of kernel work so
// that such a fault comes out as a KernelFault exception instead (Windows: a structured exception translated while it runs),
// and the feature that hit it turns red like any other failure. Elsewhere it runs the work as it is.
//
// (That sweep: BRepFill_Pipe::MakeSolid reads a section face it never built, `myFaces->Value(ii, jj).ShapeType()` on a null
// shape, BRepFill_Pipe.cxx:809 in OCCT 8.0.1. Deterministic for those inputs on Windows; Linux's arithmetic got past it.)

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

#include <Message_ProgressRange.hxx>

namespace cc::kernel {

struct KernelFault : std::runtime_error {
    explicit KernelFault(const std::string& what, unsigned code = 0) : std::runtime_error(what), code(code) {}
    unsigned code;
};

// Runs fn; a hardware fault inside it (Windows) throws KernelFault ("the geometry kernel crashed ... (access violation)").
void catchingFaults(const std::function<void()>& fn);

// At start-up: OCCT's own worker threads (its thread pool, a parallel boolean's) translate faults too, handing them back to
// the thread that started the job. Windows only; the process's unhandled-exception filter (crash dumps) is kept.
void installFaultHandling();

// Stopping long kernel work part-way. A regeneration nobody waits for any more (a newer one asked for, its design closed, the
// feature stopped by hand) finished the 20 s boolean it was in before it looked; now OCCT's own progress user-break asks.
//   CancelScope scope([&] { return superseded(); });   // this thread's kernel work, while it lives, asks that
//   CancelProgress p; alg->Build(p.range());          // (any thread: the answer is taken when p is made)
//   if (cancelRequested()) throw Cancelled();
struct Cancelled : std::runtime_error {
    Cancelled() : std::runtime_error("stopped: no longer wanted") {}
};
class CancelScope {
public:
    explicit CancelScope(std::function<bool()> cancelled);
    ~CancelScope();
    CancelScope(const CancelScope&) = delete;
    CancelScope& operator=(const CancelScope&) = delete;

private:
    std::shared_ptr<const std::function<bool()>> m_previous;
};
bool cancelRequested();   // the calling thread's innermost scope's answer (none: false)
class CancelProgress {
public:
    CancelProgress();
    Message_ProgressRange range();   // for Build(...): breaks once the scope (as it was when this was made) says so

private:
    struct Data;
    std::shared_ptr<Data> m_data;
};

} // namespace cc::kernel
