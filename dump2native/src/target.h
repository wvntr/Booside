// What the build makes differs between Linux, Windows and macOS: the file names, the compiler's target and the runtime's
// libraries. The player's build is always for the system it runs on; `dump2native compile / link / runtime --target windows`
// makes the Windows files elsewhere too (CI builds the Windows runtime on Linux with llvm-mingw). macOS (Apple silicon)
// is built on a Mac only, with Apple's clang and linker.
#pragma once
#include "util.h"
#include <functional>

namespace hl {

enum class Target { Linux, Windows, MacOS };

Target host_target();
Target target_from_args(const std::vector<std::string>& args); // --target linux|windows|macos, else the host; throws Error
inline bool is_windows(Target t) { return t == Target::Windows; }
inline bool is_macos(Target t) { return t == Target::MacOS; }

const char* target_name(Target t);     // TOOLCHAIN in build/setup_state.json, the log lines and the compile step's hash
const char* game_lib(Target t);        // the game's own library, linked on the player's PC
const char* game_exe(Target t);        // the program that runs the game
std::vector<std::string> clang_flags(Target t);  // picks the target (Windows: the MinGW ABI the runtime is built with)
std::vector<std::string> pic(Target t);          // position-independent code (PE has no such flag)
std::vector<std::string> cpu_flags(Target t);    // the 16-byte compare-and-swap on x86-64, inline atomics on Linux AArch64
std::vector<std::string> linker(Target t);       // lld, except on macOS
std::vector<std::string> lib_dirs(Target t);     // Homebrew's folders on macOS
int selected_level(Target t);                    // HL_CPU_LEVEL=1|2|3 forces one (1: neither); another system always gets 1
// -march=x86-64-vN, else the equivalent -m flags when the compiler is too old, else nothing
std::vector<std::string> resolve_level_flags(int level, const std::function<bool(const std::vector<std::string>&)>& supports);
std::vector<std::string> level_flags(int level);
std::vector<std::string> level_feature_flags(int level);
int host_level();                                // the x86-64 level of this PC (3, 2 or 1)

std::string exe_name(const std::string& name);   // clang, clang.exe
__int128 mtime_ns(const fs::path& p);            // as Python's st_mtime_ns
bool is_program(const fs::path& p);              // a file this system can run
void remove_dir_link(const fs::path& link);      // a symbolic link or junction to a folder, never what it points to

} // namespace hl
