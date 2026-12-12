// The `tables` step: every generated input of the runtime, read from YOUR main and sdk into runtime/gen/ (byte for byte
// what the former runtime/gen/make_gen.py wrote; the stand_ins test pins them). The dump-independent test vectors
// are committed in runtime/gen_static/ and copied.
#pragma once
#include "util.h"

namespace hl::tables {

using Log = std::function<void(const std::string&)>;

void run(const fs::path& root, const Log& log); // throws Error

// runtime/gen/sdklift_install.h from games/lm3/lifter/sdklift_install.txt (no dump needed: the prebuilt runtime has it too)
Bytes install_header(const fs::path& root);

// copied from runtime/gen_static/ into runtime/gen/
inline const char* const STATIC_FILES[] = {"fake_whitelist.h", "fake_openlist.h"};

} // namespace hl::tables
