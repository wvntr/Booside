// The whole-program lift of main with C++ landing-pad resume entries, ported from ssbu-recomp's
// tools/lifter/recomp_eh.py (GPL-3.0). Writes <outdir>/c_<bucket>.c, funcs.h, table.c and imports.c, byte for byte
// what it wrote with RECOMPS_REGCACHE off (the lift_fake_main test pins them).
//
//   - a function with landing pads becomes u_<entry>(Ctx *c, uint64_t rp) (rp = 0 from the top, else the pad to resume
//     at) plus f_<entry>(Ctx *c) { u_<entry>(c, 0); }
//   - a function with a catch clause whose handler can return is entered through nro_catch_call(c, u_<entry>)
//   - the start of every FDE is a function entry; table.c also holds resume_table_main
#pragma once
#include "lifter.h"

namespace hl::lifter::eh {

using Log = std::function<void(const std::string&)>;

struct EhInfo {
    std::vector<int64_t> pads;           // sorted
    std::unordered_set<int64_t> catchers;
    std::vector<int64_t> starts;         // sorted
    std::vector<int64_t> fde_starts;     // sorted
};

// The exception tables of main (parse_main_eh): landing pads, functions entered through nro_catch_call, FDE starts.
EhInfo parse_main_eh(const Image& im, const Log& log); // throws Error

// lift every function of main into outdir.
void lift_main(const Image& im, const fs::path& outdir, const Log& log); // throws Error

} // namespace hl::lifter::eh
