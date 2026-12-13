// Frame rates above 60 (Witch Time's docs/STATUS.md, "Frame rates above 60"): the game's per-frame accumulations, found by
// their form in the machine code. A site is a load of a field, an add or subtract on the loaded value (an immediate, a
// register, a float register) and a store of the result to the same field ([Xn + off]), in straight-line code (a
// conditional branch between them is allowed) with Xn unchanged. The census (DUMP2NATIVE_FPS_CENSUS=1 at lift time, then a
// run with HL_FPS_CENSUS=<file>, at 60 and at above 60) records what each visit adds: a site that adds as much per
// visit at 120 as at 60 is frame-locked; one that adds half as much takes the frame's time already. Many sites are
// not timers (loop counters in memory, reference counts): the frame-locked ones are read one by one.
#pragma once
#include "lifter.h"

namespace hl::lifter::fps {

struct Kind {
    enum Tag {
        Int,    // integer field of 1 / 2 / 4 bytes, + or - an immediate (delta: the signed amount)
        IntReg, // integer field + or - a register
        F1,     // float field, +1.0 or -1.0
        FReg,   // float field + or - a float register
    } tag = Int;
    uint32_t size = 0;
    int32_t delta = 0;
    bool operator==(const Kind& o) const { return tag == o.tag && size == o.size && delta == o.delta; }
};

struct Site {
    int64_t load, op, store;
    uint32_t base;  // the field is x[base] + off at the op and at the store
    int64_t off;
    Kind kind;
    uint32_t val;   // the register holding the loaded value at the op
    uint32_t one;   // F1: the register holding the +/-1.0
    uint32_t src;   // the register stored (the op's result, or a CSEL's that takes it)
};

// a load or store of a general (fp = false) or SIMD&FP register with a base register and an immediate offset;
// pre/post-index forms are not taken (they write the base)
struct LdSt { bool load, fp; uint32_t size, rt, rn; int64_t off; };
std::optional<LdSt> ldst(uint32_t w);
std::optional<std::tuple<uint32_t, uint32_t, int32_t>> addsub_imm(uint32_t w);       // (rd, rn, +imm / -imm)
std::optional<std::tuple<uint32_t, uint32_t, uint32_t, bool>> addsub_reg(uint32_t w); // (rd, rn, rm, sub)
std::optional<std::tuple<uint32_t, uint32_t, uint32_t, bool>> faddsub(uint32_t w);    // (rd, rn, rm, sub)
std::optional<std::tuple<uint32_t, uint32_t, uint32_t>> csel(uint32_t w);             // (rd, rn, rm)
bool is_flow(uint32_t w);
bool writes_gpr(uint32_t w, uint32_t r);
std::optional<int64_t> cond_target(uint32_t w, int64_t pc);

// every counter site of the function [entry, end)
std::vector<Site> sites(const Image& im, int64_t entry, int64_t end);

// DUMP2NATIVE_FPS_CENSUS=1 at lift time: every site's store reports its site, field and the value stored first
// (lm3/runtime/game_shim_eh.c fps_census; a test build: the normal lift writes the files back)
bool census_on();

// the op statement of a listed site with its +/-1 made the frames due; throws Error when the lifted text is not one of the forms
std::string patch_op(const Site& s, const std::string& stmt);

} // namespace hl::lifter::fps
