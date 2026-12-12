// ports of the Rust unit tests of link.rs
#include "link.h"
#include "test.h"
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace hl;
using namespace hl::link;

// game.dll cannot import from the program: every runtime function the lifted sdk calls (`sdk_x(c`, in what sdklift.cpp
// writes and in sdklift.h's macros) is forwarded by game_shim.c and handed over by gamedll.c (#30)
TEST(lifted_sdk_calls_are_forwarded) {
    fs::path repo = HL_REPO, rt = repo / "runtime";
    auto read = [](const fs::path& p) { auto b = read_file(p); return std::string(b.begin(), b.end()); };
    std::string shim = read(rt / "game_shim.c"), host = read(rt / "gamedll.c");
    std::string callers = read(repo / "tools" / "hlbuild" / "src" / "sdklift.cpp") + read(rt / "sdklift.h");
    size_t hs = host.find("GameHost h = {");
    CHECK(hs != std::string::npos);
    std::string hbody = host.substr(hs + 14);
    int n = 0;
    for (size_t i = callers.find("sdk_"); i != std::string::npos; i = callers.find("sdk_", i + 1)) {
        size_t e = i;
        while (e < callers.size() && (std::isalnum((unsigned char)callers[e]) || callers[e] == '_')) e++;
        std::string name = callers.substr(i, e - i);
        std::string after = callers.substr(e, 4);
        if (name == "sdk_call_indirect") continue; // static in sdklift_gen.c
        bool call = after.rfind("(c)", 0) == 0 || after.rfind("(c,", 0) == 0 || after.rfind("((c)", 0) == 0;
        if (!call) continue;
        if (shim.find("host." + name + "(") == std::string::npos) { std::printf("  game_shim.c does not forward %s\n", name.c_str()); CHECK(false); }
        if (hbody.find(name) == std::string::npos) { std::printf("  gamedll.c does not hand over %s\n", name.c_str()); CHECK(false); }
        n++;
    }
    CHECK(n >= 6);
}

TEST(table_flags_unchanged) {
    using V = std::vector<std::string>;
    V win = {"-O1", "-g", "-Wno-everything", "-fno-strict-aliasing", "-mcx16"};
    CHECK(table_flags(Target::Windows) == win);
#if defined(__aarch64__)
    const char* cpu = "-mno-outline-atomics";
#else
    const char* cpu = "-mcx16"; // Linux: this PC's own processor
#endif
    V lin(win.begin(), win.begin() + 4);
    for (const char* f : {cpu, "-fPIC", "-D__declspec(x)="}) lin.push_back(f);
    CHECK(table_flags(Target::Linux) == lin);
    V mac(win.begin(), win.begin() + 4);
    for (const char* f : {"-fPIC", "-D__declspec(x)="}) mac.push_back(f);
    CHECK(table_flags(Target::MacOS) == mac);
}

TEST(listed_sources_ignore_leftovers) {
    fs::path d = fs::temp_directory_path() / "hl_srchash_cpp";
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d / "runtime" / "gen");
    write_file(d / "runtime" / "a.c", {'a'});
    write_file(d / "runtime" / "gen" / "x.c", {'x'});
    auto list = source_files(d);
    CHECK((list == std::vector<std::string>{"games/lm3/lifter/sdklift_install.txt", "runtime/a.c"}));
    std::string h = files_hash(d, list);
    write_file(d / "runtime" / "old.c", Bytes{'l', 'e', 'f', 't'});
    CHECK(sources_hash(d) != h);
    CHECK(files_hash(d, list) == h);
    write_file(d / "runtime" / "a.c", Bytes{'e', 'd', 'i', 't', 'e', 'd'});
    CHECK(files_hash(d, list) != h);
    fs::remove_all(d, ec);
}

// #127: a program a process runs (a DLL it loaded is the same) cannot be renamed over on Windows; install moves it
TEST(install_over_a_running_program) {
#ifdef _WIN32
    fs::path d = fs::temp_directory_path() / "hl_install_cpp";
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    fs::path held = d / "held.exe";
    fs::copy_file(fs::path(std::getenv("SystemRoot")) / "System32" / "cmd.exe", held);
    // cmd waits for commands on the open pipe
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    CreatePipe(&rd, &wr, &sa, 0);
    SetHandleInformation(wr, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = rd;
    si.hStdOutput = nul;
    si.hStdError = nul;
    PROCESS_INFORMATION pi{};
    std::wstring cl = L"\"" + held.wstring() + L"\"";
    BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CHECK(ok);
    fs::path nw = d / "new.bin";
    write_file(nw, Bytes{'n', 'e', 'w'});
    fs::copy_file(nw, d / "plain.bin");
    std::error_code plain;
    fs::rename(d / "plain.bin", held, plain);
    bool moved = false;
    std::string err;
    try { moved = install(nw, held); } catch (const Error& e) { err = e.what(); }
    if (ok) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
    CloseHandle(rd); CloseHandle(wr); CloseHandle(nul);
    CHECK(plain.value() != 0); // the failure of #127
    CHECK_EQ(err, std::string(""));
    CHECK(moved); // moved aside
    auto b = read_file(held);
    CHECK_EQ(std::string(b.begin(), b.end()), std::string("new"));
    CHECK(fs::is_regular_file(d / "old" / "held.exe.0"));
    fs::remove_all(d, ec);
#endif
}
