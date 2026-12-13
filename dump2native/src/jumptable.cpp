#include "jumptable.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <map>

namespace hl::lifter::jumptable {

// The largest table taken
static const uint64_t MAX_ENTRIES = 4096;
static const uint64_t W = 0xffffffffull;

bool on() {
    static const bool v = [] { const char* e = std::getenv("DUMP2NATIVE_JUMP_TABLES"); return !e || std::string(e) != "0"; }();
    return v;
}

namespace {

// What a register is known to hold: a constant, at most a value, its low 32 bits at most a value, or anything
struct V {
    enum Tag { Top, K, Le, Lo } t = Top;
    uint64_t v = 0;
    static V top() { return {}; }
    static V k(uint64_t x) { return {K, x}; }
    static V le(uint64_t x) { return {Le, x}; }
    static V lo_(uint64_t x) { return {Lo, x}; }
    bool operator==(const V& o) const { return t == o.t && v == o.v; }
    std::optional<uint64_t> max() const { return (t == K || t == Le) ? std::optional<uint64_t>(v) : std::nullopt; } // a bound on all 64 bits
    std::optional<uint64_t> lo() const { // a bound on the low 32 bits
        switch (t) {
        case K: return v & W;
        case Le: return std::min(v, W);
        case Lo: return v;
        default: return std::nullopt;
        }
    }
    V meet(const V& o) const {
        if (*this == o) return *this;
        if (max() && o.max()) return le(std::max(*max(), *o.max()));
        if (lo() && o.lo()) return lo_(std::max(*lo(), *o.lo()));
        return top();
    }
    V cap(uint64_t n) const { // all 64 bits at most n
        if (t == K) return *this;
        if (t == Le) return le(std::min(v, n));
        return le(n);
    }
    V cap32(uint64_t n) const { // the low 32 bits at most n
        if (t == K) return *this;
        if (t == Le && v <= W) return le(std::min(v, n));
        return lo_(std::min(lo().value_or(n), n));
    }
    V w() const { // as the zero-extended result of a 32-bit operation
        if (t == K) return k(v & W);
        return le(lo().value_or(W));
    }
};

using Cmp = std::optional<std::tuple<uint32_t, uint64_t, bool>>;

// registers x0-x30 and the last `cmp xN, #imm` (unsigned; register, immediate, 64-bit) while xN is unchanged
struct St {
    std::array<V, 31> r{};
    Cmp cmp;
    bool operator==(const St& o) const { return r == o.r && cmp == o.cmp; }
};

uint32_t rd(uint32_t w) { return w & 31; }
uint32_t rn(uint32_t w) { return (w >> 5) & 31; }
uint32_t rm(uint32_t w) { return (w >> 16) & 31; }
bool writes(const std::string& s, uint32_t r) {
    return s.find("c->x[" + std::to_string(r) + "] = ") != std::string::npos || s.find("c->x[" + std::to_string(r) + "] +=") != std::string::npos;
}
bool sets_flags(const std::string& s) {
    for (const char* f : {"adds32", "adds64", "logic32", "logic64", "fcmp", "set_nzcv"}) if (s.find(f) != std::string::npos) return true;
    return false;
}
int64_t pcrel(uint32_t w) { return sext((int64_t)((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)), 21); }
bool is_call(uint32_t w) { return (w & 0xfc000000) == 0x94000000 || (w & 0xfffffc1f) == 0xd63f0000 || (w & 0xffe0001f) == 0xd4000001; }
bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }
// b, br, ret, brk, and anything else that never goes on to the next instruction
bool ends(uint32_t w, const std::string& s) {
    return (w & 0xfc000000) == 0x14000000 || (w & 0xfffffc1f) == 0xd61f0000 || (w & 0xfffffc1f) == 0xd65f0000 || (w & 0xffe0001f) == 0xd4200000 ||
           starts(s, "return;") || starts(s, "goto ");
}

using Idx = std::function<std::optional<size_t>(int64_t)>;
using Gotos = std::vector<std::pair<size_t, size_t>>;
using Known = std::unordered_map<size_t, std::vector<int64_t>>;

// the state after statement `s` (word w at pc)
St step(const St& s, uint32_t w, int64_t pc, const std::string& text, bool plain) {
    St o = s;
    if (!plain || text.find("guest_unimpl") != std::string::npos) return St{};
    if (is_call(w)) {
        for (int r = 0; r < 19; r++) o.r[r] = V::top();
        o.r[30] = V::top();
        o.cmp = std::nullopt;
        return o;
    }
    bool sf = (w >> 31) != 0;
    auto wide = [&](const V& v) { return sf ? v : v.w(); };
    std::optional<std::pair<uint32_t, V>> set;
    if ((w & 0x9f000000) == 0x10000000 && rd(w) != 31) set = {{rd(w), V::k((uint64_t)(pc + pcrel(w)))}};
    else if ((w & 0x9f000000) == 0x90000000 && rd(w) != 31) set = {{rd(w), V::k((uint64_t)((pc & ~(int64_t)0xfff) + (pcrel(w) << 12)))}};
    else if ((w & 0xff800000) == 0x91000000 && rd(w) != 31 && rn(w) != 31) {
        uint64_t imm = (uint64_t)((w >> 10) & 0xfff) << ((w & (1u << 22)) ? 12 : 0);
        const V& b = s.r[rn(w)];
        set = {{rd(w), b.t == V::K ? V::k(b.v + imm) : V::top()}};
    } else if ((w & 0x7f800000) == 0x12000000 && rd(w) != 31 && (sf || ((w >> 22) & 1) == 0)) { // and (immediate)
        auto bm = decode_bitmasks_opt((w >> 22) & 1, (w >> 10) & 0x3f, (w >> 16) & 0x3f, sf ? 64 : 32);
        uint64_t m = bm ? bm->first : UINT64_MAX;
        V v;
        if (rn(w) == 31) v = V::k(0);
        else {
            const V& x = s.r[rn(w)];
            if (x.t == V::K) v = V::k(x.v & m);
            else if (m <= W) v = V::le(std::min(m, x.lo().value_or(m)));
            else v = x.cap(m);
        }
        set = {{rd(w), wide(v)}};
    } else if ((w & 0x7fe0ffe0) == 0x2a0003e0 && rd(w) != 31) { // mov (orr with the zero register)
        V v = rm(w) == 31 ? V::k(0) : s.r[rm(w)];
        set = {{rd(w), wide(v)}};
    }
    if (set) {
        o.r[set->first] = set->second;
        if (o.cmp && std::get<0>(*o.cmp) == set->first) o.cmp = std::nullopt;
        return o;
    }
    for (uint32_t r = 0; r < 31; r++) {
        if (writes(text, r)) {
            // what a write of 32 bits or a narrow load leaves in the upper bits
            std::string k = "c->x[" + std::to_string(r) + "] = ";
            size_t at = text.find(k);
            std::string tail = at == std::string::npos ? "" : text.substr(at + k.size());
            if (starts(tail, "(uint32_t)(") || starts(tail, "(uint64_t)(rd32(")) o.r[r] = V::le(W);
            else if (starts(tail, "(uint64_t)(rd16(")) o.r[r] = V::le(0xffff);
            else if (starts(tail, "(uint64_t)(rd8(")) o.r[r] = V::le(0xff);
            else o.r[r] = V::top();
            if (o.cmp && std::get<0>(*o.cmp) == r) o.cmp = std::nullopt;
        }
    }
    if ((w & 0x7f80001f) == 0x7100001f && rn(w) != 31) {
        uint64_t imm = (uint64_t)((w >> 10) & 0xfff) << ((w & (1u << 22)) ? 12 : 0);
        o.cmp = std::make_tuple(rn(w), imm, sf);
    } else if (sets_flags(text)) o.cmp = std::nullopt;
    return o;
}

// the state before every statement (None: not reached)
std::vector<std::optional<St>> flow(const Image& im, const Lines& lines, const std::unordered_set<int64_t>& edited, const Gotos& gotos,
                                    const std::vector<size_t>& unknown, const Known& known, const Idx& idx) {
    size_t n = lines.size();
    std::vector<std::vector<size_t>> out(n);
    for (auto& [a, b] : gotos) out[a].push_back(b);
    for (auto& [i, ts] : known) for (int64_t a : ts) if (auto j = idx(a)) out[i].push_back(*j);
    std::vector<std::optional<St>> st(n);
    std::vector<size_t> work;
    auto put = [&](size_t j, const St& s) {
        St m = s;
        if (st[j]) {
            m.cmp = st[j]->cmp == s.cmp ? st[j]->cmp : Cmp{};
            for (size_t k = 0; k < 31; k++) m.r[k] = st[j]->r[k].meet(s.r[k]);
        }
        if (!st[j] || !(*st[j] == m)) { st[j] = m; work.push_back(j); }
    };
    for (size_t u : unknown) put(u, St{});
    while (!work.empty()) {
        size_t i = work.back();
        work.pop_back();
        St s = *st[i];
        int64_t pc = lines[i].first;
        const std::string& text = lines[i].second;
        uint32_t w = im.word(pc);
        bool plain = !edited.count(pc);
        St after = step(s, w, pc, text, plain);
        // a b.cond after a cmp bounds its register on one of its edges
        bool bcond = plain && (w & 0xff000010) == 0x54000000;
        auto refine = [&](const St& s0, bool taken) {
            St r = s0;
            if (bcond && r.cmp) {
                auto [reg, imm, sf] = *r.cmp;
                std::optional<uint64_t> bound;
                uint32_t c = w & 0xf;
                if ((c == 9 && taken) || (c == 0 && taken) || (c == 8 && !taken) || (c == 1 && !taken)) bound = imm;
                else if ((c == 3 && taken) || (c == 2 && !taken)) { if (imm >= 1) bound = imm - 1; }
                if (bound) {
                    const V v = r.r[reg];
                    r.r[reg] = sf ? v.cap(*bound) : v.cap32(*bound);
                }
            }
            return r;
        };
        for (size_t j : out[i]) put(j, refine(after, true));
        if (i + 1 < n && !ends(w, text)) put(i + 1, refine(after, false));
    }
    return st;
}

// one site's targets, from the states before its statements
std::optional<std::vector<int64_t>> site(const Image& im, const Lines& lines, const std::vector<std::optional<St>>& st, const std::unordered_set<int64_t>& edited,
                                         const Gotos& gotos, const std::vector<size_t>& unknown, const Known& known, const Idx& idx, size_t br) {
    auto w = [&](size_t j) { return im.word(lines[j].first); };
    uint32_t wbr = w(br);
    uint32_t tr = rn(wbr);
    if (wbr != (0xd61f0000u | tr << 5) || tr == 31) return std::nullopt;
    // the straight run the load, the add and the br are in: no label is jumped to inside it
    auto jumped = [&](size_t j) {
        if (std::find(unknown.begin(), unknown.end(), j) != unknown.end()) return true;
        for (auto& g : gotos) if (g.second == j) return true;
        for (auto& [k, v] : known) for (int64_t a : v) if (idx(a) == j) return true;
        return false;
    };
    auto def = [&](uint32_t r, size_t before) -> std::optional<size_t> {
        size_t j = before;
        while (j > 0 && !jumped(j)) {
            j--;
            if (is_call(w(j)) || ends(w(j), lines[j].second)) return std::nullopt;
            if (writes(lines[j].second, r)) return j;
        }
        return std::nullopt;
    };
    auto ja = def(tr, br);
    if (!ja) return std::nullopt;
    uint32_t wa = w(*ja);
    // (base register, entry register, extend: 0 = as is, 1 = uxtw, 2 = sxtw, shift)
    struct Form { uint32_t rb, re; int ext; uint32_t shift; };
    std::vector<Form> forms;
    if ((wa & 0xffe00000) == 0x8b000000 && rd(wa) == tr) {
        uint32_t s = (wa >> 10) & 0x3f;
        forms.push_back({rn(wa), rm(wa), 0, s});
        if (s == 0) forms.push_back({rm(wa), rn(wa), 0, 0});
    } else if ((wa & 0xffe00000) == 0x8b200000 && rd(wa) == tr) {
        uint32_t opt = (wa >> 13) & 7, s = (wa >> 10) & 7;
        int ext;
        switch (opt) {
        case 2: ext = 1; break;
        case 6: ext = 2; break;
        case 3: case 7: ext = 0; break;
        default: return std::nullopt;
        }
        forms.push_back({rn(wa), rm(wa), ext, s});
    }
    for (auto& f : forms) {
        if (f.rb == 31 || f.re == 31 || f.rb == f.re) continue;
        auto jl = def(f.re, *ja);
        if (!jl) continue;
        if (edited.count(lines[br].first) || edited.count(lines[*ja].first) || edited.count(lines[*jl].first)) continue;
        uint32_t wl = w(*jl);
        // LDR (register offset), integer: size 0-2, opc 1 (zero-extend) / 2 (sign-extend to 64) / 3 (to 32)
        uint32_t size = wl >> 30, opc = (wl >> 22) & 3;
        if ((wl & 0x3f200c00) != 0x38200800 || rd(wl) != f.re || size > 2 || opc == 0 || (size == 2 && opc == 3)) continue;
        uint32_t ra = rn(wl), ri = rm(wl), lopt = (wl >> 13) & 7;
        bool scaled = ((wl >> 12) & 1) != 0;
        if (!(lopt == 2 || lopt == 3 || lopt == 6 || lopt == 7) || (size > 0 && !scaled) || ra == 31 || ri == 31 || ra == f.re) continue;
        if (!st[*jl] || !st[*ja]) continue;
        const V& vt = st[*jl]->r[ra];
        const V& vb = st[*ja]->r[f.rb];
        if (vt.t != V::K || vb.t != V::K) continue;
        uint64_t table_u = vt.v, base = vb.v;
        // the index: its 64 bits, or (uxtw / sxtw) its low 32
        const V& iv = st[*jl]->r[ri];
        auto bound = (lopt & 1) == 0 ? iv.lo() : iv.max();
        if (!bound) continue;
        if (*bound >= MAX_ENTRIES) continue;
        int64_t table = (int64_t)table_u, n = (int64_t)1 << size;
        int64_t len = ((int64_t)*bound + 1) * n;
        auto off = im.read_only(table, len);
        if (!off) continue;
        bool patched = false;
        for (auto& p : im.patches) if (p.first + 4 > table && p.first < table + len) { patched = true; break; }
        if (patched) continue;
        std::vector<int64_t> out;
        for (size_t k = 0; k <= *bound; k++) {
            size_t o = *off + k * (size_t)n;
            uint64_t raw;
            switch (size) {
            case 0: raw = im.img.at(o); break;
            case 1: raw = (uint64_t)im.img.at(o) | (uint64_t)im.img.at(o + 1) << 8; break;
            default: raw = u32_at(im.img, o);
            }
            uint32_t bits_ = 8u << size;
            uint64_t sx = (uint64_t)(((int64_t)(raw << (64 - bits_))) >> (64 - bits_));
            uint64_t v;
            switch (opc) {
            case 1: v = raw; break;
            case 2: v = sx; break;
            default: v = (uint64_t)(uint32_t)sx;
            }
            if (f.ext == 1) v = (uint64_t)(uint32_t)v;
            else if (f.ext == 2) v = (uint64_t)(int64_t)(int32_t)(uint32_t)v;
            out.push_back((int64_t)(base + (v << f.shift)));
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
    return std::nullopt;
}

} // namespace

} // namespace hl::lifter::jumptable

namespace hl::lifter {

std::optional<size_t> Image::read_only(int64_t addr, int64_t len) const {
    if (img.size() < 0x40 || len <= 0) return std::nullopt;
    uint64_t phoff = u64_at(img, 0x20);
    size_t phnum = u16_at(img, 0x38);
    for (size_t i = 0; i < phnum; i++) {
        size_t p = (size_t)phoff + i * 0x38;
        if (p + 0x38 > img.size() || u32_at(img, p) != 1 || (u32_at(img, p + 4) & 2) != 0) continue;
        int64_t off = (int64_t)u64_at(img, p + 8), va = (int64_t)u64_at(img, p + 16), fsz = (int64_t)u64_at(img, p + 32);
        int64_t lo = base + va;
        if (lo <= addr && addr + len <= lo + fsz) {
            size_t o = (size_t)(off + addr - lo);
            if (o + (size_t)len <= img.size()) return o;
            return std::nullopt;
        }
    }
    return std::nullopt;
}

} // namespace hl::lifter

namespace hl::lifter::jumptable {

Tables decode(const Image& im, int64_t entry, const Lines& lines, const std::unordered_set<int64_t>& edited, const std::vector<int64_t>& pads) {
    std::vector<size_t> sites;
    for (size_t i = 0; i < lines.size(); i++) if (starts(lines[i].second, "{ jt = ")) sites.push_back(i);
    Tables t;
    t.sites = sites.size();
    if (sites.empty() || !on()) return t;
    for (size_t i = 0; i < lines.size(); i++) if (lines[i].first != entry + 4 * (int64_t)i) return t;
    size_t n = lines.size();
    Idx idx = [&](int64_t a) -> std::optional<size_t> {
        if (a >= entry && a < entry + 4 * (int64_t)n && (a & 3) == 0) return (size_t)((a - entry) / 4);
        return std::nullopt;
    };
    // the gotos of every statement: (from, to)
    Gotos gotos;
    for (size_t i = 0; i < n; i++) {
        const std::string& s = lines[i].second;
        size_t pos = 0;
        while ((pos = s.find("goto L_", pos)) != std::string::npos) {
            pos += 7;
            size_t len = 0;
            while (pos + len < s.size() && std::isxdigit((unsigned char)s[pos + len])) len++;
            if (len > 0 && len <= 16) {
                int64_t a = (int64_t)std::stoull(s.substr(pos, len), nullptr, 16);
                if (auto j = idx(a)) gotos.emplace_back(i, *j);
            }
        }
    }
    std::vector<size_t> unknown{0};
    for (int64_t p : pads) if (auto j = idx(p)) unknown.push_back(*j);
    Known known;
    for (int round = 0; round < 8; round++) {
        auto st = flow(im, lines, edited, gotos, unknown, known, idx);
        Known now;
        // a site no path reaches yet (only through a table not decoded yet) waits for the next round
        size_t decoded = 0;
        bool failed = false;
        for (size_t i : sites) {
            if (!st[i]) decoded++;
            else if (auto v = site(im, lines, st, edited, gotos, unknown, known, idx, i)) { decoded++; now[i] = *v; }
            else failed = true;
        }
        t.decoded = decoded;
        if (failed) return t;
        if (now == known) {
            int64_t end = entry + 4 * (int64_t)n;
            std::set<int64_t> targets;
            for (auto& [i, v] : known) for (int64_t a : v) if (entry <= a && a < end && (a & 3) == 0) targets.insert(a);
            t.targets = std::move(targets);
            return t;
        }
        known = std::move(now);
    }
    t.decoded = 0;
    return t;
}

} // namespace hl::lifter::jumptable
