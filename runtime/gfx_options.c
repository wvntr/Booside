/* Track O (options), first set (track V session 4): config\graphics.ini.
 *
 * Path: HL_GRAPHICS_CONFIG=<file> when set; else graphics.ini beside the file HL_CONFIG names (HL_CONFIG is the
 * path of controllers.ini, nnpad_sdl.c); else <exe folder>\..\config\graphics.ini. Written with the defaults and their
 * documentation when it does not exist, brought up to a new version's by gfx_ini_refresh when it does.
 * Read ONCE at start (the window, the device and the swapchain are made from it).
 * Environment switches of the test scripts (HL_RENDERER, HL_VK_DEVICE, HL_VK_PRESENT) win over the file.
 * The controllers.ini reader of nnpad_sdl.c is built around its device sections and is not reusable here: this file has
 * its own 30-line reader (key = value, ';' or '#' comments, section headers ignored). */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx_options.h"
#include "console.h"
#ifndef L1_LATENCY_DEFAULT
#define L1_LATENCY_DEFAULT 0      /* track L1: normal (coordinator 2026-10-14); low is an option */
#endif
static int g_gfx_latency = L1_LATENCY_DEFAULT;      /* track L1: latency = normal 0 | low 1 | lowest 2 (display.c); read with gfx_latency() */
int gfx_latency(void) { gfx_options(); return g_gfx_latency; }

static const char *const k_default_ini =
"; graphics.ini: display and rendering options of the native build (read once at start by gfx_options.c).\r\n"
"; Delete the file to get it written again with these defaults. A line starting with ';' is a comment.\r\n"
"; A new version updates these comments and adds its new keys when the game starts. Your values stay; the file as it was\r\n"
"; goes to graphics.ini.bak, which is where your own comments are then.\r\n"
"; Every value below is the default; the defaults draw what the game draws on the console, but for deband (on).\r\n"
"\r\n"
"; renderer = vulkan | opengl\r\n"
";   vulkan: the default since 2026-10-09. opengl: the first renderer (NVIDIA only), kept as a fallback.\r\n"
"renderer = vulkan\r\n"
"\r\n"
"; window = windowed | borderless | fullscreen\r\n"
";   windowed:   a normal window with the client size below.\r\n"
";   borderless: no frame, covers the monitor the window is on (the desktop keeps its resolution).\r\n"
";   fullscreen: as borderless, and always on top. (Exclusive fullscreen with a mode change is not implemented.)\r\n"
"window = windowed\r\n"
"width = 1280\r\n"
"height = 720\r\n"
"\r\n"
"; vsync = auto | display | clock | off | on | mailbox      (Vulkan)\r\n"
";   auto:    the refresh rate of the monitor is measured at start. 60, 120, 240 Hz (within 1.1 %: 59.94, 119.88 too):\r\n"
";            as 'display', and checked every 5 s: when the game's speed leaves 60 +-1.1 % (a variable refresh rate:\r\n"
";            G-Sync / FreeSync), as 'clock' until the refresh is steady again. Any other rate (75, 100, 144, 165 Hz):\r\n"
";            as 'clock'. The log says which ('display:' lines).\r\n"
";   display: the game's frame clock IS the display's refresh (every refresh at 60 Hz, every second one at 120 Hz):\r\n"
";            each frame is on screen for exactly the same time. No tearing. The game runs at refresh / k frames per\r\n"
";            second (59.94 on a 119.88 Hz panel). Falls back to 'clock' when the rate is not a multiple of 60 at start;\r\n"
";            keeps the lock if the refresh drifts later (the game then runs slower or faster than real time).\r\n"
";   clock:   the program's own 60.000 Hz clock; a finished frame is shown at the next tick of that clock (mailbox when\r\n"
";            the GPU offers it, else FIFO: no tearing). On a display that is not 60 / 120 / 240 Hz some frames stay on screen\r\n"
";            one refresh longer than others: that cannot be avoided there.\r\n"
";   off:     immediate presentation as soon as a frame is ready, tearing allowed. Lowest latency. Still 60 frames per second.\r\n"
";   on:      the swapchain's own vertical sync (FIFO) next to the program's clock: two clocks, not recommended. (auto,\r\n"
";            display and clock use FIFO too on a GPU without mailbox, e.g. AMD on Windows.)\r\n"
";   mailbox: as clock; FIFO when the GPU has no mailbox.\r\n"
"vsync = auto\r\n"
"\r\n"
"; latency = normal | low | lowest      (track L1, input latency; Vulkan)\r\n"
";   normal:  the game is let go at the tick. (The game's picture is shown one frame sooner than before 2026-10-14 in\r\n"
";            every mode: it goes to the window as soon as the game has submitted it.)\r\n"
";   low:     the game is let go late in each frame, just in time for its picture to be ready for the next tick, so it\r\n"
";            reads the controller 2-5 ms later = closer to the screen. Same cadence; with four players a few more late frames.\r\n"
";   lowest:  as low, and the picture goes to the window as soon as it is ready (no wait for the tick): about 4 ms\r\n"
";            less again, but the frames are no longer all on screen for the same time (judder).\r\n"
"latency = normal\r\n"
"\r\n"
"; gpu = auto | <number> | <part of the name>      (Vulkan)\r\n"
";   auto: a discrete GPU first, then an integrated one. The log lists the devices with their numbers:\r\n"
";   'nvn_vk: device 0: ...'. Examples: gpu = 1      gpu = Intel      gpu = RTX\r\n"
"gpu = auto\r\n"
"\r\n"
"; console_mode = docked | handheld\r\n"
";   What nn::oe::GetOperationMode answers: docked, the game renders its scenes at 1920x1080; handheld, at 1280x720\r\n"
";   (lighter; a Steam Deck starts with it). resolution_scale multiplies either. Applies at the next start.\r\n"
"console_mode = docked\r\n"
"\r\n"
"; resolution_scale = 1.0\r\n"
/* PR #8 (stephenjayakar): the range goes above 1.0 (supersampling); capped at 2.0 there (review 2026-10-16), strong GPUs only */
/* [hotelluigi] issue 142: LM3's sizes (1920x1080); the measurements of 2026-10-25 are Witch Time's (docs/STATUS.md, "Resolution scale") */
";   Internal resolution scale, 0.25 to 3.0 (Vulkan only). 1.0 = the game's own size: 1920x1080 docked (handheld 1280x720):\r\n"
";   0.5 = 960x540 (640x360), 1.6 = 3072x1728 (2048x1152), 2.0 = 3840x2160 (2560x1440): drawn so, shown at the window's\r\n"
";   size (width / height above). Measured on an RX 9070 XT (2026-10-25): 59.6-59.9 fps in a fight at every one of\r\n"
";   them; 2.4 takes about 1 GB of video memory more. The first run at a scale other than 1.0 holds the loading screens\r\n"
";   for about two minutes once, while the shaders are translated for it.\r\n"
"resolution_scale = 1.0\r\n"
"\r\n"
"; shadow_scale = 1 | 2 | 4      (Vulkan)\r\n"
";   Shadow map resolution multiplier (1 = native, 2 = 2x high, 4 = 4x ultra). Scales the game's 16-bit depth\r\n"
";   shadow maps (128x128 to 2048x2048, clamped to the GPU's maxImageDimension2D). Higher values sharpen shadows\r\n"
";   at extra GPU and VRAM cost. Applies when the PC settings panel closes.\r\n"
"shadow_scale = 1\r\n"
"\r\n"
"; ray_tracing = off | path_tracing | hybrid      (Vulkan; experimental; applies at the next start)\r\n"
";   Hardware ray tracing (requires a Vulkan ray-query GPU).\r\n"
";   path_tracing: ray-traced direct light, bounce global illumination and reflections.\r\n"
";   hybrid: ray-traced ambient occlusion, shadows, bounce global illumination and reflections over the game's lighting.\r\n"
";   Press F6 while running to cycle modes live. The environment variable HL_RAY_TRACING overrides this key.\r\n"
"ray_tracing = off\r\n"
"\r\n"
"; shader_wait = hold | skip      (Vulkan)\r\n"
";   What happens when a draw needs a shader or pipeline that is not ready yet (mostly the first time something is shown\r\n"
";   on this PC). hold: the frame waits for it (a late frame, a correct picture). skip: in and around a fight the draw is\r\n"
";   left out until it is ready (no late frame; the object or effect is missing for some frames). The log counts both.\r\n"
"shader_wait = hold\r\n"
"\r\n"
"; shader_prepare = first_run | background | off      (Vulkan)\r\n"
";   Every shader of the game (shader.dat and the effect shaders, about 8,000 stages) is compiled ahead into ..\\cache\\vk.\r\n"
";   first_run: the first start on a GPU / driver shows PREPARING SHADERS NN % until it is done (once; ~20 s on 16 threads);\r\n"
";   background or off: no screen, prepared while the game runs at low priority (HL_VK_PREP=0 skips it).\r\n"
"shader_prepare = first_run\r\n"
"\r\n"
"; profile = custom | low\r\n"
";   custom: every key of this file as written. low: the set measured for a weak or integrated GPU (2026-10-12, Intel\r\n"
";   integrated: 4.2 ms of GPU time per fight frame instead of 9.0): resolution_scale = 0.5, the game's own texture\r\n"
";   filtering, vsync = clock, deband = off; those keys of the file are then not used. The log says which profile is active.\r\n"
"profile = custom\r\n"
"\r\n"
"; aspect = keep | stretch      (Vulkan)\r\n"
";   [Recomps#1] keep: the game's 16:9 picture keeps its shape; a wider or taller window (an ultrawide monitor in\r\n"
";   borderless or fullscreen mode) gets black bars at the sides or at the top and bottom. stretch: the picture fills\r\n"
";   the window whatever its shape.\r\n"
"aspect = keep\r\n"
"\r\n"
"; aspect_ratio = 16:9 | auto | <width>:<height>      (Vulkan; experimental; applies at the next start)\r\n"
";   The shape of the game's own picture. 16:9: as made (\"Fixed\" in the game's Options). auto: the monitor's shape\r\n"
";   (\"Unlocked\"). Or a shape: 21:9, 32:9, 16:10, 9:10 ... (or a number, 2.37). Wider than 16:9 shows more at the\r\n"
";   sides, narrower more above and below. A windowed game's window takes this shape (the height above, the width by\r\n"
";   it) and is made smaller when the screen has no room for it.\r\n"
"aspect_ratio = 16:9\r\n"
"\r\n"
"; hud_area = screen | 16:9      (with aspect_ratio wider than 16:9; at once)\r\n"
";   screen: the HUD's corners (health, gauges, score) at the screen's edges. 16:9: kept in a 16:9 area in the middle.\r\n"
"hud_area = screen\r\n"
"\r\n"
"; hud = on | off      (at once)\r\n"
";   off: no health, money or map on screen in the story. Menus, button prompts and talk stay.\r\n"
"hud = on\r\n"
"\r\n"
"; frame_time_overlay = off | on\r\n"
";   on: the frame rate and the average frame time of the last second at the top right of the picture (Vulkan), in\r\n"
";   the window title ('.. fps - 16.67 ms per frame') and as a 'frame-time:' line in the log. Also a row of the F1 menu.\r\n"
"frame_time_overlay = off\r\n"
"; menu_pause = on | off\r\n"
";   on: the game stops while the F1 window is open. off: it goes on.\r\n"
"menu_pause = on\r\n"
"\r\n"
"; frame_rate = 30 .. 960\r\n"
";   30: the game as made. 40 .. 960: the game's frame time and pacing follow this rate while game speed stays real time\r\n"
";   (down to 15 fps if hardware falls behind). Applies at the next start.\r\n"
"frame_rate = 30\r\n"
"\r\n"
"; model_lod = game | highest\r\n"
";   game: models lose detail with distance and far ones disappear, as on the console. highest: every model with detail\r\n"
";   levels stays at its finest and stays drawn far away; weaker GPUs may lose frame rate. Applies while the game runs.\r\n"
"model_lod = game\r\n"
"\r\n"
"; film_grain = on | off      (Vulkan)\r\n"
";   on: the game's moving noise over the picture. off: a clean picture; the vignette stays. Applies while the game runs.\r\n"
"film_grain = on\r\n"
"\r\n"
"; deband = on | off      (Vulkan; not on macOS yet)\r\n"
";   on: smooths the blocky colour bands of dark fog, glows and walls at the present (edges and texture are kept).\r\n"
";   off: the picture exactly as the game draws it. Applies while the game runs.\r\n"
"deband = on\r\n"
"\r\n"
"; upscaler = off | fsr3 | fsr3_quality | fsr3_balanced | fsr3_performance | fsr3_ultra_performance\r\n"
";            | dlaa | dlss_quality | dlss_balanced | dlss_performance | dlss_ultra_performance\r\n"
";            | fsr4 | fsr4_quality | fsr4_balanced | fsr4_performance | fsr4_ultra_performance\r\n"
";            | xess | xess_quality | xess_balanced | xess_performance | xess_ultra_performance      (Vulkan; experimental)\r\n"
";   fsr3: AMD FSR 3.1 as anti-aliasing at the internal resolution: jagged edges, shimmer and the screen-door of fading\r\n"
";   objects are smoothed over frames.\r\n"
";   fsr3_quality .. fsr3_ultra_performance: the scene is drawn smaller (1/1.5, 1/1.7, 1/2, 1/3 of the internal resolution\r\n"
";   across, never below 900p) and FSR 3.1 upscales it to the internal resolution: faster, a little softer. Above 900p only.\r\n"
";   dlaa / dlss_*: NVIDIA DLSS (RTX GPU, Windows or Linux; falls back to FSR 3.1). It needs NVIDIA's DLSS file beside\r\n"
";   booside(.exe), which is not shipped here: the launcher downloads it from NVIDIA's GitHub once you accept\r\n"
";   NVIDIA's licence (Settings > Upscaling > Get DLSS), or put your own copy there:\r\n"
";   nvngx_dlss.dll on Windows (from a game that has DLSS), libnvidia-ngx-dlss.so.<version> on Linux (NVIDIA's DLSS SDK).\r\n"
";   fsr4 / fsr4_*: AMD FSR 4 (Windows, RX 9000+ GPU; falls back to FSR 3.1). It needs amd_fidelityfx_loader_vk.dll and\r\n"
";   amd_fidelityfx_upscaler_vk.dll beside booside.exe, which are not shipped here: the launcher downloads them\r\n"
";   from AMD's GitHub once you accept AMD's licence (Settings > Upscaling > Get FSR 4), or put your own copies there (FSR SDK 2.4.0 or newer, or a Vulkan game that has FSR 4).\r\n"
";   xess / xess_*: Intel XeSS Super Resolution (Windows; best on Intel Arc, slower on other GPUs; falls back to FSR 3.1).\r\n"
";   It needs libxess.dll beside booside.exe, which is not shipped here: the launcher downloads it from Intel's\r\n"
";   GitHub once you accept Intel's licence (Settings > Upscaling > Get XeSS), or put your own copy there (the XeSS SDK's\r\n"
";   bin/libxess.dll, 2.0 or newer, or one from a game that has XeSS).\r\n"
";   An AppImage keeps these files in its data folder (the one with build/ in it), not beside the AppImage.\r\n"
";   Applies when the PC settings panel closes.\r\n"
"upscaler = off\r\n"
"\r\n"
"; sharpness = 0 .. 100      (Vulkan; with upscaler on; at once)\r\n"
";   RCAS sharpening after the upscaler (FSR 3, DLSS, FSR 4 or XeSS). 0 = off.\r\n"
"sharpness = 0\r\n"
"\r\n"
"; frame_generation = off | on      (Vulkan, Windows; experimental; needs upscaler on)\r\n"
";   Generates one picture between every two game frames (twice the frame rate on screen). Needs a 120 Hz display (or vsync off)\r\n"
";   and its files beside booside.exe (below).\r\n"
"frame_generation = off\r\n"
"\r\n"
"; frame_generator = fsr | dlss\r\n"
";   Whose frame generation makes the pictures, with its files beside booside.exe (Get FSR 4 and Get DLSS fetch them):\r\n"
";   fsr: AMD FidelityFX Frame Generation (amd_fidelityfx_loader_vk.dll + amd_fidelityfx_framegeneration_vk.dll).\r\n"
";   dlss: NVIDIA DLSS Frame Generation (nvngx_dlss.dll + nvngx_dlssg.dll, RTX 40 or newer).\r\n"
"frame_generator = fsr\r\n"
"\r\n"
"; frame_generation_hud = on | off\r\n"
";   on: passes a HUD-less copy of each frame so health bars and prompts stay sharp on generated frames.\r\n"
";   off: passes the finished frame only (try off if the HUD flickers).\r\n"
"frame_generation_hud = on\r\n"
"\r\n"
"; bc7_textures = off | on      (Vulkan, GPUs without ASTC)\r\n"
";   on: the game's ASTC textures come ready-made from build/cache/bc7 instead of being decoded on the CPU as they appear:\r\n"
";   less work for the CPU, and a sharper picture. The launcher makes that folder after a build, about 16 GB: 12 minutes on 4\r\n"
";   cores, roughly 25 on a Steam Deck. off, or a drive without the room: textures are decoded as they appear. Settings,\r\n"
";   Converted textures, Remove sets this to off and gives the space back. A mod's textures are always decoded.\r\n"
"bc7_textures = on\r\n"
"\r\n"
/* [Recomps#1] finding 147 */
"; hdr = auto | off | on      (Vulkan)\r\n"
";   auto: while HDR is on for the monitor the game is on (Windows' HDR switch; on Linux a Wayland desktop with HDR on),\r\n"
";   the picture goes out as HDR: the game's colours at the brightness below, and the bright parts of the scene (lights,\r\n"
";   fire, the sky) up to hdr_peak. Menus, the HUD and movies stay at hdr_paper_white. on: always. off: never.\r\n"
"hdr = auto\r\n"
"\r\n"
"; hdr_format = hdr10 | scrgb\r\n"
";   hdr10: 10 bits a colour, PQ, BT.2020 (what HDR monitors take). scrgb: 16-bit floating point, linear.\r\n"
"hdr_format = hdr10\r\n"
"\r\n"
"; hdr_paper_white = auto | 80 .. 1000\r\n"
";   How bright the game's white is with HDR on, in nits. auto: the desktop's brightness of SDR programs on that monitor\r\n"
";   (Windows: Settings > System > Display > HDR, 'SDR content brightness'), followed while the game runs.\r\n"
"hdr_paper_white = auto\r\n"
"\r\n"
"; hdr_peak = auto | 80 .. 10000\r\n"
";   How bright the brightest parts of the scene get with HDR on, in nits: your monitor's peak brightness. The game's own\r\n"
";   tone curve is kept up to where it starts to flatten, and from there it rises to this value instead of to white.\r\n"
";   At or below hdr_paper_white: nothing is brighter than white, as before 2026-11. auto: what the desktop says the monitor\r\n"
";   does (Linux), 1000 on Windows.\r\n"
"hdr_peak = auto\r\n"
"\r\n"
"; hdr_gamma = 2.2 | srgb\r\n"
";   How the game's colours are read with HDR on. 2.2: as an SDR monitor shows them (deep blacks). srgb: as Windows\r\n"
";   shows SDR programs in HDR (lighter dark parts).\r\n"
"hdr_gamma = 2.2\r\n"
"\r\n"
"; language = auto | en-US | en-GB | es | es-419 | fr | fr-CA | de | it | nl | ja | ko | zh-Hans | zh-Hant\r\n"
";   The game's language. auto follows your system display language. Applies at the next start.\r\n"
";   The environment variable HL_LANGUAGE=<code> overrides this key.\r\n"
"language = auto\r\n"
"\r\n"
"; audio_output = stereo | surround\r\n"
";   stereo: two channels, the game mixes its sound down itself. surround: the game's own 5.1 mix (front left and\r\n"
";   right, centre, subwoofer, rear left and right) goes to your 5.1 or 7.1 output; a stereo device gets it mixed\r\n"
";   down. Applies at the next start. The environment variable HL_AUDIO_CHANNELS=6 | 2 overrides this key.\r\n"
"audio_output = stereo\r\n"
"\r\n"
"; volume = 100      (0 .. 200, percent)\r\n"
";   100: the game's own level. Below: quieter, 0 is silent. Above: louder, and the loudest passages can distort.\r\n"
";   Applies while the game runs.\r\n"
"volume = 100\r\n";


#define GFX_LOW_SCALE 0.5f
#define GFX_LOW_SCALE_TEXT "0.50"
static GfxOptions g_opt;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static void trim(char *s) {
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    char *b = s;
    while (*b == ' ' || *b == '\t') b++;
    if (b != s) memmove(s, b, strlen(b) + 1);
}
static void opt_path(char *out) {
    const char *e = getenv("HL_GRAPHICS_CONFIG"), *c = getenv("HL_CONFIG");
    char tmp[MAX_PATH], exe[MAX_PATH];
    if (e && e[0]) { snprintf(out, MAX_PATH, "%s", e); return; }
    if (c && c[0]) {
        snprintf(tmp, sizeof tmp, "%s", c);
        char *s = strrchr(tmp, '\\'), *s2 = strrchr(tmp, '/');
        if (s2 > s) s = s2;
        if (s) { *s = 0; snprintf(out, MAX_PATH, "%s\\graphics.ini", tmp); } else snprintf(out, MAX_PATH, "graphics.ini");
        return;
    }
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    char *s = strrchr(exe, '\\'), *s2 = strrchr(exe, '/');      /* [witchtime] '/' on Linux: build/booside-runtime/../config was not a folder, the file was never read */
    if (s2 > s) s = s2;
    if (s) *s = 0;
    if (getenv("HL_DATA") && getenv("HL_DATA")[0]) snprintf(exe, sizeof exe, "%s/build", getenv("HL_DATA"));      /* the data folder's build/, where the runtime is (in the launcher's process too) */
    snprintf(tmp, sizeof tmp, "%s\\..\\config\\graphics.ini", exe);
    if (!_fullpath(out, tmp, MAX_PATH)) snprintf(out, MAX_PATH, "%s", tmp);
}
static int is_steam_deck(void) {
#ifdef __linux__
    const char *e = getenv("SteamDeck");
    if (e && !strcmp(e, "1")) return 1;
    FILE *f = fopen("/sys/devices/virtual/dmi/id/board_name", "rb");
    if (f) {
        char buf[64] = {0};
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        if (n > 0 && (!strncmp(buf, "Jupiter", 7) || !strncmp(buf, "Galileo", 7))) return 1;
    }
#endif
    return 0;
}
static const char *const k_upscaler[21] = {"off", "fsr3", "fsr3_quality", "fsr3_balanced", "fsr3_performance", "fsr3_ultra_performance",
        "dlaa", "dlss_quality", "dlss_balanced", "dlss_performance", "dlss_ultra_performance",
        "fsr4", "fsr4_quality", "fsr4_balanced", "fsr4_performance", "fsr4_ultra_performance",
        "xess", "xess_quality", "xess_balanced", "xess_performance", "xess_ultra_performance"};
static int upscaler_of(const char *v) {      /* [witchtime] issue 118: GfxOptions.upscaler; an unknown value is off */
    for (int i = 1; i < 21; i++) if (!_stricmp(v, k_upscaler[i])) return i;
    return 0;
}
static float sharpness_of(const char *v) { float f = (float)atof(v); return f > 100 ? 100 : f > 0 ? f : 0; }
static int framegen_of(const char *v) { return !_stricmp(v, "fsr") ? 1 : !_stricmp(v, "dlss") ? 2 : !_stricmp(v, "test") ? 3 : 0; }      /* [witchtime] GfxOptions.frame_gen (test: HL_FRAMEGEN only) */
static int ray_tracing_of(const char *v) { return !_stricmp(v, "path_tracing") || !_stricmp(v, "pt") || !_stricmp(v, "on") || !strcmp(v, "1") ? 1 : !_stricmp(v, "hybrid") || !strcmp(v, "2") ? 2 : 0; }      /* [hotelluigi] GfxOptions.ray_tracing */
static BOOL CALLBACK opt_load(PINIT_ONCE once, PVOID arg, PVOID *ctx) {
    (void)once; (void)ctx;
    GfxOptions *o = arg ? (GfxOptions *)arg : &g_opt;      /* [witchtime] arg: gfx_option_set reads the file again into a copy */
    int written = 0, unknown = 0;
    memset(o, 0, sizeof *o);
    o->bc7_textures = 1;                       /* #54: a graphics.ini from before the key */
    o->aniso = 16; o->texture_lod_bias = -1.0f;      /* [witchtime] fixed at the sharpest since 2026-11-10: no keys, no menu rows (profile = low and HL_TEXTURE_LOD_BIAS still change them) */
    o->width = 1280; o->height = 720; o->scale = 1.0f; o->shadow_scale = 1.0f; o->volume = 1.0f; o->present = 5;      /* vsync = auto when the key is missing (track V session 14) */
    opt_path(o->path);
    if (!arg && !getenv("HL_GRAPHICS_CONFIG") && !getenv("HL_CONFIG")) gfx_ini_refresh(o->path);      /* [witchtime] a test's file stays as it is */
    FILE *f = fopen(o->path, "rb");
    if (!f) {
        char b[MAX_PATH];
        snprintf(b, sizeof b, "%s", o->path);
        for (char *p = b + 3; *p; p++) if (*p == '\\' || *p == '/') { *p = 0; CreateDirectoryA(b, NULL); *p = '\\'; }
        if ((f = fopen(o->path, "wb")) != NULL) {
            const char *dock = is_steam_deck() ? strstr(k_default_ini, "\nconsole_mode = docked") : NULL;
            if (dock) {
                fwrite(k_default_ini, 1, (size_t)(dock - k_default_ini), f);
                fputs("\nconsole_mode = handheld", f);
                fputs(dock + strlen("\nconsole_mode = docked"), f);
                printf("graphics options: Steam Deck detected on first run: defaulting console_mode = handheld (720p internal)\n");
            } else fwrite(k_default_ini, 1, strlen(k_default_ini), f);
            fclose(f); written = 1;
        }
        f = fopen(o->path, "rb");
    }
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
        char *eq, *key = line, *val;
        trim(line);
        if (!line[0] || line[0] == ';' || line[0] == '#' || line[0] == '[' || !(eq = strchr(line, '='))) continue;
        *eq = 0; val = eq + 1;
        trim(key); trim(val);
        if (!_stricmp(key, "renderer")) o->renderer = !_stricmp(val, "opengl") || !_stricmp(val, "gl");
        else if (!_stricmp(key, "window")) o->window_mode = !_stricmp(val, "borderless") ? 1 : !_stricmp(val, "fullscreen") ? 2 : 0;
        else if (!_stricmp(key, "width")) { int v = atoi(val); if (v >= 320 && v <= 16384) o->width = v; }
        else if (!_stricmp(key, "height")) { int v = atoi(val); if (v >= 180 && v <= 16384) o->height = v; }
        else if (!_stricmp(key, "vsync")) o->present = !_stricmp(val, "on") ? 1 : !_stricmp(val, "off") ? 2 : !_stricmp(val, "mailbox") ? 3 : !_stricmp(val, "display") ? 4 : !_stricmp(val, "auto") ? 5 : 0;
        else if (!_stricmp(key, "gpu")) { if (_stricmp(val, "auto")) snprintf(o->gpu, sizeof o->gpu, "%s", val); }
        else if (!_stricmp(key, "console_mode")) o->handheld = !_stricmp(val, "handheld");
        else if (!_stricmp(key, "resolution_scale")) { float v = (float)atof(val); if (v > 0) o->scale = v; }
        else if (!_stricmp(key, "shadow_scale")) { float v = (float)atof(val); if (v >= 1.0f && v <= 4.0f) o->shadow_scale = v; }
        else if (!_stricmp(key, "ray_tracing")) o->ray_tracing = ray_tracing_of(val);      /* [hotelluigi] experimental hardware ray tracing */
        else if (!_stricmp(key, "anisotropic_filtering") || !_stricmp(key, "texture_lod_bias")) { }      /* [witchtime] keys of older files: not used any more */
        else if (!_stricmp(key, "menu_pause")) o->menu_runs = !_stricmp(val, "off");
        else if (!_stricmp(key, "frame_time_overlay")) o->overlay = !_stricmp(val, "on") || !strcmp(val, "1");
        else if (!_stricmp(key, "profile")) o->profile = !_stricmp(val, "low");
        else if (!_stricmp(key, "shader_wait")) o->shader_skip = !_stricmp(val, "skip");
        else if (!_stricmp(key, "latency")) g_gfx_latency = !_stricmp(val, "lowest") ? 2 : !_stricmp(val, "low") ? 1 : 0;      /* track L1 (display.c latency_mode) */
        else if (!_stricmp(key, "model_lod")) o->model_lod_high = !_stricmp(val, "highest");      /* [witchtime] issue 86 */
        else if (!_stricmp(key, "film_grain")) o->no_film_grain = !_stricmp(val, "off");      /* [witchtime] issue 86 */
        else if (!_stricmp(key, "deband")) o->no_deband = !_stricmp(val, "off");      /* [moonriver] issue 74 */
        else if (!_stricmp(key, "upscaler")) o->upscaler = upscaler_of(val);      /* [witchtime] issue 118 */
        else if (!_stricmp(key, "sharpness")) o->sharpness = sharpness_of(val);
        else if (!_stricmp(key, "frame_generation_hud")) o->frame_gen_no_hud = !_stricmp(val, "off");
        else if (!_stricmp(key, "frame_generation")) { int k = framegen_of(val); o->frame_gen_on = !_stricmp(val, "on") || k == 1 || k == 2; if (k == 1 || k == 2) o->frame_gen_kind = k; }
        else if (!_stricmp(key, "frame_generator")) { int k = framegen_of(val); if (k == 1 || k == 2) o->frame_gen_kind = k; }
        else if (!_stricmp(key, "aspect")) o->aspect_stretch = !_stricmp(val, "stretch");      /* [Recomps#1] */
        else if (!_stricmp(key, "shader_prepare")) o->shader_prepare = !_stricmp(val, "background") ? 1 : !_stricmp(val, "off") ? 2 : 0;
        else if (!_stricmp(key, "frame_rate")) { int v = atoi(val); o->frame_rate = v < 30 ? 30 : v > 960 ? 960 : v; }      /* [lm3] 30 .. 960 (lm3_imports.c lm3_image_options, display.c display_set_interval) */
        else if (!_stricmp(key, "hdr")) o->hdr = !_stricmp(val, "off") ? 1 : !_stricmp(val, "on") ? 2 : 0;      /* [Recomps#1] finding 147 */
        else if (!_stricmp(key, "hdr_format")) o->hdr_scrgb = !_stricmp(val, "scrgb");
        else if (!_stricmp(key, "hdr_paper_white")) { float v = (float)atof(val); o->hdr_paper_white = v >= 80.0f && v <= 1000.0f ? v : 0.0f; }      /* auto, or a value out of range */
        else if (!_stricmp(key, "hdr_gamma")) o->hdr_srgb = !_stricmp(val, "srgb");
        else if (!_stricmp(key, "hdr_peak")) { float v = (float)atof(val); o->hdr_peak = v >= 80.0f && v <= 10000.0f ? v : 0.0f; }      /* [witchtime] auto, or a value out of range */
        else if (!_stricmp(key, "cutscene_fps")) { }      /* older files: unused by LM3 */
        else if (!_stricmp(key, "bc7_textures")) o->bc7_textures = !_stricmp(val, "on");      /* #54 */
        else if (!_stricmp(key, "hud")) o->hide_hud = !_stricmp(val, "off");      /* [lm3] #118 */
        else if (!_stricmp(key, "hud_area")) o->hud_centre = !strcmp(val, "16:9");      /* [witchtime] */
        else if (!_stricmp(key, "aspect_ratio")) { float a, b; int n = sscanf(val, "%f:%f", &a, &b); o->aspect_ratio = !_stricmp(val, "auto") ? -1.0f : n == 2 && b > 0 ? a / b : n == 1 ? a : 0.0f; }      /* [witchtime] */
        else if (!_stricmp(key, "language")) { if (_stricmp(val, "auto")) snprintf(o->language, sizeof o->language, "%s", val); }      /* [lm3] */
        else if (!_stricmp(key, "audio_output")) o->surround = !_stricmp(val, "surround");      /* [lm3] #132 */
        else if (!_stricmp(key, "volume")) { float v = (float)atof(val) / 100.0f; o->volume = v < 0.0f ? 0.0f : v > 2.0f ? 2.0f : v; }
        else unknown++;
    }
    if (f) fclose(f);
    if (!o->frame_rate) o->frame_rate = 30;
    if (getenv("HL_UPSCALER")) o->upscaler = upscaler_of(getenv("HL_UPSCALER"));      /* [witchtime] issue 118 */
    if (getenv("HL_SHARPNESS")) o->sharpness = sharpness_of(getenv("HL_SHARPNESS"));
    if (getenv("HL_RAY_TRACING")) o->ray_tracing = ray_tracing_of(getenv("HL_RAY_TRACING"));      /* [hotelluigi] env overrides graphics.ini */
    {
        const char *e = getenv("HL_FRAMEGEN");
        int kind = o->frame_gen_kind ? o->frame_gen_kind : 1;
        o->frame_gen = e ? (!_stricmp(e, "on") ? kind : framegen_of(e)) : o->frame_gen_on ? kind : 0;
    }
    {   /* [witchtime] the mip bias: -1, or HL_TEXTURE_LOD_BIAS (-3 .. 3) */
        const char *e = getenv("HL_TEXTURE_LOD_BIAS");
        if (e) o->texture_lod_bias = (float)atof(e);
        if (o->texture_lod_bias < -3.0f) o->texture_lod_bias = -3.0f;
        if (o->texture_lod_bias > 3.0f) o->texture_lod_bias = 3.0f;
        if (o->texture_lod_bias != 0.0f) printf("graphics options: texture_lod_bias=%.2f (%s): added to the mip level of every texture sampler that uses mip maps\n", o->texture_lod_bias, e ? "HL_TEXTURE_LOD_BIAS" : "graphics.ini");
    }
    {   /* [witchtime] HL_WINDOW=<w>x<h> wins over width / height (window size in the desktop's units, as the keys) */
        const char *e = getenv("HL_WINDOW"); int w, h;
        if (e && sscanf(e, "%dx%d", &w, &h) == 2 && w >= 320 && h >= 180 && w <= 16384 && h <= 16384) { o->width = w; o->height = h; }
    }
    if (!getenv("HL_MODEL_LOD")) _putenv_s("HL_MODEL_LOD", o->model_lod_high ? "highest" : "game");      /* [witchtime] read by the game library */
    else o->model_lod_high = !_stricmp(getenv("HL_MODEL_LOD"), "highest");
    /* [witchtime] aspect_ratio: the game library and the renderer read RECOMPS_ASPECT; a set variable (test runs) wins */
    if (o->aspect_ratio != -1.0f && (!(o->aspect_ratio >= 0.25f && o->aspect_ratio <= 8.0f) || fabsf(o->aspect_ratio - 16.0f / 9.0f) < 0.001f)) o->aspect_ratio = 0.0f;
    if (o->aspect_ratio > 0.0f && !getenv("RECOMPS_ASPECT")) { char n[32]; snprintf(n, sizeof n, "%.6f", o->aspect_ratio); _putenv_s("RECOMPS_ASPECT", n); }
    if (o->hud_centre && !getenv("RECOMPS_HUD_CENTRE")) _putenv_s("RECOMPS_HUD_CENTRE", "1");
    if (getenv("RECOMPS_ASPECT")) printf("graphics options: aspect_ratio %s (the game's screen width / height; experimental, Witch Time's docs/STATUS.md \"Aspect ratios\")\n", getenv("RECOMPS_ASPECT"));
    /* [Recomps#1] frame_rate other than 30 or 60: pace at frame_rate while game speed stays real time. */
    if (o->frame_rate > 30 && o->frame_rate != 60 && !getenv("RECOMPS_UNCAP")) {
        char n[16]; snprintf(n, sizeof n, "%d", o->frame_rate);
        const char *pe = getenv("HL_PACE_120");
        int paced = !(pe && !atoi(pe));
        _putenv_s("RECOMPS_UNCAP", "1");
        if (!getenv("RECOMPS_UNCAP_FPS")) _putenv_s("RECOMPS_UNCAP_FPS", paced ? "0" : n);
        printf("graphics options: frame_rate=%d: %s %d fps\n", o->frame_rate,
               paced ? "the game released and its pictures presented on a steady tick of" : "not paced at", o->frame_rate);
    }
    if (o->profile == 1) {       /* the low-end profile wins over the three keys it sets, wherever they stand in the file (values: O1_options.md, session 9) */
        o->scale = GFX_LOW_SCALE; o->shadow_scale = 1.0f; o->aniso = 0; o->texture_lod_bias = 0.0f; o->present = 0;
        if (!getenv("HL_RAY_TRACING")) o->ray_tracing = 0;
        if (!getenv("HL_DEBAND")) o->no_deband = 1;      /* [moonriver] the deband is a full-screen pass more: never timed on an integrated GPU */
    }
    {   /* which build wrote this log. The runtime's name comes from the release (HL_VERSION, release.yml); the file is the
         * launcher that last built the game's code here (launcher/src/platform.h BUILT_VERSION): a newer runtime than that
         * after unpacking an archive over an install means Rebuild was not pressed */
#ifndef HL_VERSION
#define HL_VERSION "built here from source"
#endif
        char built[64] = "";
        FILE *bf = fopen("../built_version", "rb");
        if (bf) { built[fread(built, 1, sizeof built - 1, bf)] = 0; fclose(bf); built[strcspn(built, "\r\n")] = 0; }
        printf("version: runtime %s; the game's code was last built by launcher %s\n", HL_VERSION, built[0] ? built : "(not recorded)");
    }
    printf("graphics profile: %s\n", o->profile == 1 ? "low (weak or integrated GPU): resolution_scale=" GFX_LOW_SCALE_TEXT ", the game's own texture filtering, vsync=clock, deband=off; these keys of the file are not used"
                                                     : "custom (every key of graphics.ini as written; 'profile = low' is the set for a weak or integrated GPU)");
    static const char *const k_win[3] = {"windowed", "borderless", "fullscreen"}, *const k_vs[6] = {"clock", "on", "off", "mailbox", "display", "auto"}, *const k_rt[3] = {"off", "path_tracing", "hybrid"};
    console_log('I', "Configuration Load", "%s", o->path);
    console_log('I', "Configuration LogValueChange", "Graphics backend set to: %s", o->renderer ? "OpenGL" : "Vulkan");
    console_log('I', "Configuration LogValueChange", "Window set to: %s %dx%d", k_win[o->window_mode], o->width, o->height);
    console_log('I', "Configuration LogValueChange", "Frame rate set to: %d", o->frame_rate);
    console_log('I', "Configuration LogValueChange", "Vertical sync set to: %s", k_vs[o->present]);
    console_log('I', "Configuration LogValueChange", "Internal resolution set to: %s, %.2fx", o->handheld ? "720p" : "1080p", o->scale);
    printf("graphics options: %s (%s): renderer=%s window=%s %dx%d vsync=%s gpu=%s console_mode=%s resolution_scale=%.2f shadow_scale=%.2f ray_tracing=%s anisotropic_filtering=%d frame_time_overlay=%s aspect=%s%s\n", o->path,
           written ? "written with the defaults" : f ? "read" : "NOT readable, defaults used", o->renderer ? "opengl" : "vulkan", k_win[o->window_mode], o->width, o->height, k_vs[o->present],
           o->gpu[0] ? o->gpu : "auto", o->handheld ? "handheld" : "docked", o->scale, o->shadow_scale, k_rt[o->ray_tracing], o->aniso, o->overlay ? "on" : "off", o->aspect_stretch ? "stretch" : "keep", unknown ? " (lines with an unknown key were ignored)" : "");
    {   char pw[16]; static const char *const k_hdr[3] = {"auto", "off", "on"};      /* [Recomps#1] finding 147 */
        if (o->hdr_paper_white > 0) snprintf(pw, sizeof pw, "%.0f", o->hdr_paper_white); else snprintf(pw, sizeof pw, "auto");
        printf("graphics options: hdr=%s hdr_format=%s hdr_paper_white=%s hdr_gamma=%s hdr_peak=%.0f (0 = auto)\n", k_hdr[o->hdr], o->hdr_scrgb ? "scrgb" : "hdr10", pw, o->hdr_srgb ? "srgb" : "2.2", o->hdr_peak); }
    printf("graphics options: upscaler=%s sharpness=%.0f frame_generation=%s\n",      /* [moonriver] issue 42: a log without them could not say what was set */
           k_upscaler[o->upscaler], o->sharpness, o->frame_gen == 1 ? "fsr" : o->frame_gen == 2 ? "dlss" : o->frame_gen ? "test" : "off");
    if (o->scale != 1.0f && o->renderer) printf("graphics options: resolution_scale=%.2f is ignored by the OpenGL renderer (Vulkan only)\n", o->scale);
    if (o->scale != 1.0f && (o->scale < 0.25f || o->scale > 3.0f)) printf("graphics options: resolution_scale=%.2f is outside 0.25 .. 3.0: the nearest of the two is used\n", o->scale);      /* PR #8 (stephenjayakar): above 1.0 allowed (nvn_vk_draw.c RS_MAX = 2.0) */
    fflush(stdout);
    return TRUE;
}
const GfxOptions *gfx_options(void) {
    InitOnceExecuteOnce(&g_once, opt_load, NULL, NULL);
    return &g_opt;
}
/* [Recomps#1] long frames at 120 fps (2026-10-21): the rate display.c paces the game at. Above 60 fps the lifted limiter
 * started every frame on its own 120.000 Hz clock and each picture was presented the moment it was ready, so every
 * millisecond of jitter in the game's logic and our replay reached the screen (on a 238 Hz panel 10-20 % of the frames
 * were not shown for two refreshes, against 1 % at 60). Now display.c paces at frame_rate as it does at 60: the game is
 * released on a tick (the display's vblank when the refresh is k x frame_rate, else our own clock) and its picture is
 * held for the next tick. HL_PACE_120=0: the lifted limiter and pictures as soon as ready, as before. */
int gfx_pace_rate(void) {
    static int r = -1;
    if (r < 0) {
        const GfxOptions *o = gfx_options();
        const char *pr = getenv("HL_PACE_RATE");
        if (pr && atoi(pr) >= 15 && atoi(pr) <= 960) r = atoi(pr);
        else {
            const char *e = getenv("HL_PACE_120"), *u = getenv("RECOMPS_UNCAP_FPS");
            r = o->frame_rate > 30 && o->frame_rate != 60 && !(e && !atoi(e)) && (!u || !atoi(u)) ? o->frame_rate : 60;
        }
    }
    return r;
}

/* [witchtime] The PC settings menu (pcmenu.c) changes graphics.ini while the game runs. gfx_ini_get reads one key as the reader
 * above sees it (the last line with the key wins); gfx_option_set rewrites the value of every line with that key and keeps
 * everything else of the file byte for byte (comments, unknown keys, line endings), appends the key when it is missing,
 * writes through a temporary file, then reads the file again into a copy and takes over the keys that apply live. */
static int ini_line_split(const char *l, size_t n, size_t *k0, size_t *k1, size_t *vs, size_t *ve) {      /* a key line: l[*k0, *k1) the key, l[*vs, *ve) the value */
    size_t i = 0;
    while (i < n && (l[i] == ' ' || l[i] == '\t')) i++;
    if (i == n || l[i] == ';' || l[i] == '#' || l[i] == '[') return 0;
    *k0 = i;
    while (i < n && l[i] != '=') i++;
    if (i == n) return 0;
    *k1 = i++;
    while (*k1 > *k0 && (l[*k1 - 1] == ' ' || l[*k1 - 1] == '\t')) --*k1;
    while (i < n && (l[i] == ' ' || l[i] == '\t')) i++;
    *vs = i;
    while (n > i && (l[n - 1] == ' ' || l[n - 1] == '\t' || l[n - 1] == '\r' || l[n - 1] == '\n')) n--;
    *ve = n;
    return 1;
}
static int ini_line_kv(const char *l, size_t n, const char *key, size_t *vs, size_t *ve) {      /* l[*vs, *ve): the value */
    size_t k0, k1;
    return ini_line_split(l, n, &k0, &k1, vs, ve) && k1 - k0 == strlen(key) && !_strnicmp(l + k0, key, k1 - k0);
}
static int ini_find(const char *b, size_t len, const char *key, size_t *vs, size_t *ve) {      /* b[*vs, *ve): the value; the last line with the key wins */
    size_t a, z;
    int found = 0;
    for (size_t s = 0; s < len; ) {
        size_t e = s;
        while (e < len && b[e] != '\n') e++;
        if (ini_line_kv(b + s, e - s, key, &a, &z)) { *vs = s + a; *ve = s + z; found = 1; }
        s = e + 1;
    }
    return found;
}
static char *ini_read_all(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    char *b = NULL;
    *len = 0;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n >= 0 && (b = malloc((size_t)n + 1)) != NULL) { *len = fread(b, 1, (size_t)n, f); b[*len] = 0; }
    fclose(f);
    return b;
}
/* [witchtime] aspect_ratio = auto: the game's screen takes the monitor's shape (w x h), told before the game starts
 * (display.c, before g_ready). 16:9 within 1 % stays the game's own. ([lm3] in every window mode: a windowed game's
 * 16:9 window answered 16:9 on an ultrawide monitor, so auto did nothing there.) */
void gfx_aspect_window(int w, int h) {
    if (gfx_options()->aspect_ratio != -1.0f || getenv("RECOMPS_ASPECT") || w <= 0 || h <= 0) return;
    float a = (float)w / (float)h;
    if (a < 0.25f || a > 8.0f || fabsf(a / (16.0f / 9.0f) - 1.0f) < 0.01f) { printf("graphics options: aspect_ratio auto: the screen is %dx%d, the game's 16:9\n", w, h); return; }
    char n[32]; snprintf(n, sizeof n, "%.6f", a); _putenv_s("RECOMPS_ASPECT", n);
    printf("graphics options: aspect_ratio auto: the screen is %dx%d, the game's screen %s (width / height)\n", w, h, n);
}
/* [lm3] the windowed game's client size, in the desktop's units: graphics.ini's height and, with an aspect_ratio set
 * (after gfx_aspect_window), the width of that shape: a 16:9 window showed the 21:9 picture between black bars. Made
 * smaller, shape kept, to fit the screen's free area mw x mh (0: not known). */
void gfx_window_size(int mw, int mh, int *w, int *h) {
    const GfxOptions *o = gfx_options();
    const char *e = getenv("RECOMPS_ASPECT");
    double a = e ? atof(e) : 0.0, cw = a >= 0.25 && a <= 8.0 ? o->height * a : o->width, ch = o->height, k = 1.0;
    if (mw > 0 && cw * k > mw) k = mw / cw;
    if (mh > 0 && ch * k > mh) k = mh / ch;
    *w = (int)(cw * k + 0.5); *h = (int)(ch * k + 0.5);
}
int gfx_ini_get(const char *key, char *out, size_t on) {
    size_t len, vs, ve;
    char *b = ini_read_all(gfx_options()->path, &len);
    int found = b && ini_find(b, len, key, &vs, &ve);
    if (found) { size_t n = ve - vs < on - 1 ? ve - vs : on - 1; memcpy(out, b + vs, n); out[n] = 0; }
    free(b);
    return found;
}
static int ini_write(const char *path, const char *s, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    size_t w = fwrite(s, 1, n, f);
    return !fclose(f) && w == n;
}
/* [witchtime] An update leaves config/ alone (launcher/src/update.cpp), and it is the old launcher that installs it, so the new
 * version's text arrives here: when a comment or a key of the defaults is missing from the file, the file becomes the defaults
 * with the player's values (filling in a key changes nothing: the reader's default for a missing key is the same), then the
 * keys the defaults do not have. Its line endings stay; the old file goes to <file>.bak first. A file that has every line is
 * not touched, so the player's own comments last until a version changes the defaults. 1 = rewritten. */
int gfx_ini_refresh(const char *path) {
    size_t len, tl = strlen(k_default_ini), n = 0, k0, k1, vs, ve, fs, fe;
    char *b = ini_read_all(path, &len), *out = b ? malloc(tl + 3 * len + 8) : NULL, key[128], line[512], tmp[MAX_PATH + 8], bak[MAX_PATH + 8];
    const char *nl = b && strstr(b, "\r\n") ? "\r\n" : "\n";
    int stale = 0, tail = 0, ok = 0;
    if (!out) { free(b); return 0; }
    for (const char *t = k_default_ini, *e; *t; t = e + 2) {      /* every line of the defaults ends in CRLF */
        e = strchr(t, '\r');
        const char *v = "";
        size_t tn = (size_t)(e - t), vn = 0;
        if (ini_line_split(t, tn, &k0, &k1, &vs, &ve)) {
            snprintf(key, sizeof key, "%.*s", (int)(k1 - k0), t + k0);
            if (ini_find(b, len, key, &fs, &fe)) { v = b + fs; vn = fe - fs; }
            else if (!_stricmp(key, "console_mode") && is_steam_deck()) {
                v = "handheld"; vn = 8; stale = 1;
                printf("graphics options: Steam Deck detected: defaulting console_mode = handheld (720p internal)\n");
            } else { v = t + vs; vn = ve - vs; stale = 1; }
            tn = vs;
        } else if (tn) {
            snprintf(line, sizeof line, "%.*s", (int)tn, t);
            if (!strstr(b, line)) stale = 1;
        }
        n += (size_t)sprintf(out + n, "%.*s%.*s%s", (int)tn, t, (int)vn, v, nl);
    }
    for (size_t s = 0; stale && s < len; ) {
        size_t e = s;
        while (e < len && b[e] != '\n') e++;
        if (ini_line_split(b + s, e - s, &k0, &k1, &vs, &ve)) {
            snprintf(key, sizeof key, "%.*s", (int)(k1 - k0), b + s + k0);
            if (!ini_find(k_default_ini, tl, key, &fs, &fe)) n += (size_t)sprintf(out + n, "%s%.*s%s", tail++ ? "" : nl, (int)ve, b + s, nl);
        }
        s = e + 1;
    }
    if (stale) {
        snprintf(tmp, sizeof tmp, "%s.tmp", path);
        snprintf(bak, sizeof bak, "%s.bak", path);
        ok = ini_write(bak, b, len) && ini_write(tmp, out, n) && MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
        if (!ok) DeleteFileA(tmp);
        printf(ok ? "graphics options: %s has this version's comments and keys now, your values kept (the old file: %s)\n"
                  : "graphics options: %s NOT brought up to this version (%s)\n", path, bak);
    }
    free(out);
    free(b);
    return ok;
}
int gfx_option_set(const char *key, const char *val) {
    const char *path = gfx_options()->path;
    size_t len, vs, ve, vl = strlen(val), done = 0;
    char *b = ini_read_all(path, &len), tmp[MAX_PATH + 8];
    int crlf = !b || strstr(b, "\r\n") != NULL;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) { free(b); return 0; }
    for (size_t s = 0; b && s < len; ) {
        size_t e = s;
        while (e < len && b[e] != '\n') e++;
        if (e < len) e++;                                   /* the line with its newline */
        if (ini_line_kv(b + s, e - s, key, &vs, &ve)) { fwrite(b + s, 1, vs, f); fwrite(val, 1, vl, f); fwrite(b + s + ve, 1, e - s - ve, f); done = 1; }
        else fwrite(b + s, 1, e - s, f);
        s = e;
    }
    if (!done) fprintf(f, "%s%s = %s%s", len && b[len - 1] != '\n' ? (crlf ? "\r\n" : "\n") : "", key, val, crlf ? "\r\n" : "\n");
    free(b);
    if (fclose(f) || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileA(tmp); printf("graphics options: %s = %s NOT written to %s\n", key, val, path); return 0; }
    if (!_stricmp(key, "model_lod")) _putenv_s("HL_MODEL_LOD", val);
    GfxOptions t;
    opt_load(NULL, &t, NULL);
    /* the keys that apply while the game runs (each is acted on by pcmenu.c); a key added later that applies live: one line here */
    g_opt.window_mode = t.window_mode; g_opt.width = t.width; g_opt.height = t.height;
    g_opt.present = t.present; g_opt.aniso = t.aniso; g_opt.aspect_stretch = t.aspect_stretch; g_opt.volume = t.volume;
    g_opt.texture_lod_bias = t.texture_lod_bias; g_opt.scale = t.scale; g_opt.shadow_scale = t.shadow_scale; g_opt.hud_centre = t.hud_centre; g_opt.hide_hud = t.hide_hud;
    g_opt.model_lod_high = t.model_lod_high; g_opt.no_film_grain = t.no_film_grain; g_opt.no_deband = t.no_deband; g_opt.upscaler = t.upscaler;
    g_opt.sharpness = t.sharpness; g_opt.frame_gen = t.frame_gen; g_opt.frame_gen_on = t.frame_gen_on;
    g_opt.frame_gen_kind = t.frame_gen_kind; g_opt.frame_gen_no_hud = t.frame_gen_no_hud;
    g_opt.hdr = t.hdr; g_opt.hdr_scrgb = t.hdr_scrgb; g_opt.hdr_paper_white = t.hdr_paper_white; g_opt.hdr_peak = t.hdr_peak; g_opt.hdr_srgb = t.hdr_srgb; g_opt.overlay = t.overlay; g_opt.menu_runs = t.menu_runs;      /* [witchtime] nvn_vk_draw.c reads them at every present */
    printf("graphics options: %s = %s written to %s\n", key, val, path);
    fflush(stdout);
    return 1;
}
