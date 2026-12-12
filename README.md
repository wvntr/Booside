# Booside

Booside is a static recompilation tool for the game **"Luigi's Mansion 3"** (Nintendo Switch™), translating and compiling its code from ARM64 -> C.
The game runs with a native runtime using DirectX 12 for rendering and SDL3 for dealing with audio, windows and input.

Only Windows is supported and tested.

> [!WARNING]
> This project is NOT an emulator and does not distribute any of the game's files.

## Enhancements

- **High FPS:** Up to "240" FPS, but the game speed and physics will always be 30 FPS, because of this, you might have the feeling of "high latency" or "fake frames".
- **Aspect Ratios:** That's right! You can play the game on your monitor's aspect ratio, it also supports widescreen and custom aspect ratios.
- **Internal Resolution:** You can change the game's internal resolution starting from 0.25x to 3.0x, the default value for this is 1.0x! (dynamic resolution scaling needs to be disabled)
- **Upscaling & Frame Generation (experimental):** You can use FSR 3.1 on ANY GPU, with no need to download DLLs, you can also choose other technologies, like DLSS (*RTX cards only*), FSR 4, Intel XeSS Super Resolution and frame generation. (You need to agree with the vendor's license before downloading them, you can bring your own DLLs too!)
- **HDR:** automatic HDR10 / scRGB output following your desktop HDR setting (`hdr`, default `auto`), with configurable white level and peak brightness
- **Controllers and prompts:** auto-switching Xbox, PlayStation, Switch, and keyboard/mouse prompts (`button_prompts`), Nintendo or Xbox / PlayStation face buttons (`layout`), adjustable stick dead zone (`deadzone`), X/Y camera axis inversion (`invert_camera_x`, `invert_camera_y`), rumble and gyro support, and remappable pads and keys
- **In-game settings & performance overlay:** press `F1` (or `Start + Select` on controller 1) to adjust settings in-game or toggle the FPS/frame-time overlay (`frame_time_overlay`)
- **HUD toggle:** hide health, money, and the map in the story for a clean picture (`hud = off`, default `on`); menus, prompts, and dialogue stay
- **5.1 surround sound:** the game's own 5.1 mix on a 5.1 or 7.1 output (`audio_output = surround`, default `stereo`), in the launcher, `F1` settings menu, or `config/graphics.ini`
- **Language selection:** follows your system language by default (`language = auto`), or choose any of the game's 13 supported languages (including Spanish for Spain and Latin America) in the launcher, `F1` settings menu, `config/graphics.ini`, or `HL_LANGUAGE`
- **Mods:** emulator-style code patches (`.pchtxt`, `.ips`) applied at build time and data mods (`romfs/` folders) loaded at startup
- **Discord Rich Presence:** shows your current floor, room, and money when Discord is running (`HL_DISCORD=0` disables it; `HL_DISCORD_APP_ID=<id>` uses a custom Discord app)

## How to dump your copy of the game

The simplest is a `.nup` of your copy, made with [NUP](https://github.com/a55uka/nup): it is unencrypted, so no keys are needed, and it can hold the 1.4.0 update too (or give the update as a second `.nup`: `--dump game.nup --update update.nup`).

Or your console's packages and keys:

```text
game.xci or game.nsp     the base game (1.0.0 is fine; merged base + 1.4.0 packages work too)
update.nsp               the 1.4.0 update (v327680; omit if your package is already 1.4.0 or merged)
prod.keys                your console's keys, used to read both
title.keys               only for a package with a console-personalised ticket (--title-keys, or put it beside prod.keys)
```

or a single folder with the decrypted, extracted contents of your copy:

```text
<dump>/
  exefs/    main, sdk, subsdk1, main.npdm (plus optional rtld)   (decrypted NSOs and NPDM)
  romfs/    *.pkz, movie/, ...                                   (239 files, ~7.5 GB)
```

Only **version 1.4.0** is supported (title `0100DCA0064A6000`, `main` build ID `79e5950ffa85acf6`, nnSdk 7.3.2). The
`verify` step checks ExeFS SHA-256 hashes and the RomFS manifest and reports anything that differs. Packages are
unpacked into `build/dump` first (a few seconds) and then moved into `targets/`; your keys are read in place and never
copied. Compressed packages (`.nsz`, `.xcz`) are not supported—decompress them first.

The game is not distributed here in any form, and will not be. Do not ask for it in issues.

## Play

Release archives bundle everything needed to build and play (the launcher, `hlbuild`, the prebuilt runtime, `clang`,
and `lld`), so no compiler or Python installation is required.

1. Download the archive for your OS from the [releases page](https://github.com/Zexyen/Hotel-Luigi/releases):
   - **Windows:** unpack the `.zip` and run `hotel-luigi-game.exe`.
2. Point the launcher at your extracted dump folder and start the build. The build has five stages (compiling is the
   longest) and is resumable—closing the launcher keeps completed work.
3. Once built, play directly from the launcher (or pass `--play` to skip the launcher screens, e.g. for Steam or
   Playnite shortcuts). Settings, mods, and self-updates are available in the launcher.

> **Building from `.xci` / `.nsp`:** the launcher's setup screen currently takes an
> extracted dump folder. To build from packages, run the headless prepare step once from a terminal in the release
> folder, then start the launcher as usual:
>
> ```sh
> # Windows
> hotel-luigi-game.exe --prepare --dump=game.xci --update=update.nsp --keys=prod.keys
> ```

### Where files are stored

- **Unpacked release folder:** the build (~8–9 GB including game data), `config/`, `mods/`, saves (`build/userdata`),
  caches, and logs (`build/run`) live inside the release folder.
- **Custom location:** pass `--data <folder>` (or set `HL_DATA=<folder>`) every time you start the launcher to keep all
  writable files in that folder instead.

## Layout

| Path | What |
|---|---|
| [`tools/hlbuild/`](tools/hlbuild) | Rust build tool: package unpacking, dump verification, NSO-to-ELF, mod patching, ARM64 lifter, compile, link |
| [`runtime/`](runtime) | Native runtime: OS/SDK services, NVN-to-Vulkan renderer, audio, input, and the in-game PC settings menu |
| [`games/lm3/`](games/lm3) | Game-specific code: supported version hashes, patches, imports, button prompts, debug menu, Discord presence |
| [`launcher/`](launcher) | Desktop launcher (C++, SDL3 + RmlUi) |
| [`config/`](config) | Default `graphics.ini` and `controllers.ini` (every key is documented inline) |
| [`tests/`](tests) | Standalone runtime unit tests (no game dump needed) |
| [`tools/lifter-check/`](tools/lifter-check) | Developer verification of the ARM64 lifter against Unicorn |
| [`scripts/`](scripts) | Headless scripted playtest and Ghidra export scripts |
| [`docs/TESTING.md`](docs/TESTING.md) | Test matrix, debug menu (`LM3_DEBUG=1`), and pass criteria |

## Testing

Without a game dump:

```sh
cargo test --release --manifest-path tools/hlbuild/Cargo.toml
```

Additional standalone C tests in `tests/` and the Unicorn lifter check in `tools/lifter-check/` are listed in
[`.github/workflows/hlbuild.yml`](.github/workflows/hlbuild.yml).

With a built game, `scripts/playtest.sh <name> 300` runs a headless scripted playthrough from the title screen into the
hotel lobby and reports frame times and screenshots. See [docs/TESTING.md](docs/TESTING.md) for the full test matrix and
pass criteria.

## Credits and licence

GPL-3.0 ([`LICENSE`](LICENSE)). The runtime and lifter descend from [ssbu-recomp](https://github.com/Denkishi/ssbu-recomp)
by Denkishi, by way of B2recomp by [K0NL](https://github.com/K0NL) and
[Witch Time](https://github.com/Zexyen/Witch-Time), whose shared base this repository is built on.
[`NOTICE.md`](NOTICE.md) lists copied files, origins, licences, and third-party components.

Not affiliated with or endorsed by Nintendo or Next Level Games. *Luigi's Mansion* is a trademark of Nintendo. This
repository contains no code, data, assets, or keys of theirs.
