// A hardware fault inside the kernel comes out as an exception (cc/kernel/Faults.h), not the end of the process: a program of
// its own, not a Catch2 test (Catch2's own handler takes hardware faults before any frame sees them). Windows only. OCCT's
// sweep faulted on a regeneration thread (an access violation in BRepFill_Pipe) and took every unsaved design with it.
#include "cc/doc/Document.h"
#include "cc/doc/Regen.h"
#include "cc/kernel/Faults.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using namespace cc::doc;

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok)
        ++failures;
}

Json line(const char* x0, const char* y0, const char* x1, const char* y1, const char* id)
{
    return {{"id", id}, {"type", "line"}, {"p0", {x0, y0}}, {"p1", {x1, y1}}};
}

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    cc::kernel::installFaultHandling();

    // On a thread of its own, as the regeneration worker is.
    std::string what;
    std::thread t([&] {
        try {
            cc::kernel::catchingFaults([] { *static_cast<volatile int*>(nullptr) = 1; });
        } catch (const cc::kernel::KernelFault& e) {
            what = e.what();
        }
    });
    t.join();
    check(what.find("access violation") != std::string::npos, "an access violation on a thread is a KernelFault");

    // Long work run through Regenerator::runPumping (describe, measure, interference, exports: module.cpp's offMain): an error
    // the caller gets.
    std::string pumped;
    try {
        Regenerator::runPumping([] { *static_cast<volatile int*>(nullptr) = 1; }, "a test");
    } catch (const std::exception& e) {
        pumped = e.what();
    }
    check(pumped.find("access violation") != std::string::npos, "long work's fault is the caller's error");

    // In a feature's build: that feature red, the design going on.
    _putenv_s("CLEANCAD_TEST_KERNEL_FAULT", "Extrude1");
    Document doc;
    doc.apply("param.add", {{"name", "t"}, {"expression", "5 mm"}});
    Json sketch = {{"type", "sketch"},
                   {"data", {{"plane", "XY"},
                             {"curves", Json::array({line("0", "0", "40", "0", "c1"), line("40", "0", "40", "20", "c2"),
                                                     line("40", "20", "0", "20", "c3"), line("0", "20", "0", "0", "c4")})}}}};
    doc.apply("feature.add", sketch);
    doc.apply("feature.add", {{"type", "extrude"}, {"data", {{"profiles", {{"sketch", "Sketch1"}}}, {"distance", "t"}}}});
    RegenResultPtr r = doc.result();
    _putenv_s("CLEANCAD_TEST_KERNEL_FAULT", "");
    const bool two = r && r->records.size() == 2;
    check(two, "both features have records");
    if (two) {
        check(r->records[0].status != FeatureRecord::Status::Error, "the sketch built");
        check(r->records[1].status == FeatureRecord::Status::Error, "the faulting extrude is an error");
        check(!r->records[1].messages.empty() && r->records[1].messages[0].find("access violation") != std::string::npos,
              "its message says it was the kernel crashing");
    }
    doc.apply("param.set", {{"name", "t"}, {"expression", "6 mm"}});
    r = doc.result();
    check(r && r->errorCount() == 0 && r->finalState->bodies.size() == 1, "the next change builds it");
    std::printf("%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
