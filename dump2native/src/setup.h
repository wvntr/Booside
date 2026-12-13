// `dump2native setup`: from a fresh clone and YOUR OWN dump to a runnable build, on Linux and Windows. The launcher follows
// the step lines, build/setup_state.json and build/logs/; every step runs inside this program. The dump is one folder:
// exefs/ (main, sdk, subsdk1, rtld, main.npdm: plain NSO files of the build in VERSION) and romfs/ (*.pkz, movie/).
// Steps, resumable (a finished one is skipped; --from <step> repeats it and the rest; dump2native/README.md "Steps"):
//   deps     the compiler and the libraries the link step needs (always runs)
//   verify   the dump is the exact version this port handles (SHA-256, NSO build ID, RomFS manifest)
//   convert  main, sdk, subsdk0 -> targets/exefs/*.elf (nso.h); the ExeFS and RomFS placed under targets/
//   mods     emulator-style code mods patched into targets/exefs/main.elf (pchtxt.h; always runs)
//   tables   runtime/gen/ from YOUR sdk and main (tables.h)
//   lift     main.elf -> build/gen_eh (eh.h)
//   compile  build/gen_eh -> build/obj (compile.h; the longest step)
//   link     build/game.so and the runtime (link.h)
//   check    skipped: the lifter against Unicorn is a developer's tool
#pragma once
#include "compile.h"
#include "runtimes.h"
#include <optional>

namespace hl::setup {

struct Args {
    std::optional<std::string> dump;
    std::optional<std::string> update;     // with a package as --dump: the update's .nsp
    std::optional<std::string> keys;       // and the player's prod.keys
    std::optional<std::string> title_keys; // and title.keys, for a personalised ticket (else one beside prod.keys or the package)
    std::optional<size_t> jobs;
    std::optional<std::string> only, from;
    bool status = false, accept_modified = false, move_dump = false;
    std::vector<runtimes::Vendor> accept_licenses;
    std::optional<std::string> mods, llvm, repo;
};

Args parse(const std::vector<std::string>& args); // throws Error with argparse's wording
std::string abspath(const std::string& p);         // os.path.abspath: absolute, normalised, symbolic links kept

// what the build's children see: the runtime's and lifter's test switches never reach them
void child_env(Command& c);

// dst = a real folder with the files of src, so the build folder holds the game on its own (portable): moved when `mv`,
// else hard-linked or copied. A file already in dst with the same size is kept, so an interrupted run resumes.
std::string place_folder(const fs::path& dst, const fs::path& src, bool mv);
// A copy that is either whole or not there
void copy_whole(const fs::path& from, const fs::path& to);
// the dump's exefs/, or the copies convert kept in targets/exefs when the dump's is gone
fs::path exefs_source(const fs::path& dump, const fs::path& targets);
// what a finished convert left in targets/ is not all there: the step has to run again
bool convert_lost(const fs::path& targets);

int main(const std::vector<std::string>& args);

} // namespace hl::setup
