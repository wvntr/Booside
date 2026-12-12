// The game this checkout builds: what hlbuild knows about one game only. The dump it accepts, the addresses the lifter
// patches or sends to host functions (../runtime/game_shim_eh.c), and the runtime sources only this game needs.
// (games/lm3/hlbuild in the Rust tool.)
//
// Luigi's Mansion 3.
#pragma once
#include "lifter.h"
#include <unordered_set>

namespace hl::game {

inline constexpr const char* NAME = "lm3"; // the folder under games/

// this game's own runtime sources (../runtime), built into the host runtime after the shared ones
inline const std::vector<std::string> RUNTIME_SOURCES = {"lm3_imports.c", "prompts.c", "debug_menu.c", "presence.c"};

// data the game library exports to the runtime besides the tables every game has (../runtime/game_shim_eh.c)
inline const std::vector<std::string> EXPORTS = {"game_fsr_w", "game_fsr_h",  "game_fsr_phases", "game_mv_pairs", "game_rs_sx",
                                                 "game_rs_sy", "game_cam_ring", "game_cam_seq",  "game_hide_hud", "game_hud_obj", "game_aim"};

// ---- the one version this port handles
inline constexpr const char* VERSION =
    "Luigi's Mansion 3 version 1.4.0, the latest update (0100DCA0064A6000), the build with main build ID 79e5950ffa85acf6 (nnSdk 7.3.2)";

struct ExefsFile { const char* name; uint64_t size; const char* sha256; const char* build_id; /* null: none */ };
// the dump's exefs files: name, size, sha256, NSO build id. The first is main
inline const std::vector<ExefsFile> EXEFS = {
    {"main", 11830677, "0689854bc8af51316daaa1978a8aceecd45bb2ba19a4c39496739201946c6283", "79e5950ffa85acf63e28c9aec051eac27d6f7f8d"},
    {"sdk", 5310646, "754cf4b581d749fbe3d457cf66497b141ef994cf592d247919d64a37dcc30d27", "fcf93a41b08c5193a1410d262602dc621617c56f"},
    // multimedia.nss (nn::movie): main imports from it
    {"subsdk1", 3558582, "1778b9934561f24cbdae72314add6236645b906a411787f58f7cc328c7648c55", "95501e203c3f39918fcc7c25fee7cc84fe494a92"},
    {"rtld", 7435, "4e77d3fb96ed4808d4ede7a8680cdfdbdaf3a85b99f5971ad43cd1bbf5179986", "0b30bee8500b0002a171757e16f1e754ba0216a5"},
    {"main.npdm", 1508, "605570894f4d4d9c0491262d14cf91776cb4c0b1ce01b457aa1131f7b04cf1b9", nullptr},
};
// the files of EXEFS a dump must have
inline const std::vector<std::string> REQUIRED = {"main", "sdk", "subsdk1", "main.npdm"};

struct RomfsFile { const char* path; uint64_t size; const char* sha256; };
// a few RomFS files checked one by one: path, size, sha256
inline const std::vector<RomfsFile> ROMFS_FILES = {
    {"init.dict", 3203, "d579362a9e6f4fb082f710cbc55c742660507a712af21975fcd07702120c2255"},
    {"flow.data", 7888, "ffe44cd87beb4977bd5423bdd1c449003036c9efbcbb3f917cfb1fc9a39f48bc"},
};
struct RomfsManifest { size_t count; uint64_t bytes; const char* sha256; };
// the whole RomFS: file count, bytes, sha256 of its manifest (the verify step prints the one it found)
inline constexpr RomfsManifest ROMFS_MANIFEST = {239, 7551759103ull, "6852c4dee25d50d2ac582aceed3afda64f038696858965956cb72fe70b98a155"};

// the module path at the start of main's rodata (the second PT_LOAD) names the project
bool is_game(const Bytes& img);

// game functions whose direct calls (BL) go to a host function instead: (address, name) calls h_<name>(Ctx *c)
struct HostOverride { int64_t addr; const char* name; };
extern const std::vector<HostOverride> HOST_OVERRIDES;

// instruction patches of main, checked against the words the binary has (im.patches), and its frame counters
void patches(lifter::Image& im); // throws Error
// games/lm3/lifter/fps_counters.txt: the store address of every site of main whose add counts the game time due
std::unordered_set<int64_t> counters();

} // namespace hl::game
