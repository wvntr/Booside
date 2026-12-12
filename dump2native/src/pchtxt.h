// Emulator-style code mods: IPSwitch text patches (.pchtxt) and IPS / IPS32 patches (.ips), the formats Yuzu / Ryujinx
// mods use, applied to targets/exefs/main.elf before the lift (the `mods` step; `mods-tree` lines for the launcher's
// Mods window). The repository ships only this mechanism, never anyone's patches. Files are read from the mods folder
// and every folder under it (an emulator mod pack's `<mod>/exefs/` layout works as it is), in path order; a later file
// wins where two patch the same bytes.
//
// On / off switches, like the emulators' per-mod check boxes: config/mods.ini (the launcher's Mods window writes it),
// section [mods], lines `<key> = off` or `<key> = on`. A key is a mod (the first folder below the mods folder, or a
// file lying directly in it), a file (its path below the mods folder, with /), or one block of a .pchtxt
// (`<file> :: <block title>`, or `<file> :: #<n>` for an untitled or repeated title; `on` also applies a block written
// under @disabled). Keys are compared without case. Anything not listed keeps its default: mods and files on, blocks as
// their @enabled / @disabled line says. A mod or file switched off is not read at all, so one for another version of
// the game does not stop the build. Renaming a file (e.g. to .pchtxt.off) also leaves it out.
//
// Offsets, as the emulators apply them: the patched buffer is the 0x100-byte NSO header followed by the program image
// (text, rodata, data at their memory offsets). So a .pchtxt offset X means image offset X + offset_shift - 0x100
// (mods written with `@flag offset_shift 0x100` give image offsets directly), and an .ips offset means offset - 0x100.
// Image offset = the address minus the module base; nso2elf writes the image at file offset 0x1000 + image offset
// (found here through the ELF's PT_LOAD headers). Every file must name the build ID of your main (`@nsobid-<id>` /
// `<id>.ips`); a file for another build or module is refused.
#pragma once
#include "util.h"
#include <optional>
#include <unordered_map>

namespace hl::pchtxt {

constexpr int64_t NSO_HEADER = 0x100;

struct ModError : Error { using Error::Error; };

struct Rec { int64_t off; Bytes data; size_t where; };            // image offset, bytes, line number or record number
struct Block { std::string title; bool enabled; std::vector<Rec> recs; }; // enabled: written under @enabled
struct ModRec { int64_t off; Bytes data; std::string where; };    // where: "file:line"
struct Mod { std::string file, title; std::vector<ModRec> recs; }; // an enabled block
using Settings = std::unordered_map<std::string, bool>;
using Log = std::function<void(const std::string&)>;

std::string rel_key(const std::string& rel);
std::string norm_key(const std::string& k);
Settings read_settings(const fs::path& path);  // mods.ini: normalised key -> on / off; a missing file = every switch at its default
bool file_on(const std::string& rel, const Settings& s);
std::vector<std::string> block_keys(const std::string& rel, const std::vector<Block>& blocks);
std::string nso_build_id(const fs::path& path);
bool same_build(const std::string& a, const std::string& b);
std::vector<fs::path> find_mods(const fs::path& folder); // every .pchtxt / .ips under folder, ordered by their path below it
Bytes unescape(const std::string& s);                    // s.encode('latin-1').decode('unicode_escape').encode('latin-1'); throws Error
std::pair<std::optional<std::string>, std::vector<Block>> parse_pchtxt(const std::string& text, const std::string& name);
std::vector<Rec> parse_ips(const Bytes& data, const std::string& name);
std::vector<Mod> load_mods(const fs::path& folder, const std::optional<fs::path>& main_nso, const Settings& s); // refuses a file for another build
std::vector<std::string> tree(const fs::path& folder, const std::optional<fs::path>& main_nso, const Settings& s); // the Mods window
std::optional<std::string> fingerprint(const std::vector<Mod>& mods); // none when nothing would change; else a hash of what would be written

struct LoadSeg {
    size_t phdr_off;
    uint32_t flags;
    int64_t vaddr, foff, orig_filesz, filesz, memsz;
    int64_t pad_end; // end of the segment's trailing 4 KiB page padding in the file (never overlaps another segment or ELF metadata)
};
std::vector<LoadSeg> load_segments(const Bytes& elf);
// Patch elf in place; every byte must fall inside a PT_LOAD segment's file image or its trailing 4 KiB page padding
// (code caves). When a patch writes into page padding, the segment's p_filesz/p_memsz are extended to cover it while
// leaving the section headers (.text sh_size) untouched. -> bytes written
size_t apply(Bytes& elf, const std::vector<Mod>& mods, const Log& log);

} // namespace hl::pchtxt
