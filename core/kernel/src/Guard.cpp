// The guard process: a long-lived child (`cleancad-guard`) that runs fragile kernel ops. Each
// message is a u64 length and that many bytes, over the child's stdin / stdout. When the child
// dies (an OCCT segfault) or hangs, the request fails with a KernelError and the next request
// starts a new child.

#include "cc/kernel/Ops.h"
#include "cc/kernel/Faults.h"

#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace cc::kernel {

void markGuardProcess();

namespace {

std::atomic<int> g_enabled{-1};   // -1: from the environment
std::mutex g_mutex;
GuardStats g_stats;

std::string exeDir()
{
#ifdef _WIN32
    wchar_t buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(std::wstring(buf, n)).parent_path().string();
#else
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : p.parent_path().string();
#endif
}

#ifdef _WIN32
const char* kExeName = "cleancad-guard.exe";
#else
const char* kExeName = "cleancad-guard";
#endif

using Clock = std::chrono::steady_clock;

class Child {
public:
    ~Child() { stop(); }

    bool running() const
    {
#ifdef _WIN32
        return m_proc != nullptr;
#else
        return m_pid > 0;
#endif
    }

    void start(const std::string& exe)
    {
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr;
        if (!CreatePipe(&inR, &inW, &sa, 1 << 20) || !CreatePipe(&outR, &outW, &sa, 1 << 20))
            throw KernelError("guard: can't make pipes");
        SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = inR;
        si.hStdOutput = outW;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION pi{};
        std::wstring cmd = L"\"" + std::filesystem::path(exe).wstring() + L"\" --guard";
        const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                       nullptr, &si, &pi);
        CloseHandle(inR);
        CloseHandle(outW);
        if (!ok) {
            CloseHandle(inW);
            CloseHandle(outR);
            throw KernelError("guard: can't start " + exe);
        }
        CloseHandle(pi.hThread);
        m_proc = pi.hProcess;
        m_in = inW;
        m_out = outR;
#else
        int in[2], out[2];
        if (pipe(in) != 0 || pipe(out) != 0)
            throw KernelError("guard: can't make pipes");
        // A write to a dead child must fail, not kill us.
        struct sigaction old{};
        sigaction(SIGPIPE, nullptr, &old);
        if (old.sa_handler == SIG_DFL)
            signal(SIGPIPE, SIG_IGN);
        const pid_t pid = fork();
        if (pid < 0)
            throw KernelError("guard: can't fork");
        if (pid == 0) {
            dup2(in[0], 0);
            dup2(out[1], 1);
            for (int fd : {in[0], in[1], out[0], out[1]})
                close(fd);
            execl(exe.c_str(), exe.c_str(), "--guard", static_cast<char*>(nullptr));
            _exit(127);
        }
        close(in[0]);
        close(out[1]);
        fcntl(in[1], F_SETFD, FD_CLOEXEC);
        fcntl(out[0], F_SETFD, FD_CLOEXEC);
        m_pid = pid;
        m_in = in[1];
        m_out = out[0];
#endif
        ++g_stats.started;
    }

    void stop()
    {
#ifdef _WIN32
        if (m_in) CloseHandle(m_in);
        if (m_out) CloseHandle(m_out);
        if (m_proc) {
            if (WaitForSingleObject(m_proc, 200) != WAIT_OBJECT_0)
                TerminateProcess(m_proc, 1);
            CloseHandle(m_proc);
        }
        m_in = m_out = m_proc = nullptr;
#else
        if (m_in >= 0) close(m_in);
        if (m_out >= 0) close(m_out);
        if (m_pid > 0) {
            int status = 0;
            for (int i = 0; i < 20 && waitpid(m_pid, &status, WNOHANG) == 0; ++i)
                usleep(10000);
            if (waitpid(m_pid, &status, WNOHANG) == 0) {
                kill(m_pid, SIGKILL);
                waitpid(m_pid, &status, 0);
            }
        }
        m_in = m_out = -1;
        m_pid = -1;
#endif
    }

    // Kills a hung child.
    void kill9()
    {
#ifdef _WIN32
        if (m_proc)
            TerminateProcess(m_proc, 1);
#else
        if (m_pid > 0)
            kill(m_pid, SIGKILL);
#endif
        stop();
    }

    bool writeAll(const std::string& data)
    {
        size_t at = 0;
        while (at < data.size()) {
#ifdef _WIN32
            DWORD n = 0;
            const DWORD chunk = DWORD(std::min<size_t>(data.size() - at, 1 << 20));
            if (!WriteFile(m_in, data.data() + at, chunk, &n, nullptr) || n == 0)
                return false;
#else
            const ssize_t n = ::write(m_in, data.data() + at, data.size() - at);
            if (n <= 0) {
                if (n < 0 && errno == EINTR)
                    continue;
                return false;
            }
#endif
            at += size_t(n);
        }
        return true;
    }

    // 1: read, 0: the child died, -1: timed out.
    int readAll(char* buf, size_t len, Clock::time_point deadline)
    {
        size_t at = 0;
        while (at < len) {
            if (Clock::now() > deadline)
                return -1;
            if (cancelRequested())
                return -2;   // (no longer wanted: the child is stopped, cc/kernel/Faults.h)
#ifdef _WIN32
            DWORD avail = 0;
            if (!PeekNamedPipe(m_out, nullptr, 0, nullptr, &avail, nullptr))
                return 0;
            if (avail == 0) {
                if (WaitForSingleObject(m_proc, 1) == WAIT_OBJECT_0) {
                    if (!PeekNamedPipe(m_out, nullptr, 0, nullptr, &avail, nullptr) || avail == 0)
                        return 0;
                } else {
                    continue;
                }
            }
            DWORD n = 0;
            if (!ReadFile(m_out, buf + at, DWORD(std::min<size_t>(len - at, avail)), &n, nullptr) || n == 0)
                return 0;
            at += n;
#else
            pollfd p{m_out, POLLIN, 0};
            const int r = poll(&p, 1, 50);
            if (r < 0 && errno == EINTR)
                continue;
            if (r == 0)
                continue;
            const ssize_t n = ::read(m_out, buf + at, len - at);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return 0;
            at += size_t(n);
#endif
        }
        return 1;
    }

private:
#ifdef _WIN32
    HANDLE m_proc = nullptr, m_in = nullptr, m_out = nullptr;
#else
    pid_t m_pid = -1;
    int m_in = -1, m_out = -1;
#endif
};

Child& child()
{
    static Child c;
    return c;
}

} // namespace

void setGuardEnabled(bool on) { g_enabled = on ? 1 : 0; }

bool guardEnabled()
{
    if (g_enabled < 0) {
        const char* v = std::getenv("CLEANCAD_GUARD");
        g_enabled = (v && (std::strcmp(v, "0") == 0 || std::strcmp(v, "off") == 0)) ? 0 : 1;
    }
    return g_enabled == 1;
}

std::string guardExecutable()
{
    namespace fs = std::filesystem;
    if (const char* v = std::getenv("CLEANCAD_GUARD_EXE"); v && *v && fs::exists(v))
        return v;
    std::error_code ec;
    const fs::path here = fs::path(exeDir()) / kExeName;
    if (fs::exists(here, ec))
        return here.string();
#ifdef CC_GUARD_EXE
    if (fs::exists(CC_GUARD_EXE, ec))
        return CC_GUARD_EXE;
#endif
    return {};
}

GuardStats guardStats()
{
    std::lock_guard lock(g_mutex);
    return g_stats;
}

OpResult runGuarded(const OpRequest& req, double timeoutSeconds)
{
    if (!guardEnabled())
        return runOp(req);
    const std::string exe = guardExecutable();
    if (exe.empty()) {
        static std::once_flag once;
        std::call_once(once, [] { spdlog::warn("guard: no cleancad-guard executable; kernel ops run in-process"); });
        return runOp(req);
    }
    if (const char* t = std::getenv("CLEANCAD_GUARD_TIMEOUT"))
        timeoutSeconds = std::atof(t) > 0 ? std::atof(t) : timeoutSeconds;

    std::lock_guard lock(g_mutex);
    Child& c = child();
    const std::string msg = encodeRequest(req);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!c.running())
            c.start(exe);
        std::string frame;
        const uint64_t n = msg.size();
        frame.append(reinterpret_cast<const char*>(&n), 8);
        frame += msg;
        if (!c.writeAll(frame)) {
            c.stop();   // a child that died between requests: start a fresh one once
            continue;
        }
        const auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(
                                                 std::chrono::duration<double>(timeoutSeconds));
        uint64_t len = 0;
        int r = c.readAll(reinterpret_cast<char*>(&len), 8, deadline);
        std::string body;
        if (r == 1) {
            body.resize(size_t(len));
            r = c.readAll(body.data(), body.size(), deadline);
        }
        if (r == 1) {
            ++g_stats.served;
            return decodeResult(req, body);
        }
        if (r == -2) {
            c.kill9();
            throw Cancelled();
        }
        ++g_stats.crashed;
        if (r < 0) {
            c.kill9();
            throw KernelError(req.op + ": the kernel took longer than " + std::to_string(int(timeoutSeconds)) +
                              " s (stopped)");
        }
        c.stop();
        throw KernelError(req.op + ": the kernel crashed (contained in the guard process)");
    }
    throw KernelError(req.op + ": the guard process can't be reached");
}

// ---- The child -------------------------------------------------------------------------

int guardMain()
{
    markGuardProcess();
#ifdef _WIN32
    // A crash must end the process at once, not wait on an error dialog.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _setmode(_fileno(stdin), _O_BINARY);
    // The protocol gets its own handle; anything else printed goes to stderr.
    const int proto = _dup(_fileno(stdout));
    _setmode(proto, _O_BINARY);
    _dup2(_fileno(stderr), _fileno(stdout));
    auto writeOut = [&](const char* p, size_t n) {
        while (n) {
            const int w = _write(proto, p, unsigned(std::min<size_t>(n, 1 << 20)));
            if (w <= 0)
                return false;
            p += w;
            n -= size_t(w);
        }
        return true;
    };
    auto readIn = [&](char* p, size_t n) {
        while (n) {
            const int r = _read(_fileno(stdin), p, unsigned(std::min<size_t>(n, 1 << 20)));
            if (r <= 0)
                return false;
            p += r;
            n -= size_t(r);
        }
        return true;
    };
#else
    const int proto = dup(1);
    dup2(2, 1);
    auto writeOut = [&](const char* p, size_t n) {
        while (n) {
            const ssize_t w = ::write(proto, p, n);
            if (w <= 0) {
                if (w < 0 && errno == EINTR)
                    continue;
                return false;
            }
            p += w;
            n -= size_t(w);
        }
        return true;
    };
    auto readIn = [&](char* p, size_t n) {
        while (n) {
            const ssize_t r = ::read(0, p, n);
            if (r <= 0) {
                if (r < 0 && errno == EINTR)
                    continue;
                return false;
            }
            p += r;
            n -= size_t(r);
        }
        return true;
    };
#endif
    for (;;) {
        uint64_t len = 0;
        if (!readIn(reinterpret_cast<char*>(&len), 8))
            return 0;   // the parent went away
        std::string msg(size_t(len), '\0');
        if (!readIn(msg.data(), msg.size()))
            return 0;
        OpRequest req;
        OpResult res;
        std::string error;
        try {
            req = decodeRequest(msg);
            res = runOp(req);
        } catch (const std::exception& e) {
            error = e.what();
        }
        std::string out;
        try {
            out = encodeResult(req, res, error);
        } catch (const std::exception& e) {
            out = encodeResult(req, {}, std::string("guard: ") + e.what());
        }
        const uint64_t n = out.size();
        if (!writeOut(reinterpret_cast<const char*>(&n), 8) || !writeOut(out.data(), out.size()))
            return 0;
    }
}

} // namespace cc::kernel
