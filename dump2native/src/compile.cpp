#include "compile.h"
#include "layout.h"
#include "nlohmann/json.hpp"
#include "py.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <format>
#include <map>
#include <mutex>
#include <queue>
#include <set>
#include <thread>
#include <unordered_set>

namespace hl::compile {
using std::format;
using json = nlohmann::ordered_json;

static const char* const FORCE_INLINE = "-Dinline=inline __attribute__((always_inline))";
static const size_t OPTNONE = 5000;   // statements: a bigger function gets optnone (clang 23 is slow on the largest)
static const uint64_t TIME_LIMIT = 900; // seconds for one file at -O2
static const int RULES = 2;           // in every stamp: raising it compiles every file again (2: a br dispatch's case lines no longer count)

std::string find_clang_in(const fs::path& repo, const std::optional<std::string>& llvm_root) {
    fs::path deps = repo / "deps" / "llvm";
    std::string clang = exe_name("clang");
    std::vector<fs::path> dirs{deps};
    if (llvm_root) dirs.push_back(utf8_path(*llvm_root));
    for (auto& d : dirs) {
        if (d.empty()) continue;
        std::error_code ec;
        if (fs::exists(d / "bin" / clang, ec)) {
            fs::path dd = d.is_absolute() ? d : fs::current_path() / d;
            return path_utf8(dd / "bin" / clang);
        }
    }
    return which(clang).value_or(clang);
}

std::string find_clang(const fs::path& repo) {
    const char* env = std::getenv("LLVM_ROOT");
    return find_clang_in(repo, env ? std::optional<std::string>(env) : std::nullopt);
}

bool clang_supports(const std::string& clang, Target t, const std::vector<std::string>& flags) {
    if (flags.empty()) return true;
    Command c(clang);
    c.add(clang_flags(t)).add(flags).add({"-x", "c", "-fsyntax-only", "-"});
    return run_ok(c);
}

std::vector<std::string> cpu_level_for(Target t, const std::string& clang) {
    return resolve_level_flags(selected_level(t), [&](const std::vector<std::string>& f) { return clang_supports(clang, t, f); });
}

std::string tail(const std::string& s, size_t n) {
    auto cps = py::decode_utf8(s);
    if (cps.size() <= n) return s;
    std::string o;
    for (size_t i = cps.size() - n; i < cps.size(); i++) py::push_utf8(o, cps[i]);
    return o;
}

namespace {

bool is_word(char c) { return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v'; }

// ^\s*#\s*include\s+"([^"]+)" per line
std::vector<std::string> includes(const std::string& text) {
    std::vector<std::string> out;
    size_t a = 0;
    while (a <= text.size()) {
        size_t z = text.find('\n', a);
        if (z == std::string::npos) z = text.size();
        std::string line = text.substr(a, z - a);
        a = z + 1;
        size_t i = 0;
        while (i < line.size() && is_ws(line[i])) i++;
        if (i >= line.size() || line[i] != '#') continue;
        i++;
        while (i < line.size() && is_ws(line[i])) i++;
        if (line.compare(i, 7, "include") != 0) continue;
        i += 7;
        size_t j = i;
        while (j < line.size() && is_ws(line[j])) j++;
        if (j == i) continue;
        if (j < line.size() && line[j] == '"') {
            size_t e = line.find('"', j + 1);
            if (e != std::string::npos && e > j + 1) out.push_back(line.substr(j + 1, e - j - 1));
        }
    }
    return out;
}

std::string i128_str(__int128 v) {
    if (v == 0) return "0";
    bool neg = v < 0;
    unsigned __int128 u = neg ? -(unsigned __int128)v : (unsigned __int128)v;
    std::string s;
    while (u) { s.insert(s.begin(), (char)('0' + (int)(u % 10))); u /= 10; }
    return neg ? "-" + s : s;
}

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
    return s;
}

std::string file_text(const fs::path& p) {
    try { Bytes b = read_file(p); return std::string(b.begin(), b.end()); } catch (const Error&) { return ""; }
}

} // namespace

std::pair<std::string, std::vector<std::string>> Cfg::hash(const std::vector<std::string>& names) const {
    std::error_code ec;
    auto size = fs::file_size(utf8_path(clang), ec);
    if (ec) throw Error(clang + ": " + ec.message());
    __int128 mt = mtime_ns(utf8_path(clang));
    auto at = [&](const std::string& s) { return ro ? replace_all(s, *ro, "<release>") : s; };
    // Python json.dumps of the head list
    std::string head = "[" + std::to_string(RULES) + ", " + py::json_str(at(clang)) + ", " + std::to_string(size) + ", " + i128_str(mt) + ", " + py::json_str(OPT) + ", [";
    for (size_t i = 0; i < flags.size(); i++) head += (i ? ", " : "") + py::json_str(at(flags[i]));
    head += "], " + std::to_string(OPTNONE) + ", " + py::json_str(target_name(target)) + "]";
    Sha256 h;
    h.update((const uint8_t*)head.data(), head.size());
    std::set<std::string> todo;
    for (auto& n : names) {
        std::string b = file_text(fs::path(utf8_path(gen)) / utf8_path(n)).substr(0, 400);
        for (auto& i : includes(b)) todo.insert(i);
    }
    std::map<std::string, Bytes> seen;
    while (!todo.empty()) {
        std::string inc = *todo.begin();
        todo.erase(todo.begin());
        if (seen.count(inc) || inc == "funcs.h") continue;
        std::optional<fs::path> path;
        for (const std::string* d : {&this->inc, &gen}) {
            fs::path p = utf8_path(*d) / utf8_path(inc);
            std::error_code e2;
            if (fs::is_regular_file(p, e2)) { path = p; break; }
        }
        if (!path) throw Error(format("header {} (included by the lifted files) not found in {} or {}", inc, this->inc, gen));
        Bytes data = read_file(*path);
        seen[inc] = sha256(data.data(), data.size());
        std::string text(data.begin(), data.end());
        for (auto& i : includes(text)) todo.insert(i);
    }
    // the C library headers the code is compiled against (included as <...>, so not followed above)
    fs::path free = utf8_path(this->inc) / "freestanding";
    std::vector<std::string> libc;
    std::error_code e3;
    for (fs::directory_iterator it(free, e3), end; !e3 && it != end; it.increment(e3)) {
        std::string n = path_utf8(it->path().filename());
        if (n.size() >= 2 && n.compare(n.size() - 2, 2, ".h") == 0) libc.push_back(n);
    }
    std::sort(libc.begin(), libc.end());
    for (auto& n : libc) {
        std::string tag = "<" + n + ">";
        h.update((const uint8_t*)tag.data(), tag.size());
        uint8_t z = 0;
        h.update(&z, 1);
        Bytes c;
        try { c = read_file(free / n); } catch (const Error&) {}
        Bytes d = sha256(c.data(), c.size());
        h.update(d.data(), d.size());
    }
    std::vector<std::string> keys;
    for (auto& [inc, d] : seen) {
        h.update((const uint8_t*)inc.data(), inc.size());
        uint8_t z = 0;
        h.update(&z, 1);
        h.update(d.data(), d.size());
        keys.push_back(inc);
    }
    return {hex(h.finish()), keys};
}

namespace {

fs::path src_of(const Cfg& c, const std::string& name) { return utf8_path(c.gen) / utf8_path(name); }
fs::path obj_of(const Cfg& c, const std::string& name) { return c.obj / utf8_path(name.substr(0, name.size() - 2) + ".obj"); }

// names whose funcs.h line is gone or changed since the last compile; none when no earlier copy exists
std::optional<std::unordered_set<std::string>> removed_prototypes(const Cfg& c) {
    Bytes prev;
    try { prev = read_file(c.obj / "_funcs.h.prev"); } catch (const Error&) { return std::nullopt; }
    Bytes nw;
    try { nw = read_file(utf8_path(c.gen) / "funcs.h"); } catch (const Error&) {}
    std::unordered_set<std::string> newset;
    for (auto& l : py::splitlines(std::string(nw.begin(), nw.end()))) newset.insert(l);
    std::unordered_set<std::string> out;
    for (auto& l : py::splitlines(std::string(prev.begin(), prev.end()))) {
        if (newset.count(l)) continue;
        if (l.rfind("void ", 0) == 0) {
            std::string r = l.substr(5), n;
            for (char ch : r) { if (!is_word(ch)) break; n += ch; }
            if (!n.empty() && r.size() > n.size() && r[n.size()] == '(') out.insert(n);
        }
    }
    return out;
}

std::optional<__int128> num(const json& v) {
    if (v.is_number_unsigned()) return (__int128)v.get<uint64_t>();
    if (v.is_number_integer()) return (__int128)v.get<int64_t>();
    return std::nullopt;
}

bool up_to_date(const Cfg& c, const std::string& name, json& stamps, const std::string& cfg, const std::optional<std::unordered_set<std::string>>& gone) {
    auto it = stamps.find(name);
    if (it == stamps.end() || !it->is_object()) return false;
    json& s = *it;
    fs::path obj = obj_of(c, name);
    std::error_code ec;
    if (!fs::is_regular_file(obj, ec)) return false;
    auto get = [&](const char* k) -> json { return s.contains(k) ? s[k] : json(); };
    if (!get("cfg").is_string() || get("cfg").get<std::string>() != cfg || mtime_ns(obj) != num(get("obj")).value_or(-1)) return false;
    fs::path src = src_of(c, name);
    auto size = fs::file_size(src, ec);
    if (ec) return false;
    __int128 mt = mtime_ns(src);
    if (num(get("size")) != std::optional<__int128>((__int128)size) || num(get("mtime")) != std::optional<__int128>(mt)) {
        std::string h;
        try { h = sha256_file(src); } catch (const Error&) { return false; }
        if (!get("src").is_string() || get("src").get<std::string>() != h) return false;
        s["size"] = (uint64_t)size;
        s["mtime"] = (uint64_t)mt;
    }
    if (gone && !gone->empty()) {
        std::string text = file_text(src) + " ";
        std::string w;
        for (char ch : text) {
            if (is_word(ch)) w += ch;
            else if (!w.empty()) {
                if (gone->count(w)) return false;
                w.clear();
            }
        }
    }
    return true;
}

json make_stamp(const Cfg& c, const std::string& name, const std::string& cfg) {
    std::error_code ec;
    fs::path src = src_of(c, name);
    auto size = fs::file_size(src, ec);
    bool have_src = !ec;
    std::string h;
    try { h = sha256_file(src); } catch (const Error&) {}
    bool have_obj = fs::is_regular_file(obj_of(c, name), ec);
    json j = json::object();
    j["src"] = h;
    j["size"] = (uint64_t)(have_src ? size : 0);
    j["mtime"] = (uint64_t)(have_src ? mtime_ns(src) : 0);
    j["obj"] = (uint64_t)(have_obj ? mtime_ns(obj_of(c, name)) : 0);
    j["cfg"] = cfg;
    return j;
}

void save_stamps(const Cfg& c, const json& stamps) {
    fs::path tmp = c.obj / "_stamps.json.tmp";
    try {
        std::string s = stamps.dump();
        write_file(tmp, Bytes(s.begin(), s.end()));
        std::error_code ec;
        fs::rename(tmp, c.obj / "_stamps.json", ec);
    } catch (const Error&) {}
}

struct Big { size_t n; std::string name, params; };

// functions over `limit` statements: (statements, name, parameters)
std::vector<Big> big_functions(const fs::path& src, size_t limit) {
    std::string text = file_text(src);
    std::vector<Big> out;
    std::optional<std::pair<std::string, std::string>> cur;
    size_t n = 0, a = 0;
    while (a < text.size()) {
        size_t z = text.find('\n', a);
        std::string l = text.substr(a, (z == std::string::npos ? text.size() : z) - a);
        a = z == std::string::npos ? text.size() : z + 1;
        if (!cur) {
            // ^(?:static )?void (\w+)\((Ctx \*c(?:, uint64_t rp)?)\) \{$
            std::string r = l.rfind("static ", 0) == 0 ? l.substr(7) : l;
            if (r.rfind("void ", 0) != 0) continue;
            r = r.substr(5);
            std::string name;
            for (char ch : r) { if (!is_word(ch)) break; name += ch; }
            if (name.empty()) continue;
            r = r.substr(name.size());
            for (const char* params : {"Ctx *c", "Ctx *c, uint64_t rp"})
                if (r == std::string("(") + params + ") {") { cur = {name, params}; n = 0; }
        } else {
            if (!l.empty() && l[0] == '}') {
                if (n > limit) out.push_back({n, cur->first, cur->second});
                cur.reset();
            } else if (l.rfind("  case 0x", 0) != 0) n++; // a `br` dispatch switch has one case per instruction: counting them put functions at optnone
        }
    }
    return out;
}

struct One { std::optional<int> code; std::string out; double secs; std::string note; };

One compile_one(const Cfg& c, const std::string& name, const EnvFn& env) {
    fs::path src = src_of(c, name), obj = obj_of(c, name);
    double total = 0;
    for (size_t limit : {OPTNONE, OPTNONE / 4, OPTNONE / 16}) {
        auto big = big_functions(src, limit);
        fs::path hdr = obj;
        hdr.replace_extension("optnone.h");
        std::vector<std::string> extra;
        if (!big.empty()) {
            std::string s = "#include \"runtime.h\"\n";
            for (auto& b : big) s += format("void {}({}) __attribute__((optnone, noinline));\n", b.name, b.params);
            try { write_file(hdr, Bytes(s.begin(), s.end())); } catch (const Error&) {}
            extra = {"-include", path_utf8(hdr)};
        } else if (limit != OPTNONE) continue;
        Command cmd(c.clang);
        env(cmd);
        cmd.add({"-c", OPT}).add(c.flags).add(extra).arg(path_utf8(src)).arg("-o").arg(path_utf8(obj));
        RunResult r = run(cmd, TIME_LIMIT);
        total += r.secs;
        if (r.code) {
            std::string note = big.empty() ? "" : format("{} fn(s) > {} stmts optnone", big.size(), limit);
            return {r.code, py::lossy_utf8(Bytes(r.out.begin(), r.out.end())), total, note};
        }
    }
    Command cmd(c.clang);
    env(cmd);
    cmd.add({"-c", "-O0"}).add(c.flags).arg(path_utf8(src)).arg("-o").arg(path_utf8(obj));
    RunResult r = run(cmd);
    return {r.code, py::lossy_utf8(Bytes(r.out.begin(), r.out.end())), total + r.secs, "WHOLE FILE -O0 (time limit hit 3x)"};
}

// the folder the header paths start from: `repo/scripts/..`, the spelling every player's stamps hold (another compiles
// everything again). scripts/ is not in a release folder, so it is made for the spelling to resolve; in a folder that
// cannot be written (a mounted AppImage, #184) it is the folder itself
std::string src_root(const std::string& repo) {
    std::error_code ec;
    fs::create_directories(utf8_path(repo) / "scripts", ec);
    return ec ? repo : repo + "/scripts/..";
}

bool cpu_has_fma() {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
    return __builtin_cpu_supports("fma");
#else
    return false;
#endif
}

} // namespace

std::vector<std::string> lifted_flags(Target t) {
    std::vector<std::string> flags{"-ffp-contract=off", "-w", "-fno-strict-aliasing"};
    for (auto& f : cpu_flags(t)) flags.push_back(f);
    for (auto& f : pic(t)) flags.push_back(f);
    flags.push_back(FORCE_INLINE);
    return flags;
}

void run_step(const std::string& repo, const std::string& clang, Target t, size_t jobs, const EnvFn& env, const Log& log) {
    std::string root = src_root(repo);
    std::string gen;
    if (layout::has_data()) gen = path_utf8(layout::build(utf8_path(repo)) / "gen_eh");
    else if (layout::sub().empty()) gen = root + "/build/gen_eh";
    else gen = format("{}/build/{}/gen_eh", root, layout::sub()); // [witchtime] program N (layout.h)
    std::string inc = root + "/runtime";
    std::string free = inc + "/freestanding"; // no system headers: runtime/freestanding/README.md
    std::vector<std::string> flags = clang_flags(t);
    for (auto& f : lifted_flags(t)) flags.push_back(f);
    auto level = cpu_level_for(t, clang); // in the stamps' hash with the rest: a build moved to another processor compiles again
    if (!level.empty()) {
        std::string j;
        for (size_t i = 0; i < level.size(); i++) j += (i ? " " : "") + level[i];
        log(format("compile: for this PC's processor ({})", j));
    }
    for (auto& f : level) flags.push_back(f);
    for (const char* f : {"-nostdlibinc", "-isystem"}) flags.push_back(f);
    flags.push_back(free);
    flags.push_back("-I"); flags.push_back(inc);
    flags.push_back("-I"); flags.push_back(gen);
    // [lm3] the game is compiled on the PC that plays it: with FMA3 here, the lifted fmaf (NEON fmla: four a lane) is the
    // instruction instead of a call into game_shim.c's fmaf (11 % of the three game threads in the lobby, lprof
    // 2026-11-12). The same result bit for bit. DUMP2NATIVE_NO_FMA=1: a game library that also runs on a CPU without FMA3.
    // shortcut: such a library copied to a CPU without FMA3 stops with an illegal instruction; check at start if builds get shared.
    if (cpu_has_fma() && !std::getenv("DUMP2NATIVE_NO_FMA")) flags.push_back("-mfma");
    Cfg c;
    c.target = t;
    c.clang = clang;
    c.gen = gen;
    c.obj = layout::build(utf8_path(repo)) / "obj";
    c.flags = flags;
    c.inc = inc;
    if (root == repo) c.ro = repo;
    std::error_code ec;
    fs::create_directories(c.obj, ec);
    if (ec) throw Error(ec.message());
    auto t0 = std::chrono::steady_clock::now();
    auto el = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    std::vector<std::string> names;
    {
        std::error_code e2;
        fs::directory_iterator it(utf8_path(c.gen), e2), end;
        if (e2) throw Error(c.gen + ": " + e2.message());
        for (; it != end; it.increment(e2)) {
            std::string n = path_utf8(it->path().filename());
            if (n.size() >= 2 && n.compare(n.size() - 2, 2, ".c") == 0) names.push_back(n);
        }
    }
    std::sort(names.begin(), names.end());
    std::unordered_set<std::string> keep;
    for (auto& n : names) keep.insert(n.substr(0, n.size() - 2));
    {
        std::error_code e2;
        for (fs::directory_iterator it(c.obj, e2), end; !e2 && it != end; it.increment(e2)) {
            std::string n = path_utf8(it->path().filename());
            std::string base = n.substr(0, n.find('.'));
            bool is_obj = n.size() >= 4 && n.compare(n.size() - 4, 4, ".obj") == 0, is_hdr = n.size() >= 10 && n.compare(n.size() - 10, 10, ".optnone.h") == 0;
            if ((is_obj || is_hdr) && !keep.count(base)) {
                std::error_code e3;
                fs::remove(it->path(), e3);
                log(format("removed {} (its C file is gone)", n));
            }
        }
    }
    auto [cfg, headers] = c.hash(names);
    json stamps = json::object();
    try {
        Bytes b = read_file(c.obj / "_stamps.json");
        json v = json::parse(b.begin(), b.end(), nullptr, false);
        if (v.is_object())
            for (auto& [k, val] : v.items())
                if (k.size() >= 2 && k.compare(k.size() - 2, 2, ".c") == 0 && keep.count(k.substr(0, k.size() - 2))) stamps[k] = val;
    } catch (const Error&) {}
    auto gone = removed_prototypes(c);
    if (!gone && !stamps.empty()) {
        log(format("no copy of the last funcs.h ({}): every file is compiled", path_utf8(c.obj / "_funcs.h.prev")));
        stamps = json::object();
    }
    std::vector<std::string> stale;
    for (auto& n : names) if (!up_to_date(c, n, stamps, cfg, gone)) stale.push_back(n);
    for (auto& n : stale) stamps.erase(n);
    // biggest first: better packing (stable, as Python's sort)
    std::stable_sort(stale.begin(), stale.end(), [&](const std::string& a, const std::string& b) {
        std::error_code e1, e2;
        auto sa = fs::file_size(src_of(c, a), e1), sb = fs::file_size(src_of(c, b), e2);
        return (e1 ? 0 : sa) > (e2 ? 0 : sb);
    });
    {
        std::string hs;
        for (size_t i = 0; i < headers.size(); i++) hs += (i ? " " : "") + headers[i];
        log(format("{} of {} C files to compile ({} up to date; headers: {}; {} prototype(s) removed or changed in funcs.h) after {:.1f}s", stale.size(), names.size(),
                   names.size() - stale.size(), hs, gone ? gone->size() : 0, el()));
    }
    struct Done { std::string name; One r; };
    std::vector<std::pair<std::string, std::string>> failed;
    std::vector<std::string> notes;
    size_t done = 0;
    std::atomic<size_t> next{0};
    std::mutex mu;
    std::condition_variable cv;
    std::queue<Done> q;
    std::vector<std::thread> pool;
    size_t nthreads = std::min<size_t>(std::max<size_t>(jobs, 1), std::max<size_t>(stale.size(), 1));
    for (size_t k = 0; k < nthreads && !stale.empty(); k++) {
        pool.emplace_back([&] {
            for (;;) {
                size_t i = next.fetch_add(1);
                if (i >= stale.size()) break;
                Done d{stale[i], compile_one(c, stale[i], env)};
                std::lock_guard<std::mutex> g(mu);
                q.push(std::move(d));
                cv.notify_one();
            }
        });
    }
    while (done < stale.size()) {
        Done d;
        {
            std::unique_lock<std::mutex> g(mu);
            cv.wait(g, [&] { return !q.empty(); });
            d = std::move(q.front());
            q.pop();
        }
        done++;
        bool bad = d.r.code != std::optional<int>(0);
        if (bad) failed.emplace_back(d.name, d.r.out);
        else stamps[d.name] = make_stamp(c, d.name, cfg);
        if (!d.r.note.empty() || d.r.secs > 120.0) notes.push_back(format("{:<12} {:>6.0f}s  {}", d.name, d.r.secs, d.r.note));
        if (done % 25 == 0 || bad || done == stale.size()) {
            log(format("[{}/{}] {:.0f}s{}", done, stale.size(), el(), bad ? "  FAILED " + d.name : ""));
            save_stamps(c, stamps);
        }
    }
    for (auto& th : pool) th.join();
    save_stamps(c, stamps);
    if (failed.empty()) {
        std::error_code e2;
        fs::copy_file(utf8_path(c.gen) / "funcs.h", c.obj / "_funcs.h.prev", fs::copy_options::overwrite_existing, e2);
    }
    double secs = el();
    std::string rep = format("compiled {} files in {:.0f}s ({} up to date), {} failed\n", stale.size(), secs, names.size() - stale.size(), failed.size());
    for (auto& n : notes) rep += n + "\n";
    for (auto& [n, out] : failed) rep += format("\n==== {}\n{}\n", n, tail(out, 4000));
    try { write_file(c.obj / "_report.txt", Bytes(rep.begin(), rep.end())); } catch (const Error&) {}
    log(format("compiled {} files in {:.0f}s ({} up to date; TOOLCHAIN={}); {} failed; {} slow/fallback (see {})", stale.size(), secs, names.size() - stale.size(), target_name(t),
               failed.size(), notes.size(), path_utf8(c.obj / "_report.txt")));
    for (size_t i = 0; i < failed.size() && i < 5; i++) log(format("==== {}\n{}", failed[i].first, tail(failed[i].second, 1500)));
    if (!failed.empty()) throw Error(format("{} C file(s) did not compile", failed.size()));
}

} // namespace hl::compile
