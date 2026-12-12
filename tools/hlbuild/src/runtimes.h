// `hlbuild runtimes --accept-licenses nvidia,amd,intel`: the vendors' upscaler files, which Hotel Luigi never commits or ships
// (NOTICE.md), downloaded on the player's PC once the player accepted that vendor's licence (the launcher's Get DLSS /
// Get FSR 4 / Get XeSS, which pass the flag to `hlbuild setup` through `hotel-luigi-game --prepare`).
// Each file comes from its vendor's GitHub repository at one pinned commit, is checked against its SHA-256 and goes in
// the folder above the build's hotel-luigi-runtime (layout::data_root: the install folder, or the data folder when the
// install is read-only): where runtime/nvn_vk_dlss.c, nvn_vk_fsr4.c, nvn_vk_xess.c and nvn_vk_fg.c look first. A file already there
// with the pinned SHA-256 is not downloaded again; a vendor whose files are there in another version (the player's own)
// is left as it is.
#pragma once
#include "util.h"

namespace hl::runtimes {

enum class Vendor { Nvidia, Amd, Intel };

// one file of a vendor's repository: its path there, its SHA-256, its name in the install folder
struct File { const char* path; const char* sha256; const char* name; };
std::vector<File> files(Vendor v);                  // empty: not used on this system
const char* what(Vendor v);

using Say = std::function<void(const std::string&)>;

// `--accept-licenses`' value: vendors' names separated by commas; throws Error for another name
std::vector<Vendor> parse_list(const std::string& text);
// The vendors' files in `root` (the install folder); throws Error with the first vendor that failed, and why. Another
// vendor's failure does not stop the rest.
void fetch(const fs::path& root, const std::vector<Vendor>& vendors, const Say& say);
// hlbuild runtimes --accept-licenses <nvidia,amd,intel> [--repo <folder>]
int main(const fs::path& repo, const std::vector<std::string>& args);

} // namespace hl::runtimes
