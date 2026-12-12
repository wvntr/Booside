#include "setup.h"
#include "eh.h"
#include "game.h"
#include "layout.h"
#include "link.h"
#include "nlohmann/json.hpp"
#include "nso.h"
#include "nup.h"
#include "nx.h"
#include "pchtxt.h"
#include "py.h"
#include "tables.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
extern char** environ;
#endif

namespace hl::setup {
using std::format;
using json = nlohmann::ordered_json;
using Strs = std::vector<std::string>;
using std::chrono::steady_clock;

static const Strs STEPS = {"deps", "verify", "convert", "mods", "tables", "lift", "compile", "link", "check"};
// cheap: deps finds the tools every later step uses, mods notices a changed mods folder
static const Strs ALWAYS = {"deps", "mods"};
static const Strs REDO_ON_UPDATE = {"tables", "lift", "compile", "link", "check"};
static const Strs ENCRYPTED = {".nsp", ".xci", ".nca", ".nsz", ".xcz"};

struct Lib { const char *what, *header, *libs; };
// the system libraries the link step uses when it builds the runtime: (what, a header the runtime includes, linker flags)
static const std::vector<Lib> SYSTEM_LIBS = {{"SDL3", "SDL3/SDL.h", "-lSDL3"},
                                             {"Vulkan headers", "vulkan/vulkan.h", ""},
                                             {"glslang", "glslang/Include/glslang_c_interface.h", "-lglslang -lglslang-default-resource-limits"},
                                             {"FFmpeg", "libavformat/avformat.h", "-lavformat -lavcodec -lswscale -lswresample -lavutil"},
                                             {"OpenGL", "", "-lGL"}};
// the same on macOS (Homebrew: sdl3 vulkan-headers glslang spirv-tools ffmpeg; OpenGL is the system's framework)
static const std::vector<Lib> MACOS_LIBS = {{"SPIRV-Tools", "spirv-tools/libspirv.h", "-lSPIRV-Tools-opt -lSPIRV-Tools"},
                                            {"SDL3", "SDL3/SDL.h", "-lSDL3"},
                                            {"Vulkan headers", "vulkan/vulkan.h", ""},
                                            {"glslang", "glslang/Include/glslang_c_interface.h", "-lglslang -lglslang-default-resource-limits"},
                                            {"FFmpeg", "libavformat/avformat.h", "-lavformat -lavcodec -lswscale -lswresample -lavutil"},
                                            {"OpenGL", "", "-framework OpenGL"}};
// the same on Windows (llvm-mingw has the system's own; SDL3, the Vulkan headers, glslang and FFmpeg come with the developer's)
static const std::vector<Lib> WINDOWS_LIBS = {{"SDL3", "SDL3/SDL.h", "-lSDL3"},
                                              {"Vulkan headers", "vulkan/vulkan.h", ""},
                                              {"glslang", "glslang/Include/glslang_c_interface.h", "-lglslang -lglslang-default-resource-limits"},
                                              {"FFmpeg", "libavformat/avformat.h", "-lavformat -lavcodec -lswscale -lswresample -lavutil"}};

static const char* const USAGE =
    "usage: hlbuild setup [--dump <folder> | --dump <game.nup> [--update <update.nup>] | --dump <game.xci|nsp> [--update <update.nsp>] --keys <prod.keys> [--title-keys <title.keys>]] [--jobs N] [--only <step> | --from <step>] [--status] [--accept-modified] [--move-dump]\n"
    "                     [--accept-licenses <nvidia,amd,intel>] [--mods <folder>] [--llvm <folder>] [--repo <folder>] [--data <folder>: everything it writes goes there]\n"
    "steps: deps verify convert mods tables lift compile link text check (tools/hlbuild/README.md, \"Steps\", describes them)";

static void say(const std::string& msg) {
    std::puts(msg.c_str());
    std::fflush(stdout);
}

static bool in(const Strs& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }
static std::string join(const Strs& v, const std::string& sep) {
    std::string o;
    for (size_t i = 0; i < v.size(); i++) o += (i ? sep : "") + v[i];
    return o;
}
static std::string lossy(const std::string& o) { return py::lossy_utf8(Bytes(o.begin(), o.end())); }
static std::string s(const fs::path& p) { return path_utf8(p); }

std::string abspath(const std::string& p) {
    fs::path a = fs::absolute(utf8_path(p)).lexically_normal();
    std::string r = path_utf8(a);
    while (r.size() > 3 && (r.back() == '\\' || r.back() == '/')) r.pop_back();
    return r;
}

Args parse(const std::vector<std::string>& args) {
    Args a;
    for (size_t i = 0; i < args.size(); i++) {
        std::string k = args[i];
        std::optional<std::string> inline_v;
        if (auto eq = k.find('='); eq != std::string::npos && k.rfind("--", 0) == 0) { inline_v = k.substr(eq + 1); k = k.substr(0, eq); }
        auto val = [&]() -> std::string {
            if (inline_v) return *inline_v;
            if (i + 1 < args.size()) return args[++i];
            throw Error(format("argument {}: expected one argument", k));
        };
        auto path_opt = [&]() -> std::optional<std::string> { std::string v = val(); if (v.empty()) return std::nullopt; return abspath(v); }; // empty: not given (a mounted AppImage's cwd changes each start, #184)
        if (k == "--dump") a.dump = val();
        else if (k == "--update") a.update = path_opt();
        else if (k == "--keys") a.keys = path_opt();
        else if (k == "--title-keys") a.title_keys = path_opt();
        else if (k == "--jobs") {
            std::string v = val();
            char* end = nullptr;
            long n = std::strtol(v.c_str(), &end, 10);
            if (v.empty() || *end) throw Error("argument --jobs: invalid int value");
            a.jobs = (size_t)std::max<long>(n, 0);
        } else if (k == "--only" || k == "--from") {
            std::string v = val();
            if (!in(STEPS, v)) throw Error(format("argument {}: invalid choice: '{}' (choose from {})", k, v, join(STEPS, ", ")));
            if (k == "--only") a.only = v; else a.from = v;
        } else if (k == "--status") a.status = true;
        else if (k == "--accept-modified") a.accept_modified = true;
        else if (k == "--move-dump") a.move_dump = true;
        else if (k == "--accept-licenses") {
            for (auto v : runtimes::parse_list(val())) if (std::find(a.accept_licenses.begin(), a.accept_licenses.end(), v) == a.accept_licenses.end()) a.accept_licenses.push_back(v);
        } else if (k == "--mods") a.mods = val();
        else if (k == "--llvm") a.llvm = val();
        else if (k == "--repo") a.repo = val();
        else if (k == "--toolchain") {
            std::string v = val();
            if (v != target_name(host_target())) throw Error(format("--toolchain {}: hlbuild builds for this system ({})", v, target_name(host_target())));
        } else throw Error("unrecognized arguments: " + k);
    }
    return a;
}

static std::vector<std::string> env_names() {
    std::vector<std::string> out;
#ifdef _WIN32
    if (wchar_t* blk = GetEnvironmentStringsW()) {
        for (wchar_t* p = blk; *p; p += wcslen(p) + 1) {
            std::wstring kv = p;
            size_t eq = kv.find(L'=', 1);
            if (eq == std::wstring::npos) continue;
            std::wstring k = kv.substr(0, eq);
            int n = WideCharToMultiByte(CP_UTF8, 0, k.data(), (int)k.size(), nullptr, 0, nullptr, nullptr);
            std::string u((size_t)n, '\0');
            WideCharToMultiByte(CP_UTF8, 0, k.data(), (int)k.size(), u.data(), n, nullptr, nullptr);
            out.push_back(u);
        }
        FreeEnvironmentStringsW(blk);
    }
#else
    for (char** e = environ; e && *e; e++) {
        std::string kv = *e;
        size_t eq = kv.find('=');
        if (eq != std::string::npos) out.push_back(kv.substr(0, eq));
    }
#endif
    return out;
}

void child_env(Command& c) {
    for (auto& k : env_names()) {
        std::string u = py::to_upper(k);
        if (u.rfind("HL_", 0) == 0 || u.rfind("RECOMP_", 0) == 0 || u.rfind("RECOMPS_", 0) == 0) c.remove_env(k);
    }
}

// Python's json.dump(v, indent=1), the spelling of build/setup_state.json
static void dump_json(const json& v, size_t level, std::string& out) {
    if (v.is_null()) out += "null";
    else if (v.is_boolean()) out += v.get<bool>() ? "true" : "false";
    else if (v.is_number_float()) out += py_repr(v.get<double>());
    else if (v.is_number_unsigned()) out += std::to_string(v.get<uint64_t>());
    else if (v.is_number_integer()) out += std::to_string(v.get<int64_t>());
    else if (v.is_string()) out += py::json_str(v.get<std::string>());
    else if (v.is_array() && v.empty()) out += "[]";
    else if (v.is_object() && v.empty()) out += "{}";
    else if (v.is_array()) {
        out += '[';
        size_t i = 0;
        for (auto& x : v) {
            out += i++ ? ",\n" : "\n";
            out.append(level + 1, ' ');
            dump_json(x, level + 1, out);
        }
        out += '\n';
        out.append(level, ' ');
        out += ']';
    } else {
        out += '{';
        size_t i = 0;
        for (auto& [k, x] : v.items()) {
            out += i++ ? ",\n" : "\n";
            out.append(level + 1, ' ');
            out += py::json_str(k);
            out += ": ";
            dump_json(x, level + 1, out);
        }
        out += '\n';
        out.append(level, ' ');
        out += '}';
    }
}

namespace {

struct Ctx {
    Args a;
    std::string repo;
    fs::path build, targets, logs, state_file;
    json state = json::object();
    std::optional<std::string> dump;
    size_t jobs = 1;
    std::string clang;

    fs::path root() const { return utf8_path(repo); }
    void save() const {
        std::error_code ec;
        fs::create_directories(build, ec);
        std::string t;
        dump_json(state, 0, t);
        try { write_file(state_file, Bytes(t.begin(), t.end())); } catch (const Error&) {}
    }
    json& done() {
        if (!state.contains("done") || !state["done"].is_object()) state["done"] = json::object();
        return state["done"];
    }
    // a step's work with its output in build/logs/<step>.log; a failure says where to look, with the log's end
    std::string logged(const std::string& step, const std::function<void(const compile::Log&)>& f) const {
        std::error_code ec;
        fs::create_directories(logs, ec);
        fs::path path = logs / utf8_path(step + ".log");
        std::ofstream file(path, std::ios::binary | std::ios::app);
        if (!file) throw Error(s(path) + ": cannot open");
        file << "\n$ hlbuild " << step << "\n";
        auto t0 = steady_clock::now();
        std::string written;
        try {
            f([&](const std::string& l) { file << l << "\n"; file.flush(); written += l + "\n"; });
        } catch (const std::exception& e) {
            file << e.what() << "\n";
            written += e.what();
            double secs = std::chrono::duration<double>(steady_clock::now() - t0).count();
            throw Error(format("{} failed after {}; see {}\n{}", step, fmt_secs(secs), s(path), compile::tail(written, 1500)));
        }
        return written;
    }
};

std::string first_line(const std::string& text) {
    auto l = py::splitlines(lossy(text));
    return l.empty() ? "" : l[0];
}

void put_env(const char* k, const std::string& v) {
#ifdef _WIN32
    _putenv_s(k, v.c_str());
#else
    setenv(k, v.c_str(), 1);
#endif
}

// ---------------------------------------------------------------------------------------------- steps
void step_deps(Ctx& cx) {
    Target t = host_target();
    std::string clang_exe = exe_name("clang");
    fs::path bundled = cx.root() / "deps" / "llvm" / "bin" / clang_exe;
    std::error_code ec;
    std::string clang;
    if (cx.a.llvm) {
        fs::path p = utf8_path(abspath(*cx.a.llvm));
        if (!fs::exists(p / "bin" / clang_exe, ec)) throw Error(format("--llvm {}: there is no bin/{} in it", *cx.a.llvm, clang_exe));
        put_env("LLVM_ROOT", s(p));
        clang = s(p / "bin" / clang_exe);
    } else if (fs::exists(bundled, ec)) {
        // A release ships its own clang in deps/llvm: an ambient LLVM_ROOT (e.g. an older system LLVM on Windows, #56)
        // or a saved path in setup_state.json must not override it unless --llvm was passed explicitly.
        clang = s(bundled);
    } else {
        if (!std::getenv("LLVM_ROOT")) {
            if (cx.state.contains("tools") && cx.state["tools"].is_object() && cx.state["tools"].contains("LLVM_ROOT") && cx.state["tools"]["LLVM_ROOT"].is_string()) {
                std::string saved = cx.state["tools"]["LLVM_ROOT"].get<std::string>();
                if (fs::exists(utf8_path(saved) / "bin" / clang_exe, ec)) put_env("LLVM_ROOT", saved);
            }
        }
        clang = compile::find_clang(cx.root());
    }
    if (!fs::exists(utf8_path(clang), ec) && !which(clang)) {
        throw Error(is_windows(t) ? "clang not found: a release has it in deps\\llvm; a checkout needs llvm-mingw (--llvm <folder>, README)"
                    : is_macos(t) ? "clang not found: install Apple's Command Line Tools (xcode-select --install)"
                                  : "clang not found on PATH (install clang and lld from your distribution)");
    }
    json tools = json::object();
    tools["TOOLCHAIN"] = target_name(t);
    if (cx.a.llvm || !fs::exists(bundled, ec)) if (const char* l = std::getenv("LLVM_ROOT")) tools["LLVM_ROOT"] = l;
    std::string ver = first_line(run(Command(clang).arg("--version")).out);
    say(format("  compiler ({}): {}   [{}]", target_name(t), ver, clang));
    fs::path probe = cx.build / "probe";
    fs::create_directories(probe, ec);
    if (ec) throw Error(ec.message());
    if (link::has_prebuilt(cx.root())) {
        // a release: the runtime is prebuilt, and this PC only compiles and links game.so, without system headers
        fs::path src = probe / "t.c";
        std::string code = "#include <string.h>\n#include <math.h>\n#include <stdint.h>\ndouble t(double *d, const void *s) { memcpy(d, s, 8); return trunc(*d); }\n";
        if (is_windows(t)) code += "int __stdcall DllMainCRTStartup(void *m, unsigned long r, void *p) { return 1; }\n"; // as game_shim.c's
        write_file(src, Bytes(code.begin(), code.end()));
        Command c(clang);
        c.add(clang_flags(t)).add(compile::cpu_level_for(t, clang));
        c.add(is_macos(t) ? Strs{"-shared", "-O2"} : Strs{"-shared", "-O2", "-nostdlib"}).add(linker(t)).add(pic(t)).add(link::freestanding(cx.root())).arg(s(src));
        if (is_windows(t)) c.arg(s(cx.root() / link::PREBUILT / "libucrtbase.a")); // memcpy and trunc from the UCRT, as game.dll
        std::string gl = game_lib(t);
        c.arg("-o").arg(s(probe / ("t." + gl.substr(gl.rfind('.') + 1))));
        RunResult r = run(c, 120);
        if (r.code != std::optional<int>(0)) throw Error("the compiler cannot build a library with the lld linker (the bundled one is deps/llvm)\n" + compile::tail(lossy(r.out), 800));
        say("  compiler builds the game's library: ok");
        auto missing = link::prebuilt_missing(cx.root());
        if (!missing.empty()) {
            if (is_windows(t)) {
                bool mf = std::any_of(missing.begin(), missing.end(), [](const std::string& d) { return py::to_lower(d).rfind("mf", 0) == 0; });
                throw Error(format("the game needs these DLLs, which this PC does not have: {}{} (README, \"Build (Windows)\")", join(missing, ", "),
                                   mf ? ". The MF ones are Media Foundation, which Windows N editions get from Microsoft's Media Feature Pack" : ""));
            }
            throw Error(format("the game needs these libraries, which are not installed: {}. Install them from your distribution (README, \"Build (Linux)\")", join(missing, ", ")));
        }
        say("  runtime: prebuilt, its libraries are installed");
    } else {
        fs::path src = probe / "p.c", exe = probe / exe_name("p");
        std::string code = "#include <stdio.h>\nint main(void){puts(\"ok\");return 0;}\n";
        write_file(src, Bytes(code.begin(), code.end()));
        auto build_run = [&](const Strs& extra) -> std::optional<std::string> {
            Command c(clang);
            c.add(clang_flags(t)).arg(s(src)).arg("-o").arg(s(exe)).add(extra);
            RunResult r = run(c);
            if (r.code != std::optional<int>(0)) return compile::tail(lossy(r.out), 800);
            RunResult r2 = run(Command(s(exe)));
            if (py::trim(lossy(r2.out)) != "ok") return std::string("the program did not print ok");
            return std::nullopt;
        };
        const char* os = is_windows(t) ? "Windows" : is_macos(t) ? "macOS" : "Linux";
        if (auto e = build_run({})) throw Error(format("the compiler cannot build and run a {} program\n{}", os, *e));
        if (auto e = build_run(linker(t))) throw Error(format("clang works, but not with the lld linker: install lld (ld.lld) from your distribution\n{}", *e));
        say(format("  compiler builds and runs a {} program: ok", os));
        if (!std::getenv("HLBUILD_SKIP_LIB_CHECK")) {
            Strs missing;
            const auto& wanted = is_windows(t) ? WINDOWS_LIBS : is_macos(t) ? MACOS_LIBS : SYSTEM_LIBS;
            for (auto& l : wanted) {
                fs::path cc = probe / "lib.c";
                std::string inc = *l.header ? format("#include <{}>\n", l.header) : "";
                std::string text = inc + "int main(void){return 0;}\n";
                try { write_file(cc, Bytes(text.begin(), text.end())); } catch (const Error&) {}
                Command c(clang);
                c.add(clang_flags(t)).arg(s(cc)).arg("-o").arg(s(probe / "lib")).add(linker(t)).add(lib_dirs(t)).add(py::split_whitespace(l.libs));
                RunResult r = run(c);
                if (r.code != std::optional<int>(0)) {
                    Strs parts;
                    if (*l.header) parts.push_back(l.header);
                    if (*l.libs) parts.push_back(l.libs);
                    missing.push_back(format("{} ({})", l.what, join(parts, ", ")));
                }
            }
            if (!missing.empty()) {
                if (is_windows(t)) throw Error(format("the development files of these libraries are missing: {}. Name their folders in CPATH and LIBRARY_PATH (README, \"Build (Windows)\")", join(missing, "; ")));
                if (is_macos(t)) throw Error(format("the development files of these libraries are missing: {}. Install them with Homebrew (README, \"Build (macOS)\")", join(missing, "; ")));
                throw Error(format("the development files of these libraries are missing: {}. Install them from your distribution (README, \"Build (Linux)\")", join(missing, "; ")));
            }
            say(is_windows(t) ? "  SDL3, Vulkan headers, glslang: ok" : "  SDL3, Vulkan headers, glslang, FFmpeg, OpenGL: ok");
        }
    }
    cx.clang = clang;
    cx.state["tools"] = tools;
}

// every file below root: symbolic links to folders are not followed (os.walk)
void walk_files(const fs::path& root, const std::string& rel, std::vector<std::pair<std::string, fs::path>>& out) {
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        fs::path p = it->path();
        std::string name = path_utf8(p.filename());
        std::string r = rel.empty() ? name : rel + "/" + name;
        std::error_code e2;
        if (fs::is_directory(p, e2)) { if (!it->is_symlink(e2)) walk_files(p, r, out); }
        else out.emplace_back(r, p);
    }
}

struct Manifest { size_t count; uint64_t total; std::string digest; std::unordered_map<std::string, uint64_t> sizes; };

// (count, total bytes, sha256 of "<rel path>\t<size>\n" lines sorted by byte value) and {path: size}
Manifest romfs_manifest(const fs::path& root) {
    std::vector<std::pair<std::string, fs::path>> files;
    walk_files(root, "", files);
    Manifest m;
    for (auto& [r, p] : files) { std::error_code ec; auto n = fs::file_size(p, ec); m.sizes[r] = ec ? 0 : n; }
    std::vector<std::string> lines;
    for (auto& [r, n] : m.sizes) { lines.push_back(format("{}\t{}\n", r, n)); m.total += n; }
    std::sort(lines.begin(), lines.end());
    Sha256 h;
    for (auto& l : lines) h.update((const uint8_t*)l.data(), l.size());
    m.count = m.sizes.size();
    m.digest = hex(h.finish());
    return m;
}

// the folder the steps read: the dump, or build/dump where verify unpacks a package (.nup, .xci or .nsp) given as --dump
fs::path dump_folder(const Ctx& cx, const std::string& dump) {
    std::error_code ec;
    return fs::is_regular_file(utf8_path(dump), ec) ? cx.build / "dump" : utf8_path(dump);
}

// a package and its update to build/dump/exefs and romfs, with the player's keys (nx.h); from scratch each time, so a
// run that was cut off never leaves half a dump behind for the checks below
void unpack(const Ctx& cx, const std::string& package, const std::string& out) {
    std::optional<std::string> update_nup;
    if (cx.a.update && nup::is_nup(*cx.a.update)) update_nup = cx.a.update;
    std::error_code ec;
    if (nup::is_nup(package)) {
        // unencrypted (nup.h): no keys; the update is the .nup's own, or a second .nup's
        if (cx.a.update && !update_nup)
            throw Error(format("{} is an update package, which needs the game's .xci or .nsp to be applied: with a .nup game, give the update as a .nup too (--update <update.nup>), or a .nup with the game and its update in one", *cx.a.update));
        fs::remove_all(utf8_path(out), ec);
        auto t0 = steady_clock::now();
        nup::unpack(utf8_path(package), update_nup ? std::optional<fs::path>(utf8_path(*update_nup)) : std::nullopt, utf8_path(out), say);
        say(format("  unpacked into build/dump in {}", fmt_secs(std::chrono::duration<double>(steady_clock::now() - t0).count())));
        return;
    }
    if (!cx.a.keys)
        throw Error(format("{} is a package: it needs your console's keys to be read (--keys <prod.keys>), and the 1.4.0 update with it (--update <update.nsp>)", package));
    if (!cx.a.update) say("  no --update given: the package itself has to be version 1.4.0");
    fs::remove_all(utf8_path(out), ec);
    auto t0 = steady_clock::now();
    std::optional<fs::path> upd;
    if (cx.a.update && !update_nup) upd = utf8_path(*cx.a.update);
    try {
        nx::unpack(utf8_path(package), upd, utf8_path(*cx.a.keys), cx.a.title_keys ? std::optional<fs::path>(utf8_path(*cx.a.title_keys)) : std::nullopt, utf8_path(out), say);
    } catch (const Error& e) { throw Error(format("{}\n(the package is read with your keys from {})", e.what(), *cx.a.keys)); }
    if (update_nup) nup::apply_update(utf8_path(*update_nup), utf8_path(out), say); // an update .nup over it
    say(format("  unpacked into build/dump in {}", fmt_secs(std::chrono::duration<double>(steady_clock::now() - t0).count())));
}

} // namespace

fs::path exefs_source(const fs::path& dump, const fs::path& targets) {
    fs::path d = dump / "exefs";
    std::error_code ec;
    if (!fs::is_directory(d, ec) && fs::is_regular_file(targets / "exefs" / "main", ec)) return targets / "exefs";
    return d;
}

namespace {

void scan_encrypted(const fs::path& d) {
    std::error_code ec;
    std::vector<fs::path> dirs;
    std::optional<std::string> bad;
    for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
        std::string n = path_utf8(it->path().filename());
        std::error_code e2;
        if (fs::is_directory(it->path(), e2)) {
            if (py::to_lower(n) != "romfs" && !it->is_symlink(e2)) dirs.push_back(it->path());
        } else if (!bad) {
            std::string l = py::to_lower(n);
            for (auto& x : ENCRYPTED) if (l.size() >= x.size() && l.compare(l.size() - x.size(), x.size(), x) == 0) bad = n;
        }
    }
    if (bad)
        throw Error(format("{}: encrypted packages are not read from a folder ({}). Give the package itself (--dump <game.xci|nsp> --update <update.nsp> --keys <prod.keys>), or the extracted ExeFS and RomFS folders (README, \"What you extract from your own console\").",
                           s(d), py::repr_str(*bad)));
    for (auto& x : dirs) scan_encrypted(x);
}

void step_verify(Ctx& cx) {
    if (!cx.dump) throw Error("--dump <folder> is required");
    std::string given = *cx.dump;
    std::string dump = s(dump_folder(cx, given));
    if (dump != given) unpack(cx, given, dump);
    // encrypted packages anywhere outside romfs/
    scan_encrypted(utf8_path(dump));
    fs::path exefs = exefs_source(utf8_path(dump), cx.targets), romfs = utf8_path(dump) / "romfs";
    std::error_code ec;
    if (!fs::is_directory(romfs, ec) && fs::is_directory(cx.targets / "romfs", ec)) romfs = cx.targets / "romfs"; // moved into the build folder by an earlier run (--move-dump)
    for (const fs::path* d : {&exefs, &romfs})
        if (!fs::is_directory(*d, ec)) throw Error(format("{} is missing: the dump folder needs exefs/ and romfs/", s(*d)));
    Strs warnings;
    if (game::EXEFS.empty()) throw Error(format("this checkout names no game yet: fill in tools/hlbuild/src/game.cpp", game::NAME));
    for (auto& e : game::EXEFS) {
        std::string name = e.name;
        fs::path p = exefs / utf8_path(name);
        if (!fs::is_regular_file(p, ec)) {
            if (in(game::REQUIRED, name)) throw Error(format("exefs/{} is missing: extract the whole ExeFS (main, sdk, subsdk1, rtld, main.npdm)", name));
            warnings.push_back(format("exefs/{} is missing", name));
            continue;
        }
        Bytes head(0x54, 0);
        {
            std::ifstream f(p, std::ios::binary);
            f.read(reinterpret_cast<char*>(head.data()), 0x54);
            head.resize((size_t)f.gcount());
        }
        const char* magic = name == "main.npdm" ? "META" : "NSO0";
        if (head.size() < 4 || std::memcmp(head.data(), magic, 4) != 0)
            throw Error(format("exefs/{} is not a plain {} file (magic {}): give decrypted, extracted files", name, name == "main.npdm" ? "NPDM" : "NSO",
                               py::repr_bytes(std::string(head.begin(), head.begin() + std::min<size_t>(head.size(), 4)))));
        std::string sha;
        try { sha = sha256_file(p); } catch (const Error&) {}
        if (sha == e.sha256) continue;
        std::optional<std::string> got;
        if (head.size() >= 0x54 && std::memcmp(head.data(), "NSO0", 4) == 0) got = hex(head.data() + 0x40, 0x14);
        if (e.build_id && got && *got == e.build_id) say(format("  exefs/{}: same build ID, different file (recompressed?); segment hashes are checked in convert", name));
        else if (name == "main" || name == "sdk")
            throw Error(format("exefs/{} is a different version (another update or region), or a modified file (build ID {}). This port handles only {} (main build ID {}).", name,
                               got ? *got : std::string("None"), game::VERSION, game::EXEFS[0].build_id ? game::EXEFS[0].build_id : "none"));
        else warnings.push_back(format("exefs/{} differs from the expected version (modified or other version)", name));
    }
    Manifest m = romfs_manifest(romfs);
    if (m.digest != game::ROMFS_MANIFEST.sha256) {
        bool missing = std::any_of(game::ROMFS_FILES.begin(), game::ROMFS_FILES.end(), [&](const game::RomfsFile& f) { return !m.sizes.count(f.path); });
        std::string msg = format("romfs: {} files / {} bytes, expected {} / {}", m.count, m.total, game::ROMFS_MANIFEST.count, game::ROMFS_MANIFEST.bytes);
        if (m.count < game::ROMFS_MANIFEST.count || missing) throw Error(format("{}: files are missing (incomplete extraction, or not {})", msg, game::VERSION));
        warnings.push_back(msg + ": the file list differs (other version, or modded)");
    }
    for (auto& f : game::ROMFS_FILES) {
        fs::path p = romfs / utf8_path(f.path);
        std::error_code e2;
        auto n = fs::file_size(p, e2);
        std::string h;
        try { h = sha256_file(p); } catch (const Error&) {}
        if (e2 || n != f.size || h != f.sha256) warnings.push_back(format("romfs/{} differs (corrupt, other version, or modded)", f.path));
    }
    for (auto& w : warnings) say("  warning: " + w);
    if (!warnings.empty() && !cx.a.accept_modified)
        throw Error(format("the dump differs from the supported version, {} (above). Fix it, or run again with --accept-modified to continue at your own risk (mods are not blocked, but are unsupported).", game::VERSION));
    cx.state["dump"] = given;
    cx.state["update"] = cx.a.update ? json(*cx.a.update) : json(nullptr);
    cx.state["keys"] = cx.a.keys ? json(*cx.a.keys) : json(nullptr); // the path only: the launcher fills its box with it again
    say(format("  exefs and romfs match the supported version: {} ({} RomFS files)", game::VERSION, m.count));
}

} // namespace

void copy_whole(const fs::path& from, const fs::path& to) {
    fs::path part = to;
    part += ".part";
    std::error_code ec;
    fs::copy_file(from, part, fs::copy_options::overwrite_existing, ec);
    if (ec) throw Error(s(from) + ": " + ec.message());
    fs::rename(part, to, ec);
    if (ec) throw Error(s(to) + ": " + ec.message());
}

static void remove_empty_dirs(const fs::path& d) {
    std::error_code ec;
    for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2) && !it->is_symlink(e2)) remove_empty_dirs(it->path());
    }
    fs::remove(d, ec); // fails, as it should, when something is left
}

std::string place_folder(const fs::path& dst, const fs::path& src, bool mv) {
    std::error_code ec;
    if (fs::is_symlink(dst, ec)) remove_dir_link(dst); // the link only, never what it points to
    if (!fs::is_directory(src, ec)) {
        if (fs::is_directory(dst, ec)) return "in place (moved here before)";
        throw Error(s(src) + " is missing");
    }
    std::vector<std::pair<std::string, fs::path>> files;
    walk_files(src, "", files);
    size_t placed = 0, linked = 0, removed = 0;
    for (auto& [rel, from] : files) {
        fs::path to = dst / utf8_path(rel);
        auto size = fs::file_size(from, ec);
        if (ec) throw Error(ec.message());
        std::error_code e2;
        auto have = fs::file_size(to, e2);
        if (e2 || have != size) {
            fs::create_directories(to.parent_path(), ec);
            fs::remove(to, ec);
            bool ok;
            if (mv) { fs::rename(from, to, ec); ok = !ec; }
            else { fs::create_hard_link(from, to, ec); ok = !ec; if (ok) linked++; }
            if (!ok) {
                try { copy_whole(from, to); } // another drive
                catch (const Error& e) { throw Error(format("{} -> {}: {}", s(from), s(to), e.what())); }
            }
            placed++;
        }
        if (mv) fs::remove(from, ec); // gone already when renamed
    }
    if (mv) remove_empty_dirs(src);
    else {
        // Windows names differ in case only on paper
        auto norm = [](const std::string& r) {
#ifdef _WIN32
            std::string l = r;
            for (auto& c : l) if (c >= 'A' && c <= 'Z') c += 32;
            return l;
#else
            return r;
#endif
        };
        std::unordered_set<std::string> keep;
        for (auto& f : files) keep.insert(norm(f.first));
        std::vector<std::pair<std::string, fs::path>> there;
        walk_files(dst, "", there);
        for (auto& [rel, path] : there) {
            if (keep.count(norm(rel))) continue;
            fs::remove(path, ec);
            if (ec) throw Error(format("{}: {}", s(path), ec.message()));
            removed++;
            fs::path parent = utf8_path(rel).parent_path();
            if (!parent.empty()) remove_empty_dirs(dst / *parent.begin()); // dst itself stays
        }
    }
    return format("{} files, {} {} from {}{}{}", files.size(), placed, mv ? "moved" : "copied", s(src), linked > 0 ? format(" ({} as hard links: no extra space)", linked) : "",
                  removed > 0 ? format(", {} stale removed", removed) : "");
}

bool convert_lost(const fs::path& targets) {
    fs::path exefs = targets / "exefs";
    std::error_code ec;
    for (const char* f : {"main", "main.elf", "sdk.elf", "subsdk1.elf"}) if (!fs::is_regular_file(exefs / f, ec)) return true;
    return !fs::is_regular_file(targets / "romfs" / "init.data", ec);
}

namespace {

// shutil.copy2: the bytes and the modification time
void copy2(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) throw Error(ec.message());
    auto t = fs::last_write_time(from, ec);
    if (!ec) fs::last_write_time(to, t, ec);
}

Bytes convert_nso(const fs::path& src, const fs::path& dst) {
    Converted c = nso2elf(read_file(src));
    if (!c.hashes_ok) {
        std::string r;
        for (size_t i = 0; i < c.report.size(); i++) r += (i ? "\n" : "") + c.report[i];
        throw Error(r);
    }
    write_file(dst, c.elf);
    return c.elf;
}

void step_convert(Ctx& cx) {
    if (!cx.dump) throw Error("the dump folder is not known: run with --dump <folder>");
    fs::path d0 = dump_folder(cx, *cx.dump);
    bool unpacked = s(d0) != *cx.dump;
    bool mv = cx.a.move_dump || unpacked; // what verify unpacked is moved, not copied
    std::string dump = s(d0);
    fs::path out = cx.targets / "exefs";
    fs::path d = exefs_source(utf8_path(dump), cx.targets);
    std::error_code ec;
    fs::create_directories(out, ec);
    if (ec) throw Error(ec.message());
    {
        fs::directory_iterator it(d, ec), end;
        if (ec) throw Error(format("{}: {}", s(d), ec.message()));
        for (; it != end; it.increment(ec)) {
            std::error_code e2;
            if (d != out && fs::is_regular_file(it->path(), e2)) {
                try { copy2(it->path(), out / it->path().filename()); }
                catch (const Error& x) { throw Error(format("{}: {}", s(it->path()), x.what())); }
            }
        }
    }
    for (const char* name : {"main", "sdk", "subsdk1"}) {
        try { convert_nso(out / name, out / (std::string(name) + ".elf")); }
        catch (const Error& e) { throw Error(format("{}: NSO segment hash mismatch or conversion error: corrupt or modified file\n{}", name, e.what())); }
        say(format("  {} -> targets/exefs/{}.elf, segment hashes ok", name, name));
    }
    // the game, the launcher and the run scripts read targets/romfs and targets/sysdata/fonts
    if (!mv) say("  copying the game data into targets/ (--move-dump moves it instead)");
    say(format("  targets/romfs: {}", place_folder(cx.targets / "romfs", utf8_path(dump) / "romfs", mv)));
    fs::path fonts = utf8_path(dump) / "sysdata" / "fonts";
    if (fs::is_directory(fonts, ec) || fs::is_directory(cx.targets / "sysdata" / "fonts", ec))
        say(format("  targets/sysdata/fonts: {}", place_folder(cx.targets / "sysdata" / "fonts", fonts, mv)));
    else say("  no sysdata/fonts in the dump: a font of this PC will stand in for the console's system fonts (BUILDING.md)");
    if (mv && dump == s(cx.build / "dump")) fs::remove_all(utf8_path(dump), ec); // unpacked from a package: everything it held is in targets/ now
}

std::string now_utc() {
    int64_t sec = (int64_t)std::time(nullptr);
    auto fdiv = [](int64_t a, int64_t b) { int64_t q = a / b; return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q; };
    int64_t days = fdiv(sec, 86400), rem = sec - days * 86400;
    // civil from days (Howard Hinnant)
    int64_t z = days + 719468;
    int64_t era = fdiv(z, 146097);
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp < 10 ? mp + 3 : mp - 9;
    int64_t y = yoe + era * 400 + (m <= 2 ? 1 : 0);
    return format("{:04}-{:02}-{:02} {:02}:{:02}:{:02} UTC", y, m, d, rem / 3600, rem / 60 % 60, rem % 60);
}

std::optional<std::string> jstr(const json& v, const char* k) {
    if (v.contains(k) && v[k].is_string()) return v[k].get<std::string>();
    return std::nullopt;
}

void step_mods(Ctx& cx) {
    std::string folder = abspath(cx.a.mods ? *cx.a.mods : jstr(cx.state, "mods_dir") ? *jstr(cx.state, "mods_dir") : s(layout::data_root(cx.root()) / "mods"));
    fs::path folder_p = utf8_path(folder);
    fs::path nso_p = cx.targets / "exefs" / "main", elf = cx.targets / "exefs" / "main.elf";
    std::optional<std::string> applied = jstr(cx.state, "mods");
    auto files = pchtxt::find_mods(folder_p);
    if (files.empty() && !applied) {
        say(format("  no mods (no .pchtxt / .ips files in {}): main.elf as converted", folder));
        return;
    }
    std::error_code ec;
    if (!fs::is_regular_file(nso_p, ec) || !fs::is_regular_file(elf, ec)) throw Error("targets/exefs/main / main.elf are missing: run convert first");
    auto settings = pchtxt::read_settings(layout::data_root(cx.root()) / "config" / "mods.ini"); // the launcher's Mods window switches
    auto rel = [&](const fs::path& f) { fs::path r = f.lexically_relative(folder_p); return path_utf8(r.empty() ? f : r); };
    Strs off;
    for (auto& f : files) if (!pchtxt::file_on(rel(f), settings)) off.push_back(pchtxt::rel_key(rel(f)));
    if (!off.empty()) {
        std::sort(off.begin(), off.end());
        off.erase(std::unique(off.begin(), off.end()), off.end());
        say("  switched off in config/mods.ini: " + join(off, ", "));
    }
    std::vector<pchtxt::Mod> mods;
    try { mods = pchtxt::load_mods(folder_p, nso_p, settings); } catch (const pchtxt::ModError& e) { throw Error(e.what()); }
    std::optional<std::string> want = pchtxt::fingerprint(mods);
    auto elf_hash = [&]() -> std::optional<std::string> { try { return sha256_file(elf); } catch (const Error&) { return std::nullopt; } };
    if (want == applied && (!want || elf_hash() == jstr(cx.state, "mods_elf"))) {
        say(format("  {} mod file(s), {}", files.size(), want ? "unchanged since the last build" : "no enabled patches"));
        return;
    }
    // main.elf again from the NSO, exactly as convert makes it, then the patches on top
    fs::path tmp = elf;
    tmp.replace_extension("elf.tmp");
    Bytes img;
    try { img = convert_nso(nso_p, tmp); } catch (const Error& e) { throw Error(format("main: NSO conversion error\n{}", e.what())); }
    Strs lines;
    size_t n;
    try { n = pchtxt::apply(img, mods, [&](const std::string& l) { lines.push_back(l); }); }
    catch (const pchtxt::ModError& e) { fs::remove(tmp, ec); throw Error(e.what()); }
    write_file(tmp, img);
    fs::rename(tmp, elf, ec);
    if (ec) throw Error(ec.message());
    fs::create_directories(cx.logs, ec);
    {
        std::ofstream f(cx.logs / "mods.log", std::ios::binary | std::ios::app);
        if (f) f << "\n" << now_utc() << "  " << folder << "  " << (want ? *want : "None") << "\n" << join(lines, "\n") << "\n";
    }
    for (auto& l : lines) say(l);
    say(format("  main.elf: {}", want ? format("{} bytes patched by {} enabled patch(es) from {} file(s)", n, mods.size(), files.size()) : std::string("unpatched again (no enabled patches left)")));
    if (want != applied) {
        auto it = std::find(STEPS.begin(), STEPS.end(), "mods");
        Strs redo;
        auto& done = cx.done();
        for (auto j = it + 1; j != STEPS.end(); ++j) if (done.contains(*j)) redo.push_back(*j);
        for (auto& st : redo) done.erase(st);
        if (!redo.empty()) say(format("  the mods changed: {} run again", join(redo, ", ")));
    }
    cx.state["mods"] = want ? json(*want) : json(nullptr);
    cx.state["mods_elf"] = want ? (elf_hash() ? json(*elf_hash()) : json(nullptr)) : json(nullptr);
    if (cx.a.mods) cx.state["mods_dir"] = folder;
}

void step_tables(Ctx& cx) {
    fs::path root = cx.root();
    cx.logged("tables", [&](const compile::Log& log) { tables::run(root, log); });
}

void step_lift(Ctx& cx) {
    fs::path elf = cx.targets / "exefs" / "main.elf", out = cx.build / "gen_eh";
    cx.logged("lift", [&](const compile::Log& log) {
        Bytes img;
        try { img = read_file(elf); } catch (const Error& e) { throw Error(s(elf) + ": " + e.what()); }
        lifter::Image im = lifter::Image::main(img);
        game::patches(im);
        lifter::eh::lift_main(im, out, log);
    });
}

void step_compile(Ctx& cx) {
    std::string repo = cx.repo, clang = cx.clang;
    size_t jobs = cx.jobs;
    std::string out = cx.logged("compile", [&](const compile::Log& log) { compile::run_step(repo, clang, host_target(), jobs, child_env, log); });
    std::string found = "compiled";
    for (auto& l : py::splitlines(out)) if (l.rfind("compiled ", 0) == 0) { found = l; break; }
    say("  " + found);
}

Strs link_outputs(Target t) {
    if (t == Target::Windows) return {"game.dll", "hotel-luigi-runtime.exe"};
    if (t == Target::MacOS) return {"game.dylib", "libhotelluigi.dylib", "hotel-luigi-runtime"};
    return {"game.so", "libhotelluigi.so", "hotel-luigi-runtime"};
}

void step_link(Ctx& cx) {
    fs::path root = cx.root();
    std::string clang = cx.clang;
    Target t = host_target();
    cx.logged("link", [&](const compile::Log& log) { link::run_step(root, clang, t, child_env, log); });
    Strs files = link_outputs(t);
    std::error_code ec;
    for (auto& f : files)
        if (!fs::is_regular_file(cx.build / utf8_path(f), ec)) throw Error(format("build/{} is missing after the link step (see {})", f, s(cx.logs / "link.log")));
    auto mb = [&](const std::string& f) { std::error_code e; auto n = fs::file_size(cx.build / utf8_path(f), e); return e ? 0.0 : (double)n / (double)(1 << 20); };
    say(format("  build/{} {:.0f} MB, {} {:.1f} MB ({})", files[0], mb(files[0]), files[1], mb(files[1]), link::has_prebuilt(root) ? "prebuilt" : "built here"));
}

void step_check(Ctx&) { say("  skipped (a developer's check of the lifter against Unicorn)"); }

// A newer Hotel Luigi unpacked over a finished build: the files the later steps read have changed, so tables, lift,
// compile, link, text and check run again (compile then compiles only the C files that changed). This program itself
// stands for the lifter and the build scripts.
struct Glob { const char* dir; Strs exts; };
const std::vector<Glob> SOURCE_GLOBS = {{"lifter", {".txt", ".h"}},      {"runtime", {".c", ".h", ".inc"}},   {"runtime/gen_static", {""}}, {"runtime/linux", {".c", ".h"}},
                                        {"runtime/linux/GL", {".h"}},    {"runtime/posix", {".c", ".h"}},     {"runtime/split", {".h"}},    {"runtime/freestanding", {".h"}}};

std::optional<fs::path> current_exe() {
#ifdef _WIN32
    wchar_t buf[32768];
    DWORD n = GetModuleFileNameW(nullptr, buf, 32768);
    if (!n) return std::nullopt;
    return fs::path(std::wstring(buf, n));
#else
    std::error_code ec;
    auto p = fs::read_symlink("/proc/self/exe", ec);
    if (ec) return std::nullopt;
    return p;
#endif
}

std::string source_fingerprint(const fs::path& repo) {
    Sha256 h;
    for (auto& g : SOURCE_GLOBS) {
        Strs files;
        std::error_code ec;
        for (fs::directory_iterator it(repo / g.dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!fs::is_regular_file(it->path(), e2)) continue;
            std::string n = path_utf8(it->path().filename());
            if (n.empty() || n[0] == '.') continue;
            bool ok = false;
            for (auto& x : g.exts) if (n.size() >= x.size() && n.compare(n.size() - x.size(), x.size(), x) == 0) ok = true;
            if (ok) files.push_back(n);
        }
        std::sort(files.begin(), files.end());
        for (auto& n : files) {
            std::string tag = format("{}/{}", g.dir, n);
            h.update((const uint8_t*)tag.data(), tag.size());
            uint8_t z = 0;
            h.update(&z, 1);
            Bytes c;
            try { c = read_file(repo / g.dir / utf8_path(n)); } catch (const Error&) {}
            Bytes d = sha256(c.data(), c.size());
            h.update(d.data(), d.size());
        }
    }
    if (auto exe = current_exe()) {
        try {
            Bytes b = read_file(*exe);
            h.update((const uint8_t*)"hlbuild\0", 8);
            Bytes d = sha256(b.data(), b.size());
            h.update(d.data(), d.size());
        } catch (const Error&) {}
    }
    return hex(h.finish()).substr(0, 20);
}

std::optional<std::string> package_version(const fs::path& repo) {
    try {
        Bytes b = read_file(repo / "VERSION");
        std::string t = py::trim(std::string(b.begin(), b.end()));
        if (!t.empty()) return t;
    } catch (const Error&) {}
    return std::nullopt;
}

} // namespace

int main(const std::vector<std::string>& argv) {
    Args a;
    try { a = parse(argv); }
    catch (const Error& e) { std::fprintf(stderr, "%s\nhlbuild setup: error: %s\n", USAGE, e.what()); return 2; }
    std::string repo = abspath(a.repo ? *a.repo : ".");
    fs::path build = layout::build(utf8_path(repo));
    Ctx cx;
    cx.repo = repo;
    cx.targets = layout::targets(utf8_path(repo));
    cx.logs = build / "logs";
    cx.build = build;
    cx.state_file = build / "setup_state.json";
    try {
        Bytes b = read_file(cx.state_file);
        json v = json::parse(b.begin(), b.end(), nullptr, false);
        if (v.is_object()) cx.state = v;
    } catch (const Error&) {}
    cx.dump = a.dump ? std::optional<std::string>(abspath(*a.dump)) : jstr(cx.state, "dump");
    cx.jobs = a.jobs && *a.jobs > 0 ? *a.jobs : default_jobs();
    cx.a = a;
    cx.done();
    if (cx.a.status) {
        auto done = cx.done();
        for (auto& st : STEPS) {
            std::string v = "-";
            if (done.contains(st) && done[st].is_number()) v = format("done ({})", fmt_secs(done[st].get<double>()));
            say(format("{:<8} {}", st, v));
        }
        return 0;
    }
    // the launcher's licence ticks: optional, so a failed download is a warning and the build goes on
    if (!cx.a.accept_licenses.empty()) {
        try { runtimes::fetch(layout::data_root(utf8_path(repo)), cx.a.accept_licenses, say); }
        catch (const Error&) {
            // the launcher's --prepare matches this line's start (launcher/src/build_runner.cpp BuildRunner::line)
            say("runtimes: not downloaded (above), the build goes on; the game runs FSR 3.1 in its place. Prepare again to retry.");
        }
    }
    if (cx.a.dump) {
        if (cx.dump && jstr(cx.state, "dump") && *cx.dump != *jstr(cx.state, "dump")) cx.done() = json::object(); // another dump: everything is made again
        if (cx.a.update && jstr(cx.state, "update") != cx.a.update) cx.done() = json::object(); // another update with the same package: the same
    }
    Strs todo;
    for (auto& st : STEPS) if (!cx.a.only || in(ALWAYS, st) || st == *cx.a.only) todo.push_back(st);
    std::string fp = source_fingerprint(utf8_path(repo));
    auto any_done = [&](const Strs& v) { for (auto& st : v) if (cx.done().contains(st)) return true; return false; };
    if (!cx.a.only && jstr(cx.state, "source_fp") != std::optional<std::string>(fp) && any_done(REDO_ON_UPDATE)) {
        Strs redo;
        for (auto& st : REDO_ON_UPDATE) if (cx.done().contains(st)) redo.push_back(st);
        for (auto& st : redo) cx.done().erase(st);
        say(format("Hotel Luigi itself changed since the last build (an update): {} run again; compile redoes only the files that changed", join(redo, ", ")));
    }
    if (cx.a.from) {
        auto it = std::find(STEPS.begin(), STEPS.end(), *cx.a.from);
        for (; it != STEPS.end(); ++it) cx.done().erase(*it);
    }
    // a convert marked done whose files are gone converts again; what the later steps made from them still stands
    if (cx.done().contains("convert") && convert_lost(cx.targets)) cx.done().erase("convert");
    // a link marked done whose files are gone (deleted, or made by an older Hotel Luigi under other names) links again
    if (cx.done().contains("link")) {
        std::error_code ec;
        bool gone = false;
        for (auto& f : link_outputs(host_target())) if (!fs::is_regular_file(cx.build / utf8_path(f), ec)) gone = true;
        if (gone) { auto it = std::find(STEPS.begin(), STEPS.end(), "link"); for (; it != STEPS.end(); ++it) cx.done().erase(*it); }
    }
    auto t_all = steady_clock::now();
    size_t n = STEPS.size();
    for (size_t i = 0; i < n; i++) {
        const std::string& st = STEPS[i];
        bool already = cx.done().contains(st);
        if (!in(todo, st) || (already && !in(ALWAYS, st) && !cx.a.only)) continue;
        say(format("[{}/{}] {} ...", i + 1, n, st));
        auto t0 = steady_clock::now();
        std::optional<std::string> err;
        try {
            if (st == "deps") step_deps(cx);
            else if (st == "verify") step_verify(cx);
            else if (st == "convert") step_convert(cx);
            else if (st == "mods") step_mods(cx);
            else if (st == "tables") step_tables(cx);
            else if (st == "lift") step_lift(cx);
            else if (st == "compile") step_compile(cx);
            else if (st == "link") step_link(cx);
            else step_check(cx);
        } catch (const Error& e) { err = e.what(); }
        catch (const std::exception& e) { err = format("internal error in hlbuild ({}); please report it with build/logs", e.what()); } // a bug ends the step with a message, not without its FAILED line
        if (err) {
            say(format("[{}/{}] {}: FAILED\n{}", i + 1, n, st, *err));
            cx.save();
            return 1;
        }
        double secs = std::round(std::chrono::duration<double>(steady_clock::now() - t0).count() * 10.0) / 10.0;
        cx.done()[st] = secs;
        cx.save();
        say(format("[{}/{}] {}: ok  {}", i + 1, n, st, fmt_secs(secs)));
    }
    say(format("setup: {} this run", fmt_secs(std::chrono::duration<double>(steady_clock::now() - t_all).count())));
    bool all = true;
    for (auto& st : STEPS) if (!cx.done().contains(st)) all = false;
    if (all) {
        cx.state["source_fp"] = fp; // the build matches these files (and this package version)
        if (auto v = package_version(utf8_path(repo))) cx.state["version"] = *v;
        cx.save();
        say(format("Start the game: build/{} targets/exefs/main.elf", game_exe(host_target())));
    }
    return 0;
}

} // namespace hl::setup
