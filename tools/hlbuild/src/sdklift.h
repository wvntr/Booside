// Lifts selected functions of YOUR sdk module to C with the same lifter (part of the `tables` step).
//
// The SDK image is mapped by sdklift_rt.c at SDK_BASE; a call from a lifted function goes to another lifted SDK
// function, to the host handler of the same name (an exported SDK function the game imports: a "cut"), or to a trap.
// games/lm3/lifter/sdklift_roots.txt: one mangled name per line = root; `cut <name>`, `trap <name>`, `lift <name>`,
// `addr <hex> [label]`, `nvn <nvnName>`, `vmethod <typeinfo name> <hex offset> <label>`, `vtable <_ZTV symbol>`.
#pragma once
#include "lifter.h"

namespace hl::sdklift {

inline constexpr int64_t SDK_BASE = 0x7500000000ll;

// runtime/gen/sdklift_gen.c, nvn_sdk_addrs.h, sdklift_report.txt; throws Error
void gen(const fs::path& sdk_elf, const fs::path& roots_file, const fs::path& gen_dir, const std::function<void(const std::string&)>& log);

} // namespace hl::sdklift
