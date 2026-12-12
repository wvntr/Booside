#include "target.h"
#include <chrono>
#include <cstdlib>
#if defined(__x86_64__) || defined(_M_X64)
#define HL_X86_64 1
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace hl {

Target host_target() {
#if defined(_WIN32)
    return Target::Windows;
#elif defined(__APPLE__)
    return Target::MacOS;
#else
    return Target::Linux;
#endif
}

Target target_from_args(const std::vector<std::string>& args) {
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] != "--target") continue;
        std::string v = i + 1 < args.size() ? args[i + 1] : "";
        if (v == "linux") return Target::Linux;
        if (v == "windows") return Target::Windows;
        if (v == "macos") return Target::MacOS;
        throw Error("--target " + v + ": linux, windows or macos");
    }
    return host_target();
}

const char* target_name(Target t) { return t == Target::Linux ? "linux" : t == Target::Windows ? "windows" : "macos"; }
const char* game_lib(Target t) { return t == Target::Linux ? "game.so" : t == Target::Windows ? "game.dll" : "game.dylib"; }
const char* game_exe(Target t) { return t == Target::Windows ? "hotel-luigi-runtime.exe" : "hotel-luigi-runtime"; }

std::vector<std::string> clang_flags(Target t) { return t == Target::Windows ? std::vector<std::string>{"--target=x86_64-w64-mingw32"} : std::vector<std::string>{}; }
std::vector<std::string> pic(Target t) { return t == Target::Windows ? std::vector<std::string>{} : std::vector<std::string>{"-fPIC"}; }

std::vector<std::string> cpu_flags(Target t) {
    switch (t) {
    case Target::Windows: return {"-mcx16"};
    case Target::Linux:
#if defined(__aarch64__)
        return {"-mno-outline-atomics"};
#else
        return {"-mcx16"};
#endif
    default: return {};
    }
}

std::vector<std::string> linker(Target t) { return t == Target::MacOS ? std::vector<std::string>{} : std::vector<std::string>{"-fuse-ld=lld"}; }

std::vector<std::string> lib_dirs(Target t) {
    if (t != Target::MacOS) return {};
    const char* e = std::getenv("HOMEBREW_PREFIX");
    std::string prefix = e && *e ? e : "/opt/homebrew";
    std::error_code ec;
    if (!fs::is_directory(fs::path(prefix) / "include", ec)) return {};
    return {"-I" + prefix + "/include", "-L" + prefix + "/lib"};
}

std::vector<std::string> level_flags(int level) {
    if (level >= 3) return {"-march=x86-64-v3"};
    if (level == 2) return {"-march=x86-64-v2"};
    return {};
}

std::vector<std::string> level_feature_flags(int level) {
    if (level >= 3) return {"-msse4.2", "-mpopcnt", "-mavx2", "-mfma", "-mbmi", "-mbmi2", "-mf16c", "-mlzcnt", "-mmovbe"};
    if (level == 2) return {"-msse4.2", "-mpopcnt"};
    return {};
}

std::vector<std::string> resolve_level_flags(int level, const std::function<bool(const std::vector<std::string>&)>& supports) {
    auto march = level_flags(level);
    if (march.empty() || supports(march)) return march;
    auto feats = level_feature_flags(level);
    if (!feats.empty() && supports(feats)) return feats;
    return {};
}

#ifdef HL_X86_64
static uint64_t xgetbv0() {
#if defined(_MSC_VER) && !defined(__clang__)
    return _xgetbv(0);
#else
    uint32_t lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return ((uint64_t)hi << 32) | lo;
#endif
}
static bool cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4]) {
#if defined(_MSC_VER) && !defined(__clang__)
    int v[4];
    __cpuidex(v, (int)leaf, (int)sub);
    for (int i = 0; i < 4; i++) r[i] = (uint32_t)v[i];
    return true;
#else
    if (leaf >= 0x80000000u) { if (__get_cpuid_max(0x80000000u, nullptr) < leaf) return false; }
    else if (__get_cpuid_max(0, nullptr) < leaf) return false;
    __cpuid_count(leaf, sub, r[0], r[1], r[2], r[3]);
    return true;
#endif
}
int host_level() {
    uint32_t a[4] = {}, b[4] = {}, c[4] = {};
    if (!cpuid(1, 0, a)) return 1;
    uint32_t ecx = a[2];
    auto bit = [](uint32_t v, int n) { return (v >> n) & 1; };
    bool v2 = bit(ecx, 13) && bit(ecx, 23) && bit(ecx, 0) && bit(ecx, 9) && bit(ecx, 19) && bit(ecx, 20);
    bool avx_os = bit(ecx, 27) && bit(ecx, 28) && (xgetbv0() & 6) == 6;
    bool l7 = cpuid(7, 0, b);
    bool l8 = cpuid(0x80000001u, 0, c);
    bool v3 = v2 && avx_os && l7 && l8 && bit(b[1], 5) && bit(b[1], 3) && bit(b[1], 8) && bit(ecx, 29) && bit(ecx, 12) && bit(c[2], 5) && bit(ecx, 22);
    return 1 + (int)v2 + (int)v3;
}
#else
int host_level() { return 1; }
#endif

int selected_level(Target t) {
#ifdef HL_X86_64
    if (t != host_target()) return 1;
    if (const char* e = std::getenv("HL_CPU_LEVEL")) {
        char* end = nullptr;
        long v = std::strtol(e, &end, 10);
        while (end && (*end == ' ' || *end == '\t')) end++;
        if (end != e && !*end && v >= 0 && v <= 255) return (int)v; // as parse::<u8> of the trimmed text
    }
    return host_level();
#else
    (void)t;
    return 1;
#endif
}

std::string exe_name(const std::string& name) {
#ifdef _WIN32
    return name + ".exe";
#else
    return name;
#endif
}

__int128 mtime_ns(const fs::path& p) {
#ifdef _WIN32
    // FILETIME (100 ns since 1601), as Rust's SystemTime reads it: the C++ library's own clock has whole seconds here
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return 0;
    unsigned long long t = ((unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    return ((__int128)t - 116444736000000000ll) * 100;
#else
    struct stat st;
    if (stat(p.c_str(), &st) != 0) return 0;
#ifdef __APPLE__
    return (__int128)st.st_mtimespec.tv_sec * 1000000000 + st.st_mtimespec.tv_nsec;
#else
    return (__int128)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
#endif
#endif
}

bool is_program(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
#ifndef _WIN32
    return access(p.c_str(), X_OK) == 0;
#else
    return true;
#endif
}

void remove_dir_link(const fs::path& link) {
    std::error_code ec;
#ifdef _WIN32
    fs::remove(link, ec); // a junction (or a directory symbolic link) is removed as an empty folder
#else
    fs::remove(link, ec);
#endif
    if (ec) throw Error(link.string() + ": " + ec.message());
}

} // namespace hl
