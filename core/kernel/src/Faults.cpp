#include "cc/kernel/Faults.h"

#include <cstdio>

#ifdef _WIN32
#include <windows.h>
#include <eh.h>

#include <OSD.hxx>
#endif

#include <Message_ProgressIndicator.hxx>
#include <Message_ProgressScope.hxx>

namespace cc::kernel {

namespace {
thread_local std::shared_ptr<const std::function<bool()>> t_cancel;

class BreakIndicator : public Message_ProgressIndicator {
public:
    explicit BreakIndicator(std::shared_ptr<const std::function<bool()>> check) : m_check(std::move(check)) {}
    bool UserBreak() override { return m_check && (*m_check)(); }   // (OCCT's worker threads ask too: the check is ours)
    void Show(const Message_ProgressScope&, const bool) override {}

private:
    std::shared_ptr<const std::function<bool()>> m_check;
};
} // namespace

CancelScope::CancelScope(std::function<bool()> cancelled)
    : m_previous(t_cancel)
{
    t_cancel = std::make_shared<const std::function<bool()>>(std::move(cancelled));
}

CancelScope::~CancelScope()
{
    t_cancel = m_previous;
}

bool cancelRequested()
{
    return t_cancel && (*t_cancel)();
}

struct CancelProgress::Data {
    Handle(BreakIndicator) indicator;
};

CancelProgress::CancelProgress()
    : m_data(std::make_shared<Data>())
{
    m_data->indicator = new BreakIndicator(t_cancel);
}

Message_ProgressRange CancelProgress::range()
{
    return m_data->indicator->Start();
}

#ifdef _WIN32

namespace {

const char* faultName(unsigned code)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_IN_PAGE_ERROR: return "page error";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer division by zero";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "misaligned data";
    default: return nullptr;
    }
}

void translate(unsigned code, EXCEPTION_POINTERS*)
{
    // Only faults the work can be abandoned after. A stack overflow (the guard page is gone), a breakpoint, a C++ exception
    // and the rest go on as they would have.
    if (const char* name = faultName(code)) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "0x%08X", code);
        throw KernelFault(std::string("the geometry kernel crashed on this (") + name + ", " + buf +
                              "): left out, the rest of the design is unharmed",
                          code);
    }
}

} // namespace

void catchingFaults(const std::function<void()>& fn)
{
    // Thread-local; put back as it was (OCCT's own, or none) whatever happens. No try block here: the translator is called by
    // the frame that catches, which must be compiled /EHa (Regen.cpp, Sweep.cpp: core/doc/CMakeLists.txt). A /EHa try here as
    // well had the fault go uncaught (tried: both /EHa, the process ended).
    struct Restore {
        _se_translator_function previous;
        ~Restore() { _set_se_translator(previous); }
    } restore{_set_se_translator(translate)};
    fn();
}

void installFaultHandling()
{
    // OSD::SetSignal sets OCCT's mode, which its pool threads take on (OSD_ThreadPool: SetThreadLocalSignal(SignalMode())),
    // and its own unhandled-exception filter, which would stand in for Windows' error reporting: that one is put back.
    LPTOP_LEVEL_EXCEPTION_FILTER previous = SetUnhandledExceptionFilter(nullptr);
    OSD::SetSignal(OSD_SignalMode_Set, false);
    SetUnhandledExceptionFilter(previous);
}

#else

void catchingFaults(const std::function<void()>& fn)
{
    fn();
}

void installFaultHandling() {}

#endif

} // namespace cc::kernel
