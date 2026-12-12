/* nnpad_sdl.c: every pad the game can see, through SDL3 (public release 3.4.18, reference\upstream).
 * SDL is started with the gamepad / joystick / events subsystems only: no video, no window, nothing that touches this
 * process's window messages. Devices are enumerated with SDL_GetJoysticks on each poll (hot-plug by diffing the list);
 * SDL's own event queue is flushed unread. A device SDL has a mapping for is opened as a GAMEPAD (Xbox, PlayStation,
 * Switch Pro / Joy-Con, GameCube adapter, 8BitDo, generic mapped HID / DirectInput pads); one without a mapping is
 * opened as a plain JOYSTICK and gets a guessed default (buttons in order, hat 0 = d-pad, axes 0..3 = sticks) that
 * controllers.ini or `--pad-map` corrects.
 * What the file does and how it is written: see the comment block written to controllers.ini (default_ini below)
 * and plan\phases\C1_controllers.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <windows.h>
#include <SDL3/SDL.h>
#include "nnpad.h"

#define MAXDEV 16
#define MAXCFG 64
enum { SK_NONE = 0, SK_BTN, SK_AXP, SK_AXN, SK_HAT, SK_AXF };
typedef struct { unsigned char kind, raw; short idx; } Src;     /* raw: joystick numbering (button3, axis2, hat0up); else SDL gamepad names */
typedef struct {
    char guid[40], name[80];
    int layout;                 /* -1 unset, 0 positional, 1 labels, 2 auto */
    float dz, outer, trig, rstr;/* < 0 = unset */
    int rumble;                 /* -1 unset */
    int inv_cam_x, inv_cam_y;   /* -1 unset, 0 off, 1 on */
    int inv[4];
    Src axis[4]; char has_axis[4];
    Src map[16][4]; int nmap[16];       /* -1 = unset: the default for this device */
} DevCfg;
typedef struct {
    char path[MAX_PATH]; ULONGLONG mtime;
    DevCfg def; DevCfg dev[MAXCFG]; int ndev;
    char pguid[8][40]; int pnone[8];    /* [players]: a GUID reserves the slot for that device, none = nobody */
    char ignore[16][40]; int nignore;   /* [general] ignore = <GUID>: devices that are never used */
    int kb_player;                      /* -2 auto, -1 none, 0..7 */
    int kb_vk[KB_N];                    /* [Recomps#1] up to two keys per binding: vk | vk2 << 8 */
    int mouse_cam, mouse_inv;           /* [Recomps#1] [keyboard] mouse_camera (default on), mouse_invert_y */
    float mouse_sens;                   /* [Recomps#1] [keyboard] mouse_sensitivity (default 1.0) */
    int prompts;                        /* [Recomps#1] [general] button_prompts: 0 auto, 1 switch, 2 playstation, 3 xbox */
    int input;                          /* [Recomps#1] [general] input: 0 both, 1 keyboard (pads unused), 2 controller (keyboard and mouse unused) */
    int bind_on;                        /* [lm3] [general] bind_controls: 1 = custom gameplay Pro button permutation in bind[16] */
    unsigned char bind[16];
} Cfg;
typedef struct {
    int used, ignored;
    SDL_JoystickID id; SDL_Gamepad *gp; SDL_Joystick *js;
    int slot, wireless, dropped, nbtn, naxes, nhats, gtype, has_accel, has_gyro, virt;
    int motion_live, sensor_retries, sensor_stalled;
    ULONGLONG added_ms, sensor_retry_ms, sensor_rx_ms, sensor_live_ms;
    float last_accel[3], gyro_bias[3], gyro_ref[3], accel_ref[3];
    double gyro_sum[3];
    int gyro_cal_n, gyro_cal_done;
    int side; float side_a[3], side_g[3];   /* Steam's stand-in pad fed from the real controller's HID reports: 1 = Steam Deck (#108), 2 = Steam Controller (#160) */
    SDL_hid_device *side_hid; char side_path[160]; ULONGLONG side_imu_try, side_rx_ms; int side_imu_n;
    ULONGLONG gyro_cal_start_ms;
    char guid[40], name[80];
    Uint16 rl, rh, rwant_l, rwant_h; int rpend; ULONGLONG rsent;
    int armed;                          /* [witchtime] stick axes (bit i = LX LY RX RY) of an unmapped joystick seen near the centre */
    uint64_t handover_btn;              /* #38: button state snapshot while player 1 has no pad (rising-edge handover) */
    int pick, pick_lr;                  /* #160: order in which it pressed L + R in the controller applet (0 = not yet); both held on the last poll */
} Dev;

static const char *const g_pro[16] = {"A", "B", "X", "Y", "STICK_L", "STICK_R", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN"};
static const char *const g_gpbtn[] = {"south", "east", "west", "north", "back", "guide", "start", "leftstick", "rightstick", "leftshoulder", "rightshoulder",
    "dpup", "dpdown", "dpleft", "dpright", "misc1", "rightpaddle1", "leftpaddle1", "rightpaddle2", "leftpaddle2", "touchpad", "misc2", "misc3", "misc4", "misc5", "misc6"};
static const char *const g_gpax[6] = {"leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger"};
static const char *const g_stk[4] = {"LX", "LY", "RX", "RY"};
static const char *const g_kbn[KB_N] = {"A", "B", "X", "Y", "STICK_L", "STICK_R", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN",
    "LSTICK_LEFT", "LSTICK_UP", "LSTICK_RIGHT", "LSTICK_DOWN", "RSTICK_LEFT", "RSTICK_UP", "RSTICK_RIGHT", "RSTICK_DOWN", "WALK"};
/* the default layout, made for an action game (Bayonetta 3's Type A): X punch,
 * A kick / confirm, B jump / back, Y shoot, ZL Demon Slave, L weapon switch, ZR dodge, R stance change, right stick press
 * camera / lock-on, left stick press waypoint, D-pad left / up / right Demon Select, down taunt, Minus subscreen, Plus pause.
 * X = left mouse, A = right mouse or Enter, B = Space or Backspace, Y = E, ZL = Q or mouse 4, L = R, ZR = left Shift, R = F,
 * STICK_R = middle mouse or V, STICK_L = C, D-pad = the arrows or 1 2 3 (demons) and T (taunt), Minus = Tab, Plus = Esc,
 * left stick = W A S D (walk: left Ctrl), right stick = I J K L and the mouse */
#define KB2(a, b) ((a) | (b) << 8)
static const int g_kb_default[KB_N] = {KB2(VK_RBUTTON, VK_RETURN), KB2(VK_SPACE, VK_BACK), VK_LBUTTON, 'E', 'C', KB2(VK_MBUTTON, 'V'),
    'R', 'F', KB2('Q', VK_XBUTTON1), VK_SHIFT, VK_ESCAPE, VK_TAB, KB2(VK_LEFT, '1'), KB2(VK_UP, '2'), KB2(VK_RIGHT, '3'), KB2(VK_DOWN, 'T'),
    'A', 'W', 'D', 'S', 'J', 'I', 'L', 'K', VK_LCONTROL};

static CRITICAL_SECTION g_cs;
static volatile LONG g_cs_ready;
static int g_sdl_ok, g_inited, g_only_virtual, g_quiet;
static Cfg g_cfg;
static Dev g_dev[MAXDEV];
static struct { char guid[40]; int slot; } g_mem[32];
static int g_mem_n;
static int g_kb_slot = -3;                  /* resolved lazily */
static int g_kb_shared;                     /* [Recomps#1] pads may take the keyboard's slot too (merged; finding 106) */
static ULONGLONG g_init_ms;
static LARGE_INTEGER g_qpf, g_last_poll;
static ULONGLONG g_last_cfg_check, g_last_scan_ms;
static int g_p1_empty;                      /* #38: slot 0 had no pad on the previous poll (handover baseline armed) */
static int g_pick;                          /* #160: the controller applet is choosing players: the next order number, 0 = closed */

static void lock(void) { if (!g_cs_ready) { if (InterlockedCompareExchange(&g_cs_ready, 2, 0) == 0) { InitializeCriticalSection(&g_cs); g_cs_ready = 1; } while (g_cs_ready != 1) Sleep(0); } EnterCriticalSection(&g_cs); }
static void unlock(void) { LeaveCriticalSection(&g_cs); }
#define say(...) do { if (!g_quiet) printf(__VA_ARGS__); } while (0)

/* ================================================================ sources
 * gamepad devices: south east west north back guide start leftstick rightstick leftshoulder rightshoulder dpup dpdown dpleft dpright
 *                  misc1 rightpaddle1 leftpaddle1 rightpaddle2 leftpaddle2 touchpad misc2..misc6, and the axes leftx lefty rightx righty
 *                  lefttrigger righttrigger with an optional + or - (half of the axis).
 * any device:      button<N>, axis<N>[+|-], hat<N>up|right|down|left (the device's own numbering, 0-based) */
static void src_name(Src s, char *o, size_t n) {
    static const char *const dir[4] = {"up", "right", "down", "left"};
    o[0] = 0;
    if (s.kind == SK_NONE) snprintf(o, n, "none");
    else if (!s.raw && s.kind == SK_BTN) snprintf(o, n, "%s", s.idx >= 0 && s.idx < (int)(sizeof g_gpbtn / sizeof g_gpbtn[0]) ? g_gpbtn[s.idx] : "?");
    else if (!s.raw) snprintf(o, n, "%s%s", s.idx >= 0 && s.idx < 6 ? g_gpax[s.idx] : "?", s.kind == SK_AXP ? (s.idx >= 4 ? "" : "+") : s.kind == SK_AXN ? "-" : "");
    else if (s.kind == SK_BTN) snprintf(o, n, "button%d", s.idx);
    else if (s.kind == SK_HAT) { int d = 0; while (d < 3 && !((s.idx & 15) >> d & 1)) d++; snprintf(o, n, "hat%d%s", s.idx >> 4, dir[d]); }
    else snprintf(o, n, "axis%d%s", s.idx, s.kind == SK_AXP ? "+" : s.kind == SK_AXN ? "-" : "");
}
static int src_parse(const char *t, Src *s) {
    char b[48];
    size_t n;
    memset(s, 0, sizeof *s);
    while (*t == ' ' || *t == '\t') t++;
    snprintf(b, sizeof b, "%s", t);
    n = strlen(b);
    while (n && (b[n - 1] == ' ' || b[n - 1] == '\t' || b[n - 1] == '\r' || b[n - 1] == '\n')) b[--n] = 0;
    if (!_stricmp(b, "none") || !b[0]) return 1;
    for (int i = 0; i < (int)(sizeof g_gpbtn / sizeof g_gpbtn[0]); i++) if (!_stricmp(b, g_gpbtn[i])) { s->kind = SK_BTN; s->idx = (short)i; return 1; }
    for (int i = 0; i < 6; i++) {
        size_t l = strlen(g_gpax[i]);
        if (_strnicmp(b, g_gpax[i], l)) continue;
        if (!b[l]) { s->kind = i >= 4 ? SK_AXP : SK_AXF; s->idx = (short)i; return 1; }
        if (!b[l + 1] && (b[l] == '+' || b[l] == '-')) { s->kind = b[l] == '+' ? SK_AXP : SK_AXN; s->idx = (short)i; return 1; }
    }
    s->raw = 1;
    if (!_strnicmp(b, "button", 6) && b[6] >= '0' && b[6] <= '9') { s->kind = SK_BTN; s->idx = (short)atoi(b + 6); return 1; }
    if (!_strnicmp(b, "axis", 4) && b[4] >= '0' && b[4] <= '9') {
        char *e; int i = (int)strtol(b + 4, &e, 10);
        s->idx = (short)i; s->kind = *e == '+' ? SK_AXP : *e == '-' ? SK_AXN : SK_AXF;
        return !*e || ((*e == '+' || *e == '-') && !e[1]);
    }
    if (!_strnicmp(b, "hat", 3) && b[3] >= '0' && b[3] <= '9') {
        char *e; int h = (int)strtol(b + 3, &e, 10);
        static const char *const dir[4] = {"up", "right", "down", "left"};
        for (int d = 0; d < 4; d++) if (!_stricmp(e, dir[d])) { s->kind = SK_HAT; s->idx = (short)(h << 4 | 1 << d); return 1; }
    }
    memset(s, 0, sizeof *s);
    return 0;
}

/* ================================================================ configuration */
static const char *const g_default_ini =
"; controllers.ini: pads and keyboard for the native build (read by nnpad_sdl.c; reloaded within a second of being saved).\r\n"
"; Lines starting with ; or # are comments. Names are not case sensitive. Delete this file to get it written again.\r\n"
";\r\n"
"; Find out what SDL sees:       hotel-luigi-runtime --pad-test       (devices, GUIDs, live button names)\r\n"
"; Map a pad by pressing keys:   hotel-luigi-runtime --pad-map 1      (player 1; writes a [device <GUID>] section below)\r\n"
";\r\n"
"; Pro Controller buttons: A B X Y STICK_L STICK_R L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN\r\n"
"; Sources on a pad SDL has a mapping for: south east west north back guide start leftstick rightstick leftshoulder\r\n"
";   rightshoulder dpup dpdown dpleft dpright misc1 rightpaddle1 leftpaddle1 rightpaddle2 leftpaddle2 touchpad misc2..misc6\r\n"
";   and the axes leftx lefty rightx righty lefttrigger righttrigger (leftx+ / leftx- = the positive / negative half).\r\n"
"; Sources on any device (the device's own numbers, from 0): button<N>  axis<N>[+|-]  hat<N>up|right|down|left\r\n"
"\r\n"
"[general]\r\n"
"; Face buttons. positional = the button in Nintendo's A position (right) acts as A: right = A, bottom = B, top = X, left = Y.\r\n"
";   labels = the printed letter decides (an Xbox pad's A is Pro A; on a PlayStation pad Cross is A, Circle B, Square X,\r\n"
";   Triangle Y), and the PlayStation / Xbox button pictures follow it. auto = labels for GameCube controllers, positional otherwise.\r\n"
";   A confirms in the menus and B goes back, so this also picks the confirm button. Gameplay alone: bind_controls below.\r\n"
"layout = auto\r\n"
"; Radial dead zone and outer zone of the sticks (fractions of full travel): inside the dead zone nothing, beyond the outer\r\n"
"; zone full deflection; the stick is rescaled in between and its length is limited to 1 (circular gate).\r\n"
"deadzone = 0.10\r\n"
"outer_zone = 0.98\r\n"
"; Invert the controller's right stick (camera / aiming) axes: on / off. (Mouse camera has mouse_invert_y under [keyboard].)\r\n"
"invert_camera_x = off\r\n"
"invert_camera_y = off\r\n"
"; Trigger travel (0..1) from which ZL / ZR (or any axis mapped to a button) counts as pressed.\r\n"
"trigger_threshold = 0.33\r\n"
"; Vibration: on / off and a strength factor (0..2)\r\n"
"rumble = on\r\n"
"rumble_strength = 1.0\r\n"
"; Button prompts the game shows: auto (follows what you use, at once: a PlayStation pad -> playstation, an Xbox pad -> xbox,\r\n"
";   other pads -> switch, keyboard or mouse -> keyboard, and no pad -> keyboard), switch, playstation, xbox, keyboard (the keys\r\n"
";   bound in [keyboard] below). All built in, no mod needed.\r\n"
"button_prompts = auto\r\n"
"; Gameplay controller button layout (set from F1 > Controls): game (default), or 16 comma-separated Pro button names\r\n"
";   in order A B X Y STICK_L STICK_R L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN. Applies to gameplay and prompts only.\r\n"
"bind_controls = game\r\n"
"; Which input the game takes: both (pads and the keyboard + mouse, merged), keyboard (pads are ignored), controller (the\r\n"
";   keyboard and mouse are ignored). The keyboard part takes effect when the game starts, the pads part at once.\r\n"
"input = both\r\n"
"; Devices that must never be used (GUIDs from --pad-test; e.g. a keyboard receiver that presents itself as a joystick). One line per device:\r\n"
"; ignore = 03000000efbe00006d04000000000000\r\n"
"\r\n"
"[players]\r\n"
"; Which device is player 1..8: auto (first free slot when it connects; a pad that comes back gets its old slot if free),\r\n"
"; a device GUID (from --pad-test; that slot is kept for that device) or none (nobody uses the slot).\r\n"
"player1 = auto\r\nplayer2 = auto\r\nplayer3 = auto\r\nplayer4 = auto\r\nplayer5 = auto\r\nplayer6 = auto\r\nplayer7 = auto\r\nplayer8 = auto\r\n"
"\r\n"
"[keyboard]\r\n"
"; auto = player 1, together with player 1's pad (a one-player game reads only player 1); 1..8 = that\r\n"
"; player (merged with the pad of that player); none = no keyboard.\r\n"
"; The environment variable HL_KEYBOARD_PLAYER (0 = none, 1..8) overrides this line. The keyboard counts only while the game window has the focus.\r\n"
"player = auto\r\n"
"; Keys: a letter or digit, LEFT UP RIGHT DOWN ENTER BACKSPACE SPACE TAB ESC SHIFT CTRL ALT LSHIFT RSHIFT LCTRL RCTRL LALT RALT F1..F12,\r\n"
"; NUM0..NUM9 NUMPLUS NUMMINUS NUMMUL NUMDIV NUMDOT, MOUSE1..MOUSE5 (left, right, middle, back, forward), INS DEL HOME END PAGEUP PAGEDOWN CAPSLOCK,\r\n"
"; punctuation (e.g. + - . / ; [ ] ', PLUS MINUS COMMA), or 0x<virtual key code>; none = unbound. Two keys for one button: separated by a comma\r\n"
"; (A = MOUSE2, ENTER). Pad and keyboard work at the same time (no switch needed). The Pro Controller buttons and what they do in Luigi's Mansion 3:\r\n"
"; Dark-Light Device (hold)\r\n"
"X = MOUSE1\r\n"
"; Strobulb / interact / Slam; confirm in menus\r\n"
"A = MOUSE2, ENTER\r\n"
"; back in menus\r\n"
"B = SPACE, BACKSPACE\r\n"
"; Suction Shot (plunger)\r\n"
"Y = E\r\n"
"; Poltergust suction (hold); ZL + ZR = Burst\r\n"
"ZR = SHIFT\r\n"
"; Poltergust blow (hold); ZL + ZR = Burst\r\n"
"ZL = Q, MOUSE4\r\n"
"; Suction Shot (alternate); L + R = Dark-Light\r\n"
"L = R\r\n"
"; Strobulb (alternate); L + R = Dark-Light\r\n"
"R = F\r\n"
"; Gooigi\r\n"
"STICK_R = MOUSE3, V\r\n"
"; left stick press\r\n"
"STICK_L = C\r\n"
"; pause (also lets the mouse go)\r\n"
"PLUS = ESC\r\n"
"; Virtual Boo\r\n"
"MINUS = TAB\r\n"
"; D-pad: moves in menus\r\n"
"LEFT = LEFT, 1\r\nUP = UP, 2\r\nRIGHT = RIGHT, 3\r\nDOWN = DOWN, T\r\n"
"; Left stick (moving; the menus too). A diagonal is as long as a straight push; WALK held = 0.4 of the travel (walking).\r\n"
"LSTICK_LEFT = A\r\nLSTICK_UP = W\r\nLSTICK_RIGHT = D\r\nLSTICK_DOWN = S\r\nWALK = LCTRL\r\n"
"; Right stick (the camera) from keys; the mouse moves it too\r\n"
"RSTICK_LEFT = J\r\nRSTICK_UP = I\r\nRSTICK_RIGHT = L\r\nRSTICK_DOWN = K\r\n"
"; The mouse moves the camera (the right stick) once you click into the game (borderless / fullscreen: at once): the cursor\r\n"
"; is hidden and kept in the window (the capturing click is not passed to the game); Esc (pause) or Alt+Tab lets it go.\r\n"
"; mouse_sensitivity: 1.0 = full stick at 1200 counts a second (a brisk move); mouse_invert_y = on: mouse up = camera down.\r\n"
"mouse_camera = on\r\nmouse_sensitivity = 1.0\r\nmouse_invert_y = off\r\n"
"\r\n"
"; Per device (GUID from --pad-test). Every key is optional; what is missing falls back to [general] and the built-in default:\r\n"
"; [device 03000000de280000ff11000000007801]\r\n"
"; name = Example pad\r\n"
"; layout = labels            ; positional | labels | auto\r\n"
"; deadzone = 0.15\r\n"
"; outer_zone = 0.95\r\n"
"; invert_camera_x = off\r\n"
"; invert_camera_y = off\r\n"
"; trigger_threshold = 0.5\r\n"
"; rumble = off\r\n"
"; rumble_strength = 0.6\r\n"
"; map.A = south, button7      ; any source(s) for a Pro button; the button is pressed when any of them is\r\n"
"; map.ZL = leftshoulder\r\n"
"; axis.LX = leftx             ; which axis feeds a Pro stick axis (LX LY RX RY)\r\n"
"; invert.LY = on              ; flip it (up is already handled: SDL's y axis is down-positive)\r\n";

static const char *const g_prompts_name[5] = {"auto", "switch", "playstation", "xbox", "keyboard"};
static int prompts_value(const char *val) { for (int i = 1; i < 5; i++) if (!_stricmp(val, g_prompts_name[i])) return i; return 0; }
static void cfg_init_dev(DevCfg *d) {
    memset(d, 0, sizeof *d);
    d->layout = -1; d->dz = d->outer = d->trig = d->rstr = -1.0f; d->rumble = -1;
    d->inv_cam_x = d->inv_cam_y = -1;
    for (int i = 0; i < 16; i++) d->nmap[i] = -1;
}
static void cfg_defaults(Cfg *c) {
    memset(c, 0, sizeof *c);
    cfg_init_dev(&c->def);
    c->def.layout = 2; c->def.dz = 0.10f; c->def.outer = 0.98f; c->def.trig = 0.33f; c->def.rstr = 1.0f; c->def.rumble = 1;
    c->def.inv_cam_x = 0; c->def.inv_cam_y = 0;
    c->kb_player = -2;
    memcpy(c->kb_vk, g_kb_default, sizeof c->kb_vk);
    c->mouse_cam = 1; c->mouse_sens = 1.0f;
}
static int parse_vk1(const char *t) {
    char b[24];
    snprintf(b, sizeof b, "%s", t);
    while (b[0] == ' ' || b[0] == '\t') memmove(b, b + 1, strlen(b));
    for (char *p = b + strlen(b); p > b && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\r' || p[-1] == '\n'); ) *--p = 0;
    if (!b[0] || !_stricmp(b, "none")) return 0;
    if (b[1] == 0) {
        char ch = b[0];
        if (ch >= 'a' && ch <= 'z') return ch - 32;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) return ch;
        switch (ch) {
        case ';': return 0xBA; case '=': case '+': return 0xBB; case '-': return 0xBD; case '.': return 0xBE;
        case '/': return 0xBF; case '`': return 0xC0; case '[': return 0xDB; case '\\': return 0xDC;
        case ']': return 0xDD; case '\'': return 0xDE;
        default: return 0;
        }
    }
    if (!_stricmp(b, "LEFT")) return VK_LEFT; if (!_stricmp(b, "UP")) return VK_UP;
    if (!_stricmp(b, "RIGHT")) return VK_RIGHT; if (!_stricmp(b, "DOWN")) return VK_DOWN;
    if (!_stricmp(b, "ENTER") || !_stricmp(b, "RETURN")) return VK_RETURN; if (!_stricmp(b, "BACKSPACE")) return VK_BACK;      /* [witchtime] RETURN, ESCAPE: SDL's names */
    if (!_stricmp(b, "SPACE")) return VK_SPACE; if (!_stricmp(b, "TAB")) return VK_TAB; if (!_stricmp(b, "ESC") || !_stricmp(b, "ESCAPE")) return VK_ESCAPE;
    if (!_stricmp(b, "SHIFT")) return VK_SHIFT; if (!_stricmp(b, "CTRL") || !_stricmp(b, "CONTROL")) return VK_CONTROL; if (!_stricmp(b, "ALT")) return VK_MENU;
    /* [Recomps#1] the mouse buttons and the left / right modifier keys */
    if (!_strnicmp(b, "MOUSE", 5) && b[5] >= '1' && b[5] <= '5' && !b[6]) { static const int mb[5] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2}; return mb[b[5] - '1']; }
    if (!_stricmp(b, "LMB")) return VK_LBUTTON; if (!_stricmp(b, "RMB")) return VK_RBUTTON; if (!_stricmp(b, "MMB")) return VK_MBUTTON;
    if (!_stricmp(b, "LSHIFT") || !_stricmp(b, "L_SHIFT") || !_stricmp(b, "LEFT_SHIFT")) return VK_LSHIFT;
    if (!_stricmp(b, "RSHIFT") || !_stricmp(b, "R_SHIFT") || !_stricmp(b, "RIGHT_SHIFT")) return VK_RSHIFT;
    if (!_stricmp(b, "LCTRL") || !_stricmp(b, "L_CTRL") || !_stricmp(b, "LEFT_CTRL") || !_stricmp(b, "LCONTROL")) return VK_LCONTROL;
    if (!_stricmp(b, "RCTRL") || !_stricmp(b, "R_CTRL") || !_stricmp(b, "RIGHT_CTRL") || !_stricmp(b, "RCONTROL")) return VK_RCONTROL;
    if (!_stricmp(b, "LALT") || !_stricmp(b, "L_ALT") || !_stricmp(b, "LEFT_ALT")) return VK_LMENU;
    if (!_stricmp(b, "RALT") || !_stricmp(b, "R_ALT") || !_stricmp(b, "RIGHT_ALT")) return VK_RMENU;
    if (!_stricmp(b, "CAPS") || !_stricmp(b, "CAPSLOCK")) return 0x14;
    if (!_stricmp(b, "PGUP") || !_stricmp(b, "PAGEUP")) return 0x21; if (!_stricmp(b, "PGDN") || !_stricmp(b, "PAGEDOWN")) return 0x22;
    if (!_stricmp(b, "END")) return 0x23; if (!_stricmp(b, "HOME")) return 0x24;
    if (!_stricmp(b, "INS") || !_stricmp(b, "INSERT")) return 0x2D; if (!_stricmp(b, "DEL") || !_stricmp(b, "DELETE")) return 0x2E;
    if (!_stricmp(b, "COMMA")) return 0xBC;
    if (!_stricmp(b, "PLUS") || !_stricmp(b, "EQUALS") || !_stricmp(b, "EQUAL")) return 0xBB;
    if (!_stricmp(b, "MINUS")) return 0xBD;
    if ((b[0] == 'F' || b[0] == 'f') && atoi(b + 1) >= 1 && atoi(b + 1) <= 12) return VK_F1 + atoi(b + 1) - 1;
    if (!_strnicmp(b, "NUMPAD", 6) || !_strnicmp(b, "NUM", 3) || !_strnicmp(b, "KP_", 3)) {
        const char *s = !_strnicmp(b, "NUMPAD", 6) ? b + 6 : b + 3;
        if (*s == '_') s++;
        if (s[0] >= '0' && s[0] <= '9' && !s[1]) return VK_NUMPAD0 + s[0] - '0';
        if (!_stricmp(s, "PLUS") || !_stricmp(s, "ADD") || !strcmp(s, "+")) return 0x6B;
        if (!_stricmp(s, "MINUS") || !_stricmp(s, "SUB") || !_stricmp(s, "SUBTRACT") || !strcmp(s, "-")) return 0x6D;
        if (!_stricmp(s, "MUL") || !_stricmp(s, "MULTIPLY") || !strcmp(s, "*")) return 0x6A;
        if (!_stricmp(s, "DIV") || !_stricmp(s, "DIVIDE") || !strcmp(s, "/")) return 0x6F;
        if (!_stricmp(s, "DOT") || !_stricmp(s, "PERIOD") || !_stricmp(s, "DECIMAL") || !strcmp(s, ".")) return 0x6E;
    }
    if (b[0] == '0' && (b[1] == 'x' || b[1] == 'X')) return (int)strtol(b, NULL, 16);
    return 0;
}
static int parse_vk_tok(const char *t, const char *bind, int *is_none) {
    char b[24];
    snprintf(b, sizeof b, "%s", t);
    while (b[0] == ' ' || b[0] == '\t') memmove(b, b + 1, strlen(b));
    for (char *p = b + strlen(b); p > b && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\r' || p[-1] == '\n'); ) *--p = 0;
    if (!_stricmp(b, "none")) { if (is_none) *is_none = 1; return 0; }
    int vk = parse_vk1(b);
    if (bind && !vk && b[0]) say("nn::pad: [keyboard] %s: unknown key \"%s\" (ignored)\n", bind, b);
    return vk;
}
static int parse_vk(const char *t, const char *bind, int fallback) {      /* [Recomps#1] one key, or two separated by a comma ("E, MOUSE3"): vk | vk2 << 8 */
    char b[48];
    snprintf(b, sizeof b, "%s", t);
    int is_none = 0;
    char *c = strchr(b, ',');
    if (!c) {
        int v1 = parse_vk_tok(b, bind, &is_none);
        return v1 || is_none ? v1 : fallback;
    }
    *c = 0;
    int v1 = parse_vk_tok(b, bind, &is_none), v2 = parse_vk_tok(c + 1, bind, &is_none);
    if (!v1 && v2) { v1 = v2; v2 = 0; }
    int r = v1 | v2 << 8;
    return r || is_none ? r : fallback;
}
static int parse_bool(const char *v) { return !(_stricmp(v, "off") && _stricmp(v, "0") && _stricmp(v, "no") && _stricmp(v, "false")) ? 0 : 1; }
static int parse_bind(const char *val, unsigned char out[16]) {
    if (!val || !val[0] || !_stricmp(val, "game") || !_stricmp(val, "default")) return 0;
    unsigned seen = 0;
    int i = 0;
    const char *p = val;
    while (*p && i < 16) {
        while (*p == ' ' || *p == '\t') p++;
        const char *q = p;
        while (*q && *q != ',') q++;
        const char *e = q;
        while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) e--;
        int found = -1;
        for (int b = 0; b < 16; b++)
            if ((size_t)(e - p) == strlen(g_pro[b]) && !_strnicmp(p, g_pro[b], (size_t)(e - p))) { found = b; break; }
        if (found < 0 || (seen & (1u << found))) return 0;
        seen |= 1u << found;
        out[i++] = (unsigned char)found;
        p = *q == ',' ? q + 1 : q;
    }
    return i == 16 && seen == 0xffffu && !*p;
}

static DevCfg *cfg_find(Cfg *c, const char *guid, int create) {
    for (int i = 0; i < c->ndev; i++) if (!_stricmp(c->dev[i].guid, guid)) return &c->dev[i];
    if (!create || c->ndev >= MAXCFG) return NULL;
    cfg_init_dev(&c->dev[c->ndev]);
    snprintf(c->dev[c->ndev].guid, sizeof c->dev[0].guid, "%s", guid);
    return &c->dev[c->ndev++];
}
static void cfg_set(Cfg *c, DevCfg *d, int in_dev, const char *key, char *val) {
    if (!_stricmp(key, "layout")) d->layout = !_stricmp(val, "labels") || !_stricmp(val, "label") ? 1 : !_stricmp(val, "auto") ? 2 : 0;
    else if (!_stricmp(key, "deadzone")) { char *e = NULL; float v = strtof(val, &e); if (e != val && isfinite(v)) d->dz = v < 0.0f ? 0.0f : v > 0.90f ? 0.90f : v; }
    else if (!_stricmp(key, "outer_zone")) d->outer = (float)atof(val);
    else if (!_stricmp(key, "trigger_threshold")) d->trig = (float)atof(val);
    else if (!_stricmp(key, "rumble")) d->rumble = parse_bool(val);
    else if (!_stricmp(key, "rumble_strength")) d->rstr = (float)atof(val);
    else if (!_stricmp(key, "invert_camera_x")) d->inv_cam_x = parse_bool(val);
    else if (!_stricmp(key, "invert_camera_y")) d->inv_cam_y = parse_bool(val);
    else if (in_dev && !_stricmp(key, "name")) snprintf(d->name, sizeof d->name, "%s", val);
    else if (in_dev && !_strnicmp(key, "invert.", 7)) { for (int i = 0; i < 4; i++) if (!_stricmp(key + 7, g_stk[i])) d->inv[i] = parse_bool(val); }
    else if (in_dev && !_strnicmp(key, "axis.", 5)) { for (int i = 0; i < 4; i++) if (!_stricmp(key + 5, g_stk[i]) && src_parse(val, &d->axis[i])) d->has_axis[i] = d->axis[i].kind != SK_NONE; }
    else if (in_dev && !_strnicmp(key, "map.", 4)) {
        for (int b = 0; b < 16; b++) {
            if (_stricmp(key + 4, g_pro[b])) continue;
            d->nmap[b] = 0;
            for (char *tok = val; tok && d->nmap[b] < 4; ) {            /* not strtok: cfg_parse is using it */
                char *comma = strchr(tok, ',');
                Src s;
                if (comma) *comma = 0;
                if (src_parse(tok, &s) && s.kind) d->map[b][d->nmap[b]++] = s;
                tok = comma ? comma + 1 : NULL;
            }
        }
    }
    (void)c;
}
static void cfg_parse(Cfg *c, char *text) {
    DevCfg *cur = NULL;
    int sect = 0;                                     /* 1 general, 2 players, 3 keyboard, 4 device */
    if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) text += 3;      /* UTF-8 BOM (Windows Notepad) */
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        while (*line == ' ' || *line == '\t') line++;
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\r' || line[n - 1] == ' ' || line[n - 1] == '\t')) line[--n] = 0;
        if (!n || *line == ';' || *line == '#') continue;
        if (*line == '[') {
            char *e = strchr(line, ']');
            if (e) *e = 0;
            if (!_stricmp(line + 1, "general")) sect = 1; else if (!_stricmp(line + 1, "players")) sect = 2;
            else if (!_stricmp(line + 1, "keyboard")) sect = 3;
            else if (!_strnicmp(line + 1, "device ", 7)) { char *g = line + 8; while (*g == ' ') g++; cur = cfg_find(c, g, 1); sect = cur ? 4 : 0; }
            else sect = 0;
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        for (char *p = key + strlen(key); p > key && (p[-1] == ' ' || p[-1] == '\t'); ) *--p = 0;
        while (*val == ' ' || *val == '\t') val++;
        if (_stricmp(key, "name")) for (char *p = val; *p; p++) if ((*p == ';' || *p == '#') && p > val && (p[-1] == ' ' || p[-1] == '\t')) { *p = 0; break; }
        for (char *p = val + strlen(val); p > val && (p[-1] == ' ' || p[-1] == '\t'); ) *--p = 0;
        if (sect == 1 && !_stricmp(key, "input"))                                              /* [Recomps#1] */
            c->input = !_stricmp(val, "keyboard") ? 1 : !_stricmp(val, "controller") ? 2 : 0;
        else if (sect == 1 && !_stricmp(key, "button_prompts"))                                /* [Recomps#1] */
            c->prompts = prompts_value(val);
        else if (sect == 1 && !_stricmp(key, "bind_controls")) {
            unsigned char tmp[16];
            if (parse_bind(val, tmp)) { memcpy(c->bind, tmp, 16); c->bind_on = 1; }
            else c->bind_on = 0;
        }
        else if (sect == 1 && !_stricmp(key, "ignore")) { if (c->nignore < 16) snprintf(c->ignore[c->nignore++], sizeof c->ignore[0], "%s", val); }
        else if (sect == 1) {
            for (int i = 0; i < KB_N; i++) if (!_stricmp(key, g_kbn[i])) say("nn::pad: [general] \"%s = %s\" belongs under [keyboard], ignored\n", key, val);
            cfg_set(c, &c->def, 0, key, val);
        }
        else if (sect == 4 && cur) cfg_set(c, cur, 1, key, val);
        else if (sect == 2 && !_strnicmp(key, "player", 6) && key[6] >= '1' && key[6] <= '8' && !key[7]) {
            int p = key[6] - '1';
            c->pguid[p][0] = 0; c->pnone[p] = 0;
            if (!_stricmp(val, "none")) c->pnone[p] = 1; else if (_stricmp(val, "auto")) snprintf(c->pguid[p], sizeof c->pguid[0], "%s", val);
        } else if (sect == 3) {
            if (!_stricmp(key, "player")) c->kb_player = !_stricmp(val, "auto") ? -2 : !_stricmp(val, "none") ? -1 : atoi(val) >= 1 && atoi(val) <= 8 ? atoi(val) - 1 : -2;
            else if (!_stricmp(key, "mouse_camera")) c->mouse_cam = parse_bool(val);            /* [Recomps#1] */
            else if (!_stricmp(key, "mouse_sensitivity")) { float v = (float)atof(val); if (v > 0.01f && v <= 20.0f) c->mouse_sens = v; }
            else if (!_stricmp(key, "mouse_invert_y")) c->mouse_inv = parse_bool(val);
            else for (int i = 0; i < KB_N; i++) if (!_stricmp(key, g_kbn[i])) c->kb_vk[i] = parse_vk(val, g_kbn[i], c->kb_vk[i]);
        }
    }
}
static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 2);
    size_t got = b ? fread(b, 1, (size_t)n, f) : 0;
    fclose(f);
    if (!b) return NULL;
    b[got] = 0; if (len) *len = got;
    return b;
}
static ULONGLONG file_mtime(const char *path) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a)) return 0;
    return ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}
static void cfg_path(char *out) {
    const char *e = getenv("HL_CONFIG");
    if (e && e[0]) { snprintf(out, MAX_PATH, "%s", e); return; }
    char exe[MAX_PATH], tmp[MAX_PATH];
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    char *s = strrchr(exe, '\\'), *s2 = strrchr(exe, '/');      /* [witchtime] '/' on Linux too, as gfx_options.c opt_path */
    if (s2 > s) s = s2;
    if (s) *s = 0;
    if (getenv("HL_DATA") && getenv("HL_DATA")[0]) snprintf(exe, sizeof exe, "%s/build", getenv("HL_DATA"));      /* the data folder's build/, where the runtime is (in the launcher's process too) */
    snprintf(tmp, sizeof tmp, "%s\\..\\config\\controllers.ini", exe);
    if (!_fullpath(out, tmp, MAX_PATH)) snprintf(out, MAX_PATH, "%s", tmp);
}
static void make_dirs(const char *file) {
    char b[MAX_PATH];
    snprintf(b, sizeof b, "%s", file);
    for (char *p = b + 3; *p; p++) if (*p == '\\' || *p == '/') { *p = 0; CreateDirectoryA(b, NULL); *p = '\\'; }
}
static int has_section(const char *text, const char *name) {
    size_t nl = strlen(name);
    if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) text += 3;
    for (const char *p = text; *p; ) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '[' && !_strnicmp(p + 1, name, nl) && p[1 + nl] == ']') return 1;
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
    }
    return 0;
}
static void cfg_ensure_keyboard_section(const char *path) {      /* a partial file written by the launcher before first run lacks [keyboard] */
    size_t len = 0;
    char *text = read_file(path, &len);
    if (!text) return;
    if (!has_section(text, "keyboard")) {
        const char *sec = strstr(g_default_ini, has_section(text, "players") ? "[keyboard]" : "[players]");
        if (sec) {
            FILE *f = fopen(path, "ab");
            if (f) {
                if (len && text[len - 1] != '\n') fwrite("\r\n", 1, 2, f);
                fwrite("\r\n", 1, 2, f);
                fwrite(sec, 1, strlen(sec), f);
                fclose(f);
                say("nn::pad: added missing [keyboard] defaults to %s\n", path);
            }
        }
    }
    free(text);
}
static void cfg_load(int first) {                 /* lock held */
    static Cfg n;
    char *text;
    if (first) cfg_path(g_cfg.path);
    if (!g_cfg.path[0]) cfg_path(g_cfg.path);
    if (first && !file_mtime(g_cfg.path)) {
        make_dirs(g_cfg.path);
        FILE *f = fopen(g_cfg.path, "wb");
        if (f) { fwrite(g_default_ini, 1, strlen(g_default_ini), f); fclose(f); say("nn::pad: wrote the default %s\n", g_cfg.path); }
    } else if (first && !getenv("HL_CONFIG")) {
        cfg_ensure_keyboard_section(g_cfg.path);
    }
    cfg_defaults(&n);
    text = read_file(g_cfg.path, NULL);
    ULONGLONG mt = file_mtime(g_cfg.path);
    if (text) { cfg_parse(&n, text); free(text); }
    strcpy(n.path, g_cfg.path);
    n.mtime = mt;
    for (int i = 0; i < KB_N; i++) for (int j = i + 1; j < KB_N; j++) for (int k = 0; k < 4; k++) {     /* [witchtime] a key that does two things */
        int x = n.kb_vk[i] >> (k & 1) * 8 & 0xff;
        if (x && x == (n.kb_vk[j] >> (k >> 1) * 8 & 0xff)) say("nn::pad: [keyboard] key 0x%02x is bound to both %s and %s\n", x, g_kbn[i], g_kbn[j]);
    }
    {   const char *l = getenv("HL_PAD_LAYOUT");
        if (l && l[0]) n.def.layout = !_stricmp(l, "label") || !_stricmp(l, "labels") ? 1 : 0; }
    g_cfg = n;
    say("nn::pad: input=%s [keyboard] A=0x%x B=0x%x X=0x%x Y=0x%x L=0x%x R=0x%x ZL=0x%x ZR=0x%x PLUS=0x%x MINUS=0x%x\n",
        g_cfg.input == 1 ? "keyboard" : g_cfg.input == 2 ? "controller" : "both",
        g_cfg.kb_vk[0], g_cfg.kb_vk[1], g_cfg.kb_vk[2], g_cfg.kb_vk[3], g_cfg.kb_vk[6], g_cfg.kb_vk[7], g_cfg.kb_vk[8], g_cfg.kb_vk[9], g_cfg.kb_vk[10], g_cfg.kb_vk[11]);
}

/* ================================================================ devices */
static const DevCfg *dev_cfg(const Dev *d) { for (int i = 0; i < g_cfg.ndev; i++) if (!_stricmp(g_cfg.dev[i].guid, d->guid)) return &g_cfg.dev[i]; return NULL; }
static float eff_f(const Dev *d, size_t off, float def) {
    const DevCfg *c = dev_cfg(d);
    float v = c ? *(const float *)((const char *)c + off) : -1.0f;
    (void)def;
    return v >= 0 ? v : *(const float *)((const char *)&g_cfg.def + off);
}
#define EFF(d, field) eff_f(d, offsetof(DevCfg, field), 0)
static int eff_layout(const Dev *d) {
    const DevCfg *c = dev_cfg(d);
    int l = c && c->layout >= 0 ? c->layout : g_cfg.def.layout;
    if (l == 2) l = d->gtype == SDL_GAMEPAD_TYPE_GAMECUBE;
    return l;
}
static int eff_rumble(const Dev *d) { const DevCfg *c = dev_cfg(d); return c && c->rumble >= 0 ? c->rumble : g_cfg.def.rumble; }
static int eff_inv_cam_x(const Dev *d) { const DevCfg *c = dev_cfg(d); return c && c->inv_cam_x >= 0 ? c->inv_cam_x : g_cfg.def.inv_cam_x; }
static int eff_inv_cam_y(const Dev *d) { const DevCfg *c = dev_cfg(d); return c && c->inv_cam_y >= 0 ? c->inv_cam_y : g_cfg.def.inv_cam_y; }

static int slot_usable(int p, const char *guid) {            /* configured reservations */
    if (g_cfg.pnone[p]) return 0;
    if (g_cfg.pguid[p][0] && _stricmp(g_cfg.pguid[p], guid)) return 0;
    return 1;
}
static int slot_taken(int p) { for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored && g_dev[i].slot == p) return 1; return 0; }
static int assign_slot(const Dev *d) {
    for (int p = 0; p < 8; p++) if (g_cfg.pguid[p][0] && !_stricmp(g_cfg.pguid[p], d->guid) && !slot_taken(p)) return p;
    for (int i = 0; i < g_mem_n; i++) {
        int p = g_mem[i].slot;
        if (!_stricmp(g_mem[i].guid, d->guid) && !slot_taken(p) && slot_usable(p, d->guid) && (p != g_kb_slot || g_kb_shared)) return p;
    }
    for (int p = 0; p < 8; p++) if (!slot_taken(p) && slot_usable(p, d->guid) && !g_cfg.pguid[p][0] && (p != g_kb_slot || g_kb_shared)) return p;
    return -1;
}
static void remember(const char *guid, int slot) {
    int i;
    for (i = 0; i < g_mem_n; i++) if (!_stricmp(g_mem[i].guid, guid)) break;
    if (i == g_mem_n) { if (g_mem_n == 32) return; g_mem_n++; snprintf(g_mem[i].guid, sizeof g_mem[0].guid, "%s", guid); }
    g_mem[i].slot = slot;
}
static void apply_player_index(Dev *d) {
    static const Uint8 col[8][3] = {{0, 80, 255}, {255, 30, 30}, {30, 200, 30}, {255, 200, 0}, {200, 0, 255}, {0, 220, 220}, {255, 120, 0}, {255, 255, 255}};
    if (!d->gp || d->slot < 0) return;
    SDL_SetGamepadPlayerIndex(d->gp, d->slot);
    SDL_SetGamepadLED(d->gp, col[d->slot][0], col[d->slot][1], col[d->slot][2]);
}
static const char *type_name(int t) {
    static const char *const n[] = {"unknown", "standard", "Xbox 360", "Xbox One", "PS3", "PS4", "PS5", "Switch Pro", "Joy-Con left", "Joy-Con right", "Joy-Con pair", "GameCube", "Steam"};
    return t >= 0 && t < (int)(sizeof n / sizeof n[0]) ? n[t] : "other";
}
static void enable_sensors(Dev *d, int cycle) {
    if (!d->gp) return;
    d->has_accel = SDL_GamepadHasSensor(d->gp, SDL_SENSOR_ACCEL);
    d->has_gyro = SDL_GamepadHasSensor(d->gp, SDL_SENSOR_GYRO);
    if (cycle) {
        if (d->has_accel) SDL_SetGamepadSensorEnabled(d->gp, SDL_SENSOR_ACCEL, false);
        if (d->has_gyro) SDL_SetGamepadSensorEnabled(d->gp, SDL_SENSOR_GYRO, false);
    }
    if (d->has_accel && !SDL_SetGamepadSensorEnabled(d->gp, SDL_SENSOR_ACCEL, true))
        say("nn::pad: \"%s\": enabling accel failed: %s\n", d->name, SDL_GetError());
    if (d->has_gyro && !SDL_SetGamepadSensorEnabled(d->gp, SDL_SENSOR_GYRO, true))
        say("nn::pad: \"%s\": enabling gyro failed: %s\n", d->name, SDL_GetError());
}
static int is_switch_pad(int gtype) {
    return gtype == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || gtype == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT ||
           gtype == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT || gtype == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
}
/* #108: while Steam runs, the Deck's raw accel/gyro read 0 (log: |a|=0.00) and SDL 3.4's Steam Deck driver has no sensor
 * enable (SetSensorsEnabled is a no-op). Ask the controller for raw accel + gyro the way SDL does for the Steam
 * Controller: feature report ID_SET_SETTINGS_VALUES (0x87), SETTING_IMU_MODE (48) = SEND_RAW_ACCEL | SEND_RAW_GYRO (0x18).
 * Sent to every HID interface of the Deck: only the controller interface accepts it. */
static int deck_imu_on(void) {
    Uint8 b[65] = {0, 0x87, 3, 48, 0x18, 0};
    int ok = 0;
    SDL_hid_device_info *list = SDL_hid_enumerate(0x28de, 0x1205);
    for (SDL_hid_device_info *i = list; i; i = i->next) {
        SDL_hid_device *h = SDL_hid_open_path(i->path);
        if (!h) continue;
        if (SDL_hid_send_feature_report(h, b, sizeof b) == (int)sizeof b) ok++;
        SDL_hid_close(h);
    }
    SDL_hid_free_enumeration(list);
    return ok;
}
/* #108: a game started from Steam (Gaming Mode, or Desktop Mode from the library) only gets Steam's virtual pad, which
 * has no motion sensors; SDL does not offer the physical Deck there, but its HID interface still opens and streams state
 * reports (reporter's log: "open ok, read 16 ms = 64, header 01 00 09 40"). Read accel + gyro from those reports for the
 * virtual pad. Same layout, units and axes as SDL_hidapi_steamdeck.c (ValveInReport_t, deckState). */
static int deck_report_imu(const Uint8 *r, float a[3], float g[3]) {
    if (r[0] != 1 || r[1] != 0 || r[2] != 0x09 || r[3] != 64) return 0;        /* version 1, ID_CONTROLLER_DECK_STATE, 64 bytes */
#define S16(o) ((float)(Sint16)(r[o] | r[(o) + 1] << 8))
    const float as = 2.0f * SDL_STANDARD_GRAVITY / 32768.0f, gs = 2000.0f * (SDL_PI_F / 180.0f) / 32768.0f;
    a[0] = S16(24) * as; a[1] = S16(28) * as; a[2] = -S16(26) * as;
    g[0] = S16(30) * gs; g[1] = S16(34) * gs; g[2] = -S16(32) * gs;
#undef S16
    return 1;
}
static void deck_side_open(Dev *d) {
    Uint8 r[64];
    float a[3], g[3];
    SDL_hid_device_info *list = SDL_hid_enumerate(0x28de, 0x1205);
    for (SDL_hid_device_info *i = list; i && !d->side_hid; i = i->next) {
        SDL_hid_device *h = SDL_hid_open_path(i->path);
        if (!h) continue;
        if (SDL_hid_read_timeout(h, r, sizeof r, 50) == 64 && deck_report_imu(r, a, g)) { SDL_hid_set_nonblocking(h, 1); d->side_hid = h; }
        else SDL_hid_close(h);
    }
    SDL_hid_free_enumeration(list);
    if (!d->side_hid) return;
    d->side = 1;
    say("nn::pad: \"%s\": Steam only passes its virtual pad: reading the Steam Deck's motion sensors directly\n", d->name);
}
static void side_close(Dev *d) {
    if (!d->side) return;
    d->side = 0; d->motion_live = 0;
    if (d->side_hid) SDL_hid_close(d->side_hid);
    d->side_hid = NULL;
}
static int dev_vid(const Dev *d);
static int dev_pid(const Dev *d);
static void recover_sensors(Dev *d) {
    if (!d->gp) return;
    if (dev_vid(d) == 0x28de && dev_pid(d) == 0x1205) {
        if (!deck_imu_on()) say("nn::pad: \"%s\": could not send the IMU setting: %s\n", d->name, SDL_GetError());
        return;
    }
    /* #108: Switch Pro / single Joy-Con over HIDAPI: when SDL already considers sensors enabled, send
     * SetInputReportMode(0x30) + EnableIMU(1) directly via SDL_SendGamepadEffect. This bypasses SDL_hidapi_switch's
     * cached m_nCurrentInputMode check (which skips 0x30 if Steam switched the controller to 0x3F before any 0x3F
     * report was read) and avoids toggling IMU off before turning it back on. Falls back to enable_sensors(d, 1)
     * for combined Joy-Con pairs, non-HIDAPI drivers (e.g. Linux hid-nintendo), or if the subcommand is not ACKed. */
    if (is_switch_pad(d->gtype) && d->gtype != SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR && !d->virt &&
        (d->has_accel || d->has_gyro) &&
        (!d->has_accel || SDL_GamepadSensorEnabled(d->gp, SDL_SENSOR_ACCEL)) &&
        (!d->has_gyro || SDL_GamepadSensorEnabled(d->gp, SDL_SENSOR_GYRO))) {
        static const Uint8 cmd_full[2] = {0x03, 0x30};   /* SetInputReportMode -> FullControllerState (0x30) */
        static const Uint8 cmd_imu[2]  = {0x40, 0x01};   /* EnableIMU -> 1 */
        if (SDL_SendGamepadEffect(d->gp, cmd_full, sizeof cmd_full)) {
            SDL_SendGamepadEffect(d->gp, cmd_imu, sizeof cmd_imu);
            return;
        }
    }
    enable_sensors(d, 1);
}
/* Real IMU samples on Earth include ~1 G (~9.81 m/s^2, a2 ~96). When a Switch Pro's EnableIMU subcommand drops in full
 * report mode (0x30), raw IMU bytes are 0 and SDL_hidapi_switch subtracts factory calibration zero offsets, yielding a
 * small constant accel (a2 ~0.02..2.0 > 0.01) plus a constant fake gyro bias that drifts aim upward. Require ~0.5..2.0 G
 * before considering the IMU live (#74). */
static int imu_accel_live(const float a[3]) {
    float a2 = a[0] * a[0] + a[1] * a[1] + a[2] * a[2];
    return a2 >= 25.0f && a2 <= 400.0f;
}
static int dev_vid(const Dev *d) { return d->gp ? SDL_GetGamepadVendor(d->gp) : d->js ? SDL_GetJoystickVendor(d->js) : 0; }
static int dev_pid(const Dev *d) { return d->gp ? SDL_GetGamepadProduct(d->gp) : d->js ? SDL_GetJoystickProduct(d->js) : 0; }
static int is_steam_virtual_pad(const Dev *d) { return dev_vid(d) == 0x28de && dev_pid(d) == 0x11ff; }
static int is_steam_deck_pad(const Dev *d) { return d->gp && dev_vid(d) == 0x28de && dev_pid(d) == 0x1205; }
/* #160: the 2026 Steam Controller: wired 0x1302, Bluetooth 0x1303, on its puck 0x1304 / 0x1305. Steam's stand-in pad for it
 * keeps the name (reporter's log: connected "Steam Controller" ... GUID ...de280000ff11...). */
static int is_steam_controller_pad(const Dev *d) {
    int p = dev_pid(d);
    return d->gp && dev_vid(d) == 0x28de && ((p >= 0x1302 && p <= 0x1305) || (p == 0x11ff && !strcmp(d->name, "Steam Controller")));
}
static int side_used(int kind, const char *path) {
    for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && g_dev[i].side == kind && (!path || !strcmp(g_dev[i].side_path, path))) return 1;
    return 0;
}
/* #160: a game started from Steam gets a stand-in pad without motion sensors for the Steam Controller too (with Steam
 * closed SDL's own driver has them). Like the Deck (#108), read accel + gyro from the controller's HID state reports.
 * Layout, units and axes as SDL_hidapi_steam_triton.c: report id 0x42 (0x45 Bluetooth) is TritonMTUNoQuat_t, 0x47 is
 * TritonMTUNoQuat32TS_t; both have sAccelX/Y/Z at byte 34 and sGyroX/Y/Z at byte 40. */
static int sc_report_imu(const Uint8 *r, int n, float a[3], float g[3]) {
    if (n < 46 || (r[0] != 0x42 && r[0] != 0x45 && r[0] != 0x47)) return 0;
#define S16(o) ((float)(Sint16)(r[o] | r[(o) + 1] << 8))
    const float as = 2.0f * SDL_STANDARD_GRAVITY / 32768.0f, gs = 2000.0f * (SDL_PI_F / 180.0f) / 32768.0f;
    a[0] = S16(34) * as; a[1] = S16(38) * as; a[2] = -S16(36) * as;
    g[0] = S16(40) * gs; g[1] = S16(44) * gs; g[2] = -S16(42) * gs;
#undef S16
    return 1;
}
/* Raw accel + gyro on, as SDL's SetSensorsEnabled does: feature report id 1, ID_SET_SETTINGS_VALUES, SETTING_IMU_MODE = 0x18. */
static int sc_imu_on(SDL_hid_device *h) {
    Uint8 b[64] = {1, 0x87, 3, 48, 0x18, 0};
    return SDL_hid_send_feature_report(h, b, sizeof b) == (int)sizeof b;
}
/* The puck has one HID interface per controller slot, and the controller has others besides its state one: take the
 * first interface that streams state reports and no other pad reads yet. */
static void sc_side_open(Dev *d) {
    static const Uint16 pids[] = {0x1304, 0x1305, 0x1302, 0x1303};
    int seen = 0, opened = 0, last_id = -1, last_n = 0;
    for (int p = 0; p < 4 && !d->side_hid; p++) {
        SDL_hid_device_info *list = SDL_hid_enumerate(0x28de, pids[p]);
        for (SDL_hid_device_info *i = list; i && !d->side_hid; i = i->next) {
            Uint8 r[64];
            float a[3], g[3];
            seen++;
            if (side_used(2, i->path)) continue;
            SDL_hid_device *h = SDL_hid_open_path(i->path);
            if (!h) continue;
            opened++;
            for (int k = 0, n; k < 8 && !d->side_hid && (n = SDL_hid_read_timeout(h, r, sizeof r, 25)) > 0; k++) {   /* battery and wireless status reports come in between */
                last_id = r[0]; last_n = n;
                if (!sc_report_imu(r, n, a, g)) continue;
                SDL_hid_set_nonblocking(h, 1);
                d->side_hid = h;
                snprintf(d->side_path, sizeof d->side_path, "%s", i->path);
                say("nn::pad: \"%s\": Steam only passes its virtual pad: reading the Steam Controller's motion sensors directly (%04x interface %d, report 0x%02x, %d bytes)\n",
                    d->name, pids[p], i->interface_number, r[0], n);
            }
            if (!d->side_hid) SDL_hid_close(h);
        }
        SDL_hid_free_enumeration(list);
    }
    if (d->side_hid) { d->side = 2; return; }
    say("nn::pad: \"%s\" (%04x:%04x): no motion sensors from Steam and no Steam Controller state reports over HID (%d interfaces, %d opened, last report 0x%02x, %d bytes)\n",
        d->name, dev_vid(d), dev_pid(d), seen, opened, last_id & 0xff, last_n);
}
static int guid_pinned(const char *guid) {
    for (int p = 0; p < 8; p++) if (g_cfg.pguid[p][0] && !_stricmp(g_cfg.pguid[p], guid)) return 1;
    return 0;
}
static void dev_add(SDL_JoystickID id) {
    Dev *d = NULL;
    for (int i = 0; i < MAXDEV && !d; i++) if (!g_dev[i].used) d = &g_dev[i];
    if (!d) return;
    memset(d, 0, sizeof *d);
    d->used = 1; d->id = id; d->slot = -1;
    d->virt = SDL_IsJoystickVirtual(id);
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), d->guid, sizeof d->guid);
    snprintf(d->name, sizeof d->name, "%s", SDL_GetJoystickNameForID(id) ? SDL_GetJoystickNameForID(id) : "?");
    if (g_only_virtual && !d->virt) { d->ignored = 1; return; }
    if (SDL_IsGamepad(id)) { d->gp = SDL_OpenGamepad(id); if (d->gp) d->js = SDL_GetGamepadJoystick(d->gp); }
    else d->js = SDL_OpenJoystick(id);
    if (!d->js) { d->ignored = 1; return; }
    d->nbtn = SDL_GetNumJoystickButtons(d->js); d->naxes = SDL_GetNumJoystickAxes(d->js); d->nhats = SDL_GetNumJoystickHats(d->js);
    for (int i = 0; i < g_cfg.nignore; i++) if (!_stricmp(g_cfg.ignore[i], d->guid)) { d->ignored = 1; say("nn::pad: ignored \"%s\" %s (ignore = in controllers.ini)\n", d->name, d->guid); SDL_CloseJoystick(d->js); if (d->gp) SDL_CloseGamepad(d->gp); d->js = NULL; d->gp = NULL; return; }
    if (!d->gp && (!strncmp(d->name, "0x", 2) || d->naxes < 2 || d->nbtn < 4)) {       /* "0xVID/0xPID" is SDL's name for a HID device without a product string: not a pad */ d->ignored = 1; say("nn::pad: ignored \"%s\" %s: no mapping and only %d axes / %d buttons\n", d->name, d->guid, d->naxes, d->nbtn); SDL_CloseJoystick(d->js); d->js = NULL; return; }
    if (d->gp) d->gtype = SDL_GetGamepadType(d->gp);
    /* When both Steam Virtual Gamepad (0x28de:0x11ff, no IMU) and the physical Steam Deck (0x28de:0x1205, with IMU)
     * are visible to SDL3, keep only the physical Steam Deck so it owns player 1 with native gyro and no phantom 2P. */
    if (is_steam_virtual_pad(d) && !guid_pinned(d->guid)) {
        for (int i = 0; i < MAXDEV; i++) if (&g_dev[i] != d && g_dev[i].used && !g_dev[i].ignored && is_steam_deck_pad(&g_dev[i])) {
            d->ignored = 1;
            say("nn::pad: ignored \"%s\" %s (physical Steam Deck already connected)\n", d->name, d->guid);
            if (d->gp) SDL_CloseGamepad(d->gp); else SDL_CloseJoystick(d->js);
            d->gp = NULL; d->js = NULL;
            return;
        }
    } else if (is_steam_deck_pad(d)) {
        for (int i = 0; i < MAXDEV; i++) if (&g_dev[i] != d && g_dev[i].used && !g_dev[i].ignored && is_steam_virtual_pad(&g_dev[i]) && !guid_pinned(g_dev[i].guid)) {
            say("nn::pad: replacing \"%s\" (slot %d) with physical Steam Deck \"%s\"\n", g_dev[i].name, g_dev[i].slot + 1, d->name);
            side_close(&g_dev[i]);
            if (g_dev[i].gp) SDL_CloseGamepad(g_dev[i].gp); else if (g_dev[i].js) SDL_CloseJoystick(g_dev[i].js);
            g_dev[i].gp = NULL; g_dev[i].js = NULL; g_dev[i].slot = -1; g_dev[i].ignored = 1;
        }
    }
    d->wireless = SDL_GetJoystickConnectionState(d->js) == SDL_JOYSTICK_CONNECTION_WIRELESS;
    d->slot = assign_slot(d);
    if (d->slot >= 0) { remember(d->guid, d->slot); apply_player_index(d); }
    if (d->gp) enable_sensors(d, 0);                       /* #74: enable IMU after player-LED setup and stamp added_ms once blocking BT open/subcommands finish */
    /* #108: SDL reports a Steam virtual pad with the VID/PID of the controller behind it (SDL_GetJoystickVendor reads
     * Steam's virtual gamepad info), so the Deck's own controls arrive as 0x28de:0x1205 but without sensors. */
    if (d->gp && !d->has_gyro && is_steam_controller_pad(d)) sc_side_open(d);                   /* #160 */
    else if (d->gp && !d->has_gyro && !side_used(1, NULL) && (is_steam_deck_pad(d) || is_steam_virtual_pad(d))) deck_side_open(d);
    d->added_ms = GetTickCount64();
    say("nn::pad: connected \"%s\" (%s, %s%s) GUID %s -> %s", d->name, d->gp ? "gamepad" : "joystick WITHOUT mapping (guessed layout)", d->gp ? type_name(d->gtype) : "raw",
        d->has_gyro ? ", gyro" : "", d->guid, d->slot >= 0 ? "player " : "no free slot\n");
    if (d->slot >= 0) say("%d\n", d->slot + 1);
}
static void dev_remove(Dev *d) {
    side_close(d);
    if (d->used && !d->ignored) {
        if (d->gp) { SDL_RumbleGamepad(d->gp, 0, 0, 0); SDL_CloseGamepad(d->gp); } else if (d->js) { SDL_RumbleJoystick(d->js, 0, 0, 0); SDL_CloseJoystick(d->js); }
        say("nn::pad: disconnected \"%s\" (player %d)\n", d->name, d->slot + 1);
    }
    memset(d, 0, sizeof *d);
}
static void reassign_all(void) {                  /* [players] changed in the file */
    for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored) g_dev[i].slot = -1;
    for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored) {
        g_dev[i].slot = assign_slot(&g_dev[i]);
        if (g_dev[i].slot >= 0) { remember(g_dev[i].guid, g_dev[i].slot); apply_player_index(&g_dev[i]); }
        say("nn::pad: \"%s\" -> player %d\n", g_dev[i].name, g_dev[i].slot + 1);
    }
}
#define RUMBLE_MIN_MS     40                      /* <= 25 Hz: LM3 sends HD rumble at 200 Hz x 2 actuators; Steam Deck's HIDAPI driver sends synchronous USB EP0 HIDIOCSFEATURE reports */
#define RUMBLE_SURGE_MS   12                      /* #74: fast-path large upward jumps (e.g. Burst / short impacts whose ramp-in consumed !was) so peaks are not swallowed inside the 40 ms window */
#define RUMBLE_SURGE_STEP 8192                    /* ~12.5% of 65535 upward jump qualifies for RUMBLE_SURGE_MS */
#define RUMBLE_DEADBAND   512                     /* ~0.8% of 65535: skip tiny 5 ms waveform jitter while motors are already running */
static int rumble_diff(Uint16 a, Uint16 b) { return a > b ? (int)(a - b) : (int)(b - a); }
static int rumble_surge(Uint16 rl, Uint16 rh, Uint16 prev_l, Uint16 prev_h) {
    return (int)rl - (int)prev_l >= RUMBLE_SURGE_STEP || (int)rh - (int)prev_h >= RUMBLE_SURGE_STEP;
}
static void dev_rumble_send(Dev *d, Uint16 rl, Uint16 rh, ULONGLONG now) {     /* lock held */
    d->rl = rl; d->rh = rh; d->rpend = 0; d->rsent = now;
    if (d->gp) SDL_RumbleGamepad(d->gp, rl, rh, rl || rh ? 30000 : 0);
    else if (d->js) SDL_RumbleJoystick(d->js, rl, rh, rl || rh ? 30000 : 0);
}
static void dev_rumble_flush(Dev *d, ULONGLONG now) {                          /* lock held */
    if (!d->rpend || (!d->gp && !d->js) || g_cfg.input == 1) return;
    Uint16 rl = d->rwant_l, rh = d->rwant_h;
    ULONGLONG dt = now >= d->rsent ? now - d->rsent : 0;
    int surge = rumble_surge(rl, rh, d->rl, d->rh);
    if (dt < (surge ? RUMBLE_SURGE_MS : RUMBLE_MIN_MS)) return;
    int active = rl || rh, was = d->rl || d->rh;
    if (!active && !was) { d->rpend = 0; return; }
    if (active && was && rumble_diff(rl, d->rl) < RUMBLE_DEADBAND && rumble_diff(rh, d->rh) < RUMBLE_DEADBAND) {
        if (dt > 20000) dev_rumble_send(d, rl, rh, now);
        else d->rpend = 0;
        return;
    }
    dev_rumble_send(d, rl, rh, now);
}
static void slot_moved(Dev *d, ULONGLONG now) {                               /* lock held: d->slot was just changed */
    if (d->rl || d->rh) dev_rumble_send(d, 0, 0, now);
    d->rpend = 0;
    remember(d->guid, d->slot); apply_player_index(d);
    if (is_switch_pad(d->gtype)) {
        d->motion_live = 0; d->sensor_stalled = 1; d->sensor_retries = 0;
        d->sensor_retry_ms = 0; d->sensor_rx_ms = 0; d->sensor_live_ms = 0;
        d->added_ms = GetTickCount64();
    }
}
#define IMU_STARTUP_MS    500                     /* wait after connect / handover before first sensor retry */
#define IMU_STALE_MS      1000                    /* #108: Switch 0x30 streams IMU at ~200 Hz; 1 s silent means Steam/BT switched to 0x3F or EnableIMU(0) */
#define IMU_RETRY_MS      1000                    /* interval between recovery retries while stalled */
#define IMU_STABLE_MS     5000                    /* continuous live IMU required to reset retry budget */
#define IMU_MAX_RETRIES   12
#define SIDE_STALE_MS     250                     /* #160: no Steam Controller HID report for this long = asleep or out of range */
/* #162: SDL 3.4's Switch 2 driver sends the pad's USB setup (IMU and rumble feature bits) once, at connect, and ignores the
 * replies. On some replugs the pad skips that part: buttons only, the IMU never streams, SDL logs nothing, and SDL sends
 * the sensor setting again only once the IMU streams, so the retries above can't help. Switching SDL's Switch 2 driver off
 * and on runs the whole setup again, as a replug does: the pad comes back as a new device. The hot-plug scan waits while
 * the driver is off, so the old and the new device swap in one scan and keep the player. Only with one Switch 2 pad: the
 * hint sets every one up again, and identical pads share a GUID, so their players could swap. */
#define SW2_REINIT_AFTER  4                       /* failed sensor retries first (a slow start needed 2 in the reporter logs) */
#define SW2_MAX_REINITS   3                       /* in a row without a steady IMU (a minute apart counts as new) */
#define SW2_OFF_MS        100                     /* the driver stays off this long: SDL's device scan sees it and lets the pad go */
static ULONGLONG g_sw2_off_ms, g_sw2_last_ms, g_sw2_back_ms;
static int g_sw2_reinits;
static int is_switch2_ids(int vid, int pid) { return vid == 0x057e && (pid == 0x2066 || pid == 0x2067 || pid == 0x2069); }
static int is_switch2_pad(const Dev *d) { return is_switch2_ids(dev_vid(d), dev_pid(d)); }
/* everything SDL's Switch 2 driver has: the pads with an IMU, the Joy-Con 2 pair (0x2068) and the GameCube pad (0x2073) */
static int sw2_driver_ids(int vid, int pid) { return is_switch2_ids(vid, pid) || (vid == 0x057e && (pid == 0x2068 || pid == 0x2073)); }
static int sw2_count(void) {        /* Switch 2 pads SDL's HIDAPI lists now ('h' at byte 14 marks its GUIDs) */
    int n = 0, c = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&n);
    for (int k = 0; k < n && ids; k++)
        c += SDL_GetJoystickGUIDForID(ids[k]).data[14] == 'h' && is_switch2_ids(SDL_GetJoystickVendorForID(ids[k]), SDL_GetJoystickProductForID(ids[k]));
    SDL_free(ids);
    return c;
}
static int sw2_driver_off(void) {
    if (!SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH2, "0")) return 0;
    g_sw2_off_ms = GetTickCount64();
    if (!g_sw2_off_ms) g_sw2_off_ms = 1;
    return 1;
}
/* #108: automatic stationary gyro zero-offset calibration. SDL_hidapi_steamdeck.c outputs raw 16-bit MEMS gyro ADC
 * counts without factory bias subtraction (which Steam Input normally handles), so closing Steam on Steam Deck exposes
 * a steady static bias (~1-5 deg/s) that drifts the camera even while the Deck sits motionless on a desk. Estimate the
 * resting offset whenever accel (~1 G) and gyro stay steady within tight bounds for GYRO_CAL_WINDOW_MS. */
#define GYRO_CAL_MAX_RAD    1.0f                  /* ~57 deg/s: a reporter's Deck rests at 31 deg/s on two axes (#108), so 20 deg/s never calibrated; stillness is the variance bounds' job */
#define GYRO_CAL_VAR_RAD    0.04f                 /* ~2.3 deg/s: max gyro deviation from window reference while still */
#define GYRO_CAL_ACC_VAR    0.50f                 /* ~0.05 G: max accel deviation from window reference while still */
#define GYRO_CAL_WINDOW_MS  500                   /* continuous stillness required before updating bias */
#define GYRO_CAL_MIN_N      24                    /* minimum gyro samples in window (~100-125 at 200-250 Hz) */
static void gyro_cal_reset(Dev *d) {
    d->gyro_cal_n = 0;
    d->gyro_cal_start_ms = 0;
    d->gyro_sum[0] = d->gyro_sum[1] = d->gyro_sum[2] = 0.0;
}
static void gyro_cal_sample(Dev *d, const float g[3], ULONGLONG now) {
    if (!d->motion_live || d->sensor_stalled || !imu_accel_live(d->last_accel)) { gyro_cal_reset(d); return; }
    float g2 = g[0] * g[0] + g[1] * g[1] + g[2] * g[2];
    if (g2 > GYRO_CAL_MAX_RAD * GYRO_CAL_MAX_RAD) { gyro_cal_reset(d); return; }
    if (d->gyro_cal_n == 0) {
        memcpy(d->gyro_ref, g, sizeof d->gyro_ref);
        memcpy(d->accel_ref, d->last_accel, sizeof d->accel_ref);
        d->gyro_cal_start_ms = now;
    } else {
        float dg0 = g[0] - d->gyro_ref[0], dg1 = g[1] - d->gyro_ref[1], dg2 = g[2] - d->gyro_ref[2];
        float da0 = d->last_accel[0] - d->accel_ref[0], da1 = d->last_accel[1] - d->accel_ref[1], da2 = d->last_accel[2] - d->accel_ref[2];
        if (dg0 * dg0 + dg1 * dg1 + dg2 * dg2 > GYRO_CAL_VAR_RAD * GYRO_CAL_VAR_RAD ||
            da0 * da0 + da1 * da1 + da2 * da2 > GYRO_CAL_ACC_VAR * GYRO_CAL_ACC_VAR) {
            memcpy(d->gyro_ref, g, sizeof d->gyro_ref);
            memcpy(d->accel_ref, d->last_accel, sizeof d->accel_ref);
            d->gyro_cal_start_ms = now;
            d->gyro_cal_n = 0;
            d->gyro_sum[0] = d->gyro_sum[1] = d->gyro_sum[2] = 0.0;
        }
    }
    d->gyro_sum[0] += g[0]; d->gyro_sum[1] += g[1]; d->gyro_sum[2] += g[2];
    d->gyro_cal_n++;
    if (d->gyro_cal_n >= GYRO_CAL_MIN_N && now >= d->gyro_cal_start_ms && now - d->gyro_cal_start_ms >= GYRO_CAL_WINDOW_MS) {
        float m[3] = {
            (float)(d->gyro_sum[0] / d->gyro_cal_n),
            (float)(d->gyro_sum[1] / d->gyro_cal_n),
            (float)(d->gyro_sum[2] / d->gyro_cal_n)
        };
        if (!d->gyro_cal_done) {
            memcpy(d->gyro_bias, m, sizeof d->gyro_bias);
            d->gyro_cal_done = 1;
            if (m[0] * m[0] + m[1] * m[1] + m[2] * m[2] > 0.002f * 0.002f)
                say("nn::pad: \"%s\": calibrated resting gyro bias (%.4f, %.4f, %.4f rad/s)\n", d->name, m[0], m[1], m[2]);
        } else {
            for (int k = 0; k < 3; k++) d->gyro_bias[k] = d->gyro_bias[k] * 0.75f + m[k] * 0.25f;
        }
        gyro_cal_reset(d);
    }
}
static uint64_t dev_buttons(const Dev *d);
static void poll_devices(int scan_hotplug) {      /* lock held */
    ULONGLONG now = GetTickCount64();
    int sw2_back = 0;
    if (g_sw2_off_ms && (now < g_sw2_off_ms || now - g_sw2_off_ms >= SW2_OFF_MS)) {      /* #162: Switch 2 driver back on */
        g_sw2_off_ms = 0;
        SDL_UpdateJoysticks();      /* SDL lets the pad go only in an update while the driver is off: a long gap between polls had none */
        SDL_ResetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH2);
        sw2_back = 1;
        g_sw2_back_ms = now ? now : 1;
    }
    SDL_UpdateJoysticks();          /* sets a Switch 2 pad up again right here, on this (the game's) thread, after the reset */
    if (sw2_back && !sw2_count()) {     /* SDL tries a pad's setup once and not again until a replug: try again from here */
        /* not after a slow failure: the pad not answering USB stalled the game that long, each time */
        if (GetTickCount64() - now < 1000 && g_sw2_reinits < SW2_MAX_REINITS && sw2_driver_off()) {
            g_sw2_reinits++;
            g_sw2_last_ms = now;
            say("nn::pad: SDL's setup of the Switch 2 pad failed, trying again (%d of %d)\n", g_sw2_reinits, SW2_MAX_REINITS);
        } else {
            say("nn::pad: SDL's setup of the Switch 2 pad failed: unplug it and plug it back in\n");
        }
    }
    SDL_JoystickID rx_id[MAXDEV] = {0};
    {   /* #108: drain sensor-update events before flushing so we (a) detect when Steam switches a Switch pad to simple
         * mode (0x3F) or sends EnableIMU(0) after connect and (b) feed stationary gyro zero-offset calibration. */
        SDL_Event ev[64];
        int ne;
        while ((ne = SDL_PeepEvents(ev, 64, SDL_GETEVENT, SDL_EVENT_GAMEPAD_SENSOR_UPDATE, SDL_EVENT_GAMEPAD_SENSOR_UPDATE)) > 0) {
            for (int k = 0; k < ne; k++) {
                int stype = ev[k].gsensor.sensor;
                if (stype != SDL_SENSOR_ACCEL && stype != SDL_SENSOR_GYRO) continue;
                for (int i = 0; i < MAXDEV; i++) {
                    Dev *d = &g_dev[i];
                    if (!d->used || d->ignored || d->id != ev[k].gsensor.which) continue;
                    if (stype == SDL_SENSOR_ACCEL) {
                        memcpy(d->last_accel, ev[k].gsensor.data, sizeof d->last_accel);
                        float a2 = ev[k].gsensor.data[0] * ev[k].gsensor.data[0] +
                                   ev[k].gsensor.data[1] * ev[k].gsensor.data[1] +
                                   ev[k].gsensor.data[2] * ev[k].gsensor.data[2];
                        if (d->motion_live ? (a2 >= 25.0f) : imu_accel_live(ev[k].gsensor.data)) {
                            if (!d->motion_live) d->sensor_live_ms = now;
                            d->motion_live = 1;
                            d->sensor_stalled = 0;
                            d->sensor_rx_ms = now;
                            rx_id[i] = d->id;
                        }
                    } else {
                        gyro_cal_sample(d, ev[k].gsensor.data, now);
                    }
                    break;
                }
            }
        }
    }
    SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
    for (int i = 0; i < MAXDEV; i++) {                    /* #108, #160: the real controller's sensors for Steam's virtual pad */
        Dev *d = &g_dev[i];
        Uint8 r[64];
        int n, got = 0;
        if (!d->used || !d->side) continue;
        while ((n = SDL_hid_read(d->side_hid, r, sizeof r)) > 0)
            if (d->side == 1 ? n == 64 && deck_report_imu(r, d->side_a, d->side_g) : sc_report_imu(r, n, d->side_a, d->side_g)) { got = 1; memcpy(d->last_accel, d->side_a, sizeof d->last_accel); gyro_cal_sample(d, d->side_g, now); }
        if (n < 0) { say("nn::pad: \"%s\": the controller's sensor reports stopped: %s\n", d->name, SDL_GetError()); side_close(d); continue; }
        if (!got) {                                       /* a Steam Controller that went to sleep sends nothing: its last gyro reading must not keep turning the aim */
            if (d->side == 2 && d->motion_live && now - d->side_rx_ms >= SIDE_STALE_MS) { d->motion_live = 0; memset(d->side_a, 0, sizeof d->side_a); memset(d->side_g, 0, sizeof d->side_g); }
            continue;
        }
        d->side_rx_ms = now;
        float a2 = d->side_a[0] * d->side_a[0] + d->side_a[1] * d->side_a[1] + d->side_a[2] * d->side_a[2];
        if (imu_accel_live(d->side_a)) {
            if (!d->motion_live && d->side == 2) say("nn::pad: \"%s\": Steam Controller motion sensors live (|a|=%.2f m/s^2)\n", d->name, sqrtf(a2));
            d->motion_live = 1;
        } else if (a2 < 0.01f && now - d->side_imu_try >= 1000) {    /* Steam has the raw IMU switched off: ask for it, at most once a second */
            d->side_imu_try = now;
            d->motion_live = 0;
            if (d->side == 1) deck_imu_on();
            else {
                int ok = sc_imu_on(d->side_hid);
                if (d->side_imu_n++ < 3) say("nn::pad: \"%s\": Steam Controller IMU is off (accel reads 0), asked for raw accel + gyro: %s\n", d->name, ok ? "sent" : SDL_GetError());
            }
        }
    }
    int any_dev = 0;
    for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored) { any_dev = 1; break; }
    if (!g_sw2_off_ms && (scan_hotplug || sw2_back || !any_dev || now - g_last_scan_ms >= 250)) {     /* #162: not while SDL's Switch 2 driver is off */
        int n = 0, sw2_pick = 0;
        char sw2_guid[40] = "";
        g_last_scan_ms = now;
        SDL_JoystickID *ids = SDL_GetJoysticks(&n);
        for (int i = 0; i < MAXDEV; i++) {
            int alive = 0;
            if (!g_dev[i].used) continue;
            for (int k = 0; k < n && ids; k++) if (ids[k] == g_dev[i].id) alive = 1;
            if (!alive && sw2_back && g_dev[i].pick) { sw2_pick = g_dev[i].pick; memcpy(sw2_guid, g_dev[i].guid, sizeof sw2_guid); }
            if (!alive) dev_remove(&g_dev[i]);
        }
        for (int k = 0; k < n && ids; k++) {
            int have = 0;
            for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && g_dev[i].id == ids[k]) have = 1;
            /* #162, Linux: while SDL's Switch 2 driver was off the kernel's own HID driver had the pad, so a plain evdev copy of
             * it may still be listed for a moment ('h' at byte 14 marks SDL's HIDAPI GUIDs) */
            if (!have && g_sw2_back_ms && now - g_sw2_back_ms < 1000 && SDL_GetJoystickGUIDForID(ids[k]).data[14] != 'h' &&
                sw2_driver_ids(SDL_GetJoystickVendorForID(ids[k]), SDL_GetJoystickProductForID(ids[k]))) have = 1;
            if (!have) dev_add(ids[k]);
        }
        SDL_free(ids);
        /* #160 + #162: the Switch 2 re-init swap keeps the pad's place in the controller applet's L + R order too (one such pad only) */
        if (sw2_pick) for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].pick && !strcmp(g_dev[i].guid, sw2_guid)) { g_dev[i].pick = sw2_pick; g_dev[i].pick_lr = 1; break; }
        for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored && g_dev[i].slot < 0) {      /* a slot may have been freed */
            g_dev[i].slot = assign_slot(&g_dev[i]);
            if (g_dev[i].slot >= 0) { remember(g_dev[i].guid, g_dev[i].slot); apply_player_index(&g_dev[i]); say("nn::pad: \"%s\" -> player %d\n", g_dev[i].name, g_dev[i].slot + 1); }
        }
    }
    /* #160: the controller applet is open (nnpad_pick): a pad joins when its L and R go down together, in that order */
    if (g_pick) for (int i = 0; i < MAXDEV; i++) {
        Dev *d = &g_dev[i];
        if (!d->used || d->ignored) continue;
        int lr = (dev_buttons(d) >> 6 & 3) == 3;
        if (lr && !d->pick_lr && !d->pick) { d->pick = g_pick++; say("nn::pad: \"%s\" pressed L + R: joins as number %d\n", d->name, d->pick); }
        d->pick_lr = lr;
    }
    /* #38: player 1's pad is gone (battery dead, switched off) while another pad is still connected as a later player: the
     * first of those to newly press a button becomes player 1, as on the console, instead of player 1 waiting for a NEW device.
     * Runs outside the 250 ms hot-plug scan so short button taps are not missed; skips when [players] pins player 1 to a device
     * or to nobody, or when the pressing pad is pinned to its own slot. Rising-edge baseline prevents a held/stuck button or
     * resting trigger from hijacking player 1 on the disconnect tick. */
    if (!slot_taken(0) && !g_cfg.pnone[0] && !g_cfg.pguid[0][0] && (g_kb_slot != 0 || g_kb_shared)) {
        if (!g_p1_empty) {
            g_p1_empty = 1;
            for (int i = 0; i < MAXDEV; i++) {
                Dev *d = &g_dev[i];
                if (d->used && !d->ignored && d->slot > 0 && !d->dropped) d->handover_btn = dev_buttons(d);
            }
        } else {
            for (int i = 0; i < MAXDEV; i++) {
                Dev *d = &g_dev[i];
                if (!d->used || d->ignored || d->slot <= 0 || d->dropped) continue;
                if (g_cfg.pguid[d->slot][0] && !_stricmp(g_cfg.pguid[d->slot], d->guid)) continue;      /* pinned to its slot */
                uint64_t btn = dev_buttons(d);
                uint64_t newly = btn & ~d->handover_btn;
                d->handover_btn = btn;
                if (!newly) continue;
                say("nn::pad: player 1 has no pad; \"%s\" pressed a button: player %d -> player 1\n", d->name, d->slot + 1);
                d->slot = 0; slot_moved(d, now);
                if (is_switch_pad(d->gtype)) rx_id[i] = 0;
                g_p1_empty = 0;
                break;
            }
        }
    } else {
        g_p1_empty = 0;
    }
    for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored) dev_rumble_flush(&g_dev[i], now);
    /* Switch Pro / Joy-Con hot-plug and Steam coexistence (#74, #108):
     * 1) Startup: if the initial EnableIMU subcommand dropped during Bluetooth/USB handshake, SDL considers the sensor
     *    enabled while GetGamepadSensorData keeps returning {0,0,0} or small calibration-offset bias (|a| << 1 G).
     * 2) Post-connect takeover (#108): when Steam is running on Windows, Steam opens the same shared HIDAPI handle
     *    shortly after connect and can switch the controller to simple report mode (0x3F) or send EnableIMU(0). SDL's
     *    Switch driver stops posting sensor updates while SDL_GetGamepadSensorData keeps returning the last cached ~1 G
     *    sample forever. Detect silent Switch IMUs via SDL_EVENT_GAMEPAD_SENSOR_UPDATE and resend 0x30 + EnableIMU(1).
     * Refresh `now` after dev_add() and guard against unsigned underflow so a newly connected pad gets its full grace
     * window and a blocking dev_add() on another pad cannot falsely trigger a stall. */
    now = GetTickCount64();
    for (int i = 0; i < MAXDEV; i++)
        if (rx_id[i] && g_dev[i].used && !g_dev[i].ignored && g_dev[i].id == rx_id[i]) g_dev[i].sensor_rx_ms = now;
    for (int i = 0; i < MAXDEV; i++) {
        Dev *d = &g_dev[i];
        if (!d->used || d->ignored || !d->gp || d->virt) continue;
        if (!d->has_accel && !d->has_gyro && !is_switch_pad(d->gtype)) continue;
        if (d->motion_live) {
            if (g_sw2_reinits && d->sensor_live_ms && now >= d->sensor_live_ms && now - d->sensor_live_ms >= IMU_STABLE_MS && is_switch2_pad(d)) {
                say("nn::pad: \"%s\": IMU steady after SDL's setup ran again\n", d->name);
                g_sw2_reinits = 0;
            }
            if (d->sensor_retries && d->sensor_live_ms && now >= d->sensor_live_ms && now - d->sensor_live_ms >= IMU_STABLE_MS)
                d->sensor_retries = 0;
            if (is_steam_deck_pad(d)) {                   /* #108: Steam switched the Deck's raw IMU off again: accel reads exactly 0 (update gaps are normal on the Deck) */
                float a[3] = {1, 1, 1};
                if (!SDL_GetGamepadSensorData(d->gp, SDL_SENSOR_ACCEL, a, 3) || a[0] * a[0] + a[1] * a[1] + a[2] * a[2] >= 0.01f ||
                    d->sensor_retries >= IMU_MAX_RETRIES) continue;
                d->motion_live = 0;
                d->sensor_retries++;
                say("nn::pad: \"%s\": IMU switched off (accel reads 0), re-enabling sensors (attempt %d)\n", d->name, d->sensor_retries);
                recover_sensors(d);
                d->sensor_retry_ms = GetTickCount64();
                now = d->sensor_retry_ms;
                continue;
            }
            if (!is_switch_pad(d->gtype) || !d->sensor_rx_ms || now < d->sensor_rx_ms || now - d->sensor_rx_ms < IMU_STALE_MS)
                continue;
            if (d->sensor_retries >= IMU_MAX_RETRIES) continue;
            ULONGLONG stall_ms = now - d->sensor_rx_ms;
            d->motion_live = 0;
            d->sensor_stalled = 1;
            d->sensor_retries++;
            say("nn::pad: \"%s\": IMU stalled (%llu ms without updates), re-enabling sensors (attempt %d)\n",
                d->name, (unsigned long long)stall_ms, d->sensor_retries);
            recover_sensors(d);
            d->sensor_retry_ms = GetTickCount64();
            now = d->sensor_retry_ms;
            continue;
        }
        if (d->sensor_retries >= IMU_MAX_RETRIES) continue;
        ULONGLONG wait_ms = d->sensor_stalled ? IMU_RETRY_MS : IMU_STARTUP_MS;
        if (now < d->added_ms || now - d->added_ms < IMU_STARTUP_MS ||
            (d->sensor_retry_ms && (now < d->sensor_retry_ms || now - d->sensor_retry_ms < wait_ms))) continue;
        float a[3] = {0, 0, 0};
        int got_a = d->has_accel && SDL_GetGamepadSensorData(d->gp, SDL_SENSOR_ACCEL, a, 3);
        if (!d->sensor_stalled && got_a && (!d->has_gyro || SDL_GamepadSensorEnabled(d->gp, SDL_SENSOR_GYRO)) && imu_accel_live(a)) {
            d->motion_live = 1;
            d->sensor_live_ms = now;
            continue;
        }
        if (d->sensor_retries >= SW2_REINIT_AFTER && is_switch2_pad(d)) {
            if (g_sw2_off_ms) continue;                   /* already running it again */
            int nsw2 = 0;
            for (int j = 0; j < MAXDEV; j++) nsw2 += g_dev[j].used && !g_dev[j].ignored && sw2_driver_ids(dev_vid(&g_dev[j]), dev_pid(&g_dev[j]));
            if (g_sw2_reinits && now - g_sw2_last_ms >= 60000) g_sw2_reinits = 0;
            if (nsw2 == 1 && g_sw2_reinits < SW2_MAX_REINITS) {
                g_sw2_reinits++;
                g_sw2_last_ms = now;
                d->sensor_retry_ms = now;
                say("nn::pad: \"%s\": no live IMU after %d tries (|a|=%.2f m/s^2), running SDL's Switch 2 setup again (%d of %d)\n",
                    d->name, d->sensor_retries, sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]), g_sw2_reinits, SW2_MAX_REINITS);
                if (!sw2_driver_off()) { say("nn::pad: could not switch SDL's Switch 2 driver off: %s\n", SDL_GetError()); g_sw2_reinits = SW2_MAX_REINITS; }
                continue;
            }
        }
        d->sensor_retries++;
        say("nn::pad: \"%s\": %s (|a|=%.2f m/s^2), re-enabling sensors (attempt %d)\n",
            d->name, d->sensor_stalled ? "IMU still stalled" : "no live IMU yet",
            sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]), d->sensor_retries);
        recover_sensors(d);
        d->sensor_retry_ms = GetTickCount64();
        now = d->sensor_retry_ms;
    }
}
static void check_config(int force) {             /* lock held */
    ULONGLONG now = GetTickCount64();
    if (!force && now - g_last_cfg_check < 1000) return;
    g_last_cfg_check = now;
    ULONGLONG mt = file_mtime(g_cfg.path);
    if (!mt || mt == g_cfg.mtime) return;
    char before[8][40]; int bn[8];
    memcpy(before, g_cfg.pguid, sizeof before); memcpy(bn, g_cfg.pnone, sizeof bn);
    cfg_load(0);
    say("nn::pad: %s changed, reloaded\n", g_cfg.path);
    if (memcmp(before, g_cfg.pguid, sizeof before) || memcmp(bn, g_cfg.pnone, sizeof bn)) reassign_all();
}

/* #162: SDL's own messages into our log. Without a console, Windows SDL sends them only to OutputDebugString, and input
 * warnings (a Switch 2 pad's setup over USB not answered: "Couldn't read factory calibration data: -7") are below the
 * default level, so a pad left without gyro or rumble said nothing about why */
static int g_sdl_log_lines;
static void SDLCALL sdl_log(void *u, int category, SDL_LogPriority priority, const char *message) {
    (void)u; (void)priority;
    g_sdl_log_lines++;
    say("SDL (category %d): %s\n", category, message);
}

int nnpad_init(void) {
    lock();
    if (g_inited) { unlock(); return g_sdl_ok; }
    g_inited = 1;
    g_init_ms = GetTickCount64();
    QueryPerformanceFrequency(&g_qpf);
    cfg_load(1);
    SDL_SetLogOutputFunction(sdl_log, NULL);
    SDL_SetLogPriority(SDL_LOG_CATEGORY_INPUT, SDL_LOG_PRIORITY_WARN);
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");     /* the game's own focus rule decides (nnhid.c devices_live) */
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK | SDL_INIT_EVENTS)) { printf("nn::pad: SDL_Init failed: %s\n", SDL_GetError()); unlock(); return 0; }
    SDL_SetJoystickEventsEnabled(false); SDL_SetGamepadEventsEnabled(false);       /* state is read directly; events would only fill a queue */
    SDL_SetEventEnabled(SDL_EVENT_GAMEPAD_SENSOR_UPDATE, true);                    /* #108: keep sensor-update events so Switch IMU stalls are detected */
    g_sdl_ok = 1;
    poll_devices(1);
    say("nn::pad: SDL %d.%d.%d ready (no video); %s\n", SDL_GetVersion() / 1000000, SDL_GetVersion() / 1000 % 1000, SDL_GetVersion() % 1000, g_cfg.path);
    unlock();
    return 1;
}
void nnpad_shutdown(void) {
    if (!g_cs_ready) return;
    lock();
    if (g_sdl_ok) {
        g_sdl_ok = 0;
        g_p1_empty = 0;
        for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used) dev_remove(&g_dev[i]);
    }
    unlock();
}
void nnpad_poll(int force) {
    LARGE_INTEGER t;
    if (!g_sdl_ok) return;
    QueryPerformanceCounter(&t);
    if (!force && (t.QuadPart - g_last_poll.QuadPart) * 250 < g_qpf.QuadPart) return;      /* 4 ms (250 Hz): matches Steam Deck HID cadence and cuts SDL_UpdateJoysticks contention */
    lock();
    g_last_poll = t;
    if (g_cfg.input != 1) poll_devices(force);
    check_config(force);
    unlock();
}

/* ================================================================ state */
static float src_val(const Dev *d, Src s) {
    int rawdev = s.raw || !d->gp;
    switch (s.kind) {
    case SK_BTN: return rawdev ? SDL_GetJoystickButton(d->js, s.idx) : SDL_GetGamepadButton(d->gp, (SDL_GamepadButton)s.idx);
    case SK_HAT: return (SDL_GetJoystickHat(d->js, s.idx >> 4) & (s.idx & 15)) != 0;
    case SK_AXP: case SK_AXN: case SK_AXF: {
        Sint16 r = rawdev ? SDL_GetJoystickAxis(d->js, s.idx) : SDL_GetGamepadAxis(d->gp, (SDL_GamepadAxis)s.idx);
        float v = r >= 0 ? r / 32767.0f : r / 32768.0f;
        return s.kind == SK_AXP ? (v > 0 ? v : 0) : s.kind == SK_AXN ? (v < 0 ? -v : 0) : v;
    }
    }
    return 0;
}
static Src mk(int kind, int idx, int raw) { Src s; s.kind = (unsigned char)kind; s.raw = (unsigned char)raw; s.idx = (short)idx; return s; }
static int def_map(const Dev *d, int labels, int b, Src *o) {          /* the built-in default sources of a Pro button */
    int n = 0;
    if (d->gp) {
        static const int face[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH};
        static const int pos[4] = {1, 0, 3, 2};                         /* south -> B, east -> A, west -> Y, north -> X */
        for (int i = 0; i < 4; i++) {
            int target = pos[i];
            if (labels) {      /* [Recomps#1] finding 148: a PlayStation pad's symbols count as the letters in their place on an Xbox pad (Cross = A) */
                SDL_GamepadButtonLabel l = SDL_GetGamepadButtonLabel(d->gp, (SDL_GamepadButton)face[i]);
                target = l == SDL_GAMEPAD_BUTTON_LABEL_A || l == SDL_GAMEPAD_BUTTON_LABEL_CROSS ? 0 : l == SDL_GAMEPAD_BUTTON_LABEL_B || l == SDL_GAMEPAD_BUTTON_LABEL_CIRCLE ? 1
                       : l == SDL_GAMEPAD_BUTTON_LABEL_X || l == SDL_GAMEPAD_BUTTON_LABEL_SQUARE ? 2 : l == SDL_GAMEPAD_BUTTON_LABEL_Y || l == SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE ? 3 : pos[i];
            }
            if (target == b) o[n++] = mk(SK_BTN, face[i], 0);
        }
        switch (b) {
        case 4: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_LEFT_STICK, 0); break;
        case 5: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_RIGHT_STICK, 0); break;
        case 6: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 0); break;
        case 7: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 0); break;
        case 8: o[n++] = mk(SK_AXP, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0); break;
        case 9: o[n++] = mk(SK_AXP, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0); break;
        case 10: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_START, 0); break;
        case 11: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_BACK, 0); break;
        case 12: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, 0); break;
        case 13: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_DPAD_UP, 0); break;
        case 14: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 0); break;
        case 15: o[n++] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_DPAD_DOWN, 0); break;
        }
        return n;
    }
    {   /* an unmapped joystick: buttons in the usual DirectInput order, hat 0 = d-pad (a guess; --pad-map fixes it) */
        static const signed char btn[12] = {1, 0, 3, 2, 6, 7, 8, 9, 11, 10, 4, 5};      /* raw button k acts as Pro button btn[k]... inverted below */
        for (int k = 0; k < 12; k++) if (btn[k] == b) o[n++] = mk(SK_BTN, k, 1);
        if (b >= 12) o[n++] = mk(SK_HAT, b == 12 ? 8 : b == 13 ? 1 : b == 14 ? 2 : 4, 1);
        return n;
    }
}
static int stick_src(const Dev *d, int i, Src *s) {
    const DevCfg *c = dev_cfg(d);
    if (c && c->has_axis[i]) { *s = c->axis[i]; return 1; }
    *s = d->gp ? mk(SK_AXF, i, 0) : mk(SK_AXF, i, 1);
    if (!d->gp && i >= 2 && d->naxes >= 6) *s = mk(SK_AXF, i == 2 ? 2 : 3, 1);
    return d->gp || d->naxes > i;
}
static void sensors(Dev *d, NnPadState *o) {
    float a[3] = {0, 0, 0}, g[3] = {0, 0, 0};
    o->accel[2] = -1.0f;
    if (d->side) { memcpy(a, d->side_a, sizeof a); memcpy(g, d->side_g, sizeof g); }
    else {
        if (!d->gp || !d->has_accel || !d->has_gyro) return;
        if (!SDL_GetGamepadSensorData(d->gp, SDL_SENSOR_ACCEL, a, 3) || !SDL_GetGamepadSensorData(d->gp, SDL_SENSOR_GYRO, g, 3)) return;
    }
    if (!d->sensor_stalled && imu_accel_live(a)) {
        if (!d->motion_live) d->sensor_live_ms = GetTickCount64();
        d->motion_live = 1;
    }
    if (!d->motion_live) return;                              /* wait for real ~1 G gravity (and fresh updates after a stall) so dead/frozen IMU data does not drift aim */
    /* SDL3 gamepad frame (SDL_sensor.h, SDL_hidapi_switch.c): +x right, +y up out of face buttons (gravity reads +y at rest),
     * +z back toward the player; gyro is right-handed rad/s (pitch +x, yaw +y, roll +z).
     * Nintendo SixAxisSensorState (sdk 0x249510 GetQuaternion, LM3 0xb628f0): +x right, +y forward toward triggers,
     * +z up out of face buttons; accel is gravity in G ((0, 0, -1) at rest), gyro is right-handed revolutions/s.
     * Frame map SDL -> Switch: (x, y, z) -> (x, -z, y); accel also negates proper acceleration into gravity. */
    o->has_motion = 1;
    o->accel[0] = -a[0] / SDL_STANDARD_GRAVITY; o->accel[1] = a[2] / SDL_STANDARD_GRAVITY; o->accel[2] = -a[1] / SDL_STANDARD_GRAVITY;
    float gx = g[0] - d->gyro_bias[0], gy = g[1] - d->gyro_bias[1], gz = g[2] - d->gyro_bias[2];
    o->gyro[0] = gx / 6.2831853f; o->gyro[1] = -gz / 6.2831853f; o->gyro[2] = gy / 6.2831853f;
}
static uint64_t dev_buttons(const Dev *d) {               /* lock held */
    float trig = EFF(d, trig);
    const DevCfg *dc = dev_cfg(d);
    int labels = eff_layout(d);
    uint64_t buttons = 0;
    for (int b = 0; b < 16; b++) {
        Src s[4]; int n;
        if (dc && dc->nmap[b] >= 0) { n = dc->nmap[b]; memcpy(s, dc->map[b], sizeof s); } else n = def_map(d, labels, b, s);
        for (int k = 0; k < n; k++) {
            float x = src_val(d, s[k]);
            int axis = s[k].kind == SK_AXP || s[k].kind == SK_AXN || s[k].kind == SK_AXF;
            float thr = axis && (b == 8 || b == 9 || (!s[k].raw && s[k].idx >= 4)) ? trig : 0.5f;
            if (x > 0 && x >= thr) buttons |= 1ull << b;
        }
    }
    return buttons;
}
static void dev_state(Dev *d, NnPadState *o) {            /* lock held */
    float dz = EFF(d, dz), outer = EFF(d, outer);
    const DevCfg *dc = dev_cfg(d);
    float v[4];
    memset(o, 0, sizeof *o);
    o->wired = !d->wireless;
    o->buttons = dev_buttons(d);
    for (int i = 0; i < 4; i++) {
        Src s;
        v[i] = stick_src(d, i, &s) ? src_val(d, s) : 0;
        /* [witchtime] an unmapped joystick's axis drives a stick only once it has been near the centre: a mouse receiver that
         * presents itself as a joystick (a Swiftpoint Z3: five axes resting at -32768) otherwise held both sticks pushed */
        if (!d->gp) { if (fabsf(v[i]) < 0.25f) d->armed |= 1 << i; if (!(d->armed >> i & 1)) v[i] = 0; }
        if (i & 1) v[i] = -v[i];                             /* SDL: down is positive; the Npad: up is positive */
        if (dc && dc->inv[i]) v[i] = -v[i];
        if ((i == 2 && eff_inv_cam_x(d)) || (i == 3 && eff_inv_cam_y(d))) v[i] = -v[i];
        if (v[i] > 1) v[i] = 1; if (v[i] < -1) v[i] = -1;
    }
    for (int st = 0; st < 2; st++) {
        float x = v[st * 2], y = v[st * 2 + 1], m = sqrtf(x * x + y * y), k = 0;
        int *px = st ? &o->rx : &o->lx, *py = st ? &o->ry : &o->ly;
        if (m > dz && m > 0) {
            float mm = (m - dz) / (outer > dz + 0.01f ? outer - dz : 0.01f);
            k = (mm > 1 ? 1 : mm) / m;
        }
        *px = (int)(x * k * 32767.0f + (x * k >= 0 ? 0.5f : -0.5f)); *py = (int)(y * k * 32767.0f + (y * k >= 0 ? 0.5f : -0.5f));
    }
    sensors(d, o);
}
static Dev *dev_of(int player) { for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored && g_dev[i].slot == player) return &g_dev[i]; return NULL; }

int nnpad_present(int player) {
    int r = 0;
    if (!g_sdl_ok || player < 0 || player > 7) return 0;
    nnpad_poll(0);
    lock();
    if (g_cfg.input != 1) {          /* [Recomps#1] input = keyboard: no pads (config reload still runs above) */
        Dev *d = dev_of(player);
        if (d && d->dropped) { NnPadState s; dev_state(d, &s); if (s.buttons) d->dropped = 0; }
        r = d && !d->dropped;
    }
    unlock();
    return r;
}
int nnpad_get(int player, NnPadState *out) {
    int r = 0;
    if (!g_sdl_ok || player < 0 || player > 7) return 0;
    nnpad_poll(0);
    lock();
    if (g_cfg.input != 1) {          /* [Recomps#1] input = keyboard (config reload still runs above) */
        Dev *d = dev_of(player);
        if (d && !d->dropped) { dev_state(d, out); r = 1; }
    }
    unlock();
    return r;
}
void nnpad_disconnect(int player) {
    Dev *d;
    lock();
    if ((d = dev_of(player)) != NULL) { d->dropped = 1; if (d->gp) SDL_RumbleGamepad(d->gp, 0, 0, 0); d->rl = d->rh = 0; d->rpend = 0; }
    unlock();
}
/* #160: the controller applet's choice of players, as on the console: mode 1 opens it, 2 only asks, 0 closes it and gives
 * the pads that pressed L + R players 1.. in that order (the others follow in the free slots), -1 closes it and changes
 * nothing. Returns how many have joined; names[k] = the k-th of them (may be NULL). A choice made here wins over [players]
 * until controllers.ini is next read. */
int nnpad_pick(int mode, char names[8][64]) {
    int n = 0;
    if (!g_sdl_ok) return 0;
    nnpad_poll(0);
    lock();
    if (mode == 1) { g_pick = 1; for (int i = 0; i < MAXDEV; i++) { g_dev[i].pick = 0; g_dev[i].pick_lr = 1; } }      /* L + R held already: released first */
    for (int k = 1; k < g_pick && n < 8; k++) for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored && g_dev[i].pick == k) {
        if (names) snprintf(names[n], 64, "%s", g_dev[i].name);
        n++;
    }
    if (mode <= 0) {
        if (!mode && n) {
            int old[MAXDEV];
            ULONGLONG now = GetTickCount64();
            for (int i = 0; i < MAXDEV; i++) { old[i] = g_dev[i].slot; if (g_dev[i].used && !g_dev[i].ignored) g_dev[i].slot = -1; }
            for (int k = 1; k < g_pick; k++) for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored && g_dev[i].pick == k)
                for (int p = 0; p < 8 && g_dev[i].slot < 0; p++) if (!slot_taken(p) && !g_cfg.pnone[p] && (p != g_kb_slot || g_kb_shared)) g_dev[i].slot = p;
            for (int i = 0; i < MAXDEV; i++) {
                Dev *d = &g_dev[i];
                if (!d->used || d->ignored) continue;
                if (d->slot < 0) d->slot = assign_slot(d);
                if (d->slot == old[i]) continue;
                d->dropped = 0;
                if (d->slot >= 0) slot_moved(d, now);
                say("nn::pad: controller applet: \"%s\" player %d -> player %d\n", d->name, old[i] + 1, d->slot + 1);
            }
        }
        g_pick = 0;
    }
    unlock();
    return n;
}
void nnpad_rumble(int player, float low, float high) {
    Dev *d;
    if (!g_sdl_ok || player < 0 || player > 7) return;
    lock();
    if ((d = dev_of(player)) != NULL && (d->gp || d->js) && g_cfg.input != 1) {        /* [Recomps#1] input = keyboard: pads stay still */
        float s = eff_rumble(d) ? EFF(d, rstr) : 0.0f;
        float l = low * s, h = high * s;
        Uint16 rl = (Uint16)(l >= 1 ? 65535 : l <= 0 ? 0 : (int)(l * 65535.0f)), rh = (Uint16)(h >= 1 ? 65535 : h <= 0 ? 0 : (int)(h * 65535.0f));
        ULONGLONG now = GetTickCount64();
        ULONGLONG dt = now >= d->rsent ? now - d->rsent : 0;
        int active = rl || rh, was = d->rl || d->rh;
        if (!active) {
            d->rpend = 0;
            if (was) dev_rumble_send(d, 0, 0, now);                                    /* stop immediately */
        } else if (!was || dt > 20000) {
            dev_rumble_send(d, rl, rh, now);                                           /* start from rest or keep-alive immediately */
        } else if (dt >= RUMBLE_MIN_MS || (dt >= RUMBLE_SURGE_MS && rumble_surge(rl, rh, d->rl, d->rh))) {
            if (rumble_diff(rl, d->rl) >= RUMBLE_DEADBAND || rumble_diff(rh, d->rh) >= RUMBLE_DEADBAND)
                dev_rumble_send(d, rl, rh, now);
            else d->rpend = 0;
        } else {
            d->rwant_l = rl; d->rwant_h = rh; d->rpend = 1;                            /* coalesce rapid HD-rumble updates until the window elapses */
        }
    }
    unlock();
}

/* ================================================================ keyboard */
static int env_kb(void) { const char *k = getenv("HL_KEYBOARD_PLAYER"); return k && k[0] ? atoi(k) : -1; }   /* -1 unset; 0 none; 1..8 */
int nnpad_keyboard_player(void) {
    int r;
    lock();
    if (g_kb_slot == -3) {
        int e = env_kb();
        if (!g_cfg.path[0]) cfg_load(1);
        if (e >= 0) g_kb_slot = e == 0 ? -1 : e <= 8 ? e - 1 : -1;
        else if (g_cfg.input == 2) g_kb_slot = -1;                /* [Recomps#1] input = controller: no keyboard, no mouse camera */
        else if (g_cfg.kb_player == -1) g_kb_slot = -1;
        else if (g_cfg.kb_player >= 0) { g_kb_slot = g_cfg.kb_player; g_kb_shared = 1; }
        else { g_kb_slot = 0; g_kb_shared = 1; }
        /* [Recomps#1] auto = player 1, merged with player 1's pad (and a 1..8 player merges with that player's pad, as the
         * file says). Upstream gave auto the first slot no pad had at start: with a pad connected that was player 2, which
         * Bayonetta 2, a one-player game, never reads (keys did nothing). Pads keep taking the keyboard's slot (g_kb_shared),
         * so the 1.5 s wait for late pads before choosing the keyboard's slot is gone too. */
        if (g_kb_slot >= 0) say("nn::pad: keyboard = player %d\n", g_kb_slot + 1); else say("nn::pad: keyboard = nobody\n");
    }
    r = g_kb_slot;
    unlock();
    return r;
}
int nnpad_mouse_cfg(float *sens, int *invert) {      /* [Recomps#1] mouse_camera on? (+ its sensitivity, invert-y) */
    if (!g_inited) { lock(); if (!g_cfg.path[0]) { cfg_load(1); } unlock(); }
    if (sens) *sens = g_cfg.mouse_sens > 0 ? g_cfg.mouse_sens : 1.0f;
    if (invert) *invert = g_cfg.mouse_inv;
    return g_cfg.mouse_cam;
}
/* [Recomps#1] button_prompts of [general] -> 1 switch, 2 playstation, 3 xbox, 4 keyboard. auto: the keyboard when it was used
 * last, else the SDL gamepad type of player 1's pad (else of the first pad) at the moment of the call, the keyboard without
 * one. prompts.c asks all the time; nnfs.c once, when it sets up the RomFS mods at the first file access. Scripted runs (HL_SEQ) and the XInput backend never read pads, so auto means switch there. */
/* [witchtime] the PC settings panel (pcmenu.c): [general] button_prompts, as written in the file; a set keeps every other line
 * and counts at once. 0 = not written. */
const char *nnpad_prompts_setting(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); const char *s = g_prompts_name[g_cfg.prompts]; unlock();
    return s;
}
static int cfg_section_key_set(const char *section, const char *key, const char *val) {      /* lock held; only [section]'s line: never clobber a [device ...] override */
    if (!g_cfg.path[0]) cfg_load(1);
    size_t len = 0, done = 0, kn = strlen(key), sn = strlen(section);
    char *b = read_file(g_cfg.path, &len), tmp[MAX_PATH + 8];
    const char *eol = (b && strstr(b, "\r\n")) ? "\r\n" : "\n";
    int in_sect = 0;
    snprintf(tmp, sizeof tmp, "%s.tmp", g_cfg.path);
    FILE *f = fopen(tmp, "wb");
    int ok = f != NULL;
    for (size_t s = 0; f && b && s < len; ) {
        size_t e = s, k = s;
        while (e < len && b[e] != '\n') e++;
        if (e < len) e++;
        if (s == 0 && e - k >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF) k += 3;
        while (k < e && (b[k] == ' ' || b[k] == '\t')) k++;
        if (k < e && b[k] == '[') {
            if (in_sect && !done) { fprintf(f, "%s = %s%s", key, val, eol); done = 1; }      /* the key was missing: at the end of its section */
            size_t p = k + 1;
            while (p < e && (b[p] == ' ' || b[p] == '\t')) p++;
            size_t q = p;
            while (q < e && b[q] != ']' && b[q] != '\r' && b[q] != '\n') q++;
            while (q > p && (b[q - 1] == ' ' || b[q - 1] == '\t')) q--;
            in_sect = (q - p == sn && !_strnicmp(b + p, section, sn));
            fwrite(b + s, 1, e - s, f);
        } else if (in_sect && !done && k < e && b[k] != ';' && b[k] != '#' && e - k > kn &&
                   !_strnicmp(b + k, key, kn) && (b[k + kn] == ' ' || b[k + kn] == '\t' || b[k + kn] == '=')) {
            fprintf(f, "%s = %s%s", key, val, b[e - 1] != '\n' ? "" : e - s > 1 && b[e - 2] == '\r' ? "\r\n" : "\n");
            done = 1;
        } else fwrite(b + s, 1, e - s, f);
        s = e;
    }
    int need_nl = len > 0 && b && b[len - 1] != '\n';
    free(b);
    if (f) {
        if (!done) {
            if (need_nl) fputs(eol, f);
            if (in_sect) fprintf(f, "%s = %s%s", key, val, eol);
            else fprintf(f, "%s[%s]%s%s = %s%s", eol, section, eol, key, val, eol);
        }
        ok = !fclose(f);
    }
    if (ok) ok = MoveFileExA(tmp, g_cfg.path, MOVEFILE_REPLACE_EXISTING) != 0;
    if (ok) g_cfg.mtime = file_mtime(g_cfg.path);              /* our own write: the live reload need not read it again */
    if (!ok) DeleteFileA(tmp);
    return ok;
}
static int cfg_key_set(const char *key, const char *val) { return cfg_section_key_set("general", key, val); }
int nnpad_prompts_set(const char *val) {
    lock();
    int ok = cfg_key_set("button_prompts", val);
    if (ok) g_cfg.prompts = prompts_value(val);
    unlock();
    return ok;
}
/* [witchtime] layout (face buttons) */
const char *nnpad_layout_setting(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); int l = g_cfg.def.layout; unlock();
    return l == 1 ? "labels" : l == 2 ? "auto" : "positional";
}
int nnpad_layout_set(const char *val) {
    lock();
    int ok = cfg_key_set("layout", val);
    if (ok) g_cfg.def.layout = !_stricmp(val, "labels") ? 1 : !_stricmp(val, "auto") ? 2 : 0;
    unlock();
    return ok;
}
/* [lm3] deadzone ([general] stick dead zone), same cfg_key_set path */
const char *nnpad_deadzone_setting(void) {
    static char buf[16];
    lock();
    if (!g_cfg.path[0]) cfg_load(1);
    float dz = g_cfg.def.dz;
    if (fabsf(dz * 100.0f - roundf(dz * 100.0f)) < 1e-3f) snprintf(buf, sizeof buf, "%.2f", dz);
    else snprintf(buf, sizeof buf, "%.4g", (double)dz);
    unlock();
    return buf;
}
int nnpad_deadzone_set(const char *val) {
    if (!val || !val[0]) return 0;
    char *e = NULL;
    float dz = strtof(val, &e);
    if (e == val || *e || !isfinite(dz) || dz < 0.0f || dz > 0.90f) return 0;
    lock();
    int ok = cfg_key_set("deadzone", val);
    if (ok) g_cfg.def.dz = dz;
    unlock();
    return ok;
}
/* [lm3] invert_camera_x / invert_camera_y ([general] right-stick camera inversion), same cfg_key_set path */
const char *nnpad_invert_camera_x_setting(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); const char *s = g_cfg.def.inv_cam_x ? "on" : "off"; unlock();
    return s;
}
int nnpad_invert_camera_x_set(const char *val) {
    if (!val || (_stricmp(val, "on") && _stricmp(val, "off"))) return 0;
    int on = !_stricmp(val, "on");
    lock();
    int ok = cfg_key_set("invert_camera_x", on ? "on" : "off");
    if (ok) g_cfg.def.inv_cam_x = on;
    unlock();
    return ok;
}
const char *nnpad_invert_camera_y_setting(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); const char *s = g_cfg.def.inv_cam_y ? "on" : "off"; unlock();
    return s;
}
int nnpad_invert_camera_y_set(const char *val) {
    if (!val || (_stricmp(val, "on") && _stricmp(val, "off"))) return 0;
    int on = !_stricmp(val, "on");
    lock();
    int ok = cfg_key_set("invert_camera_y", on ? "on" : "off");
    if (ok) g_cfg.def.inv_cam_y = on;
    unlock();
    return ok;
}
/* [lm3] bind_controls (gameplay controller rebinding), same cfg_key_set path */
int nnpad_bind_get(unsigned char *out) {
    lock();
    if (!g_cfg.path[0]) cfg_load(1);
    int on = g_cfg.bind_on;
    if (on && out) memcpy(out, g_cfg.bind, 16);
    unlock();
    return on;
}
int nnpad_bind_set(const unsigned char *b) {
    char val[256];
    if (!b) {
        strcpy(val, "game");
    } else {
        unsigned seen = 0;
        size_t o = 0;
        for (int i = 0; i < 16; i++) {
            if (b[i] >= 16 || (seen & (1u << b[i]))) return 0;
            seen |= 1u << b[i];
            o += (size_t)snprintf(val + o, sizeof val - o, "%s%s", i ? "," : "", g_pro[b[i]]);
        }
    }
    lock();
    int ok = cfg_key_set("bind_controls", val);
    if (ok) {
        if (b) { memcpy(g_cfg.bind, b, 16); g_cfg.bind_on = 1; }
        else g_cfg.bind_on = 0;
    }
    unlock();
    return ok;
}
int nnpad_bind_live(void) {
    lock();
    if (!g_cfg.path[0]) cfg_load(1);
    int on = g_cfg.bind_on;
    unlock();
    return on;
}
static volatile int g_prompts_kb;                    /* the last device player 1 used was the keyboard */
void nnpad_prompts_used(int keyboard) { g_prompts_kb = keyboard; }
int nnpad_button_prompts(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); int p = g_cfg.prompts, kb_only = g_cfg.input == 1; unlock();
    if (p) return p;
    if (kb_only || g_prompts_kb) return 4;
    const char *seq = getenv("HL_SEQ"), *backend = getenv("HL_PAD_BACKEND");
    if ((seq && seq[0]) || (backend && !_stricmp(backend, "xinput")) || !nnpad_init()) return 1;
    lock();
    const Dev *best = NULL;
    for (int i = 0; i < MAXDEV; i++) {
        const Dev *d = &g_dev[i];
        if (!d->used || d->ignored || !d->gp) continue;
        if (d->slot == 0) { best = d; break; }
        if (!best) best = d;
    }
    int t = best ? best->gtype : SDL_GAMEPAD_TYPE_UNKNOWN;
    SDL_GamepadButtonLabel south = best ? SDL_GetGamepadButtonLabel(best->gp, SDL_GAMEPAD_BUTTON_SOUTH) : SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
    unlock();
    switch (t) {
    case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: return 2;
    case SDL_GAMEPAD_TYPE_XBOX360: case SDL_GAMEPAD_TYPE_XBOXONE: return 3;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
    case SDL_GAMEPAD_TYPE_GAMECUBE: return 1;
    default:
        if (!best) {      /* no pad seen yet (one can connect late): the keyboard if it is on */
            return nnpad_keyboard_player() < 0 ? 1 : 4;
        }
        if (south == SDL_GAMEPAD_BUTTON_LABEL_CROSS) return 2;
        if (south == SDL_GAMEPAD_BUTTON_LABEL_A) return 3;         /* Steam Deck, Steam Virtual Gamepad and generic A-south pads */
        return 1;
    }
}
/* [Recomps#1] finding 148: do player 1's face buttons go by printed letter, A being the bottom button (Xbox A, PlayStation
 * Cross)? Then the PlayStation / Xbox prompt mod's pictures of A and B, and of X and Y, change places (nnfs.c). Asked of
 * what really drives Pro A on player 1's pad (else the first pad): its [device] map.A, else the default of its layout
 * (def_map): the bottom button = by letter, the right one = by position. Without a pad (scripted runs, XInput) [general]
 * layout. At the moment of the call (nnfs.c, the first file access). */
int nnpad_prompts_by_letter(void) {
    lock(); if (!g_cfg.path[0]) cfg_load(1); int def = g_cfg.def.layout == 1; unlock();
    const char *seq = getenv("HL_SEQ"), *backend = getenv("HL_PAD_BACKEND");
    if ((seq && seq[0]) || (backend && !_stricmp(backend, "xinput")) || !nnpad_init()) return def;
    lock();
    const Dev *best = NULL;
    for (int i = 0; i < MAXDEV; i++) {
        const Dev *d = &g_dev[i];
        if (!d->used || d->ignored || !d->gp) continue;
        if (d->slot == 0) { best = d; break; }
        if (!best) best = d;
    }
    int r = def;
    if (best) {
        const DevCfg *dc = dev_cfg(best);
        Src s[4];
        int n, south = 0, east = 0;
        if (dc && dc->nmap[0] >= 0) { n = dc->nmap[0]; memcpy(s, dc->map[0], sizeof s); } else n = def_map(best, eff_layout(best), 0, s);
        for (int k = 0; k < n; k++) if (s[k].kind == SK_BTN && !s[k].raw) { south |= s[k].idx == SDL_GAMEPAD_BUTTON_SOUTH; east |= s[k].idx == SDL_GAMEPAD_BUTTON_EAST; }
        r = south && !east;
    }
    unlock();
    return r;
}
int nnpad_kb_vk(int idx) {
    if (!g_inited) { lock(); if (!g_cfg.path[0]) { cfg_load(1); } unlock(); }
    return idx >= 0 && idx < KB_N ? g_cfg.kb_vk[idx] : 0;
}
int nnpad_key_vk(const char *name) { return parse_vk1(name); }
/* [witchtime] issue 338: the F1 panel's Rebind keys page writes [keyboard] of controllers.ini (comments, other sections kept) */
int nnpad_kb_default_vk(int idx) { return idx >= 0 && idx < KB_N ? g_kb_default[idx] : 0; }
static void vk_ini_name(int vk, char *out, size_t cap) {      /* a key as parse_vk1 reads it back */
    vk &= 0xff;
    if (!vk) { snprintf(out, cap, "none"); return; }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { snprintf(out, cap, "%c", vk); return; }
    switch (vk) {
    case VK_LBUTTON:  snprintf(out, cap, "MOUSE1"); return;
    case VK_RBUTTON:  snprintf(out, cap, "MOUSE2"); return;
    case VK_MBUTTON:  snprintf(out, cap, "MOUSE3"); return;
    case VK_XBUTTON1: snprintf(out, cap, "MOUSE4"); return;
    case VK_XBUTTON2: snprintf(out, cap, "MOUSE5"); return;
    case VK_LEFT:     snprintf(out, cap, "LEFT"); return;
    case VK_UP:       snprintf(out, cap, "UP"); return;
    case VK_RIGHT:    snprintf(out, cap, "RIGHT"); return;
    case VK_DOWN:     snprintf(out, cap, "DOWN"); return;
    case VK_RETURN:   snprintf(out, cap, "ENTER"); return;
    case VK_BACK:     snprintf(out, cap, "BACKSPACE"); return;
    case VK_SPACE:    snprintf(out, cap, "SPACE"); return;
    case VK_TAB:      snprintf(out, cap, "TAB"); return;
    case VK_ESCAPE:   snprintf(out, cap, "ESC"); return;
    case VK_SHIFT:    snprintf(out, cap, "SHIFT"); return;
    case VK_CONTROL:  snprintf(out, cap, "CTRL"); return;
    case VK_MENU:     snprintf(out, cap, "ALT"); return;
    case VK_LSHIFT:   snprintf(out, cap, "LSHIFT"); return;
    case VK_RSHIFT:   snprintf(out, cap, "RSHIFT"); return;
    case VK_LCONTROL: snprintf(out, cap, "LCTRL"); return;
    case VK_RCONTROL: snprintf(out, cap, "RCTRL"); return;
    case VK_LMENU:    snprintf(out, cap, "LALT"); return;
    case VK_RMENU:    snprintf(out, cap, "RALT"); return;
    default:
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD0 + 9) { snprintf(out, cap, "NUM%d", vk - VK_NUMPAD0); return; }
        if (vk >= VK_F1 && vk <= VK_F1 + 11) { snprintf(out, cap, "F%d", vk - VK_F1 + 1); return; }
        snprintf(out, cap, "0x%02X", vk);                  /* (punctuation and the rest: parse_vk1 reads 0x..) */
        return;
    }
}
static int kb_set_locked(int idx, int vk_packed) {      /* lock held */
    int k1 = vk_packed & 0xff, k2 = (vk_packed >> 8) & 0xff;
    if (!k1 && k2) { k1 = k2; k2 = 0; }
    if (k1 && k1 == k2) k2 = 0;
    char s1[16], s2[16], val[40];
    if (!k1) snprintf(val, sizeof val, "none");
    else if (!k2) { vk_ini_name(k1, s1, sizeof s1); snprintf(val, sizeof val, "%s", s1); }
    else { vk_ini_name(k1, s1, sizeof s1); vk_ini_name(k2, s2, sizeof s2); snprintf(val, sizeof val, "%s, %s", s1, s2); }
    int ok = cfg_section_key_set("keyboard", g_kbn[idx], val);
    if (ok) g_cfg.kb_vk[idx] = k1 | (k2 << 8);
    return ok;
}
int nnpad_kb_set(int idx, int vk_packed) {
    if (idx < 0 || idx >= KB_N) return 0;
    lock();
    int ok = kb_set_locked(idx, vk_packed);
    unlock();
    return ok;
}
int nnpad_mouse_cam_set(const char *val) {
    int on = parse_bool(val);
    lock();
    int ok = cfg_section_key_set("keyboard", "mouse_camera", on ? "on" : "off");
    if (ok) g_cfg.mouse_cam = on;
    unlock();
    return ok;
}
int nnpad_mouse_sens_set(const char *val) {
    float v = (float)atof(val);
    if (!(v > 0.01f && v <= 20.0f)) return 0;
    lock();
    int ok = cfg_section_key_set("keyboard", "mouse_sensitivity", val);
    if (ok) g_cfg.mouse_sens = v;
    unlock();
    return ok;
}
int nnpad_mouse_inv_set(const char *val) {
    int on = parse_bool(val);
    lock();
    int ok = cfg_section_key_set("keyboard", "mouse_invert_y", on ? "on" : "off");
    if (ok) g_cfg.mouse_inv = on;
    unlock();
    return ok;
}
int nnpad_kb_is_default(void) {
    lock();
    if (!g_cfg.path[0]) cfg_load(1);
    int def = g_cfg.mouse_cam == 1 && !g_cfg.mouse_inv && fabsf(g_cfg.mouse_sens - 1.0f) < 0.01f;
    for (int i = 0; def && i < KB_N; i++) if (g_cfg.kb_vk[i] != g_kb_default[i]) def = 0;
    unlock();
    return def;
}
int nnpad_kb_reset(void) {
    lock();
    int ok = 1;
    for (int i = 0; i < KB_N && ok; i++) ok = kb_set_locked(i, g_kb_default[i]);
    if (ok) { ok = cfg_section_key_set("keyboard", "mouse_camera", "on"); if (ok) g_cfg.mouse_cam = 1; }
    if (ok) { ok = cfg_section_key_set("keyboard", "mouse_sensitivity", "1.0"); if (ok) g_cfg.mouse_sens = 1.0f; }
    if (ok) { ok = cfg_section_key_set("keyboard", "mouse_invert_y", "off"); if (ok) g_cfg.mouse_inv = 0; }
    unlock();
    return ok;
}

/* ================================================================ tools: --pad-test, --pad-map */
static int active_sources(const Dev *d, char out[][24], int max) {
    int n = 0;
    Src s;
    if (d->gp) {
        for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT && i < 26 && n < max; i++) if (SDL_GetGamepadButton(d->gp, (SDL_GamepadButton)i)) { s = mk(SK_BTN, i, 0); src_name(s, out[n++], 24); }
        for (int i = 0; i < 6 && n < max; i++) for (int sg = 0; sg < 2; sg++) {
            s = mk(i >= 4 ? SK_AXP : sg ? SK_AXN : SK_AXP, i, 0);
            if (i >= 4 && sg) continue;
            if (src_val(d, s) >= 0.5f && n < max) src_name(s, out[n++], 24);
        }
    } else {
        for (int i = 0; i < d->nbtn && n < max; i++) if (SDL_GetJoystickButton(d->js, i)) { s = mk(SK_BTN, i, 1); src_name(s, out[n++], 24); }
        for (int h = 0; h < d->nhats; h++) for (int k = 0; k < 4 && n < max; k++) { s = mk(SK_HAT, h << 4 | 1 << k, 1); if (src_val(d, s) > 0) src_name(s, out[n++], 24); }
        for (int i = 0; i < d->naxes; i++) for (int sg = 0; sg < 2 && n < max; sg++) { s = mk(sg ? SK_AXN : SK_AXP, i, 1); if (src_val(d, s) >= 0.6f) src_name(s, out[n++], 24); }
    }
    return n;
}
static void print_devices(void) {
    for (int i = 0; i < MAXDEV; i++) {
        const Dev *d = &g_dev[i];
        if (!d->used) continue;
        if (d->ignored) { printf("  (ignored) \"%s\" GUID %s\n", d->name, d->guid); continue; }
        printf("  player %d: \"%s\"\n    GUID %s   type %s   SDL mapping: %s   buttons %d axes %d hats %d   %s%s%s\n", d->slot + 1, d->name, d->guid,
               d->gp ? type_name(d->gtype) : "raw joystick", d->gp ? "yes" : "NO (guessed layout; use --pad-map)", d->nbtn, d->naxes, d->nhats,
               d->wireless ? "wireless" : "wired/unknown", d->has_gyro ? "   gyro+accel" : "", d->gp && SDL_GetBooleanProperty(SDL_GetGamepadProperties(d->gp), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false) ? "   rumble" : "");
    }
}
static int tool_init(void) {
    if (!nnpad_init()) return 0;
    Sleep(800); nnpad_poll(1);                             /* pads that appear a moment after SDL starts */
    return 1;
}
static int pad_test(int seconds) {
    char prev[MAXDEV][8][24] = {{{0}}};
    int pn[MAXDEV] = {0};
    int lastq[MAXDEV][4] = {{0}}, known = 0;
    if (!tool_init()) return 1;
    printf("pad-test: devices SDL sees (config %s):\n", g_cfg.path);
    print_devices();
    printf("pad-test: press buttons / move sticks; plug and unplug pads. %s\n", seconds ? "Stops by itself." : "Ctrl+C to stop.");
    ULONGLONG t0 = GetTickCount64();
    while (!seconds || GetTickCount64() - t0 < (ULONGLONG)seconds * 1000) {
        nnpad_poll(1);
        lock();
        int cnt = 0;
        for (int i = 0; i < MAXDEV; i++) cnt += g_dev[i].used;
        if (cnt != known) { known = cnt; printf("pad-test: %d device(s)\n", cnt); print_devices(); }
        for (int i = 0; i < MAXDEV; i++) {
            Dev *d = &g_dev[i];
            char cur[8][24];
            int n, q[4];
            NnPadState s;
            if (!d->used || d->ignored) continue;
            n = active_sources(d, cur, 8);
            dev_state(d, &s);
            q[0] = s.lx / 4096; q[1] = s.ly / 4096; q[2] = s.rx / 4096; q[3] = s.ry / 4096;
            if (n != pn[i] || memcmp(cur, prev[i], (size_t)n * 24) || memcmp(q, lastq[i], sizeof q)) {
                printf("  player %d  sources:", d->slot + 1);
                for (int k = 0; k < n; k++) printf(" %s", cur[k]);
                printf("   ->  Pro buttons:");
                for (int b = 0; b < 16; b++) if (s.buttons >> b & 1) printf(" %s", g_pro[b]);
                printf("   L(%d,%d) R(%d,%d)\n", s.lx, s.ly, s.rx, s.ry);
                pn[i] = n; memcpy(prev[i], cur, sizeof cur); memcpy(lastq[i], q, sizeof q);
            }
        }
        unlock();
        Sleep(8);
    }
    return 0;
}

static void ini_replace_section(const char *path, const char *header, const char *body) {
    size_t len = 0;
    char *old = read_file(path, &len), *out = malloc(len + strlen(body) + strlen(header) + 64);
    size_t o = 0;
    int skipping = 0;
    if (!out) { free(old); return; }
    if (old) for (char *p = old; *p; ) {
        char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) + 1 : strlen(p);
        if (*p == '[') skipping = !_strnicmp(p, header, strlen(header));
        if (!skipping) { memcpy(out + o, p, l); o += l; }
        p += l;
    }
    if (o && out[o - 1] != '\n') { out[o++] = '\r'; out[o++] = '\n'; }
    o += (size_t)sprintf(out + o, "%s\r\n%s", header, body);
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(out, 1, o, f); fclose(f); }
    free(old); free(out);
}
static void write_device(const Dev *d, const DevCfg *c) {  /* [device GUID] with the mapping in c (map / axis / invert only; the rest is kept) */
    char head[80], body[4096], tmp[64];
    size_t o = 0;
    snprintf(head, sizeof head, "[device %s]", d->guid);
    o += (size_t)snprintf(body + o, sizeof body - o, "name = %s\r\n", d->name);
    for (int b = 0; b < 16; b++) if (c->nmap[b] >= 0) {
        o += (size_t)snprintf(body + o, sizeof body - o, "map.%s = ", g_pro[b]);
        if (!c->nmap[b]) o += (size_t)snprintf(body + o, sizeof body - o, "none");
        for (int k = 0; k < c->nmap[b]; k++) { src_name(c->map[b][k], tmp, sizeof tmp); o += (size_t)snprintf(body + o, sizeof body - o, "%s%s", k ? ", " : "", tmp); }
        o += (size_t)snprintf(body + o, sizeof body - o, "\r\n");
    }
    for (int i = 0; i < 4; i++) {
        if (c->has_axis[i]) { src_name(c->axis[i], tmp, sizeof tmp); o += (size_t)snprintf(body + o, sizeof body - o, "axis.%s = %s\r\n", g_stk[i], tmp); }
        if (c->inv[i]) o += (size_t)snprintf(body + o, sizeof body - o, "invert.%s = on\r\n", g_stk[i]);
    }
    ini_replace_section(g_cfg.path, head, body);
}
static int wait_press(Dev *d, int seconds, Src *out) {     /* waits for release of everything, then for a new source; 1 = got one */
    char cur[8][24];
    ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < (ULONGLONG)seconds * 1000) { nnpad_poll(1); lock(); int n = active_sources(d, cur, 8); unlock(); if (!n) break; Sleep(20); }
    while (GetTickCount64() - t0 < (ULONGLONG)seconds * 1000) {
        nnpad_poll(1);
        lock();
        int n = active_sources(d, cur, 8);
        unlock();
        if (n) { Src s; if (src_parse(cur[0], &s)) { *out = s; return 1; } }
        Sleep(10);
    }
    return 0;
}
static int pad_map(int player) {
    static const int order[16] = {0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 4, 5, 13, 15, 12, 14};
    static const char *const sname[4] = {"LEFT stick pushed RIGHT", "LEFT stick pushed DOWN", "RIGHT stick pushed RIGHT", "RIGHT stick pushed DOWN"};
    DevCfg c;
    Dev *d = NULL;
    cfg_init_dev(&c);
    if (!tool_init()) return 1;
    if (player < 1 || player > 8) { printf("pad-map: player must be 1..8\n"); return 2; }
    for (int w = 0; w < 100 && !d; w++) { nnpad_poll(1); lock(); d = dev_of(player - 1); unlock(); if (!d) { if (w == 0) printf("pad-map: waiting for a pad on player %d (10 s)...\n", player); Sleep(100); } }
    if (!d) { printf("pad-map: no device on player %d. Devices:\n", player); print_devices(); return 1; }
    printf("pad-map: \"%s\" GUID %s (%s). Press the button named; it is skipped (default kept) after 8 s.\n", d->name, d->guid, d->gp ? "SDL gamepad: names like south/east" : "raw joystick");
    for (int k = 0; k < 16; k++) {
        int b = order[k];
        Src s;
        printf("  press %-8s ... ", g_pro[b]); fflush(stdout);
        if (wait_press(d, 8, &s)) {
            char nm[32];
            src_name(s, nm, sizeof nm);
            /* a stick pushed far enough counts as an axis half; a trigger as the axis */
            c.map[b][0] = s; c.nmap[b] = 1;
            printf("%s\n", nm);
        } else printf("skipped\n");
    }
    for (int i = 0; i < 4; i++) {
        Src s;
        printf("  move the %s ... ", sname[i]); fflush(stdout);
        if (wait_press(d, 8, &s) && (s.kind == SK_AXP || s.kind == SK_AXN)) {
            char nm[32];
            c.axis[i] = mk(SK_AXF, s.idx, s.raw); c.has_axis[i] = 1;
            /* right-pushed is + for x; pushed down must come out negative on the Npad, the flip for y is automatic (SDL down = positive) */
            c.inv[i] = (i & 1) ? (s.kind == SK_AXN) : (s.kind == SK_AXN);
            src_name(c.axis[i], nm, sizeof nm);
            printf("%s%s\n", nm, c.inv[i] ? " (inverted)" : "");
        } else printf("skipped\n");
    }
    write_device(d, &c);
    printf("pad-map: written to %s ([device %s]); a running game picks it up within a second.\n", g_cfg.path, d->guid);
    return 0;
}
int nnpad_tool(int argc, char **argv) {
    int secs = 0;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--seconds") && i + 1 < argc) secs = atoi(argv[i + 1]);
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--pad-map")) return pad_map(i + 1 < argc ? atoi(argv[i + 1]) : 1);
    if ((argc > 1 && !strcmp(argv[1], "--pad-test")) || getenv("HL_PAD_TEST")) return pad_test(secs);
    return -1;
}

/* ================================================================ self-test (HL_PAD_SELFTEST=1): SDL virtual joysticks, no physical pad */
static struct { Uint16 lo, hi; int calls, led_r, led_g, led_b, pidx; } g_vj[16];
static bool SDLCALL vj_rumble(void *u, Uint16 lo, Uint16 hi) { int i = (int)(intptr_t)u; g_vj[i].lo = lo; g_vj[i].hi = hi; g_vj[i].calls++; return true; }
static bool SDLCALL vj_led(void *u, Uint8 r, Uint8 g, Uint8 b) { int i = (int)(intptr_t)u; g_vj[i].led_r = r; g_vj[i].led_g = g; g_vj[i].led_b = b; return true; }
static void SDLCALL vj_pidx(void *u, int p) { g_vj[(int)(intptr_t)u].pidx = p; }
static int g_t_pass, g_t_fail;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "PASS" : "FAIL", what); if (ok) g_t_pass++; else g_t_fail++; }
static SDL_JoystickID vj_make(int idx, int pid, int gamepad, int sensors_on) {
    static const SDL_VirtualJoystickSensorDesc sd[2] = {{SDL_SENSOR_ACCEL, 100.0f}, {SDL_SENSOR_GYRO, 100.0f}};
    SDL_VirtualJoystickDesc d;
    static char names[16][40];
    SDL_INIT_INTERFACE(&d);
    snprintf(names[idx], sizeof names[0], "Selftest %s %d", gamepad ? "pad" : "raw stick", idx);
    d.type = gamepad ? SDL_JOYSTICK_TYPE_GAMEPAD : SDL_JOYSTICK_TYPE_UNKNOWN;
    d.vendor_id = 0x1209; d.product_id = (Uint16)pid;
    d.naxes = gamepad ? SDL_GAMEPAD_AXIS_COUNT : 6; d.nbuttons = gamepad ? SDL_GAMEPAD_BUTTON_COUNT : 12; d.nhats = gamepad ? 0 : 1;
    d.name = names[idx]; d.userdata = (void *)(intptr_t)idx;
    d.Rumble = vj_rumble; d.SetLED = vj_led; d.SetPlayerIndex = vj_pidx;
    if (sensors_on) { d.nsensors = 2; d.sensors = sd; }
    return SDL_AttachVirtualJoystick(&d);
}
static void settle(void) { Sleep(3); nnpad_poll(1); }
static void vj_clear(SDL_Joystick *j, int n_btn, int n_ax) { for (int i = 0; i < n_btn; i++) SDL_SetJoystickVirtualButton(j, i, false); for (int i = 0; i < n_ax; i++) SDL_SetJoystickVirtualAxis(j, i, n_ax == 6 && (i == 4 || i == 5) ? -32768 : 0); }   /* a virtual trigger rests at the bottom of its raw range */
static void write_text(const char *path, const char *text) { FILE *f = fopen(path, "wb"); if (f) { fputs(text, f); fclose(f); } }
static int near_(int a, int b, int tol) { return abs(a - b) <= tol; }

int nnpad_selftest(const NnHidHooks *h) {
    char path[MAX_PATH], guid0[40];
    SDL_JoystickID id[10];
    SDL_Joystick *js[10];
    uint64_t btn; int32_t st[4]; uint32_t attr;
    GetTempPathA(MAX_PATH, path); strcat(path, "hl_pad_selftest\\controllers.ini");
    make_dirs(path);
    DeleteFileA(path);
    _putenv_s("HL_CONFIG", path);
    _putenv_s("HL_KEYBOARD_PLAYER", "0");
    _putenv_s("HL_PAD_LAYOUT", "");
    g_only_virtual = 1;
    h->test_mode(1);
    printf("pad self-test (SDL virtual joysticks, no physical pad):\n");
    check(nnpad_init() != 0, "SDL started with gamepad/joystick/events only (no video)");
    check(!SDL_WasInit(SDL_INIT_VIDEO), "SDL video subsystem NOT initialised: no window, no window messages");
    { int n = g_sdl_log_lines; SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "self-test: an input warning"); SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "self-test: info, below the level");
      check(g_sdl_log_lines == n + 1, "#162: SDL input warnings reach our log, input info does not"); }
    check(file_mtime(path) != 0, "controllers.ini written with defaults on first run");
    { size_t n = 0; char *t = read_file(path, &n); check(t && strstr(t, "[keyboard]") && strstr(t, "layout = auto") && strstr(t, "--pad-map"), "default file is documented (sections, layout, tool hints)"); free(t); }
    check(h->style(0) == 0, "no device: style set 0");

    /* ---- detection and slot of one pad */
    id[0] = vj_make(0, 0x100, 1, 1);
    check(id[0] != 0, "virtual gamepad attached");
    settle();
    js[0] = SDL_OpenJoystick(id[0]);
    check(SDL_IsGamepad(id[0]), "SDL has a mapping for the virtual gamepad (opened as GAMEPAD)");
    check(h->style(0) == 1 && nnpad_present(0), "pad appears as player 1 (style FullKey) after attach");
    h->state(0, &btn, st, &attr);
    check(attr == 3 && btn == 0 && st[0] == 0 && st[1] == 0, "connected state: attribute 3 (connected, wired), all zero");
    check(g_vj[0].pidx == 0 && g_vj[0].led_b == 255, "player index and LED colour set on the pad (player 1)");
    check(h->led(0) == 1, "player LED pattern for player 1 reported");
    check(nnpad_button_prompts() == 3, "auto button_prompts maps a standard A-south gamepad (e.g. Steam Deck) to Xbox (3), not Switch");
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id[0]), guid0, sizeof guid0);

    /* ---- hot-plug out and in */
    SDL_CloseJoystick(js[0]);
    SDL_DetachVirtualJoystick(id[0]);
    settle();
    h->state(0, &btn, st, &attr);
    check(h->style(0) == 0 && attr == 0 && !nnpad_present(0), "unplug: style 0, state all zero, player 1 gone");
    id[0] = vj_make(0, 0x100, 1, 1);
    settle();
    js[0] = SDL_OpenJoystick(id[0]);
    check(h->style(0) == 1, "replug: back in its old slot (player 1)");

    /* ---- buttons, positional layout */
    {
        static const struct { int sdl, pro; const char *n; } m[] = {
            {SDL_GAMEPAD_BUTTON_EAST, 0, "east -> A"}, {SDL_GAMEPAD_BUTTON_SOUTH, 1, "south -> B"}, {SDL_GAMEPAD_BUTTON_NORTH, 2, "north -> X"}, {SDL_GAMEPAD_BUTTON_WEST, 3, "west -> Y"},
            {SDL_GAMEPAD_BUTTON_LEFT_STICK, 4, "left stick click"}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, 5, "right stick click"},
            {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 6, "L"}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 7, "R"}, {SDL_GAMEPAD_BUTTON_START, 10, "start -> Plus"},
            {SDL_GAMEPAD_BUTTON_BACK, 11, "back -> Minus"}, {SDL_GAMEPAD_BUTTON_DPAD_LEFT, 12, "d-pad left"}, {SDL_GAMEPAD_BUTTON_DPAD_UP, 13, "d-pad up"},
            {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 14, "d-pad right"}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, 15, "d-pad down"},
        };
        int ok = 1;
        for (size_t i = 0; i < sizeof m / sizeof m[0]; i++) {
            vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[0], m[i].sdl, true);
            settle();
            h->state(0, &btn, st, &attr);
            if (btn != 1ull << m[i].pro) { ok = 0; printf("    %s: got %llx expected bit %d\n", m[i].n, (unsigned long long)btn, m[i].pro); }
        }
        check(ok, "14 buttons one by one, positional layout: each reaches exactly its Pro Controller bit");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_GUIDE, true); settle(); h->state(0, &btn, st, &attr);
        check(btn == 0, "guide/home is not mapped (no Pro bit)");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
    }

    /* ---- axes */
    {
        int ok;
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 32767); settle(); h->state(0, &btn, st, &attr);
        check(st[0] == 32767 && st[1] == 0, "left stick full right: lx = +32767");
        check((btn >> 18 & 1) == 1 && (btn >> 16 & 1) == 0, "stick-as-button bit for left-stick right (bit 18) set");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, -32768); settle(); h->state(0, &btn, st, &attr);
        check(st[1] == 32767 && st[0] == 0, "left stick full UP (SDL y = -32768): ly = +32767 (up positive)");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, 32767); settle(); h->state(0, &btn, st, &attr);
        if (st[1] != -32767) printf("    ly=%d lx=%d\n", st[1], st[0]);
        check(st[1] == -32767, "left stick full down: ly = -32767");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTX, -32768); SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTY, -32768); settle(); h->state(0, &btn, st, &attr);
        ok = st[2] < 0 && st[3] > 0 && st[2] >= -32767 && st[3] <= 32767 && (int)sqrt((double)st[2] * st[2] + (double)st[3] * st[3]) <= 32768;
        check(ok, "right stick into the square corner: x<0, y>0 and the length is limited to the unit circle (circular gate)");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTX, 0); SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTY, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 2500); settle(); h->state(0, &btn, st, &attr);     /* 0.076 < dead zone 0.10 */
        check(st[0] == 0, "stick inside the dead zone (0.076 of travel) reads 0");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 16384); settle(); h->state(0, &btn, st, &attr);
        check(st[0] > 12000 && st[0] < 20000, "half deflection rescaled past the dead zone: 0.5 -> ~0.45..0.6 of range");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 10000 * 2 - 32768); settle(); h->state(0, &btn, st, &attr);
        check((btn >> 8 & 1) == 0, "left trigger at 0.305 (below the 0.33 threshold): no ZL");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 11000 * 2 - 32768); settle(); h->state(0, &btn, st, &attr);
        check((btn >> 8 & 1) == 1 && (btn >> 9 & 1) == 0, "left trigger at 0.336: ZL (analog trigger -> digital)");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767); settle(); h->state(0, &btn, st, &attr);
        check(btn == 1ull << 9, "right trigger full: exactly ZR");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768); settle();
        (void)ok;
    }

    /* ---- rumble, six-axis */
    {
        h->vibrate(0, 0.5f, 0.25f);
        check(g_vj[0].calls > 0 && near_(g_vj[0].lo, 32767, 2) && near_(g_vj[0].hi, 16383, 2), "rumble: the game's low band 0.5 / high band 0.25 reach the pad as 32767 / 16383");
        {   /* issue #65: rapid 200 Hz HD rumble updates coalesce instead of flooding synchronous HID feature reports; deferred latest value flushes after the window; stop is immediate */
            int c0 = g_vj[0].calls;
            for (int k = 1; k <= 10; k++) h->vibrate(0, 0.5f + 0.03f * k, 0.25f + 0.02f * k);
            int coalesced = g_vj[0].calls == c0;
            Sleep(RUMBLE_MIN_MS + 10);
            nnpad_poll(1);
            int flushed = g_vj[0].calls == c0 + 1 && near_(g_vj[0].lo, (int)(0.8f * 65535.0f), 4) && near_(g_vj[0].hi, (int)(0.45f * 65535.0f), 4);
            check(coalesced && flushed, "rumble rate-limit: rapid updates within 40 ms coalesce and the latest value flushes once the window elapses");
        }
        {   /* #74: short/ramped impact (tiny initial sample + strong upward surge) flushes at RUMBLE_SURGE_MS instead of being swallowed by the 40 ms window */
            h->vibrate(0, 0, 0);
            int c0 = g_vj[0].calls;
            h->vibrate(0, 0.02f, 0.0f);
            int started = g_vj[0].calls == c0 + 1;
            h->vibrate(0, 0.85f, 0.60f);
            int held = g_vj[0].calls == c0 + 1;
            Sleep(RUMBLE_SURGE_MS + 6);
            nnpad_poll(1);
            int surged = g_vj[0].calls == c0 + 2 && near_(g_vj[0].lo, (int)(0.85f * 65535.0f), 4) && near_(g_vj[0].hi, (int)(0.60f * 65535.0f), 4);
            check(started && held && surged, "rumble surge fast-path: strong upward jump after a small ramp-in reaches the pad at RUMBLE_SURGE_MS");
        }
        h->vibrate(0, 0, 0);
        check(g_vj[0].lo == 0 && g_vj[0].hi == 0, "rumble stop reaches the pad immediately");
        float a[3] = {9, 9, 9}, g[3] = {9, 9, 9}; int rest = 0;
        float acc[3] = {0, SDL_STANDARD_GRAVITY, 0}, gy[3] = {0, 0, 0};
        SDL_SendJoystickVirtualSensorData(js[0], SDL_SENSOR_ACCEL, SDL_GetTicksNS(), acc, 3);
        SDL_SendJoystickVirtualSensorData(js[0], SDL_SENSOR_GYRO, SDL_GetTicksNS(), gy, 3);
        settle();
        h->six(0, a, g, &rest);
        check(fabsf(a[0]) < 0.01f && fabsf(a[1]) < 0.01f && fabsf(a[2] + 1.0f) < 0.01f && fabsf(g[0]) + fabsf(g[1]) + fabsf(g[2]) < 0.01f && rest, "six-axis from a pad with sensors, lying still: SDL accel (0,+g,0) -> Switch (0,0,-1) G, gyro 0, at rest");
        acc[1] = SDL_STANDARD_GRAVITY * 0.8660254f; acc[2] = -SDL_STANDARD_GRAVITY * 0.5f;   /* pitched nose up 30 deg */
        gy[0] = 6.2831853f; gy[1] = 6.2831853f; gy[2] = -6.2831853f;                         /* pitch up +1, yaw left +1, roll right-down +1 rev/s */
        SDL_SendJoystickVirtualSensorData(js[0], SDL_SENSOR_ACCEL, SDL_GetTicksNS(), acc, 3);
        SDL_SendJoystickVirtualSensorData(js[0], SDL_SENSOR_GYRO, SDL_GetTicksNS(), gy, 3);
        settle();
        h->six(0, a, g, &rest);
        check(fabsf(a[0]) < 0.01f && fabsf(a[1] + 0.5f) < 0.01f && fabsf(a[2] + 0.8660254f) < 0.01f &&
              fabsf(g[0] - 1.0f) < 0.01f && fabsf(g[1] - 1.0f) < 0.01f && fabsf(g[2] - 1.0f) < 0.01f && !rest,
              "six-axis axes & signs: pitch (+x), roll (-z -> +y), yaw (+y -> +z) and tilted gravity match Nintendo frame");
        /* #74: IMU sensor retry must NOT underflow (now < added_ms) and fire immediately on connect; only retries after 500 ms with no IMU data */
        {
            SDL_JoystickID sid = vj_make(11, 0x501, 1, 1);
            settle();
            SDL_Joystick *sjs = SDL_OpenJoystick(sid);
            int no_underflow = 0, retried_after = 0;
            lock();
            Dev *sd = NULL;
            for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used && !g_dev[i].ignored && g_dev[i].id == sid) { sd = &g_dev[i]; break; }
            if (sd) {
                sd->virt = 0;
                sd->added_ms = GetTickCount64() + 50;             /* simulates dev_add finishing after poll_devices captured `now` */
                sd->motion_live = 0; sd->sensor_retries = 0; sd->sensor_retry_ms = 0;
                poll_devices(0);
                no_underflow = sd->sensor_retries == 0;
                sd->added_ms = GetTickCount64() - 600;
                poll_devices(0);
                retried_after = sd->sensor_retries == 1 && sd->sensor_retry_ms >= sd->added_ms + 500;
                sd->virt = 1;
            }
            unlock();
            check(no_underflow && retried_after, "IMU sensor retry waits 500 ms after connect (no unsigned underflow when added_ms > now) and retries once elapsed");
            /* #74: dead Switch Pro IMU calibration-offset bias (|a| << 1 G, a2 > 0.01) must NOT latch motion_live, must NOT leak gyro drift, and must trigger retry */
            {
                float fake_a[3] = {0.3f, -0.2f, 0.25f}, fake_g[3] = {0.05f, 0.0f, 0.0f};
                SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_ACCEL, SDL_GetTicksNS(), fake_a, 3);
                SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_GYRO, SDL_GetTicksNS(), fake_g, 3);
                settle();
                int blocked = 0, retried_bias = 0, live_after_g = 0;
                lock();
                if (sd) {
                    sd->virt = 0;
                    sd->motion_live = 0; sd->sensor_retries = 0; sd->sensor_retry_ms = 0;
                    sd->added_ms = GetTickCount64() - 600;
                    NnPadState ps;
                    memset(&ps, 0, sizeof ps);
                    sensors(sd, &ps);
                    blocked = !ps.has_motion && !sd->motion_live;
                    poll_devices(0);
                    retried_bias = !sd->motion_live && sd->sensor_retries == 1;
                    sd->virt = 1;
                }
                unlock();
                float real_a[3] = {0, SDL_STANDARD_GRAVITY, 0}, real_g[3] = {0, 0, 0};
                SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_ACCEL, SDL_GetTicksNS(), real_a, 3);
                SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_GYRO, SDL_GetTicksNS(), real_g, 3);
                settle();
                lock();
                if (sd) {
                    NnPadState ps;
                    memset(&ps, 0, sizeof ps);
                    sensors(sd, &ps);
                    live_after_g = ps.has_motion && sd->motion_live;
                }
                unlock();
                check(blocked && retried_bias && live_after_g, "IMU calibration-offset bias (|a| << 1 G) is suppressed, triggers retry, and real ~1 G gravity marks IMU live");
            }
            /* #108: Switch pad post-connect IMU stall (e.g. Steam switches controller to 0x3F / EnableIMU(0) after motion_live = 1):
             * stale SDL_GetGamepadSensorData still holds ~1 G, so stall detection must rely on fresh sensor events, suppress
             * frozen output until a new packet arrives, recover on a fresh ~1 G update, and reset retries after IMU_STABLE_MS. */
            {
                int stalled = 0, frozen_blocked = 0, recovered = 0, budget_reset = 0;
                lock();
                if (sd) {
                    int orig_gtype = sd->gtype;
                    sd->gtype = SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO;
                    sd->virt = 0;
                    sd->sensor_retries = 0; sd->sensor_retry_ms = 0;
                    sd->sensor_rx_ms = GetTickCount64() - (IMU_STALE_MS + 100);
                    poll_devices(0);
                    stalled = !sd->motion_live && sd->sensor_stalled && sd->sensor_retries == 1;
                    NnPadState ps;
                    memset(&ps, 0, sizeof ps);
                    sensors(sd, &ps);
                    frozen_blocked = !ps.has_motion && !sd->motion_live && sd->sensor_stalled;
                    sd->virt = 1;
                    sd->gtype = orig_gtype;
                }
                unlock();
                float real_a[3] = {0, SDL_STANDARD_GRAVITY, 0}, real_g[3] = {0, 0, 0};
                SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_ACCEL, SDL_GetTicksNS(), real_a, 3);
                SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_GYRO, SDL_GetTicksNS(), real_g, 3);
                settle();
                lock();
                if (sd) {
                    int orig_gtype = sd->gtype;
                    sd->gtype = SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO;
                    sd->virt = 0;
                    NnPadState ps;
                    memset(&ps, 0, sizeof ps);
                    sensors(sd, &ps);
                    recovered = ps.has_motion && sd->motion_live && !sd->sensor_stalled;
                    sd->sensor_live_ms = GetTickCount64() - (IMU_STABLE_MS + 100);
                    poll_devices(0);
                    budget_reset = sd->motion_live && sd->sensor_retries == 0;
                    sd->virt = 1;
                    sd->gtype = orig_gtype;
                }
                unlock();
                check(stalled && frozen_blocked && recovered && budget_reset, "Switch IMU post-connect stall triggers recovery, blocks frozen sensor cache, resumes on fresh ~1 G packet, and resets retries when stable");
            }
            {   /* #108: a Deck state report read straight from HID gives SDL's units and axes; other reports are refused */
                Uint8 r[64] = {1, 0, 0x09, 64};
                float a[3], g[3];
                r[24] = 0x00; r[25] = 0x40;                /* sAccelX =  16384 = 1 G */
                r[28] = 0x00; r[29] = 0xc0;                /* sAccelZ = -16384 */
                r[32] = 0x00; r[33] = 0x40;                /* sGyroY  =  16384 = 1000 deg/s */
                int ok = deck_report_imu(r, a, g) && fabsf(a[0] - 9.80665f) < 0.01f && fabsf(a[1] + 9.80665f) < 0.01f && a[2] == 0 &&
                         g[0] == 0 && g[1] == 0 && fabsf(g[2] + 17.4533f) < 0.01f;
                r[2] = 0x04;
                check(ok && !deck_report_imu(r, a, g), "Steam Deck HID state report converts to SDL's accel/gyro units and axes; other report types are refused");
            }
            {   /* #160: Steam Controller state reports (both layouts) give the same units and axes; short and other reports are refused */
                Uint8 r[64] = {0x42};
                float a[3], g[3];
                r[34] = 0x00; r[35] = 0x40;                /* sAccelX =  16384 = 1 G */
                r[38] = 0x00; r[39] = 0xc0;                /* sAccelZ = -16384 */
                r[42] = 0x00; r[43] = 0x40;                /* sGyroY  =  16384 = 1000 deg/s */
                int ok = sc_report_imu(r, 46, a, g) && fabsf(a[0] - 9.80665f) < 0.01f && fabsf(a[1] + 9.80665f) < 0.01f && a[2] == 0 &&
                         g[0] == 0 && g[1] == 0 && fabsf(g[2] + 17.4533f) < 0.01f && !sc_report_imu(r, 45, a, g);
                r[0] = 0x47; ok = ok && sc_report_imu(r, 64, a, g);
                r[0] = 0x43;
                check(ok && !sc_report_imu(r, 64, a, g), "Steam Controller HID state report converts to SDL's accel/gyro units and axes; battery and short reports are refused");
            }
            /* #108: stationary resting gyro bias calibration (e.g. Steam Deck raw MEMS gyro with Steam closed):
             * constant resting offset (< GYRO_CAL_MAX_RAD) over GYRO_CAL_WINDOW_MS is learned and cancelled to ~0 while
             * real rotation on top is preserved and intentional fast rotation never corrupts the learned bias. */
            {
                float rest_a[3] = {0, SDL_STANDARD_GRAVITY, 0};
                float bias_g[3] = {0.54f, -0.54f, 0.01f};       /* 30.8 / -31.0 / 0.6 deg/s: the resting rates on a reporter's Deck (#108) */
                lock();
                if (sd) { gyro_cal_reset(sd); sd->gyro_cal_done = 0; memset(sd->gyro_bias, 0, sizeof sd->gyro_bias); }
                unlock();
                for (int k = 0; k < GYRO_CAL_MIN_N; k++) {
                    SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_ACCEL, SDL_GetTicksNS(), rest_a, 3);
                    SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_GYRO, SDL_GetTicksNS(), bias_g, 3);
                }
                settle();
                lock();
                if (sd && sd->gyro_cal_start_ms) sd->gyro_cal_start_ms = GetTickCount64() - (GYRO_CAL_WINDOW_MS + 50);
                unlock();
                SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_ACCEL, SDL_GetTicksNS(), rest_a, 3);
                SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_GYRO, SDL_GetTicksNS(), bias_g, 3);
                settle();
                int cal_ok = 0, turn_ok = 0, fast_safe = 0;
                lock();
                if (sd) {
                    NnPadState ps;
                    memset(&ps, 0, sizeof ps);
                    sensors(sd, &ps);
                    cal_ok = sd->gyro_cal_done && fabsf(ps.gyro[0]) < 0.001f && fabsf(ps.gyro[1]) < 0.001f && fabsf(ps.gyro[2]) < 0.001f;
                }
                unlock();
                float turn_g[3] = {bias_g[0] + 6.2831853f, bias_g[1], bias_g[2]};
                for (int k = 0; k < GYRO_CAL_MIN_N + 2; k++) {
                    SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_ACCEL, SDL_GetTicksNS(), rest_a, 3);
                    SDL_SendJoystickVirtualSensorData(sjs, SDL_SENSOR_GYRO, SDL_GetTicksNS(), turn_g, 3);
                }
                settle();
                lock();
                if (sd) {
                    NnPadState ps;
                    memset(&ps, 0, sizeof ps);
                    sensors(sd, &ps);
                    turn_ok = fabsf(ps.gyro[0] - 1.0f) < 0.01f && fabsf(ps.gyro[1]) < 0.01f && fabsf(ps.gyro[2]) < 0.01f;
                    fast_safe = fabsf(sd->gyro_bias[0] - bias_g[0]) < 0.001f && fabsf(sd->gyro_bias[1] - bias_g[1]) < 0.001f && fabsf(sd->gyro_bias[2] - bias_g[2]) < 0.001f;
                }
                unlock();
                check(cal_ok && turn_ok && fast_safe, "stationary gyro bias calibration cancels resting drift (Steam Deck raw IMU), preserves real turns, and ignores active rotation");
            }
            SDL_CloseJoystick(sjs); SDL_DetachVirtualJoystick(sid); settle();
        }
    }
    h->vibrate(0, 0, 0);

    /* ---- [witchtime] keyboard + mouse on player 1, merged with its pad; bindings from the default file, then rebound */
    {
        int ok = 1;
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6); settle();
        h->kb(1);
        for (int b = 0; b < 16; b++) for (int k = 0; k < 2; k++) {        /* every bound key of every Pro button, one at a time */
            int vk = nnpad_kb_vk(b) >> (8 * k) & 0xff;
            if (!vk) continue;
            h->key(vk, 1); h->state(0, &btn, st, &attr); h->key(vk, 0);
            if ((btn & 0xffff) != 1ull << b) { ok = 0; printf("    %s key %d: got %llx\n", g_kbn[b], k + 1, (unsigned long long)btn); }
        }
        check(ok && nnpad_kb_vk(2) == VK_LBUTTON && (nnpad_kb_vk(0) & 0xff) == VK_RBUTTON && nnpad_kb_vk(9) == VK_SHIFT, "default keys (controllers.ini as written): each bound key / mouse button gives exactly its Pro bit; X = left mouse, A = right mouse, ZR = SHIFT");
        h->key('W', 1); h->state(0, &btn, st, &attr);
        check(st[0] == 0 && st[1] == 32767 && (btn >> 17 & 1), "W: left stick full up (and its stick-as-button bit)");
        h->key('D', 1); h->state(0, &btn, st, &attr);
        check(st[0] == 23170 && st[1] == 23170, "W + D: a diagonal of the length of a straight push (0.707, 0.707)");
        h->key('D', 0); h->key(VK_LCONTROL, 1); h->state(0, &btn, st, &attr);
        check(st[0] == 0 && st[1] == 13106 && !(btn >> 17 & 1), "W + walk (left Ctrl): 0.4 of the travel, no stick-as-button bit");
        h->key(VK_LCONTROL, 0); h->key('W', 0);
        h->state(0, &btn, st, &attr); Sleep(20); h->mouse(6, 0); h->state(0, &btn, st, &attr);
        int rx1 = st[2];
        check(st[2] > 3000 && st[2] < 9000 && st[3] == 0, "mouse 6 counts right in ~20 ms: right stick about 0.25 right (1200 counts/s = full)");
        Sleep(20); h->mouse(0, 6); h->state(0, &btn, st, &attr);
        check(st[3] < -3000 && st[3] > -9000 && st[2] == 0, "mouse down: right stick down");
        Sleep(20); h->state(0, &btn, st, &attr);
        check(st[2] == 0 && st[3] == 0, "mouse still: right stick back in the middle");
        /* pad and keyboard at once: buttons add up, the pad's stick wins while it is off centre */
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, true); h->key('W', 1); h->key(VK_SPACE, 1); settle(); h->state(0, &btn, st, &attr);
        ok = (btn & 0xffff) == 3 && st[1] == 32767;
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 32767); settle(); h->state(0, &btn, st, &attr);
        ok = ok && st[0] == 32767 && st[1] == 0;
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0); settle(); h->state(0, &btn, st, &attr);
        ok = ok && st[0] == 0 && st[1] == 32767;
        check(ok, "pad + keyboard on player 1 together: pad A + Space = A + B; the pad's stick wins while pushed, W again once it is centred");
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, false); h->key('W', 0); h->key(VK_SPACE, 0); settle();
        /* #178: the pad was used last (its A, above): a creeping mouse does not steer, a real move takes the camera back */
        h->state(0, &btn, st, &attr); Sleep(20); h->mouse(0, -3); h->state(0, &btn, st, &attr);
        ok = st[2] == 0 && st[3] == 0;
        Sleep(20); h->mouse(0, -30); h->state(0, &btn, st, &attr);
        ok = ok && st[3] > 8191;
        Sleep(20); h->mouse(0, -3); h->state(0, &btn, st, &attr);
        check(ok && st[3] > 0, "pad used last: a slow mouse (150 counts/s) leaves the right stick centred; a brisk move steers, and then slow moves do too");
        /* rebinding from the file, reloaded while running */
        Sleep(1100);
        write_text(path, "[keyboard]\r\nplayer = none\r\nX = U\r\nZR = MOUSE5, O\r\nWALK = none\r\nmouse_invert_y = on\r\nmouse_sensitivity = 2.0\r\n");
        Sleep(1100); nnpad_poll(1);
        ok = 1;
        h->key('U', 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 2; h->key('U', 0);
        h->key(VK_LBUTTON, 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 0; h->key(VK_LBUTTON, 0);
        h->key(VK_XBUTTON2, 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 9; h->key(VK_XBUTTON2, 0);
        h->key('O', 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 9; h->key('O', 0);
        h->key('W', 1); h->key(VK_LCONTROL, 1); h->state(0, &btn, st, &attr); ok = ok && st[1] == 32767; h->key('W', 0); h->key(VK_LCONTROL, 0);
        check(ok, "rebound in the file while running: X = U (left mouse no longer punches), ZR = MOUSE5 or O, WALK = none");
        h->state(0, &btn, st, &attr); Sleep(20); h->mouse(6, 6); h->state(0, &btn, st, &attr);
        check(st[3] > 0 && st[2] > rx1 * 3 / 2, "mouse_invert_y = on: mouse down = stick up; mouse_sensitivity = 2: about twice the deflection");
        /* issue #58: input = keyboard must still hot-reload controllers.ini, UTF-8 BOM + OEM punctuation + aliases parse cleanly */
        Sleep(1100);
        write_text(path, "\xEF\xBB\xBF[general]\r\ninput = keyboard\r\n[keyboard]\r\nplayer = none\r\nZR = .\r\n");
        Sleep(1100); h->state(0, &btn, st, &attr);
        ok = !nnpad_present(0) && nnpad_kb_vk(9) == 0xBE;
        h->key(0xBE, 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 9; h->key(0xBE, 0);
        Sleep(1100);
        write_text(path, "[general]\r\ninput = keyboard\r\n[keyboard]\r\nplayer = none\r\nZR = G\r\n");
        Sleep(1100); h->state(0, &btn, st, &attr);     /* reloads via nnpad_get -> nnpad_poll(0) even while input = keyboard */
        ok = ok && nnpad_kb_vk(9) == 'G';
        h->key('G', 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 9; h->key('G', 0);
        check(ok && nnpad_key_vk("LEFT_SHIFT") == VK_LSHIFT && nnpad_key_vk("CAPSLOCK") == 0x14 && nnpad_key_vk("RMB") == VK_RBUTTON && nnpad_key_vk("-") == 0xBD && nnpad_key_vk(";") == 0xBA,
              "input = keyboard reloads controllers.ini live; UTF-8 BOM, OEM punctuation ('.', '-', ';') and aliases parse to the right VKs");
        /* issue #97: numpad operators (NUMMINUS/NUMPLUS/...) and PLUS/MINUS/+ parse cleanly; unknown key names keep default instead of unbinding */
        Sleep(1100);
        write_text(path, "[general]\r\ninput = both\r\n[keyboard]\r\nplayer = none\r\nPLUS = PLUS\r\nMINUS = NUMMINUS\r\nX = NOTAKEY\r\nY = NOTAKEY, F\r\nSTICK_L = none\r\n");
        Sleep(1100); nnpad_poll(1);
        ok = nnpad_kb_vk(10) == 0xBB && nnpad_kb_vk(11) == 0x6D && nnpad_kb_vk(2) == VK_LBUTTON && nnpad_kb_vk(3) == 'F' && nnpad_kb_vk(4) == 0;
        h->key(0x6D, 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 11; h->key(0x6D, 0);
        h->key(0xBB, 1); h->state(0, &btn, st, &attr); ok = ok && (btn & 0xffff) == 1ull << 10; h->key(0xBB, 0);
        ok = ok && nnpad_key_vk("+") == 0xBB && nnpad_key_vk("PLUS") == 0xBB && nnpad_key_vk("EQUALS") == 0xBB && nnpad_key_vk("MINUS") == 0xBD &&
             nnpad_key_vk("NUMPLUS") == 0x6B && nnpad_key_vk("NUMADD") == 0x6B && nnpad_key_vk("NUM+") == 0x6B &&
             nnpad_key_vk("NUMMINUS") == 0x6D && nnpad_key_vk("NUMSUB") == 0x6D && nnpad_key_vk("NUM-") == 0x6D &&
             nnpad_key_vk("NUMMUL") == 0x6A && nnpad_key_vk("NUMDIV") == 0x6F && nnpad_key_vk("NUMDOT") == 0x6E &&
             nnpad_key_vk("NUMPAD4") == VK_NUMPAD0 + 4 && nnpad_key_vk("KP_MINUS") == 0x6D && nnpad_key_vk("NUM12") == 0;
        check(ok, "issue #97: NUMMINUS/PLUS/numpad operators parse and fire MINUS/PLUS; unknown key names keep default while 'none' unbinds");
        {   /* partial launcher-written controllers.ini (only [general]) gets [players] and [keyboard] appended */
            char p2[MAX_PATH];
            GetTempPathA(MAX_PATH, p2); strcat(p2, "hl_pad_selftest\\partial.ini");
            write_text(p2, "[general]\r\nbutton_prompts = keyboard\r\n");
            cfg_ensure_keyboard_section(p2);
            size_t n2 = 0; char *t2 = read_file(p2, &n2);
            check(t2 && strstr(t2, "button_prompts = keyboard") && strstr(t2, "[keyboard]") && strstr(t2, "ZR = SHIFT"),
                  "partial controllers.ini (launcher-created [general] only) keeps its setting and gets [keyboard] defaults appended");
            free(t2); DeleteFileA(p2);
        }
        Sleep(1100);
        write_text(path, "[general]\r\ninput = both\r\n[keyboard]\r\nplayer = none\r\n");
        Sleep(1100); nnpad_poll(1);
        h->kb(0);
        h->state(0, &btn, st, &attr);
        check(btn == 0 && st[0] == 0 && st[1] == 0, "keyboard off again: player 1 is the pad alone");
    }

    /* ---- 8 pads, slot assignment */
    {
        int ok = 1;
        for (int i = 1; i < 8; i++) { id[i] = vj_make(i, 0x100 + i, 1, 0); settle(); js[i] = SDL_OpenJoystick(id[i]); }
        for (int i = 0; i < 8; i++) if (h->style(i) != 1) ok = 0;
        check(ok, "8 pads attached one after another: players 1..8 all present");
        ok = 1;
        for (int i = 0; i < 8; i++) {
            vj_clear(js[i], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[i], SDL_GAMEPAD_BUTTON_EAST, true);
            settle();
            for (int p = 0; p < 8; p++) { h->state(p, &btn, st, &attr); if ((btn & 1) != (p == i ? 1u : 0u)) ok = 0; }
            SDL_SetJoystickVirtualButton(js[i], SDL_GAMEPAD_BUTTON_EAST, false);
        }
        check(ok, "pad k (attach order) drives exactly player k, no crosstalk between the 8");
        ok = g_vj[7].pidx == 7;
        check(ok, "player index 7 set on the 8th pad (LED/lightbar slot)");
        SDL_CloseJoystick(js[2]); SDL_DetachVirtualJoystick(id[2]); js[2] = NULL; id[2] = 0; settle();
        check(h->style(2) == 0 && h->style(1) == 1 && h->style(3) == 1, "pad 3 unplugged: only player 3 disappears, the others keep their slots");
        SDL_CloseJoystick(js[5]); SDL_DetachVirtualJoystick(id[5]); settle();
        id[8] = vj_make(8, 0x200, 1, 0); settle(); js[8] = SDL_OpenJoystick(id[8]);
        check(h->style(2) == 1 && h->style(5) == 0, "a NEW pad takes the first free slot (player 3) while player 6 is empty");
        SDL_CloseJoystick(js[8]); SDL_DetachVirtualJoystick(id[8]); settle();
        id[5] = vj_make(5, 0x105, 1, 0); settle(); js[5] = SDL_OpenJoystick(id[5]);
        vj_clear(js[5], SDL_GAMEPAD_BUTTON_COUNT, 6); SDL_SetJoystickVirtualButton(js[5], SDL_GAMEPAD_BUTTON_EAST, true); settle();
        h->state(5, &btn, st, &attr); ok = btn & 1; h->state(2, &btn, st, &attr); ok = ok && !(btn & 1) && h->style(2) == 0;
        SDL_SetJoystickVirtualButton(js[5], SDL_GAMEPAD_BUTTON_EAST, false);
        check(ok, "pad 6 replugged while player 3 is also free: it returns to ITS slot (player 6), not the first free one");
        /* #38: player 1's pad goes away; another connected pad takes player 1 with a new button press, not only a new device */
        vj_clear(js[1], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualButton(js[1], SDL_GAMEPAD_BUTTON_SOUTH, true); settle();      /* held BEFORE player 1 unplugs */
        h->vibrate(1, 0.5f, 0.25f);
        SDL_CloseJoystick(js[0]); SDL_DetachVirtualJoystick(id[0]); settle();
        check(h->style(0) == 0 && h->style(1) == 1, "player 1 unplugged while pad 2 already holds a button: no spurious hijack, player 1 stays empty");
        SDL_SetJoystickVirtualButton(js[1], SDL_GAMEPAD_BUTTON_SOUTH, false); settle();
        check(h->style(0) == 0 && h->style(1) == 1, "player 1 unplugged, nothing pressed: player 1 stays empty, pad 2 stays player 2");
        SDL_SetJoystickVirtualButton(js[1], SDL_GAMEPAD_BUTTON_EAST, true); Sleep(6); nnpad_poll(0); /* non-forced 4 ms poll (not waiting 250 ms hot-plug scan) */
        h->state(0, &btn, st, &attr);
        ok = (btn & 1) && h->style(1) == 0 && g_vj[1].pidx == 0 && g_vj[1].led_b == 255 && g_vj[1].lo == 0 && g_vj[1].hi == 0;
        SDL_SetJoystickVirtualButton(js[1], SDL_GAMEPAD_BUTTON_EAST, false); settle();
        check(ok, "player 1 empty: pad 2 presses A -> becomes player 1 on 4 ms poll (LED/index updated, old rumble stopped, player 2 empty)");
        id[0] = vj_make(0, 0x100, 1, 1); settle(); js[0] = SDL_OpenJoystick(id[0]);
        check(h->style(1) == 1 && h->style(0) == 1, "the old player 1 pad comes back: player 1 is taken, it gets the free player 2");
        SDL_CloseJoystick(js[1]); SDL_DetachVirtualJoystick(id[1]); settle();      /* back to pad 1 = player 1, pad 2 = player 2 for the tests below */
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6); SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, true); settle();
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, false); settle();
        id[1] = vj_make(1, 0x101, 1, 0); settle(); js[1] = SDL_OpenJoystick(id[1]);
        lock(); { Dev *a = dev_of(0), *b = dev_of(1); char ga[40], gb[40];
            SDL_GUIDToString(SDL_GetJoystickGUIDForID(id[0]), ga, sizeof ga); SDL_GUIDToString(SDL_GetJoystickGUIDForID(id[1]), gb, sizeof gb);
            ok = a && b && !_stricmp(a->guid, ga) && !_stricmp(b->guid, gb); } unlock();
        check(ok, "and back: pad 1 presses A while player 1 is empty -> player 1; pad 2 returns as player 2");
        /* #160: the controller applet: the pads that press L + R become players 1.. in that order */
        for (int k = 1; k >= 0; k--) {                       /* pad 2 first, then pad 1 again for the tests below */
            char names[8][64];
            int cancel = k, n0, n1;
            do {
                nnpad_pick(1, NULL);
                SDL_SetJoystickVirtualButton(js[k], SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true); settle();
                n0 = nnpad_pick(2, NULL);
                SDL_SetJoystickVirtualButton(js[k], SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true); settle();
                n1 = nnpad_pick(cancel ? -1 : 0, names);
                vj_clear(js[k], SDL_GAMEPAD_BUTTON_COUNT, 6); settle();
                if (cancel) check(n0 == 0 && n1 == 1 && g_vj[1].pidx == 1, "controller applet: L alone does not join, L + R does; backing out leaves pad 2 as player 2");
            } while (cancel--);
            SDL_SetJoystickVirtualButton(js[k], SDL_GAMEPAD_BUTTON_EAST, true); settle();
            h->state(0, &btn, st, &attr); ok = btn & 1; h->state(1, &btn, st, &attr); ok = ok && !(btn & 1) && h->style(1) == 1 && h->style(7) == 1;
            SDL_SetJoystickVirtualButton(js[k], SDL_GAMEPAD_BUTTON_EAST, false); settle();
            check(ok && n1 == 1 && g_vj[k].pidx == 0 && g_vj[!k].pidx == 1, k ? "controller applet: pad 2 pressed L + R -> player 1, pad 1 moves to player 2, the others keep their slots"
                                                                              : "controller applet: pad 1 pressed L + R -> player 1 again");
        }
    }

    /* ---- remap from the ini, layout labels, hot reload */
    {
        char text[4096], g5[40];
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(id[0]), g5, sizeof g5);
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_SOUTH, true); settle(); h->state(0, &btn, st, &attr);
        int before = btn == 1ull << 1;
        snprintf(text, sizeof text,
                 "[general]\r\nlayout = positional\r\ndeadzone = 0.10\r\n[keyboard]\r\nplayer = none\r\n"
                 "[device %s]\r\nlayout = labels\r\nmap.PLUS = north, button14\r\nmap.MINUS = none\r\nmap.Y = none\r\naxis.RX = leftx\r\ninvert.LY = on\r\nrumble = off\r\n", g5);
        Sleep(1100);
        write_text(path, text);
        Sleep(1100); nnpad_poll(1);
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6); settle(); h->state(0, &btn, st, &attr);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_SOUTH, true); settle(); h->state(0, &btn, st, &attr);
        int ok = btn == 1ull << 0;
        check(ok, "[device] layout = labels read from the ini: the game gets A for the pad's south button");
        {   /* #81: deadzone setting getter/setter applies live, validates range, and updates [general] without clobbering [device] */
            int dz_ok = !strcmp(nnpad_deadzone_setting(), "0.10") && !nnpad_deadzone_set("-0.05") && !nnpad_deadzone_set("0.95") && !nnpad_deadzone_set("abc");
            SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 6553); settle(); h->state(0, &btn, st, &attr);   /* ~0.20 > 0.10 */
            dz_ok = dz_ok && st[2] > 0;                                                                               /* axis.RX = leftx on pad 0 */
            dz_ok = dz_ok && nnpad_deadzone_set("0.25") && !strcmp(nnpad_deadzone_setting(), "0.25");
            settle(); h->state(0, &btn, st, &attr);
            dz_ok = dz_ok && st[2] == 0;                                                                              /* 0.20 < 0.25 -> zeroed live */
            { size_t n = 0; char *t = read_file(g_cfg.path, &n); dz_ok = dz_ok && t && strstr(t, "deadzone = 0.25\r\n"); free(t); }
            dz_ok = dz_ok && nnpad_deadzone_set("0.10") && !strcmp(nnpad_deadzone_setting(), "0.10");
            SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0);
            check(dz_ok, "deadzone setting validates range, writes [general] deadzone, and cancels stick drift live");
        }
        {   /* #89: invert_camera_x / invert_camera_y flip right stick X/Y live, validate values, and write [general] without clobbering [device] */
            int cam_ok = !strcmp(nnpad_invert_camera_x_setting(), "off") && !strcmp(nnpad_invert_camera_y_setting(), "off") &&
                         !nnpad_invert_camera_x_set("maybe") && !nnpad_invert_camera_y_set("") && !nnpad_invert_camera_x_set(NULL);
            vj_clear(js[1], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualAxis(js[1], SDL_GAMEPAD_AXIS_LEFTX, 32767);
            SDL_SetJoystickVirtualAxis(js[1], SDL_GAMEPAD_AXIS_LEFTY, -32768);
            SDL_SetJoystickVirtualAxis(js[1], SDL_GAMEPAD_AXIS_RIGHTX, 32767);
            SDL_SetJoystickVirtualAxis(js[1], SDL_GAMEPAD_AXIS_RIGHTY, -32768); settle(); h->state(1, &btn, st, &attr);
            cam_ok = cam_ok && st[0] > 0 && st[1] > 0 && st[2] > 0 && st[3] > 0;
            cam_ok = cam_ok && nnpad_invert_camera_x_set("on") && !strcmp(nnpad_invert_camera_x_setting(), "on");
            settle(); h->state(1, &btn, st, &attr);
            cam_ok = cam_ok && st[0] > 0 && st[1] > 0 && st[2] < 0 && st[3] > 0;
            cam_ok = cam_ok && nnpad_invert_camera_y_set("on") && !strcmp(nnpad_invert_camera_y_setting(), "on");
            settle(); h->state(1, &btn, st, &attr);
            cam_ok = cam_ok && st[0] > 0 && st[1] > 0 && st[2] < 0 && st[3] < 0;
            { size_t n = 0; char *t = read_file(g_cfg.path, &n); cam_ok = cam_ok && t && strstr(t, "invert_camera_x = on") && strstr(t, "invert_camera_y = on") && strstr(t, "invert.LY = on"); free(t); }
            cam_ok = cam_ok && nnpad_invert_camera_x_set("off") && nnpad_invert_camera_y_set("off");
            settle(); h->state(1, &btn, st, &attr);
            cam_ok = cam_ok && st[2] > 0 && st[3] > 0;
            vj_clear(js[1], SDL_GAMEPAD_BUTTON_COUNT, 6);
            check(cam_ok, "invert_camera_x / invert_camera_y validate values, write [general], and flip right stick X/Y live");
        }
        {   /* [witchtime] issue 338: the F1 panel's Rebind keys page writes [keyboard], and its reset puts the defaults back */
            int kok = nnpad_kb_set(0, KB2('K', VK_RETURN)) && nnpad_kb_vk(0) == KB2('K', VK_RETURN);
            kok = kok && nnpad_mouse_sens_set("1.5") && nnpad_mouse_inv_set("on") && nnpad_mouse_cam_set("off");
            float s = 0; int inv = 0, cam = nnpad_mouse_cfg(&s, &inv);
            kok = kok && !cam && fabsf(s - 1.5f) < 0.01f && inv == 1 && !nnpad_kb_is_default();
            { size_t n = 0; char *t = read_file(g_cfg.path, &n); kok = kok && t && strstr(t, "A = K, ENTER") && strstr(t, "invert.LY = on"); free(t); }
            kok = kok && nnpad_kb_reset() && nnpad_kb_is_default() && nnpad_kb_vk(0) == g_kb_default[0];
            check(kok, "[keyboard] bindings and mouse settings saved to controllers.ini (the [device] lines kept) and reset to defaults");
        }
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6); settle(); h->state(0, &btn, st, &attr);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_SOUTH, true); settle(); h->state(0, &btn, st, &attr);
        check(before && btn == 1ull << 0, "ini edited while running: reloaded within ~1 s; layout=labels turns south (printed A on this pad) into Pro A");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_NORTH, true); settle(); h->state(0, &btn, st, &attr);
        check(btn == 1ull << 10, "remap: north -> Plus (map.PLUS); X no longer gets north");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_BACK, true); settle(); h->state(0, &btn, st, &attr);
        check(btn == 0, "remap: map.MINUS = none removes the button");
        vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 32767); settle(); h->state(0, &btn, st, &attr);
        check(st[2] == 32767, "remap: axis.RX = leftx (left stick x drives the Pro right-stick x)");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTX, 0);
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, -32768); settle(); h->state(0, &btn, st, &attr);
        check(st[1] == -32767, "remap: invert.LY = on flips the up/down axis");
        SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_LEFTY, 0);
        h->vibrate(0, 1.0f, 1.0f);
        check(g_vj[0].lo == 0 && g_vj[0].hi == 0, "rumble = off for this device: nothing reaches the pad");
        /* writer used by --pad-map: write a mapping, reload, effect */
        {
            Dev dd; DevCfg c;
            memset(&dd, 0, sizeof dd); snprintf(dd.guid, sizeof dd.guid, "%s", g5); snprintf(dd.name, sizeof dd.name, "Selftest pad 0");
            cfg_init_dev(&c);
            c.map[3][0] = mk(SK_BTN, SDL_GAMEPAD_BUTTON_EAST, 0); c.map[3][1] = mk(SK_AXP, 3, 1); c.nmap[3] = 2; c.nmap[0] = 0;      /* Y <- east, axis3+ */
            c.axis[0] = mk(SK_AXF, SDL_GAMEPAD_AXIS_RIGHTX, 0); c.has_axis[0] = 1; c.inv[0] = 1;
            Sleep(1100);
            write_device(&dd, &c);
            Sleep(1100); nnpad_poll(1);
            vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, true);
            SDL_SetJoystickVirtualAxis(js[0], SDL_GAMEPAD_AXIS_RIGHTX, 32767); settle(); h->state(0, &btn, st, &attr);
            check((btn & 0xffff) == (1ull << 3) && st[0] == -32767, "--pad-map writer round trip: [device] section written, reloaded; map.Y = east, axis.LX = rightx inverted");
        }
        /* source detection used by --pad-map */
        {
            char names[8][24]; int n;
            vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_WEST, true); settle();
            lock(); n = active_sources(dev_of(0), names, 8); unlock();
            check(n == 1 && !strcmp(names[0], "west"), "--pad-map / --pad-test source detection names the pressed button (west)");
            vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
        }
        /* [players]: a GUID pins the device to a slot, none removes a slot */
        {
            char g3[40];
            SDL_GUIDToString(SDL_GetJoystickGUIDForID(id[3]), g3, sizeof g3);
            snprintf(text, sizeof text, "[keyboard]\r\nplayer = none\r\n[players]\r\nplayer1 = %s\r\nplayer2 = none\r\n", g3);
            Sleep(1100); write_text(path, text); Sleep(1100); nnpad_poll(1);
            vj_clear(js[3], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[3], SDL_GAMEPAD_BUTTON_EAST, true); settle(); h->state(0, &btn, st, &attr);
            check((btn & 1) == 1 && h->style(1) == 0, "[players]: player1 = <GUID of pad 4> puts that pad on player 1; player2 = none leaves slot 2 empty");
            SDL_SetJoystickVirtualButton(js[3], SDL_GAMEPAD_BUTTON_EAST, false);
            /* #38: pinned player 1 or player1 = none must NOT hand over player 1 to another pad */
            SDL_CloseJoystick(js[3]); SDL_DetachVirtualJoystick(id[3]); settle();
            vj_clear(js[0], SDL_GAMEPAD_BUTTON_COUNT, 6);
            SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, true); settle();
            int pinned_ok = h->style(0) == 0;
            SDL_SetJoystickVirtualButton(js[0], SDL_GAMEPAD_BUTTON_EAST, false); settle();
            id[3] = vj_make(3, 0x103, 1, 0); settle(); js[3] = SDL_OpenJoystick(id[3]);
            check(pinned_ok && h->style(0) == 1, "[players] player1 = <GUID>: unplugging pinned pad does NOT hand player 1 to another pad; replugging restores it");
        }
    }

    /* ---- a joystick SDL has no mapping for */
    {
        SDL_JoystickID fill = vj_make(12, 0x600, 1, 0), rid;
        SDL_Joystick *rj, *fj;
        int p = -1, raw_has = 0;
        Sleep(1100); write_text(path, "[keyboard]\r\nplayer = none\r\n"); Sleep(1100); nnpad_poll(1);       /* back to the default player assignment */
        settle();
        fj = SDL_OpenJoystick(fill);                         /* fills the last free slot: 8 pads */
        rid = vj_make(10, 0x400, 0, 0);
        rj = SDL_OpenJoystick(rid);
        for (int a = 0; a < 6; a++) SDL_SetJoystickVirtualAxis(rj, a, -32768);      /* [witchtime] axes resting at one end, as a mouse receiver's */
        settle();
        check(rid != 0 && !SDL_IsGamepad(rid), "a virtual joystick of unknown type has NO gamepad mapping");
        for (int i = 0; i < 8; i++) { lock(); Dev *d = dev_of(i); if (d && !d->gp) raw_has = 1; unlock(); }
        check(raw_has == 0, "8 slots full: a 9th device gets no slot and does not disturb the others");
        SDL_CloseJoystick(js[7]); SDL_DetachVirtualJoystick(id[7]); js[7] = NULL; id[7] = 0; settle();
        for (int i = 0; i < 8; i++) { lock(); Dev *d = dev_of(i); int raw = d && !d->gp; unlock(); if (raw) p = i; }
        check(p >= 0, "the unmapped joystick is opened as a plain joystick and gets the free slot");
        if (p >= 0) {
            h->state((uint32_t)p, &btn, st, &attr);
            check(st[0] == 0 && st[1] == 0 && st[2] == 0 && st[3] == 0, "unmapped joystick with every axis resting at -32768 (a mouse receiver): both sticks read centred");
            for (int a = 0; a < 6; a++) SDL_SetJoystickVirtualAxis(rj, a, 0);
            settle(); h->state((uint32_t)p, &btn, st, &attr);
            SDL_SetJoystickVirtualButton(rj, 1, true); settle(); h->state((uint32_t)p, &btn, st, &attr);
            int a = btn == 1ull << 0;
            SDL_SetJoystickVirtualButton(rj, 1, false); SDL_SetJoystickVirtualButton(rj, 0, true); settle(); h->state((uint32_t)p, &btn, st, &attr);
            int b = btn == 1ull << 1;
            SDL_SetJoystickVirtualButton(rj, 0, false); SDL_SetJoystickVirtualHat(rj, 0, SDL_HAT_UP); settle(); h->state((uint32_t)p, &btn, st, &attr);
            int u = btn == 1ull << 13;
            SDL_SetJoystickVirtualHat(rj, 0, SDL_HAT_CENTERED); SDL_SetJoystickVirtualAxis(rj, 0, 32767); settle(); h->state((uint32_t)p, &btn, st, &attr); int sx = st[0]; SDL_SetJoystickVirtualAxis(rj, 0, 0); SDL_SetJoystickVirtualAxis(rj, 1, -32768); settle(); h->state((uint32_t)p, &btn, st, &attr);
            int s = sx == 32767 && st[0] == 0 && st[1] == 32767;
            if (!(a && b && u && s)) printf("    a=%d b=%d u=%d s=%d btn=%llx stick %d %d\n", a, b, u, s, (unsigned long long)btn, st[0], st[1]);
            check(a && b && u && s, "fallback default for an unmapped joystick: button1 = A, button0 = B, hat up = d-pad up, axes 0/1 = left stick (y inverted)");
            SDL_SetJoystickVirtualAxis(rj, 0, 0); SDL_SetJoystickVirtualAxis(rj, 1, 0);
        }
        SDL_CloseJoystick(rj); SDL_DetachVirtualJoystick(rid);
    }

    /* ---- clean up */
    for (int i = 0; i < 8; i++) { if (id[i] && js[i]) { SDL_CloseJoystick(js[i]); SDL_DetachVirtualJoystick(id[i]); } }
    settle();
    check(h->style(0) == 0 && h->style(7) == 0, "all pads detached: no player present");
    h->test_mode(0);
    printf("pad self-test: %d passed, %d failed\n", g_t_pass, g_t_fail);
    printf("PAD SELFTEST %s (%d/%d)\n", g_t_fail ? "FAILED" : "PASSED", g_t_pass, g_t_pass + g_t_fail);
    return g_t_fail;
}
