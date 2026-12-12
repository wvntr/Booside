#include "devtools.h"
#include "compile.h"
#include "eh.h"
#include "layout.h"
#include "link.h"
#include "nso.h"
#include "py.h"
#include "setup.h"
#include "tables.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <format>
#include <map>
#include <unordered_map>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace hl {
using std::format;
using Strs = std::vector<std::string>;

static std::string s_(const fs::path& p) { return path_utf8(p); }
static std::string lossy(const std::string& o) { return py::lossy_utf8(Bytes(o.begin(), o.end())); }
static std::string join(const Strs& v, const std::string& sep) {
    std::string o;
    for (size_t i = 0; i < v.size(); i++) o += (i ? sep : "") + v[i];
    return o;
}
static unsigned pid_() {
#ifdef _WIN32
    return (unsigned)_getpid();
#else
    return (unsigned)getpid();
#endif
}
static fs::path repo_of(const Strs& args) {
    for (size_t i = 0; i + 1 < args.size(); i++) if (args[i] == "--repo") return utf8_path(args[i + 1]);
    return fs::current_path();
}
static std::optional<std::string> opt_of(const Strs& args, const std::string& k) {
    for (size_t i = 0; i + 1 < args.size(); i++) if (args[i] == k) return args[i + 1];
    return std::nullopt;
}
static std::vector<std::string> lines_of(const std::string& t) { // str::lines
    std::vector<std::string> out;
    size_t a = 0;
    while (a < t.size()) {
        size_t z = t.find('\n', a);
        if (z == std::string::npos) z = t.size();
        std::string l = t.substr(a, z - a);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        out.push_back(l);
        a = z + 1;
    }
    return out;
}
static bool is_hexs(const std::string& t) { return std::all_of(t.begin(), t.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }); }

// ================================================================================================ check-freestanding
namespace freestanding {

static const int64_t BASE = 0x7100000000ll;
static const size_t PER_FILE = 1500;

namespace {

struct Rng { // splitmix64: nothing is compared against a stored result, the seed only makes a run repeatable
    uint64_t s;
    uint64_t below(uint64_t n) {
        s += 0x9e3779b97f4a7c15ull;
        uint64_t z = s;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return (z ^ (z >> 31)) % n;
    }
};

// the statements of `n` random words, lifted one by one; the unimplemented ones and branches out are left out
Strs words(size_t n, uint64_t seed) {
    Rng r{seed};
    Strs out;
    for (size_t i = 0; i < n; i++) {
        uint64_t k = r.below(100);
        uint32_t w = (uint32_t)r.below(1ull << 32);
        if (k < 45) w |= 7u << 25; // bits 25-28: FP and SIMD, or loads and stores
        else if (k < 70) { static const uint32_t o[4] = {4, 6, 12, 14}; w = (w & ~(0xfu << 25)) | (o[r.below(4)] << 25); }
        int64_t pc = BASE + (int64_t)r.below(1 << 22) * 4;
        int64_t entry = pc - (r.below(2) ? 64 : 0);
        int64_t end = pc + (r.below(2) ? 256 : 4);
        auto [s, br] = lifter::lift_word(w, pc, entry, end);
        (void)br;
        if (s.rfind("UNIMPL", 0) != 0 && s.find("goto ") == std::string::npos) out.push_back(s);
    }
    return out;
}

// `body` as w_NNNN.c files of PER_FILE functions of one statement each, with prototypes for what they call
std::vector<fs::path> write_corpus(const Strs& body, const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) throw Error(s_(dir) + ": " + ec.message());
    std::vector<fs::path> files;
    for (size_t n = 0; n * PER_FILE < body.size(); n++) {
        size_t lo = n * PER_FILE, hi = std::min(body.size(), lo + PER_FILE);
        std::string src = "#include \"runtime.h\"\n#include \"rt_ext.h\"\n";
        std::set<std::string> protos;
        for (size_t i = lo; i < hi; i++) for (auto& f : calls(body[i])) protos.insert(f);
        for (auto& f : protos) src += format("void {}(Ctx *c);\n", f);
        for (size_t j = lo; j < hi; j++) src += format("void w_{}(Ctx *c) {{ {} }}\n", j, body[j]);
        fs::path p = dir / format("w_{:04}.c", n);
        write_file(p, Bytes(src.begin(), src.end()));
        files.push_back(p);
    }
    return files;
}

struct Job { std::string name; fs::path src; Strs flags; };

// every job compiled with the system's headers and with runtime/freestanding: (name, why it failed)
std::vector<std::pair<std::string, std::string>> check(const fs::path& repo, const std::string& clang, Target t, const Strs& args, const fs::path& tmp,
                                                       const std::function<void(const std::string&)>& log) {
    auto num = [&](const char* k, uint64_t d) -> uint64_t {
        auto v = opt_of(args, k);
        if (!v) return d;
        char* e = nullptr;
        unsigned long long x = std::strtoull(v->c_str(), &e, 10);
        if (v->empty() || *e) throw Error(format("{} {}: a number", k, *v));
        return x;
    };
    size_t words_n = (size_t)num("--words", 60000), threads = (size_t)std::max<uint64_t>(num("--jobs", default_jobs()), 1);
    uint64_t seed = num("--seed", 1);
    fs::path rt = repo / "runtime";
    std::error_code ec;
    fs::create_directories(tmp, ec);
    fs::path gen;
    std::vector<fs::path> files;
    if (auto g = opt_of(args, "--gen")) {
        for (fs::directory_iterator it(utf8_path(*g), ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".c") files.push_back(it->path());
        std::sort(files.begin(), files.end());
        gen = utf8_path(*g);
    } else {
        gen = tmp / "gen";
        Strs body = words(words_n, seed);
        files = write_corpus(body, gen);
        log(format("{} instructions lifted into {} files", body.size(), files.size()));
    }
    Strs lifted = {compile::OPT};
    for (auto& f : compile::lifted_flags(t)) lifted.push_back(f);
    for (auto& f : Strs{"-I", s_(rt), "-I", s_(gen)}) lifted.push_back(f);
    std::vector<Job> jobs;
    for (auto& p : files) jobs.push_back({path_utf8(p.filename()), p, lifted});
    if (auto tables = opt_of(args, "--tables")) {
        // the debug info names the header files, which differ by design
        Strs f;
        for (auto& x : link::table_flags(t)) if (x != "-g") f.push_back(x);
        for (auto& x : Strs{"-I", s_(rt), "-I", *tables}) f.push_back(x);
        for (auto& n : link::TABLE_SOURCES) {
            fs::path p = n.rfind("gen/", 0) == 0 ? utf8_path(*tables) / utf8_path(n.substr(4)) : rt / utf8_path(n);
            jobs.push_back({path_utf8(p.filename()), p, f});
        }
    }
    fs::path probe = tmp / "probe.c";
    std::string src = "#include <setjmp.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <math.h>\n";
    src += "const unsigned long jmp_size = sizeof(jmp_buf), jmp_align = _Alignof(jmp_buf);\n";
    if (is_windows(t)) src += "int jump(jmp_buf b) { return setjmp(b); }\nfloat mag(float x) { return fabsf(x); }\n"; // setjmp as mingw-w64 expands it (the UCRT's _setjmp and a frame)
    else src += "const unsigned long tag_mask = __builtin_offsetof(struct __jmp_buf_tag, __mask_was_saved);\n";
    write_file(probe, Bytes(src.begin(), src.end()));
    jobs.push_back({"probe.c", probe, {"-O2"}});

    Strs pre = clang_flags(t);
    if (is_windows(t)) pre.push_back("-mno-incremental-linker-compatible"); // no time stamp in the objects
    Strs free_ = link::freestanding(repo);
    std::vector<std::optional<std::pair<std::string, std::string>>> res(jobs.size());
    parallel_for(jobs.size(), threads, [&](size_t i) {
        const Job& j = jobs[i];
        std::vector<Bytes> objs;
        for (int side = 0; side < 2; side++) {
            fs::path o = tmp / (side ? "free" : "sys") / (j.name + ".o");
            std::error_code e2;
            fs::create_directories(o.parent_path(), e2);
            Command cmd(clang);
            cmd.add(pre).arg("-c").add(j.flags);
            if (side) cmd.add(free_);
            cmd.arg(s_(j.src)).arg("-o").arg(s_(o));
            RunResult r = run(cmd);
            if (r.code != std::optional<int>(0)) { res[i] = {{j.name, format("{} headers: {}", side ? "free" : "sys", compile::tail(lossy(r.out), 1500))}}; return; }
            Bytes b;
            try { b = read_file(o); } catch (const Error&) {}
            objs.push_back(std::move(b));
        }
        if (objs[0] != objs[1]) res[i] = {{j.name, "objects differ"}};
    });
    std::vector<std::pair<std::string, std::string>> bad;
    for (auto& r : res) if (r) bad.push_back(*r);
    for (size_t i = 0; i < bad.size() && i < 10; i++) log(format("  {}: {}", bad[i].first, bad[i].second));
    log(format("freestanding: {} files compiled both ways, {} differ", jobs.size(), bad.size()));
    return bad;
}

const char* const USAGE = "usage: check-freestanding [--words N] [--seed S] [--clang <c>] [--gen <dir>] [--tables <dir>] [--target windows] [--jobs N] [--repo <dir>]";

} // namespace

Strs calls(const std::string& s) {
    Strs out;
    for (size_t i = 0; i + 1 < s.size(); i++) {
        if (s.compare(i, 2, "f_") != 0) continue;
        if (i > 0 && (std::isalnum((unsigned char)s[i - 1]) || s[i - 1] == '_')) continue;
        size_t n = 0;
        while (i + 2 + n < s.size() && ((s[i + 2 + n] >= '0' && s[i + 2 + n] <= '9') || (s[i + 2 + n] >= 'a' && s[i + 2 + n] <= 'f'))) n++;
        if (n > 0 && i + 2 + n < s.size() && s[i + 2 + n] == '(') out.push_back(s.substr(i, 2 + n));
    }
    return out;
}

bool parse_ok(const Strs& args) {
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        bool known = a == "--words" || a == "--seed" || a == "--clang" || a == "--gen" || a == "--tables" || a == "--target" || a == "--jobs" || a == "--repo";
        if (!known || i + 1 >= args.size()) return false;
        i++;
    }
    return true;
}

int main(const Strs& args) {
    if (!parse_ok(args)) throw Error(USAGE);
    fs::path repo = repo_of(args);
    std::string clang = opt_of(args, "--clang").value_or(compile::find_clang(repo));
    Target t = target_from_args(args);
    fs::path tmp = fs::temp_directory_path() / format("wtfree_{}", pid_());
    std::vector<std::pair<std::string, std::string>> bad;
    try { bad = check(repo, clang, t, args, tmp, [](const std::string& l) { std::puts(l.c_str()); }); }
    catch (...) { std::error_code ec; fs::remove_all(tmp, ec); throw; }
    std::error_code ec;
    fs::remove_all(tmp, ec);
    return bad.empty() ? 0 : 1;
}

} // namespace freestanding

// ================================================================================================ smoke
namespace smoke {

static const char* const USAGE = "usage: smoke [--repo <dir>] [--prebuilt <dir>] [--lib <file>]... [--target windows] [--wine <program>]";

// nvn_sdk.c's sdk addresses the stand-in sdk has no counterpart of (any value links; the smoke run never calls them)
static const char* const SDKA[] = {"nvnTextureBuilderGetRawStorageClass", "nvnTextureBuilderGetSparseTileLayout", "nvnTextureBuilderGetStorageAlignment",
                                   "nvnTextureBuilderGetStorageClass", "nvnTextureBuilderGetStorageSize", "nvnTextureGetRawStorageClass", "nvnTextureGetSparseTileLayout",
                                   "nvnTextureGetStorageClass", "nvnTextureGetStorageSize", "chip_descriptor", "format_count", "format_table", "texture_layout",
                                   "vt_hal_gm200", "vt_nvgpu_device"};

// the game functions game_shim_eh.c declares (`^void (f_71[0-9a-f]+)\(Ctx \*c\);`): their lifted originals, which a stand-in does not have
std::set<std::string> game_only(const std::string& shim) {
    std::set<std::string> out;
    for (auto& l0 : lines_of(shim)) {
        std::string l = l0.rfind("B3_FN ", 0) == 0 ? l0.substr(6) : l0; // B3_FN: a weak reference (#115)
        if (l.rfind("void f_71", 0) != 0) continue;
        std::string hex_ = l.substr(9);
        size_t n = 0;
        while (n < hex_.size() && ((hex_[n] >= '0' && hex_[n] <= '9') || (hex_[n] >= 'a' && hex_[n] <= 'f'))) n++;
        if (n > 0 && hex_.compare(n, 9, "(Ctx *c);") == 0) out.insert("f_71" + hex_.substr(0, n));
    }
    return out;
}

Opts parse(const Strs& args) { // every option takes a value
    Opts o;
    for (size_t i = 0; i < args.size(); i++) {
        if (i + 1 >= args.size()) throw Error(USAGE);
        const std::string& a = args[i];
        const std::string& v = args[++i];
        if (a == "--prebuilt") o.prebuilt = utf8_path(v);
        else if (a == "--lib") o.libs.push_back(utf8_path(v));
        else if (a == "--wine") o.wine = v;
        else if (a == "--repo" || a == "--target") {} // repo_root, target_from_args
        else throw Error(USAGE);
    }
    return o;
}

// shutil.copytree: the files below `from`, but the entries named in `skip`
static void copy_tree(const fs::path& from, const fs::path& to, const Strs& skip) {
    std::error_code ec;
    fs::create_directories(to, ec);
    if (ec) throw Error(s_(to) + ": " + ec.message());
    fs::directory_iterator it(from, ec), end;
    if (ec) throw Error(s_(from) + ": " + ec.message());
    for (; it != end; it.increment(ec)) {
        std::string n = path_utf8(it->path().filename());
        if (std::find(skip.begin(), skip.end(), n) != skip.end()) continue;
        std::error_code e2;
        if (fs::is_directory(it->path(), e2)) copy_tree(it->path(), to / it->path().filename(), skip);
        else {
            fs::copy_file(it->path(), to / it->path().filename(), fs::copy_options::overwrite_existing, e2);
            if (e2) throw Error(s_(it->path()) + ": " + e2.message());
        }
    }
}

static void run_smoke(const fs::path& root, const fs::path& tmp, Target t, const Opts& o, const std::optional<std::string>& wine, const std::set<std::string>& only) {
    auto log = [](const std::string& l) { std::puts(l.c_str()); };
    fs::path fake_ = root / "tools" / "hlbuild" / "testdata" / "fake_main";
    fs::path repo = tmp / "repo";
    fs::path build = repo / "build", exefs = repo / "targets" / "exefs";
    // an exact copy, or link.cpp's sources hash differs from the prebuilt runtime's
    copy_tree(root / "runtime", repo / "runtime", {"gen"});
    fs::path game = layout::game(root), lists = layout::game(repo) / "lifter";
    copy_tree(game / "runtime", layout::game(repo) / "runtime", {});
    std::error_code ec;
    for (const fs::path& d : {repo / "runtime" / "gen", lists, exefs, build}) { fs::create_directories(d, ec); if (ec) throw Error(s_(d) + ": " + ec.message()); }
    const std::pair<fs::path, fs::path> cp[] = {{game / "lifter" / "sdklift_install.txt", lists / "sdklift_install.txt"}, {fake_ / "roots.txt", lists / "sdklift_roots.txt"}, {fake_ / "sdk.nso", exefs / "sdk"}};
    for (auto& [from, to] : cp) { fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec); if (ec) throw Error(s_(from) + ": " + ec.message()); }
    Bytes main_elf = nso2elf(read_file(fake_ / "main.nso")).elf;
    fs::path main_path = exefs / "main.elf";
    write_file(main_path, main_elf);
    try { tables::run(repo, log); } catch (const Error& e) { throw Error(std::string("tables: ") + e.what()); }
    fs::path addrs = repo / "runtime" / "gen" / "nvn_sdk_addrs.h";
    Bytes hb = read_file(addrs);
    std::string h(hb.begin(), hb.end());
    for (const char* n : SDKA)
        if (h.find(format("#define SDKA_{} ", n)) == std::string::npos) h += format("#define SDKA_{} 0x10000ull  /* hlbuild smoke */\n", n);
    write_file(addrs, Bytes(h.begin(), h.end()));
    // the Options-row patches fit only the real main
    try { lifter::eh::lift_main(lifter::Image::main(main_elf), build / "gen_eh", log); } catch (const Error& e) { throw Error(std::string("lift: ") + e.what()); }
    std::string clang = compile::find_clang(root);
    compile::run_step(s_(repo), clang, t, default_jobs(), setup::child_env, log);
    if (is_windows(t) || is_macos(t)) {
        // macOS: dyld looks up every symbol of game.dylib when it loads it, the functions of the real main too
        fs::path standin = build / "standin.c";
        std::string c = "typedef struct Ctx Ctx;\n";
        for (auto& n : only) c += format("void {}(Ctx *c) {{ (void)c; }}\n", n);
        write_file(standin, Bytes(c.begin(), c.end()));
        Command cmd(clang);
        cmd.add(clang_flags(t)).arg("-c").arg(s_(standin)).arg("-o").arg(s_(build / "obj" / "zz_standin.obj"));
        RunResult r = run(cmd);
        if (r.code != std::optional<int>(0)) throw Error("the stand-ins of the game functions did not compile:\n" + compile::tail(lossy(r.out), 3000));
    }
    if (o.prebuilt) copy_tree(*o.prebuilt, repo / link::PREBUILT, {});
    for (auto& lib : o.libs) {
        if (lib.filename().empty()) throw Error(format("--lib {}: not a file", s_(lib)));
        fs::copy_file(lib, build / lib.filename(), fs::copy_options::overwrite_existing, ec);
        if (ec) throw Error(s_(lib) + ": " + ec.message());
    }
    bool used_prebuilt = false;
    link::run_step(repo, clang, t, setup::child_env, [&](const std::string& l) { used_prebuilt |= l.find("runtime: prebuilt") != std::string::npos; std::puts(l.c_str()); });
    if (o.prebuilt && !used_prebuilt) throw Error("the prebuilt runtime was not used");
    if (t == Target::Linux) {
        RunResult r = run(Command("ldd").arg("-r").arg(s_(build / game_exe(t))));
        std::string out = lossy(r.out);
        std::set<std::string> undef;
        Strs missing;
        for (auto& l : lines_of(out)) {
            auto w = py::split_whitespace(l);
            if (l.rfind("undefined symbol:", 0) == 0 && w.size() > 2 && !only.count(w[2])) undef.insert(w[2]);
            if (l.find("=> not found") != std::string::npos && !w.empty()) missing.push_back(w[0]);
        }
        if (!undef.empty() || !missing.empty()) {
            auto list = [](const Strs& v) { return v.empty() ? std::string("-") : join(v, ", "); };
            throw Error(format("unresolved: {}; libraries not found: {}", list(Strs(undef.begin(), undef.end())), list(missing)));
        }
        std::printf("ldd -r: every symbol resolves (but the %zu game functions a stand-in lacks)\n", only.size());
    }
    fs::path run_dir = build / "run";
    fs::create_directories(run_dir, ec);
    fs::path gexe = build / game_exe(t);
    Command cmd = wine ? Command(*wine) : Command(s_(gexe));
    if (wine) { if (!std::getenv("WINEDEBUG")) cmd.set_env("WINEDEBUG", "-all"); cmd.arg(s_(gexe)); }
    // not setup::child_env: it would remove HL_ROMFS
    cmd.arg(s_(main_path));
    cmd.cwd = run_dir;
    cmd.set_env("SDL_VIDEO_DRIVER", "offscreen").set_env("SDL_AUDIO_DRIVER", "dummy").set_env("HL_ROMFS", s_(tmp / "romfs"));
    RunResult r = run(cmd, 60);
    std::string text = lossy(r.out);
    Strs mapped;
    for (auto& l : lines_of(text))
        for (const char* p : {"host address table:", "image mapped at", "image protection:"}) if (l.rfind(p, 0) == 0) { mapped.push_back(l); break; }
    if (mapped.size() < 3) throw Error(format("{} did not map the stand-in main:\n{}", game_exe(t), compile::tail(text, 3000)));
    std::printf("%s\nsmoke: ok\n", join(mapped, "\n").c_str());
}

void main(const Strs& args) {
    Opts o = parse(args);
    Target t = target_from_args(args);
    std::optional<std::string> wine = o.wine;
#ifndef _WIN32
    if (!wine && is_windows(t)) wine = "wine";
#endif
    fs::path root = repo_of(args);
    fs::path shim = layout::game(root) / "runtime" / "game_shim_eh.c";
    Bytes sb = read_file(shim);
    auto only = game_only(std::string(sb.begin(), sb.end()));
    fs::path tmp = fs::temp_directory_path() / format("wtsmoke_{}", pid_());
    std::error_code ec;
    fs::remove_all(tmp, ec);
    try { run_smoke(root, tmp, t, o, wine, only); }
    catch (...) { fs::remove_all(tmp, ec); throw; }
    fs::remove_all(tmp, ec);
}

} // namespace smoke

// ================================================================================================ fake-nso
namespace fake {

uint64_t Rng::next() { // splitmix64
    s += 0x9e3779b97f4a7c15ull;
    uint64_t z = (s ^ (s >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

// shortcut: Python's repr, where Rust's {:?} differs only under 1e-4 or over 1e16 (the draws here are in [0, 1.5))
static std::string dbg(double v) { return py_repr(v); }

// n functions with switches, loops, float and integer math, calls between them and to imports
std::string gen_c(size_t n, Rng& r) {
    std::string out = "/* generated by hlbuild fake-nso */\nvoid ext_log(int); int ext_value(void); float ext_scale(float);\n"
                      "typedef unsigned long u64; typedef long i64; typedef unsigned u32;\n";
    for (size_t i = 0; i < n; i++) out += format("i64 g{}(i64 a, u64 b, double d, float f);\n", i);
    for (size_t i = 0; i < n; i++) {
        Strs body;
        switch (r.below(6)) {
        case 0: {
            size_t count = r.range(5, 12);
            Strs cases;
            for (size_t c = 0; c < count; c++) {
                size_t m = r.range(3, 99), sh = r.range(1, 40);
                std::string log = r.unit() < 0.5 ? format("ext_log({});", c) : "";
                cases.push_back(format("case {}: a = a * {} + (i64)(b >> {}); {} break;", c, m, sh, log));
            }
            uint64_t k = r.next() >> 33;
            body.push_back(format("switch ((int)(b & 15)) {{ {} default: a ^= 0x{:x}; }}", join(cases, " "), k));
            break;
        }
        case 1: body.push_back(format("for (int i = 0; i < (int)(b & 63); i++) {{ d = d * {} + f; f = f * 0.5f + (float)i; a += (i64)d; }}", dbg(r.unit() + 0.5))); break;
        case 2: {
            size_t a1 = r.range(1, 20), a2 = r.range(1, 20);
            uint64_t k = r.next() >> 16 | 1;
            body.push_back(format("u64 r = b; for (int i = 0; i < 8; i++) r = (r << {}) ^ (r >> {}) ^ (u64)a * 0x{:x}UL; a = (i64)r;", a1, a2, k));
            break;
        }
        case 3:
            body.push_back(format("float v[8]; for (int i = 0; i < 8; i++) v[i] = f * (float)i + ext_scale((float)a); "
                                  "for (int i = 0; i < 8; i++) d += v[i] * v[(i + 3) & 7]; a = (i64)(d * {});", dbg(r.unit())));
            break;
        case 4: body.push_back(format("if (a < 0) return (i64)__builtin_sqrt(d < 0 ? -d : d) + (i64)(b % {}); a = a / (i64)((b & 7) + 1) - (i64)(u32)b;", r.range(3, 1000))); break;
        default: body.push_back("a += ext_value(); b ^= (u64)a << 3; d += (double)(u32)b / 7.0;");
        }
        size_t reps = r.below(3);
        for (size_t k = 0; k < reps; k++) {
            size_t j = r.below(n);
            if (j > i) {
                size_t x = r.below(100), y = r.below(100);
                body.push_back(format("a += g{}(a ^ {}, b + {}, d * 0.75, f - 1.0f);", j, x, y));
            } else body.push_back(format("a -= (i64)b >> {};", r.range(1, 9)));
        }
        out += format("i64 g{}(i64 a, u64 b, double d, float f) {{ {} return a + (i64)d + (i64)f; }}\n", i, join(body, " "));
    }
    Strs table;
    for (size_t i = 0; i < n; i += 3) table.push_back(format("g{}", i));
    out += format("i64 (*const gtable[])(i64, u64, double, float) = {{{}}};\n", join(table, ", "));
    return out;
}

// LZ4 block compression (greedy, 64 KB window). shortcut: the bytes differ from lz4_flex's, though any LZ4 reader takes them
static Bytes lz4_compress(const Bytes& in) {
    Bytes out;
    size_t n = in.size();
    auto len_bytes = [&](size_t v) { while (v >= 255) { out.push_back(255); v -= 255; } out.push_back((uint8_t)v); };
    auto seq = [&](size_t lit_at, size_t lit, size_t off, size_t mlen) {
        out.push_back((uint8_t)((std::min<size_t>(lit, 15) << 4) | (mlen ? std::min<size_t>(mlen - 4, 15) : 0)));
        if (lit >= 15) len_bytes(lit - 15);
        out.insert(out.end(), in.begin() + lit_at, in.begin() + lit_at + lit);
        if (mlen) {
            out.push_back((uint8_t)off);
            out.push_back((uint8_t)(off >> 8));
            if (mlen - 4 >= 15) len_bytes(mlen - 4 - 15);
        }
    };
    std::vector<int64_t> table(1 << 16, -1);
    size_t ip = 0, anchor = 0;
    auto rd4 = [&](size_t p) { uint32_t v; std::memcpy(&v, in.data() + p, 4); return v; };
    while (n >= 12 && ip <= n - 12) {
        uint32_t h = (rd4(ip) * 2654435761u) >> 16;
        int64_t cand = table[h];
        table[h] = (int64_t)ip;
        if (cand >= 0 && ip - (size_t)cand <= 65535 && rd4((size_t)cand) == rd4(ip)) {
            size_t len = 4;
            while (ip + len < n - 5 && in[(size_t)cand + len] == in[ip + len]) len++;
            seq(anchor, ip - anchor, ip - (size_t)cand, len);
            ip += len;
            anchor = ip;
        } else ip++;
    }
    seq(anchor, n - anchor, 0, 0);
    return out;
}

std::pair<Bytes, std::array<size_t, 3>> elf2nso(const Bytes& elf) {
    if (elf.size() < 0x40 || std::memcmp(elf.data(), "\x7f" "ELF", 4) != 0) throw Error("not an ELF file");
    size_t phoff = (size_t)u64_at(elf, 0x20), phnum = u16_at(elf, 0x38);
    struct Seg { uint32_t va; Bytes data; size_t memsz; };
    std::vector<Seg> loads;
    for (size_t i = 0; i < phnum; i++) {
        size_t p = phoff + i * 0x38;
        if (p + 0x38 > elf.size()) throw Error("program headers past the end of the file");
        if (u32_at(elf, p) == 1) {
            size_t off = (size_t)u64_at(elf, p + 8), fsz = (size_t)u64_at(elf, p + 32);
            if (off > elf.size() || fsz > elf.size() - off) throw Error("a segment past the end of the file");
            loads.push_back({(uint32_t)u64_at(elf, p + 16), Bytes(elf.begin() + off, elf.begin() + off + fsz), (size_t)u64_at(elf, p + 40)});
        }
    }
    if (loads.size() != 3 || loads[0].va != 0) throw Error("expected text, rodata, data");
    loads[0].data.resize((loads[0].data.size() + 3) & ~(size_t)3, 0);
    Bytes hdr(0x100, 0);
    std::memcpy(hdr.data(), "NSO0", 4);
    hdr[12] = 7;
    Bytes blobs;
    size_t pos = 0x100;
    auto put32 = [&](size_t o, uint32_t v) { for (int k = 0; k < 4; k++) hdr[o + k] = (uint8_t)(v >> (8 * k)); };
    for (size_t i = 0; i < 3; i++) {
        Bytes stored = lz4_compress(loads[i].data);
        put32(0x10 + 0x10 * i, (uint32_t)pos);
        put32(0x10 + 0x10 * i + 4, loads[i].va);
        put32(0x10 + 0x10 * i + 8, (uint32_t)loads[i].data.size());
        put32(0x60 + 4 * i, (uint32_t)stored.size());
        Bytes d = sha256(loads[i].data.data(), loads[i].data.size());
        std::copy(d.begin(), d.end(), hdr.begin() + 0xA0 + 0x20 * i);
        pos += stored.size();
        blobs.insert(blobs.end(), stored.begin(), stored.end());
    }
    put32(0x3c, (uint32_t)(loads[2].memsz - loads[2].data.size()));
    Sha256 h;
    for (auto& l : loads) h.update(l.data.data(), l.data.size());
    Bytes id = h.finish();
    std::copy(id.begin(), id.begin() + 20, hdr.begin() + 0x40);
    hdr.insert(hdr.end(), blobs.begin(), blobs.end());
    return {hdr, {loads[0].data.size(), loads[1].data.size(), loads[2].data.size()}};
}

// builds the stand-in from `dir`'s fake.cpp, mod0.s and link.ld, with `clang` and the ld.lld beside it
static std::string build(const fs::path& dir, const std::string& clang, const fs::path& out, size_t nfuncs, uint64_t seed, const std::vector<fs::path>& extra, const Strs& ldflags) {
    fs::path t = fs::temp_directory_path() / format("wtfake_{}", pid_());
    Bytes so;
    try {
        std::error_code ec;
        fs::create_directories(t, ec);
        Rng r{seed};
        std::string g = gen_c(nfuncs, r);
        write_file(t / "gen.c", Bytes(g.begin(), g.end()));
        auto sh = [&](const Command& c) {
            RunResult rr = run(c);
            if (rr.code != std::optional<int>(0)) throw Error(format("{} failed:\n{}", c.program, compile::tail(lossy(rr.out), 3000)));
        };
        const Strs tgt = {"--target=aarch64-linux-gnu", "-fPIC", "-nostdinc", "-nostdlib", "-fno-builtin"};
        std::vector<fs::path> objs;
        for (size_t i = 0; i < extra.size(); i++) {
            objs.push_back(t / format("extra{}.o", i));
            sh(Command(clang).add(tgt).add({"-O2", "-c"}).arg(s_(extra[i])).arg("-o").arg(s_(objs[i])));
        }
        sh(Command(clang).add(tgt).add({"-O2", "-fexceptions", "-c"}).arg(s_(dir / "fake.cpp")).arg("-o").arg(s_(t / "fake.o")));
        sh(Command(clang).add(tgt).add({"-O2", "-c"}).arg(s_(t / "gen.c")).arg("-o").arg(s_(t / "gen.o")));
        sh(Command(clang).add(tgt).arg("-c").arg(s_(dir / "mod0.s")).arg("-o").arg(s_(t / "mod0.o")));
        // mod0.o first: MOD0 at the start of text
        fs::path lld = utf8_path(clang).replace_filename(exe_name("ld.lld"));
        Command l(s_(lld));
        l.add({"-shared", "--hash-style=sysv", "-T", s_(dir / "link.ld"), "-z", "norelro", "--eh-frame-hdr", s_(t / "mod0.o"), s_(t / "fake.o"), s_(t / "gen.o")});
        for (auto& o : objs) l.arg(s_(o));
        l.add(ldflags).arg("-o").arg(s_(t / "fake.so"));
        sh(l);
        so = read_file(t / "fake.so");
    } catch (...) { std::error_code ec; fs::remove_all(t, ec); throw; }
    std::error_code ec;
    fs::remove_all(t, ec);
    auto [nso, n] = elf2nso(so);
    write_file(out, nso);
    return format("{}: text {}, rodata {}, data {} bytes", s_(out), n[0], n[1], n[2]);
}

// (out, functions, seed, extras, linker flags); --seed, --extra, --ld and --repo take the next argument as it is
Args parse(const Strs& args) {
    Args a{{}, 300, 1, {}, {}};
    Strs pos;
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& k = args[i];
        if (k == "--seed" || k == "--extra" || k == "--ld" || k == "--repo") {
            if (i + 1 >= args.size()) throw Error(k + " needs a value");
            const std::string& v = args[++i];
            if (k == "--seed") {
                char* e = nullptr;
                a.seed = std::strtoull(v.c_str(), &e, 10);
                if (v.empty() || *e) throw Error(format("--seed {}: a number", v));
            } else if (k == "--extra") a.extra.push_back(utf8_path(v));
            else if (k == "--ld") a.ld.push_back(v);
        } else pos.push_back(k);
    }
    if (pos.size() >= 2) {
        char* e = nullptr;
        a.n = std::strtoull(pos[1].c_str(), &e, 10);
        if (pos[1].empty() || *e) throw Error(format("{}: a number of functions", pos[1]));
    }
    if (pos.empty() || pos.size() > 2) throw Error("usage: fake-nso <out.nso> [functions] [--seed N] [--extra <file.c|.s>]... [--ld <flag>]...");
    a.out = utf8_path(pos[0]);
    return a;
}

void main(const Strs& args) {
    Args a = parse(args);
    fs::path repo = repo_of(args);
    fs::path dir = repo / "tools" / "hlbuild" / "testdata" / "fake_main";
    std::puts(build(dir, compile::find_clang(repo), a.out, a.n, a.seed, a.extra, a.ld).c_str());
}

} // namespace fake

// ================================================================================================ fps-census
namespace fpscensus {
namespace {

struct Site { int64_t visits, fields, consec, same, later, off; double mean, lo, hi; };

std::optional<int64_t> to_i(const std::string& t) {
    char* e = nullptr;
    errno = 0;
    long long v = std::strtoll(t.c_str(), &e, 10);
    if (t.empty() || *e || errno) return std::nullopt;
    return v;
}
std::optional<double> to_f(const std::string& t) {
    char* e = nullptr;
    double v = std::strtod(t.c_str(), &e);
    if (t.empty() || *e) return std::nullopt;
    return v;
}

// (clock updates, sites in file order); a repeated site keeps its first place and takes the last values, as a dict does
std::pair<int64_t, std::vector<std::pair<std::string, Site>>> read(const std::string& text) {
    size_t nl = text.find('\n');
    std::string first = text.substr(0, nl);
    auto w0 = py::split_whitespace(first);
    std::optional<int64_t> updates = w0.size() > 1 ? to_i(w0[1]) : std::nullopt;
    if (!updates) throw Error("census: no 'updates <n>' line");
    std::vector<std::pair<std::string, Site>> out;
    std::unordered_map<std::string, size_t> at;
    size_t a = nl == std::string::npos ? text.size() : nl + 1;
    while (a <= text.size() && nl != std::string::npos) {
        size_t z = text.find('\n', a);
        std::string l = text.substr(a, (z == std::string::npos ? text.size() : z) - a);
        a = z == std::string::npos ? text.size() + 1 : z + 1;
        auto w = py::split_whitespace(l);
        if (w.size() < 11) continue;
        auto n = [&](size_t i) { auto v = to_i(w[i]); if (!v) throw Error(format("census: {} is not a count", w[i])); return *v; };
        auto f = [&](size_t i) { auto v = to_f(w[i]); if (!v) throw Error(format("census: {} is not a number", w[i])); return *v; };
        Site s{n(1), n(2), n(3), n(4), n(5), n(6), f(8), f(9), f(10)};
        auto it = at.find(w[0]);
        if (it != at.end()) out[it->second].second = s;
        else { at[w[0]] = out.size(); out.emplace_back(w[0], s); }
    }
    return {*updates, out};
}

struct Info { std::string func, kind, field; };

// fps_sites.txt (eh.cpp): store site -> (function, kind, field); the field ("[x19 +16]") holds a space
std::unordered_map<std::string, Info> sites(const std::string& text) {
    std::unordered_map<std::string, Info> out;
    for (auto& l : lines_of(text)) {
        if (!l.empty() && l[0] == '#') continue;
        Strs a;
        std::string rest = py::trim_start(l);
        while (a.size() < 5 && !rest.empty()) {
            size_t e = 0;
            auto cps = py::decode_utf8(rest);
            size_t bytes = 0;
            for (char32_t c : cps) { if (py::is_space(c)) break; std::string one; py::push_utf8(one, c); bytes += one.size(); }
            e = bytes;
            a.push_back(rest.substr(0, e));
            rest = py::trim_start(rest.substr(e));
        }
        if (a.size() == 5 && !rest.empty()) out[a[0]] = {a[1], a[4], py::trim(rest)};
    }
    return out;
}

} // namespace

std::vector<std::string> report(const std::string& at60, const std::string& above, const std::string& site_list, bool every) {
    auto [u60, s60v] = read(at60);
    auto [uhi, shi] = read(above);
    std::unordered_map<std::string, const Site*> s60;
    for (auto& [k, v] : s60v) s60[k] = &v;
    auto info = sites(site_list);
    std::array<std::pair<const char*, int>, 4> classes = {{{"frame-locked", 0}, {"own clock", 0}, {"scaled", 0}, {"other", 0}}};
    struct Row { const std::string* site; const Site* h; const Site* b; double ratio, cq, vpu; };
    std::vector<Row> rows;
    for (auto& [site, h] : shi) {
        auto it = s60.find(site);
        if (it == s60.end()) continue;
        const Site* b = it->second;
        if (b->mean == 0.0 || h.mean == 0.0) continue;
        double ratio = b->mean / h.mean;
        int64_t rep = h.consec + h.same + h.later;
        double cq = (double)h.consec / (double)std::max<int64_t>(rep, 1);
        // visits per clock update, above / at 60: about 1 for code that runs every frame, about 60 / rate for code on a
        // thread of its own clock (the guest's 60 Hz vsync, audio), which the frame rate does not speed up
        double vpu = ((double)h.visits / (double)std::max<int64_t>(uhi, 1)) / std::max((double)b->visits / (double)std::max<int64_t>(u60, 1), 1e-12);
        std::string cls = (ratio >= 0.8 && ratio <= 1.25) ? "frame-locked" : ratio >= 1.5 ? "scaled" : "other";
        if (cls == "frame-locked" && vpu < 0.75) cls = "own clock";
        bool per_update = rep >= 30 && cq >= 0.5;
        if (per_update) for (auto& c : classes) if (cls == c.first) { c.second++; break; }
        if (every || (cls == "frame-locked" && per_update)) rows.push_back({&site, &h, b, ratio, cq, vpu});
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.h->visits > b.h->visits; });
    size_t both = 0;
    for (auto& [s, h] : shi) if (s60.count(s)) both++;
    std::vector<std::string> out = {format("# clock updates: {} at 60, {} above; sites seen in both: {}", u60, uhi, both)};
    for (auto& r : rows) {
        Info inf{"?", "?", "?"};
        if (auto it = info.find(*r.site); it != info.end()) inf = it->second;
        out.push_back(format("{} {} {:<9} {:<14} | {:>8} {:>5} {:>5.1f} {:>5.1f} {:>4.2f} | {:>10} {:>10} {:>5.2f} | {}, {}", *r.site, inf.func, inf.kind, inf.field, r.h->visits, r.h->fields,
                             100.0 * r.cq, 100.0 * (double)r.h->off / (double)std::max<int64_t>(r.h->visits, 1), r.vpu, py::fmt_g(r.b->mean, 4), py::fmt_g(r.h->mean, 4), r.ratio,
                             py::fmt_g(r.h->lo, 4), py::fmt_g(r.h->hi, 4)));
    }
    Strs counts;
    for (auto& c : classes) counts.push_back(format("{} {}", c.first, c.second));
    out.push_back(format("# per-update sites (30+ repeat visits, half or more in consecutive updates): {}", join(counts, ", ")));
    return out;
}

} // namespace fpscensus

// ================================================================================================ lprof
namespace lprof {

static const char* const IDLE[] = {"wait", "syscall", "sleep", "poll", "sched_yield", "pause", "sigtimedwait", "recv", "accept", "select", "ioctl"};

namespace {
struct Span { const uint8_t* p = nullptr; size_t n = 0; };
uint16_t r16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t r32(const uint8_t* p) { return (uint32_t)r16(p) | (uint32_t)r16(p + 2) << 16; }
uint64_t r64(const uint8_t* p) { return (uint64_t)r32(p) | (uint64_t)r32(p + 4) << 32; }
std::string text_at(Span s, size_t o) {
    if (o >= s.n) return "";
    size_t e = o;
    while (e < s.n && s.p[e]) e++;
    return py::lossy_utf8(Bytes(s.p + o, s.p + e));
}
struct Sec { uint32_t type; uint64_t flags; Span body; size_t link; };
}

Syms elf_syms(const Bytes& d) {
    // shortcut: ELF64 little endian only (what Linux x86-64 and AArch64 map); others get no names, like a stripped file
    if (d.size() < 64 || std::memcmp(d.data(), "\x7f" "ELF", 4) != 0 || d[4] != 2 || d[5] != 1) return {};
    auto get = [&](uint64_t o, uint64_t n) -> std::optional<Span> {
        if (o > d.size() || n > d.size() - o) return std::nullopt;
        return Span{d.data() + o, (size_t)n};
    };
    uint64_t shoff = r64(d.data() + 0x28), shnum = r16(d.data() + 0x3c);
    auto sh = get(shoff, 64 * shnum);
    if (!sh) return {};
    std::vector<Sec> secs;
    for (size_t i = 0; i < shnum; i++) {
        const uint8_t* h = sh->p + 64 * i;
        std::optional<Span> body;
        if (r32(h + 4) != 8) body = get(r64(h + 24), r64(h + 32));
        secs.push_back({r32(h + 4), r64(h + 8), body.value_or(Span{}), r32(h + 40)});
    }
    auto find = [&](uint32_t ty) -> const Sec* { for (auto& s : secs) if (s.type == ty) return &s; return nullptr; };
    auto strings = [&](size_t link) { return link < secs.size() ? secs[link].body : Span{}; };
    // version index -> name, from .gnu.version_d; index 1 with the base flag is the file itself and gets none.
    // shortcut: .gnu.version_r is not read: only undefined or copied data symbols carry another file's versions
    std::unordered_map<uint16_t, std::string> vers;
    if (const Sec* vd = find(0x6ffffffd)) {
        size_t o = 0;
        while (o + 20 <= vd->body.n) {
            const uint8_t* h = vd->body.p + o;
            size_t aux = o + r32(h + 12);
            if ((r16(h + 2) & 1) == 0 && vd->body.n >= aux + 4) vers[r16(h + 4) & 0x7fff] = text_at(strings(vd->link), r32(vd->body.p + aux));
            uint32_t nx = r32(h + 16);
            if (nx == 0) break;
            o += nx;
        }
    }
    Span versym = find(0x6fffffff) ? find(0x6fffffff)->body : Span{};
    auto table = [&](uint32_t ty) {
        Syms out;
        const Sec* st = find(ty);
        if (!st) return out;
        for (size_t i = 1; (i + 1) * 24 <= st->body.n; i++) {
            const uint8_t* s = st->body.p + i * 24;
            unsigned bind = s[4] >> 4, kind = s[4] & 15;
            size_t shndx = r16(s + 6);
            // nm's i (STT_GNU_IFUNC), W (weak, not an object) and t / T (local or global in a SHF_EXECINSTR section); not
            // undefined, common, section or file symbols
            bool code = shndx < 0xff00 && shndx < secs.size() && (secs[shndx].flags & 4) != 0;
            bool listed = shndx != 0 && shndx != 0xfff2 && kind != 3 && kind != 4 && (kind == 10 || (bind == 2 && kind != 1 && kind != 5) || (bind < 2 && code));
            if (!listed) continue;
            std::string name = text_at(strings(st->link), r32(s));
            if (ty == 11 && versym.n >= 2 * i + 2) {
                uint16_t v = r16(versym.p + 2 * i);
                auto it = vers.find(v & 0x7fff);
                if (it != vers.end() && it->second != name) name += (v & 0x8000 ? "@" : "@@") + it->second;
            }
            // as the Python read nm's lines: the name's first word, and no nameless symbol
            auto w = py::split_whitespace(name);
            if (!w.empty()) out.emplace_back(r64(s + 8), w[0]);
        }
        return out;
    };
    Syms syms = table(2);
    return syms.empty() ? table(11) : syms;
}

Syms file_syms(const std::string& path) {
    std::error_code ec;
    if (!fs::is_regular_file(utf8_path(path), ec)) return {};
    try { return elf_syms(read_file(utf8_path(path))); } catch (const Error&) { return {}; }
}

namespace {
// counts in first-seen order, as collections.Counter keeps them; most_common sorts stably
struct Counter {
    std::unordered_map<size_t, size_t> at;
    std::vector<std::pair<size_t, size_t>> counts;
    void add(size_t k) {
        auto [it, fresh] = at.emplace(k, counts.size());
        if (fresh) counts.emplace_back(k, 0);
        counts[it->second].second++;
    }
    std::vector<std::pair<size_t, size_t>> most_common(size_t n) {
        std::stable_sort(counts.begin(), counts.end(), [](auto& a, auto& b) { return a.second > b.second; });
        if (counts.size() > n) counts.resize(n);
        return counts;
    }
};
std::optional<uint64_t> hex_u64(const std::string& s) {
    if (s.empty()) return std::nullopt;
    uint64_t v = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0 || (v >> 60)) return std::nullopt;
        v = v * 16 + (uint64_t)d;
    }
    return v;
}
}

std::vector<std::string> report(const std::string& text, size_t nthr, size_t nfn, const std::function<Syms(const std::string&)>& syms) {
    struct Samp { int64_t tid; std::string name; std::vector<uint64_t> pcs; };
    struct Map { uint64_t lo, hi, off; std::string file; };
    std::vector<Samp> samples;
    std::vector<Map> maps;
    for (auto& line : lines_of(text)) {
        if (line.rfind("S ", 0) == 0) {
            Strs p = py::split_whitespace(line);
            if (!p.empty() && p.back()[0] == '@') p.pop_back(); // the presented frame (newer files)
            // older files have names with spaces; a name's last word that looks like hex counts as a PC, as it did
            size_t k = p.size();
            while (k > 3 && is_hexs(p[k - 1])) k--;
            if (p.size() < 2) continue;
            char* e = nullptr;
            long long tid = std::strtoll(p[1].c_str(), &e, 10);
            if (p[1].empty() || *e) continue;
            Samp s{tid, "", {}};
            Strs nm(p.begin() + std::min<size_t>(2, k), p.begin() + k);
            s.name = join(nm, "_");
            for (size_t i = k; i < p.size(); i++) if (auto v = hex_u64(p[i])) s.pcs.push_back(*v);
            samples.push_back(std::move(s));
        } else if (line.rfind("M ", 0) == 0) {
            Strs p = py::split_whitespace(line.substr(2));
            if (p.size() >= 6 && p[5][0] == '/') {
                size_t dash = p[0].find('-');
                if (dash == std::string::npos) continue;
                auto lo = hex_u64(p[0].substr(0, dash)), hi = hex_u64(p[0].substr(dash + 1)), off = hex_u64(p[2]);
                if (lo && hi && off) maps.push_back({*lo, *hi, *off, p[5]});
            }
        }
    }
    std::unordered_map<std::string, uint64_t> bias;
    for (auto& m : maps) if (m.off == 0) bias.emplace(m.file, m.lo);
    // names are numbered: pc -> name id, and the ids' texts
    struct Tab { std::vector<uint64_t> addrs; Strs names; };
    std::unordered_map<std::string, Tab> tables;
    std::unordered_map<uint64_t, size_t> id_of_pc;
    Strs names;
    std::unordered_map<std::string, size_t> id_of_name;
    auto name = [&](uint64_t pc) -> size_t {
        if (auto it = id_of_pc.find(pc); it != id_of_pc.end()) return it->second;
        std::string r = format("?{:x}", pc);
        for (auto& m : maps) {
            if (!(m.lo <= pc && pc < m.hi)) continue;
            std::string shortn = m.file.substr(m.file.rfind('/') + 1);
            auto ti = tables.find(m.file);
            if (ti == tables.end()) {
                Syms rows = syms(m.file);
                std::sort(rows.begin(), rows.end());
                Tab t;
                for (auto& [a, n] : rows) { t.addrs.push_back(a); t.names.push_back(n); }
                ti = tables.emplace(m.file, std::move(t)).first;
            }
            auto& t = ti->second;
            auto bi = bias.find(m.file);
            __int128 v = (__int128)(int64_t)pc - (__int128)(int64_t)(bi != bias.end() ? bi->second : m.lo);
            size_t i = std::partition_point(t.addrs.begin(), t.addrs.end(), [&](uint64_t a) { return (__int128)a <= v; }) - t.addrs.begin();
            r = i > 0 ? format("{}:{}", shortn, t.names[i - 1]) : format("{}+{}", shortn, hx((int64_t)v));
            break;
        }
        size_t n = names.size();
        auto [it, fresh] = id_of_name.emplace(r, n);
        if (fresh) names.push_back(r);
        id_of_pc[pc] = it->second;
        return it->second;
    };
    std::vector<std::vector<size_t>> chains;
    for (auto& s : samples) { std::vector<size_t> c; for (uint64_t pc : s.pcs) c.push_back(name(pc)); chains.push_back(std::move(c)); }
    // threads by (id, name) in first-seen order: (key, samples, busy samples)
    struct Thr { int64_t tid; std::string nm; size_t n; std::vector<std::vector<size_t>> busy; };
    std::vector<Thr> threads;
    std::map<std::pair<int64_t, std::string>, size_t> at;
    for (size_t si = 0; si < samples.size(); si++) {
        auto key = std::make_pair(samples[si].tid, samples[si].name);
        auto [it, fresh] = at.emplace(key, threads.size());
        if (fresh) threads.push_back({key.first, key.second, 0, {}});
        Thr& t = threads[it->second];
        t.n++;
        // busy: the innermost frame does not wait in libc / the kernel (futex, poll, sleep, a driver ioctl)
        bool idle = false;
        if (!chains[si].empty()) {
            const std::string& n0 = names[chains[si][0]];
            if (n0.rfind("libc.so", 0) == 0) for (const char* w : IDLE) if (n0.find(w) != std::string::npos) idle = true;
        }
        if (!idle) t.busy.push_back(chains[si]);
    }
    std::vector<std::string> out = {format("{} samples, {} threads; busy = innermost frame not waiting in libc", samples.size(), threads.size())};
    std::stable_sort(threads.begin(), threads.end(), [](const Thr& a, const Thr& b) { return a.busy.size() > b.busy.size(); });
    if (threads.size() > nthr) threads.resize(nthr);
    for (auto& t : threads) out.push_back(format("  thread {} {:<28} busy {:5.1f}% of {} samples", t.tid, t.nm, 100.0 * (double)t.busy.size() / (double)std::max<size_t>(t.n, 1), t.n));
    for (auto& t : threads) {
        if (t.busy.empty()) continue;
        Counter own, incl;
        for (auto& ids : t.busy) {
            if (!ids.empty()) own.add(ids[0]);
            // each name once per sample; the Python's set() gave ties among them no fixed order, this takes the innermost first
            for (size_t j = 0; j < ids.size(); j++) if (std::find(ids.begin(), ids.begin() + j, ids[j]) == ids.begin() + j) incl.add(ids[j]);
        }
        out.push_back("");
        out.push_back(format("== thread {} {}: {} busy samples (percentages of those)", t.tid, t.nm, t.busy.size()));
        const std::pair<const char*, Counter*> lists[] = {{"  self:", &own}, {"  incl:", &incl}};
        for (auto& [title, c] : lists) {
            out.push_back(title);
            for (auto& [i, k] : c->most_common(nfn)) out.push_back(format("    {:5.1f}%  {}", 100.0 * (double)k / (double)t.busy.size(), names[i]));
        }
    }
    return out;
}

} // namespace lprof

} // namespace hl
