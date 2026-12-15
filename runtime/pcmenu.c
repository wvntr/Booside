/* [witchtime] The PC settings menu: a Dear ImGui window (pcmenu_ui.cpp) over the game, for the keys of graphics.ini and controllers.ini.
 *
 * Open: F1 on the keyboard, or Start + Select (Plus + Minus) on player 1's controller; seen at the game's own pad reads
 * (pcmenu_gate, nnhid.c), so nothing runs while it is closed but one key and one mask test per read. While it is open:
 *   - the game is held (graphics.ini menu_pause = off: it goes on, with an idle pad): every guest thread stops at its next SDK call (hostrt.c g_guest_frozen, the console's suspension),
 *     its sound runs dry; the game's pad reads (none while held) get an idle pad, and after the menu
 *     closes too, until the buttons that closed it are let go;
 *   - a thread of its own reads player 1 (nnhid_menu_read: test scripts, the keyboard player's keys, the first controller),
 *     the arrow keys / Enter / Escape / F1 and the mouse, draws the window, and posts a job to the render thread about 60
 *     times a second that presents the game's last picture again with the window over it (nvn_vk_pcmenu.c).
 * A change is written to its file at once (gfx_option_set: comments and other keys kept) and applied while the game runs
 * where the runtime can, resolution_scale when the menu closes. The rest is marked "applies at the next start". A key set by
 * an environment variable is shown and locked. Rows with `optional` appear only when graphics.ini has their key.
 * The same ImGui draws the debug lists and the performance overlay.
 * Test aids: HL_PCMENU_SHOT=<folder> (nvn_vk_pcmenu.c), HL_PCMENU_OPEN=<seconds> opens it that long after the first pad
 * read (for scripted runs without keys). */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include "gfx_options.h"
#include "console.h"
#include "nnpad.h"
#include "rebind.h"
#include "pcmenu_ui.h"

extern volatile LONG g_guest_frozen;                       /* hostrt.c */
extern volatile LONG g_display_close;                      /* display.c: the window is being closed (the game must run to exit) */
void nnhid_menu_read(uint64_t *buttons, int *lx, int *ly);       /* nnhid.c */
int nnhid_menu_key(int vk);
int nnhid_menu_any_vk(void);                               /* the first key or mouse button down that can be bound */
volatile LONG pcmenu_rt_key;                       /* [hotelluigi] F6 presses not yet taken by nvn_vk_rt.c (rt_present) */
volatile LONG pcmenu_rt_edit;                      /* [hotelluigi] the light editor's keys held (nvn_vk_rt.c rt_edit: RTE_*, in pcmenu_gate's order) */
uint32_t nnhid_menu_pad(void);
int nvn_front_post_pcmenu(void);                           /* nvn_gl.c: 0 = not the Vulkan renderer */
int nvn_vk_hdr_on(void);                                   /* nvn_vk.c: the picture goes out as HDR now */
void display_vsync_apply(void);                            /* display.c */
int display_window_apply(void);
void lm3_rate_apply(void);
void display_quit(void);
void display_mouse_want(int on);
const char *nnpad_prompts_setting(void);                    /* nnpad_sdl.c */
int nnpad_prompts_set(const char *val);
const char *nnpad_layout_setting(void);
int nnpad_layout_set(const char *val);
int display_mouse_wheel_take(void);

/* A_PROMPTS, A_LAYOUT, A_DEADZONE, A_INV_CAM_X, A_INV_CAM_Y: keys of controllers.ini.
 * A_QUIT: ends the game. A_PRESET / A_BIND: page 1 (Controller) rows. A_KB_RESET .. A_KB: page 2 (Keyboard & mouse), [keyboard] of controllers.ini. */
enum { A_LIVE, A_VSYNC, A_RATE, A_WINDOW, A_SIZE, A_SCALE, A_RESTART, A_PROMPTS, A_LAYOUT, A_DEADZONE, A_INV_CAM_X, A_INV_CAM_Y, A_QUIT, A_PRESET, A_BIND,
       A_MOUSE_CAM, A_KB_RESET, A_KB };
enum { P_GENERAL, P_DISPLAY, P_GRAPHICS, P_ENHANCE, P_PAD, P_KB };
#define ROW_VALUES 21
typedef struct {
    const char *key, *label, *help, *env, *dflt;           /* dflt: the reader's value when the key is not in the file */
    int apply, optional;
    const char *val[ROW_VALUES], *name[ROW_VALUES];
    int slot, page;                                        /* slot: A_BIND Pro button 0..15, A_KB [keyboard] binding 0..25 (nnpad_kb_vk), page: the tab, k_pages */
} Row;
#define BIND(key, label, slot) {key, label, "Press A / Enter or click, then the controller button to assign (swaps if already used).", NULL, NULL, A_BIND, 0, {0}, {0}, slot, P_PAD}
#define KB(key, label, slot) {key, label, "Press A / Enter or click, then the key or mouse button to assign (swaps if already used). Del clears it.", NULL, NULL, A_KB, 0, {0}, {0}, slot, P_KB}
static const Row k_rows[] = {
    /* tab 0 - graphics */
    {"window", "Display Mode", "Windowed: self-explanatory.\nBorderless: Windowed mode but without the borders, covers your entire screen.\nFullscreen: Same as borderless, can slightly decrease latency.", NULL, "windowed", A_WINDOW, 0,
     {"windowed", "borderless", "fullscreen"}, {"Windowed", "Borderless", "Fullscreen"}, 0, P_DISPLAY},
    {"size", "Window Size", "Self-explanatory.", "HL_WINDOW", NULL, A_SIZE, 0,
     {"1280x720", "1600x900", "1920x1080", "2560x1440", "3840x2160"}, {"1280 \xC3\x97 720 (HD)", "1600 \xC3\x97 900 (HD+)", "1920 \xC3\x97 1080 (FHD)", "2560 \xC3\x97 1440 (QHD)", "3840 \xC3\x97 2160 (4K)"}, 0, P_DISPLAY},
    {"vsync", "Vertical sync", "Auto: Locks the FPS to your monitor's refresh rate.\nOff: Uncaps the FPS, may cause some tearing.\nOn: Syncs the FPS with the monitor (FIFO).", "HL_VK_PRESENT", "auto", A_VSYNC, 0,
     {"auto", "display", "clock", "off", "on", "mailbox"}, {"Auto", "Display", "Clock", "Off", "On", "Mailbox"}, 0, P_DISPLAY},
    {"frame_rate", "FPS Limit", "30 FPS: Limits the game to 30 FPS max.\n30+: Limits the game to the specified FPS, the simulation framerate also changes.", NULL, "30", A_RATE, 0,
     {"30", "40", "60", "90", "120", "144", "165", "240"}, {"30 FPS", "40 FPS", "60 FPS", "90 FPS", "120 FPS", "144 FPS", "165 FPS", "240 FPS"}, 0, P_DISPLAY},
    {"frame_time_overlay", "Performance Overlay", "Shows the FPS and latency in the top right corner.", NULL, "off", A_LIVE, 0,
     {"off", "on"}, {"Off", "On"}, 0, P_GENERAL},
    {"menu_pause", "Pause while this window is open", "On: Pauses the game while for as long as this window is open.\nOff: The game won't pause and will ignore your input while this window is open.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, P_GENERAL},
    {"console_mode", "Console State", "Docked: Sets the emulated Switch device state to Docked, making the game render at 1920 \xC3\x97 1080 (FHD).\nHandheld: Sets the emulated Switch device state to Handheld, making the game render at 1280 \xC3\x97 720 (720p).\nThis setting only takes effect after a restart!", NULL, "docked", A_RESTART, 0,
     {"docked", "handheld"}, {"Docked (1080p)", "Handheld (720p)"}, 0, P_GRAPHICS},
    {"resolution_scale", "Internal Resolution", "Changes the resolution of the game.\nNative: Uses the height of your monitor.\nResolutions different from 1.0x may cause stuttering as the shaders are reprepared.", "HL_VK_SCALE", "1.0", A_SCALE, 0,
     {"native", "0.4", "0.5", "0.6", "0.75", "0.8", "1.0", "1.2", "1.6", "2.0", "2.4", "3.0"},
     {"Native", "0.4 \xC3\x97", "0.5 \xC3\x97", "0.6 \xC3\x97", "0.75 \xC3\x97", "0.8 \xC3\x97", "1.0 \xC3\x97 (Default) ", "1.2 \xC3\x97", "1.6 \xC3\x97", "2.0 \xC3\x97", "2.4 \xC3\x97", "3.0 \xC3\x97"}, 0, P_GRAPHICS},
    {"shadow_scale", "Shadow Resolution", "Changes the shadowmap resolution.\nHigher values sharpen shadows at cost of GPU and VRAM.", "HL_SHADOW_SCALE", "1", A_SCALE, 0,
     {"1", "2", "4"}, {"1\xC3\x97 (Native)", "2\xC3\x97 (High)", "4\xC3\x97 (Ultra)"}, 0, P_GRAPHICS},
    {"ray_tracing", "Ray Tracing (Experimental)", "EXPERIMENTAL!\nPath Tracing: Replaces direct lighting with ray-traced light, bounce GI and reflections.\nHybrid: Adds RT occlusion, shadows, GI and reflections.\nThis setting only takes effect after a restart!", "HL_RAY_TRACING", "off", A_RESTART, 0,
     {"off", "path_tracing", "hybrid"}, {"Off", "Path tracing", "Hybrid"}, 0, P_GRAPHICS},
    {"upscaler", "Upscaling", "EXPERIMENTAL!\nNative AA: Smooths edges.\nQuality to Ultra Performance: Upscale to internal resolution (above 900p).\nIf you don't have the other upscalers installed, FSR 3.1 will be used as fallback.", "HL_UPSCALER", "off", A_SCALE, 0,
     {"off", "fsr3", "fsr3_quality", "fsr3_balanced", "fsr3_performance", "fsr3_ultra_performance", "dlaa", "dlss_quality", "dlss_balanced", "dlss_performance", "dlss_ultra_performance",
      "fsr4", "fsr4_quality", "fsr4_balanced", "fsr4_performance", "fsr4_ultra_performance", "xess", "xess_quality", "xess_balanced", "xess_performance", "xess_ultra_performance"},
     {"Off", "AMD FSR 3 (Native AA)", "AMD FSR 3 (Quality)", "AMD FSR 3 (Balanced)", "AMD FSR 3 (Performance)", "AMD FSR 3 (Ultra Performance)", "NVIDIA DLAA", "NVIDIA DLSS (Quality)", "NVIDIA DLSS (Balanced)", "NVIDIA DLSS (Performance)", "NVIDIA DLSS (Ultra Performance)",
      "AMD FSR 4 (Native AA)", "AMD FSR 4 (Quality)", "AMD FSR 4 (Balanced)", "AMD FSR 4 (Performance)", "AMD FSR 4 (Ultra Performance)", "Intel XeSS (Native AA)", "Intel XeSS (Quality)", "Intel XeSS (Balanced)", "Intel XeSS (Performance)", "Intel XeSS (Ultra Performance)"}, 0, P_GRAPHICS},
    {"sharpness", "Sharpness", "Sharpens the picture with the upscaler.\nThis setting needs Upscaling enabled!\nHigh values can show bright outlines and more noise.", "HL_SHARPNESS", "0", A_LIVE, 0,
     {"0", "20", "40", "60", "80", "100"}, {"Off", "20%", "40%", "60%", "80%", "100%"}, 0, P_GRAPHICS},
    {"frame_generation", "Frame Generation", "EXPERIMENTAL!\nGenerates fake frames.\nThis setting needs Upscaling, 120 Hz display (or V-Sync disabled) and the required files.", "HL_FRAMEGEN", "off", A_LIVE, 0,
     {"off", "on"}, {"Off", "On"}, 0, P_GRAPHICS},
    {"frame_generator", "Frame Generation Algorithm", "Changes the frame generation method.\nFSR: Uses AMD's amd_fidelityfx_loader_vk.dll & amd_fidelityfx_framegeneration_vk.dll.\nDLSS: Uses NVIDIA's nvngx_dlss.dll & nvngx_dlssg.dll (requires an RTX 40 or newer card!)\nYou need the required files installed!", NULL, "fsr", A_LIVE, 0,
     {"fsr", "dlss"}, {"FSR", "DLSS"}, 0, P_GRAPHICS},
    {"frame_generation_hud", "Frame Generation HUD Fix", "Keeps the HUD elements sharp while Frame Gen is enabled.\nThis setting can cause some flickering.", "HL_FG_HUD", "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, P_GRAPHICS},
    {"deband", "Debanding", "Smooths the blocky colour bands of dark fog, glows and walls, does not affect edges and textures.", "HL_DEBAND", "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, P_GRAPHICS},
    {"hdr", "HDR", "Enable/disable HDR.\nThis setting can improve colors or worsen, depending on your monitor manufacturing quality.", NULL, "auto", A_LIVE, 0,
     {"auto", "off", "on"}, {"Auto", "Off", "On"}, 0, P_DISPLAY},
    {"hdr_format", "HDR Type", "HDR10: Uses 10-bit PQ BT.2020.\nscRGB: Uses a 16-bit linear float, your display driver needs to support scRGB!", NULL, "hdr10", A_LIVE, 0,
     {"hdr10", "scrgb"}, {"HDR10", "scRGB"}, 0, P_DISPLAY},
    {"hdr_paper_white", "HDR White", "Changes the HDR white point.\nLeave on Auto if unsure.", NULL, "auto", A_LIVE, 0,
     {"auto", "100", "150", "200", "250", "300", "400"}, {"Auto", "100 nits", "150 nits", "200 nits", "250 nits", "300 nits", "400 nits"}, 0, P_DISPLAY},
    {"hdr_peak", "HDR Peak", "Changes the HDR peak brightness.\nLeave on Auto if unsure.", NULL, "auto", A_LIVE, 0,
     {"auto", "400", "600", "800", "1000", "1500", "2000", "4000"}, {"Auto", "400 nits", "600 nits", "800 nits", "1000 nits", "1500 nits", "2000 nits", "4000 nits"}, 0, P_DISPLAY},
    {"hdr_gamma", "HDR Gamma", "Changes the HDR gamma.\nGamma 2.2: Gives deep blacks like an SDR monitor.\nsRGB: Gives lighter dark tones.", NULL, "2.2", A_LIVE, 0,
     {"2.2", "srgb"}, {"Gamma 2.2", "sRGB"}, 0, P_DISPLAY},
    {"button_prompts", "Button Prompts", "Changes the button prompts in-game.\nAuto: Shows the buttons according to your input, like keyboard keys or gamepad buttons.", NULL, "auto", A_PROMPTS, 0,
     {"auto", "playstation", "xbox", "switch", "keyboard"}, {"Auto", "PlayStation™", "Xbox™", "Nintendo Switch™", "Keyboard"}, 0, P_GENERAL},
    {"aspect_ratio", "Aspect Ratio", "Changes the aspect ratio of the game's display.\nLeave on Auto if unsure.\nThis setting only takes effect after a restart!", NULL, "16:9", A_RESTART, 0,
     {"16:9", "auto"}, {"16:9", "Auto"}, 0, P_DISPLAY},
    {"aspect", "Picture Fitting Mode", "Keep Shape: Uses the original aspect ratio, this can show some black bars if your monitor is wider than the game's aspect ratio.\nStretch: Stretches the image to fill the window, can distort the image depending on your final aspect ratio.", NULL, "keep", A_LIVE, 0,
     {"keep", "stretch"}, {"Keep Shape", "Stretch"}, 0, P_DISPLAY},
    {"hud", "HUD", "Toggles the heads-up display, only includes health, money, map.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, P_GENERAL},
    {"audio_output", "Audio Output", "Surround: Distributes the audio between a lot of channels for all the ambient directions, much more immersive and clear.\nStereo: Uses the 2-channel mix, less immersive and lower quality.\nThis setting only takes effect after a restart!", "HL_AUDIO_CHANNELS", "stereo", A_RESTART, 0,
     {"stereo", "surround"}, {"Stereo", "Surround (5.1)"}, 0, P_GENERAL},
    {"volume", "Volume", "I won't explain this... Nuh uh.", NULL, "100", A_LIVE, 0,
     {"0", "25", "50", "75", "100", "125", "150", "175", "200"}, {"Muted", "25%", "50%", "75%", "100%", "125%", "150%", "175%", "200%"}, 0, P_GENERAL},
    {"language", "Language", "Changes the game language.\nUse Auto to match your system language if available.\nThis setting only takes effect after a restart!", "HL_LANGUAGE", "auto", A_RESTART, 0,
     {"auto", "en-US", "en-GB", "es", "es-419", "fr", "fr-CA", "de", "it", "nl", "ja", "ko", "zh-Hans", "zh-Hant"},
     {"Auto", "English (United States)", "English (United Kingdom)", "Español (España)", "Español (Latinoamérica)", "Français", "Français (Canada)", "Deutsch", "Italiano", "Nederlands", "Japanese", "Korean", "Chinese (Simp.)", "Chinese (Trad.)"}, 0, P_GENERAL},
    {"quit", "Quit", "You really want me to explain what this does?", NULL, "quit", A_QUIT, 0,
     {"quit"}, {"Quit"}, 0, P_GENERAL},
    {"mouse_camera", "Aim with Cursor", "Luigi aims at the cursor when he uses the Strobulb, Poltergust and Suction Shot, instead of where he looks.", NULL, "on", A_MOUSE_CAM, 0,
     {"off", "on"}, {"Off", "On"}, 0, P_ENHANCE},
    {"item_snap", "Snap to Items", "The aim holds on to money and gems close to the cursor. Needs Aim with Cursor.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, P_ENHANCE},
    {"snappy_movements", "Snappier Movements", "Luigi turns around and starts walking faster.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, P_ENHANCE},
    {"run_key", "Run with Keybind", "Luigi runs while the Run key is held.\nOff: He starts running by himself after walking for a while, like on the console.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, P_ENHANCE},
    {"fast_doors", "Improve Door Opening", "Doors open faster. Doors that are also a cutscene keep their speed.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, P_ENHANCE},
    {"fast_menus", "Faster Pause Menu", "The pause menu opens, closes and moves faster.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, P_ENHANCE},
    /* ---- Tab 1: Controller ---- */
    {"layout", "Face Buttons", "Changes the layout of the face buttons.", NULL, "auto", A_LAYOUT, 0,
     {"auto", "positional", "labels"}, {"Auto", "Nintendo™", "Xbox™ / PlayStation™"}, 0, P_PAD},
    {"deadzone", "Stick dead zone", "Radial dead zone for both controller sticks, to cancel stick drift. Increase if the character or camera moves on its own.", NULL, "0.10", A_DEADZONE, 0,
     {"0.00", "0.05", "0.10", "0.15", "0.20", "0.25", "0.30", "0.35", "0.40", "0.45", "0.50"},
     {"0%", "5%", "10%", "15%", "20%", "25%", "30%", "35%", "40%", "45%", "50%"}, 0, P_PAD},
    {"invert_camera_x", "Invert X-Axis", "Flip the controller's right stick left and right for camera and aiming.", NULL, "off", A_INV_CAM_X, 0,
     {"off", "on"}, {"Off", "On"}, 0, P_PAD},
    {"invert_camera_y", "Invert Y-Axis", "Flip the controller's right stick up and down for camera and aiming.", NULL, "off", A_INV_CAM_Y, 0,
     {"off", "on"}, {"Off", "On"}, 0, P_PAD},
    {"bind_preset", "Layout", "Resets every controller button back to Luigi's Mansion 3's default layout.", NULL, "game", A_PRESET, 0,
     {"game"}, {"Default"}, 0, P_PAD},
    BIND("bind_strobulb", "Strobulb / Interact", RB_A),
    BIND("bind_back",     "Cancel / Back",       RB_B),
    BIND("bind_dark",     "Dark-Light Device",   RB_X),
    BIND("bind_shot",     "Suction Shot",        RB_Y),
    BIND("bind_suction",  "Poltergust Suction",  RB_ZR),
    BIND("bind_blow",     "Poltergust Blow",     RB_ZL),
    BIND("bind_r",        "Strobulb (Alt)",      RB_R),
    BIND("bind_l",        "Suction Shot (Alt)",  RB_L),
    BIND("bind_gooigi",   "Gooigi",              RB_STICK_R),
    BIND("bind_l3",       "Left Stick Press",    RB_STICK_L),
    BIND("bind_pause",    "Pause",               RB_PLUS),
    BIND("bind_vboo",     "Virtual Boo",         RB_MINUS),
    BIND("bind_dleft",    "D-Pad Left",          RB_LEFT),
    BIND("bind_dup",      "D-Pad Up",            RB_UP),
    BIND("bind_dright",   "D-Pad Right",         RB_RIGHT),
    BIND("bind_ddown",    "D-Pad Down",          RB_DOWN),
    /* ---- Tab 2: Keyboard & mouse, [keyboard] of controllers.ini (issue 338 of Witch Time) ---- */
    {"kb_reset", "Reset to defaults", "You sure you need me to explain this?", NULL, "reset", A_KB_RESET, 0,
     {"reset"}, {"Reset"}, 0, P_KB},
    KB("kb_strobulb", "Strobulb / Interact", RB_A),  KB("kb_back", "Cancel / Back", RB_B),           KB("kb_dark", "Dark-Light Device", RB_X),
    KB("kb_shot", "Suction Shot", RB_Y),             KB("kb_burst", "Burst", 26),    KB("kb_suction", "Poltergust Suction", RB_ZR),  KB("kb_blow", "Poltergust Blow", RB_ZL),
    KB("kb_r", "Strobulb (Alt)", RB_R),              KB("kb_l", "Suction Shot (Alt)", RB_L),         KB("kb_gooigi", "Gooigi", RB_STICK_R),
    KB("kb_l3", "Left Stick Press", RB_STICK_L),     KB("kb_pause", "Pause", RB_PLUS),               KB("kb_vboo", "Virtual Boo", RB_MINUS),
    KB("kb_dleft", "D-Pad Left", RB_LEFT),           KB("kb_dup", "D-Pad Up", RB_UP),                KB("kb_dright", "D-Pad Right", RB_RIGHT),
    KB("kb_ddown", "D-Pad Down", RB_DOWN),
    KB("kb_move_u", "Move Up", 17), KB("kb_move_d", "Move Down", 19), KB("kb_move_l", "Move Left", 16), KB("kb_move_r", "Move Right", 18), KB("kb_walk", "Walk", 24), KB("kb_run", "Run", 25),
    KB("kb_cam_u", "Camera Up", 21), KB("kb_cam_d", "Camera Down", 23), KB("kb_cam_l", "Camera Left", 20), KB("kb_cam_r", "Camera Right", 22),
};
#define NROW ((int)(sizeof k_rows / sizeof k_rows[0]))
static const struct { const char *key, *title; } k_heads[] = {
    {"frame_time_overlay", "Interface"}, {"audio_output", "Sound"}, {"language", "Game"},
    {"window", "Window"}, {"vsync", "Frame rate"}, {"hdr", "HDR"}, {"aspect_ratio", "Picture"},
    {"console_mode", "Resolution"}, {"shadow_scale", "Lighting"}, {"upscaler", "Upscaling"}, {"frame_generation", "Frame Generation"}, {"deband", "Effects"},
    {"mouse_camera", "Aiming"}, {"snappy_movements", "Movement"}, {"fast_doors", "Speed"},
    {"layout", "Settings"}, {"bind_strobulb", "Buttons"},
    {"kb_strobulb", "Actions"}, {"kb_dleft", "D-Pad"}, {"kb_move_u", "Movement"}, {"kb_cam_u", "Camera"},
};
static const char *const k_pages[] = {"General", "Display", "Graphics", "Enhancements", "Controller", "Keyboard & Mouse"};
#define NPAGE ((int)(sizeof k_pages / sizeof k_pages[0]))

static SRWLOCK g_lock = SRWLOCK_INIT;
static volatile LONG g_open, g_work, g_job;
static volatile LONG g_release; /* bit per npad id */
static int g_sel, g_cur[NROW], g_start[NROW], g_shown[NROW], g_lock_why[NROW], g_inited, g_nowin;
static char g_raw[NROW][32];
static unsigned g_ver;
static int g_env_set[NROW];
static int g_quit_ask;
static int g_fam, g_letter;
static int g_page, g_page_go, g_cap = -1, g_cap_armed;
static int g_kb[KB_N], g_cap_col;
static ULONGLONG g_cap_t;
static uint8_t g_b[16], g_b_start[16];
static int g_b_on, g_b_start_on;
/* environment */
__attribute__((constructor)) static void pcmenu_env(void) {
    for (int i = 0; i < NROW; i++) g_env_set[i] = k_rows[i].env && getenv(k_rows[i].env) != NULL;
}
static int hdr_rows(void) {
    return nvn_vk_hdr_on() | (gfx_options()->hdr != 1 && gfx_options()->hdr_scrgb) << 1;
}
static int row_on(int i) {
    return g_shown[i] && g_page == k_rows[i].page && (strncmp(k_rows[i].key, "hdr_", 4) || (hdr_rows() & 1) || (!strcmp(k_rows[i].key, "hdr_format") && hdr_rows()));
}
static int row_count(int i) { if (k_rows[i].apply == A_BIND) return 16; int n = 0; while (n < ROW_VALUES && k_rows[i].val[n]) n++; return n; }
static int find_val(int i, const char *v) {
    for (int k = 0; k < row_count(i); k++) {
        if (!_stricmp(k_rows[i].val[k], v)) return k;
        char *e; double a = strtod(v, &e), b = atof(k_rows[i].val[k]);
        if (e != v && !*e && strspn(k_rows[i].val[k], "+-.0123456789") == strlen(k_rows[i].val[k]) && fabs(a - b) < 1e-6) return k;
    }
    return -1;
}
static void binds_sync(void) {
    for (int i = 0; i < NROW; i++) {
        if (k_rows[i].apply == A_BIND) {
            g_cur[i] = g_b[k_rows[i].slot];
            g_start[i] = g_b_start[k_rows[i].slot];
        } else if (k_rows[i].apply == A_PRESET) {
            g_cur[i] = !g_b_on || rb_is_default(g_b) ? 0 : -1;
            if (g_cur[i] < 0) snprintf(g_raw[i], sizeof g_raw[i], "Custom");
            g_start[i] = !g_b_start_on || rb_is_default(g_b_start) ? 0 : -1;
        }
    }
}
static void kb_show(void) {
    for (int k = 0; k < KB_N; k++) g_kb[k] = nnpad_kb_vk(k);
    for (int i = 0; i < NROW; i++) {
        const Row *r = &k_rows[i];
        if (r->apply == A_KB) g_cur[i] = g_kb[r->slot];
        else if (r->apply == A_MOUSE_CAM) g_cur[i] = nnpad_mouse_cam() != 0;
        else if (r->apply == A_KB_RESET) g_cur[i] = 0;
    }
}
static void binds_load(void) {
    g_b_on = nnpad_bind_get(g_b) && rb_valid(g_b);
    if (!g_b_on) rb_default(g_b);
    memcpy(g_b_start, g_b, 16);
    g_b_start_on = g_b_on;
    binds_sync();
    kb_show();
    for (int i = 0; i < NROW; i++) if (k_rows[i].apply >= A_MOUSE_CAM) g_start[i] = g_cur[i];
}
static void page_go(int page) {
    g_page = page; g_page_go = 1;
    g_cap = -1;
    g_quit_ask = 0;
    g_sel = -1;
}
static void menu_init(void) {
    const GfxOptions *o = gfx_options();
    char v[64];
    for (int i = 0; i < NROW; i++) {
        const Row *r = &k_rows[i];
        if (r->apply == A_BIND || r->apply >= A_MOUSE_CAM) { g_shown[i] = 1; g_lock_why[i] = 0; continue; }/* will be filled by binds_load */
        int have = r->apply == A_SIZE || r->apply == A_PROMPTS || r->apply == A_LAYOUT || r->apply == A_DEADZONE || r->apply == A_INV_CAM_X || r->apply == A_INV_CAM_Y || r->apply == A_QUIT || r->apply == A_PRESET || gfx_ini_get(r->key, v, sizeof v);
        if (r->apply == A_WINDOW) { static const char *const w[3] = {"windowed", "borderless", "fullscreen"}; snprintf(v, sizeof v, "%s", w[o->window_mode]); have = 1; }/* gfx_options.c */
        else if (r->apply == A_SIZE) snprintf(v, sizeof v, "%dx%d", o->width, o->height); /* HL_WINDOW included btw */
        else if (r->apply == A_PROMPTS) snprintf(v, sizeof v, "%s", nnpad_prompts_setting());
        else if (r->apply == A_LAYOUT) snprintf(v, sizeof v, "%s", nnpad_layout_setting());
        else if (r->apply == A_DEADZONE) snprintf(v, sizeof v, "%s", nnpad_deadzone_setting());
        else if (r->apply == A_INV_CAM_X) snprintf(v, sizeof v, "%s", nnpad_invert_camera_x_setting());
        else if (r->apply == A_INV_CAM_Y) snprintf(v, sizeof v, "%s", nnpad_invert_camera_y_setting());
        else if (r->apply == A_QUIT || r->apply == A_PRESET) snprintf(v, sizeof v, "%s", r->dflt);
        else if (!have) snprintf(v, sizeof v, "%s", r->dflt);
        g_shown[i] = !r->optional || have;
        if ((g_cur[i] = find_val(i, v)) < 0) snprintf(g_raw[i], sizeof g_raw[i], "%s", v);
        g_start[i] = g_cur[i];
        g_lock_why[i] = g_env_set[i] ? 1 : o->profile == 1 && (!strcmp(r->key, "vsync") || !strcmp(r->key, "resolution_scale") || !strcmp(r->key, "shadow_scale") || !strcmp(r->key, "ray_tracing") || !strcmp(r->key, "deband")) ? 2 : r->apply == A_SIZE && g_cur[i - 1] ? 3 : 0;   /* 3: not windowed (the window row is the one above) */
    }
    binds_load();
    g_inited = 1;
}

/* hi nice to meet you (meimei image https://cdn.discordapp.com/attachments/1534314632062435369/1566480447175663716/5e68509dd5bfe66aab0069a17c720b8e.gif?ex=6b20b9da&is=6b1f685a&hm=9196728a6b6aa541813fe7287e489bc133e9117eddb0d073407ea1382f10c384&) */
static const char *pad_name(int b) {
    static const char *const sw[16] = {"A", "B", "X", "Y", "Left stick press", "Right stick press", "L", "R", "ZL", "ZR", "Plus", "Minus", "D-pad left", "D-pad up", "D-pad right", "D-pad down"};
    static const char *const face[2][2][4] = {{{"Circle", "Cross", "Triangle", "Square"}, {"Cross", "Circle", "Square", "Triangle"}}, {{"B", "A", "Y", "X"}, {"A", "B", "X", "Y"}}};
    static const char *const ps[6] = {"L1", "R1", "L2", "R2", "Options", "Create"}, *const xb[6] = {"LB", "RB", "LT", "RT", "Menu", "View"};
    if (g_fam != 2 && g_fam != 3) return sw[b];
    if (b < 4) return face[g_fam == 3][g_letter][b];
    if (b >= 6 && b <= 11) return (g_fam == 3 ? xb : ps)[b - 6];
    return sw[b];
}
static const char *kb_vk_label(int vk, char *out, size_t cap) {
    vk &= 0xff;
    if (!vk) { snprintf(out, cap, "None"); return out; }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { snprintf(out, cap, "%c", vk); return out; }
    switch (vk) {
    case VK_LBUTTON:  snprintf(out, cap, "Mouse 1"); return out;
    case VK_RBUTTON:  snprintf(out, cap, "Mouse 2"); return out;
    case VK_MBUTTON:  snprintf(out, cap, "Mouse 3"); return out;
    case VK_XBUTTON1: snprintf(out, cap, "Mouse 4"); return out;
    case VK_XBUTTON2: snprintf(out, cap, "Mouse 5"); return out;
    case VK_LEFT:     snprintf(out, cap, "Left"); return out;
    case VK_UP:       snprintf(out, cap, "Up"); return out;
    case VK_RIGHT:    snprintf(out, cap, "Right"); return out;
    case VK_DOWN:     snprintf(out, cap, "Down"); return out;
    case VK_RETURN:   snprintf(out, cap, "Enter"); return out;
    case VK_BACK:     snprintf(out, cap, "Backspace"); return out;
    case VK_SPACE:    snprintf(out, cap, "Space"); return out;
    case VK_TAB:      snprintf(out, cap, "Tab"); return out;
    case VK_ESCAPE:   snprintf(out, cap, "Esc"); return out;
    case VK_SHIFT:    snprintf(out, cap, "Shift"); return out;
    case VK_CONTROL:  snprintf(out, cap, "Ctrl"); return out;
    case VK_MENU:     snprintf(out, cap, "Alt"); return out;
    case VK_LSHIFT:   snprintf(out, cap, "LShift"); return out;
    case VK_RSHIFT:   snprintf(out, cap, "RShift"); return out;
    case VK_LCONTROL: snprintf(out, cap, "LCtrl"); return out;
    case VK_RCONTROL: snprintf(out, cap, "RCtrl"); return out;
    case VK_LMENU:    snprintf(out, cap, "LAlt"); return out;
    case VK_RMENU:    snprintf(out, cap, "RAlt"); return out;
    case 0x14:        snprintf(out, cap, "Caps"); return out;
    case 0x21:        snprintf(out, cap, "PgUp"); return out;
    case 0x22:        snprintf(out, cap, "PgDn"); return out;
    case 0x23:        snprintf(out, cap, "End"); return out;
    case 0x24:        snprintf(out, cap, "Home"); return out;
    case 0x2D:        snprintf(out, cap, "Ins"); return out;
    case 0x2E:        snprintf(out, cap, "Del"); return out;
    case 0x6A:        snprintf(out, cap, "Num *"); return out;
    case 0x6B:        snprintf(out, cap, "Num +"); return out;
    case 0x6D:        snprintf(out, cap, "Num -"); return out;
    case 0x6E:        snprintf(out, cap, "Num ."); return out;
    case 0x6F:        snprintf(out, cap, "Num /"); return out;
    case 0xBA:        snprintf(out, cap, ";"); return out;
    case 0xBB:        snprintf(out, cap, "="); return out;
    case 0xBC:        snprintf(out, cap, ","); return out;
    case 0xBD:        snprintf(out, cap, "-"); return out;
    case 0xBE:        snprintf(out, cap, "."); return out;
    case 0xBF:        snprintf(out, cap, "/"); return out;
    case 0xC0:        snprintf(out, cap, "`"); return out;
    case 0xDB:        snprintf(out, cap, "["); return out;
    case 0xDC:        snprintf(out, cap, "\\"); return out;
    case 0xDD:        snprintf(out, cap, "]"); return out;
    case 0xDE:        snprintf(out, cap, "'"); return out;
    default:
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD0 + 9) { snprintf(out, cap, "Num %d", vk - VK_NUMPAD0); return out; }
        if (vk >= VK_F1 && vk <= VK_F1 + 11) { snprintf(out, cap, "F%d", vk - VK_F1 + 1); return out; }
        snprintf(out, cap, "0x%02X", vk);
        return out;
    }
}
static const char *val_name(int i) {
    if (k_rows[i].apply == A_KB_RESET) return g_quit_ask ? "Confirm?" : "Reset";
    if (k_rows[i].apply == A_BIND) return i == g_cap ? "Press a button..." : pad_name(g_cur[i] >= 0 && g_cur[i] < 16 ? g_cur[i] : 0);
    if (k_rows[i].apply == A_QUIT) return g_quit_ask ? "Confirm?" : "Quit";
    if (g_cur[i] >= 0 && !strcmp(k_rows[i].key, "resolution_scale")) {
        static char b[32];
        snprintf(b, sizeof b, "%s (%dp)", k_rows[i].name[g_cur[i]], (int)((gfx_options()->scale_native && !g_cur[i] ? gfx_options()->scale : atof(k_rows[i].val[g_cur[i]])) * (gfx_options()->handheld ? 720 : 1080) + 0.5));
        return b;
    }
    return g_cur[i] >= 0 ? k_rows[i].name[g_cur[i]] : g_raw[i];
}
static int row_restart(int i) {
    if (g_cur[i] == g_start[i]) return 0;
    return k_rows[i].apply == A_RESTART || (k_rows[i].apply == A_SCALE && g_open) || ((k_rows[i].apply == A_WINDOW || k_rows[i].apply == A_SIZE) && g_nowin);
}

/* draw */
static uint8_t *g_px; /* opaque BGRA btw */
static int g_pw, g_ph, g_rect[4], g_for_w, g_for_h, g_px_kind; /* g_rect in a window of g_for_w x g_for_h, g_px_kind means what is drawn (pcmenu_panel_size) */
static unsigned g_drawn_ver = ~0u, g_gen;
enum { C_WHITE = 0xffffff, C_GREY = 0xa0a0a0, C_YELLOW = 0xffe55c, C_LIT = 0x2d5a8c };
static float scale_of(int W, int H) { float s = (float)W / 1280.0f < (float)H / 720.0f ? (float)W / 1280.0f : (float)H / 720.0f; return s < 0.45f ? 0.45f : s; }
static void panel_end(int kind, int x, int y, int w, int h) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w != g_pw || h != g_ph || !g_px) { free(g_px); g_px = malloc((size_t)w * h * 4); g_pw = w; g_ph = h; }
    if (ui_end(g_px, w, h) || g_px_kind != kind || g_rect[0] != x || g_rect[1] != y) g_gen++;
    g_rect[0] = x; g_rect[1] = y; g_rect[2] = w; g_rect[3] = h;
    g_px_kind = kind;
}
static void set_value(int i, int k);
static void kb_assign(int slot, int col, int vk);
static void activate(int i);
static void row_state(int i, char *t, size_t cap) { /* help text of row i */
    const Row *r = i >= 0 ? &k_rows[i] : NULL;
    t[0] = 0;
    if (g_cap >= 0) snprintf(t, cap, k_rows[g_cap].apply == A_KB ? "Press any key" : "Press any button");
    else if (!r) return;
    else if (r->apply == A_QUIT && g_quit_ask) snprintf(t, cap, "Press again to quit");
    else if (r->apply == A_KB_RESET && g_quit_ask) snprintf(t, cap, "Press again to reset");
    else if (g_lock_why[i] == 1) snprintf(t, cap, "Set by the environment variable %s", r->env);
    else if (g_lock_why[i] == 3) snprintf(t, cap, "Borderless and fullscreen use the monitor's size");
    else if (g_lock_why[i] == 2) snprintf(t, cap, "Set by profile");
    else if (row_restart(i)) snprintf(t, cap, "Saved! Your settings will take effect %s", r->apply == A_SCALE ? "when closing the window!" : "after a restart!");
    else if (g_cur[i] != g_start[i]) snprintf(t, cap, "Done!");
}
static float g_win[4] = {20, 20, 640, 0};/* height 0 drags ts down to the edge */
static int pad_there(void) { for (int i = 0; i < 8; i++) if (nnpad_present(i)) return 1; return 0; }
static void win_drag(UiInput *in, float s) {
    enum { MOVE = 1, LEFT = 2, RIGHT = 4, TOP = 8, BOTTOM = 16 };
    static int mode, down, ox, oy;
    static float was[4];/* window previous state */
    float W = (float)g_for_w / s, H = (float)g_for_h / s;
    if (g_win[3] <= 0) g_win[3] = H - 2 * g_win[1];
    if (in->click && !down && in->mx >= 0) {
        int x = in->mx - g_rect[0], y = in->my - g_rect[1], w = g_rect[2], h = g_rect[3], bar = (int)(22 * s), e = (int)(5 * s);
        if (ui_popup() || g_px_kind != 1 || x < -e || y < -e || x >= w + e || y >= h + e) mode = 0;
        else if (x >= w - bar && y >= h - bar) mode = RIGHT | BOTTOM;
        else {
            mode = (x < e ? LEFT : x >= w - e ? RIGHT : 0) | (y < e ? TOP : y >= h - e ? BOTTOM : 0);
            if (!mode && y < bar && x < w - bar) mode = MOVE;
        }
        memcpy(was, g_win, sizeof was);
        ox = in->mx; oy = in->my;
    }
    down = in->click;
    if (!down) mode = 0;
    if (mode && in->mx >= 0) {
        float dx = (float)(in->mx - ox) / s, dy = (float)(in->my - oy) / s;
        if (mode & MOVE) { g_win[0] = was[0] + dx; g_win[1] = was[1] + dy; }
        if (mode & LEFT) { g_win[0] = fminf(fmaxf(was[0] + dx, 0), was[0] + was[2] - 360); g_win[2] = was[0] + was[2] - g_win[0]; }
        if (mode & RIGHT) g_win[2] = fminf(was[2] + dx, W - was[0]);
        if (mode & TOP) { g_win[1] = fminf(fmaxf(was[1] + dy, 0), was[1] + was[3] - 240); g_win[3] = was[1] + was[3] - g_win[1]; }
        if (mode & BOTTOM) g_win[3] = fminf(was[3] + dy, H - was[1]);
    }
    g_win[2] = fminf(fmaxf(g_win[2], 360), W); g_win[3] = fminf(fmaxf(g_win[3], 240), H);
    g_win[0] = fmaxf(0, fminf(g_win[0], W - g_win[2])); g_win[1] = fmaxf(0, fminf(g_win[1], H - g_win[3]));
    if (mode) in->click = 0, in->mx = -1;
}
/* menu window */
static int draw_menu(UiInput in, int del) {
    float s = scale_of(g_for_w, g_for_h);
    win_drag(&in, s);
    int x = (int)(g_win[0] * s), y = (int)(g_win[1] * s), w = (int)(g_win[2] * s), h = (int)(g_win[3] * s), open, go, sel = -1, pad = pad_there();
    if (w < 1 || h < 1) return 1;
    if (!pad && g_page == P_PAD) page_go(0);
    go = g_page_go;
    if (in.mx >= 0) { in.mx -= x; in.my -= y; if (in.mx < 0) in.mx = -1; }
    ui_begin(w, h, s, &in);
    open = ui_menu("Booside");
    int page = ui_tabs(k_pages, NPAGE, g_page, go, pad ? 0 : 1 << P_PAD);
    if (page != g_page) { g_page = page; g_quit_ask = 0; g_sel = -1; }
    g_page_go = 0;
    ui_rows(7);
    for (int i = 0, first = 1; i < NROW; i++) {
        const Row *r = &k_rows[i];
        if (!row_on(i)) continue;
        for (int h = 0; h < (int)(sizeof k_heads / sizeof k_heads[0]); h++) if (!strcmp(k_heads[h].key, r->key)) ui_heading(k_heads[h].title);
        ui_row(i, r->label, row_restart(i), first && go);
        first = 0;
        if (r->apply == A_KB) { /* its two keys */
            for (int c = 0; c < 2; c++) {
                char t[24];
                int wait = i == g_cap && c == g_cap_col;
                if (ui_button(wait ? "Press..." : kb_vk_label(g_kb[r->slot] >> c * 8, t, sizeof t), c, 2, wait)) { g_cap_col = c; activate(i); }
                if (ui_hot()) { sel = i; if (del) kb_assign(r->slot, c, 0); }
            }
            continue;
        }
        if (r->apply == A_BIND || r->apply == A_PRESET || r->apply == A_QUIT || r->apply == A_KB_RESET) { if (ui_button(val_name(i), 0, 1, i == g_cap)) activate(i); }
        else {
            int k = ui_combo(val_name(i), r->name, row_count(i), g_cur[i], g_lock_why[i]);
            if (k >= 0) set_value(i, k);
        }
        if (ui_hot()) sel = i;
    }
    if (sel >= 0 && sel != g_sel) { g_sel = sel; g_quit_ask = 0; }
    char state[160];
    row_state(g_sel, state, sizeof state);
    ui_foot(state, g_sel >= 0 ? k_rows[g_sel].help : "F1 or Start + Select closes this window.");
    panel_end(1, x, y, w, h);
    return open;
}

#define DBG_ROWS 18
static struct { int on, n, sel; char title[64], foot[128], row[DBG_ROWS][72]; } g_dbg;
void pcmenu_debug_list(const char *title, const char *const *rows, int n, int sel, const char *foot) {
    static typeof(g_dbg) d;                                /* static (under the lock): every byte compared */
    AcquireSRWLockExclusive(&g_lock);
    memset(&d, 0, sizeof d);
    if (n >= 0) {
        int first = sel - DBG_ROWS / 2 < 0 || n <= DBG_ROWS ? 0 : sel - DBG_ROWS / 2 > n - DBG_ROWS ? n - DBG_ROWS : sel - DBG_ROWS / 2;
        d.on = 1; d.n = n < DBG_ROWS ? n : DBG_ROWS; d.sel = sel - first;
        snprintf(d.title, sizeof d.title, "%s", title); snprintf(d.foot, sizeof d.foot, "%s", foot ? foot : "");
        for (int i = 0; i < d.n; i++) snprintf(d.row[i], sizeof d.row[i], "%s", rows[first + i]);
    }
    if (memcmp(&d, &g_dbg, sizeof d)) { g_dbg = d; g_ver++; }
    ReleaseSRWLockExclusive(&g_lock);
}
static void draw_debug(int W, int H) {
    float s = scale_of(W, H), px = 17 * s, small = 14 * s, rh = 26 * s, pad = 12 * s, w = 470 * s;
    ui_begin(W, H, s, NULL);
    for (int i = -2; i < g_dbg.n; i++) {/* as wide as the widest line */
        float tw = ui_text_w(i == -2 ? g_dbg.title : i == -1 ? g_dbg.foot : g_dbg.row[i], i == -1 ? small : px) + 2 * pad;
        if (tw > w) w = tw;
    }
    float h = rh * (g_dbg.n + 2) + 2 * pad;
    if (w > W - 2 * pad) w = W - 2 * pad;
    if (h > H - 2 * pad) h = H - 2 * pad;
    ui_rect(0, 0, w + 1, h + 1, 0x202020);
    ui_text(pad, pad + rh * 0.2f, g_dbg.title, px, C_YELLOW);
    for (int i = 0; i < g_dbg.n; i++) {
        float y = pad + rh * (i + 1);
        if (i == g_dbg.sel) ui_rect(0, y, w + 1, rh, C_LIT);
        ui_text(pad, y + rh * 0.2f, g_dbg.row[i], px, C_WHITE);
    }
    ui_text(pad, pad + rh * (g_dbg.n + 1) + rh * 0.25f, g_dbg.foot, small, C_GREY);
    panel_end(2, (int)pad, (int)pad, (int)w, (int)h);
}
__declspec(dllimport) extern volatile int game_sim_steps;
#define PERF_FRAMES 120
static float g_frame_ms[PERF_FRAMES];
static int g_frame_at, g_fps, g_fps_shown, g_sim_fps;
static double g_avg_ms;
void pcmenu_frame(double ms, int extra) {
    static double drawn, counted;
    static int frames, shown, steps;
    AcquireSRWLockExclusive(&g_lock);
    g_frame_ms[g_frame_at++ % PERF_FRAMES] = (float)ms;
    drawn += ms; counted += ms; frames++; shown += 1 + extra;
    if (counted >= 500.0) {
        const int now = game_sim_steps;
        g_avg_ms = counted / frames;
        g_fps = (int)lround(frames * 1000.0 / counted);
        g_fps_shown = (int)lround(shown * 1000.0 / counted);
        g_sim_fps = (int)lround((now - steps) * 1000.0 / counted);
        steps = now; counted = 0; frames = shown = 0;
    }
    if (drawn >= 100.0) { drawn = 0; g_ver++; }
    ReleaseSRWLockExclusive(&g_lock);
}
static int perf_on(void) { return g_avg_ms > 0 && gfx_options()->overlay; }
/* [hotelluigi] issue 189: a short note in the overlay's place for NOTE_MS, with or without the overlay (what the F6 key
 * switched ray tracing to: until then only the window's title said it, which a fullscreen window does not show). */
#define NOTE_MS 4000
static char g_note[80]; static ULONGLONG g_note_until;
void pcmenu_note(const char *t) {
    AcquireSRWLockExclusive(&g_lock);
    snprintf(g_note, sizeof g_note, "%s", t); g_note_until = GetTickCount64() + NOTE_MS; g_ver++;
    ReleaseSRWLockExclusive(&g_lock);
}
static int note_on(void) { return g_note[0] && GetTickCount64() < g_note_until; }
static void draw_perf(int W, int H) {
    const float s = scale_of(W, H), px = 15 * s, pad = 6 * s, graph = 32 * s, w = 180 * s;
    const int note = note_on(), perf = perf_on();
    char t[3][64] = {"", "", ""};
    if (perf) {
        if (g_fps_shown > g_fps) snprintf(t[0], sizeof t[0], "FPS    %d (%d)", g_fps_shown, g_fps); else snprintf(t[0], sizeof t[0], "FPS    %d", g_fps);
        snprintf(t[1], sizeof t[1], "Frame  %.1f ms", g_avg_ms);
        snprintf(t[2], sizeof t[2], "Sim    %d", g_sim_fps);
    }
    ui_begin(W, H, s, NULL);
    float width = note ? fmaxf(w, ui_text_w(g_note, px) + 2 * pad) : w, y = pad;
    float h = (perf ? 3 * px + graph + 2 * pad : 0) + (note ? px + pad : 0) + pad;
    ui_rect(0, 0, width + 1, h + 1, 0x0f0f0f);
    if (perf) {
        for (int i = 0; i < 3; i++, y += px) ui_text(pad, y, t[i], px, C_WHITE);
        y += pad;
        const float step = (width - 2 * pad) / PERF_FRAMES, full = 50.0f;
        ui_rect(pad, y, width - 2 * pad, graph, 0x1e1e1e);
        for (int i = 0; i < PERF_FRAMES; i++) {
            const float bar = graph * fminf(g_frame_ms[(g_frame_at + i) % PERF_FRAMES], full) / full;
            ui_rect(pad + step * (float)i, y + graph - bar, fmaxf(1, step), bar, 0x9c9c9c);
        }
        y += graph + pad;
    }
    if (note) ui_text(pad, y, g_note, px, C_WHITE);
    panel_end(4, W - (int)width - (int)pad, (int)pad, (int)width, (int)h);
}
/* render thread (nvn_vk_pcmenu.c) */
int pcmenu_is_open(void) { return g_open != 0; }
int pcmenu_kind(void) { return g_open ? 1 : g_dbg.on || perf_on() || note_on() ? 2 : 0; }
int pcmenu_visible(void) { return pcmenu_kind() != 0; }
int pcmenu_panel_size(int W, int H, int r[4], unsigned *gen) {
    static int drawn_note;
    int kind = pcmenu_kind(), dbg = g_dbg.on, note = note_on() | perf_on() << 1, ok; 
    if (kind == 2 && !dbg) kind = 4;
    if (!kind) return 0;
    AcquireSRWLockExclusive(&g_lock);
    if (kind != 1 && (g_drawn_ver != g_ver || g_for_w != W || g_for_h != H || g_px_kind != kind || drawn_note != note)) {
        if (kind == 2) draw_debug(W, H); else draw_perf(W, H);
        g_drawn_ver = g_ver; drawn_note = note;
    }
    g_for_w = W; g_for_h = H; /* the menu thread draws the menu for this size */
    memcpy(r, g_rect, sizeof g_rect); *gen = g_gen;
    ok = g_px != NULL && g_px_kind == kind;
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}
void pcmenu_panel_read(void *dst, int w, int h) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_px && w == g_pw && h == g_ph) memcpy(dst, g_px, (size_t)w * h * 4);
    ReleaseSRWLockExclusive(&g_lock);
}
int pcmenu_take_work(void) { InterlockedExchange(&g_job, 0); return (int)InterlockedExchange(&g_work, 0); }

/* changes */
static void add_work(LONG bit) { LONG o; do o = g_work; while (InterlockedCompareExchange(&g_work, o | bit, o) != o); }
static void kb_assign(int slot, int col, int vk) {
    if (slot < 0 || slot >= KB_N || (col != 0 && col != 1)) return;
    vk &= 0xff;
    int cur = g_kb[slot], p = cur & 0xff, s = (cur >> 8) & 0xff;
    if (!vk) {
        int next = col == 0 ? s : p;
        if (next == cur || !nnpad_kb_set(slot, next)) return;
        kb_show();
        return;
    }
    if ((col == 0 && p == vk) || (col == 1 && s == vk)) return;
    if ((col == 0 && s == vk) || (col == 1 && p == vk)) {
        int next = col == 0 ? (vk | (p << 8)) : (s ? (s | (vk << 8)) : vk);
        if (!nnpad_kb_set(slot, next)) return;
        kb_show();
        return;
    }
    int old_vk = col == 0 ? p : s;
    for (int j = 0; j < KB_N; j++) {
        if (j == slot) continue;
        int op = g_kb[j] & 0xff, os = (g_kb[j] >> 8) & 0xff;
        if (op == vk) { int rep = old_vk && old_vk != os ? old_vk : 0; nnpad_kb_set(j, rep ? (rep | (os << 8)) : os); }
        else if (os == vk) { int rep = old_vk && old_vk != op ? old_vk : 0; nnpad_kb_set(j, op ? (op | (rep << 8)) : rep); }
    }
    int next = col == 0 ? (vk | (s << 8)) : (p ? (p | (vk << 8)) : vk);
    if (!nnpad_kb_set(slot, next)) return;
    kb_show();
}
static void set_value(int i, int k) {
    const Row *r = &k_rows[i];
    if (g_lock_why[i] || k < 0 || k >= row_count(i)) return;
    if (r->apply == A_QUIT || r->apply == A_KB_RESET || r->apply == A_KB) return;
    if (r->apply == A_BIND) {
        if (k == g_cur[i] && g_b_on) return;
        uint8_t next[16];
        memcpy(next, g_b, 16);
        rb_swap(next, r->slot, (uint8_t)k);
        int is_def = rb_is_default(next);
        if (!nnpad_bind_set(is_def ? NULL : next)) return;
        memcpy(g_b, next, 16);
        g_b_on = !is_def;
        binds_sync();
        return;
    }
    if (r->apply == A_PRESET) {
        if (!g_b_on && rb_is_default(g_b)) return;
        if (!nnpad_bind_set(NULL)) return;
        g_b_on = 0;
        rb_default(g_b);
        binds_sync();
        return;
    }
    if (k == g_cur[i]) return;
    int ok;
    if (r->apply == A_SIZE) { char w[16], h[16]; sscanf(r->val[k], "%15[0-9]x%15[0-9]", w, h); ok = gfx_option_set("width", w) && gfx_option_set("height", h); }
    else if (r->apply == A_PROMPTS) { ok = nnpad_prompts_set(r->val[k]); g_fam = nnpad_button_prompts(); g_letter = nnpad_prompts_by_letter(); }      /* the bind names follow */
    else if (r->apply == A_LAYOUT) { ok = nnpad_layout_set(r->val[k]); g_letter = nnpad_prompts_by_letter(); }
    else if (r->apply == A_DEADZONE) ok = nnpad_deadzone_set(r->val[k]);
    else if (r->apply == A_INV_CAM_X) ok = nnpad_invert_camera_x_set(r->val[k]);
    else if (r->apply == A_INV_CAM_Y) ok = nnpad_invert_camera_y_set(r->val[k]);
    else if (r->apply == A_MOUSE_CAM) ok = nnpad_mouse_cam_set(r->val[k]);
    else ok = gfx_option_set(r->key, r->val[k]);
    if (!ok) return;
    g_cur[i] = k;
    switch (r->apply) {
    case A_VSYNC: display_vsync_apply(); add_work(2); break;
    case A_RATE: gfx_pace_rate_changed(); display_vsync_apply(); lm3_rate_apply(); break;
    case A_WINDOW: if (g_lock_why[i + 1] != 1) g_lock_why[i + 1] = k ? 3 : 0;      /* the size row below: borderless and fullscreen take the monitor's */
        /* fallthrough */
    case A_SIZE: if (!display_window_apply()) g_nowin = 1; break;
    case A_SCALE: if (!g_open) add_work(4); break;         /* (the panel: when it closes) */
    default: break;
    }
    console_log('I', "Configuration LogValueChange", "%s set to: %s%s", r->label, r->name[k], !row_restart(i) ? "" : r->apply == A_SCALE ? " (when the menu closes)" : " (at the next start)");
}
static void activate(int i) {
    if (k_rows[i].apply == A_BIND || k_rows[i].apply == A_KB) { g_cap = i; g_cap_t = GetTickCount64(); g_cap_armed = 0; return; }
    if (k_rows[i].apply == A_PRESET) { set_value(i, 0); return; }
    if (!g_quit_ask) { g_quit_ask = 1; return; }
    g_quit_ask = 0;
    if (k_rows[i].apply == A_KB_RESET) { if (nnpad_kb_reset()) { kb_show(); } }
    else { display_quit(); }
}

/* menu thread */
static void mouse_at(int *x, int *y, int *down) { /* -1 is not over the window */
    *x = *y = -1;
    int display_mouse_down(int vk); /* display.c */
    *down = display_mouse_down(VK_LBUTTON);
#ifdef _WIN32
    POINT p; HWND h = GetForegroundWindow(); DWORD pid = 0;
    if (h) GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) { *down = 0; return; }
    if (GetCursorPos(&p) && ScreenToClient(h, &p)) { *x = p.x; *y = p.y; }
#else
    { extern int display_mouse_pixels(int *x, int *y); display_mouse_pixels(x, y); }
#endif
}
static DWORD WINAPI menu_thread(LPVOID arg) {
    (void)arg;
    int quiet = 1, prev_back = 1, prev_tab = 1, prev_del = 1;
    display_mouse_want(0);
    display_mouse_wheel_take();
    while (g_open && !g_display_close) {
        uint64_t b; int lx, ly, done = 0;
        UiInput in;
        nnhid_menu_read(&b, &lx, &ly);
        enum { BA = 1 << 0, BB = 1 << 1, BL = 1 << 6, BR = 1 << 7, BPLUS = 1 << 10, BMINUS = 1 << 11, BLEFT = 1 << 12, BUP = 1 << 13, BRIGHT = 1 << 14, BDOWN = 1 << 15 };
        in.up = (b & BUP) || ly > 16000 || nnhid_menu_key(VK_UP); in.down = (b & BDOWN) || ly < -16000 || nnhid_menu_key(VK_DOWN);
        in.left = (b & BLEFT) || lx < -16000 || nnhid_menu_key(VK_LEFT); in.right = (b & BRIGHT) || lx > 16000 || nnhid_menu_key(VK_RIGHT);
        in.ok = (b & BA) || nnhid_menu_key(VK_RETURN) || nnhid_menu_key(VK_SPACE);
        in.back = (b & BB) || nnhid_menu_key(VK_ESCAPE) || nnhid_menu_key(VK_BACK);
        in.wheel = display_mouse_wheel_take();
        mouse_at(&in.mx, &in.my, &in.click);
        int tab_prev = (b & BL) || nnhid_menu_key('Q'), tab_next = (b & BR) || nnhid_menu_key('E') || nnhid_menu_key(VK_TAB), del = nnhid_menu_key(0x2E);
        int close_now = nnhid_menu_key(VK_F1) || (b & (BPLUS | BMINUS)) == (BPLUS | BMINUS);
        int any = in.up || in.down || in.left || in.right || in.ok || in.back || in.click || tab_prev || tab_next || del || close_now;
        AcquireSRWLockExclusive(&g_lock);
        if (g_cap >= 0) {
            int kb = k_rows[g_cap].apply == A_KB, esc = nnhid_menu_key(VK_ESCAPE) || close_now;
            uint32_t p = kb ? (uint32_t)nnhid_menu_any_vk() : nnhid_menu_pad();
            g_cap_armed |= !p;
            if (esc || GetTickCount64() - g_cap_t > 8000 || (g_cap_armed && p)) {
                if (!esc && p && kb) kb_assign(k_rows[g_cap].slot, g_cap_col, (int)p);
                else if (!esc && p) {
                    int k = 0;
                    while (k < 15 && !(p >> k & 1)) k++;
                    set_value(g_cap, k);
                }
                g_cap = -1;
            }
            quiet = 1;
        } else if (quiet && !any) quiet = 0;
        if (quiet) { in.up = in.down = in.left = in.right = in.ok = in.back = in.click = in.wheel = 0; tab_prev = tab_next = del = close_now = 0; }
        int back = in.back && !prev_back && !ui_popup();
        if ((tab_prev || tab_next) && !prev_tab && !ui_popup()) {
            int d = tab_prev ? NPAGE - 1 : 1, p = (g_page + d) % NPAGE;
            page_go(p == P_PAD && !pad_there() ? (p + d) % NPAGE : p);
        }
        if (g_for_w && !draw_menu(in, del && !prev_del)) done = 1;
        ReleaseSRWLockExclusive(&g_lock);
        prev_back = in.back; prev_tab = tab_prev || tab_next; prev_del = del;
        if (done || back || close_now) break;
        InterlockedExchange(&g_guest_frozen, !gfx_options()->menu_runs);
        if (!InterlockedExchange(&g_job, 1) && !nvn_front_post_pcmenu()) InterlockedExchange(&g_job, 0);
        Sleep(16);
    }
    InterlockedExchange(&g_release, 0xff);
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < NROW; i++) if (k_rows[i].apply == A_SCALE) g_start[i] = g_cur[i];
    InterlockedExchange(&g_open, 0);
    ReleaseSRWLockExclusive(&g_lock);
    if (!g_display_close) { add_work(4); nvn_front_post_pcmenu(); }
    InterlockedExchange(&g_guest_frozen, 0);
    return 0;
}
static void menu_open(const char *why) {
    if (InterlockedExchange(&g_open, 1)) return;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_inited) menu_init();
    g_fam = nnpad_button_prompts();
    g_letter = nnpad_prompts_by_letter();
    binds_load();
    page_go(0);
    ReleaseSRWLockExclusive(&g_lock);
    InterlockedExchange(&g_guest_frozen, !gfx_options()->menu_runs);      /* the game stops at next SDK call (hostrt.c) */
    HANDLE th = CreateThread(NULL, 0, menu_thread, NULL, 0, NULL);
    if (th) CloseHandle(th); else { InterlockedExchange(&g_guest_frozen, 0); InterlockedExchange(&g_open, 0); }
}
/* nnhid.c */
int pcmenu_gate(uint32_t id, uint64_t buttons) {
    static int prev = 1, test = -1;
    static ULONGLONG t0;
    LONG bit = id < 8 ? 1L << id : 0, o;
    if (g_open) return 1;
    if (id == 0) {
        int f1 = nnhid_menu_key(VK_F1), combo = (buttons & 0xc00) == 0xc00; /* Start + Select (the game uses L3 and R3) */
        {   static int p6 = 1; int f6 = nnhid_menu_key(VK_F1 + 5); /* [hotelluigi] F6: nvn_vk_rt.c's switch. Read here: the keys are the pad thread's (nnhid.c's scripts and recorder are not for two threads) */
            if (f6 && !p6) InterlockedIncrement(&pcmenu_rt_key);
            p6 = f6; }
        {   static const int ek[] = {VK_F1 + 6, 0x68, 0x62, 0x64, 0x66, 0x69, 0x63, 0x6B, 0x6D, 0x6A, 0x6F, 0x60, 0x6E, 0x65, 0x67, 0x61, 0x21, 0x22};      /* [hotelluigi] F7, numpad 8 2 4 6 9 3 + - * / 0 . 5 7 1, PgUp, PgDn */
            LONG held = 0;
            for (int i = 0; i < (int)(sizeof ek / sizeof ek[0]); i++) if (nnhid_menu_key(ek[i])) held |= 1L << i;
            pcmenu_rt_edit = held; }
        if (test < 0) { const char *e = getenv("HL_PCMENU_OPEN"); test = e ? atoi(e) : 0; t0 = GetTickCount64(); }
        if (test > 0 && GetTickCount64() - t0 >= (ULONGLONG)test * 1000) { test = 0; menu_open("HL_PCMENU_OPEN"); return 1; }
        if ((f1 || combo) && !prev && !(g_release & 1)) { prev = 1; menu_open(f1 ? "F1" : "Start + Select"); return 1; }
        prev = f1 || combo;
        if (prev && (g_release & 1)) return 1;
    }
    if (!(g_release & bit)) return 0;
    if (buttons) return 1;
    do o = g_release; while (InterlockedCompareExchange(&g_release, o & ~bit, o) != o);
    return 0;
}
