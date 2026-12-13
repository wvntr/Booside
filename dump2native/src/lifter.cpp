#include "lifter.h"
#include "game.h"
#include "py.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>

namespace hl::lifter {
using std::format;
using u128 = unsigned __int128;

// ---------------------------------------------------------------- image
// Original .text size from section headers (SHT_PROGBITS + SHF_EXECINSTR at vaddr 0), before any code-cave extension
// of PT_LOAD[0]. Falls back to `text_size` when the ELF has no section headers or no matching section.
static int64_t orig_text_size_of(const Bytes& img, int64_t text_size) {
    if (img.size() < 0x40) return text_size;
    uint64_t shoff = u64_at(img, 0x28);
    size_t shentsize = u16_at(img, 0x3a), shnum = u16_at(img, 0x3c);
    if (shoff == 0 || shentsize < 64 || shnum == 0) return text_size;
    for (size_t i = 0; i < shnum; i++) {
        u128 pp = (u128)shoff + (u128)i * shentsize;
        if (pp > SIZE_MAX) break;
        size_t p = (size_t)pp;
        if (p + 64 > img.size()) break;
        uint32_t sh_type = u32_at(img, p + 4);
        uint64_t sh_flags = u64_at(img, p + 8), sh_addr = u64_at(img, p + 16);
        int64_t sh_size = (int64_t)u64_at(img, p + 32);
        if (sh_type == 1 && (sh_flags & 4) != 0 && sh_addr == 0 && sh_size > 0 && sh_size <= text_size) return sh_size;
    }
    return text_size;
}

std::pair<int64_t, std::unordered_map<int64_t, uint64_t>> layout(const Bytes& img) {
    size_t phoff = u64_at(img, 0x20), phnum = u16_at(img, 0x38);
    std::optional<int64_t> text;
    std::optional<size_t> dyn_off;
    for (size_t i = 0; i < phnum; i++) {
        size_t p = phoff + i * 0x38;
        uint32_t t = u32_at(img, p);
        uint64_t off = u64_at(img, p + 8), fsz = u64_at(img, p + 32);
        if (t == 1 && !text) text = (int64_t)fsz;
        else if (t == 2) dyn_off = off;
    }
    std::unordered_map<int64_t, uint64_t> tags;
    if (!dyn_off) throw Error("ELF without DYNAMIC");
    size_t d = *dyn_off;
    for (;;) {
        int64_t tag = i64_at(img, d);
        uint64_t val = u64_at(img, d + 8);
        if (tag == 0) return {text.value_or(0), tags};
        tags.emplace(tag, val); // the first value of each tag
        d += 16;
    }
}

Image Image::main(Bytes img) {
    auto [text_size, dt] = layout(img);
    Image im;
    auto g = [&](int64_t t) { auto it = dt.find(t); return it == dt.end() ? (int64_t)0 : (int64_t)it->second; };
    im.base = 0x7100000000;
    im.file_off = 0x1000;
    im.text_size = text_size;
    im.orig_text_size = orig_text_size_of(img, text_size);
    im.rela = g(7); im.relasz = g(8); im.jmprel = g(23); im.pltrelsz = g(2); im.symtab = g(6); im.strtab = g(5);
    im.game = game::is_game(img);
    im.img = std::move(img);
    return im;
}

uint32_t Image::word(int64_t addr) const {
    if (!patches.empty()) {
        auto it = patches.find(addr);
        if (it != patches.end()) return it->second;
    }
    return u32_at(img, file_off + (size_t)(addr - base));
}

uint32_t Image::raw_word(int64_t addr) const { return u32_at(img, file_off + (size_t)(addr - base)); }

Image::Sym Image::sym(int64_t i) const {
    size_t o = file_off + (size_t)(symtab + i * 24);
    return {u32_at(img, o), img.at(o + 4), u16_at(img, o + 6), u64_at(img, o + 8)};
}

std::string Image::sym_name(uint32_t name_off) const { return cstr(img, file_off + (size_t)strtab + name_off); }

std::vector<int64_t> Image::compute_starts() const {
    std::unordered_set<int64_t> starts;
    size_t fo = file_off;
    // Scan only original .text (never inline literal pools inside a code cave); target checks still allow the cave.
    size_t n = (size_t)(orig_text_size / 4);
    auto text = [&](size_t i) { return u32_at(img, fo + 4 * i); };
    for (size_t i = 0; i < n; i++) {
        uint32_t w = text(i);
        if ((w & 0xfc000000) == 0x94000000) starts.insert(base + (int64_t)i * 4 + sext((int64_t)(w & 0x3ffffff), 26) * 4);
    }
    for (int64_t i = 0; i < relasz / 24; i++) {
        size_t o = fo + (size_t)(rela + i * 24);
        uint64_t info = u64_at(img, o + 8);
        int64_t addend = i64_at(img, o + 16);
        if (info == 0x403 && 0 <= addend && addend < text_size && addend % 4 == 0) starts.insert(base + addend);
    }
    // [witchtime] a jump-table base reaches a `br` within 24 instructions: not a function entry
    auto table_base = [&](size_t i, uint32_t r) -> bool {
        for (size_t k = i + 1; k < std::min(i + 25, n); k++) {
            uint32_t w = text(k);
            if (w == (0xd61f0000u | (r << 5))) return true;
            if ((w & 0xff000000) == 0x8b000000 && (w & 31) == r && ((w >> 5) & 31) == r) continue;
            if (((w >> 25) & 7) == 7 || ((((w >> 25) & 5) == 4) && ((w >> 26) & 1) != 0)) continue;
            if ((w & 31) == r || (w & 0x7c000000) == 0x14000000 || (w & 0xff000010) == 0x54000000 || (w & 0xfffffc1f) == 0xd65f0000) return false;
        }
        return false;
    };
    std::unordered_map<uint32_t, std::pair<size_t, int64_t>> page;
    for (size_t i = 0; i < n; i++) {
        uint32_t w = text(i);
        if ((w & 0x9f000000) == 0x90000000) {
            int64_t imm = sext((int64_t)((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)), 21);
            page[w & 31] = {i, (((int64_t)i * 4) & ~(int64_t)0xfff) + (imm << 12)};
        } else if ((w & 0xffc00000) == 0x91000000) {
            auto it = page.find((w >> 5) & 31);
            if (it != page.end()) {
                auto [hi, hp] = it->second;
                if (i - hi <= 8) {
                    int64_t target = hp + (int64_t)((w >> 10) & 0xfff);
                    if (0 <= target && target < text_size && target % 4 == 0 && !table_base(i, w & 31)) starts.insert(base + target);
                }
            }
        } else if ((w & 0x9f000000) == 0x10000000) {
            int64_t imm = sext((int64_t)((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)), 21);
            int64_t target = (int64_t)i * 4 + imm;
            if (0 <= target && target < text_size && target % 4 == 0 && !table_base(i, w & 31)) starts.insert(base + target);
        }
    }
    for (int64_t i = 0; i < (strtab - symtab) / 24; i++) {
        Sym s = sym(i);
        if (s.shndx != 0 && (s.info & 0xf) == 2 && s.value % 4 == 0) starts.insert(base + (int64_t)s.value);
    }
    std::vector<int64_t> v;
    for (int64_t a : starts) if (base <= a && a < text_end()) v.push_back(a);
    std::sort(v.begin(), v.end());
    return v;
}

int64_t extent(const std::vector<int64_t>& starts, int64_t entry, int64_t text_end) {
    size_t i = std::partition_point(starts.begin(), starts.end(), [&](int64_t s) { return s <= entry; }) - starts.begin();
    return i < starts.size() && starts[i] < text_end ? starts[i] : text_end;
}

// ---------------------------------------------------------------- PLT
std::optional<std::string> Plt::symbol(const Image& im, int64_t target) {
    if (auto it = cache_.find(target); it != cache_.end()) return it->second;
    std::optional<std::string> name;
    if (target + 16 <= im.text_end()) {
        uint32_t w0 = im.word(target), w1 = im.word(target + 4), w3 = im.word(target + 12);
        if ((w0 & 0x9f00001f) == 0x90000010 && (w1 & 0xffc003ff) == 0xf9400211 && w3 == 0xd61f0220) {
            if (!loaded_) {
                loaded_ = true;
                for (int64_t i = 0; i < im.pltrelsz / 24; i++) {
                    size_t o = im.file_off + (size_t)(im.jmprel + i * 24);
                    int64_t off = (int64_t)u64_at(im.img, o);
                    uint64_t info = u64_at(im.img, o + 8);
                    int64_t si = (int64_t)(info >> 32);
                    auto s = im.sym(si);
                    int64_t slot = off < im.base ? im.base + off : off;
                    syms_[slot] = im.sym_name(s.name_off);
                    info_[slot] = {si, s.shndx, s.value};
                }
            }
            int64_t page = (target & ~(int64_t)0xfff) + (sext((int64_t)((bits(w0, 23, 5) << 2) | bits(w0, 30, 29)), 21) << 12);
            int64_t slot = page + (int64_t)bits(w1, 21, 10) * 8;
            auto it = syms_.find(slot);
            if (it != syms_.end()) { name = it->second; slot_[target] = slot; }
        }
    }
    cache_[target] = name;
    return name;
}

std::optional<Plt::Entry> Plt::entry(const Image& im, int64_t target) {
    if (!symbol(im, target)) return std::nullopt;
    return info_.at(slot_.at(target));
}

// ---------------------------------------------------------------- operands
namespace {

[[noreturn]] void un(const std::string& s) { throw Unimpl{s}; }

std::string x_(uint32_t n) { return n == 31 ? "0ULL" : format("c->x[{}]", n); }
std::string xs_(uint32_t n) { return format("c->x[{}]", n); }
std::string wr_(uint32_t n) { return n == 31 ? "0U" : format("(uint32_t)c->x[{}]", n); }
std::string ws_(uint32_t n) { return format("(uint32_t)c->x[{}]", n); }
std::string r_(uint32_t n, bool sf) { return sf ? x_(n) : wr_(n); }
std::string r_sp(uint32_t n, bool sf) { return sf ? xs_(n) : ws_(n); }
const char* t_(bool sf) { return sf ? "uint64_t" : "uint32_t"; }
uint32_t sz_(bool sf) { return sf ? 64 : 32; }
std::string set_sp(uint32_t n, bool sf, const std::string& expr, bool sp) {
    if (n == 31 && !sp) return format("(void)({});", expr);
    return format("c->x[{}] = ({})({});", n, t_(sf), expr);
}
std::string set_(uint32_t n, bool sf, const std::string& expr) { return set_sp(n, sf, expr, false); }

uint32_t bit_length(uint64_t v) { uint32_t n = 0; while (v) { n++; v >>= 1; } return n; }

std::pair<uint64_t, uint64_t> decode_bitmasks(uint32_t n, uint32_t imms, uint32_t immr, uint32_t datasize) {
    uint64_t v = ((uint64_t)n << 6) | (uint64_t)(~imms & 0x3f);
    int length = (int)bit_length(v) - 1;
    if (length < 1) un("bitmask");
    u128 levels = ((u128)1 << length) - 1;
    u128 s = (u128)imms & levels, r = (u128)immr & levels;
    unsigned esize = 1u << length;
    u128 d = (s - r) & levels;
    u128 welem = ((u128)1 << (unsigned)(s + 1)) - 1;
    u128 telem = ((u128)1 << (unsigned)(d + 1)) - 1;
    u128 emask = ((u128)1 << esize) - 1;
    welem = ((welem >> (unsigned)r) | (welem << (esize - (unsigned)r))) & emask;
    u128 wmask = 0, tmask = 0;
    for (unsigned i = 0; i < datasize; i += esize) { wmask |= welem << i; tmask |= telem << i; }
    u128 dm = ((u128)1 << datasize) - 1;
    return {(uint64_t)(wmask & dm), (uint64_t)(tmask & dm)};
}

std::string shifted(const std::string& expr, uint32_t kind, uint32_t amount, bool sf) {
    if (amount == 0) return expr;
    switch (kind) {
    case 0: return format("({} << {})", expr, amount);
    case 1: return format("({} >> {})", expr, amount);
    case 2: return format("({})(({}){} >> {})", t_(sf), sf ? "int64_t" : "int32_t", expr, amount);
    default: return format("ror{}({}, {})", sz_(sf), expr, amount);
    }
}

std::string extended(uint32_t n, uint32_t option, uint32_t shift) {
    static const char* cast[] = {"(uint64_t)(uint8_t)", "(uint64_t)(uint16_t)", "(uint64_t)(uint32_t)", "(uint64_t)",
                                 "(uint64_t)(int64_t)(int8_t)", "(uint64_t)(int64_t)(int16_t)", "(uint64_t)(int64_t)(int32_t)", "(uint64_t)"};
    std::string e = format("({}{})", cast[option], x_(n));
    return shift != 0 ? format("({} << {})", e, shift) : e;
}

bool b_(uint32_t v) { return v != 0; }

// The FMOV / FCONST immediate as a double: sign * (16 + m) / 16 * 2^(e - 3).
double vfp_imm(uint32_t imm8) {
    double sign = (imm8 & 0x80) ? -1.0 : 1.0;
    int exp = (int)(((imm8 >> 4) & 7) ^ 4);
    return sign * (double)(16 + (imm8 & 0xf)) / 16.0 * std::ldexp(1.0, exp - 3);
}

const char* sign_ch(const char* s, uint32_t i) { (void)s; (void)i; return ""; }

} // namespace

// ---------------------------------------------------------------- lifter
bool local_flags() {
    static const bool on = [] { const char* v = std::getenv("DUMP2NATIVE_NZCV_LOCAL"); return !v || std::string(v) != "0"; }();
    return on;
}

std::string Fn::f(const std::string& name) const { return fl ? name + "_f(&fl" : name + "(c"; }
const char* Fn::carry() const { return fl ? "fl.C" : "c->C"; }
const char* Fn::out() const { return fl ? "fl_out(c, &fl); " : ""; }
const char* Fn::back() const { return fl ? " fl_in(c, &fl);" : ""; }

std::string Fn::jump(CallEnv& env, int64_t target) {
    if (entry <= target && target < end) return format("goto L_{};", hx(target));
    std::string o = out();
    std::string c = env.call(target);
    return format("{{ {}{} return; }}", o, c);
}

std::string Fn::lift(CallEnv& env, uint32_t w, int64_t pc) {
    uint32_t op0 = bits(w, 28, 25);
    switch (op0) {
    case 8: case 9: return dp_imm(w, pc);
    case 10: case 11: return branch(env, w, pc);
    case 4: case 6: case 12: case 14: return loadstore(w, pc);
    case 5: case 13: return dp_reg(w);
    case 7: case 15: return fpsimd(w);
    default: un(format("class{}", op0));
    }
}

// ---- data processing, immediate
std::string Fn::dp_imm(uint32_t w, int64_t pc) {
    bool sf = b_(bits(w, 31, 31));
    uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5), g = bits(w, 25, 23);
    switch (g) {
    case 0: case 1: {
        int64_t imm = sext((int64_t)((bits(w, 23, 5) << 2) | bits(w, 30, 29)), 21);
        int64_t val = sf ? (pc & ~(int64_t)0xfff) + (imm << 12) : pc + imm;
        return set_(rd, true, format("0x{:x}ULL", (uint64_t)val));
    }
    case 2: {
        uint64_t imm = (uint64_t)bits(w, 21, 10) << (b_(bits(w, 22, 22)) ? 12 : 0);
        uint32_t sub = bits(w, 30, 30), s = bits(w, 29, 29);
        std::string a = r_sp(rn, sf);
        if (s != 0) {
            std::string bb = sub != 0 ? format("~({}){}ULL", t_(sf), imm) : format("{}ULL", imm);
            return set_(rd, sf, format("{}, {}, {}, {})", f(format("adds{}", sz_(sf))), a, bb, sub));
        }
        return set_sp(rd, sf, format("{} {} {}ULL", a, sub != 0 ? "-" : "+", imm), true);
    }
    case 4: {
        uint32_t opc = bits(w, 30, 29);
        auto [wmask, tm] = decode_bitmasks(bits(w, 22, 22), bits(w, 15, 10), bits(w, 21, 16), sz_(sf));
        (void)tm;
        std::string a = r_(rn, sf);
        std::string e = format("{} {} 0x{:x}ULL", a, "&|^&"[opc], wmask);
        if (opc == 3) return set_(rd, sf, format("{}, {})", f(format("logic{}", sz_(sf))), e));
        return set_sp(rd, sf, e, true);
    }
    case 5: {
        uint32_t opc = bits(w, 30, 29), hw = bits(w, 22, 21) * 16;
        uint64_t imm = bits(w, 20, 5);
        switch (opc) {
        case 0: return set_(rd, sf, format("~(0x{:x}ULL)", imm << hw));
        case 2: return set_(rd, sf, format("0x{:x}ULL", imm << hw));
        case 3: return set_(rd, sf, format("({} & ~0x{:x}ULL) | 0x{:x}ULL", r_(rd, sf), (uint64_t)0xffff << hw, imm << hw));
        default: un("movwide");
        }
    }
    case 6: {
        uint32_t opc = bits(w, 30, 29), n = bits(w, 22, 22), immr = bits(w, 21, 16), imms = bits(w, 15, 10);
        uint32_t size = sz_(sf);
        auto [wmask, tmask] = decode_bitmasks(n, imms, immr, size);
        if (opc == 3) un("bitfield3");
        std::string dst = opc == 1 ? r_(rd, sf) : "0";
        std::string top = opc == 1 ? dst : opc == 0 ? format("((s >> {}) & 1 ? ~({})0 : 0)", imms, t_(sf)) : "0";
        return format("{{ {} s = {}; {} bot = ({} & ~0x{:x}ULL) | (ror{}(s, {}) & 0x{:x}ULL); {} top = {}; {} }}", t_(sf), r_(rn, sf), t_(sf), dst, wmask, size, immr,
                      wmask, t_(sf), top, set_(rd, sf, format("(top & ~0x{:x}ULL) | (bot & 0x{:x}ULL)", tmask, tmask)));
    }
    case 7: {
        uint32_t rm = bits(w, 20, 16), lsb = bits(w, 15, 10), size = sz_(sf);
        if (lsb == 0) return set_(rd, sf, r_(rm, sf));
        return set_(rd, sf, format("({} >> {}) | ({} << {})", r_(rm, sf), lsb, r_(rn, sf), (int64_t)size - (int64_t)lsb));
    }
    default: un(format("dpimm{}", g));
    }
}

// ---- branches and system
std::string Fn::branch(CallEnv& env, uint32_t w, int64_t pc) {
    if (bits(w, 30, 26) == 5) {
        int64_t target = pc + sext((int64_t)bits(w, 25, 0), 26) * 4;
        if (b_(bits(w, 31, 31))) {
            std::string o = out(), c = env.call(target);
            return format("c->x[30] = 0x{}ULL; {}{}{}", hx(pc + 4), o, c, back());
        }
        return jump(env, target);
    }
    if (bits(w, 31, 24) == 0x54) {
        int64_t target = pc + sext((int64_t)bits(w, 23, 5), 19) * 4;
        std::string fc = f("cond"), j = jump(env, target);
        return format("if ({}, {})) {}", fc, bits(w, 3, 0), j);
    }
    if (bits(w, 30, 25) == 0x1a) {
        int64_t target = pc + sext((int64_t)bits(w, 23, 5), 19) * 4;
        std::string j = jump(env, target);
        return format("if ({} {} 0) {}", r_(bits(w, 4, 0), b_(bits(w, 31, 31))), b_(bits(w, 24, 24)) ? "!=" : "==", j);
    }
    if (bits(w, 30, 25) == 0x1b) {
        uint32_t bit = (bits(w, 31, 31) << 5) | bits(w, 23, 19);
        int64_t target = pc + sext((int64_t)bits(w, 18, 5), 14) * 4;
        std::string j = jump(env, target);
        return format("if ((({} >> {}) & 1) {} 0) {}", x_(bits(w, 4, 0)), bit, b_(bits(w, 24, 24)) ? "!=" : "==", j);
    }
    if (bits(w, 31, 25) == 0x6b) {
        uint32_t opc = bits(w, 24, 21), rn = bits(w, 9, 5);
        switch (opc) {
        case 2: return fl ? "{ fl_out(c, &fl); return; }" : "return;";
        case 1: return format("{{ uint64_t t = {}; c->x[30] = 0x{}ULL; {}call_indirect(c, t);{} }}", x_(rn), hx(pc + 4), out(), back());
        case 0: has_br = true; return format("{{ jt = {}; goto L_dispatch; }}", x_(rn));
        default: un(format("br{}", opc));
        }
    }
    if ((w & 0xfffff01f) == 0xd503201f) return ";";
    if ((w & 0xffe0001f) == 0xd4000001) return format("{}guest_svc(c, 0x{:x});{}", out(), bits(w, 20, 5), back());
    if ((w & 0xffe0001f) == 0xd4200000) return format("guest_trap(\"brk\", 0x{}ULL);", hx(pc));
    uint32_t m = w & 0xffffffe0;
    if (m == 0xd53bd040 || m == 0xd53bd060) return set_(bits(w, 4, 0), true, "c->tpidr");
    if (m == 0xd51bd040) return format("c->tpidr = {};", x_(bits(w, 4, 0)));
    if (m == 0xd53b00e0) return set_(bits(w, 4, 0), true, "0x10ULL");
    // FPCR: only FZ (bit 24, flush to zero) is kept, on the host's MXCSR (runtime.h). Havok needs it: without it
    // the length of a denormal vector comes out infinite (frsqrte, then the estimate squared overflows).
    if (m == 0xd53b4400) return set_(bits(w, 4, 0), true, "guest_fpcr()");
    if (m == 0xd53b4420) return set_(bits(w, 4, 0), true, "0ULL");
    if (m == 0xd51b4400) return format("guest_set_fpcr({});", x_(bits(w, 4, 0)));
    if (m == 0xd51b4420) return ";";
    uint32_t m2 = w & 0xfffff0ff;
    if (m2 == 0xd50330bf || m2 == 0xd503309f) return "host_dmb();"; // dmb / dsb (runtime.h: nothing on an x86-64 host)
    if (m2 == 0xd503305f || m2 == 0xd50330df) return ";";          // clrex / isb
    un("system");
}

// ---- loads and stores
// Single-register addressing: (pre, address, post).
Fn::Addr Fn::addr_mode(uint32_t w, uint32_t scale) const {
    uint32_t rn = bits(w, 9, 5);
    std::string base = xs_(rn);
    if (b_(bits(w, 24, 24))) return {"", format("{} + {}ULL", base, (uint64_t)bits(w, 21, 10) << scale), ""};
    if (bits(w, 21, 21) == 0) {
        int64_t imm = sext((int64_t)bits(w, 20, 12), 9);
        uint32_t mode = bits(w, 11, 10);
        switch (mode) {
        case 0: return {"", format("{} + (uint64_t){}LL", base, imm), ""};
        case 1: return {"", base, format("{} += (uint64_t){}LL;", base, imm)};
        case 3: return {format("{} += (uint64_t){}LL;", base, imm), base, ""};
        default: un("ldst-unpriv");
        }
    }
    if (bits(w, 11, 10) == 2) {
        uint32_t option = bits(w, 15, 13), s = bits(w, 12, 12), rm = bits(w, 20, 16);
        if (!(option == 2 || option == 3 || option == 6 || option == 7)) un("ldst-ext");
        return {"", format("{} + {}", base, extended(rm, option, s != 0 ? scale : 0)), ""};
    }
    un("ldst-atomic");
}

std::string Fn::loadstore(uint32_t w, int64_t pc) {
    bool v = b_(bits(w, 26, 26));
    uint32_t g = bits(w, 29, 27), rt = bits(w, 4, 0), rn = bits(w, 9, 5);
    if (g == 5) { // pairs
        uint32_t opc = bits(w, 31, 30), mode = bits(w, 24, 23);
        bool load = b_(bits(w, 22, 22));
        uint32_t rt2 = bits(w, 14, 10);
        int64_t size;
        if (v) size = (int64_t)4 << opc;
        else {
            if (opc == 3 || (opc == 1 && !load)) un("pair");
            size = opc == 2 ? 8 : 4;
        }
        int64_t imm = sext((int64_t)bits(w, 21, 15), 7) * size;
        std::string base = xs_(rn);
        std::string pre = mode == 3 ? format("{} += (uint64_t){}LL;", base, imm) : "";
        std::string post = mode == 1 ? format("{} += (uint64_t){}LL;", base, imm) : "";
        int64_t off = (mode == 2 || mode == 0) ? imm : 0;
        std::string body = format("uint64_t a = {} + (uint64_t){}LL; ", base, off);
        if (v) {
            if (load) body += format("V128 t1 = rdv(a, {}), t2 = rdv(a + {}, {}); c->v[{}] = t1; c->v[{}] = t2;", size, size, size, rt, rt2);
            else body += format("wrv(a, &c->v[{}], {}); wrv(a + {}, &c->v[{}], {});", rt, size, size, rt2, size);
        } else if (load) {
            std::string rdn = format("rd{}", size * 8);
            if (opc == 1) body += "uint64_t t1 = (uint64_t)(int64_t)(int32_t)rd32(a), t2 = (uint64_t)(int64_t)(int32_t)rd32(a + 4); ";
            else body += format("uint64_t t1 = {}(a), t2 = {}(a + {}); ", rdn, rdn, size);
            body += format("{} {}", set_(rt, true, "t1"), set_(rt2, true, "t2"));
        } else body += format("wr{}(a, {}); wr{}(a + {}, {});", size * 8, r_(rt, size == 8), size * 8, size, r_(rt2, size == 8));
        return format("{{ {} {} {} }}", pre, body, post);
    }
    if (g == 7) { // single register
        uint32_t size = bits(w, 31, 30), opc = bits(w, 23, 22);
        if (v) {
            uint32_t nbytes = (opc & 2) ? 16 : 1u << size;
            if ((opc & 2) && size != 0) un("ldst-v");
            uint32_t scale = (opc & 2) ? 4 : size;
            Addr am = addr_mode(w, scale);
            std::string body = (opc & 1) ? format("c->v[{}] = rdv(a, {});", rt, nbytes) : format("wrv(a, &c->v[{}], {});", rt, nbytes);
            return format("{{ {} uint64_t a = {}; {} {} }}", am.pre, am.addr, body, am.post);
        }
        if (size == 3 && opc == 2) return ";";
        Addr am = addr_mode(w, size);
        uint32_t nb = 8u << size;
        std::string body;
        switch (opc) {
        case 0: body = format("wr{}(a, {});", nb, r_(rt, size == 3)); break;
        case 1: body = set_(rt, true, format("rd{}(a)", nb)); break;
        default: body = set_(rt, opc == 2, format("(int64_t)(int{}_t)rd{}(a)", nb, nb));
        }
        return format("{{ {} uint64_t a = {}; {} {} }}", am.pre, am.addr, body, am.post);
    }
    if (g == 3 && bits(w, 24, 24) == 0) { // literal
        uint32_t opc = bits(w, 31, 30);
        std::string a = format("0x{}ULL", hx(pc + sext((int64_t)bits(w, 23, 5), 19) * 4));
        if (v) return format("c->v[{}] = rdv({}, {});", rt, a, 4u << opc);
        if (opc == 3) return ";";
        std::string e = opc == 0 ? format("rd32({})", a) : opc == 1 ? format("rd64({})", a) : format("(int64_t)(int32_t)rd32({})", a);
        return set_(rt, true, e);
    }
    if (bits(w, 29, 24) == 8 && !v) { // exclusive / ordered
        uint32_t size = bits(w, 31, 30), o2 = bits(w, 23, 23), o1 = bits(w, 21, 21), rs = bits(w, 20, 16);
        bool load = b_(bits(w, 22, 22));
        uint32_t nb = 8u << size;
        if (o1 != 0) {
            // [Recomps#1] ldxp / ldaxp / stxp / stlxp (see rt_ext.h)
            if (o2 != 0 || size < 2) un("excl-pair");
            uint32_t rt2 = bits(w, 14, 10);
            if (size == 3) {
                if (load)
                    return format("{{ uint64_t a = {}; c->ex_addr = a; c->ex_val = rd64(a); c->ex_val2 = rd64(a + 8);{} uint64_t t1 = c->ex_val, t2 = c->ex_val2; {} {} }}",
                                  xs_(rn), bits(w, 15, 15) != 0 ? " host_dmb();" : "", set_(rt, true, "t1"), set_(rt2, true, "t2"));
                return set_(rs, false, format("stx128(c, {}, {}, {})", xs_(rn), r_(rt, true), r_(rt2, true)));
            }
            if (load)
                return format("{{ uint64_t a = {}; c->ex_addr = a; c->ex_val = rd64(a); uint64_t t = c->ex_val;{} {} {} }}", xs_(rn),
                              bits(w, 15, 15) != 0 ? " host_dmb();" : "", set_(rt, true, "(uint32_t)t"), set_(rt2, true, "t >> 32"));
            return set_(rs, false, format("stx64(c, {}, (uint64_t)(uint32_t){} | ((uint64_t)(uint32_t){} << 32))", xs_(rn), r_(rt, false), r_(rt2, false)));
        }
        if (o2 != 0) { // ldar / stlr: acquire / release (runtime.h rda / wrl)
            if (load) return set_(rt, true, format("rda{}({})", nb, xs_(rn)));
            return format("wrl{}({}, {});", nb, xs_(rn), r_(rt, size == 3));
        }
        if (load)
            return format("{{ uint64_t a = {}; c->ex_addr = a; c->ex_val = {}{}(a); {} }}", xs_(rn), bits(w, 15, 15) != 0 ? "rda" : "rd", nb, set_(rt, true, "c->ex_val")); // ldaxr: an acquire load
        return set_(rs, false, format("stx{}(c, {}, {})", nb, xs_(rn), r_(rt, size == 3)));
    }
    if (bits(w, 31, 31) == 0 && (bits(w, 29, 24) == 0x0c || bits(w, 29, 24) == 0x0d)) { // AdvSIMD structure load/store
        uint32_t q = bits(w, 30, 30), rm = bits(w, 20, 16), size = bits(w, 11, 10);
        bool post = b_(bits(w, 23, 23)), load = b_(bits(w, 22, 22));
        std::string body;
        uint32_t total;
        if (bits(w, 24, 24) == 0) {
            uint32_t opcode = bits(w, 15, 12), nb = q != 0 ? 16 : 8;
            int nreg = opcode == 7 ? 1 : opcode == 10 ? 2 : opcode == 6 ? 3 : opcode == 2 ? 4 : 0;
            if (nreg) {
                if (load) {
                    std::string a, c;
                    for (int i = 0; i < nreg; i++) { a += (i ? " " : "") + format("V128 t{} = rdv(a + {}, {});", i, i * nb, nb); c += (i ? " " : "") + format("c->v[{}] = t{};", (rt + i) & 31, i); }
                    body = a + " " + c;
                } else {
                    for (int i = 0; i < nreg; i++) body += (i ? " " : "") + format("wrv(a + {}, &c->v[{}], {});", i * nb, (rt + i) & 31, nb);
                }
                total = nb * nreg;
            } else {
                uint32_t nstruct = opcode == 8 ? 2 : opcode == 4 ? 3 : opcode == 0 ? 4 : 0;
                if (!nstruct) un("ldN");
                if (size == 3 && q == 0) un("ldN");
                body = format("{}(c, a, {}, {}, {}, {});", load ? "v_ldn" : "v_stn", rt, nstruct, size, q);
                total = nb * nstruct;
            }
        } else {
            uint32_t opcode = bits(w, 15, 13), s_bit = bits(w, 12, 12);
            // [witchtime] LD2..LD4 / ST2..ST4 of one lane and LD2R..LD4R: selem = (opcode<0>:R) + 1 registers
            uint32_t selem = (((opcode & 1) << 1) | bits(w, 21, 21)) + 1;
            if ((opcode == 6 || opcode == 7) && load) {
                for (uint32_t k = 0; k < selem; k++)
                    body += (k ? " " : "") + format("v_dup(&c->v[{}], rd{}(a + {}), {}, {});", (rt + k) & 31, 8u << size, k << size, size, (q != 0 ? 16u : 8u) >> size);
                total = selem << size;
            } else {
                opcode &= 6;
                uint32_t es, idx;
                if (opcode == 0) { es = 0; idx = (q << 3) | (s_bit << 2) | size; }
                else if (opcode == 2) { es = 1; idx = (q << 2) | (s_bit << 1) | (size >> 1); }
                else if (opcode == 4 && size == 0) { es = 2; idx = (q << 1) | s_bit; }
                else if (opcode == 4 && size == 1) { es = 3; idx = q; }
                else un("ldN");
                for (uint32_t k = 0; k < selem; k++) {
                    std::string part = load ? format("vset(&c->v[{}], {}, {}, rd{}(a + {}));", (rt + k) & 31, es, idx, 8u << es, k << es)
                                            : format("wr{}(a + {}, vget(&c->v[{}], {}, {}));", 8u << es, k << es, (rt + k) & 31, es, idx);
                    body += (k ? " " : "") + part;
                }
                total = selem << es;
            }
        }
        std::string wb = post ? format("{} += {};", xs_(rn), rm == 31 ? format("{}ULL", total) : x_(rm)) : "";
        return format("{{ uint64_t a = {}; {} {} }}", xs_(rn), body, wb);
    }
    un(format("ldst{}", g));
}

// ---- data processing, register
std::string Fn::dp_reg(uint32_t w) {
    bool sf = b_(bits(w, 31, 31));
    uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5), rm = bits(w, 20, 16), size = sz_(sf);
    if (bits(w, 28, 28) == 0) {
        if (bits(w, 24, 24) == 0) { // logical, shifted register
            uint32_t opc = bits(w, 30, 29), n = bits(w, 21, 21);
            std::string bb = shifted(r_(rm, sf), bits(w, 23, 22), bits(w, 15, 10), sf);
            if (n != 0) bb = "~" + bb;
            std::string e = format("{} {} {}", r_(rn, sf), "&|^&"[opc], bb);
            if (opc == 3) return set_(rd, sf, format("{}, {})", f(format("logic{}", size)), e));
            return set_(rd, sf, e);
        }
        uint32_t sub = bits(w, 30, 30), s = bits(w, 29, 29);
        std::string bb, a;
        bool sp;
        if (bits(w, 21, 21) == 0) {
            bb = shifted(r_(rm, sf), bits(w, 23, 22), bits(w, 15, 10), sf);
            a = r_(rn, sf);
            sp = false;
        } else {
            bb = format("({}){}", t_(sf), extended(rm, bits(w, 15, 13), bits(w, 12, 10)));
            a = r_sp(rn, sf);
            sp = true;
        }
        if (s != 0) {
            std::string arg = sub != 0 ? format("~({})", bb) : bb;
            return set_(rd, sf, format("{}, {}, {}, {})", f(format("adds{}", size)), a, arg, sub));
        }
        return set_sp(rd, sf, format("{} {} {}", a, sub != 0 ? "-" : "+", bb), sp);
    }
    uint32_t g = bits(w, 24, 21);
    if (b_(bits(w, 24, 24))) { // three-source
        uint32_t op31 = bits(w, 23, 21), o0 = bits(w, 15, 15), ra = bits(w, 14, 10);
        const char* sign = o0 != 0 ? "-" : "+";
        switch (op31) {
        case 0: return set_(rd, sf, format("{} {} {} * {}", r_(ra, sf), sign, r_(rn, sf), r_(rm, sf)));
        case 1: return set_(rd, true, format("{} {} (uint64_t)((int64_t)(int32_t){} * (int64_t)(int32_t){})", x_(ra), sign, wr_(rn), wr_(rm)));
        case 5: return set_(rd, true, format("{} {} (uint64_t){} * (uint64_t){}", x_(ra), sign, wr_(rn), wr_(rm)));
        case 2: return set_(rd, true, format("smulh({}, {})", x_(rn), x_(rm)));
        case 6: return set_(rd, true, format("umulh({}, {})", x_(rn), x_(rm)));
        default: un("mul3");
        }
    }
    if (g == 0 && bits(w, 15, 10) == 0) { // adc / sbc
        uint32_t sub = bits(w, 30, 30), s = bits(w, 29, 29);
        std::string bb = sub != 0 ? "~" + r_(rm, sf) : r_(rm, sf);
        if (s != 0) return set_(rd, sf, format("{}, {}, {}, {})", f(format("adds{}", size)), r_(rn, sf), bb, carry()));
        return set_(rd, sf, format("{} + {} + {}", r_(rn, sf), bb, carry()));
    }
    if (g == 2) { // ccmn / ccmp
        uint32_t sub = bits(w, 30, 30), cc = bits(w, 15, 12), nzcv = bits(w, 3, 0);
        std::string bb = b_(bits(w, 11, 11)) ? format("{}ULL", rm) : r_(rm, sf);
        bb = sub != 0 ? format("~({}){}", t_(sf), bb) : format("({}){}", t_(sf), bb);
        return format("if ({}, {})) (void){}, {}, {}, {}); else {}, {});", f("cond"), cc, f(format("adds{}", size)), r_(rn, sf), bb, sub, f("set_nzcv"), nzcv);
    }
    if (g == 4) { // csel family
        uint32_t op = bits(w, 30, 30), o2 = bits(w, 10, 10), cc = bits(w, 15, 12);
        std::string bb = r_(rm, sf), alt;
        switch (op * 2 + o2) {
        case 0: alt = bb; break;
        case 1: alt = format("{} + 1", bb); break;
        case 2: alt = format("~{}", bb); break;
        default: alt = format("({})0 - {}", t_(sf), bb);
        }
        return set_(rd, sf, format("{}, {}) ? {} : {}", f("cond"), cc, r_(rn, sf), alt));
    }
    if (g == 6) {
        uint32_t opcode = bits(w, 15, 10);
        if (bits(w, 30, 30) == 0) { // two-source
            std::string a = r_(rn, sf), bb = r_(rm, sf);
            if (opcode == 2) return set_(rd, sf, format("{} ? {} / {} : 0", bb, a, bb));
            if (opcode == 3) return set_(rd, sf, format("sdiv{}({}, {})", size, a, bb));
            if (opcode >= 8 && opcode <= 11) {
                std::string amt = format("({} & {})", bb, size - 1);
                switch (opcode) {
                case 8: return set_(rd, sf, format("{} << {}", a, amt));
                case 9: return set_(rd, sf, format("{} >> {}", a, amt));
                case 10: return set_(rd, sf, format("({}){} >> {}", sf ? "int64_t" : "int32_t", a, amt));
                default: return set_(rd, sf, format("ror{}({}, {})", size, a, amt));
                }
            }
            un("dp2");
        }
        std::string a = r_(rn, sf);
        switch (opcode) {
        case 0: return set_(rd, sf, format("rbit{}({})", size, a));
        case 1: return set_(rd, sf, format("rev16_{}({})", size, a));
        case 2: return set_(rd, sf, sf ? format("rev32_64({})", a) : format("bswap32({})", a));
        case 3: if (sf) return set_(rd, sf, format("bswap64({})", a)); un("dp1");
        case 4: return set_(rd, sf, format("clz{}({})", size, a));
        case 5: return set_(rd, sf, format("cls{}({})", size, a));
        default: un("dp1");
        }
    }
    un(format("dpreg{}", g));
}

// ---- scalar floating point (advanced SIMD in simd())
std::string Fn::fpsimd(uint32_t w) {
    uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5), rm = bits(w, 20, 16);
    if (bits(w, 30, 24) == 0x1e && bits(w, 21, 21) == 0) {
        // fixed-point <-> fp: the value is scaled by 2^fbits
        bool sf = b_(bits(w, 31, 31));
        uint32_t ty = bits(w, 23, 22), rmode = bits(w, 20, 19), opcode = bits(w, 18, 16);
        int fbits = 64 - (int)bits(w, 15, 10);
        if (ty > 1 || fbits < 1 || fbits > (sf ? 64 : 32)) un("fp16");
        const char* fld = ty != 0 ? "df[0]" : "f[0]";
        const char* ft = ty != 0 ? "double" : "float";
        if (rmode == 0 && (opcode == 2 || opcode == 3)) {
            std::string src = r_(rn, sf);
            if (opcode == 2) src = format("({}){}", sf ? "int64_t" : "int32_t", src);
            return format("{{ {} t = ({}){} * ({}){}; vzero(&c->v[{}]); c->v[{}].{} = t; }}", ft, ft, src, ft, py_repr(std::ldexp(1.0, -fbits)), rd, rd, fld);
        }
        if (rmode == 3 && (opcode == 0 || opcode == 1))
            return set_(rd, sf, format("f2{}{}(trunc((double)c->v[{}].{} * {}))", opcode != 0 ? "u" : "s", sz_(sf), rn, fld, py_repr(std::ldexp(1.0, fbits))));
        un("fcvt");
    }
    if ((bits(w, 31, 24) == 0x1e && bits(w, 21, 21) == 1) || (bits(w, 30, 24) == 0x1e && bits(w, 21, 21) == 1 && bits(w, 15, 10) == 0)) {
        uint32_t ty = bits(w, 23, 22);
        if (bits(w, 15, 10) == 0) { // int <-> fp
            bool sf = b_(bits(w, 31, 31));
            uint32_t rmode = bits(w, 20, 19), opcode = bits(w, 18, 16);
            if (ty == 2 && rmode == 1 && (opcode == 6 || opcode == 7)) {
                if (opcode == 6) return set_(rd, true, format("c->v[{}].d[1]", rn));
                return format("c->v[{}].d[1] = {};", rd, x_(rn));
            }
            if (ty > 1) un("fp16");
            const char* fld = ty != 0 ? "df[0]" : "f[0]";
            const char* ft = ty != 0 ? "double" : "float";
            if (rmode == 0 && (opcode == 2 || opcode == 3)) {
                std::string src = r_(rn, sf);
                if (opcode == 2) src = format("({}){}", sf ? "int64_t" : "int32_t", src);
                return format("{{ {} t = ({}){}; vzero(&c->v[{}]); c->v[{}].{} = t; }}", ft, ft, src, rd, rd, fld);
            }
            if (rmode == 0 && opcode == 6) return set_(rd, sf, format("c->v[{}].{}", rn, sf ? "d[0]" : "w[0]"));
            if (rmode == 0 && opcode == 7) return format("{{ uint64_t t = {}; vzero(&c->v[{}]); c->v[{}].{} = t; }}", r_(rn, sf), rd, rd, sf ? "d[0]" : "w[0]");
            const char* rnd = nullptr;
            if ((rmode == 3 && opcode <= 1)) rnd = "trunc";
            else if (rmode == 0 && opcode <= 1) rnd = "rint";
            else if (rmode == 1 && opcode <= 1) rnd = "ceil";
            else if (rmode == 2 && opcode <= 1) rnd = "floor";
            else if (rmode == 0 && (opcode == 4 || opcode == 5)) rnd = "round";
            else un("fcvt");
            uint32_t uns = opcode & 1;
            return set_(rd, sf, format("f2{}{}({}((double)c->v[{}].{}))", uns != 0 ? "u" : "s", sz_(sf), rnd, rn, fld));
        }
        if (bits(w, 31, 24) == 0x1e && bits(w, 14, 10) == 0x10 && (ty == 0 || ty == 1 || ty == 3)) { // FCVT to or from half precision
            uint32_t op = bits(w, 20, 15);
            if (ty != 3 && op == 7)
                return format("{{ uint16_t t = {}(c->v[{}].{}); vzero(&c->v[{}]); c->v[{}].h[0] = t; }}", ty != 0 ? "f64_to_half" : "f32_to_half", rn, ty != 0 ? "df[0]" : "f[0]", rd, rd);
            if (ty == 3 && (op == 4 || op == 5)) {
                const char* tf = op == 5 ? "df[0]" : "f[0]";
                const char* tt = op == 5 ? "double" : "float";
                const char* fname = op == 5 ? "half_to_f64" : "half_to_f32";
                return format("{{ {} t = {}(c->v[{}].h[0]); vzero(&c->v[{}]); c->v[{}].{} = t; }}", tt, fname, rn, rd, rd, tf);
            }
        }
        if (bits(w, 31, 24) != 0x1e || ty > 1) un("fp16");
        const char* fld = ty != 0 ? "df[0]" : "f[0]";
        const char* ft = ty != 0 ? "double" : "float";
        const char* sfx = ty != 0 ? "" : "f";
        int nb = ty != 0 ? 64 : 32;
        auto setf = [&](const std::string& expr) { return format("{{ {} t = fnan{}({}); vzero(&c->v[{}]); c->v[{}].{} = t; }}", ft, nb, expr, rd, rd, fld); };
        std::string a = format("c->v[{}].{}", rn, fld), bb = format("c->v[{}].{}", rm, fld);
        if (bits(w, 11, 10) == 2) {
            uint32_t op = bits(w, 15, 12);
            if (op < 4) return setf(format("{} {} {}", a, "*/+-"[op], bb));
            if (op >= 4 && op <= 7) return format("{{ {} t = fp_maxmin{}({}, {}, {}, {}); vzero(&c->v[{}]); c->v[{}].{} = t; }}", ft, nb, a, bb, op & 1, (op >> 1) & 1, rd, rd, fld);
            if (op == 8) return setf(format("-({} * {})", a, bb));
            un("fp2");
        }
        if (bits(w, 14, 10) == 0x10) {
            uint32_t op = bits(w, 20, 15);
            switch (op) {
            case 0: return setf(a);
            case 1: return setf(format("fabs{}({})", sfx, a));
            case 2: return setf(format("-{}", a));
            case 3: return setf(format("sqrt{}({})", sfx, a));
            case 4: case 5: {
                const char* tf = op == 5 ? "df[0]" : "f[0]";
                const char* tt = op == 5 ? "double" : "float";
                return format("{{ {} t = ({}){}; vzero(&c->v[{}]); c->v[{}].{} = t; }}", tt, tt, a, rd, rd, tf);
            }
            default: break;
            }
            const char* rnd;
            switch (op) {
            case 8: rnd = "rint"; break;
            case 9: rnd = "ceil"; break;
            case 10: rnd = "floor"; break;
            case 11: rnd = "trunc"; break;
            case 12: rnd = "round"; break;
            case 14: rnd = "rint"; break;
            case 15: rnd = "rint"; break;
            default: un("fp1");
            }
            return setf(format("{}{}({})", rnd, sfx, a));
        }
        if (bits(w, 13, 10) == 8) {
            std::string b2 = b_(bits(w, 3, 3)) ? "0" : bb;
            return format("{}, (double){}, (double){});", f("fcmp"), a, b2);
        }
        if (bits(w, 12, 10) == 4) {
            uint32_t imm8 = bits(w, 20, 13);
            return setf(format("({}){}", ft, py_repr(vfp_imm(imm8))));
        }
        if (bits(w, 11, 10) == 1)
            return format("if ({}, {})) {}, (double){}, (double){}); else {}, {});", f("cond"), bits(w, 15, 12), f("fcmp"), a, bb, f("set_nzcv"), bits(w, 3, 0));
        if (bits(w, 11, 10) == 3) return setf(format("{}, {}) ? {} : {}", f("cond"), bits(w, 15, 12), a, bb));
        un("fp");
    }
    if (bits(w, 31, 24) == 0x1f) { // fmadd family
        uint32_t ty = bits(w, 23, 22);
        if (ty > 1) un("fp16");
        const char* fld = ty != 0 ? "df[0]" : "f[0]";
        const char* ft = ty != 0 ? "double" : "float";
        std::string a = format("c->v[{}].{}", rn, fld), bb = format("c->v[{}].{}", rm, fld), ra = format("c->v[{}].{}", bits(w, 14, 10), fld);
        uint32_t o1 = bits(w, 21, 21), o0 = bits(w, 15, 15);
        const char* fma = ty != 0 ? "fma" : "fmaf";
        std::string expr;
        switch (o1 * 2 + o0) {
        case 0: expr = format("{}({}, {}, {})", fma, a, bb, ra); break;
        case 1: expr = format("{}(-{}, {}, {})", fma, a, bb, ra); break;
        case 2: expr = format("{}(-{}, {}, -{})", fma, a, bb, ra); break;
        default: expr = format("{}({}, {}, -{})", fma, a, bb, ra);
        }
        return format("{{ {} t = fnan{}({}); vzero(&c->v[{}]); c->v[{}].{} = t; }}", ft, ty != 0 ? 64 : 32, expr, rd, rd, fld);
    }
    return simd(w);
}

std::string Fn::simd(uint32_t w) {
    uint32_t rd = bits(w, 4, 0), rn = bits(w, 9, 5), rm = bits(w, 20, 16);
    if ((w & 0x9ff80c00) == 0x0f000400) { // movi / mvni / orr-imm (modified immediate)
        uint32_t q = bits(w, 30, 30), op = bits(w, 29, 29), cmode = bits(w, 15, 12);
        uint32_t imm8 = (bits(w, 18, 16) << 5) | bits(w, 9, 5);
        uint64_t val;
        if (cmode == 15) {
            double v = vfp_imm(imm8);
            if (op == 1) { std::memcpy(&val, &v, 8); }
            else { float fv = (float)v; uint32_t bitsv; std::memcpy(&bitsv, &fv, 4); val = (uint64_t)bitsv * 0x100000001ull; }
        } else if (cmode == 14 && op == 1) {
            val = 0;
            for (int i = 0; i < 8; i++) if (imm8 & (1u << i)) val += (uint64_t)0xff << (8 * i);
        } else if (cmode == 14) val = (uint64_t)imm8 * 0x0101010101010101ull;
        else if (cmode == 0 || cmode == 2 || cmode == 4 || cmode == 6 || cmode == 12 || cmode == 13) {
            uint64_t v32 = cmode < 12 ? (uint64_t)imm8 << (8 * (cmode >> 1)) : cmode == 12 ? ((uint64_t)imm8 << 8) | 0xff : ((uint64_t)imm8 << 16) | 0xffff;
            if (op != 0) v32 ^= 0xffffffff;
            val = v32 * 0x100000001ull;
        } else if (cmode == 8 || cmode == 10) {
            uint64_t v16 = (uint64_t)imm8 << (8 * ((cmode >> 1) & 1));
            if (op != 0) v16 ^= 0xffff;
            val = v16 * 0x0001000100010001ull;
        } else if (cmode == 1 || cmode == 3 || cmode == 5 || cmode == 7 || cmode == 9 || cmode == 11) {
            // [witchtime] ORR (op 0) / BIC (op 1), vector immediate
            uint64_t v = cmode < 8 ? (((uint64_t)imm8 << (8 * (cmode >> 1))) & 0xffffffff) * 0x100000001ull : ((uint64_t)imm8 << (8 * ((cmode >> 1) & 1))) * 0x0001000100010001ull;
            const char* opn = op != 0 ? "&= ~" : "|=";
            std::string hi = q != 0 ? format("c->v[{}].d[1] {} 0x{:x}ULL;", rd, opn, v) : format("c->v[{}].d[1] = 0;", rd);
            return format("{{ c->v[{}].d[0] {} 0x{:x}ULL; {} }}", rd, opn, v, hi);
        } else un("simd-imm");
        std::string hi = q != 0 ? format("0x{:x}ULL", val) : "0";
        return format("{{ c->v[{}].d[0] = 0x{:x}ULL; c->v[{}].d[1] = {}; }}", rd, val, rd, hi);
    }
    if ((w & 0xbfe0fc00) == 0x0ea01c00 && rn == rm) { // mov vD.16b, vN.16b (orr)
        uint32_t q = bits(w, 30, 30);
        return format("{{ V128 t = c->v[{}]; {} c->v[{}] = t; }}", rn, q != 0 ? "" : "t.d[1] = 0;", rd);
    }
    const char* bitwise = nullptr;
    switch (w & 0xbfe0fc00) {
    case 0x0e201c00: bitwise = "a & b"; break;
    case 0x2e201c00: bitwise = "a ^ b"; break;
    case 0x0e601c00: bitwise = "a & ~b"; break;
    case 0x0ea01c00: bitwise = "a | b"; break;
    case 0x0ee01c00: bitwise = "a | ~b"; break;
    }
    if (bitwise) { // and / eor / bic / orr / orn
        uint32_t q = bits(w, 30, 30);
        std::string body;
        for (int i = 0; i < (q != 0 ? 2 : 1); i++) body += format("{{ uint64_t a = c->v[{}].d[{}], b = c->v[{}].d[{}]; t.d[{}] = {}; }} ", rn, i, rm, i, i, bitwise);
        return format("{{ V128 t; t.d[1] = 0; {} c->v[{}] = t; }}", body, rd);
    }
    if (b_(bits(w, 31, 31)) || bits(w, 27, 25) != 7) un("simd");
    bool scalar = b_(bits(w, 28, 28));
    uint32_t q = bits(w, 30, 30), u = bits(w, 29, 29);
    if (scalar && q == 0) un("simd");
    uint32_t size = bits(w, 23, 22), szb = bits(w, 22, 22), a = bits(w, 23, 23);
    auto v = [](uint32_t n) { return format("&c->v[{}]", n); };
    auto fcount = [&]() -> uint32_t { return scalar ? 1 : q != 0 ? (szb != 0 ? 2 : 4) : (szb != 0 ? 1 : 2); };
    auto icount = [&](uint32_t es) -> uint32_t { return scalar ? 1 : (q != 0 ? 16u : 8u) >> es; };

    if (bits(w, 27, 24) == 0xe && b_(bits(w, 21, 21))) {
        if (b_(bits(w, 10, 10))) { // three registers, same type
            uint32_t opc = bits(w, 15, 11);
            if (opc >= 0x18) {
                const char* op = nullptr;
                auto is = [&](uint32_t uu, uint32_t aa, uint32_t oo) { return u == uu && a == aa && opc == oo; };
                if (is(0, 0, 0x1a)) op = "F_ADD";
                else if (is(0, 1, 0x1a)) op = "F_SUB";
                else if (is(1, 0, 0x1b)) op = "F_MUL";
                else if (is(1, 0, 0x1f)) op = "F_DIV";
                else if (is(0, 0, 0x19)) op = "F_MLA";
                else if (is(0, 1, 0x19)) op = "F_MLS";
                else if (is(0, 0, 0x1e)) op = "F_MAX";
                else if (is(0, 1, 0x1e)) op = "F_MIN";
                else if (is(0, 0, 0x18)) op = "F_MAXNM";
                else if (is(0, 1, 0x18)) op = "F_MINNM";
                else if (is(1, 0, 0x1a)) op = "F_ADDP";
                else if (is(1, 0, 0x1e)) op = "F_MAXP";
                else if (is(1, 1, 0x1e)) op = "F_MINP";
                else if (is(1, 1, 0x1a)) op = "F_ABD";
                else if (is(0, 0, 0x1c)) op = "F_CMEQ";
                else if (is(1, 0, 0x1c)) op = "F_CMGE";
                else if (is(1, 1, 0x1c)) op = "F_CMGT";
                else if (is(0, 0, 0x1f)) op = "F_RECPS";
                else if (is(0, 1, 0x1f)) op = "F_RSQRTS";
                else un("simd-f3");
                std::string os = op;
                if ((os == "F_ADDP" || os == "F_MAXP" || os == "F_MINP") && scalar) un("simd-f3");
                return format("v_f3v({}, {}, {}, {}, {}, {});", v(rd), v(rn), v(rm), os, szb, fcount());
            }
            if (opc == 3 && u != 0 && size != 0) return format("v_bitsel({}, {}, {}, {}, {});", v(rd), v(rn), v(rm), size, q);
            const char* op = nullptr;
            auto is2 = [&](uint32_t uu, uint32_t oo) { return u == uu && opc == oo; };
            if (is2(0, 0x10)) op = "I_ADD";
            else if (is2(1, 0x10)) op = "I_SUB";
            else if (is2(0, 0x13)) op = "I_MUL";
            else if (is2(1, 0x11)) op = "I_CMEQ";
            else if (is2(0, 0x11)) op = "I_CMTST";
            else if (is2(0, 0x06)) op = "I_CMGT";
            else if (is2(1, 0x06)) op = "I_CMHI";
            else if (is2(0, 0x07)) op = "I_CMGE";
            else if (is2(1, 0x07)) op = "I_CMHS";
            if (!op) {
                // [witchtime] rt_ext.h v_i3x: min/max, shifts by register, saturating add/sub, mla/mls
                const char* x = nullptr;
                if (is2(0, 0x0c)) x = "X_SMAX";
                else if (is2(1, 0x0c)) x = "X_UMAX";
                else if (is2(0, 0x0d)) x = "X_SMIN";
                else if (is2(1, 0x0d)) x = "X_UMIN";
                else if (is2(0, 0x08)) x = "X_SSHL";
                else if (is2(1, 0x08)) x = "X_USHL";
                else if (is2(0, 0x0a)) x = "X_SRSHL";
                else if (is2(1, 0x0a)) x = "X_URSHL";
                else if (is2(0, 0x09)) x = "X_SQSHL";
                else if (is2(1, 0x09)) x = "X_UQSHL";
                else if (is2(0, 0x01)) x = "X_SQADD";
                else if (is2(1, 0x01)) x = "X_UQADD";
                else if (is2(0, 0x05)) x = "X_SQSUB";
                else if (is2(1, 0x05)) x = "X_UQSUB";
                else if (is2(0, 0x12)) x = "X_MLA";
                else if (is2(1, 0x12)) x = "X_MLS";
                if (x) return format("v_i3x({}, {}, {}, {}, {}, {});", v(rd), v(rn), v(rm), x, size, icount(size));
                if (is2(0, 0x17) && !scalar) return format("v_addp({}, {}, {}, {}, {});", v(rd), v(rn), v(rm), size, q);
                if ((opc == 0x14 || opc == 0x15) && !scalar && size < 3) return format("v_maxminp({}, {}, {}, {}, {}, {}, {});", v(rd), v(rn), v(rm), size, q, u, opc & 1);
                un("simd-i3");
            }
            return format("v_i3v({}, {}, {}, {}, {}, {});", v(rd), v(rn), v(rm), op, size, icount(size));
        }
        if (bits(w, 20, 17) == 0 && bits(w, 11, 10) == 2) { // two registers, miscellaneous
            uint32_t opc = bits(w, 16, 12);
            auto is3 = [&](uint32_t uu, uint32_t aa, uint32_t oo) { return u == uu && a == aa && opc == oo; };
            const char* op = nullptr;
            if (is3(0, 1, 0x0f)) op = "F1_ABS";
            else if (is3(1, 1, 0x0f)) op = "F1_NEG";
            else if (is3(1, 1, 0x1f)) op = "F1_SQRT";
            else if (is3(1, 1, 0x1d)) op = "F1_RSQRTE";
            else if (is3(0, 1, 0x1d)) op = "F1_RECPE";
            else if (is3(0, 0, 0x1d)) op = "F1_SCVTF";
            else if (is3(1, 0, 0x1d)) op = "F1_UCVTF";
            else if (is3(0, 1, 0x1b)) op = "F1_CVTZS";
            else if (is3(1, 1, 0x1b)) op = "F1_CVTZU";
            else if (is3(0, 1, 0x0d)) op = "F1_CMEQ0";
            else if (is3(0, 1, 0x0c)) op = "F1_CMGT0";
            else if (is3(1, 1, 0x0c)) op = "F1_CMGE0";
            else if (is3(0, 1, 0x0e)) op = "F1_CMLT0";
            else if (is3(1, 1, 0x0d)) op = "F1_CMLE0";
            if (op) return format("v_f1v({}, {}, {}, {}, {});", v(rd), v(rn), op, szb, fcount());
            if (u == 0 && opc == 0x12 && !scalar && size < 3) return format("v_xtn({}, {}, {}, {});", v(rd), v(rn), size, q);
            if (u == 1 && opc == 0x12 && !scalar && size < 3) return format("v_sqxtun({}, {}, {}, {});", v(rd), v(rn), size, q);
            if (opc == 0x14 && !scalar && size < 3) return format("v_qxtn({}, {}, {}, {}, {});", v(rd), v(rn), size, q, u);
            // [witchtime] rt_ext.h: FRINTN/M/P/Z/A (vector), FCVTAS/FCVTAU, {S,U}ADDLP, {S,U}ADALP
            int mode = -1;
            if (is3(0, 0, 0x18)) mode = 0;
            else if (is3(0, 0, 0x19)) mode = 1;
            else if (is3(0, 1, 0x18)) mode = 2;
            else if (is3(0, 1, 0x19)) mode = 3;
            else if (is3(1, 0, 0x18)) mode = 4;
            if (mode >= 0 && !scalar) return format("v_frint({}, {}, {}, {}, {});", v(rd), v(rn), mode, szb, fcount());
            if (a == 0 && opc == 0x1c) return format("v_fcvta({}, {}, {}, {}, {});", v(rd), v(rn), szb, u, fcount());
            if ((opc == 0x02 || opc == 0x06) && !scalar && size < 3) return format("v_addlp({}, {}, {}, {}, {}, {});", v(rd), v(rn), size, u, q, (uint32_t)(opc == 0x06));
            auto is4 = [&](uint32_t uu, uint32_t oo) { return u == uu && opc == oo; };
            const char* o1 = nullptr;
            if (is4(1, 0x05)) o1 = "I1_NOT";
            else if (is4(0, 0x05)) o1 = "I1_CNT";
            else if (is4(1, 0x0b)) o1 = "I1_NEG";
            else if (is4(0, 0x0b)) o1 = "I1_ABS";
            else if (is4(0, 0x09)) o1 = "I1_CMEQ0";
            else if (is4(0, 0x00)) o1 = "I1_REV64";
            else if (is4(0, 0x08)) o1 = "I1_CMGT0";
            else if (is4(1, 0x08)) o1 = "I1_CMGE0";
            else if (is4(1, 0x09)) o1 = "I1_CMLE0";
            else if (is4(0, 0x0a)) o1 = "I1_CMLT0";
            else if (is4(1, 0x04)) o1 = "I1_CLZ";
            else un("simd-misc");
            std::string os = o1;
            if ((os == "I1_NOT" || os == "I1_CNT") && size != 0) un("simd-misc");
            return format("v_i1v({}, {}, {}, {}, {});", v(rd), v(rn), os, size, icount(size));
        }
        if (scalar && u != 0 && bits(w, 20, 17) == 8 && bits(w, 16, 12) == 0x0d && bits(w, 11, 10) == 2) {
            const char* fld = szb != 0 ? "df" : "f";
            const char* ft = szb != 0 ? "double" : "float";
            return format("{{ {} t = c->v[{}].{}[0] + c->v[{}].{}[1]; vzero({}); c->v[{}].{}[0] = t; }}", ft, rn, fld, rn, fld, v(rd), rd, fld);
        }
        if (bits(w, 11, 10) == 0 && !scalar && size < 3) { // [Recomps#1] three different: {s,u}{mull,mlal,mlsl}{2}
            int op = bits(w, 15, 12) == 0xc ? 0 : bits(w, 15, 12) == 0x8 ? 1 : bits(w, 15, 12) == 0xa ? 2 : -1;
            if (op >= 0) return format("v_long3({}, {}, {}, {}, {}, {}, {});", v(rd), v(rn), v(rm), op, size, u, q);
            if (bits(w, 15, 12) < 4) return format("v_addsubl({}, {}, {}, {}, {}, {}, {});", v(rd), v(rn), v(rm), bits(w, 15, 12), size, u, q);
        }
        if (bits(w, 20, 17) == 8 && bits(w, 11, 10) == 2) { // [witchtime] across lanes, and scalar addp
            uint32_t opc = bits(w, 16, 12);
            if (scalar && u == 0 && opc == 0x1b && size == 3)
                return format("{{ uint64_t t = c->v[{}].d[0] + c->v[{}].d[1]; c->v[{}].d[0] = t; c->v[{}].d[1] = 0; }}", rn, rn, rd, rd);
            int op = -1;
            if (u == 0 && opc == 0x1b) op = 0;
            else if (opc == 0x0a) op = 1;
            else if (opc == 0x1a) op = 2;
            else if (opc == 0x03) op = 3;
            if (op >= 0 && !scalar && size < 3) return format("v_across({}, {}, {}, {}, {}, {});", v(rd), v(rn), op, size, u, icount(size));
        }
        un("simd-e");
    }
    if (bits(w, 27, 24) == 0xe) {
        if (bits(w, 15, 15) == 0 && bits(w, 10, 10) == 1) { // copy: dup / ins / umov / smov
            uint32_t imm5 = bits(w, 20, 16), imm4 = bits(w, 14, 11);
            if ((imm5 & 0xf) == 0) un("simd-copy");
            uint32_t es = 0;
            while (!((imm5 >> es) & 1)) es++;
            uint32_t idx = imm5 >> (es + 1);
            if (scalar) {
                if (u != 0 || imm4 != 0) un("simd-copy");
                return format("{{ uint64_t t = vget({}, {}, {}); vzero({}); vset({}, {}, 0, t); }}", v(rn), es, idx, v(rd), v(rd), es);
            }
            if (u != 0) return format("vset({}, {}, {}, vget({}, {}, {}));", v(rd), es, idx, v(rn), es, imm4 >> es);
            switch (imm4) {
            case 0: return format("v_dup({}, vget({}, {}, {}), {}, {});", v(rd), v(rn), es, idx, es, icount(es));
            case 1: return format("v_dup({}, {}, {}, {});", v(rd), x_(rn), es, icount(es));
            case 3: return format("vset({}, {}, {}, {});", v(rd), es, idx, x_(rn));
            case 7: return set_(rd, true, format("vget({}, {}, {})", v(rn), es, idx));
            case 5: return set_(rd, q != 0, format("vsext(vget({}, {}, {}), {})", v(rn), es, idx, es));
            default: un("simd-copy");
            }
        }
        if (bits(w, 15, 15) == 0 && bits(w, 10, 10) == 0 && !scalar) {
            if (u != 0) return format("v_ext({}, {}, {}, {}, {});", v(rd), v(rn), v(rm), bits(w, 14, 11), q);
            if (bits(w, 11, 10) == 0) return format("v_tbl(c, {}, {}, {}, {}, {}, {});", rd, rn, bits(w, 14, 13) + 1, rm, q, bits(w, 12, 12));
            return format("v_perm({}, {}, {}, {}, {}, {});", v(rd), v(rn), v(rm), bits(w, 14, 12), size, icount(size));
        }
        un("simd-e");
    }
    if (bits(w, 10, 10) == 0) { // by element
        int iop = -1;
        uint32_t o = bits(w, 15, 12);
        if (u == 0 && o == 8) iop = 0;
        else if (u == 1 && o == 0) iop = 1;
        else if (u == 1 && o == 4) iop = 2;
        else if (u == 0 && o == 0xc) iop = 3;
        else if (u == 0 && o == 0xd) iop = 4;
        if (iop >= 0 && (size == 1 || size == 2)) { // [witchtime] rt_ext.h v_ielem
            uint32_t h = bits(w, 11, 11), l = bits(w, 21, 21), m = bits(w, 20, 20);
            uint32_t idx = size == 1 ? (h << 2) | (l << 1) | m : (h << 1) | l;
            uint32_t rm_ = size == 1 ? bits(w, 19, 16) : bits(w, 20, 16);
            return format("v_ielem({}, {}, vget({}, {}, {}), {}, {}, {});", v(rd), v(rn), v(rm_), size, idx, iop, size, icount(size));
        }
        if (o == 0xa && (size == 1 || size == 2) && !scalar) { // {s,u}mull{2} by element (rt_ext.h v_mull_elem)
            uint32_t h = bits(w, 11, 11), l = bits(w, 21, 21), m = bits(w, 20, 20);
            uint32_t idx = size == 1 ? (h << 2) | (l << 1) | m : (h << 1) | l;
            uint32_t rm_ = size == 1 ? bits(w, 19, 16) : bits(w, 20, 16);
            return format("v_mull_elem({}, {}, vget({}, {}, {}), {}, {}, {});", v(rd), v(rn), v(rm_), size, idx, size, u, q);
        }
        const char* op;
        switch (o) {
        case 9: op = "F_MUL"; break;
        case 1: op = "F_MLA"; break;
        case 5: op = "F_MLS"; break;
        default: un("simd-elem");
        }
        if (u != 0 || a == 0) un("simd-elem");
        uint32_t idx = szb != 0 ? bits(w, 11, 11) : (bits(w, 11, 11) << 1) | bits(w, 21, 21);
        uint32_t n = scalar ? 1 : q != 0 ? (szb != 0 ? 2 : 4) : 2;
        return format("v_f3e({}, {}, {}, {}, {}, {}, {});", v(rd), v(rn), v(bits(w, 20, 16)), idx, op, szb, n);
    }
    uint32_t immh = bits(w, 22, 19), opc = bits(w, 15, 11);
    int64_t immhb = (int64_t)bits(w, 22, 16);
    if (immh == 0) un("simd-imm");
    uint32_t es = 0;
    while ((immh >> (es + 1)) != 0) es++; // 31 - leading_zeros
    int64_t left = immhb - ((int64_t)8 << es);
    int64_t right = ((int64_t)16 << es) - immhb;
    if (opc == 0x14 && !scalar && es < 3) return format("v_shll({}, {}, {}, {}, {}, {});", v(rd), v(rn), left, es, u, q);
    if (opc == 0x0a && u == 0) return format("v_shift({}, {}, {}, {}, 0, {});", v(rd), v(rn), left, es, icount(es));
    if (opc == 0) return format("v_shift({}, {}, {}, {}, {}, {});", v(rd), v(rn), right, es, u != 0 ? 2 : 1, icount(es));
    // [Recomps#1] helpers in rt_ext.h
    if (opc == 0x04 && !scalar) return format("v_rshr({}, {}, {}, {}, {}, {});", v(rd), v(rn), right, es, u, icount(es));
    if ((opc == 0x12 || opc == 0x13) && u == 0 && !scalar && es < 3) return format("v_sqshrn({}, {}, {}, {}, {}, {});", v(rd), v(rn), right, es, q, opc & 1);
    if (opc == 0x02) return format("v_sra({}, {}, {}, {}, {}, {});", v(rd), v(rn), right, es, u, icount(es));
    if ((opc == 0x10 || opc == 0x11) && u == 0 && !scalar && es < 3) return format("v_shrn({}, {}, {}, {}, {}, {});", v(rd), v(rn), right, es, q, opc & 1);
    if (opc == 0x1f && !scalar && es >= 2) return format("v_fcvtz_fix({}, {}, {}, {}, {}, {});", v(rd), v(rn), right, (uint32_t)(es == 3), u, icount(es));
    un("simd-shift");
}

std::optional<std::pair<uint64_t, uint64_t>> decode_bitmasks_opt(uint32_t n, uint32_t imms, uint32_t immr, uint32_t datasize) {
    try { return decode_bitmasks(n, imms, immr, datasize); } catch (const Unimpl&) { return std::nullopt; }
}

// ---------------------------------------------------------------- drivers
std::pair<Lines, Bad> lift_pcs(const Image& im, CallEnv& env, Fn& f, const std::vector<int64_t>& pcs, const OnUnimpl& on_unimpl) {
    Lines lines;
    Bad bad;
    lines.reserve(pcs.size());
    for (int64_t pc : pcs) {
        uint32_t w = im.word(pc);
        std::string stmt;
        try { stmt = f.lift(env, w, pc); }
        catch (const Unimpl& e) {
            auto s = on_unimpl(w, e.why);
            if (s) stmt = *s;
            else {
                bad.emplace_back(pc, w, e.why);
                stmt = format("guest_unimpl(0x{}ULL, 0x{:08x}U, \"{}\");", hx(pc), w, e.why);
            }
        }
        lines.emplace_back(pc, std::move(stmt));
    }
    return {std::move(lines), std::move(bad)};
}

std::pair<Lines, Bad> lift_lines(const Image& im, CallEnv& env, Fn& f, const OnUnimpl& on_unimpl) {
    std::vector<int64_t> pcs;
    for (int64_t pc = f.entry; pc < f.end; pc += 4) pcs.push_back(pc);
    return lift_pcs(im, env, f, pcs, on_unimpl);
}

std::pair<std::string, bool> lift_word(uint32_t w, int64_t pc, int64_t entry, int64_t end) {
    struct Plain : CallEnv {
        std::string call(int64_t target) override { return format("f_{}(c);", hx(target)); }
    } plain;
    Fn f(entry, end);
    try {
        std::string s = f.lift(plain, w, pc);
        return {s, f.has_br};
    } catch (const Unimpl& e) { return {"UNIMPL " + e.why, f.has_br}; }
}

} // namespace hl::lifter
