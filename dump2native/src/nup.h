// The player's .nup package (github.com/a55uka/nup, SPEC.md v1): an unencrypted container of a Switch game's ExeFS and
// RomFS trees, base game, updates and DLC in one file. No keys are read: the files come out as they are, unpacked to
// the exefs/ and romfs/ folders the rest of `setup` takes, the same as nx does for an .xci or .nsp. The game is the
// base package; the newest update (in the same .nup, or in the --update .nup) gives the ExeFS and is laid over the
// base's RomFS, file by file (SPEC 3.1.4). DLC is not read: the game runs without add-on content (nn::aoc).
// Each file is raw or one zstd frame, and its SHA-256 is checked as it is written.
#pragma once
#include "util.h"
#include <optional>

namespace hl::nup {

using Say = std::function<void(const std::string&)>; // called from several threads: serialised by the caller of unpack

bool is_nup(const std::string& path); // a path the setup takes as a .nup (by its name, as the launcher picks it)
// `game` (.nup) and optional `update` (.nup) to out/exefs and out/romfs, as an extracted dump has them
void unpack(const fs::path& game, const std::optional<fs::path>& update, const fs::path& out, const Say& say);
// an update .nup laid over a game already unpacked to out/ (from an .xci or .nsp): its ExeFS replaces the game's, its
// RomFS files replace or join the game's
void apply_update(const fs::path& update, const fs::path& out, const Say& say);

} // namespace hl::nup
