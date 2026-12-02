#pragma once

// Embedded CPython for the app. Qt-free: the app wires the REPL / bridge fds into its event loop.
//
// Python runs on a thread of its own, the script thread (startScriptThread): it's initialised there, so in Python's eyes the
// script thread is the main thread (signals, _thread.interrupt_main, threading.main_thread() reach it), and
// every agent's entry runs there, one at a time (postScript): bridge and REPL entries, --exec, --python files, scripts and
// add-in commands. The app's main (GUI) thread never runs one; what an entry asks of the window (cc.app.*) or changes in a design
// the window shows is carried to the main thread and waited for (setMainPoster: cc::doc::setMainRunner, the GIL let go while
// it waits). The main thread takes the GIL only for a short call of its own (evalPythonString: listing the add-ins), or to run
// Python while the script thread waits on it (an add-in command a script clicked).
//
// Startup scripts may access the UI, so AppHooks and the initial document exist before startPython().

#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace cc::py {

struct PythonOptions {
    std::string programName = "cleancad";
    std::vector<std::string> extraPaths;   // prepended to sys.path (e.g. a venv's site-packages)
};

// ---- The script thread
void startScriptThread();
// A job for the script thread, after those before it; it runs holding the GIL (once Python has started there). entry: an agent's
// entry (the entry listener is told as it starts and ends: the window's busy state).
void postScript(std::function<void()> job, bool entry = true);
// A job, waited for: only where nothing the job does needs the main thread to answer (start-up, before the window).
void runScriptAndWait(std::function<void()> job);
bool scriptBusy();       // a job runs now
bool onScriptThread();
void dropQueuedScripts();   // the jobs not started yet (at the app's end)
// KeyboardInterrupt (exit: SystemExit) raised in the script thread's Python, where it runs bytecode next.
void interruptScript(bool exit = false);
// Ends the thread once its job is done (the queue dropped): Python is finalised there first.
void stopScriptThread();
void setEntryListener(std::function<void(bool running)> listener);   // called on the script thread
// Calls carried to the main thread: post(task) runs task(true) there soon (task(false) when the app is closing and won't).
// Sets cc::doc's main-thread runner: the caller's GIL let go while it waits.
void setMainPoster(std::function<void(std::function<void(bool run)>)> post, std::thread::id mainThread);

// ---- Python (the script thread's, but for the calls marked otherwise)
bool startPython(const PythonOptions& opts);   // on the script thread; holds the GIL on return
bool runPythonFile(const std::string& path);   // needs the GIL; prints tracebacks to stderr
bool runPythonString(const std::string& code);   // any thread: takes the GIL itself
// Evaluates an expression and returns it as an integer (fallback on any error, which is printed). Any thread.
long long evalPythonInt(const std::string& expression, long long fallback = -1);
// The same as text ("" on any error, which is printed). Any thread.
std::string evalPythonString(const std::string& expression);
// Calls module.function() with no arguments; false on an error (printed). Takes the GIL itself.
bool callPython(const char* module, const char* function);

// Optional registered event source: the fd to watch, -1 otherwise. Entries then run only inside
// automationDispatch(), on the script thread. Both take the GIL themselves.
int automationWaitingFd();
void automationDispatch();

bool pythonRunning();

} // namespace cc::py
