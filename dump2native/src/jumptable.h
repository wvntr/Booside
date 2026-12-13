// `br` jump tables decoded at lift time. A function with a `br` jumps through `L_dispatch: switch (jt)`;
// with a case for every instruction, every label is a merge point and clang optimises the function as one big loop.
// A compiler's jump table is bounded and read-only, so its targets are known here:
//
//   cmp wI, #N; b.hi ...   (or b.ls to the table; or and wI, wJ, #2^n-1)   the bound
//   adrp xA, page; add xA, xA, #lo   (or adr xA)                          the table, in a read-only segment
//   adr xB, base           (or adrp + add; or xB = xA)                    the base the entries are added to
//   ldrb / ldrh / ldr / ldrsb / ldrsh / ldrsw wE, [xA, xI ...]            the entry
//   add xT, xB, xE, lsl #s (or sxtw #s)
//   br xT
//
// The load, the add and the `br` are one straight run; the table, the base and the bound are what a forward pass over
// the function's branches proves on every path to them (registers x19-x29 kept across calls, as AAPCS64 and the
// compiler that hoisted them there assume). The pass follows the decoded tables' own edges and is run again until
// their targets stop changing. A function whose every `br` decodes switches over the union of their targets; any
// other keeps the full list.
#pragma once
#include "lifter.h"
#include <set>

namespace hl::lifter::jumptable {

bool on(); // DUMP2NATIVE_JUMP_TABLES=0: every dispatch lists every instruction, as before

// (br sites, decoded sites, the dispatch's cases when every site decoded)
struct Tables {
    size_t sites = 0, decoded = 0;
    std::optional<std::set<int64_t>> targets;
};

// `lines` are the statements of [entry, entry + 4 * lines.size()) as emitted (after the game's edits); `edited` the
// statements the game's patching changed (taken as unknown), `pads` the landing pads (entries with unknown registers).
Tables decode(const Image& im, int64_t entry, const Lines& lines, const std::unordered_set<int64_t>& edited, const std::vector<int64_t>& pads);

} // namespace hl::lifter::jumptable
