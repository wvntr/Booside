/* [witchtime] The PC settings menu: a Dear ImGui window (pcmenu_ui.cpp) over the game, for the keys of graphics.ini and controllers.ini.
 *
 * Open: F1 on the keyboard, or Start + Select (Plus + Minus) on player 1's controller; seen at the game's own pad reads
 * (pcmenu_gate, nnhid.c), so nothing runs while it is closed but one key and one mask test per read. While it is open:
 *   - the game is held (graphics.ini menu_pause = off: it goes on, with an idle pad): every guest thread stops at its next SDK call (hostrt.c g_guest_frozen, the console's suspension);
 *     its sound runs dry; the game's pad reads (none while held) get an idle pad, and after the menu
 *     closes too, until the buttons that closed it are let go;
 *   - a thread of its own reads player 1 (nnhid_menu_read: test scripts, the keyboard player's keys, the first controller),
 *     the arrow keys / Enter / Escape / F1 and the mouse, draws the window, and posts a job to the render thread about 60
 *     times a second that presents the game's last picture again with the window over it (nvn_vk_pcmenu.c).
 * A change is written to its file at once (gfx_option_set: comments and other keys kept) and applied while the game runs
 * where the runtime can; resolution_scale when the menu closes. The rest is marked "applies at the next start". A key set by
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
void display_quit(void);
void display_mouse_want(int on);
const char *nnpad_prompts_setting(void);                    /* nnpad_sdl.c */
int nnpad_prompts_set(const char *val);
const char *nnpad_layout_setting(void);
int nnpad_layout_set(const char *val);
int display_mouse_wheel_take(void);

/* A_PROMPTS, A_LAYOUT, A_DEADZONE, A_INV_CAM_X, A_INV_CAM_Y: keys of controllers.ini.
 * A_QUIT: ends the game. A_PRESET / A_BIND: page 1 (Controller) rows. A_KB_RESET .. A_KB: page 2 (Keyboard & mouse), [keyboard] of controllers.ini. */
enum { A_LIVE, A_VSYNC, A_WINDOW, A_SIZE, A_SCALE, A_RESTART, A_PROMPTS, A_LAYOUT, A_DEADZONE, A_INV_CAM_X, A_INV_CAM_Y, A_QUIT, A_PRESET, A_BIND,
       A_KB_RESET, A_MOUSE_CAM, A_MOUSE_SENS, A_MOUSE_INV, A_KB };
#define ROW_VALUES 21
typedef struct {
    const char *key, *label, *help, *env, *dflt;           /* dflt: the reader's value when the key is not in the file */
    int apply, optional;
    const char *val[ROW_VALUES], *name[ROW_VALUES];
    int slot, page;                                        /* slot: A_BIND Pro button 0..15, A_KB [keyboard] binding 0..25 (nnpad_kb_vk); page: the tab, k_pages */
} Row;
#define BIND(key, label, slot) {key, label, "Press A / Enter or click, then the controller button to assign (swaps if already used).", NULL, NULL, A_BIND, 0, {0}, {0}, slot, 1}
#define KB(key, label, slot) {key, label, "Press A / Enter or click, then the key or mouse button to assign (swaps if already used). Del clears it.", NULL, NULL, A_KB, 0, {0}, {0}, slot, 2}
static const Row k_rows[] = {
    /* ---- Tab 0: Graphics ---- */
    {"window", "Display mode", "Windowed: a window of the size below. Borderless and fullscreen cover the monitor the window is on.", NULL, "windowed", A_WINDOW, 0,
     {"windowed", "borderless", "fullscreen"}, {"Windowed", "Borderless", "Fullscreen"}, 0, 0},
    {"size", "Window size", "The window's size in windowed mode. The game is drawn at the internal resolution and shown at this size.", "HL_WINDOW", NULL, A_SIZE, 0,
     {"1280x720", "1600x900", "1920x1080", "2560x1440", "3840x2160"}, {"1280 \xC3\x97 720", "1600 \xC3\x97 900", "1920 \xC3\x97 1080", "2560 \xC3\x97 1440", "3840 \xC3\x97 2160"}, 0, 0},
    {"vsync", "Vertical sync", "Auto: locked to a 60 / 120 / 240 Hz display, else the program's own clock. Off: no waiting, tearing allowed. On: the swapchain's FIFO.", "HL_VK_PRESENT", "auto", A_VSYNC, 0,
     {"auto", "display", "clock", "off", "on", "mailbox"}, {"Auto", "Display", "Clock", "Off", "On", "Mailbox"}, 0, 0},
    {"frame_rate", "Frame rate", "30: the game as made. Higher rates (30 to 960 in graphics.ini) pace the game at that rate while keeping real time. Applies at the next start.", NULL, "30", A_RESTART, 0,
     {"30", "40", "60", "90", "120", "144", "165", "240"}, {"30 fps", "40 fps", "60 fps", "90 fps", "120 fps", "144 fps", "165 fps", "240 fps"}, 0, 0},
    {"frame_time_overlay", "Performance overlay", "The frame rate and the frame time of the last second, at the top right of the picture.", NULL, "off", A_LIVE, 0,
     {"off", "on"}, {"Off", "On"}, 0, 0},
    {"menu_pause", "Pause while this window is open", "On: the game stops while this window is open. Off: it goes on, without your input.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, 0},
    {"console_mode", "Console mode", "Docked: the game renders at 1920 \xC3\x97 1080, as on a TV. Handheld: at 1280 \xC3\x97 720, lighter on the GPU (the Steam Deck starts with it). Applies at the next start.", NULL, "docked", A_RESTART, 0,
     {"docked", "handheld"}, {"Docked (1080p)", "Handheld (720p)"}, 0, 0},
    {"resolution_scale", "Internal resolution", "The size the game renders at, times its own: 1080p docked, 720p handheld (Console mode). Applies when this panel closes. The first time away from 1.0 the game may stop for a while as its shaders are prepared.", "HL_VK_SCALE", "1.0", A_SCALE, 0,
     {"0.4", "0.5", "0.6", "0.75", "0.8", "1.0", "1.2", "1.6", "2.0", "2.4", "3.0"},
     {"0.4 \xC3\x97", "0.5 \xC3\x97", "0.6 \xC3\x97", "0.75 \xC3\x97", "0.8 \xC3\x97", "1.0 \xC3\x97", "1.2 \xC3\x97", "1.6 \xC3\x97", "2.0 \xC3\x97", "2.4 \xC3\x97", "3.0 \xC3\x97"}, 0, 0},
    {"shadow_scale", "Shadow resolution", "Shadow map resolution multiplier (1\xC3\x97 native, 2\xC3\x97 high, 4\xC3\x97 ultra). Higher values sharpen shadows at extra GPU and VRAM cost. Applies when this panel closes.", "HL_SHADOW_SCALE", "1", A_SCALE, 0,
     {"1", "2", "4"}, {"1\xC3\x97 (Native)", "2\xC3\x97 (High)", "4\xC3\x97 (Ultra)"}, 0, 0},
    {"ray_tracing", "Ray tracing (Experimental)", "Experimental: Vulkan hardware ray tracing. Path tracing replaces direct lighting with ray-traced light, bounce GI and reflections; Hybrid adds RT occlusion, shadows, GI and reflections. Press F6 to cycle live. Applies at the next start.", "HL_RAY_TRACING", "off", A_RESTART, 0,
     {"off", "path_tracing", "hybrid"}, {"Off", "Path tracing", "Hybrid"}, 0, 0},
    {"upscaler", "Upscaling", "Experimental: FSR 3.1, DLSS, FSR 4 or XeSS. Native AA smooths edges; Quality to Ultra Performance upscale to internal resolution (above 900p). DLAA and DLSS (Windows and Linux) FSR 4 and XeSS (Windows) need their vendor's files beside booside (Get DLSS, Get FSR 4 and Get XeSS in the launcher's Upscaling settings download them), else FSR 3.1 runs. Applies when this panel closes.", "HL_UPSCALER", "off", A_SCALE, 0,
     {"off", "fsr3", "fsr3_quality", "fsr3_balanced", "fsr3_performance", "fsr3_ultra_performance", "dlaa", "dlss_quality", "dlss_balanced", "dlss_performance", "dlss_ultra_performance",
      "fsr4", "fsr4_quality", "fsr4_balanced", "fsr4_performance", "fsr4_ultra_performance", "xess", "xess_quality", "xess_balanced", "xess_performance", "xess_ultra_performance"},
     {"Off", "FSR 3 Native AA", "FSR 3 Quality", "FSR 3 Balanced", "FSR 3 Performance", "FSR 3 Ultra Performance", "DLAA", "DLSS Quality", "DLSS Balanced", "DLSS Performance", "DLSS Ultra Performance",
      "FSR 4 Native AA", "FSR 4 Quality", "FSR 4 Balanced", "FSR 4 Performance", "FSR 4 Ultra Performance", "XeSS Native AA", "XeSS Quality", "XeSS Balanced", "XeSS Performance", "XeSS Ultra Performance"}, 0, 0},
    {"sharpness", "Sharpness", "Sharpens the picture after the upscaler (FSR 3, DLSS, FSR 4 or XeSS alike). Needs Upscaling on. High values can show bright outlines and more noise.", "HL_SHARPNESS", "0", A_LIVE, 0,
     {"0", "20", "40", "60", "80", "100"}, {"Off", "20 %", "40 %", "60 %", "80 %", "100 %"}, 0, 0},
    {"frame_generation", "Frame generation", "Experimental, Windows. A generated picture between every two frames: twice the frame rate on screen. Needs Upscaling on, a 120 Hz display (or vsync off) and the vendor's files beside booside.exe (Get FSR 4 or Get DLSS in the launcher's Upscaling settings).", "HL_FRAMEGEN", "off", A_LIVE, 0,
     {"off", "on"}, {"Off", "On"}, 0, 0},
    {"frame_generator", "Frame generation: type", "Whose frame generation makes the pictures. FSR: AMD's amd_fidelityfx_loader_vk.dll and amd_fidelityfx_framegeneration_vk.dll. DLSS: NVIDIA's nvngx_dlss.dll and nvngx_dlssg.dll (RTX 40 or newer). Get FSR 4 and Get DLSS in the launcher fetch them.", NULL, "fsr", A_LIVE, 0,
     {"fsr", "dlss"}, {"FSR", "DLSS"}, 0, 0},
    {"frame_generation_hud", "Frame generation: HUD", "On: the generator also gets each frame without the HUD, so HUD elements and prompts stay sharp on generated pictures. Off: finished frame only. Try Off if the HUD flickers.", "HL_FG_HUD", "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, 0},
    {"deband", "Debanding", "Smooths the blocky colour bands of dark fog, glows and walls. Edges and texture are kept. Off shows the picture exactly as the game draws it. Applies live. Not on macOS yet.", "HL_DEBAND", "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, 0},
    {"hdr", "HDR", "Auto: HDR output while the desktop's HDR is on for this monitor. The scene's lights go above white, up to HDR peak; menus and the HUD stay at white.", NULL, "auto", A_LIVE, 0,
     {"auto", "off", "on"}, {"Auto", "Off", "On"}, 0, 0},
    {"hdr_format", "HDR format", "HDR10: 10-bit PQ BT.2020. scRGB: 16-bit linear float (where supported by the display driver).", NULL, "hdr10", A_LIVE, 0,
     {"hdr10", "scrgb"}, {"HDR10", "scRGB"}, 0, 0},
    {"hdr_paper_white", "HDR white", "How bright the game's white is with HDR on. Auto: the desktop's brightness of SDR programs.", NULL, "auto", A_LIVE, 0,
     {"auto", "100", "150", "200", "250", "300", "400"}, {"Auto", "100 nits", "150 nits", "200 nits", "250 nits", "300 nits", "400 nits"}, 0, 0},
    {"hdr_peak", "HDR peak", "How bright the scene's brightest parts get with HDR on: your monitor's peak brightness. Auto: what the desktop says (Linux), 1000 on Windows.", NULL, "auto", A_LIVE, 0,
     {"auto", "400", "600", "800", "1000", "1500", "2000", "4000"}, {"Auto", "400 nits", "600 nits", "800 nits", "1000 nits", "1500 nits", "2000 nits", "4000 nits"}, 0, 0},
    {"hdr_gamma", "HDR gamma", "How the game's colours are read with HDR on. Gamma 2.2: deep blacks, like an SDR monitor. sRGB: lighter dark tones.", NULL, "2.2", A_LIVE, 0,
     {"2.2", "srgb"}, {"Gamma 2.2", "sRGB"}, 0, 0},
    {"button_prompts", "Button prompts", "Which buttons the game shows. Auto follows what you use, pad, keyboard or mouse. The others always show that set.", NULL, "auto", A_PROMPTS, 0,
     {"auto", "playstation", "xbox", "switch", "keyboard"}, {"Auto", "PlayStation", "Xbox", "Switch", "Keyboard"}, 0, 0},
    {"aspect_ratio", "Picture shape", "The shape of the game's own picture. Wider than 16:9 shows more at the sides; Auto is the screen's shape at the start. Applies at the next start.", NULL, "16:9", A_RESTART, 0,
     {"16:9", "auto"}, {"16:9", "Auto"}, 0, 0},
    {"aspect", "Picture fit", "Keep shape: the picture keeps its shape, with black bars on a window of another shape. Stretch: it fills the window.", NULL, "keep", A_LIVE, 0,
     {"keep", "stretch"}, {"Keep shape", "Stretch"}, 0, 0},
    {"hud", "HUD", "Off: no health, money or map on screen in the story, for a clean picture. Menus, button prompts and talk stay.", NULL, "on", A_LIVE, 0,
     {"on", "off"}, {"On", "Off"}, 0, 0},
    {"audio_output", "Audio output", "Surround: the game's own 5.1 mix for a 5.1 or 7.1 output. Stereo: the game mixes down to two channels itself. Applies at the next start.", "HL_AUDIO_CHANNELS", "stereo", A_RESTART, 0,
     {"stereo", "surround"}, {"Stereo", "5.1 surround"}, 0, 0},
    {"volume", "Volume", "The game's loudness. 100 % is the game's own level; above it the loudest passages can distort.", NULL, "100", A_LIVE, 0,
     {"0", "25", "50", "75", "100", "125", "150", "175", "200"}, {"Muted", "25 %", "50 %", "75 %", "100 %", "125 %", "150 %", "175 %", "200 %"}, 0, 0},
    {"language", "Language", "The game's language. Auto follows your system display language. Applies at the next start.", "HL_LANGUAGE", "auto", A_RESTART, 0,
     {"auto", "en-US", "en-GB", "es", "es-419", "fr", "fr-CA", "de", "it", "nl", "ja", "ko", "zh-Hans", "zh-Hant"},
     {"Auto", "English (US)", "English (UK)", "Spanish (Spain)", "Spanish (LatAm)", "French", "French (Canada)", "German", "Italian", "Dutch", "Japanese", "Korean", "Chinese (Simp.)", "Chinese (Trad.)"}, 0, 0},
    {"quit", "Quit to desktop", "Ends the game, as closing its window does. Progress since the last save is lost. Press again to confirm.", NULL, "quit", A_QUIT, 0,
     {"quit"}, {"Quit"}, 0, 0},
    /* ---- Tab 1: Controller ---- */
    {"layout", "Face buttons", "Which button is A, and so confirms. Nintendo: the right one. Xbox / PlayStation: the one marked A, or Cross. Menus, gameplay and prompts follow.", NULL, "auto", A_LAYOUT, 0,
     {"auto", "positional", "labels"}, {"Auto", "Nintendo", "Xbox / PlayStation"}, 0, 1},
    {"deadzone", "Stick dead zone", "Radial dead zone for both controller sticks, to cancel stick drift. Increase if the character or camera moves on its own.", NULL, "0.10", A_DEADZONE, 0,
     {"0.00", "0.05", "0.10", "0.15", "0.20", "0.25", "0.30", "0.35", "0.40", "0.45", "0.50"},
     {"0 %", "5 %", "10 %", "15 %", "20 %", "25 %", "30 %", "35 %", "40 %", "45 %", "50 %"}, 0, 1},
    {"invert_camera_x", "Invert camera X", "Flip the controller's right stick left and right for camera and aiming.", NULL, "off", A_INV_CAM_X, 0,
     {"off", "on"}, {"Off", "On"}, 0, 1},
    {"invert_camera_y", "Invert camera Y", "Flip the controller's right stick up and down for camera and aiming.", NULL, "off", A_INV_CAM_Y, 0,
     {"off", "on"}, {"Off", "On"}, 0, 1},
    {"bind_preset", "Layout", "Reset every gameplay controller button back to Luigi's Mansion 3's default layout.", NULL, "game", A_PRESET, 0,
     {"game"}, {"Default"}, 0, 1},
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
    {"kb_reset", "Reset to defaults", "Every key, mouse button and mouse camera setting back to the defaults. Press again to confirm.", NULL, "reset", A_KB_RESET, 0,
     {"reset"}, {"Reset"}, 0, 2},
    {"mouse_camera", "Mouse aim", "Luigi turns to the cursor when you use the Strobulb or the Poltergust. Esc or Alt+Tab lets the cursor go.", NULL, "on", A_MOUSE_CAM, 0,
     {"off", "on"}, {"Off", "On"}, 0, 2},
    {"mouse_sensitivity", "Mouse sensitivity", "How fast the mouse turns the camera. 1.0 \xC3\x97: full speed at 1200 counts a second.", NULL, "1.0", A_MOUSE_SENS, 0,
     {"0.25", "0.5", "0.75", "1.0", "1.25", "1.5", "2.0", "2.5", "3.0"},
     {"0.25 \xC3\x97", "0.5 \xC3\x97", "0.75 \xC3\x97", "1.0 \xC3\x97", "1.25 \xC3\x97", "1.5 \xC3\x97", "2.0 \xC3\x97", "2.5 \xC3\x97", "3.0 \xC3\x97"}, 0, 2},
    {"mouse_invert_y", "Invert mouse Y", "On: moving the mouse up turns the camera down.", NULL, "off", A_MOUSE_INV, 0,
     {"off", "on"}, {"Off", "On"}, 0, 2},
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
static const char *const k_pages[] = {"Graphics", "Controller", "Keyboard & mouse"};
#define NPAGE ((int)(sizeof k_pages / sizeof k_pages[0]))

static SRWLOCK g_lock = SRWLOCK_INIT;
static volatile LONG g_open, g_work, g_job;
static volatile LONG g_release;                            /* a bit per npad id: that player still holds what was pressed in the menu */
static int g_sel, g_cur[NROW], g_start[NROW], g_shown[NROW], g_lock_why[NROW], g_inited, g_said_restart[NROW], g_nowin;
static char g_raw[NROW][32];                               /* a value of the file that is none of the row's: shown as it is */
static unsigned g_ver;
static int g_env_set[NROW];
static int g_quit_ask;                                     /* Quit confirm */
static int g_fam, g_letter;                                /* whose names the pad's buttons have */
static int g_page, g_page_go, g_cap = -1, g_cap_armed;     /* g_page_go: the window goes to g_page, and the keys to its first row; g_cap: the row waiting for a pad button (or a key) */
static int g_kb[KB_N], g_cap_col;                          /* the keys shown (first | second << 8); the one of the two that waits */
static ULONGLONG g_cap_t;
static uint8_t g_b[16], g_b_start[16];                     /* Controls layout shown & snapshot when opened */
static int g_b_on, g_b_start_on;
/* the environment as the program started */
__attribute__((constructor)) static void pcmenu_env(void) {
    for (int i = 0; i < NROW; i++) g_env_set[i] = k_rows[i].env && getenv(k_rows[i].env) != NULL;
}
static int hdr_rows(void) {      /* what the HDR rows follow: 1 the picture goes out as HDR, 2 HDR (not Off) asks for scRGB (a driver without it gives SDR, and the HDR format row undoes it) */
    return nvn_vk_hdr_on() | (gfx_options()->hdr != 1 && gfx_options()->hdr_scrgb) << 1;
}
static int row_on(int i) {      /* the HDR rows after HDR: while the picture goes out as HDR; HDR format also while it asks for scRGB */
    return g_shown[i] && g_page == k_rows[i].page && (strncmp(k_rows[i].key, "hdr_", 4) || (hdr_rows() & 1) || (!strcmp(k_rows[i].key, "hdr_format") && hdr_rows()));
}
static int row_count(int i) { if (k_rows[i].apply == A_BIND) return 16; int n = 0; while (n < ROW_VALUES && k_rows[i].val[n]) n++; return n; }
static int find_val(int i, const char *v) {
    for (int k = 0; k < row_count(i); k++) {
        if (!_stricmp(k_rows[i].val[k], v)) return k;
        char *e; double a = strtod(v, &e), b = atof(k_rows[i].val[k]);       /* numbers: 1 = 1.0, 0.50 = 0.5 */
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
static void kb_show(void) {                                /* the keys' page from controllers.ini as it is now; a key row's g_cur is its two keys */
    float sens = 1; int inv = 0, cam = nnpad_mouse_cfg(&sens, &inv);
    char sv[16];
    snprintf(sv, sizeof sv, "%.4g", sens);
    for (int k = 0; k < KB_N; k++) g_kb[k] = nnpad_kb_vk(k);
    for (int i = 0; i < NROW; i++) {
        const Row *r = &k_rows[i];
        if (r->apply == A_KB) g_cur[i] = g_kb[r->slot];
        else if (r->apply == A_MOUSE_CAM) g_cur[i] = cam != 0;
        else if (r->apply == A_MOUSE_INV) g_cur[i] = inv != 0;
        else if (r->apply == A_MOUSE_SENS) { if ((g_cur[i] = find_val(i, sv)) < 0) snprintf(g_raw[i], sizeof g_raw[i], "%s \xC3\x97", sv); }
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
    for (int i = 0; i < NROW; i++) if (k_rows[i].page == 2) g_start[i] = g_cur[i];
}
static void page_go(int page) {
    g_page = page; g_page_go = 1;
    g_cap = -1;
    g_quit_ask = 0;
    g_sel = -1;
}
static void menu_init(void) {                              /* the first opening: the file's values = what runs */
    const GfxOptions *o = gfx_options();
    char v[64];
    for (int i = 0; i < NROW; i++) {
        const Row *r = &k_rows[i];
        if (r->apply == A_BIND || r->page == 2) { g_shown[i] = 1; g_lock_why[i] = 0; continue; }      /* (binds_load fills them) */
        int have = r->apply == A_SIZE || r->apply == A_PROMPTS || r->apply == A_LAYOUT || r->apply == A_DEADZONE || r->apply == A_INV_CAM_X || r->apply == A_INV_CAM_Y || r->apply == A_QUIT || r->apply == A_PRESET || gfx_ini_get(r->key, v, sizeof v);
        if (r->apply == A_WINDOW) { static const char *const w[3] = {"windowed", "borderless", "fullscreen"}; snprintf(v, sizeof v, "%s", w[o->window_mode]); have = 1; }      /* what runs: Big Picture's borderless included (gfx_options.c) */
        else if (r->apply == A_SIZE) snprintf(v, sizeof v, "%dx%d", o->width, o->height);      /* HL_WINDOW included */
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

/* ---------------------------------------------------------------- names */
static const char *pad_name(int b) {                       /* the button on a pad of the family in use: by position, its Pro name's place */
    static const char *const sw[16] = {"A", "B", "X", "Y", "Left stick press", "Right stick press", "L", "R", "ZL", "ZR", "Plus", "Minus", "D-pad left", "D-pad up", "D-pad right", "D-pad down"};
    static const char *const face[2][2][4] = {{{"Circle", "Cross", "Triangle", "Square"}, {"Cross", "Circle", "Square", "Triangle"}}, {{"B", "A", "Y", "X"}, {"A", "B", "X", "Y"}}};
    static const char *const ps[6] = {"L1", "R1", "L2", "R2", "Options", "Create"}, *const xb[6] = {"LB", "RB", "LT", "RT", "Menu", "View"};
    if (g_fam != 2 && g_fam != 3) return sw[b];
    if (b < 4) return face[g_fam == 3][g_letter][b];
    if (b >= 6 && b <= 11) return (g_fam == 3 ? xb : ps)[b - 6];
    return sw[b];
}
static const char *kb_vk_label(int vk, char *out, size_t cap) {      /* a key's name in its box */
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
    if (g_cur[i] >= 0 && !strcmp(k_rows[i].key, "resolution_scale")) {      /* issue 142: the height the running game renders at (handheld: 720p scenes) */
        static char b[32];
        snprintf(b, sizeof b, "%s (%dp)", k_rows[i].name[g_cur[i]], (int)(atof(k_rows[i].val[g_cur[i]]) * (gfx_options()->handheld ? 720 : 1080) + 0.5));
        return b;
    }
    return g_cur[i] >= 0 ? k_rows[i].name[g_cur[i]] : g_raw[i];
}
static int row_restart(int i) {                            /* a value that is not the running one yet */
    if (g_cur[i] == g_start[i]) return 0;
    return k_rows[i].apply == A_RESTART || (k_rows[i].apply == A_SCALE && g_open) || ((k_rows[i].apply == A_WINDOW || k_rows[i].apply == A_SIZE) && g_nowin);
}

/* ---------------------------------------------------------------- drawing */
static uint8_t *g_px;                                      /* the panel, opaque BGRA */
static int g_pw, g_ph, g_rect[4], g_for_w, g_for_h, g_px_kind;      /* g_rect: where it goes in the window of g_for_w x g_for_h; g_px_kind: whose pixels it holds (pcmenu_panel_size) */
static unsigned g_drawn_ver = ~0u, g_gen;
enum { C_WHITE = 0xffffff, C_GREY = 0xa0a0a0, C_YELLOW = 0xffe55c, C_LIT = 0x2d5a8c };
static float scale_of(int W, int H) { float s = (float)W / 1280.0f < (float)H / 720.0f ? (float)W / 1280.0f : (float)H / 720.0f; return s < 0.45f ? 0.45f : s; }
/* the frame begun with ui_begin, put at (x, y) of the window in the size w x h */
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
static void row_state(int i, char *t, size_t cap) {        /* what the line under the rows says of row i */
    const Row *r = i >= 0 ? &k_rows[i] : NULL;
    t[0] = 0;
    if (g_cap >= 0) snprintf(t, cap, k_rows[g_cap].apply == A_KB ? "Press any key or mouse button (Esc cancels)" : "Press any controller button (Esc cancels)");
    else if (!r) return;
    else if (r->apply == A_QUIT && g_quit_ask) snprintf(t, cap, "Press again to quit");
    else if (r->apply == A_KB_RESET && g_quit_ask) snprintf(t, cap, "Press again to reset");
    else if (g_lock_why[i] == 1) snprintf(t, cap, "Set by the environment variable %s", r->env);
    else if (g_lock_why[i] == 3) snprintf(t, cap, "Borderless and fullscreen use the monitor's size");
    else if (g_lock_why[i] == 2) snprintf(t, cap, "Set by profile = low in graphics.ini");
    else if (row_restart(i)) snprintf(t, cap, "Saved; applies %s", r->apply == A_SCALE ? "when this window closes" : "at the next start");
    else if (g_cur[i] != g_start[i]) snprintf(t, cap, "Applied and saved");
}
static float g_win[4] = {20, 20, 640, 0};                  /* the menu's place and size at scale 1 (height 0: down to the window's edge) */
static int pad_there(void) { for (int i = 0; i < 8; i++) if (nnpad_present(i)) return 1; return 0; }
/* dragged by its title bar or resized by its edges and corners; the pointer is not ImGui's meanwhile. in's mouse: the window's pixels */
static void win_drag(UiInput *in, float s) {
    enum { MOVE = 1, LEFT = 2, RIGHT = 4, TOP = 8, BOTTOM = 16 };
    static int mode, down, ox, oy;
    static float was[4];                                   /* the window as it was grabbed */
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
    g_win[2] = fminf(fmaxf(g_win[2], 360), W); g_win[3] = fminf(fmaxf(g_win[3], 240), H);      /* never smaller than usable, never outside */
    g_win[0] = fmaxf(0, fminf(g_win[0], W - g_win[2])); g_win[1] = fmaxf(0, fminf(g_win[1], H - g_win[3]));
    if (mode) in->click = 0, in->mx = -1;
}
/* the menu's window (its thread, under the lock); 0: its close button was pressed. in's mouse: the window's pixels */
static int draw_menu(UiInput in, int del) {
    float s = scale_of(g_for_w, g_for_h);
    win_drag(&in, s);
    int x = (int)(g_win[0] * s), y = (int)(g_win[1] * s), w = (int)(g_win[2] * s), h = (int)(g_win[3] * s), open, go, sel = -1, pad = pad_there();
    if (w < 1 || h < 1) return 1;
    if (!pad && g_page == 1) page_go(0);
    go = g_page_go;
    if (in.mx >= 0) { in.mx -= x; in.my -= y; if (in.mx < 0) in.mx = -1; }
    ui_begin(w, h, s, &in);
    open = ui_menu("Booside");
    int page = ui_tabs(k_pages, NPAGE, g_page, go, pad ? 0 : 1 << 1);
    if (page != g_page) { g_page = page; g_quit_ask = 0; g_sel = -1; }
    g_page_go = 0;
    ui_rows(7);
    for (int i = 0, first = 1; i < NROW; i++) {
        const Row *r = &k_rows[i];
        if (!row_on(i)) continue;
        ui_row(i, r->label, row_restart(i), first && go);
        first = 0;
        if (r->apply == A_KB) {                            /* its two keys */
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

/* [lm3] A list shown over the running game (kind 2), for a game's debug menu (lm3/runtime/debug_menu.c): a title, the
 * rows around the chosen one, a hint line. Opaque, at the top left; the game is not held and takes its own input.
 * n < 0 hides it. Drawn again only when what it shows changed. */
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
    for (int i = -2; i < g_dbg.n; i++) {                   /* as wide as its widest line */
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
/* The performance overlay (frame_time_overlay = on): display.c's last second at the top right, over the running game as
 * the debug list is (kind 2), which is shown instead of it while it is on. Drawn again only when its text changed. */
static char g_perf[48];
void pcmenu_perf(int fps, double ms, int fg) {      /* fg: frame generation's pictures in that second (0: off) */
    char t[sizeof g_perf];
    if (fg > 0) snprintf(t, sizeof t, "%d(%d) fps  %.1f ms", fps + fg, fps, ms);      /* on screen (the game's own), the game's frame time: "120(60) fps  16.7 ms" */
    else snprintf(t, sizeof t, "%d fps  %.1f ms", fps, ms);
    AcquireSRWLockExclusive(&g_lock);
    if (strcmp(t, g_perf)) { strcpy(g_perf, t); g_ver++; }
    ReleaseSRWLockExclusive(&g_lock);
}
static int perf_on(void) { return g_perf[0] && gfx_options()->overlay; }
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
    float s = scale_of(W, H), px = 17 * s;
    char t[sizeof g_perf + sizeof g_note + 4];
    snprintf(t, sizeof t, "%s%s%s", perf_on() ? g_perf : "", perf_on() && note_on() ? "  |  " : "", note_on() ? g_note : "");
    ui_begin(W, H, s, NULL);
    int pad = (int)(8 * s), w = (int)ui_text_w(t, px) + 2 * pad, h = (int)(26 * s);
    ui_rect(0, 0, (float)w, (float)h, 0x202020);
    ui_text((float)pad, 4.5f * s, t, px, C_YELLOW);
    panel_end(4, W - w - pad, pad, w, h);
}
/* render thread (nvn_vk_pcmenu.c): the panel (or the hint) for this window size, drawn again when something changed */
int pcmenu_is_open(void) { return g_open != 0; }
int pcmenu_kind(void) { return g_open ? 1 : g_dbg.on || perf_on() || note_on() ? 2 : 0; }      /* what is shown: the menu, a debug list or the performance overlay */
int pcmenu_visible(void) { return pcmenu_kind() != 0; }
int pcmenu_panel_size(int W, int H, int r[4], unsigned *gen) {
    static int drawn_note;
    int kind = pcmenu_kind(), dbg = g_dbg.on, note = note_on() | perf_on() << 1, ok;      /* what the overlay's box holds */
    if (kind == 2 && !dbg) kind = 4;                       /* the performance overlay: the renderer's kind 2, its own drawing */
    if (!kind) return 0;
    AcquireSRWLockExclusive(&g_lock);
    if (kind != 1 && (g_drawn_ver != g_ver || g_for_w != W || g_for_h != H || g_px_kind != kind || drawn_note != note)) {      /* (note: its time ran out, or the overlay was switched) */
        if (kind == 2) draw_debug(W, H); else draw_perf(W, H);
        g_drawn_ver = g_ver; drawn_note = note;
    }
    g_for_w = W; g_for_h = H;                              /* (the menu's thread draws the menu for this size) */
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

/* ---------------------------------------------------------------- changes */
static void add_work(LONG bit) { LONG o; do o = g_work; while (InterlockedCompareExchange(&g_work, o | bit, o) != o); }
/* one key of an action (col 0 the first, 1 the second) set, or emptied (vk 0). Another action that had the key gets this
 * one's old key in its place and keeps its other key (Enter, Backspace, the arrows stay the menus'); the row's own other
 * key: the two change places */
static void kb_assign(int slot, int col, int vk) {
    if (slot < 0 || slot >= KB_N || (col != 0 && col != 1)) return;
    vk &= 0xff;
    int cur = g_kb[slot], p = cur & 0xff, s = (cur >> 8) & 0xff;
    if (!vk) {
        int next = col == 0 ? s : p;
        if (next == cur || !nnpad_kb_set(slot, next)) return;
        kb_show();
        printf("pcmenu: kb[%d] key %d cleared -> 0x%04x (applied)\n", slot, col + 1, next);
        return;
    }
    if ((col == 0 && p == vk) || (col == 1 && s == vk)) return;
    if ((col == 0 && s == vk) || (col == 1 && p == vk)) {
        int next = col == 0 ? (vk | (p << 8)) : (s ? (s | (vk << 8)) : vk);
        if (!nnpad_kb_set(slot, next)) return;
        kb_show();
        printf("pcmenu: kb[%d] first and second key changed places -> 0x%04x (applied)\n", slot, next);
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
    { char lb[24]; printf("pcmenu: kb[%d] key %d = %s (applied)\n", slot, col + 1, kb_vk_label(vk, lb, sizeof lb)); }
}
static void set_value(int i, int k) {                    /* value k of row i: written, and applied where it can be */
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
        printf("pcmenu: %s = %s (applied)\n", r->key, pad_name(k));
        return;
    }
    if (r->apply == A_PRESET) {
        if (!g_b_on && rb_is_default(g_b)) return;
        if (!nnpad_bind_set(NULL)) return;
        g_b_on = 0;
        rb_default(g_b);
        binds_sync();
        printf("pcmenu: bind_preset = default (applied)\n");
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
    else if (r->apply == A_MOUSE_SENS) ok = nnpad_mouse_sens_set(r->val[k]);
    else if (r->apply == A_MOUSE_INV) ok = nnpad_mouse_inv_set(r->val[k]);
    else ok = gfx_option_set(r->key, r->val[k]);
    if (!ok) return;
    g_cur[i] = k;
    switch (r->apply) {
    case A_VSYNC: display_vsync_apply(); add_work(2); break;
    case A_WINDOW: if (g_lock_why[i + 1] != 1) g_lock_why[i + 1] = k ? 3 : 0;      /* the size row below: borderless and fullscreen take the monitor's */
        /* fallthrough */
    case A_SIZE: if (!display_window_apply()) g_nowin = 1; break;
    case A_SCALE: if (!g_open) add_work(4); break;         /* (the panel: when it closes) */
    default: break;
    }
    console_log('I', "Configuration LogValueChange", "%s set to: %s%s", r->label, r->name[k], !row_restart(i) ? "" : r->apply == A_SCALE ? " (when the menu closes)" : " (at the next start)");
}
static void activate(int i) {                              /* row i's button was pressed */
    if (k_rows[i].apply == A_BIND || k_rows[i].apply == A_KB) { g_cap = i; g_cap_t = GetTickCount64(); g_cap_armed = 0; return; }
    if (k_rows[i].apply == A_PRESET) { set_value(i, 0); return; }
    if (!g_quit_ask) { g_quit_ask = 1; return; }         /* Quit, Reset: pressed again to confirm */
    g_quit_ask = 0;
    if (k_rows[i].apply == A_KB_RESET) { if (nnpad_kb_reset()) { kb_show(); printf("pcmenu: keyboard and mouse reset to the defaults\n"); } }
    else { printf("pcmenu: Quit to desktop chosen\n"); display_quit(); }
}

/* ---------------------------------------------------------------- the menu's thread */
static void mouse_at(int *x, int *y, int *down) {          /* window pixels; -1 = not over the window */
    *x = *y = -1;
    int display_mouse_down(int vk);                        /* display.c: not a press on the title bar */
    *down = display_mouse_down(VK_LBUTTON);
#ifdef _WIN32
    POINT p; HWND h = GetForegroundWindow(); DWORD pid = 0;
    if (h) GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) { *down = 0; return; }       /* another program in front: its pointer and clicks are not ours (as nnhid.c's keyboard_ours) */
    if (GetCursorPos(&p) && ScreenToClient(h, &p)) { *x = p.x; *y = p.y; }
#else
    { extern int display_mouse_pixels(int *x, int *y); display_mouse_pixels(x, y); }
#endif
}
static DWORD WINAPI menu_thread(LPVOID arg) {
    (void)arg;
    int quiet = 1, prev_back = 1, prev_tab = 1, prev_del = 1;      /* quiet: what is held since before (the F1 that opened it, the key a row just took) does nothing until it is let go */
    float sens; int inv;
    display_mouse_want(0);                                 /* the cursor back for the menu (the mouse camera lets it go) */
    display_mouse_wheel_take();                            /* (what the wheel did in the game is not the menu's) */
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
        if (g_cap >= 0) {                                  /* waiting for a controller button (a key row: a key or mouse button); what is held now must release first */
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
            page_go(p == 1 && !pad_there() ? (p + d) % NPAGE : p);
        }
        if (g_for_w && !draw_menu(in, del && !prev_del)) done = 1;
        ReleaseSRWLockExclusive(&g_lock);
        prev_back = in.back; prev_tab = tab_prev || tab_next; prev_del = del;
        if (done || back || close_now) break;
        InterlockedExchange(&g_guest_frozen, !gfx_options()->menu_runs);
        if (!InterlockedExchange(&g_job, 1) && !nvn_front_post_pcmenu()) InterlockedExchange(&g_job, 0);
        Sleep(16);
    }
    InterlockedExchange(&g_release, 0xff);                 /* each player reads an idle pad until it has let go of everything */
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < NROW; i++) if (k_rows[i].apply == A_SCALE) g_start[i] = g_cur[i];
    InterlockedExchange(&g_open, 0);
    ReleaseSRWLockExclusive(&g_lock);
    if (!g_display_close) { add_work(4); nvn_front_post_pcmenu(); }      /* before the game goes on: its next commands come after the job */
    InterlockedExchange(&g_guest_frozen, 0);
    if (nnpad_mouse_cfg(&sens, &inv)) display_mouse_want(1);
    printf("pcmenu: closed\n");
    fflush(stdout);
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
    InterlockedExchange(&g_guest_frozen, !gfx_options()->menu_runs);      /* the game stops at its next SDK call (hostrt.c) */
    printf("pcmenu: opened (%s)\n", why);
    fflush(stdout);
    HANDLE th = CreateThread(NULL, 0, menu_thread, NULL, 0, NULL);
    if (th) CloseHandle(th); else { InterlockedExchange(&g_guest_frozen, 0); InterlockedExchange(&g_open, 0); }
}
/* nnhid.c, at every pad state the game reads: opens the menu, and says when the game gets an idle pad */
int pcmenu_gate(uint32_t id, uint64_t buttons) {
    static int prev = 1, test = -1;
    static ULONGLONG t0;
    LONG bit = id < 8 ? 1L << id : 0, o;
    if (g_open) return 1;
    if (id == 0) {
        int f1 = nnhid_menu_key(VK_F1), combo = (buttons & 0xc00) == 0xc00;      /* Start + Select (the game uses L3 and R3) */
        {   static int p6 = 1; int f6 = nnhid_menu_key(VK_F1 + 5);      /* [hotelluigi] F6: nvn_vk_rt.c's switch. Read here: the keys are the pad thread's (nnhid.c's scripts and recorder are not for two threads) */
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
        if (prev && (g_release & 1)) return 1;             /* the F1 that closed it is still down */
    }
    if (!(g_release & bit)) return 0;
    if (buttons) return 1;
    do o = g_release; while (InterlockedCompareExchange(&g_release, o & ~bit, o) != o);
    return 0;
}
