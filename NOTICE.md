# Notices and attribution

Affogato is the shared base taken out of Witch Time (https://github.com/Zexyen/Witch-Time), without its game. Witch Time (called b3recomp until 2026-10-27) is a copy of B2recomp @7725c57 adapted to Bayonetta 3; changes for it are marked
`[witchtime]` in the code. B2recomp's notice follows unchanged.

B2recomp (Bayonetta 2 Recompiled)
Copyright (C) 2026 K0NL (https://github.com/K0NL), and the ssbu-recomp authors for the parts listed below.

This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later
version. This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the
implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
details. The full text is in `LICENSE`.

Our changes to copied files are marked `[Recomps#1]` (the project's working name before B2recomp).

AI helped in reverse engineering the game, with Ghidra and the open-source project REA.

## Code copied from other projects

| Our path | Origin | Licence | Changes |
|---|---|---|---|
| `runtime/` | [ssbu-recomp](https://github.com/Denkishi/ssbu-recomp) `runtime/`, commit `3a96916` (2026-10-16), by Denkishi | GPL-3.0-or-later | Marked `[Recomps#1]` in the code; listed with dates in `runtime/UPSTREAM.md`; Smash-only files removed (same file) |
| `dump2native/src/lifter.cpp`, `dump2native/src/eh.cpp` (earlier `lifter/mod.rs`, `lifter/eh.rs`, Rust) | A C++ port of ssbu-recomp `tools/lifter/recomp.py` and `recomp_eh.py`, same commit (copied as `lifter/recomp.py`, `lifter/recomp_eh.py`, removed 2026-11-02) | GPL-3.0-or-later | Marked `[Recomps#1]` / `[witchtime]`; listed in `lifter/README.md` |
| `dump2native/src/nso.cpp` (earlier `nso.rs`, Rust) | A C++ port of ssbu-recomp `tools/extract/nso2elf.py`, same commit (NSO to ELF, LZ4 only, no keys; copied as `tools/extract/nso2elf.py`, removed 2026-11-02) | GPL-3.0-or-later | None (writes the same ELF) |
| `runtime/mx_ops.h` (via ssbu-recomp) | Generated from suyu `src/video_core/.../maxwell.inc` (Maxwell opcode table) | GPL-3.0-or-later (suyu) | None by us |
| `runtime/mx_translate.c`, `runtime/nnnet_c4a.inc`, ... (via ssbu-recomp) | Behaviour described after suyu sources, cited in comments as `[suyu] <file>` | GPL-3.0-or-later (suyu) | — |
| `runtime/tex_decode.c` (via ssbu-recomp) | Tables from the Khronos Data Format Specification (BCn / ASTC) | Specification | — |
| `runtime/neon.h` `v_tbl`, the SSSE3 form | [Astral Chain Recomp](https://github.com/captainj-sparrow/astral-chain-pc-recomp) `runtime/simd.h` `sv_tbl`, commit `d37fedd`, by captainj-sparrow | MIT | Rewritten with vector types (no intrinsics header) for our register context |
| `dump2native/third_party/nlohmann/json.hpp` | [JSON for Modern C++](https://github.com/nlohmann/json) v3.11.3 single header (SHA-256 `9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6`), by Niels Lohmann: the build's state, stamp and manifest files | MIT (`dump2native/third_party/nlohmann/LICENSE.MIT`) | None |
| `dump2native/third_party/zstd/` | [Zstandard](https://github.com/facebook/zstd) v1.5.7 (release tarball SHA-256 `eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3`), by Meta Platforms: `zstd.h`, `zstd_errors.h` and the decoder-only single file `zstddeclib.c` made by the project's own `build/single_file_libs/combine.py`; reads the compressed files of a `.nup` package | BSD-3-Clause, or GPL-2.0 at the user's option (`dump2native/third_party/zstd/LICENSE`) | None |
| `runtime/third_party/stb_truetype.h` | [stb](https://github.com/nothings/stb) `stb_truetype.h` v1.26, by Sean Barrett | Public domain or MIT (the file's own text) | None |
| `runtime/third_party/RussoOne-pcmenu.ttf`, `runtime/third_party/MPLUSRounded1c-pcmenu.ttf` | Russo One Regular and M PLUS Rounded 1c ExtraBold (the launcher's fonts, `launcher/ui/fonts/`), the PC menu's fonts | SIL Open Font License 1.1 (`runtime/third_party/OFL-RussoOne.txt`, `runtime/third_party/OFL-MPLUSRounded1c.txt`) | Subset to Latin-1 and a few punctuation marks (`pyftsubset`) |
| `runtime/third_party/imgui/` | [Dear ImGui](https://github.com/ocornut/imgui) v1.93.1, by Omar Cornut and contributors: the core sources without the demo and the backends; the PC menu (`runtime/pcmenu_ui.cpp`) | MIT (`runtime/third_party/imgui/LICENSE.txt`) | None |
| `runtime/third_party/fsr3/` (issue 118) | [AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) tag v1.1.4 (commit `c6efa6b`, 2025-05-08): the FSR 3.1.4 upscaler's GLSL passes and GPU headers, 27 files, copied; `runtime/nvn_vk_fsr.c` ports the host logic of the SDK's `ffx_fsr3upscaler.cpp` (constants, resources, clears, the order of the passes) to C | MIT (`runtime/third_party/fsr3/LICENSE.txt`) | One line: `rw_luma_history`'s format qualifier `rgba8` became `rgba16f`, the format AMD's host gives that image (marked `[witchtime]`) |
| `runtime/third_party/ffx_api/` | [AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) FFX API headers (`ffx_api.h`, `ffx_api_vk.h`, `ffx_upscale.h`, `ffx_framegeneration.h`) for runtime-loaded FSR 4 upscaling and FSR Frame Generation; no DLL of AMD's is here or in a release (`dump2native runtimes` downloads them from the SDK's tag v2.4.0 on the player's PC once the player accepts AMD's licence, or the player puts their own copies there) | MIT (`runtime/third_party/ffx_api/LICENSE.txt`) | None |
| `runtime/nvn_vk_xess.c` | Intel XeSS Super Resolution, loaded at run time from the player's `libxess.dll`: the C structures and functions of the [XeSS SDK](https://github.com/intel/xess)'s Vulkan interface (`xess.h`, `xess_vk.h`) declared in our own words; no header and no DLL of Intel's is here or in a release (`dump2native runtimes --accept-licenses intel` downloads `bin/libxess.dll` and `LICENSE.txt` from the SDK's tag v3.0.2 on the player's PC once the player accepted Intel's licence) | Intel Simplified Software License (the DLL, on the player's PC); our declarations are under this project's licence | Not copied |

Our own files (everything else: `scripts/`, `launcher/`, `dump2native/` apart from the ports above, among them
`dump2native/src/sdklift.cpp` and `dump2native/src/tables.cpp`, new runtime files) are under the same licence.
`dump2native/src/setup.cpp` follows the structure of ssbu-recomp's `scripts/setup.py` (resumable steps, state file,
logs).

## Public sources cited for values in the runtime

No code is copied from these; they are named in comments as the source of numbers the runtime uses.

| Where | Values | Source |
|---|---|---|
| `runtime/nncxxlib.c` `classic_table` | `std::ctype<char>` masks of the "C" locale | LLVM libc++ (`src/locale.cpp` builtin table, `include/__locale` `ctype_base`; Apache-2.0 with LLVM exception) and the glibc `<ctype.h>` `_ISbit` layout (LGPL-2.1) |
| `runtime/nvn_stub.c` `g_devinfo` (most answers come from the player's own SDK at build time, `dump2native tables`, `dump2native/src/tables.cpp`) | Tegra X1 / Maxwell limits (descriptor sizes, handle layout, alignments) | deko3d `include/deko3d.h` (devkitPro, zlib licence); the yuzu-lineage emulators (Citron `src/video_core/engines/maxwell_3d.cpp`, GPL-3.0); the Vulkan specification (Khronos) |

## Tools used to reverse engineer the game (not included, not needed to build)

| Tool | Version used | Licence |
|---|---|---|
| [Ghidra](https://github.com/NationalSecurityAgency/ghidra), by the NSA | 12.1.4 | Apache-2.0 |
| [Ghidra-Switch-Loader](https://github.com/Adubbz/Ghidra-Switch-Loader), by Adubbz (loads Switch NSO files into Ghidra) | 12.1.4 build | ISC-style (Copyright 2019 Adubbz) |
| [REA](https://github.com/morluto/rea) (`rea-agents`), by morluto | 6.5.0 | MIT |

## Third-party components used at build time (not included in this repository)

| Component | Version | Licence |
|---|---|---|
| llvm-mingw (LLVM / clang 23.1.2, lld, mingw-w64 headers and runtime), the default toolchain | 20260922 | LLVM: Apache-2.0 with LLVM exception; mingw-w64: ZPL 2.1, public domain and others (`COPYING.MinGW-w64-runtime.txt`) |
| SDL3 | 3.4.18 | zlib |
| libusb (`libusb-1.0.dll`, loaded by SDL3 in the Windows release for Switch 2 controllers and GameCube adapters) | 1.0.30 | LGPL-2.1 |
| Vulkan-Headers | vulkan-sdk-1.4.341.0 | Apache-2.0 / MIT |
| glslang (built into `hl_glslang.dll`) | 16.6.0 | BSD-3-Clause, Apache-2.0 and others (see its LICENSE.txt) |
| LLVM / clang (optional MSVC build, `--toolchain msvc`) | 9.0.0 | Apache-2.0 with LLVM exception |
| unicorn-engine (Rust crate, only in `tools/lifter-check`, a developer's check never built for or shipped to players; removed with the Rust code in phase 1c, listed for the history) | 2.1.5 | GPL-2.0 |

The game is never distributed in any form: every player builds it locally with `dump2native setup` (`dump2native`; the launcher runs it). The **builder
package** (`scripts/make_package.py`) contains this source plus the tools above in `deps\` (llvm-mingw trimmed to x86_64,
Python with lz4 and Pillow, SDL3, Vulkan-Headers, `hl_glslang.dll`, the Microsoft Visual C++ runtime files that DLL
needs), with their licences in `licenses\` and `THIRD-PARTY-NOTICES.md`. `hl_glslang.dll` is the one program of ours
in it in compiled form (`runtime/vk_glslang_shim.c` linked with glslang and SPIRV-Tools); its corresponding source is
in the package itself (GPL-3.0 section 6), plus glslang 16.6.0's public source. A build with
llvm-mingw links parts of the MinGW-w64 runtime into `hotel-luigi-runtime.exe` and `launcher.exe`; the build copies the
runtime's notices (`COPYING.MinGW-w64-runtime.txt`, from the toolchain's `x86_64-w64-mingw32/share/mingw32/`) beside
them.

## Not included

No code, data, assets, icons, fonts, firmware or keys of Nintendo, PlatinumGames or SEGA, and nothing generated from
them. Names of SDK functions and addresses used for interoperability appear in comments and in
`lm3/lifter/sdklift_roots.txt`. `dump2native/src/game.cpp` and `game.h` (earlier `games/lm3/hlbuild/mod.rs`, Rust) hold SHA-256 hashes and sizes of the supported version's files, to
check a player's dump before building.
<!-- OPEN before publishing (notes/release-audit.md section 5): confirm with the ssbu-recomp author how they want to be
     credited (no per-file copyright lines upstream); confirm the suyu revision mx_ops.h came from (ssbu-recomp's
     gen_mxops.py). -->
