#include "eh.h"
#include "fps.h"
#include "game.h"
#include "jumptable.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <map>
#include <mutex>
#include <set>

namespace hl::lifter::eh {
using std::format;

namespace {

struct Rd {
    const Image& im;
    uint8_t byte(int64_t o) const { return im.img.at(im.file_off + (size_t)o); }
    uint32_t u32(int64_t o) const { return u32_at(im.img, im.file_off + (size_t)o); }
    int64_t s32(int64_t o) const { return i32_at(im.img, im.file_off + (size_t)o); }
    std::pair<int64_t, int64_t> uleb(int64_t o) const {
        uint64_t r = 0;
        uint32_t s = 0;
        for (;;) {
            uint64_t b = byte(o);
            o++;
            if (s < 64) r |= (b & 0x7f) << s;
            s += 7;
            if ((b & 0x80) == 0) return {(int64_t)r, o};
        }
    }
    std::pair<int64_t, int64_t> sleb(int64_t o) const {
        uint64_t r = 0;
        uint32_t s = 0;
        for (;;) {
            uint64_t b = byte(o);
            o++;
            if (s < 64) r |= (b & 0x7f) << s;
            s += 7;
            if ((b & 0x80) == 0) {
                if ((b & 0x40) != 0 && s < 64) r -= (uint64_t)1 << s;
                return {(int64_t)r, o};
            }
        }
    }
    // value of a DW_EH_PE field as an image offset (indirect pointers are not followed)
    std::pair<int64_t, int64_t> enc(int64_t o, uint8_t e) const {
        uint8_t f = e & 0x0f;
        int64_t v, n;
        switch (f) {
        case 0: case 4: case 0xc: v = (int64_t)u64_at(im.img, im.file_off + (size_t)o); n = 8; break;
        case 3: v = u32(o); n = 4; break;
        case 0xb: v = s32(o); n = 4; break;
        case 1: { auto [x, o2] = uleb(o); v = x; n = o2 - o; break; }
        default: throw Error(format("unknown pointer encoding {:#x}", (unsigned)e));
        }
        if (v != 0 && (e & 0x70) == 0x10) v += o;
        return {v, o + n};
    }
};

int64_t rem4(int64_t x) { int64_t r = x % 4; return r < 0 ? r + 4 : r; }

} // namespace

EhInfo parse_main_eh(const Image& im, const Log& log) {
    Rd rd{im};
    Plt plt;
    auto bl_target = [&](int64_t a) -> std::optional<int64_t> {
        uint32_t w = im.word(a);
        if ((w & 0xfc000000) != 0x94000000) return std::nullopt;
        return a + sext((int64_t)(w & 0x3ffffff), 26) * 4;
    };
    std::unordered_map<int64_t, bool> term;
    auto is_terminate_helper = [&](int64_t t) -> bool {
        if (auto it = term.find(t); it != term.end()) return it->second;
        std::vector<std::optional<std::string>> calls;
        for (int64_t i = 0; i < 6; i++) if (auto x = bl_target(t + i * 4)) calls.push_back(plt.symbol(im, *x));
        bool v = calls.size() >= 2 && calls[0] == std::optional<std::string>("__cxa_begin_catch") && calls[1] == std::optional<std::string>("_ZSt9terminatev");
        term[t] = v;
        return v;
    };
    int64_t mod0 = rd.u32(4);
    int64_t hdr = mod0 + rd.s32(mod0 + 0x10);
    int64_t count = rd.u32(hdr + 8);
    std::unordered_map<int64_t, std::pair<uint8_t, uint8_t>> cies;
    std::set<int64_t> pads, starts, fde_starts;
    std::unordered_set<int64_t> catchers;
    int n_term = 0;
    for (int64_t i = 0; i < count; i++) {
        int64_t fde = hdr + rd.s32(hdr + 16 + i * 8);
        int64_t cie = fde + 4 - (int64_t)rd.u32(fde + 4);
        if (!cies.count(cie)) {
            int64_t p = cie + 9;
            std::vector<uint8_t> aug;
            while (rd.byte(p) != 0) { aug.push_back(rd.byte(p)); p++; }
            p++;
            p = rd.uleb(p).second;
            p = rd.sleb(p).second;
            p++;
            uint8_t le = 0xff, fe = 0;
            if (!aug.empty() && aug[0] == 'z') {
                p = rd.uleb(p).second;
                for (size_t k = 1; k < aug.size(); k++) {
                    uint8_t ch = aug[k];
                    if (ch == 76) { le = rd.byte(p); p++; }
                    else if (ch == 82) { fe = rd.byte(p); p++; }
                    else if (ch == 80) { uint8_t e = rd.byte(p); p++; p = rd.enc(p, e & 0x7f).second; }
                }
            }
            cies[cie] = {le, fe};
        }
        auto [le, fe] = cies[cie];
        int64_t p = fde + 8;
        int64_t start;
        std::tie(start, p) = rd.enc(p, fe);
        p = rd.enc(p, fe & 0x0f).second;
        if (rem4(start) == 0 && 0 <= start && start < im.orig_text_size) fde_starts.insert(im.base + start);
        p = rd.uleb(p).second;
        int64_t lsda = le != 0xff ? rd.enc(p, le).first : 0;
        if (lsda == 0 || rem4(start) != 0 || !(0 <= start && start < im.orig_text_size)) continue;
        starts.insert(im.base + start);
        p = lsda;
        if (rd.byte(p) != 0xff) throw Error(format("LSDA at {:#x}: unexpected landing-pad base encoding", (uint64_t)lsda));
        p++;
        uint8_t tte = rd.byte(p);
        p++;
        if (tte != 0xff) p = rd.uleb(p).second;
        uint8_t cse = rd.byte(p);
        p++;
        int64_t csl;
        std::tie(csl, p) = rd.uleb(p);
        int64_t cs_end = p + csl;
        while (p < cs_end) {
            p = rd.enc(p, cse & 0x0f).second;
            p = rd.enc(p, cse & 0x0f).second;
            int64_t lp;
            std::tie(lp, p) = rd.enc(p, cse & 0x0f);
            int64_t act;
            std::tie(act, p) = rd.uleb(p);
            if (lp == 0) continue;
            int64_t pad = im.base + start + lp;
            pads.insert(pad);
            if (act != 0) {
                int64_t a = cs_end + act - 1;
                bool clause = false;
                for (;;) {
                    auto [filt, a2] = rd.sleb(a);
                    auto [nxt, unused] = rd.sleb(a2);
                    (void)unused;
                    if (filt != 0) clause = true;
                    if (nxt == 0) break;
                    a = a2 + nxt;
                }
                if (clause) {
                    // the pad's first instruction (after an optional register move) calls __clang_call_terminate
                    bool terminate = false;
                    for (int64_t k = 0; k < 2; k++) {
                        if (auto t = bl_target(pad + k * 4)) { terminate = is_terminate_helper(*t); break; }
                    }
                    if (terminate) n_term++;
                    else catchers.insert(im.base + start);
                }
            }
        }
    }
    log(format("exception tables of main: {} functions with an LSDA, {} landing pads, {} functions entered through nro_catch_call "
               "({} call-site records lead straight to __clang_call_terminate and need none)",
               starts.size(), pads.size(), catchers.size(), n_term));
    log(format("FDE function starts: {}", fde_starts.size()));
    EhInfo info;
    info.pads.assign(pads.begin(), pads.end());
    info.catchers = std::move(catchers);
    info.starts.assign(starts.begin(), starts.end());
    info.fde_starts.assign(fde_starts.begin(), fde_starts.end());
    return info;
}

namespace {

// Env of the full lift: every call is a lifted function (or a host override); targets are remembered.
struct FullEnv : CallEnv {
    int64_t base, text_end;
    std::vector<int64_t> wanted;
    std::unordered_set<int64_t> wanted_set;
    std::unordered_map<int64_t, const char*> overrides;
    FullEnv(const Image& im, bool game) : base(im.base), text_end(im.text_end()) {
        if (game) for (auto& o : game::HOST_OVERRIDES) overrides[o.addr] = o.name;
    }
    void want(int64_t a) { if (wanted_set.insert(a).second) wanted.push_back(a); }
    std::string call(int64_t target) override {
        if (auto it = overrides.find(target); it != overrides.end()) return format("h_{}(c);", it->second);
        if (target < base || target >= text_end || (target & 3) != 0) return format("guest_trap(\"branch target outside code\", 0x{:x}ULL);", (uint64_t)target);
        want(target);
        return format("f_{}(c);", hx(target));
    }
};

// Reachable instruction addresses of a code-cave function (`entry >= im.orig_text_end()`), staying inside the cave
// `[im.orig_text_end(), im.text_end())`. Following control flow avoids lifting inline literal pools or trailing zero
// padding in the cave as code.
std::vector<int64_t> cave_reachable(const Image& im, int64_t entry) {
    int64_t cave_lo = im.orig_text_end(), cave_hi = im.text_end();
    auto in_cave = [&](int64_t a) { return cave_lo <= a && a < cave_hi && (a & 3) == 0; };
    std::set<int64_t> seen;
    std::vector<int64_t> work;
    if (in_cave(entry)) { seen.insert(entry); work.push_back(entry); }
    while (!work.empty()) {
        int64_t pc = work.back();
        work.pop_back();
        uint32_t w = im.word(pc);
        auto push = [&](int64_t a) { if (in_cave(a) && seen.insert(a).second) work.push_back(a); };
        uint32_t op0 = (w >> 25) & 0xf;
        bool fallthrough = true;
        if (op0 == 10 || op0 == 11) {
            if (((w >> 26) & 0x1f) == 5) { // B (bit 31 == 0) or BL (bit 31 == 1)
                if (((w >> 31) & 1) == 0) {
                    push(pc + sext((int64_t)(w & 0x3ffffff), 26) * 4);
                    fallthrough = false;
                }
            } else if ((w >> 24) == 0x54) push(pc + sext((int64_t)((w >> 5) & 0x7ffff), 19) * 4);        // B.cond
            else if (((w >> 25) & 0x3f) == 0x1a) push(pc + sext((int64_t)((w >> 5) & 0x7ffff), 19) * 4); // CBZ / CBNZ
            else if (((w >> 25) & 0x3f) == 0x1b) push(pc + sext((int64_t)((w >> 5) & 0x3fff), 14) * 4);  // TBZ / TBNZ
            else if ((w >> 25) == 0x6b) { // BR (opc == 0), BLR (opc == 1), RET (opc == 2)
                uint32_t opc = (w >> 21) & 0xf;
                if (opc == 0 || opc == 2) fallthrough = false;
            } else if ((w & 0xffe0001f) == 0xd4200000) fallthrough = false; // BRK
        }
        if (fallthrough) push(pc + 4);
    }
    return std::vector<int64_t>(seen.begin(), seen.end());
}

const char* const TAILS[] = {"return;", "goto", "{ jt", "{ f_", "{ imp_", "{ h_", "{ fl_out"};

struct Cx {
    const Image& im;
    const std::vector<int64_t>& starts;
    const EhInfo& eh;
};

struct FnOut {
    std::string text;
    size_t n = 0, bad = 0;
    std::vector<std::pair<int64_t, int64_t>> resume; // (pad, entry)
    std::tuple<size_t, size_t, bool> jt{0, 0, false};
};

bool starts_with(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

// One function
FnOut lift_function(const Cx& cx, Plt& plt, FullEnv& env, int64_t entry) {
    const Image& im = cx.im;
    bool is_cave = entry >= im.orig_text_end();
    FnOut res;
    if (!is_cave) {
        if (auto pe = plt.entry(im, entry)) {
            // a PLT stub: a jump to the function it binds, or to the host import
            if (pe->shndx != 0) {
                env.want(im.base + (int64_t)pe->value);
                res.text = format("void f_{}(Ctx *c) {{ f_{}(c); }}", hx(entry), hx(im.base + (int64_t)pe->value));
                return res;
            }
            res.text = format("void f_{}(Ctx *c) {{ host_import(c, {}); }}", hx(entry), pe->sym);
            return res;
        }
    }
    // a code cave (a mod's code in the page padding after .text): only the words its control flow reaches
    int64_t end;
    Lines lines;
    Bad bad;
    bool has_br, fl;
    OnUnimpl none = [](uint32_t, const std::string&) { return std::optional<std::string>(); };
    if (is_cave) {
        auto pcs = cave_reachable(im, entry);
        Fn f(im.orig_text_end(), im.text_end());
        f.fl = local_flags();
        std::tie(lines, bad) = lift_pcs(im, env, f, pcs, none);
        end = im.text_end();
        has_br = f.has_br;
        fl = f.fl;
    } else {
        end = extent(cx.starts, entry, im.orig_text_end());
        Fn f(entry, end);
        f.fl = local_flags();
        std::tie(lines, bad) = lift_lines(im, env, f, none);
        has_br = f.has_br;
        fl = f.fl;
    }
    std::vector<int64_t> pads;
    if (!is_cave) {
        auto lo = std::partition_point(cx.eh.pads.begin(), cx.eh.pads.end(), [&](int64_t p) { return p < entry; });
        auto hi = std::partition_point(cx.eh.pads.begin(), cx.eh.pads.end(), [&](int64_t p) { return p < end; });
        pads.assign(lo, hi);
    }
    bool catcher = !is_cave && cx.eh.catchers.count(entry);
    bool two = !pads.empty() || catcher;
    std::string e = hx(entry);
    std::string out;
    out.reserve(lines.size() * 64);
    out += format("void {}_{}(Ctx *c{}) {{\n  c->fn = 0x{}ULL;", two ? "u" : "f", e, two ? ", uint64_t rp" : "", e);
    if (fl) out += "\n  RcFlags fl = {c->N, c->Z, c->C, c->V};";
    std::string spill = fl ? "fl_out(c, &fl); " : "";
    if (has_br) out += "\n  uint64_t jt = 0;";
    if (!pads.empty()) {
        out += "\n  if (rp) switch (rp) {";
        for (int64_t lp : pads) out += format("\n  case 0x{}ULL: goto L_{};", hx(lp), hx(lp));
        out += "\n  default: guest_trap(\"resume at an address that is not a landing pad of this function\", rp); }";
    }
    if (is_cave && !lines.empty() && lines.front().first != entry) out += format("\n  goto L_{};", e);
    bool falls = !is_cave && end < im.orig_text_end() && !lines.empty();
    if (falls) for (const char* t : TAILS) if (starts_with(lines.back().second, t)) { falls = false; break; }
    std::vector<fps::Site> census;
    if (!is_cave && fps::census_on()) census = fps::sites(im, entry, end);
    const auto& listed = im.fps_counters;
    Lines lifted;
    if (has_br) lifted = lines;
    bool any_listed = false;
    if (!is_cave) for (auto& l : lines) if (listed.count(l.first)) { any_listed = true; break; }
    if (any_listed) {
        for (auto& s : fps::sites(im, entry, end)) {
            if (!listed.count(s.store)) continue;
            size_t i = (size_t)((s.op - entry) / 4);
            lines.at(i).second = fps::patch_op(s, lines.at(i).second);
        }
    }
    jumptable::Tables tables;
    if (has_br && !is_cave) {
        // a frame counter's patched op is not the instruction the table walk reads: taken as unknown
        std::unordered_set<int64_t> edited;
        for (size_t i = 0; i < lines.size() && i < lifted.size(); i++) if (lines[i].second != lifted[i].second) edited.insert(lines[i].first);
        tables = jumptable::decode(im, entry, lines, edited, pads);
    }
    for (auto& [pc, stmt] : lines) {
        const fps::Site* cs = nullptr;
        for (auto& s : census) if (s.store == pc) { cs = &s; break; }
        if (cs) {
            std::string v;
            uint32_t code;
            if (cs->kind.tag == fps::Kind::Int || cs->kind.tag == fps::Kind::IntReg) { v = format("c->x[{}]", cs->src); code = cs->kind.size; }
            else { v = format("(uint64_t)c->v[{}].w[0]", cs->src); code = 0; }
            out += format("\nL_{}: fps_census(c, 0x{}ULL, c->x[{}] + (uint64_t){}LL, {}, {}); {}", hx(pc), hx(pc), cs->base, cs->off, v, code, stmt);
        } else out += format("\nL_{}: {}", hx(pc), stmt);
    }
    if (falls) out += format("\n  {}f_{}(c); return;", spill, hx(end));
    else out += format("\n  {}return;", spill);
    if (has_br) {
        out += "\nL_dispatch: switch (jt) {";
        std::vector<int64_t> cases;
        if (tables.targets) cases.assign(tables.targets->begin(), tables.targets->end());
        else for (auto& l : lines) cases.push_back(l.first);
        for (int64_t pc : cases) out += format("\n  case 0x{}ULL: goto L_{};", hx(pc), hx(pc));
        out += format("\n  default: {}call_indirect(c, jt); return; }}", spill);
    }
    out += "\n}";
    if (two) {
        std::string body = catcher ? format("nro_catch_call(c, u_{});", e) : format("u_{}(c, 0);", e);
        out += format("\nvoid f_{}(Ctx *c) {{ {} }}", e, body);
    }
    if (falls) env.want(end);
    res.text = std::move(out);
    res.n = lines.size();
    res.bad = bad.size();
    for (int64_t lp : pads) res.resume.emplace_back(lp, entry);
    res.jt = {tables.sites, tables.decoded, tables.targets.has_value()};
    return res;
}

// every dynamic symbol by index: name, and whether this module defines it
std::string imports_c(const Image& im) {
    int64_t nsym = (im.strtab - im.symtab) / 24;
    std::string f = "/* generated by recomp.py -- do not edit */\n#include \"runtime.h\"\n\nconst DynSym dyn_syms[] = {\n";
    for (int64_t i = 0; i < nsym; i++) {
        auto s = im.sym(i);
        f += format("  {{ \"{}\", 0x{:x}ULL, {} }},\n", im.sym_name(s.name_off), s.value, s.shndx != 0 ? 1 : 0);
    }
    f += format("}};\nconst int dyn_sym_count = {};\n", nsym);
    return f;
}

std::string join(const std::vector<std::string>& v, const std::string& sep) {
    std::string o;
    for (size_t i = 0; i < v.size(); i++) o += (i ? sep : "") + v[i];
    return o;
}

void write_text(const fs::path& p, const std::string& s) { write_file(p, Bytes(s.begin(), s.end())); }

} // namespace

void lift_main(const Image& im, const fs::path& outdir, const Log& log) {
    auto t0 = std::chrono::steady_clock::now();
    auto el = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    EhInfo info = parse_main_eh(im, log);
    std::unordered_set<int64_t> set;
    for (int64_t a : im.compute_starts()) set.insert(a);
    for (int64_t a : info.starts) set.insert(a);
    for (int64_t a : info.fde_starts) set.insert(a);
    std::vector<int64_t> starts(set.begin(), set.end());
    std::sort(starts.begin(), starts.end());
    log(format("function entries: {}  ({:.0f}s)", starts.size(), el()));
    std::error_code ec;
    fs::create_directories(outdir, ec);
    if (ec) throw Error(path_utf8(outdir) + ": " + ec.message());
    Cx cx{im, starts, info};
    std::unordered_set<int64_t> known(starts.begin(), starts.end());
    std::vector<int64_t> pending = starts;
    std::vector<int64_t> all_funcs;
    size_t total = 0, bad = 0;
    auto in_text = [&](int64_t a) { return im.base <= a && a < im.text_end() && (a & 3) == 0; };
    while (!pending.empty()) {
        std::sort(pending.begin(), pending.end());
        const size_t CH = 400;
        size_t nchunks = (pending.size() + CH - 1) / CH;
        struct Chunk { size_t n = 0, b = 0; std::vector<int64_t> wanted; };
        std::vector<Chunk> results(nchunks);
        parallel_for(nchunks, 0, [&](size_t ci) {
            Plt plt;
            FullEnv env(im, im.game);
            Chunk& r = results[ci];
            for (size_t k = ci * CH; k < std::min(pending.size(), (ci + 1) * CH); k++) {
                auto o = lift_function(cx, plt, env, pending[k]);
                r.n += o.n;
                r.b += o.bad;
            }
            r.wanted = env.wanted;
        });
        std::unordered_set<int64_t> fresh;
        for (auto& r : results) {
            total += r.n;
            bad += r.b;
            for (int64_t w : r.wanted) if (!known.count(w) && in_text(w)) fresh.insert(w);
        }
        all_funcs.insert(all_funcs.end(), pending.begin(), pending.end());
        log(format("discovery: {} functions, {} extra branch targets  ({:.0f}s)", pending.size(), fresh.size(), el()));
        known.insert(fresh.begin(), fresh.end());
        pending.assign(fresh.begin(), fresh.end());
    }
    std::sort(all_funcs.begin(), all_funcs.end());
    if (!im.fps_counters.empty()) {
        // every address of fps_counters.txt must be a site the patch finds (a typo, or a site whose form changed, fails here)
        const auto& listed = im.fps_counters;
        std::vector<std::vector<int64_t>> per(all_funcs.size());
        parallel_for(all_funcs.size(), 0, [&](size_t i) {
            int64_t a = all_funcs[i];
            if (a >= im.orig_text_end()) return;
            for (auto& s : fps::sites(im, a, extent(starts, a, im.orig_text_end()))) if (listed.count(s.store)) per[i].push_back(s.store);
        });
        std::unordered_set<int64_t> found;
        for (auto& v : per) found.insert(v.begin(), v.end());
        std::vector<std::string> missing;
        for (int64_t a : listed) if (!found.count(a)) missing.push_back(hx(a));
        if (!missing.empty()) {
            std::sort(missing.begin(), missing.end());
            throw Error("fps_counters.txt: not a counter site of main: " + join(missing, " "));
        }
        log(format("fps counters: {} sites move by the game time due above 60 fps (lifter/fps_counters.txt of the game)", listed.size()));
    }
    const int64_t BUCKET = 0xC000; // one output file per 48 KB of guest code: file contents stay stable across runs
    std::map<int64_t, std::vector<int64_t>> buckets;
    for (int64_t a : all_funcs) buckets[(a - im.base) / BUCKET].push_back(a);
    struct Job { std::string name; std::vector<int64_t> entries; };
    std::vector<Job> jobs;
    for (auto& [b, e] : buckets) jobs.push_back({format("c_{:04x}.c", b), e});
    struct Written { std::string name; bool changed; std::vector<std::pair<int64_t, int64_t>> resume; size_t jt[4]; };
    std::vector<Written> written(jobs.size());
    parallel_for(jobs.size(), 0, [&](size_t ji) {
        const Job& job = jobs[ji];
        Plt plt;
        FullEnv env(im, im.game);
        std::vector<std::string> texts;
        texts.reserve(job.entries.size());
        Written w{job.name, false, {}, {0, 0, 0, 0}};
        for (int64_t a : job.entries) {
            auto o = lift_function(cx, plt, env, a);
            texts.push_back(std::move(o.text));
            w.resume.insert(w.resume.end(), o.resume.begin(), o.resume.end());
            auto [sites, decoded, ok] = o.jt;
            w.jt[0] += sites; w.jt[1] += decoded; w.jt[2] += sites > 0; w.jt[3] += ok;
        }
        std::string content = "/* generated by recomp_eh.py -- do not edit */\n#include \"runtime.h\"\n#include \"rt_ext.h\"\n#include \"funcs.h\"\n\n" + join(texts, "\n\n") + "\n";
        w.changed = write_if_changed(outdir / job.name, Bytes(content.begin(), content.end()));
        written[ji] = std::move(w);
    });
    std::vector<std::string> files;
    size_t changed = 0, jt[4] = {0, 0, 0, 0};
    std::vector<std::pair<int64_t, int64_t>> resume;
    for (auto& w : written) {
        files.push_back(w.name);
        changed += w.changed;
        resume.insert(resume.end(), w.resume.begin(), w.resume.end());
        for (int k = 0; k < 4; k++) jt[k] += w.jt[k];
    }
    // a pad lifted twice (it is also a branch target lifted on its own): the outer function
    std::sort(resume.begin(), resume.end());
    std::map<int64_t, int64_t> first;
    for (auto& [lp, e] : resume) first.emplace(lp, e);
    std::unordered_set<int64_t> all_set(all_funcs.begin(), all_funcs.end());
    std::unordered_set<int64_t> catchers;
    for (int64_t c : info.catchers) if (all_set.count(c)) catchers.insert(c);
    std::string f = "/* generated by recomp_eh.py -- do not edit */\n";
    f += "void nro_catch_call(Ctx *c, void (*body)(Ctx *, uint64_t));\n";
    for (int64_t a : all_funcs) f += format("void f_{}(Ctx *c);\n", hx(a));
    std::vector<std::string> ov;
    for (auto& o : game::HOST_OVERRIDES) ov.push_back(o.name);
    std::sort(ov.begin(), ov.end());
    ov.erase(std::unique(ov.begin(), ov.end()), ov.end());
    for (auto& n : ov) f += format("void h_{}(Ctx *c);\n", n);
    std::set<int64_t> us;
    for (auto& [lp, e] : first) us.insert(e);
    for (int64_t c : catchers) us.insert(c);
    for (int64_t a : us) f += format("void u_{}(Ctx *c, uint64_t rp);\n", hx(a));
    if (!im.fps_counters.empty()) {
        // lm3/runtime/game_shim_eh.c; without counters (a stand-in) funcs.h has none of them
        f += "uint32_t fps_ci(Ctx *c, uint64_t key, uint64_t field, uint32_t wb, int k, int sign);\n";
        f += "int fps_cf(Ctx *c, uint64_t key, uint64_t field, float w, int sign);\n";
        f += "float fps_fs(Ctx *c, uint64_t key, uint64_t field);\n";
    }
    if (fps::census_on()) {
        // the census build: every counter site reports its store (lm3/runtime/game_shim_eh.c), and the list of the sites
        f += "void fps_census(Ctx *c, uint64_t site, uint64_t field, uint64_t v, int code);\n";
        std::string t = "# store function load op kind field (lifter/fps.rs; DUMP2NATIVE_FPS_CENSUS=1)\n";
        auto signed_ = [](int64_t v) { return (v >= 0 ? "+" : "") + std::to_string(v); };
        for (int64_t a : all_funcs) {
            if (a >= im.orig_text_end()) continue;
            for (auto& s : fps::sites(im, a, extent(starts, a, im.orig_text_end()))) {
                std::string k;
                switch (s.kind.tag) {
                case fps::Kind::Int: k = format("int{}{}", s.kind.size * 8, signed_(s.kind.delta)); break;
                case fps::Kind::IntReg: k = format("int{}+reg", s.kind.size * 8); break;
                case fps::Kind::F1: k = "f32" + signed_(s.kind.delta); break;
                case fps::Kind::FReg: k = "f32+reg"; break;
                }
                t += format("{} {} {} {} {} [x{} {}]\n", hx(s.store), hx(a), hx(s.load), hx(s.op), k, s.base, signed_(s.off));
            }
        }
        write_text(outdir / "fps_sites.txt", t);
        log("fps census: every counter site reports its store (fps_sites.txt)");
    }
    write_text(outdir / "funcs.h", f);
    std::string t = "/* generated by recomp_eh.py -- do not edit */\n#include \"runtime.h\"\n#include \"funcs.h\"\n\n";
    t += "const FnEntry fn_table[] = {\n";
    for (int64_t a : all_funcs) {
        // an overridden function is reached through a pointer too (LM3's screen shape has no direct call at all)
        const game::HostOverride* o = nullptr;
        for (auto& h : game::HOST_OVERRIDES) if (h.addr == a) { o = &h; break; }
        if (o) t += format("  {{ 0x{}ULL, h_{} }},\n", hx(a), o->name);
        else t += format("  {{ 0x{}ULL, f_{} }},\n", hx(a), hx(a));
    }
    t += format("}};\nconst int fn_table_count = {};\n", all_funcs.size());
    t += "\n/* landing pad -> the function to call as fn(c, landing pad); sorted by address */\n";
    t += "typedef struct { uint64_t lp; void (*fn)(Ctx *, uint64_t); } NroResume;\n";
    t += "const NroResume resume_table_main[] = {\n";
    for (auto& [lp, e] : first) t += format("  {{ 0x{}ULL, u_{} }},\n", hx(lp), hx(e));
    t += format("  {{ 0, 0 }}\n}};\nconst int resume_count_main = {};\n", first.size());
    write_text(outdir / "table.c", t);
    write_text(outdir / "imports.c", imports_c(im));
    std::unordered_set<std::string> keep(files.begin(), files.end());
    keep.insert("table.c");
    keep.insert("imports.c");
    std::error_code rec;
    for (fs::directory_iterator it(outdir, rec), end; !rec && it != end; it.increment(rec)) {
        std::string n = path_utf8(it->path().filename());
        if (n.size() >= 2 && n.compare(n.size() - 2, 2, ".c") == 0 && !keep.count(n)) { std::error_code e2; fs::remove(it->path(), e2); }
    }
    size_t missing = 0;
    for (int64_t lp : info.pads) if (!first.count(lp)) missing++;
    log(format("functions: {}   files: {} ({} rewritten)   instructions: {}   not translated: {}   ({:.0f}s)", all_funcs.size(), files.size(), changed, total, bad, el()));
    log(format("jump tables: {} of {} br sites decoded; {} of {} functions with a br switch over their tables' targets only, {} keep every instruction{}; flags {}",
               jt[1], jt[0], jt[3], jt[2], jt[2] - jt[3], jumptable::on() ? "" : " (DUMP2NATIVE_JUMP_TABLES=0)", local_flags() ? "in locals" : "on Ctx (DUMP2NATIVE_NZCV_LOCAL=0)"));
    log(format("resume entries: {} landing pads ({} pads of the tables are in no lifted function), {} functions through nro_catch_call", first.size(), missing, catchers.size()));
}

} // namespace hl::lifter::eh
