#include "link.h"
#include "game.h"
#include "layout.h"
#include "nlohmann/json.hpp"
#include "py.h"
#include "tables.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <format>
#include <mutex>
#include <set>
#include <thread>

namespace hl::link {
using std::format;
using json = nlohmann::ordered_json;
using compile::tail;

// the runtime's sources, without the player's tables; on Linux also the POSIX platform layer (POSIX_SOURCES)
static const std::vector<std::string> HOST_SOURCES = {
    "hostrt.c", "boot.c", "nnsdk.c", "libcxx.c", "os_threads.c", "nvn_stub.c", "nvn_gl.c", "nvn_vk.c", "mx_translate.c", "tex_decode.c", "tex_pack.c", "nnfs.c", "clib.c",
    "nntime.c", "nnhid.c", "nnpad_sdl.c", "display.c", "nnpl.c", "nnfontll.c", "nnmovie.c", "nnmisc.c", "nnaudio.c", "plat_audio_sdl.c", "nnmovie_mf.c", "nniostream.c",
    "nncxxrt.c", "nncxxlib.c", "nnlibc2.c", "sdklift_rt.c", "nnsdk2.c", "nnnet.c", "nnfsdir.c", "nnunwind.c", "nvn_sdk.c", "nvn_c4.c", "nvn_c5.c", "gfx_options.c", "hitch.c",
    "r2_imports.c", "b3_imports.c", "watch.c", "gamedll.c", "pcmenu.c", "pcmenu_ui.cpp", "console.c"};
static const std::vector<std::string> POSIX_SOURCES = {"plat_posix.c"};
const std::vector<std::string> TABLE_SOURCES = {"gen/sdkdata.c", "gen/sdklift_gen.c", "hl_tables.c"};
// SDL3, OpenGL and FFmpeg (movies): the system's, or in CI the ones a release ships beside the runtime
static const std::vector<std::string> LIBS = {"-lSDL3", "-lGL", "-ldl", "-lpthread", "-lm", "-lavformat", "-lavcodec", "-lswscale", "-lswresample", "-lavutil"};
// macOS: SDL3 and FFmpeg (Homebrew's), and the system's OpenGL framework for the GL names nvn_gl.c refers to
static const std::vector<std::string> MAC_LIBS = {"-lSDL3", "-framework", "OpenGL", "-framework", "Foundation" /* NSProcessInfo, through the Objective-C runtime (display.c no_app_nap) */,
                                                  "-lobjc", "-lavformat", "-lavcodec", "-lswscale", "-lswresample", "-lavutil"};
// Windows: SDL3, FFmpeg (movies), and the system's libraries (Media Foundation for the album's clips, waveOut)
static const std::vector<std::string> WIN_LIBS = {"-lSDL3", "-lavformat", "-lavcodec", "-lswscale", "-lswresample", "-lavutil", "-luser32", "-lgdi32", "-lwinmm", "-lsynchronization", "-lmfplat",
                                                  "-lmfreadwrite", "-lmfuuid", "-lole32", "-lshlwapi", "-lopengl32", "-lws2_32", "-ladvapi32", "-luuid"};
// the shader compiler shim's glslang: the system's shared libraries; DUMP2NATIVE_GLSLANG_LIBS replaces it (CI: a static glslang)
static const char* const GLSLANG_LIBS = "-lglslang -lglslang-default-resource-limits";
// what game.dll exports to booside-runtime.exe (runtime/split, gen/sdkdata.c, gen/sdklift_gen.c, game_shim_eh.c): the
// functions, then the data. A name the runtime uses and this list lacks fails the runtime's link (CI), not the player's.
static const std::vector<std::string> GAME_EXPORT_FUNCS = {"game_bind", "game_eh_bind"};
static const std::vector<std::string> GAME_EXPORT_DATA = {
    "sdk_data", "sdk_data_count", "sdk_fns", "sdk_fn_count", "sdk_host_names", "sdk_host_name_count", "hl_layout_FILE_IMAGE", "hl_layout_IMAGE_SIZE", "hl_layout_GUEST_RO_END",
    "hl_layout_RELA", "hl_layout_RELASZ", "hl_layout_JMPREL", "hl_layout_PLTRELSZ", "hl_layout_MAIN_SYMTAB", "hl_layout_MAIN_STRTAB", "hl_layout_INIT_ARRAY_OFF",
    "hl_layout_INIT_ARRAY_SIZE", "hl_layout_DT_INIT_OFF", "hl_layout_SDK_IMAGE_SPAN", "hl_layout_NNINIT_STARTUP_OFF", "hl_layout_NN_MAIN_OFF", "hl_layout_GAME_ALIGNED_ALLOC_OFF",
    "hl_layout_GAME_FREE_OFF", "hl_layout_GAME_OPDELETE_OFF", "hl_sdka_chip_descriptor", "hl_sdka_format_count", "hl_sdka_format_table", "hl_sdka_nvnTextureBuilderGetRawStorageClass",
    "hl_sdka_nvnTextureBuilderGetSparseTileLayout", "hl_sdka_nvnTextureBuilderGetStorageAlignment", "hl_sdka_nvnTextureBuilderGetStorageClass", "hl_sdka_nvnTextureBuilderGetStorageSize",
    "hl_sdka_nvnTextureGetRawStorageClass", "hl_sdka_nvnTextureGetSparseTileLayout", "hl_sdka_nvnTextureGetStorageClass", "hl_sdka_nvnTextureGetStorageSize", "hl_sdka_texture_layout",
    "hl_sdka_vt_hal_gm200", "hl_sdka_vt_nvgpu_device", "hl_nvn_devinfo_count", "hl_nvn_devinfo_sdk"};
// the UCRT's import library (mingw-w64's), which game.dll links against on the player's PC
static const char* const UCRT_IMPLIB = "libucrtbase.a";

// what `dump2native runtime` makes (with the libraries it was linked against copied beside it beforehand); the .o and .a
// files are inputs of the player's link, not copied into build/
static std::vector<std::string> runtime_files(Target t) {
    switch (t) {
    case Target::Linux: return {"libhotelluigi.so", "booside-runtime", "libhl_glslang.so", "game_shim_eh.o"};
    case Target::Windows: return {"booside-runtime.exe", "hl_glslang.dll", "game_shim_eh.o", UCRT_IMPLIB};
    default: return {"libhotelluigi.dylib", "booside-runtime", "libhl_glslang.dylib", "game_shim_eh.o"};
    }
}

namespace {
std::string s(const fs::path& p) { return path_utf8(p); }
using Strs = std::vector<std::string>;
void add(Strs& a, const Strs& b) { a.insert(a.end(), b.begin(), b.end()); }
std::string lossy(const std::string& o) { return py::lossy_utf8(Bytes(o.begin(), o.end())); }
std::string trim_ws(const std::string& x) { return py::trim(x); }
} // namespace

std::vector<std::string> freestanding(const fs::path& repo) { return {"-nostdlibinc", "-isystem", s(repo / "runtime" / "freestanding")}; }

std::vector<std::string> table_flags(Target t) {
    Strs flags = {"-O1", "-g", "-Wno-everything", "-fno-strict-aliasing"};
    add(flags, cpu_flags(t));
    if (!is_windows(t)) add(flags, {"-fPIC", "-D__declspec(x)="});
    return flags;
}

static void walk(const fs::path& dir, const std::string& rel, Strs& out) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = path_utf8(it->path().filename());
        std::string r = rel + "/" + name;
        std::error_code e2;
        if (fs::is_directory(it->path(), e2)) { if (r != "runtime/gen") walk(it->path(), r, out); }
        else if (fs::is_regular_file(it->path(), e2)) out.push_back(r);
    }
}

std::vector<std::string> source_files(const fs::path& repo) {
    Strs files;
    walk(repo / "runtime", "runtime", files);
    walk(repo / "lm3" / "runtime", "lm3/runtime", files);
    files.push_back("lm3/lifter/sdklift_install.txt");
    std::sort(files.begin(), files.end());
    return files;
}

std::string files_hash(const fs::path& repo, const std::vector<std::string>& files) {
    Sha256 h;
    for (auto& r : files) {
        h.update((const uint8_t*)r.data(), r.size());
        uint8_t z = 0;
        h.update(&z, 1);
        Bytes c;
        try { c = read_file(repo / utf8_path(r)); } catch (const Error&) {}
        Bytes d = sha256(c.data(), c.size());
        h.update(d.data(), d.size());
    }
    return hex(h.finish());
}

std::string sources_hash(const fs::path& repo) { return files_hash(repo, source_files(repo)); }

namespace {

struct Clang {
    std::string path;
    Target t;
    const compile::EnvFn& env;

    RunResult run_args(const Strs& args) const {
        Command c(path);
        env(c);
        c.add(clang_flags(t)).add(args);
        return run(c);
    }

    // `-c src -o obj` for each (src, obj) on default_jobs threads: the failures (name, output), in order
    std::vector<std::pair<std::string, std::string>> compile_all(const std::vector<std::pair<fs::path, fs::path>>& jobs, const Strs& flags) const {
        std::mutex mu;
        std::vector<std::tuple<size_t, std::string, std::string>> failed;
        std::atomic<size_t> next{0};
        std::vector<std::thread> pool;
        for (size_t k = 0; k < default_jobs(); k++) {
            pool.emplace_back([&] {
                for (;;) {
                    size_t i = next.fetch_add(1);
                    if (i >= jobs.size()) break;
                    Strs a{"-c"};
                    add(a, flags);
                    add(a, {s(jobs[i].first), "-o", s(jobs[i].second)});
                    RunResult r = run_args(a);
                    if (r.code != std::optional<int>(0)) {
                        std::lock_guard<std::mutex> g(mu);
                        failed.emplace_back(i, path_utf8(jobs[i].first.filename()), lossy(r.out));
                    }
                }
            });
        }
        for (auto& th : pool) th.join();
        std::sort(failed.begin(), failed.end(), [](auto& a, auto& b) { return std::get<0>(a) < std::get<0>(b); });
        std::vector<std::pair<std::string, std::string>> out;
        for (auto& [i, n, o] : failed) out.emplace_back(n, o);
        return out;
    }

    // the compiler's own helper routines (128-bit division, conversions; on Windows the stack probe) for game.so, which
    // links no C library: clang's compiler-rt builtins, else the libgcc.a it finds; none when it has neither
    std::optional<std::string> builtins() const {
        for (const Strs& args : {Strs{"--rtlib=compiler-rt", "-print-libgcc-file-name"}, Strs{"-print-libgcc-file-name"}}) {
            RunResult r = run_args(args);
            std::string p = trim_ws(lossy(r.out));
            fs::path pp = utf8_path(p);
            std::error_code ec;
            if (r.code == std::optional<int>(0) && pp.is_absolute() && fs::is_regular_file(pp, ec)) return p;
        }
        return std::nullopt;
    }
};

// game.def: game.dll's exports (GAME_EXPORTS)
std::string game_def() {
    std::string d = "LIBRARY game.dll\nEXPORTS\n";
    for (auto& f : GAME_EXPORT_FUNCS) d += format("    {}\n", f);
    for (auto& v : GAME_EXPORT_DATA) d += format("    {} DATA\n", v);
    for (auto& v : game::EXPORTS) d += format("    {} DATA\n", v);
    return d;
}

void fail_log(const compile::Log& log, const std::string& out, size_t n) { log(tail(lossy(out), n)); }

std::string glslang_libs() {
    const char* e = std::getenv("DUMP2NATIVE_GLSLANG_LIBS");
    return e ? e : GLSLANG_LIBS;
}

// steps 3 to 5 of build_runtime for macOS (the module comment has the linking)
void build_runtime_macos(const fs::path& repo, const Clang& cl, const std::vector<std::pair<fs::path, fs::path>>& jobs, const fs::path& out, const fs::path& stub,
                         const compile::Log& log) {
    fs::path rt = repo / "runtime";
    auto name = [](const std::string& n) { return Strs{"-Xlinker", "-install_name", "-Xlinker", "@rpath/" + n}; };
    Strs beside = {"-Xlinker", "-rpath", "-Xlinker", "@loader_path"};
    Strs lookup = {"-Xlinker", "-undefined", "-Xlinker", "dynamic_lookup"};
    // 3. libhotelluigi.dylib, needing game.dylib (beside it), linked against an empty one of that name
    fs::path stand_in = stub / "game.dylib";
    Strs a = {"-shared", "-x", "c", "/dev/null"};
    add(a, name("game.dylib"));
    add(a, {"-o", s(stand_in)});
    RunResult r = cl.run_args(a);
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error("the stand-in game.dylib did not link"); }
    fs::path host = out / "libhotelluigi.dylib";
    a = {"-shared", "-g"};
    for (auto& j : jobs) a.push_back(s(j.second));
    add(a, lookup);
    add(a, {"-Xlinker", "-needed_library", "-Xlinker", s(stand_in)});
    add(a, beside);
    add(a, name("libhotelluigi.dylib"));
    add(a, lib_dirs(cl.t));
    add(a, MAC_LIBS);
    add(a, {"-o", s(host)});
    r = cl.run_args(a);
    log(format("libhotelluigi.dylib: link exit {}", r.code.value_or(-1)));
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 6000); throw Error("libhotelluigi.dylib did not link"); }
    // 4. booside-runtime: the same runtime as a program of its own
    fs::path exe = out / "booside-runtime";
    a = {"-g", s(rt / "hl_main.c"), s(host)};
    add(a, beside);
    add(a, {"-o", s(exe)});
    r = cl.run_args(a);
    log(format("booside-runtime: link exit {}", r.code.value_or(-1)));
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error("booside-runtime did not link"); }
    // 5. the shader compiler shim
    fs::path so = out / "libhl_glslang.dylib";
    a = {"-shared", "-fPIC", "-O2", "-w", "-D__declspec(x)=", "-I", s(rt / "posix"), "-I", s(rt / "macos"), "-I", s(rt)};
    add(a, lib_dirs(cl.t));
    a.push_back(s(rt / "vk_glslang_shim.c"));
    for (auto& w : py::split_whitespace(glslang_libs())) a.push_back(w);
    add(a, {"-lSPIRV-Tools-opt", "-lSPIRV-Tools"}); // the optimizer the shim runs there (vk_glslang_shim.c)
    add(a, lookup);                                 // InitOnceExecuteOnce is the runtime's (plat_posix.c)
    add(a, name("libhl_glslang.dylib"));
    add(a, {"-o", s(so)});
    r = cl.run_args(a);
    log(format("libhl_glslang.dylib: exit {}", r.code.value_or(-1)));
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error("libhl_glslang.dylib did not build"); }
}

} // namespace

bool make_way(const fs::path& f) {
    std::error_code ec;
    if (!fs::exists(f, ec) || fs::remove(f, ec)) return false;
    fs::path old = f.parent_path() / "old";
    fs::create_directories(old, ec);
    if (ec) throw Error(s(old) + ": " + ec.message());
    std::string name = path_utf8(f.filename());
    fs::path freep;
    for (int n = 0;; n++) {
        freep = old / utf8_path(format("{}.{}", name, n));
        if (!fs::exists(freep, ec)) break;
    }
    fs::rename(f, freep, ec);
    if (ec) throw Error(s(f) + ": " + ec.message());
    return true;
}

namespace {

// steps 3 to 5 of build_runtime for Windows
void build_runtime_windows(const fs::path& repo, const Clang& cl, const std::vector<std::pair<fs::path, fs::path>>& jobs, const fs::path& out, const fs::path& objdir,
                           const compile::Log& log) {
    fs::path rt = repo / "runtime";
    // 3. game.dll's import library, from game.def (llvm-dlltool beside clang): the program imports its tables
    fs::path def = objdir / "game.def";
    std::string gd = game_def();
    write_file(def, Bytes(gd.begin(), gd.end()));
    fs::path implib = objdir / "libgame.dll.a";
    fs::path dlltool = utf8_path(cl.path).replace_filename(exe_name("llvm-dlltool"));
    Command c(s(dlltool));
    c.add({"-m", "i386:x86-64", "-D", "game.dll", "-d", s(def), "-l", s(implib)});
    RunResult r = run(c);
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error(s(dlltool) + " could not make game.dll's import library"); }
    // 4. booside-runtime.exe: the whole runtime, with its debug information in a PDB and a fixed base (crash addresses
    // as the logs print them), and its manifest (runtime/win32: UTF-8 as its code page, for paths with any letters in them)
    fs::path res = objdir / "booside-runtime.res";
    fs::path rc = utf8_path(cl.path).replace_filename(exe_name("llvm-rc"));
    Command c2(s(rc));
    c2.add({"-FO", s(res), s(rt / "win32" / "booside-runtime.rc")});
    r = run(c2);
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error(s(rc) + " could not compile the program's resources"); }
    fs::path exe = out / "booside-runtime.exe";
    make_way(exe); // lld cannot replace a running one
    Strs a = {"-fuse-ld=lld", "-g"};
    for (auto& j : jobs) a.push_back(s(j.second));
    a.push_back(s(implib));
    a.push_back(s(res));
    add(a, WIN_LIBS);
    fs::path pdb = exe;
    pdb.replace_extension(".pdb");
    add(a, {"-Xlinker", "--pdb=" + s(pdb), "-Wl,--disable-dynamicbase", "-o", s(exe)});
    r = cl.run_args(a);
    log(format("booside-runtime.exe: link exit {}", r.code.value_or(-1)));
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 6000); throw Error("booside-runtime.exe did not link"); }
    // 5. the shader compiler shim, which the program loads beside it; DUMP2NATIVE_GLSLANG_LIBS: a static glslang (CI)
    fs::path dll = out / "hl_glslang.dll";
    make_way(dll);
    a = {"-shared", "-O2", "-w", "-I", s(rt), s(rt / "vk_glslang_shim.c")};
    for (auto& w : py::split_whitespace(glslang_libs())) a.push_back(w);
    add(a, {"-o", s(dll)});
    r = cl.run_args(a);
    log(format("hl_glslang.dll: exit {}", r.code.value_or(-1)));
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error("hl_glslang.dll did not build"); }
    // 6. the UCRT's import library, as this compiler's mingw-w64 has it, for game.dll
    r = cl.run_args({std::string("-print-file-name=") + UCRT_IMPLIB});
    fs::path ucrt = utf8_path(trim_ws(lossy(r.out)));
    std::error_code ec;
    if (r.code != std::optional<int>(0) || !ucrt.is_absolute() || !fs::is_regular_file(ucrt, ec))
        throw Error(format("{} not found by {} (a mingw-w64 toolchain such as llvm-mingw builds the runtime)", UCRT_IMPLIB, cl.path));
    fs::copy_file(ucrt, out / UCRT_IMPLIB, fs::copy_options::overwrite_existing, ec);
    if (ec) throw Error(s(ucrt) + ": " + ec.message());
}

} // namespace

void build_runtime(const fs::path& repo, const std::string& clang, Target t, const compile::EnvFn& env, const fs::path& out, const fs::path& objdir, const fs::path& install_inc,
                   const compile::Log& log) {
    Clang cl{clang, t, env};
    fs::path rt = repo / "runtime";
    fs::path stub = objdir / "stub";
    std::error_code ec;
    fs::create_directories(stub, ec);
    if (ec) throw Error(ec.message());
    fs::create_directories(out, ec);
    if (ec) throw Error(ec.message());

    // 1. the host runtime, with runtime/split in place of the player's tables
    Strs flags;
    if (!is_windows(t)) add(flags, {"-I", s(rt / "posix")});
    if (is_macos(t)) add(flags, {"-I", s(rt / "macos")}); // what glibc and Mesa have and macOS lacks (malloc.h, GL/gl.h)
    add(flags, {"-O2", "-g", "-Wno-everything", "-fno-strict-aliasing"});
    add(flags, {"-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics"}); // pcmenu_ui.cpp: no C++ library to link
    add(flags, cpu_flags(t));
    add(flags, lib_dirs(t));
    if (is_windows(t)) flags.push_back("-gcodeview"); // debug information in a PDB beside the program (crash addresses -> source)
    fs::path game_rt = layout::game(repo) / "runtime";
    for (const fs::path& d : {rt / "split", rt, game_rt, rt / "gen_static", install_inc}) add(flags, {"-I", s(d)});
    add(flags, {"-Dfn_table=(*game_fn_table_p)", "-Dfn_table_count=(*game_fn_table_count_p)", "-Ddyn_syms=(*game_dyn_syms_p)", "-Ddyn_sym_count=(*game_dyn_sym_count_p)"});
    // the version in the window's title and the log: the release's name, else the build number (how many commits there are)
    {
        const char* v = std::getenv("HL_VERSION");
        std::string ver = v ? v : "";
        if (ver.empty()) {
            Command g("git");
            g.add({"-C", s(repo), "rev-list", "--count", "HEAD"});
            try {
                RunResult n = run(g);
                if (n.code == std::optional<int>(0)) ver = py::trim(n.out);
            } catch (const Error&) {}                    // no git here: no number
        }
        if (!ver.empty() && std::all_of(ver.begin(), ver.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-'; })) flags.push_back("-DHL_VERSION=\"" + ver + "\"");
    }
    if (is_windows(t)) add(flags, {"-D_WIN32_WINNT=0x0A00", "-Werror=unknown-attributes"}); // mingw-w64 defaults to Windows 7; every thread-local must stay one (finding 100)
    else add(flags, {"-D_GNU_SOURCE", "-fPIC", "-D__declspec(x)=", "-D__stdcall=", "-D__cdecl="});
    add(flags, {"-Werror=implicit-function-declaration", "-Werror=incompatible-function-pointer-types", "-Werror=int-conversion"});
    auto t0 = std::chrono::steady_clock::now();
    auto el = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    std::vector<std::pair<fs::path, fs::path>> jobs;
    auto obj_of = [&](const std::string& n) { return objdir / utf8_path(path_utf8(utf8_path(n).stem()) + ".obj"); };
    for (auto& n : HOST_SOURCES) jobs.emplace_back(rt / utf8_path(n), obj_of(n));
    if (!is_windows(t)) for (auto& n : POSIX_SOURCES) jobs.emplace_back(rt / utf8_path(n), obj_of(n));
    for (auto& n : game::RUNTIME_SOURCES) jobs.emplace_back(game_rt / utf8_path(n), obj_of(n));
    auto failed = cl.compile_all(jobs, flags);
    log(format("host: {} files compiled in {:.0f}s, {} failed", jobs.size(), el(), failed.size()));
    for (auto& [name, o] : failed) log(format("==== {}\n{}", name, tail(o, 2500)));
    if (!failed.empty()) throw Error("the host runtime did not compile");

    // 2. game.so's own part of the runtime: the calls back into the host, the landing-pad resume, host versions of
    // game functions (on Windows also game.dll's entry point: it is linked without the C runtime)
    Strs a = {"-c", "-O2", "-w"};
    add(a, cpu_flags(t));
    if (is_windows(t)) a.push_back("-DHL_GAME_NOSTDLIB"); else add(a, {"-fPIC", "-D__declspec(x)="});
    add(a, {"-I", s(rt), s(game_rt / "game_shim_eh.c"), "-o", s(out / "game_shim_eh.o")});
    RunResult r = cl.run_args(a);
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error("game_shim_eh.c did not compile"); }

    if (is_windows(t)) return build_runtime_windows(repo, cl, jobs, out, objdir, log);
    if (is_macos(t)) return build_runtime_macos(repo, cl, jobs, out, stub, log);

    // 3. libhotelluigi.so, needing game.so (beside it, rpath $ORIGIN), linked against an empty one of that name: the
    // values from the dump are only looked up when the game starts
    r = cl.run_args({"-shared", "-nostdlib", "-fuse-ld=lld", "-x", "c", "/dev/null", "-Xlinker", "-soname=game.so", "-o", s(stub / "game.so")});
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error("the stand-in game.so did not link"); }
    fs::path host = out / "libhotelluigi.so";
    a = {"-shared", "-fuse-ld=lld", "-g", "-Xlinker", "--no-dependent-libraries"};
    for (auto& j : jobs) a.push_back(s(j.second));
    add(a, {"-Xlinker", "--no-as-needed", s(stub / "game.so")});
    add(a, {"-Xlinker", "-rpath=$ORIGIN", "-Xlinker", "-soname=libhotelluigi.so"});
    add(a, LIBS);
    add(a, {"-o", s(host)});
    r = cl.run_args(a);
    log(format("libhotelluigi.so: link exit {}", r.code.value_or(-1)));
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 6000); throw Error("libhotelluigi.so did not link"); }

    // 4. booside-runtime: the same runtime as a program of its own (the launcher starts it when it cannot load the
    // library); what libhotelluigi.so needs from game.so is resolved when it runs
    fs::path exe = out / "booside-runtime";
    a = {"-fuse-ld=lld", "-g", s(rt / "hl_main.c"), s(host), "-Xlinker", "-rpath=$ORIGIN", "-Xlinker", "--allow-shlib-undefined", "-o", s(exe)};
    r = cl.run_args(a);
    log(format("booside-runtime: link exit {}", r.code.value_or(-1)));
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error("booside-runtime did not link"); }

    // 5. the shader compiler shim; LoadLibraryA("hl_glslang.dll") opens it beside the program
    fs::path so = out / "libhl_glslang.so";
    a = {"-shared", "-fPIC", "-O2", "-w", "-D_GNU_SOURCE", "-D__declspec(x)=", "-I", s(rt / "posix"), "-I", s(rt), s(rt / "vk_glslang_shim.c")};
    for (auto& w : py::split_whitespace(glslang_libs())) a.push_back(w);
    add(a, {"-o", s(so)});
    r = cl.run_args(a);
    log(format("libhl_glslang.so: exit {}", r.code.value_or(-1)));
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 3000); throw Error("libhl_glslang.so did not build"); }
}

namespace {

// game.so: the lifted objects, game_shim_eh.o and the player's tables, linked without the C library (what they call
// in it, and in the runtime, is found when the game starts). game.dll: the same, exporting its tables (game.def) and
// importing the C functions from the UCRT (`implibs`)
void link_game(const fs::path& repo, const std::string& clang, Target t, const compile::EnvFn& env, const fs::path& shim, const std::vector<fs::path>& implibs,
               const compile::Log& log) {
    Clang cl{clang, t, env};
    fs::path rt = repo / "runtime";
    fs::path build = layout::build(repo);
    fs::path obj = build / "obj", objt = build / "obj_tables";
    std::error_code ec;
    fs::create_directories(objt, ec);
    if (ec) throw Error(ec.message());

    Strs flags = table_flags(t);
    add(flags, freestanding(repo));
    add(flags, {"-I", s(rt), "-I", s(layout::gen(repo))});
    std::vector<std::pair<fs::path, fs::path>> jobs;
    for (auto& n : TABLE_SOURCES) {
        fs::path src = n.rfind("gen/", 0) == 0 ? layout::gen(repo) / utf8_path(n.substr(4)) : rt / utf8_path(n); // the program's tables
        jobs.emplace_back(src, objt / utf8_path(path_utf8(utf8_path(n).stem()) + ".obj"));
    }
    auto t0 = std::chrono::steady_clock::now();
    auto el = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    auto failed = cl.compile_all(jobs, flags);
    log(format("tables: {} files compiled in {:.0f}s, {} failed", jobs.size(), el(), failed.size()));
    for (auto& [name, o] : failed) log(format("==== {}\n{}", name, tail(o, 2500)));
    if (!failed.empty()) throw Error("the player's tables did not compile");

    Strs objs;
    {
        std::error_code e2;
        fs::directory_iterator it(obj, e2), end;
        if (e2) throw Error(e2.message());
        for (; it != end; it.increment(e2)) {
            std::string p = s(it->path());
            if (p.size() >= 4 && p.compare(p.size() - 4, 4, ".obj") == 0) objs.push_back(p);
        }
    }
    std::sort(objs.begin(), objs.end());
    fs::path rsp = build / "game_dll.rsp";
    std::string rs;
    for (auto& o : objs) { std::string q = o; std::replace(q.begin(), q.end(), '\\', '/'); rs += "\"" + q + "\"\n"; }
    write_file(rsp, Bytes(rs.begin(), rs.end()));
    std::string name = game_lib(t);
    fs::path dll = build / name;
    // lld cannot replace a game.dll a running game has loaded either (#127)
    if (is_windows(t) && make_way(dll)) log(format("{}: the old one is in use (a booside-runtime.exe still running?), moved to old/", name));
    auto t1 = std::chrono::steady_clock::now();
    Strs a;
    if (is_macos(t)) // with libSystem (Apple's linker wants it in every library); the rest is looked up when the game starts
        a = {"-shared", "-Xlinker", "-undefined", "-Xlinker", "dynamic_lookup", "-Xlinker", "-install_name", "-Xlinker", "@rpath/game.dylib"};
    else a = {"-shared", "-nostdlib", "-fuse-ld=lld"};
    if (t == Target::Linux) {
        add(a, {"-Xlinker", "-soname=game.so"});
        // a guest bl binds to the lifted function directly instead of through the PLT (nothing interposes f_ / u_)
        add(a, {"-Xlinker", "-Bsymbolic-functions"});
    }
    a.push_back(s(shim));
    for (auto& j : jobs) a.push_back(s(j.second));
    a.push_back("@" + s(rsp));
    if (is_windows(t)) {
        fs::path def = build / "game.def";
        std::string gd = game_def();
        write_file(def, Bytes(gd.begin(), gd.end()));
        a.push_back(s(def));
        for (auto& p : implibs) a.push_back(s(p));
    }
    std::optional<std::string> builtins = is_macos(t) ? std::nullopt : cl.builtins(); // macOS: clang links its own, with libSystem
    if (builtins) a.push_back(*builtins);
    add(a, {"-o", s(dll)});
    RunResult r = cl.run_args(a);
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
    log(format("{}: exit {} in {:.0f}s, {} objects, builtins {}", name, r.code.value_or(-1), secs, objs.size(),
               builtins ? *builtins : std::string(is_macos(t) ? "the compiler's" : "(none found)")));
    if (r.code != std::optional<int>(0)) { fail_log(log, r.out, 4000); throw Error(name + " did not link"); }
}

// prebuilt/manifest.json of a release, when its runtime was built from these sources: (folder, its files)
std::optional<std::pair<fs::path, Strs>> prebuilt(const fs::path& repo, Target t, const compile::Log& log) {
    fs::path dir = repo / PREBUILT;
    Bytes b;
    try { b = read_file(dir / "manifest.json"); } catch (const Error&) { return std::nullopt; }
    json m = json::parse(b.begin(), b.end(), nullptr, false);
    if (!m.is_object() || !m.contains("files") || !m["files"].is_array()) return std::nullopt;
    Strs files;
    for (auto& v : m["files"]) if (v.is_string()) files.push_back(v.get<std::string>());
    // only the files the release had: one an older release left behind (an update unpacks over it) builds nothing (#114)
    std::optional<Strs> listed;
    if (m.contains("source_files") && m["source_files"].is_array()) {
        Strs l;
        bool ok = true;
        for (auto& v : m["source_files"]) { if (v.is_string()) l.push_back(v.get<std::string>()); else ok = false; }
        if (ok) listed = l;
    }
    std::string hash = listed ? files_hash(repo, *listed) : sources_hash(repo);
    if (!m.contains("sources") || !m["sources"].is_string() || m["sources"].get<std::string>() != hash) {
        log(format("{}/ was built from other runtime sources: the runtime is built here", PREBUILT));
        return std::nullopt;
    }
    std::optional<std::string> missing;
    for (auto& f : runtime_files(t)) if (!missing && std::find(files.begin(), files.end(), f) == files.end()) missing = f;
    for (auto& f : files) { std::error_code ec; if (!missing && !fs::is_regular_file(dir / utf8_path(f), ec)) missing = f; }
    if (missing) {
        log(format("{}/ is incomplete (no {}): the runtime is built here", PREBUILT, *missing));
        return std::nullopt;
    }
    return std::make_pair(dir, files);
}

// an input of the player's link (game_shim_eh.o, the UCRT's import library), not a file of the runtime
bool link_input(const std::string& f) {
    auto ends = [&](const char* e) { std::string x = e; return f.size() >= x.size() && f.compare(f.size() - x.size(), x.size(), x) == 0; };
    return ends(".o") || ends(".a");
}

} // namespace

bool install(const fs::path& from, const fs::path& to) {
    fs::path tmp = to;
    tmp.replace_extension(".new");
    std::error_code ec;
    fs::copy_file(from, tmp, fs::copy_options::overwrite_existing, ec);
    if (ec) throw Error(s(from) + ": " + ec.message());
    fs::rename(tmp, to, ec);
    if (!ec) return false;
    bool moved = make_way(to);
    fs::rename(tmp, to, ec);
    if (ec) throw Error(s(to) + ": " + ec.message());
    return moved;
}

void make_prebuilt(const fs::path& repo, const std::string& clang, Target t, const fs::path& out, const compile::Log& log) {
    fs::path objdir = repo / "build" / (t == host_target() ? std::string("obj_runtime") : std::string("obj_runtime_") + target_name(t));
    fs::path inc = objdir / "inc";
    std::error_code ec;
    fs::create_directories(inc, ec);
    if (ec) throw Error(ec.message());
    write_file(inc / "sdklift_install.h", tables::install_header(repo));
    build_runtime(repo, clang, t, [](Command&) {}, out, objdir, inc, log);
    Strs files;
    for (fs::directory_iterator it(out, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!fs::is_regular_file(it->path(), e2)) continue;
        std::string n = path_utf8(it->path().filename());
        if (n != "manifest.json") files.push_back(n);
    }
    std::sort(files.begin(), files.end());
    std::string ver;
    {
        RunResult r = run(Command(clang).arg("--version"));
        auto lines = py::splitlines(lossy(r.out));
        if (!lines.empty()) ver = lines[0];
    }
    Strs src = source_files(repo);
    json m = json::object();
    m["sources"] = files_hash(repo, src);
    m["source_files"] = src;
    m["clang"] = ver;
    m["target"] = target_name(t);
    m["files"] = files;
    std::string text = m.dump(2) + "\n";
    write_file(out / "manifest.json", Bytes(text.begin(), text.end()));
    log(format("{}: {} files, runtime sources {}", s(out), files.size(), m["sources"].get<std::string>().substr(0, 16)));
}

void run_step(const fs::path& repo, const std::string& clang, Target t, const compile::EnvFn& env, const compile::Log& log) {
    fs::path build = layout::build(repo);
    {
        std::error_code ec;
        for (fs::directory_iterator it(build / "old", ec), end; !ec && it != end; it.increment(ec)) { std::error_code e2; fs::remove(it->path(), e2); } // what make_way moved, once nothing holds it
    }
    fs::path shim;
    std::vector<fs::path> implibs;
    if (auto pb = prebuilt(repo, t, log)) {
        auto& [dir, files] = *pb;
        for (auto& f : files) {
            if (link_input(f)) continue;
            if (install(dir / utf8_path(f), build / utf8_path(f))) log(format("{}: the old one is in use (a booside-runtime.exe still running?), moved to old/", f));
        }
        log(format("runtime: prebuilt, {} files from {}/", files.size(), PREBUILT));
        shim = dir / "game_shim_eh.o";
        implibs = {dir / UCRT_IMPLIB};
    } else {
        fs::path gen = layout::gen(repo);
        build_runtime(repo, clang, t, env, build, build / "obj_host", gen, log);
        shim = build / "game_shim_eh.o";
        implibs = {build / UCRT_IMPLIB};
    }
    link_game(repo, clang, t, env, shim, implibs, log);
    auto mb = [&](const std::string& f) {
        std::error_code ec;
        auto n = fs::file_size(build / utf8_path(f), ec);
        return ec ? 0.0 : (double)n / (double)(1 << 20);
    };
    std::string host = is_windows(t) ? "booside-runtime.exe" : is_macos(t) ? "libhotelluigi.dylib" : "libhotelluigi.so";
    log(format("{}: {:.1f} MB, {} {:.0f} MB (TOOLCHAIN={})", s(build / utf8_path(host)), mb(host), game_lib(t), mb(game_lib(t)), target_name(t)));
}

bool has_prebuilt(const fs::path& repo) { return prebuilt(repo, host_target(), [](const std::string&) {}).has_value(); }

std::vector<std::string> pe_imports(const Bytes& b) {
    std::vector<std::string> out;
    if (b.size() < 0x40) return out;
    size_t pe = u32_at(b, 0x3c);
    if (pe + 4 > b.size() || std::memcmp(b.data() + pe, "PE\0\0", 4) != 0 || b.size() < pe + 24 + 0x80 || u16_at(b, pe + 24) != 0x20b) return out;
    size_t nsec = u16_at(b, pe + 6), opt_size = u16_at(b, pe + 20);
    size_t import_rva = u32_at(b, pe + 24 + 0x78); // data directory 1
    size_t sections = pe + 24 + opt_size;
    auto file_off = [&](size_t rva) -> std::optional<size_t> {
        for (size_t i = 0; i < nsec; i++) {
            size_t h = sections + i * 40;
            size_t vsize = u32_at(b, h + 8), va = u32_at(b, h + 12), raw = u32_at(b, h + 20);
            if (rva >= va && rva < va + std::max<size_t>(vsize, 1)) return raw + rva - va;
        }
        return std::nullopt;
    };
    auto d = file_off(import_rva);
    if (!d) return out;
    size_t dd = *d;
    while (dd + 20 <= b.size() && u32_at(b, dd + 12) != 0) {
        auto n = file_off(u32_at(b, dd + 12));
        if (n && *n < b.size()) out.push_back(cstr(b, *n));
        dd += 20;
    }
    return out;
}

std::vector<std::string> prebuilt_missing(const fs::path& repo) {
#ifdef _WIN32
    fs::path exe = repo / PREBUILT / "booside-runtime.exe";
    const char* sr = std::getenv("SystemRoot");
    fs::path sys = fs::path(sr ? sr : "C:\\Windows") / "System32";
    Bytes b;
    try { b = read_file(exe); } catch (const Error&) {}
    std::vector<std::string> out;
    for (auto& d : pe_imports(b)) {
        std::string l = py::to_lower(d);
        if (l == "game.dll" || l.rfind("api-ms-win-", 0) == 0 || l.rfind("ext-ms-", 0) == 0) continue;
        bool found = false;
        for (const fs::path& dir : {repo / "build", repo / PREBUILT, sys}) { std::error_code ec; if (fs::is_regular_file(dir / utf8_path(d), ec)) found = true; }
        if (!found) out.push_back(d);
    }
    return out;
#elif defined(__APPLE__)
    (void)repo;
    return {}; // no release ships a prebuilt runtime for macOS yet: the link step builds it
#else
    Command c("ldd");
    c.arg(s(repo / PREBUILT / "libhotelluigi.so")).set_env("LD_LIBRARY_PATH", s(repo / "build"));
    RunResult r = run(c);
    std::vector<std::string> out;
    for (auto& l : py::splitlines(lossy(r.out))) {
        if (l.find("=> not found") == std::string::npos) continue;
        auto w = py::split_whitespace(l);
        if (!w.empty() && w[0] != "game.so") out.push_back(w[0]);
    }
    return out;
#endif
}

} // namespace hl::link
