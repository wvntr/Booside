# Booside

A static recompilation of **Luigi's Mansion 3** (Nintendo Switch™) **with minimum slop as possible**.
This project aims to translate the game's ARM64 code to C, compile and run it on a native runtime that uses Vulkan as the GFX API and SDL3 for handling input, audio output and the window.

Windows only.

> Also, I really hope you have fun while using this! I've been playing Luigi's Mansion 3 since 2021 and seeing THIS being possible is surprising, so I feel almost obligated to enhance the original project *(and de-slopify...)* and offer a taste of a truly minimalistic and smooth experience, finally, without an emulator.

> [!WARNING]
> This is NOT an emulator and you need your own legit copy of the game! No game files are distributed in this repository.

---

## Enhancements

- **Above 30 FPS:** That's right! You can set your max FPS up to 240, but please note that the game speed and physics will stay at its native 30 FPS, otherwise, the game would run above 1x speed. 
- **Any Aspect Ratio:** You can play the game natively at any aspect ratio, we support widescreen, ultrawide and custom ones!
- **Internal Resolution:** If you have a budget GPU, this is your lucky day! You can change the game resolution multiplier starting from 0.25x with a maximum of 3x.
- **Upscaling:** Of course there are upscalers, you can use basically any of the popular ones, like FSR 3.1 (Any GPU), DLSS (any RTX card, DLSS Frame Generation needs an RTX 40xx or newer), FSR 4 (RX 9000 series or newer), XeSS (Any GPU). Please note that if you choose any other upscaler other than FSR 3.1, you need the vendor's DLLs, the launcher will download them after you agree with the license, but you can bring your own if you prefer!
- **HDR** and **Surround 5.1** support!
- **Controllers:** You can play on literally anything, controllers like Xbox™, PlayStation™, Nintendo Switch™ or simply keyboard and mouse, with matching button prompts, gyro, rumble and remapping.
- **Mods:** You can bring any mods you'd like! Just bring your `.pchtxt` / `.ips` code patches and `romfs/` folders.
- **And more:** You can press `F1` to open the settings menu at any time, enable/disable performance overlays, enable/disable the in-game HUD, choose between 13 languages and the MOST important... a Discord Rich Presence!!! YEAH!!!

---

## Game Files

ONLY **v1.4.0** works (title `0100DCA0064A6000`, build ID `79e5950ffa85acf6`), if you use anything different than the supported build, you will be awarded with an error!

To be able to play the game with Booside, you need the following files, so, here's your shopping list:
- Luigi's Mansion 3 Base Game (`.nsp` or `.xci`)
- Luigi's Mansion 3 Update v1.4.0 (`.nsp`)
- Your Nintendo Switch™ `prod.keys`.

You can give Booside your game in one of these ways:

- An `.xci` or `.nsp`, your `prod.keys` and the 1.4.0 update `.nsp` if you didn't update the base game.
- The `exefs/` & `romfs/` folders (about ~7.5 GB). You can get them with an emulator capable of extracting the game files (for example: Ryujinx), your keys are required for this method.
- A `.nup` made with [NUP](https://github.com/a55uka/nup), your keys are not required for this method.

> [!NOTE]
> `.nsz` and `.xcz` files won't work, you'll need to decompress them.

---

## Playing

Alright, that's the fun part, and it's pretty simple, just follow these steps and you're done!

1. Download the latest release from the [releases page](https://github.com/wvntr/Booside/releases) and unzip.
2. Run `booside.exe`, select your dump folder (the launcher only takes extracted folders) and start the compilation, **it may take a while and the time it takes can vary a lot, as it depends heavily on your CPU (my i7 11800H took around ~5 minutes, for example)**. Also, don't panic if you've closed the launcher, it resumes!
3. Have fun! You can also pass the `--play` flag before starting it to skip the launcher.

If you have an `.xci` / `.nsp` instead, run this once to build from it:

```powershell
.\booside.exe --prepare --dump=game.xci --update=update.nsp --keys=prod.keys
```

> [!TIP]
> If you want to place your files somewhere else, you can use `--data <folder>` or `HL_DATA`.

---

## Code

| Path | Description |
|---|---|
| [`tools/hlbuild/`](tools/hlbuild) | Build tools (unpacks, checks, translates, compiles and links) |
| [`runtime/`](runtime) | The native thingies |
| [`games/lm3/`](games/lm3) | Game-related stuff |
| [`launcher/`](launcher) | Launcher and Libs |
| [`config/`](config) | Default Settings |
| [`tests/`](tests) | Tests, they're garbage if you just want to play. |

Build tool tests:

```powershell
cmake -S tools/hlbuild -B tools/hlbuild/build-cpp -G Ninja -DCMAKE_CXX_COMPILER=g++ -DCMAKE_C_COMPILER=gcc
cmake --build tools/hlbuild/build-cpp
ctest --test-dir tools/hlbuild/build-cpp --output-on-failure
```

The manual test list is in [docs/TESTING.md](docs/TESTING.md).
---

## Credits and license

GPL-3.0 ([`LICENSE`](LICENSE)). Built on [Hotel Luigi](https://github.com/Zexyen/Hotel-Luigi) and
[Witch Time](https://github.com/Zexyen/Witch-Time) by Zexyen; the runtime and lifter come from
[ssbu-recomp](https://github.com/Denkishi/ssbu-recomp) by Denkishi, by way of B2recomp by
[K0NL](https://github.com/K0NL). Full list in [`NOTICE.md`](NOTICE.md).

Not affiliated with Nintendo™ or Next Level Games™. The *Luigi's Mansion* franchise and Nintendo Switch™ are properties of Nintendo™.

---

goo goo da da im silly
