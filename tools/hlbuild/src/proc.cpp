#include "proc.h"
#include "target.h"
#include <chrono>
#include <cstdlib>
#include <map>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace hl {

std::optional<std::string> which(const std::string& name) {
    const char* path = std::getenv("PATH");
    if (!path) return std::nullopt;
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif
    std::string p = path;
    size_t a = 0;
    while (a <= p.size()) {
        size_t z = p.find(sep, a);
        if (z == std::string::npos) z = p.size();
        std::string dir = p.substr(a, z - a);
        if (!dir.empty()) {
            fs::path c = utf8_path(dir) / utf8_path(name);
            if (is_program(c)) return path_utf8(c);
        }
        a = z + 1;
    }
    return std::nullopt;
}

bool run_ok(const Command& cmd) {
    RunResult r = run(cmd);
    return r.code && *r.code == 0;
}

#ifdef _WIN32

static std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// one argument as CommandLineToArgvW reads it back
static std::wstring quote_arg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring o = L"\"";
    for (size_t i = 0; i < a.size(); i++) {
        size_t back = 0;
        while (i < a.size() && a[i] == L'\\') { back++; i++; }
        if (i == a.size()) { o.append(back * 2, L'\\'); break; }
        if (a[i] == L'"') { o.append(back * 2 + 1, L'\\'); o += L'"'; }
        else { o.append(back, L'\\'); o += a[i]; }
    }
    return o + L"\"";
}

static std::wstring upper(std::wstring s) { for (auto& c : s) c = (wchar_t)towupper(c); return s; }

RunResult run(const Command& cmd, std::optional<uint64_t> limit) {
    auto t0 = std::chrono::steady_clock::now();
    auto secs = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    auto fail = [&](const std::string& why) { return RunResult{-1, cmd.program + ": " + why, 0.0}; };
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return fail("cannot make a pipe");
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    std::wstring cl = quote_arg(widen(cmd.program));
    for (auto& a : cmd.args) cl += L" " + quote_arg(widen(a));
    // the environment: this process's, with the changes
    std::map<std::wstring, std::pair<std::wstring, std::wstring>> envm; // upper name -> (name, value)
    if (wchar_t* blk = GetEnvironmentStringsW()) {
        for (wchar_t* p = blk; *p; p += wcslen(p) + 1) {
            std::wstring kv = p;
            size_t eq = kv.find(L'=', 1);
            if (eq == std::wstring::npos) continue;
            envm[upper(kv.substr(0, eq))] = {kv.substr(0, eq), kv.substr(eq + 1)};
        }
        FreeEnvironmentStringsW(blk);
    }
    for (auto& [k, v] : cmd.env) {
        std::wstring wk = widen(k);
        if (v) envm[upper(wk)] = {wk, widen(*v)};
        else envm.erase(upper(wk));
    }
    std::wstring block;
    for (auto& [u, nv] : envm) { block += nv.first + L"=" + nv.second; block += L'\0'; }
    block += L'\0';
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring wcwd = cmd.cwd ? cmd.cwd->wstring() : L"";
    BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, block.data(), cmd.cwd ? wcwd.c_str() : nullptr, &si, &pi);
    DWORD err = GetLastError();
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        CloseHandle(rd);
        return fail("cannot start (error " + std::to_string(err) + ")");
    }
    std::string out;
    std::thread reader([&] {
        char buf[8192];
        DWORD n;
        while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n) out.append(buf, n);
    });
    std::optional<int> code;
    for (;;) {
        DWORD w = WaitForSingleObject(pi.hProcess, 20);
        if (w == WAIT_OBJECT_0) {
            DWORD ec = 0;
            GetExitCodeProcess(pi.hProcess, &ec);
            code = (int)ec;
            break;
        }
        if (limit && secs() >= (double)*limit) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, INFINITE);
            break;
        }
    }
    reader.join();
    CloseHandle(rd);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return {code, out, secs()};
}

#else

RunResult run(const Command& cmd, std::optional<uint64_t> limit) {
    auto t0 = std::chrono::steady_clock::now();
    auto secs = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    auto fail = [&](const std::string& why) { return RunResult{-1, cmd.program + ": " + why, 0.0}; };
    int fds[2];
    if (pipe(fds) != 0) return fail("cannot make a pipe");
    std::map<std::string, std::string> envm;
    for (char** e = environ; e && *e; e++) {
        std::string kv = *e;
        size_t eq = kv.find('=');
        if (eq != std::string::npos) envm[kv.substr(0, eq)] = kv.substr(eq + 1);
    }
    for (auto& [k, v] : cmd.env) { if (v) envm[k] = *v; else envm.erase(k); }
    std::vector<std::string> envs;
    for (auto& [k, v] : envm) envs.push_back(k + "=" + v);
    std::vector<char*> envp;
    for (auto& s : envs) envp.push_back(s.data());
    envp.push_back(nullptr);
    std::vector<std::string> av{cmd.program};
    av.insert(av.end(), cmd.args.begin(), cmd.args.end());
    std::vector<char*> argv;
    for (auto& s : av) argv.push_back(s.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
#if defined(__GLIBC__) || defined(__APPLE__)
    if (cmd.cwd) posix_spawn_file_actions_addchdir_np(&fa, cmd.cwd->c_str());
#endif
    pid_t pid;
    int rc = posix_spawnp(&pid, cmd.program.c_str(), &fa, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return fail(std::strerror(rc));
    }
    std::string out;
    std::thread reader([&] {
        char buf[8192];
        ssize_t n;
        while ((n = read(fds[0], buf, sizeof buf)) > 0) out.append(buf, (size_t)n);
    });
    std::optional<int> code;
    for (;;) {
        int st = 0;
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) { code = WIFEXITED(st) ? WEXITSTATUS(st) : -1; break; }
        if (w < 0) { code = -1; break; }
        if (limit && secs() >= (double)*limit) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    reader.join();
    close(fds[0]);
    return {code, out, secs()};
}

#endif

} // namespace hl
