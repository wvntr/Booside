# Booside

A static recompilation of **Luigi's Mansion 3** (Nintendo Switch™) **with minimum slop as possible**.
This project aims to translate the game's ARM64 code to C, compile and run it on a native runtime that uses **Vulkan** as the GFX API and **SDL3** for handling input, audio output and the window. 
The features were only meant for Windows at the moment, but there WILL be versions for Linux and macOS in the future (*if Nintendo doesn't kill me and my family or something...*).

> [!WARNING]
> This is NOT an emulator and you need your own purchased copy! No game files are distributed in this repository.

## A quick message from me and what you can expect from this project!
> Hii!! I really hope you have fun while using this! I'm literally ADDICTED to Luigi's Mansion 3 since 2021 and the rest of the franchise since I was 4 (yep im not kidding) and seeing THIS being possible is surprising, so I feel almost obligated to enhance the original project *(and de-slopify...)* and offer a taste of a truly minimalistic and smooth experience, finally, without an emulator.
> 
> I improved a lot of mechanics based on some personal preferences that I noticed over the past 5 years of playing, but I think a large part of the community ALSO gets bothered by this, the changes don't affect the story or gameplay and were just adaptations to the faster pace of KBM movements, which are way more accessible and precise than the joystick.
>
> I can't test the gameplay with a controller as I don't have a compatible one, so I really appreciate any feedback, since Booside is a project driven purely by my passion and I ALSO play using it most of the time, so expect some pretty active development.

---

## Booside-EXCLUSIVE features:
- **TRULY Native Mouse Input:** Exactly! You can aim the Poltergust and Flashlight at ANY speed without the slow and annoying emulated joystick acceleration, go crazy with Luigi and use your skills FOR REAL, nothing can stop you now! The aim works with a depth system related to your cursor, Luigi will aim in the exact object your cursor is pointing at in the 3D space when using the Poltergust or the Strobulb, there's a lot of logic behind this thing if you want to read about:
  - Luigi and Gooigi are ignored by the aim, the cursor will basically point at whatever's behind them.
  - No need to panic if money drops gets behind something because the aim prioritizes them, making it ignore the wall in front of the drops.
  - The aim is automatically disabled if you're sucking up a ghost or pulling stuff that needs **E**, you pull them normally with your movement keys, like usual, but things that use the aim will still be... "aimable" (like pumpkins). It also turns off on doors, cutscenes, dialogs and the Virtual Boo.
  - The mouse sensitivity and invert options were removed because the aim is literally based on your raw input and your OS preferences for your mouse.
- **Crosshair:** Your cursor becomes a "ring" thingy that changes size based on the depth of what your cursor is hitting in the 3D space, it also turns yellow if you point at something that is collectable, like money, because you know, it's cool. The ring also opens up when you use the Poltergust, fills up if you are charging the Strobulb or flashes when you use the flash, goes rainbow with the Dark-Light and turns green when you're playing as Gooigi, it makes the game look like an official port or something (also I made a ring because the original cursor of the VirtualBoo map is the ring in question).
- **REAL 60 FPS:** YESSS YOU HEARD IT RIGHT (or read, idk)!! Luigi, the ghosts and the physics can run at 60 updates/s instead of the original 30, so now you can say "bye bye" to your 60FPS mod and the feeling of input lag when running the game at 60FPS, but please note that ONLY the 60FPS option adapts the simulation speed, 90FPS and above still keep the simulation speed at 30FPS.
- **Less CPU usage at 60 FPS:** I swear this was the WORST thing that I've ever seen, but now the threads sleep while they wait for each other instead of burning a WHOLE core. Also, personally, I measured an incredible CPU latency decrease from 36ms -> **24ms** on my machine.
- **Movement Enhancements:** The game has been heavily adapted for a better experience on Keyboard & Mouse (KBM), such as:
  - Luigi can strafe/counter-strafe faster than on console, this suits better the fast KBM movement compared to the more "physical/fingery" joystick one.
  - Luigi also starts walking and turns around 2x faster on KBM.
  - Luigi now opens doors 1.3x faster than originally, don't worry, the animation still looks natural.
  - The pause menus are 1.8x faster too because OH MY GOD THESE MENUS ARE **SO** SLOW.
  - Luigi can run at any time by pressing **SHIFT**, also, you can change this keybind if you want.
  - Every one of these can be turned on or off in the **Enhancements** tab of the settings menu, and most options don't need a restart anymore.
- **Native resolution option:** For weird alien resolution monitors, the game renders at your monitor's own height.
- **TRULY Native KBM Keybinds:** That's right, even your keyboard controls aren't emulated, which means you can map a dedicated keybind for each action without the game using 1 button for more than 1 action.
  - You can press **E** to interact with something (like a door), if you aren't in the range of an interaction, Luigi will use Strobulb.
  - Pressing **Space** uses the Poltergust burst, but you can also use the original button combo.
  - Pressing **Esc** while on gameplay will open the pause menu, if you press it while on a menu it act as a *Back* action. It also works in the elevator and some other scripted scenes now, for some reason the game was ignoring it.
  - You can change all these settings in the settings menu by pressing `F1` in-game.
- **NO slop:** This project aims to make the game run with the minimum necessary, which means it won't focus on style, the in-game options is literally just an ImGui interface and the logs only print the necessary for genuine debugging, print and info style was borrowed from Ryujinx by the way.
  - Everything you read HERE was written by ME, not an AI, so any part of code that doesn't have comments was written by me, the original vibecoded stuff is untouched.
  - The original AI-slop launcher is GONE, Booside only uses ImGui and that's it, I really don't wanna make things complex, I know you just want to play and have fun.
  - The settings menu (F1 to open it by the way) is now a simple ImGui interface with everything you need.
  - The logs have a standalone window and closing it won't close the game anymore, I also removed a lot of garbage that was useless for debugging or even reading.
  - The performance overlay is a small box with the FPS, frametime, simulation speed and a frametime graph.
  - Removed around 240 AI-written comments (💔), more than A THOUSAND (🥀) debug `printf`s and A LOT of unused code, this was PAINFUL.
  - The build tool (now called `dump2native` because it's cool) was rewritten from Rust to C++, so you don't need Rust anymore if you want to build it yourself AND because we don't need another AI-made Rust app.
  - Everything for Linux and macOS was removed along with A LOT of dead code, support will be re-added in future updates as I organize the project and make it humanly readable and workable.

---

### **Inherited from the [original repository](https://github.com/Zexyen/Hotel-Luigi):**
- **Above 30 FPS:** That's right! You can set your max FPS up to 240, but please note that above ~80 FPS the simulation goes back to its native 30 steps per second (the image and the camera still follow your FPS), the game speed is always 1x.
- **Any Aspect Ratio:** You can play the game natively at any aspect ratio, we support widescreen, ultrawide and custom ones!
- **Internal Resolution:** If you have a budget GPU, this is your lucky day! You can change the game resolution multiplier starting from 0.25x with a maximum of 3x.
- **Upscaling:** Of course there are upscalers, you can use basically any of the popular ones, like FSR 3.1 (Any GPU), DLSS (any RTX card, DLSS Frame Generation needs an RTX 40xx or newer), FSR 4 (RX 9000 series or newer), XeSS (Any GPU). Please note that if you choose any other upscaler other than FSR 3.1, you need the vendor's DLLs, you can download them in the **Extras** tab of `booside.exe` after you agree with the license, but you can bring your own if you prefer!
- **HDR** and **Surround 5.1** support!
- **Synced cutscenes:** Stuttering won't make the audio desync anymore.
- **Controllers:** You can play on literally anything, controllers like Xbox™, PlayStation™, Nintendo Switch™ or simply keyboard and mouse, with matching button prompts, gyro, rumble and remapping.
- **Mods:** You can add any mods you'd like! Just bring your `.pchtxt` / `.ips` code patches and `romfs/` folders.
- **And more:** You can press `F1` to open the settings menu at any time, enable/disable performance overlays, enable/disable the in-game HUD, choose between various languages and the MOST important... a Discord Rich Presence!!! YEAH!!!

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
2. Run `booside.exe`, select your dump folder or your `.xci` / `.nsp` / `.nup` file (with the update and the `prod.keys` if it needs them) and press **Build**, **it may take a while and the time it takes can vary a lot, as it depends heavily on your CPU (my i7 11800H took around ~5 minutes, for example)**. Also, don't panic if you close it in the middle of the build, it resumes!
3. Press **Play** and have fun! You can also start it with `--play` to skip this window and go straight to the game.

> [!TIP]
> If you want to place your files somewhere else, you can use `--data <folder>` or `HL_DATA`.

---

## Code

| Path | Description |
|---|---|
| [`menu/`](menu) | It's the Booside main window |
| [`runtime/`](runtime) | Shenanigans to run the translated game on PC with compatible SFX, GFX & input.  |
| [`lm3/`](lm3) | Code and lists made for Luigi's Mansion 3 only, it's probably the biggest folder |
| [`dump2native/`](dump2native) | `dump2native` is the system that makes the game native... duh, you should start reading file names, silly. |
| [`config/`](config) | All the default settings |
| [`scripts/ghidra/`](scripts/ghidra) | Ghidra (Java) scripts for reverse engineering |

Building `dump2native` and `booside.exe`:

```powershell
cmake -S dump2native -B dump2native/build-cpp -G Ninja
cmake --build dump2native/build-cpp
```

---

## Credits and license

GPL-3.0 ([`LICENSE`](LICENSE)). Built on [Hotel Luigi](https://github.com/Zexyen/Hotel-Luigi) and
[Witch Time](https://github.com/Zexyen/Witch-Time) by Zexyen; the runtime and lifter come from
[ssbu-recomp](https://github.com/Denkishi/ssbu-recomp) by Denkishi, by way of B2recomp by
[K0NL](https://github.com/K0NL). Full list in [`NOTICE.md`](NOTICE.md).

Not affiliated with Nintendo™ or Next Level Games™. The *Luigi's Mansion* franchise and Nintendo Switch™ are properties of Nintendo™.

---

goo goo da da im silly
