#include "sdklift.h"
#include "jumptable.h"
#include "nvn_procs.h"
#include "py.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <set>

namespace hl::sdklift {
using namespace hl::lifter;
using std::format;

namespace {

struct SymInfo { uint64_t value, size; uint8_t type; };

struct Sdk {
    Image im;
    std::unordered_map<std::string, SymInfo> syms;
    std::unordered_map<int64_t, std::vector<std::string>> by_addr;
    std::unordered_map<int64_t, int64_t> code_slots;
    std::unordered_set<std::string> game_imports;
};

Sdk load(Bytes d, const fs::path& gen) {
    uint64_t phoff = u64_at(d, 0x20);
    size_t phes = u16_at(d, 0x36), phn = u16_at(d, 0x38);
    struct Ph { uint32_t type; uint64_t off, vaddr, filesz; };
    std::vector<Ph> loads;
    for (size_t i = 0; i < phn; i++) {
        size_t p = (size_t)phoff + i * phes;
        loads.push_back({u32_at(d, p), u64_at(d, p + 8), u64_at(d, p + 16), u64_at(d, p + 32)});
    }
    std::unordered_map<int64_t, uint64_t> dynt;
    const Ph* dyn = nullptr;
    for (auto& p : loads) if (p.type == 2) { dyn = &p; break; }
    if (!dyn) throw Error("sdk.elf: no DYNAMIC");
    size_t o = (size_t)dyn->off;
    for (;;) {
        int64_t tag = i64_at(d, o);
        uint64_t val = u64_at(d, o + 8);
        o += 16;
        if (tag == 0) break;
        dynt[tag] = val; // the last value of a tag wins
    }
    auto g = [&](int64_t t) -> uint64_t {
        auto it = dynt.find(t);
        if (it == dynt.end()) throw Error(format("sdk.elf: DYNAMIC has no tag {}", t));
        return it->second;
    };
    const Ph* tp = nullptr;
    for (auto& p : loads) if (p.type == 1 && p.vaddr == 0) { tp = &p; break; }
    if (!tp) throw Error("sdk.elf: no text segment");
    int64_t text_size = (int64_t)tp->filesz;
    const size_t FILE_OFF = 0x1000;
    int64_t nsym = (int64_t)u32_at(d, FILE_OFF + (size_t)g(4) + 4);
    size_t symtab = (size_t)g(6), strtab = (size_t)g(5);
    Sdk sdk;
    for (int64_t i = 0; i < nsym; i++) {
        size_t so = FILE_OFF + symtab + (size_t)i * 24;
        uint32_t name_off = u32_at(d, so);
        uint8_t info = d.at(so + 4);
        uint16_t shndx = u16_at(d, so + 6);
        uint64_t value = u64_at(d, so + 8), size = u64_at(d, so + 16);
        std::string name = cstr(d, FILE_OFF + strtab + name_off);
        if (shndx != 0 && !name.empty()) {
            sdk.syms[name] = {value, size, (uint8_t)(info & 0xf)};
            if ((info & 0xf) == 2) sdk.by_addr[SDK_BASE + (int64_t)value].push_back(name);
        }
    }
    // data slots that hold the address of a function after relocation (GOT entries, method tables): slot -> target
    size_t rela = (size_t)g(7), relasz = (size_t)g(8);
    for (size_t i = 0; i < relasz / 24; i++) {
        size_t ro = FILE_OFF + rela + i * 24;
        int64_t off = (int64_t)u64_at(d, ro);
        uint64_t info = u64_at(d, ro + 8);
        int64_t addend = i64_at(d, ro + 16);
        uint64_t typ = info & 0xffffffff;
        size_t sym = (size_t)(info >> 32);
        if (typ == 0x403) {
            if (0x200 <= addend && addend < text_size && addend % 4 == 0) sdk.code_slots[SDK_BASE + off] = SDK_BASE + addend;
        } else if (typ == 0x401 || typ == 0x101) {
            size_t so = FILE_OFF + symtab + sym * 24;
            uint8_t sinfo = d.at(so + 4);
            uint16_t shndx = u16_at(d, so + 6);
            int64_t value = (int64_t)u64_at(d, so + 8);
            if (shndx != 0 && (sinfo & 0xf) == 2) sdk.code_slots[SDK_BASE + off] = SDK_BASE + value + (typ == 0x101 ? addend : 0);
        }
    }
    Bytes imp;
    try { imp = read_file(gen / "imports_all.txt"); } catch (const Error& e) { throw Error(std::string("runtime/gen/imports_all.txt: ") + e.what()); }
    for (auto& l : py::splitlines(std::string(imp.begin(), imp.end()))) {
        std::string t = py::trim(l);
        if (!t.empty()) sdk.game_imports.insert(t);
    }
    Image& im = sdk.im;
    im.base = SDK_BASE;
    im.file_off = FILE_OFF;
    im.text_size = text_size;
    im.orig_text_size = text_size;
    im.rela = (int64_t)g(7);
    im.relasz = (int64_t)g(8);
    im.jmprel = (int64_t)g(23);
    im.pltrelsz = (int64_t)g(2);
    im.symtab = (int64_t)symtab;
    im.strtab = (int64_t)strtab;
    im.game = false;
    im.img = std::move(d);
    return sdk;
}

struct Config {
    std::vector<int64_t> roots;
    std::unordered_set<std::string> cut, trap, lift;
    std::map<int64_t, std::string> named; // address -> label of `nvn` / `vmethod` roots
};

int64_t hex_arg(const std::string& s) {
    size_t used = 0;
    unsigned long long v = 0;
    try { v = std::stoull(s, &used, 16); } catch (...) { used = 0; }
    if (used != s.size() || s.empty()) throw Error("invalid digit found in string");
    return (int64_t)v;
}

Config read_config(const Sdk& sdk, const fs::path& roots_file, const std::function<void(const std::string&)>& log) {
    Config cfg;
    std::string text;
    try { Bytes b = read_file(roots_file); text.assign(b.begin(), b.end()); } catch (const Error&) {}
    std::optional<std::map<std::string, int64_t>> procs;
    for (auto& raw : py::splitlines(text)) {
        std::string line = raw.substr(0, raw.find('#'));
        line = py::trim(line);
        if (line.empty()) continue;
        auto parts = py::split_whitespace(line);
        auto arg = [&](size_t i) -> const std::string& {
            if (i >= parts.size()) throw Error(format("sdklift_roots.txt: \"{}\" needs more words", line));
            return parts[i];
        };
        const std::string& cmd = parts[0];
        if (cmd == "cut") cfg.cut.insert(arg(1));
        else if (cmd == "trap") cfg.trap.insert(arg(1));
        else if (cmd == "lift") cfg.lift.insert(arg(1));
        else if (cmd == "addr") cfg.roots.push_back(SDK_BASE + hex_arg(arg(1)));
        else if (cmd == "nvn") {
            if (!procs) procs = nvn::procs(sdk.im.img);
            auto it = procs->find(arg(1));
            if (it == procs->end()) throw Error(format("{}: not in this sdk's proc table", arg(1)));
            cfg.roots.push_back(SDK_BASE + it->second);
            cfg.named[SDK_BASE + it->second] = arg(1);
        } else if (cmd == "vtable") {
            // every method of the class: its objects are called through their vtable by lifted code
            auto it = sdk.syms.find(arg(1));
            if (it == sdk.syms.end()) throw Error(format("sdklift: {} is not a symbol of sdk.elf", arg(1)));
            for (int64_t off = 0x10; off < (int64_t)it->second.size; off += 8) {
                auto cs = sdk.code_slots.find(SDK_BASE + (int64_t)it->second.value + off);
                if (cs != sdk.code_slots.end()) cfg.roots.push_back(cs->second);
            }
        } else if (cmd == "vmethod") {
            int64_t slot = nvn::vtable(sdk.im.img, arg(1)) + hex_arg(arg(2));
            auto cs = sdk.code_slots.find(SDK_BASE + slot);
            if (cs == sdk.code_slots.end()) throw Error(format("sdklift: {} +{} is not a code slot", arg(1), arg(2)));
            cfg.roots.push_back(cs->second);
            cfg.named[cs->second] = arg(3);
        } else {
            auto it = sdk.syms.find(cmd);
            if (it != sdk.syms.end()) cfg.roots.push_back(SDK_BASE + (int64_t)it->second.value);
            else log(format("sdklift: {} is not a symbol of sdk.elf", cmd));
        }
    }
    return cfg;
}

// ^_ZNKSt3__12[01]__(basic_string|vector_base)_commonILb1EE20__throw_(length_error|out_of_range)Ev$
bool throw_helper(const std::string& n) {
    std::string r = n;
    auto strip = [&](const char* p) { std::string s(p); if (r.compare(0, s.size(), s) == 0 && r.size() >= s.size()) { r = r.substr(s.size()); return true; } return false; };
    if (!strip("_ZNKSt3__12")) return false;
    if (!(strip("0") || strip("1"))) return false;
    if (!strip("__")) return false;
    if (!(strip("basic_string") || strip("vector_base"))) return false;
    if (!strip("_commonILb1EE20__throw_")) return false;
    return r == "length_errorEv" || r == "out_of_rangeEv";
}

bool noreturn(const std::string& n) {
    for (const char* s : {"Abort", "UnexpectedDefault", "OnAssertionFailure", "__assert_fail", "__cxa_throw", "__cxa_pure_virtual", "_Unwind_Resume", "__throw_", "terminate"})
        if (n.find(s) != std::string::npos) return true;
    return n == "abort" || n == "exit" || n == "_Exit";
}

struct Env : CallEnv {
    const Sdk& sdk;
    const Config& cfg;
    Plt plt;
    std::vector<std::string> host_names;
    std::unordered_map<std::string, size_t> host_index;
    std::unordered_set<int64_t> root_set;
    bool noreturn_stmt = false;
    std::vector<int64_t> wanted;
    std::unordered_set<int64_t> wanted_set;

    Env(const Sdk& s, const Config& c) : sdk(s), cfg(c), root_set(c.roots.begin(), c.roots.end()) {}

    std::string host(const std::string& name) {
        if (!host_index.count(name)) { host_index[name] = host_names.size(); host_names.push_back(name); }
        return format("sdk_host_call(c, {});", host_index[name]);
    }
    void want(int64_t a) { if (wanted_set.insert(a).second) wanted.push_back(a); }
    // Follow PLT stubs: (address, None) or (None, imported name).
    std::pair<std::optional<int64_t>, std::optional<std::string>> resolve(int64_t target) {
        for (int i = 0; i < 4; i++) {
            auto e = plt.entry(sdk.im, target);
            if (!e) return {target, std::nullopt};
            if (e->shndx == 0) return {std::nullopt, plt.symbol(sdk.im, target)};
            target = SDK_BASE + (int64_t)e->value;
        }
        return {target, std::nullopt};
    }
    std::string call(int64_t target) override {
        noreturn_stmt = false;
        auto [addr_o, imp] = resolve(target);
        if (imp) return host(*imp); // malloc & co: the game's own
        int64_t addr = *addr_o;
        static const std::vector<std::string> empty;
        auto bn = sdk.by_addr.find(addr);
        const auto& names = bn == sdk.by_addr.end() ? empty : bn->second;
        for (auto& n : names) if (n == "setjmp" || n == "_setjmp") return "SDK_SETJMP(c);";
        for (auto& n : names) if (n == "longjmp" || n == "_longjmp") { noreturn_stmt = true; return "{ sdk_longjmp(c); return; }"; }
        for (auto& n : names) {
            if (throw_helper(n) && sdk.game_imports.count(n) && !cfg.trap.count(n)) {
                noreturn_stmt = true;
                std::string h = host(n);
                return format("{{ {} return; }}", h);
            }
        }
        for (auto& n : names) {
            if (noreturn(n) || cfg.trap.count(n)) {
                noreturn_stmt = true;
                return format("{{ sdk_trap_call(c, \"{}\"); return; }}", n);
            }
        }
        if (!root_set.count(addr)) {
            for (auto& n : names) if ((sdk.game_imports.count(n) || cfg.cut.count(n)) && !cfg.lift.count(n)) return host(n);
        }
        want(addr);
        return format("f_{}(c);", hx(addr));
    }
};

const char* const TAILS[] = {"return;", "goto", "{ jt", "{ f_", "{ sdk_host_call", "{ sdk_trap_call", "{ sdk_longjmp", "{ fl_out"};

// Text addresses materialised by ADRP+ADD / ADR inside [entry, end) that are function starts.
std::vector<int64_t> scan_code_refs(const Sdk& sdk, int64_t entry, int64_t end) {
    const Image& im = sdk.im;
    std::unordered_map<uint32_t, std::pair<int64_t, int64_t>> page;
    std::vector<int64_t> found;
    auto in_text = [&](int64_t t) { return SDK_BASE + 0x200 <= t && t < im.text_end() && t % 4 == 0; };
    int64_t pc = entry;
    while (pc < end) {
        uint32_t w = im.word(pc);
        if ((w & 0x9f000000) == 0x90000000) {
            int64_t imm = sext((int64_t)((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)), 21);
            page[w & 31] = {pc, (pc & ~(int64_t)0xfff) + (imm << 12)};
        } else if ((w & 0xffc00000) == 0x91000000) {
            auto it = page.find((w >> 5) & 31);
            if (it != page.end() && pc - it->second.first <= 32) {
                int64_t t = it->second.second + (int64_t)((w >> 10) & 0xfff);
                if (in_text(t)) found.push_back(t);
            }
        } else if ((w & 0x9f000000) == 0x10000000) {
            int64_t imm = sext((int64_t)((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)), 21);
            int64_t t = pc + imm;
            if (in_text(t) && !(entry <= t && t < end)) found.push_back(t);
        } else if ((w & 0xffc00000) == 0xf9400000) {
            auto it = page.find((w >> 5) & 31);
            if (it != page.end() && pc - it->second.first <= 32) {
                auto cs = sdk.code_slots.find(it->second.second + (int64_t)((w >> 10) & 0xfff) * 8);
                if (cs != sdk.code_slots.end()) found.push_back(cs->second);
            }
        }
        pc += 4;
    }
    return found;
}

// MUL Vd.T, Vn.T, Vm.Ts[index], 16- and 32-bit elements
std::optional<std::string> mul_by_element(uint32_t w) {
    if ((w & 0xbf00f400) != 0x0f008000) return std::nullopt;
    uint32_t q = (w >> 30) & 1, size = (w >> 22) & 3, l = (w >> 21) & 1, m = (w >> 20) & 1, rm = (w >> 16) & 15, h = (w >> 11) & 1, rn = (w >> 5) & 31, rd = w & 31;
    uint32_t idx, n;
    const char *fld, *typ;
    if (size == 2) { idx = (h << 1) | l; rm |= m << 4; fld = "w"; n = q ? 4 : 2; typ = "uint32_t"; }
    else if (size == 1) { idx = (h << 2) | (l << 1) | m; fld = "h"; n = q ? 8 : 4; typ = "uint16_t"; }
    else return std::nullopt;
    return format("{{ V128 a_ = c->v[{}], r_; {} e_ = c->v[{}].{}[{}]; r_.d[0] = 0; r_.d[1] = 0; for (int i_ = 0; i_ < {}; i_++) r_.{}[i_] = ({})(a_.{}[i_] * e_); c->v[{}] = r_; }}",
                  rn, typ, rm, fld, idx, n, fld, typ, fld, rd);
}

// ADDV Bd/Hd/Sd, Vn.T
std::optional<std::string> addv(uint32_t w) {
    if ((w & 0xbf3ffc00) != 0x0e31b800) return std::nullopt;
    uint32_t q = (w >> 30) & 1, size = (w >> 22) & 3, rn = (w >> 5) & 31, rd = w & 31;
    const char *fld, *typ;
    uint32_t n;
    if (size == 0) { fld = "b"; n = q ? 16 : 8; typ = "uint8_t"; }
    else if (size == 1) { fld = "h"; n = q ? 8 : 4; typ = "uint16_t"; }
    else if (size == 2 && q == 1) { fld = "w"; n = 4; typ = "uint32_t"; }
    else return std::nullopt;
    return format("{{ V128 a_ = c->v[{}]; {} s_ = 0; for (int i_ = 0; i_ < {}; i_++) s_ = ({})(s_ + a_.{}[i_]); c->v[{}].d[0] = s_; c->v[{}].d[1] = 0; }}", rn, typ, n, typ, fld, rd, rd);
}

// USHL / SSHL Vd.T, Vn.T, Vm.T
std::optional<std::string> ushl_vec(uint32_t w) {
    if ((w & 0x9f20fc00) != 0x0e204400) return std::nullopt;
    uint32_t q = (w >> 30) & 1, u = (w >> 29) & 1, size = (w >> 22) & 3, rm = (w >> 16) & 31, rn = (w >> 5) & 31, rd = w & 31;
    struct T { const char* fld; int nbits; const char* ut; const char* st; };
    static const T tt[] = {{"b", 8, "uint8_t", "int8_t"}, {"h", 16, "uint16_t", "int16_t"}, {"w", 32, "uint32_t", "int32_t"}, {"d", 64, "uint64_t", "int64_t"}};
    const T& t = tt[size];
    if (size == 3 && q == 0) return std::nullopt;
    int n = (q ? 128 : 64) / t.nbits;
    std::string body, decl;
    if (u != 0) {
        body = format("r_.{}[i_] = s_ >= {} || s_ <= -{} ? 0 : s_ >= 0 ? ({})(x_ << s_) : ({})(x_ >> -s_);", t.fld, t.nbits, t.nbits, t.ut, t.ut);
        decl = format("{} x_ = a_.{}[i_];", t.ut, t.fld);
    } else {
        body = format("r_.{}[i_] = ({})(s_ >= {} ? 0 : s_ >= 0 ? ({})(({}){}) : s_ <= -{} ? (x_ < 0 ? -1 : 0) : ({})(x_ >> -s_));", t.fld, t.ut, t.nbits, t.st, t.ut, "x_ << s_", t.nbits, t.st);
        decl = format("{} x_ = ({})a_.{}[i_];", t.st, t.st, t.fld);
    }
    return format("{{ V128 a_ = c->v[{}], b_ = c->v[{}], r_; r_.d[0] = 0; r_.d[1] = 0; for (int i_ = 0; i_ < {}; i_++) {{ int s_ = (int8_t)b_.{}[i_]; {} {} }} c->v[{}] = r_; }}",
                  rn, rm, n, t.fld, decl, body, rd);
}

struct Lifted {
    std::string text;
    size_t n;
    std::vector<std::tuple<int64_t, uint32_t, std::string>> bad;
    bool has_svc;
    size_t sites, decoded;
    bool ok;
};

Lifted lift_function(Env& env, const std::vector<int64_t>& starts, int64_t entry) {
    const Image& im = env.sdk.im;
    int64_t end = extent(starts, entry, im.text_end());
    Fn f(entry, end);
    f.fl = local_flags();
    Lines lines;
    Lifted res{};
    bool last_noreturn = false;
    for (int64_t pc = entry; pc < end; pc += 4) {
        uint32_t w = im.word(pc);
        env.noreturn_stmt = false;
        std::string stmt;
        try { stmt = f.lift(env, w, pc); }
        catch (const Unimpl& e) {
            std::optional<std::string> alt = mul_by_element(w);
            if (!alt) alt = addv(w);
            if (!alt) alt = ushl_vec(w);
            if (alt) stmt = *alt;
            else {
                res.bad.emplace_back(pc, w, e.why);
                stmt = format("guest_unimpl(0x{}ULL, 0x{:08x}U, \"{}\");", hx(pc), w, e.why);
            }
        }
        last_noreturn = env.noreturn_stmt;
        lines.emplace_back(pc, std::move(stmt));
    }
    std::string e = hx(entry);
    std::string out = format("static void f_{}(Ctx *c) {{\n  c->fn = 0x{}ULL;", e, e);
    if (f.fl) out += "\n  RcFlags fl = {c->N, c->Z, c->C, c->V};";
    std::string spill = f.fl ? "fl_out(c, &fl); " : "";
    if (f.has_br) out += "\n  uint64_t jt = 0;";
    for (auto& [pc, s] : lines) out += format("\nL_{}: {}", hx(pc), s);
    uint32_t lastw = im.word(end - 4);
    bool falls = !last_noreturn && lastw != 0 && end < im.text_end();
    if (falls) for (const char* t : TAILS) if (lines.back().second.rfind(t, 0) == 0) { falls = false; break; }
    // an unconditional branch / ret as the last real instruction never falls through
    if ((lastw & 0xfc000000) == 0x14000000 || lastw == 0xd65f03c0 || (lastw & 0xfffffc1f) == 0xd61f0000) falls = false;
    if (falls) {
        env.want(end);
        out += format("\n  {}f_{}(c); return;", spill, hx(end));
    } else out += format("\n  {}return;", spill);
    auto tables = jumptable::decode(im, entry, lines, {}, {});
    if (f.has_br) {
        out += "\nL_dispatch: switch (jt) {";
        std::vector<int64_t> cases;
        if (tables.targets) cases.assign(tables.targets->begin(), tables.targets->end());
        else for (auto& l : lines) cases.push_back(l.first);
        for (int64_t pc : cases) out += format("\n  case 0x{}ULL: goto L_{};", hx(pc), hx(pc));
        out += format("\n  default: {}call_indirect(c, jt); return; }}", spill);
    }
    out += "\n}";
    res.has_svc = std::any_of(lines.begin(), lines.end(), [](auto& l) { return l.second.find("guest_svc") != std::string::npos; });
    res.text = std::move(out);
    res.n = lines.size();
    res.sites = tables.sites;
    res.decoded = tables.decoded;
    res.ok = tables.targets.has_value();
    return res;
}

std::string join(const std::vector<std::string>& v, const std::string& sep) {
    std::string o;
    for (size_t i = 0; i < v.size(); i++) o += (i ? sep : "") + v[i];
    return o;
}

void write_text(const fs::path& p, const std::string& s) { write_file(p, Bytes(s.begin(), s.end())); }

} // namespace

void gen(const fs::path& sdk_elf, const fs::path& roots_file, const fs::path& gen_dir, const std::function<void(const std::string&)>& log) {
    Bytes d;
    try { d = read_file(sdk_elf); } catch (const Error& e) { throw Error(path_utf8(sdk_elf) + ": " + e.what()); }
    Sdk sdk = load(std::move(d), gen_dir);
    Config cfg = read_config(sdk, roots_file, log);
    auto starts = sdk.im.compute_starts();
    std::unordered_set<int64_t> starts_set(starts.begin(), starts.end());
    Env env(sdk, cfg);
    for (int64_t r : cfg.roots) {
        env.want(r);
        if (!starts_set.count(r)) {
            auto it = std::partition_point(starts.begin(), starts.end(), [&](int64_t s) { return s < r; });
            starts.insert(it, r);
            starts_set.insert(r);
        }
    }
    std::vector<std::string> bodies;
    std::vector<int64_t> done, svc;
    size_t total = 0, jt[4] = {0, 0, 0, 0};
    std::vector<std::tuple<int64_t, uint32_t, std::string>> allbad;
    std::unordered_set<int64_t> seen;
    for (;;) {
        std::vector<int64_t> todo;
        for (int64_t a : env.wanted) if (!seen.count(a)) todo.push_back(a);
        if (todo.empty()) break;
        for (int64_t a : todo) {
            Lifted r = lift_function(env, starts, a);
            jt[0] += r.sites; jt[1] += r.decoded; jt[2] += r.sites > 0; jt[3] += r.ok;
            for (int64_t t : scan_code_refs(sdk, a, extent(starts, a, sdk.im.text_end()))) if (starts_set.count(t)) env.want(t);
            bodies.push_back(std::move(r.text));
            done.push_back(a);
            seen.insert(a);
            total += r.n;
            allbad.insert(allbad.end(), r.bad.begin(), r.bad.end());
            if (r.has_svc) svc.push_back(a);
        }
    }
    auto label = [&](int64_t a) -> std::string {
        auto it = sdk.by_addr.find(a);
        if (it != sdk.by_addr.end()) return it->second[0];
        auto n = cfg.named.find(a);
        if (n != cfg.named.end()) return n->second;
        return format("sub_{:x}", (uint64_t)(a - SDK_BASE));
    };
    std::string f = "/* generated by sdklift.py from sdk.elf -- do not edit */\n#include \"runtime.h\"\n#include \"rt_ext.h\"\n#include \"sdklift.h\"\n\n";
    f += "static void sdk_call_indirect(Ctx *c, uint64_t a);\n#define call_indirect sdk_call_indirect\n";
    for (int64_t a : done) f += format("static void f_{}(Ctx *c);\n", hx(a));
    f += format("\n{}\n\n#undef call_indirect\n", join(bodies, "\n\n"));
    f += "const char *const sdk_host_names[] = {\n";
    for (auto& n : env.host_names) f += format("  \"{}\",\n", n);
    f += format("  0}};\nconst int sdk_host_name_count = {};\n", env.host_names.size());
    f += "const SdkFn sdk_fns[] = {\n";
    std::vector<int64_t> sorted = done;
    std::sort(sorted.begin(), sorted.end());
    for (int64_t a : sorted) f += format("  {{0x{}ULL, f_{}, \"{}\"}},\n", hx(a), hx(a), label(a));
    f += format("}};\nconst int sdk_fn_count = {};\n", done.size());
    f += "static void sdk_call_indirect(Ctx *c, uint64_t a) { sdk_dispatch(c, a); }\n";
    write_text(gen_dir / "sdklift_gen.c", f);
    // nvn_sdk_addrs.h: sdk offsets of the named roots and of what nvn_sdk.c's model points at
    std::string h = "/* generated by lifter/sdklift.py from YOUR sdk (targets/exefs/sdk.elf) -- do not edit, never publish. */\n";
    std::vector<std::pair<int64_t, std::string>> named(cfg.named.begin(), cfg.named.end());
    std::stable_sort(named.begin(), named.end(), [](auto& a, auto& b) { return a.second < b.second; });
    for (auto& [a, n] : named) h += format("#define SDKA_{} 0x{:x}ull\n", n, (uint64_t)(a - SDK_BASE));
    bool any_nvn = false;
    for (auto& [a, n] : cfg.named) if (n.rfind("nvn", 0) == 0) any_nvn = true;
    if (any_nvn) for (auto& [k, v] : nvn::gpu_model(sdk.im.img)) h += format("#define SDKA_{} 0x{:x}ull\n", k, (uint64_t)v);
    write_text(gen_dir / "nvn_sdk_addrs.h", h);
    log(format("functions lifted: {}   instructions: {}   not translated: {}   with svc: {}   host names: {}", done.size(), total, allbad.size(), svc.size(), env.host_names.size()));
    log(format("jump tables: {} of {} br sites decoded; {} of {} functions with a br switch over their tables' targets only", jt[1], jt[0], jt[3], jt[2]));
    for (int64_t a : svc) log(format("  svc in {:x} {}", (uint64_t)(a - SDK_BASE), label(a)));
    for (size_t i = 0; i < allbad.size() && i < 20; i++) {
        auto& [pc, w, why] = allbad[i];
        log(format("  untranslated {:x} {:08x} {}", (uint64_t)(pc - SDK_BASE), w, why));
    }
    std::string r = format("lifted {} functions, {} instructions\nhost calls:\n", done.size(), total);
    for (auto& n : env.host_names) r += format("  {}\n", n);
    r += "functions:\n";
    for (int64_t a : sorted) r += format("  {:x} {}\n", (uint64_t)(a - SDK_BASE), label(a));
    write_text(gen_dir / "sdklift_report.txt", r);
}

} // namespace hl::sdklift
