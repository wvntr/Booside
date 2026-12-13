// The player's Nintendo Switch packages, read with their own keys: an .xci (game card) or .nsp (eShop) of the game and
// the .nsp of its update (or a merged .nsp/.xci containing both base and update), unpacked to the exefs/ and romfs/
// folders the rest of `setup` takes (dump2native setup --dump <file> [--update <file>] --keys <prod.keys>). Only what that
// needs: PFS0 and HFS0 containers, NCA3 headers (AES-XTS), the key area or a ticket's title key (AES-ECB), sections in
// AES-CTR, the update's RomFS through its BKTR tables (AES-CTR-EX, and the relocation table onto the game's own RomFS),
// and the RomFS file tree. Layouts as hactool (github.com/SciresM/hactool) reads them. No keys are shipped or kept: the
// player's file is read where it is.
#pragma once
#include "util.h"
#include <optional>

namespace hl::nx {

using Say = std::function<void(const std::string&)>;

// a readable range of bytes (the package file, a decrypted section, the update's RomFS as the game sees it)
struct Storage {
    virtual ~Storage() = default;
    virtual void read(uint64_t off, uint8_t* buf, size_t n) const = 0; // throws Error
};

struct Ent { std::string name; uint64_t off, size; };

std::vector<Ent> container(const Storage& s, uint64_t at);  // a PFS0 (.nsp, an ExeFS) or HFS0 (the partitions of an .xci)
std::vector<Ent> romfs_files(const Storage& s);             // the files of a RomFS: path, offset in `s`, size
void xts_decrypt(const uint8_t* key32, uint8_t* data, size_t n, size_t sector_size); // the Switch's tweak: the sector number big-endian

// `game` (.xci or .nsp, standalone or merged with its update) and optional `update` (.nsp) to out/exefs and out/romfs,
// as an extracted dump has them. say: a line for the log now and then (the RomFS is about 7.5 GB).
// title_keys: the player's title.keys (--title-keys); without it, a title.keys beside prod.keys or the packages is read.
void unpack(const fs::path& game, const std::optional<fs::path>& update, const fs::path& keys_file, const std::optional<fs::path>& title_keys,
            const fs::path& out, const Say& say);

} // namespace hl::nx
