// ports of the Rust unit tests of compile.rs
#include "compile.h"
#include "test.h"
#include <chrono>
#include <fstream>

using namespace hl;
using namespace hl::compile;

TEST(lifted_flags_unchanged) {
    // these strings are in every player's _stamps.json hash
    using V = std::vector<std::string>;
    V linux_ = {"-ffp-contract=off", "-w", "-fno-strict-aliasing", "-mcx16", "-fPIC", "-Dinline=inline __attribute__((always_inline))"};
#if defined(__aarch64__)
    linux_[3] = "-mno-outline-atomics"; // Linux is always this PC's own processor (Target::cpu)
#endif
    CHECK(lifted_flags(Target::Linux) == linux_);
    V win(linux_.begin(), linux_.begin() + 4);
    win.push_back(linux_[5]);
    CHECK(lifted_flags(Target::Windows) == win);
    V mac(linux_.begin(), linux_.begin() + 3);
    mac.push_back(linux_[4]);
    mac.push_back(linux_[5]);
    CHECK(lifted_flags(Target::MacOS) == mac);
}

// a mounted AppImage is at a new /tmp/.mount_* each start: the same release must not compile everything again
TEST(hash_leaves_out_a_read_only_folder) {
    fs::path t = fs::temp_directory_path() / "hlbuild_ro_hash_cpp";
    std::error_code ec;
    fs::remove_all(t, ec);
    auto cfg = [&](const std::string& name, bool ro) {
        std::string repo = path_utf8(t / name);
        std::string clang = repo + "/deps/llvm/bin/clang";
        fs::create_directories(utf8_path(repo) / "deps" / "llvm" / "bin");
        fs::create_directories(utf8_path(repo) / "runtime");
        { std::ofstream f(utf8_path(clang), std::ios::binary); }
        using namespace std::chrono;
        auto st = sys_seconds{seconds(1700000000)};
        fs::last_write_time(utf8_path(clang), clock_cast<fs::file_time_type::clock>(st));
        Cfg c;
        c.target = Target::Linux;
        c.clang = clang;
        c.gen = path_utf8(t / "gen");
        c.obj = t / "obj";
        c.flags = {"-I", repo + "/runtime"};
        c.inc = repo + "/runtime";
        if (ro) c.ro = repo;
        return c;
    };
    auto h = [&](const Cfg& c) { return c.hash({}).first; };
    CHECK_EQ(h(cfg(".mount_a", true)), h(cfg(".mount_b", true)));
    CHECK(h(cfg("a", false)) != h(cfg("b", false)));
    fs::remove_all(t, ec);
}

TEST(find_clang_prefers_bundled_over_llvm_root) {
    fs::path t = fs::temp_directory_path() / "hlbuild_find_clang_cpp";
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::path repo = t / "repo";
    fs::path bundled = repo / "deps" / "llvm" / "bin" / exe_name("clang");
    fs::path env_llvm = t / "system_llvm";
    fs::path env_clang = env_llvm / "bin" / exe_name("clang");
    fs::create_directories(env_clang.parent_path());
    write_file(env_clang, {});
    // checkout without deps/llvm: LLVM_ROOT wins
    CHECK_EQ(find_clang_in(repo, path_utf8(env_llvm)), path_utf8(env_clang));
    // release with deps/llvm: bundled clang beats ambient LLVM_ROOT (#56)
    fs::create_directories(bundled.parent_path());
    write_file(bundled, {});
    CHECK_EQ(find_clang_in(repo, path_utf8(env_llvm)), path_utf8(bundled));
    fs::remove_all(t, ec);
}

TEST(clang_supports_checks_target_flags) {
    auto clang = which(exe_name("clang"));
    if (!clang) return; // no clang on this PC
    Target t = host_target();
#if defined(__x86_64__)
    CHECK(clang_supports(*clang, t, {"-march=x86-64"}));
    CHECK(!clang_supports(*clang, t, {"-march=not-a-real-cpu-hlbuild"}));
#endif
}
