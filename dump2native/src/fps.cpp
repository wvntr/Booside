#include "fps.h"
#include <algorithm>
#include <cstdlib>
#include <format>

namespace hl::lifter::fps {

std::optional<LdSt> ldst(uint32_t w) {
    uint32_t rt = w & 31, rn = (w >> 5) & 31;
    uint32_t size = 1u << (w >> 30);
    bool fp = bits(w, 26, 26) == 1;
    uint32_t opc = bits(w, 23, 22);
    if (bits(w, 29, 27) != 0b111) return std::nullopt;
    bool load;
    if (opc == 0) load = false;
    else if (opc == 1) load = true;
    else return std::nullopt; // sign-extending loads, 128-bit q forms
    if (bits(w, 25, 24) == 0b01) return LdSt{load, fp, size, rt, rn, (int64_t)(bits(w, 21, 10) * size)}; // unsigned offset, scaled
    if (bits(w, 25, 24) == 0b00 && bits(w, 21, 21) == 0 && bits(w, 11, 10) == 0) // unscaled (LDUR / STUR)
        return LdSt{load, fp, size, rt, rn, sext((int64_t)bits(w, 20, 12), 9)};
    return std::nullopt;
}

// ADD / SUB / ADDS / SUBS (immediate, 32-bit, no shift) Wd, Wn, #imm
std::optional<std::tuple<uint32_t, uint32_t, int32_t>> addsub_imm(uint32_t w) {
    int32_t imm = (int32_t)bits(w, 21, 10);
    if ((w & 0x9f800000) != 0x11000000 || bits(w, 22, 22) != 0 || imm == 0 || (w & 31) == 31) return std::nullopt;
    return std::make_tuple(w & 31, (w >> 5) & 31, bits(w, 30, 30) == 1 ? -imm : imm);
}

// ADD / SUB / ADDS / SUBS (shifted register, 32-bit, no shift) Wd, Wn, Wm
std::optional<std::tuple<uint32_t, uint32_t, uint32_t, bool>> addsub_reg(uint32_t w) {
    if ((w & 0x9fe0fc00) != 0x0b000000 || (w & 31) == 31) return std::nullopt;
    return std::make_tuple(w & 31, (w >> 5) & 31, (w >> 16) & 31, bits(w, 30, 30) == 1);
}

// FADD / FSUB Sd, Sn, Sm (single)
std::optional<std::tuple<uint32_t, uint32_t, uint32_t, bool>> faddsub(uint32_t w) {
    switch (w & 0xffe0fc00) {
    case 0x1e202800: return std::make_tuple(w & 31, (w >> 5) & 31, (w >> 16) & 31, false);
    case 0x1e203800: return std::make_tuple(w & 31, (w >> 5) & 31, (w >> 16) & 31, true);
    default: return std::nullopt;
    }
}

// branches, calls, returns, exception generation, system: the end of straight-line code. A conditional branch
// (B.cond, CBZ / CBNZ, TBZ / TBNZ) is not: `if (t > 0) t--` tests before the step (the path that skips it leaves)
bool is_flow(uint32_t w) {
    bool cond = (w & 0xff000010) == 0x54000000 || (w & 0x7e000000) == 0x34000000 || (w & 0x7e000000) == 0x36000000;
    return bits(w, 28, 26) == 0b101 && !cond;
}

// CSEL / CSINC / CSINV / CSNEG (32-bit)
std::optional<std::tuple<uint32_t, uint32_t, uint32_t>> csel(uint32_t w) {
    if ((w & 0xffe00000) == 0x1a800000 || (w & 0xffe00000) == 0x5a800000) return std::make_tuple(w & 31, (w >> 5) & 31, (w >> 16) & 31);
    return std::nullopt;
}

// the target of a conditional branch at pc (B.cond, CBZ / CBNZ, TBZ / TBNZ)
std::optional<int64_t> cond_target(uint32_t w, int64_t pc) {
    if ((w & 0xff000010) == 0x54000000 || (w & 0x7e000000) == 0x34000000) return pc + 4 * sext((int64_t)bits(w, 23, 5), 19);
    if ((w & 0x7e000000) == 0x36000000) return pc + 4 * sext((int64_t)bits(w, 18, 5), 14);
    return std::nullopt;
}

// whether w may write general register r: anything with r in bits 0-4 but a store (conservative: a site is lost, never
// taken wrongly)
bool writes_gpr(uint32_t w, uint32_t r) {
    if ((w & 31) != r || cond_target(w, 0)) return false; // a conditional branch's low bits are its condition or register tested
    if (auto l = ldst(w)) return l->load && !l->fp;
    // a store pair (bit 25 clear: ORR / ADDS shifted register share bits 29-27 and do write)
    return !(bits(w, 29, 27) == 0b101 && bits(w, 25, 25) == 0 && bits(w, 22, 22) == 0);
}

namespace {

// the last instruction in [lo, at) of the straight-line code before at that writes SIMD&FP register r, as far as the
// forms below tell: (pc, word)
std::optional<std::pair<int64_t, uint32_t>> fp_def(const Image& im, int64_t lo, int64_t at, uint32_t r) {
    int64_t pc = at - 4;
    while (pc >= lo) {
        uint32_t w = im.word(pc);
        if (is_flow(w)) return std::nullopt;
        bool fp_dp = (bits(w, 28, 25) & 0b0111) == 0b0111;
        auto l = ldst(w);
        bool fp_ld = l && l->load && l->fp;
        if ((fp_dp || fp_ld) && (w & 31) == r) return std::make_pair(pc, w);
        pc -= 4;
    }
    return std::nullopt;
}

// the sign of the +/-1.0 that w (the last write of a SIMD&FP register before pc) leaves: FMOV Sd, #1.0 / #-1.0, or
// FMOV Sd, Wn with Wn last set by MOV Wn, #0x3f800000 / #0xbf800000
std::optional<int32_t> one(const Image& im, int64_t lo, int64_t pc, uint32_t w) {
    switch (w & 0xffffffe0) {
    case 0x1e2e1000: return 1;
    case 0x1e3e1000: return -1;
    default: break;
    }
    if ((w & 0xfffffc00) != 0x1e270000) return std::nullopt;
    uint32_t n = (w >> 5) & 31;
    int64_t q = pc - 4;
    while (q >= lo) {
        uint32_t v = im.word(q);
        if (is_flow(v)) return std::nullopt;
        if (writes_gpr(v, n)) {
            switch (v & 0xffffffe0) {
            case 0x52a7f000: return 1;
            case 0x52b7f000: return -1;
            default: return std::nullopt;
            }
        }
        q -= 4;
    }
    return std::nullopt;
}

// the register known to hold the base n after w: a `mov xd, xn` (ORR xd, xzr, xn) makes it d, a write ends it
std::optional<uint32_t> step_alias(std::optional<uint32_t> a, uint32_t w, uint32_t n) {
    if ((w & 0xffe0ffe0) == 0xaa0003e0 && ((w >> 16) & 31) == n && (w & 31) != 31) return w & 31;
    if (a && !writes_gpr(w, *a)) return a;
    return std::nullopt;
}

const int64_t WIN = 8 * 4; // at most 8 instructions from the load to the op, and from the op to the store

} // namespace

std::vector<Site> sites(const Image& im, int64_t entry, int64_t end) {
    std::vector<Site> out;
    int64_t pc = entry;
    while (pc < end) {
        uint32_t w = im.word(pc);
        pc += 4;
        auto l = ldst(w);
        if (!l || !l->load) continue;
        bool fp = l->fp;
        uint32_t size = l->size, rt = l->rt, rn = l->rn;
        int64_t off = l->off;
        if (rn == 31 || (fp && size != 4) || (!fp && size > 4)) continue; // stack slots; 64-bit fields
        int64_t load = pc - 4;
        // the op that reads rt, before rt or the base change
        struct Op { int64_t q; uint32_t rd; Kind kind; uint32_t other; };
        std::optional<Op> op;
        int64_t q = pc;
        while (q < end && q <= load + WIN) {
            uint32_t v = im.word(q);
            if (is_flow(v)) break;
            if (!fp) {
                if (auto a = addsub_imm(v)) {
                    auto [rd, n, d] = *a;
                    if (n == rt) { op = Op{q, rd, Kind{Kind::Int, size, d}, 0}; break; }
                }
                if (auto a = addsub_reg(v)) {
                    auto [rd, n, m, sub] = *a;
                    if (n == rt || (m == rt && !sub)) { op = Op{q, rd, Kind{Kind::IntReg, size, 0}, n == rt ? m : n}; break; }
                }
                if (writes_gpr(v, rt) || writes_gpr(v, rn)) break;
            } else {
                if (auto a = faddsub(v)) {
                    auto [rd, n, m, sub] = *a;
                    std::optional<uint32_t> other;
                    if (n == rt) other = m;
                    else if (m == rt && !sub) other = n;
                    if (other) {
                        uint32_t k = *other;
                        std::optional<int32_t> s;
                        if (auto d = fp_def(im, entry, q, k)) s = one(im, entry, d->first, d->second);
                        if (s) op = Op{q, rd, Kind{Kind::F1, 0, sub ? -*s : *s}, k};
                        else op = Op{q, rd, Kind{Kind::FReg, 0, 0}, k};
                        break;
                    }
                }
                if (writes_gpr(v, rn)) break;
            }
            q += 4;
        }
        if (!op) continue;
        int64_t opc = op->q;
        uint32_t rd = op->rd, one_reg = op->other;
        Kind kind = op->kind;
        // a copy of the base (mov xd, xn) between the load and the store: the store may name it (`mov x19, x0` at entry).
        // Every byte offset is taken, as the Rust tool does (unaligned words included).
        std::optional<uint32_t> alias;
        for (int64_t p = load + 4; p < opc; p++) alias = step_alias(alias, im.word(p), rn);
        // the store of rd (or of a CSEL that takes it: t = max(t - 1, 0)) to the same field, also the target of a
        // conditional branch (two paths that count the field down into one store)
        int64_t s = opc + 4;
        while (s < end && s <= opc + WIN) {
            uint32_t v = im.word(s);
            if (is_flow(v)) break;
            auto stores = [&](uint32_t ww) {
                auto st = ldst(ww);
                return st && !st->load && st->fp == fp && st->size == size && st->rt == rd && (st->rn == rn || (alias && st->rn == *alias)) && st->off == off;
            };
            if (stores(v)) {
                out.push_back(Site{load, opc, s, rn, off, kind, rt, one_reg, rd});
                break;
            }
            auto t = cond_target(v, s);
            if (t && entry <= *t && *t < end && stores(im.word(*t))) {
                out.push_back(Site{load, opc, *t, rn, off, kind, rt, one_reg, rd});
                break;
            }
            alias = step_alias(alias, v, rn);
            if (!fp) {
                if (auto c = csel(v)) {
                    auto [d, a, b] = *c;
                    if ((a == rd || b == rd) && d != rn && d != 31) { rd = d; s += 4; continue; }
                }
            }
            if (writes_gpr(v, rn) || (!fp && writes_gpr(v, rd))) break;
            s += 4;
        }
    }
    return out;
}

bool census_on() {
    static const bool v = [] { const char* e = std::getenv("DUMP2NATIVE_FPS_CENSUS"); return e && std::string(e) == "1"; }();
    return v;
}

namespace {

size_t count_of(const std::string& s, const std::string& sub) {
    size_t n = 0;
    for (size_t p = 0; (p = s.find(sub, p)) != std::string::npos; p += sub.size()) n++;
    return n;
}
std::string replace_first(const std::string& s, const std::string& from, const std::string& to) {
    size_t p = s.find(from);
    return p == std::string::npos ? s : s.substr(0, p) + to + s.substr(p + from.size());
}

// the operand `from` of the float add's expression (`fnan32(..);`, not the store of the result after it) made `to`
std::string float_operand(const Site& s, const std::string& stmt, const std::string& from, const std::string& to) {
    auto bad = [&] { return Error(std::format("fps_counters.txt: {}: the op at {} is not a form the patch knows: {}", hx(s.store), hx(s.op), stmt)); };
    size_t a = stmt.find("fnan32(");
    if (a == std::string::npos) throw bad();
    size_t z = stmt.find(");", a);
    if (z == std::string::npos) throw bad();
    std::string e = stmt.substr(a, z - a);
    if (count_of(e, from) != 1) throw bad();
    return stmt.substr(0, a) + replace_first(e, from, to) + stmt.substr(z);
}

} // namespace

std::string patch_op(const Site& s, const std::string& stmt) {
    std::string key = "0x" + hx(s.store) + "ULL";
    std::string field = std::format("c->x[{}] + (uint64_t){}LL", s.base, s.off);
    std::string from, to;
    switch (s.kind.tag) {
    case Kind::Int: {
        int32_t delta = s.kind.delta;
        int32_t a = delta < 0 ? -delta : delta;
        int sign = delta > 0 ? 1 : delta < 0 ? -1 : 0;
        std::string k = std::format("(uint32_t)fps_ci(c, {}, {}, (uint32_t)c->x[{}], {}, {})", key, field, s.val, a, sign);
        if (stmt.find(std::format("+ {}ULL)", a)) != std::string::npos) { from = std::format("+ {}ULL)", a); to = std::format("+ (uint64_t){})", k); }
        else if (stmt.find(std::format("- {}ULL)", a)) != std::string::npos) { from = std::format("- {}ULL)", a); to = std::format("- (uint64_t){})", k); }
        else if (stmt.find(std::format("~(uint32_t){}ULL, 1)", a)) != std::string::npos) { from = std::format("~(uint32_t){}ULL, 1)", a); to = std::format("~{}, 1)", k); }
        else { from = std::format("(uint32_t){}ULL, 0)", a); to = std::format("{}, 0)", k); }
        break;
    }
    case Kind::F1: {
        std::string one_ = std::format("c->v[{}].f[0]", s.one);
        std::string t = std::format("({} * (float)fps_cf(c, {}, {}, c->v[{}].f[0], {}))", one_, key, field, s.val, s.kind.delta);
        return float_operand(s, stmt, one_, t);
    }
    case Kind::FReg:
        if (s.one != s.val) { // x +/- a, a any float: a x this update's step (frames of game time; fractional, so motion stays smooth)
            std::string a = std::format("c->v[{}].f[0]", s.one);
            std::string t = std::format("({} * fps_fs(c, {}, {}))", a, key, field);
            return float_operand(s, stmt, a, t);
        }
        [[fallthrough]];
    case Kind::IntReg: throw Error(std::format("fps_counters.txt: {}: an add of a register or of x to itself is not patched", hx(s.store)));
    }
    if (count_of(stmt, from) != 1) throw Error(std::format("fps_counters.txt: {}: the op at {} is not a form the patch knows: {}", hx(s.store), hx(s.op), stmt));
    return replace_first(stmt, from, to);
}

} // namespace hl::lifter::fps
