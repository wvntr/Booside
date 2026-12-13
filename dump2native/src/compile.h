// The `compile` step: build/gen_eh/*.c -> build/obj/*.obj with clang -O2, only the files whose object is out of date.
// build/obj/_stamps.json keeps, per file, the SHA-256 of the C source, the times of source and object, and a hash of
// everything else its object depends on (Cfg::hash: the compiler's path, size and time, the flags, the optnone
// threshold, RULES and the headers the lifted files include, found by following #include "..."). funcs.h, which the
// lifter rewrites on every run, is compared with the copy kept from the last compile (_funcs.h.prev): an added
// prototype cannot change an unchanged file's object, a removed or changed one compiles the files that name it again.
// Objects without a C file are deleted. Functions over OPTNONE statements get optnone; a file over the time limit is
// tried again with smaller thresholds, then at -O0. The code is compiled against runtime/freestanding instead of the
// system's C library headers (the same objects, without a libc development package: `dump2native check-freestanding`).
// On Windows the objects are MinGW ones (target.h), for game.dll; on macOS Mach-O ones, for game.dylib.
#pragma once
#include "proc.h"
#include "target.h"
#include <optional>

namespace hl::compile {

using EnvFn = std::function<void(Command&)>;
using Log = std::function<void(const std::string&)>;

inline constexpr const char* OPT = "-O2";

// clang: <repo>/deps/llvm/bin/clang (the bundled one in a release), else $LLVM_ROOT/bin/clang, else clang on PATH
// (clang.exe on Windows: the bundled one in a release, llvm-mingw's in a checkout)
std::string find_clang(const fs::path& repo);
std::string find_clang_in(const fs::path& repo, const std::optional<std::string>& llvm_root);
// true when `clang` accepts `flags` for target `t` (e.g. `-march=x86-64-v3`, added in Clang 12)
bool clang_supports(const std::string& clang, Target t, const std::vector<std::string>& flags);
// the lifted code's processor level flags, picked on the PC that compiles it (Target::cpu_level_for of the Rust tool)
std::vector<std::string> cpu_level_for(Target t, const std::string& clang);
std::string tail(const std::string& s, size_t n); // the last n characters of s (Python's s[-n:])

// the lifted code's flags after `-c OPT`, without the target's and the header folders (check-freestanding uses them
// too). They are hashed into every player's object stamps: a change compiles every build again
std::vector<std::string> lifted_flags(Target t);

struct Cfg {
    Target target;
    std::string clang, gen;
    fs::path obj;
    std::vector<std::string> flags;
    std::string inc;
    std::optional<std::string> ro; // a read-only folder (src_root): its path is left out of the hash, as a mounted AppImage has a new one each start
    // everything an object depends on besides its C file and funcs.h: (the hash, the headers followed)
    std::pair<std::string, std::vector<std::string>> hash(const std::vector<std::string>& names) const;
};

// the compile step with `jobs` clang processes; throws Error when a file did not compile
void run_step(const std::string& repo, const std::string& clang, Target t, size_t jobs, const EnvFn& env, const Log& log);

} // namespace hl::compile
