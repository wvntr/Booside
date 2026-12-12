// [witchtime] where a program's files go (issue 115). Program 0 is Bayonetta 3, as always: targets/, build/, runtime/gen/.
// Program N of the application: targets/programN/, build/programN/, build/programN/gen/. The runtime sources, lifter/
// and prebuilt/ are the checkout's for every program.
//
// A data folder (HL_DATA, or --data <folder>; the launcher passes it) takes everything a build writes, so the checkout
// can be read-only (a mounted AppImage): <data>/targets/, <data>/build/ with the tables in <data>/build/gen/, and
// <data>/config/ and <data>/mods/ (data_root). Without one, all of it stays in the checkout as before.
//
// shortcut: one program per hlbuild process at a time (set_program before the steps); pass it down if two must build at once
#pragma once
#include "util.h"
#include <array>
#include <optional>

namespace hl::layout {

inline constexpr const char* GAME_NAME = "lm3"; // the folder under games/

void set_data(const fs::path& d);          // once, before any step: HL_DATA or --data
fs::path data_root(const fs::path& repo);  // where the build, the settings and the mods go: the data folder, else the checkout
bool has_data();
void set_program(uint32_t p);
uint32_t program();
std::string sub();                         // "" for program 0, else "programN"

struct Folders { fs::path targets, build, gen; };
Folders folders(const fs::path& repo, uint32_t p);
Folders folders_in(const fs::path& repo, const std::optional<fs::path>& data, uint32_t p); // tests

fs::path game(const fs::path& repo);       // games/<name>
fs::path targets(const fs::path& repo);
fs::path build(const fs::path& repo);
fs::path gen(const fs::path& repo);        // runtime/gen for program 0: the folder every older build used

} // namespace hl::layout
