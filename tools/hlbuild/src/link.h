// The `link` step: build/game.so (Windows: game.dll, macOS: game.dylib) from the lifted objects and the player's own tables, beside the
// runtime (libhotelluigi.so, hotel-luigi-runtime, libhl_glslang.so; Windows: hotel-luigi-runtime.exe, hl_glslang.dll; macOS:
// libhotelluigi.dylib, hotel-luigi-runtime, libhl_glslang.dylib).
//
// The runtime holds nothing from the dump: the few values it needs from it (runtime/split) are data in game.so
// (runtime/hl_tables.c, with gen/sdkdata.c and gen/sdklift_gen.c). So a release ships the runtime prebuilt (prebuilt/,
// made by `hlbuild runtime` in CI) and the player's PC only compiles the tables and links game.so, with no system
// headers or libraries (runtime/freestanding). A checkout without prebuilt/, or whose runtime sources changed since,
// builds the runtime here, against the system's SDL3, FFmpeg, glslang and GL.
//
// Windows: the runtime is one program, hotel-luigi-runtime.exe, importing game.dll's tables (GAME_EXPORTS) through an
// import library made from game.def. game.dll imports nothing from it: the calls back into the runtime go through the
// pointers game_bind hands over (game_shim.c). It is linked without the C runtime's start-up code and imports the few C
// functions it calls from the UCRT, which every Windows 10 and 11 has, through mingw-w64's libucrtbase.a (shipped in
// prebuilt/). So the player's PC needs only clang and lld there too, and builds the runtime itself only in a checkout
// (with llvm-mingw, SDL3, the Vulkan headers and glslang).
//
// macOS: Linux's split with Mach-O's means. A library there names the library each of its symbols comes from, which
// neither side can do for the other, so both are linked with `-undefined dynamic_lookup`: the symbols are looked up
// among everything loaded when the game starts. libhotelluigi.dylib names game.dylib as a library it needs (a stand-in of
// that name at link time), so loading the runtime loads the game beside it. Apple's linker refuses a library without
// libSystem, so game.dylib links against it, which needs the macOS SDK (the Command Line Tools) on the player's Mac.
#pragma once
#include "compile.h"

namespace hl::link {

inline constexpr const char* PREBUILT = "prebuilt";
// the player's tables, compiled on their PC into game.so: the dump's sdk data, the lifted sdk code, and the values the
// runtime reads (runtime/split)
extern const std::vector<std::string> TABLE_SOURCES;

// clang flags for code compiled on the player's PC: no system headers, runtime/freestanding instead
std::vector<std::string> freestanding(const fs::path& repo);
// the player's tables' flags after the target's, without the header folders (check-freestanding uses them too)
std::vector<std::string> table_flags(Target t);
// what the runtime is built from: runtime/ except its generated gen/, the game's runtime/ and its sdklift_install.txt (sorted)
std::vector<std::string> source_files(const fs::path& repo);
// sha256 of these files (repo-relative, sorted); a missing one hashes as empty
std::string files_hash(const fs::path& repo, const std::vector<std::string>& files);
std::string sources_hash(const fs::path& repo);

// Builds the runtime into `out` (objects in `objdir`). `install_inc` holds sdklift_install.h.
void build_runtime(const fs::path& repo, const std::string& clang, Target t, const compile::EnvFn& env, const fs::path& out, const fs::path& objdir,
                   const fs::path& install_inc, const compile::Log& log); // throws Error

// `hlbuild runtime --out <dir>` (CI): the runtime of a release, and its manifest.json
void make_prebuilt(const fs::path& repo, const std::string& clang, Target t, const fs::path& out, const compile::Log& log);

// `f` out of the way: deleted, or, when a running process has it loaded, moved to <its folder>/old/. True: it was moved
bool make_way(const fs::path& f);
// copy through a new file and a rename: a running game keeps the file it has open. True: the old one was in use
bool install(const fs::path& from, const fs::path& to);

void run_step(const fs::path& repo, const std::string& clang, Target t, const compile::EnvFn& env, const compile::Log& log); // throws Error

// the prebuilt runtime is there and current (the deps step then checks the libraries it needs, not development files)
bool has_prebuilt(const fs::path& repo);
// libraries the prebuilt runtime needs that this system does not have (game.so is made later)
std::vector<std::string> prebuilt_missing(const fs::path& repo);
// the DLL names a PE32+ program imports (its import directory); empty when it is not one
std::vector<std::string> pe_imports(const Bytes& b);

} // namespace hl::link
