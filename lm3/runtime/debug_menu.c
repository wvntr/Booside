/* Luigi's Mansion 3 debug menu (LM3_DEBUG=1)
 *
 * What the retail game still has (main 79e5950f, offsets from its base):
 *   - DebugLevelMenu (object at +0x1c74780, made by the flow script's StartupLevelMenuState): a list of folders and of the
 *     272 levels of the table at +0x19c7638 (0x88 bytes each: story checkpoints, rooms, unit-test levels), drawn in
 *     LevelMenuState by the job "DebugLevelMenu::Render". It moves with the pad, A enters a folder or starts a level, B
 *     goes up. Its boxes and icons are drawn; the call that drew the names was compiled out.
 *   - The game starts in that menu instead of the title when the byte at +0x1c70608 is set; the game sets it from
 *     user/UseTestLevels of ini/special_build.ini, a file the retail RomFS does not have.
 * So here: the byte is set at start, and the names of the menu the game shows are drawn over it (pcmenu.c
 * pcmenu_debug_list), read from the game's own menu each frame. In a level, F2 (or Minus + L + R) opens a panel of this
 * file's own: back to the level menu, and the game's spawners near Luigi (see panel).
 *
 * LM3_DEBUG_CMD=<file>: commands for scripted tests and for looking at the game, one a line, run on the game's main
 * thread at its pad read and then the file is emptied; answers go to the log as "lm3dbg:" lines.
 *   levels                    the 272 levels: index, name, title
 *   level <index>             start it (from a level: back to the level menu first)
 *   states | goto <state>     the game's state stack; ask for a state by name (STATES)
 *   ents <component>          the objects that have a component (cogSpawner, cogLuigi, cogGhost, ...)
 *   obj <index> | spawn <index>   an object's name hash, zone, position and components; make its cogSpawner spawn
 *   peek <address> [quads] | call <address> [x0 .. x7]   guest memory, and a guest function (hex) */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "runtime.h"
#include "gfx_options.h"
#include "hostrt.h"

int cxxrt_readable(uint64_t p, size_t n);                  /* nncxxrt.c */
void pcmenu_debug_list(const char *title, const char *const *rows, int n, int sel, const char *foot);      /* pcmenu.c */

#define G(off) (GUEST_BASE + (uint64_t)(off))
#define MENU G(0x1c74780)              /* DebugLevelMenu *: +8 chosen row, +0x18 the menu shown */
#define GSM G(0x1cea920)               /* GameStateManager *: u32 count, +8 the stack of states */
#define LEVELS G(0x19c7638)            /* 272 x 0x88 */
#define NLEVELS 272
#define PROVIDER G(0x1c705f8)          /* the level menu's side of the game: vtable +0x38 choose(index), +0x40 start */
static const struct { const char *name; uint32_t off; } STATES[] = {      /* State *: +0x30 name, +0x38 id (the request heap's order) */
    {"ExitAppState", 0x1c68be8}, {"ShutdownGameplayState", 0x1c68c40}, {"RestartGameplayState", 0x1c68c98}, {"LoadProfileState", 0x1c68cf0},
    {"ReloadCheckpointState", 0x1c68d48}, {"RestartIntoLevelMenuState", 0x1c68da0}, {"RestartIntoStartScreenState", 0x1c68df8},
    {"PausedState", 0x1c68ec0}, {"StartupLevelMenuState", 0x1c690c8}, {"LevelMenuState", 0x1c69120}, {"ShutdownLevelMenuState", 0x1c69178},
    {"StartupGameplayState", 0x1c69228}, {"GameplayState", 0x1c69280},
};

/* the game's own objects are read as they are (a null pointer reads as 0); only `peek`, which is given any address, asks
 * first whether it can be read (cxxrt_readable costs too much for every frame) */
static uint64_t r64(uint64_t a) { return a ? *(uint64_t *)(uintptr_t)a : 0; }
static uint32_t r32(uint64_t a) { return a ? *(uint32_t *)(uintptr_t)a : 0; }
static const char *rstr(uint64_t a) { return a ? (const char *)(uintptr_t)a : "?"; }
/* a guest function on the game's own thread, from inside an import: the caller's registers come back but x0 */
static uint64_t gcall(Ctx *c, uint64_t fn, const uint64_t *a, int n) {
    Ctx keep = *c;
    for (int i = 0; i < n && i < 8; i++) c->x[i] = a[i];
    call_guest(c, fn);
    uint64_t r = c->x[0];
    *c = keep;
    return r;
}
static uint64_t top_state(void) { uint64_t m = r64(GSM); uint32_t n = r32(m); return n ? r64(r64(m + 8) + (n - 1) * 8ull) : 0; }

/* the game's own way to change state (as the level menu's "start", +0x7ef60): {1, state, 0} into the top state's heap of
 * requests (+8: 0x18 bytes each, +0x14 their count), ordered by the state's id; the GameStateManager job takes them */
static void request_state(uint64_t st) {
    uint64_t top = top_state(), q = r64(top + 8);
    uint32_t n = r32(top + 0x14);
    if (!top || !q || !st || n >= 30) { return; }
    struct Req { uint32_t cmd, pad; uint64_t st, arg; } *h = (struct Req *)(uintptr_t)q, v = {1, 0, st, 0};
    uint32_t i = n;
    h[i] = v;
    while (i) {
        uint32_t p = (i - 1) / 2;
        if (r32(h[p].st + 0x38) > r32(h[i].st + 0x38)) break;
        struct Req t = h[p]; h[p] = h[i]; h[i] = t; i = p;
    }
    *(uint32_t *)(uintptr_t)(top + 0x14) = n + 1;
}

/* ---- the names of the game's level menu ---- */
static uint64_t list_next(uint64_t tail, uint64_t node) { return !tail ? 0 : !node ? r64(tail) : node == tail ? 0 : r64(node); }      /* a ring with a tail pointer */
static int level_menu_names(void) {
    static char text[400][72];
    static const char *row[400];
    uint64_t dm = r64(MENU), m = dm && top_state() == r64(G(0x1c69120)) ? r64(dm + 0x18) : 0;
    if (!m) return 0;
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {                 /* the folders (+0x10), then the levels (+0x28) */
        uint64_t tail = r64(m + (pass ? 0x28 : 0x10));
        for (uint64_t e = list_next(tail, 0); e && n < 400; e = list_next(tail, e))
            snprintf(text[n], sizeof text[n], pass ? "%s" : "[%s]", rstr(r64(r64(e + 0x10)))), row[n] = text[n], n++;
    }
    pcmenu_debug_list(rstr(r64(m)), row, n, (int)r32(dm + 8), r64(m + 0x40) ? "A: open / start    B: back" : "A: open / start");
    return 1;
}

/* ---- the game's objects ----
 * The table at +0x18868e0: 0x20000 object pointers by the low 17 bits of a handle (its generations, u16 each, at
 * +0xffff8 of the table; a handle = generation << 17 | index). An object's type (+0x20) has an open hash of its
 * components: +0x30 the slot count, +0x20 the name hashes (h * 33 + c from 0xffffffff), +0x28 6 bytes a slot whose first
 * u16 is the component's offset in the object. A component: its vtable, and at +8 (u16) its offset back to the object;
 * the object's matrix (+0x58): three axes and the position, a vec4 each. */
#define OBJECTS G(0x18868e0)
static uint32_t hash33(const char *s) { uint32_t h = ~0u; while (*s) h = h * 33 + (uint8_t)*s++; return h; }
static uint64_t object_at(uint32_t i) {                    /* a live object: a pointer (a free slot holds a small number), whose own handle (+0x34) is this slot's */
    uint64_t o = i < 0x20000 ? r64(OBJECTS + i * 8ull) : 0;
    uint32_t gen = *(uint16_t *)(uintptr_t)(OBJECTS + 0xffff8 + (i & 0x1ffff) * 2ull);
    return o >> 32 && !(o & 7) && gen && r32(o + 0x34) == (gen << 17 | i) ? o : 0;
}
static uint64_t component(uint64_t obj, uint32_t hash) {
    uint64_t ti = r64(obj + 0x20), hs = r64(ti + 0x20), es = r64(ti + 0x28);
    uint32_t n = r32(ti + 0x30);
    for (uint32_t i = 0; hs && es && i < n && i < 4096; i++)
        if (r32(hs + i * 4ull) == hash && !*(uint16_t *)(uintptr_t)(es + i * 6ull + 2)) return obj + *(uint16_t *)(uintptr_t)(es + i * 6ull);
    return 0;
}

static void describe(uint32_t i) {
    uint64_t o = object_at(i);
    if (!o) { return; }
    uint64_t ti = r64(o + 0x20), hs = r64(ti + 0x20), m = r64(o + 0x58);
    for (uint32_t k = 0; hs && k < r32(ti + 0x30) && k < 4096; k++) if (r32(hs + k * 4ull)) {}
}

/* the `level` command's level, once the game is in its level menu: as the menu's A on it (choose, then start) */
static int g_level = -1;
static void level_start(Ctx *c) {
    if (g_level < 0 || g_level >= NLEVELS || !r64(MENU) || top_state() != r64(G(0x1c69120))) return;
    uint64_t vt = r64(PROVIDER), a[2] = {PROVIDER, (uint64_t)g_level};
    g_level = -1;
    gcall(c, r64(vt + 0x38), a, 2);
    gcall(c, r64(vt + 0x40), a, 1);
}

/* ---- commands ---- */
static void run(Ctx *c, char *line) {
    char cmd[32] = "", arg[96] = "";
    unsigned long long v[9] = {0};
    int n = sscanf(line, "%31s %95[^\n]", cmd, arg);
    if (n < 1 || cmd[0] == '#') return;
    if (!strcmp(cmd, "states")) {
        uint64_t m = r64(GSM);
        for (uint32_t i = 0; i < r32(m); i++) { uint64_t s = r64(r64(m + 8) + i * 8ull); }
    } else if (!strcmp(cmd, "goto")) {
        for (size_t i = 0; i < sizeof STATES / sizeof STATES[0]; i++) if (!strcmp(arg, STATES[i].name)) { request_state(r64(G(STATES[i].off))); return; }
    } else if (!strcmp(cmd, "levels")) {
        for (int i = 0; i < NLEVELS; i++) {
            uint64_t e = LEVELS + i * 0x88ull, vt = r64(e);
        }
    } else if (!strcmp(cmd, "level")) {                    /* started from the level menu (level_start), the game's only way: from a level, by way of the menu */
        g_level = atoi(arg);
        if (top_state() != r64(G(0x1c69120))) request_state(r64(G(0x1c68da0)));     /* RestartIntoLevelMenuState */
    } else if (!strcmp(cmd, "ents")) {                     /* ents <component name>: the objects that have it */
        uint32_t h = hash33(arg);
        for (uint32_t i = 0; i < 0x20000; i++) {
            uint64_t o = object_at(i);
            if (!o) continue;
            uint64_t cp = component(o, h), m = r64(o + 0x58);
            if (!cp) continue;
            if (h == hash33("cogSpawner")) {}
        }
    } else if (!strcmp(cmd, "spawn")) {                    /* spawn <object index, hex>: that object's cogSpawner spawns (cogSpawner::Spawn, +0x2e4980) */
        uint64_t o = object_at((uint32_t)strtoul(arg, NULL, 16)), a[1] = {o ? component(o, hash33("cogSpawner")) : 0};
        if (!a[0]) { return; }
        describe((uint32_t)gcall(c, G(0x2e4980), a, 1) & 0x1ffff);
    } else if (!strcmp(cmd, "obj")) {                      /* obj <object index, hex>: its name, place and components */
        describe((uint32_t)strtoul(arg, NULL, 16));
    } else if (!strcmp(cmd, "peek")) {
        int k = sscanf(arg, "%llx %llu", &v[0], &v[1]);
        for (unsigned long long i = 0; k >= 1 && i < (k > 1 ? v[1] : 8); i++) {
            uint64_t a = v[0] + i * 8, q = cxxrt_readable(a, 8) ? r64(a) : 0;
            const char *s = cxxrt_readable(q, 64) ? rstr(q) : "";
        }
    } else if (!strcmp(cmd, "call")) {
        int k = sscanf(arg, "%llx %llx %llx %llx %llx %llx %llx %llx %llx", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8]);
        if (k < 1) return;
        uint64_t a[8]; for (int i = 0; i < 8; i++) a[i] = v[i + 1];
    }
}
static void commands(Ctx *c) {
    static const char *path; static int looked;
    if (!looked) { looked = 1; path = getenv("LM3_DEBUG_CMD"); }
    FILE *f = path ? fopen(path, "r") : NULL;
    if (!f) return;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    if (!n) return;
    buf[n] = 0;
    if ((f = fopen(path, "w"))) fclose(f);                 /* taken */
    for (char *l = strtok(buf, "\n"); l; l = strtok(NULL, "\n")) { char one[256]; snprintf(one, sizeof one, "%s\n", l); run(c, one); }
    fflush(stdout);
}

/* ---- the panel in a level: F2, or Minus + L + R ----
 * The game's own spawners (cogSpawner, 1000 and more in the hotel) that name what they spawn, nearest to Luigi first: A
 * makes one spawn where it stands (cogSpawner::Spawn, +0x2e4980: the room's ghosts, nests, props), as the room's script
 * would. What a spawner makes has no name in the game, only a hash; the row says what came out once it has spawned.
 * While the panel is open the game reads an idle pad. */
enum { PA = 1 << 0, PB = 1 << 1, PL = 1 << 6, PR = 1 << 7, PMINUS = 1 << 11, PUP = 1 << 13, PDOWN = 1 << 15, SPAWNERS = 16 };
int nnhid_menu_key(int vk);                                /* nnhid.c */
static struct { int open, sel, n; struct { uint32_t obj, makes; float dist; const char *got; } sp[SPAWNERS]; } g_panel;
static void panel_fill(void) {
    uint32_t luigi = hash33("cogLuigi"), spawner = hash33("cogSpawner");
    const float *at = NULL;
    g_panel.n = 0;
    for (uint32_t i = 0; i < 0x20000 && !at; i++) { uint64_t o = object_at(i);      /* the first cogLuigi is Luigi (Gooigi's object comes later) */ if (o && component(o, luigi) && r64(o + 0x58)) at = (const float *)(uintptr_t)(r64(o + 0x58) + 0x30); }
    for (uint32_t i = 0; at && i < 0x20000; i++) {
        uint64_t o = object_at(i), cp = o ? component(o, spawner) : 0, m = o ? r64(o + 0x58) : 0;
        uint32_t makes = cp ? r32(cp + 0x10) != ~0u ? r32(cp + 0x10) : r32(cp + 0x14) : ~0u;
        if (makes == ~0u || !m) continue;
        const float *p = (const float *)(uintptr_t)(m + 0x30);
        float d = sqrtf((p[0] - at[0]) * (p[0] - at[0]) + (p[1] - at[1]) * (p[1] - at[1]) + (p[2] - at[2]) * (p[2] - at[2]));
        int k = g_panel.n;                                 /* the nearest SPAWNERS, in order */
        if (k == SPAWNERS) { if (d >= g_panel.sp[k - 1].dist) continue; k--; } else g_panel.n++;
        for (; k > 0 && g_panel.sp[k - 1].dist > d; k--) g_panel.sp[k] = g_panel.sp[k - 1];
        g_panel.sp[k].obj = i; g_panel.sp[k].makes = makes; g_panel.sp[k].dist = d; g_panel.sp[k].got = "";
    }
}
static void panel_show(void) {
    static char text[SPAWNERS + 1][72];
    const char *row[SPAWNERS + 1];
    snprintf(text[0], sizeof text[0], "Back to the level menu");
    for (int i = 0; i < g_panel.n; i++) snprintf(text[i + 1], sizeof text[i + 1], "%5.1f m   spawner %05x   makes %08x  %s", g_panel.sp[i].dist, g_panel.sp[i].obj, g_panel.sp[i].makes, g_panel.sp[i].got);
    for (int i = 0; i <= g_panel.n; i++) row[i] = text[i];
    pcmenu_debug_list("Debug: spawners near Luigi", row, g_panel.n + 1, g_panel.sel, "A: spawn    B / F2: close");
}
/* 1 = the game gets an idle pad */
static int panel(Ctx *c, uint64_t pad) {
    static uint64_t was = ~0ull;
    static int key_was = 1;
    int key = nnhid_menu_key(VK_F1 + 1), combo = (pad & (PMINUS | PL | PR)) == (PMINUS | PL | PR), in_level = top_state() == r64(G(0x1c69280));
    uint64_t hit = pad & ~was;
    int toggle = (key && !key_was) || (combo && (hit & (PMINUS | PL | PR)));
    was = pad; key_was = key;
    if (!g_panel.open) {
        if (!toggle || !in_level) return 0;
        g_panel.open = 1; g_panel.sel = 0;
        panel_fill(); panel_show();
        return 1;
    }
    if (toggle || (hit & PB) || !in_level) { g_panel.open = 0; pcmenu_debug_list("", NULL, -1, 0, NULL); return 1; }
    if (hit & PUP) g_panel.sel = (g_panel.sel + g_panel.n) % (g_panel.n + 1);
    if (hit & PDOWN) g_panel.sel = (g_panel.sel + 1) % (g_panel.n + 1);
    if ((hit & PA) && !g_panel.sel) { g_panel.open = 0; pcmenu_debug_list("", NULL, -1, 0, NULL); request_state(r64(G(0x1c68da0))); return 1; }      /* RestartIntoLevelMenuState */
    if (hit & PA) {
        uint64_t o = object_at(g_panel.sp[g_panel.sel - 1].obj), a[1] = {o ? component(o, hash33("cogSpawner")) : 0};
        uint64_t made = a[0] ? object_at((uint32_t)gcall(c, G(0x2e4980), a, 1) & 0x1ffff) : 0;
        g_panel.sp[g_panel.sel - 1].got = !made ? "(nothing)" : component(made, hash33("cogBoo")) ? "-> a Boo" : component(made, hash33("cogGhost")) ? "-> a ghost" : component(made, hash33("cogNest")) ? "-> a nest" : "-> an object";
    }
    panel_show();
    return 1;
}

/* ---- hooks (lm3_imports.c) ---- */
int lm3_debug_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("LM3_DEBUG"); on = e && atoi(e); } return on; }
/* before the game starts: it comes up in its level menu, not the title */
void lm3_debug_boot(void) {
    if (!lm3_debug_on()) return;
    if (hash33("cogSpawner") != 0x9cacf4d8u) { printf("lm3dbg: self-check failed: the name hash is not the game's\n"); abort(); }      /* the constant main compares with (+0x1eafe8) */
    *(uint8_t *)(uintptr_t)G(0x1c70608) = 1;
}
#define NOZZLE_HEIGHT 0.64f
#define NOZZLE_SIDE 0.23f
#define BODY_SIZE 1.1f
#define TOO_CLOSE 0.6f
#define MAX_REACH 4.0f
#define MAX_PITCH 0.87f
#define ITEM_SNAP 0.11f
#define ITEM_STICKY 0.6f
#define ITEM_REACH 6.0f
#define ITEM_DEPTH 0.25f
#define ITEM_LIST 12.0f
#define ROW_STEP (2.0f / 90)
#define SAME_OBJECT 0.5f
#define DEPTH_SMOOTH_MS 70.0f
#define CROSSHAIR_SIZE 0.28f
#define KEEP_AIMING_MS 400
#define BUTTON_A (1u << 0)
#define BUTTON_X (1u << 2)
#define FULL_CHARGE 0.35f
#define FLASH_MS 350.0f
#define AIM_BUTTONS (BUTTON_A | BUTTON_X | 1u << 3 | 1u << 6 | 1u << 7 | 1u << 8 | 1u << 9)

typedef struct { float m[64]; } GameCam;
__declspec(dllimport) extern GameCam game_cam_ring[16];
__declspec(dllimport) extern volatile uint64_t game_cam_seq;
__declspec(dllimport) extern struct { uint64_t character; uint16_t heading, pitch; volatile uint8_t aiming, keyboard, running, snappy; volatile uint32_t frames_played; } game_aim;
__declspec(dllimport) extern volatile float game_speed;
int display_cursor_ndc(float *x, float *y);
void display_crosshair(float size, int on_item, float open, float fill, float flash, float rainbow);
int nvn_vk_cursor_row(int *at), nvn_vk_row_depth(int row, int i, float *d);
int nnhid_pad_in_use(void), nnhid_run_held(void);

static int g_near_something;
static int g_using;
static int g_busy;
static int g_in_control;
static int g_locked;
static float g_position[3];

static int in_gameplay(void) { return top_state() == r64(G(0x1c69280)); }
static const float *position_of(uint64_t object) {
    uint64_t m = object ? r64(object + 0x58) : 0;
    return m ? (const float *)(uintptr_t)(m + 0x30) : NULL;
}

int lm3_can_use(void) { return g_near_something && !g_busy && !g_locked; }
int lm3_in_cutscene(void) { uint64_t s = top_state(); return s && !strcmp(rstr(r64(s + 0x30)), "NISState"); }
int lm3_in_control(void) {
    static uint32_t frames;
    static ULONGLONG last_played;
    if (game_aim.frames_played != frames) { frames = game_aim.frames_played; last_played = GetTickCount64(); }
    return in_gameplay() && GetTickCount64() - last_played < 200 && !g_busy && !g_locked;
}

#define DOOR_SPEED 1.3f
#define MENU_SPEED 1.8f
#define DOOR_DISTANCE 2.0f
static int is_plain_door_near(void) {
    float nearest = DOOR_DISTANCE * DOOR_DISTANCE;
    int plain = 0;
    for (uint32_t i = 0; i < 0x20000; i++) {
        uint64_t o = object_at(i);
        const float *p = o && component(o, 0xe2df542cu) ? position_of(o) : NULL;
        if (!p) continue;
        const float x = p[0] - g_position[0], y = p[1] - g_position[1], z = p[2] - g_position[2], d = x * x + y * y + z * z;
        if (d < nearest) { nearest = d; plain = component(o, hash33("cogSpawner")) != 0; }
    }
    return plain;
}
void lm3_update_speed(void) {
    static int was_using, opening_door;
    if (g_using && !was_using) opening_door = is_plain_door_near();
    was_using = g_using;
    const int paused = top_state() == r64(G(0x1c68ec0));
    const GfxOptions *o = gfx_options();
    game_speed = g_using && opening_door && o->fast_doors && !lm3_in_cutscene() ? DOOR_SPEED : paused && o->fast_menus ? MENU_SPEED : 1.0f;
}

static float raw_depth_at(const float *proj, int row, int i) {
    float d;
    return nvn_vk_row_depth(row, i, &d) ? proj[11] / (proj[10] + d) : 0.0f;
}
static float depth_at(const float *cam, const float *pos, float cursor_y, int row, int i, int n) {
    const float *proj = cam + 16, *inv = cam + 48, t = raw_depth_at(proj, row, i);
    const float ex = ((float)i / (float)(n - 1) * 2.0f - 1.0f) / proj[0], ey = (cursor_y + (float)row * ROW_STEP) / proj[5];
    const float x = inv[3] - pos[0] + t * (inv[0] * ex + inv[1] * ey - inv[2]), y = inv[7] - pos[1] + t * (inv[4] * ex + inv[5] * ey - inv[6]);
    return t > 0.0f && x * x + y * y >= BODY_SIZE * BODY_SIZE ? t : 0.0f;
}
static float depth_under_cursor(const float *cam, const float *pos, float cursor_y) {
    const float *proj = cam + 16;
    int at, n = nvn_vk_cursor_row(&at), found[2];
    if (!n) return 0.0f;
    if (depth_at(cam, pos, cursor_y, 0, at, n) > 0.0f) {
        const float column = ROW_STEP * proj[0] / proj[5] * (float)(n - 1) / 2.0f;
        float t[81], front = 1e9f, sum = 0.0f;
        int k = 0, used = 0;
        for (int row = -4; row <= 4; row++) for (int col = -4; col <= 4; col++) {
            if (row * row + col * col > 17) continue;
            float d = depth_at(cam, pos, cursor_y, row, at + (int)lroundf((float)col * column), n);
            if (d > 0.0f) { t[k++] = d; front = fminf(front, d); }
        }
        while (k--) if (t[k] < front + SAME_OBJECT) { sum += t[k]; used++; }
        return sum / (float)used;
    }
    float side[2];
    for (int s = 0; s < 2; s++) {
        found[s] = -1;
        for (int i = at; i >= 0 && i < n; i += s ? 4 : -4) {
            side[s] = depth_at(cam, pos, cursor_y, 0, i, n);
            if (side[s] > 0.0f) { found[s] = i; break; }
        }
    }
    if (found[0] < 0 && found[1] < 0) return 0.0f;
    if (found[0] < 0) return side[1];
    if (found[1] < 0 || found[0] == found[1]) return side[0];
    const float a = 1.0f / side[0], b = 1.0f / side[1];
    return 1.0f / (a + (b - a) * (float)(at - found[0]) / (float)(found[1] - found[0]));
}

static int is_within(uint64_t object, const float *pos, float reach) {
    const float *p = position_of(object);
    if (!p) return 0;
    const float x = p[0] - pos[0], y = p[1] - pos[1], z = p[2] - pos[2];
    return x * x + y * y + z * z < reach * reach;
}
static int is_on_screen(const float *proj, float sx, float sy, float distance, float cursor_y) {
    int at, n = nvn_vk_cursor_row(&at), row = (int)lroundf((sy - cursor_y) / ROW_STEP), i = (int)((sx + 1.0f) / 2.0f * (float)(n - 1));
    const int column = (int)(ROW_STEP * proj[0] / proj[5] * (float)n / 2.0f);
    row = row < -3 ? -3 : row > 3 ? 3 : row;
    for (int r = -1; n && r <= 1; r++) for (int c = -1; c <= 1; c++) {
        const float t = raw_depth_at(proj, row + r, i + c * column);
        if (t > 0.0f && fabsf(t - distance) < ITEM_DEPTH) return 1;
    }
    return !n;
}

static const float *item_near_cursor(const float *cam, const float *pos, float cursor_x, float cursor_y) {
    static uint32_t ids[256], at, hash, last;
    static int n;
    if (!hash) hash = hash33("cogCollectable");
    if (!at) {
        int kept = 0;
        for (int i = 0; i < n; i++) { uint64_t o = object_at(ids[i]); if (o && component(o, hash) && is_within(o, pos, ITEM_LIST)) ids[kept++] = ids[i]; }
        n = kept;
    }
    for (uint32_t end = at + 0x2000; at < end && n < 256; at++) {
        uint64_t o = object_at(at);
        int known = 0;
        if (!o || !component(o, hash) || !is_within(o, pos, ITEM_LIST)) continue;
        for (int i = 0; i < n; i++) known |= ids[i] == at;
        if (!known) ids[n++] = at;
    }
    if (at >= 0x20000 || n == 256) at = 0;

    const float *best = NULL, *view = cam, *proj = cam + 16;
    float nearest = ITEM_SNAP;
    uint32_t found = 0;
    for (int i = 0; i < n; i++) {
        uint64_t o = object_at(ids[i]);
        const float *p = o && component(o, hash) ? position_of(o) : NULL;
        if (!p || (!p[0] && !p[1]) || *(const uint8_t *)(uintptr_t)(r64(o + 0x58) + 0xdc)) continue;
        float x = p[0] - pos[0], y = p[1] - pos[1], z = p[2] - pos[2], e[3];
        if (x * x + y * y + z * z > ITEM_REACH * ITEM_REACH) continue;
        for (int r = 0; r < 3; r++) e[r] = view[r * 4] * p[0] + view[r * 4 + 1] * p[1] + view[r * 4 + 2] * p[2] + view[r * 4 + 3];
        if (e[2] > -0.1f) continue;
        const float at_x = proj[0] * e[0] / -e[2], at_y = proj[5] * e[1] / -e[2];
        float sx = (at_x - cursor_x) * proj[5] / proj[0], sy = at_y - cursor_y, d = sqrtf(sx * sx + sy * sy);
        if (ids[i] == last) d *= ITEM_STICKY;
        if (d < nearest && is_on_screen(proj, at_x, at_y, -e[2], cursor_y)) { nearest = d; best = p; found = ids[i]; }
    }
    last = found;
    return best;
}

static int aim_from_nozzle(const float *pos, const float *eye, const float *ray, float depth, const float *item, float to[3]) {
    const float nozzle = pos[2] + NOZZLE_HEIGHT, ex = eye[0] - pos[0], ey = eye[1] - pos[1], flat = ray[0] * ray[0] + ray[1] * ray[1];
    float t = depth;
    if (item) {
        to[0] = item[0] - pos[0]; to[1] = item[1] - pos[1]; to[2] = item[2] - nozzle;
        return to[0] * to[0] + to[1] * to[1] >= 0.01f;
    }
    if (!(depth > 0.0f)) {
        if (flat < 1e-6f) return 0;
        t = -(ex * ray[0] + ey * ray[1]) / flat;
        float cx = ex + t * ray[0], cy = ey + t * ray[1];
        t += sqrtf(fmaxf(0.0f, MAX_REACH * MAX_REACH - cx * cx - cy * cy) / flat);
        if (ray[2] < 0.0f) t = fminf(t, (nozzle - eye[2]) / ray[2]);
        if (!(t > 0.0f)) return 0;
    }
    to[0] = ex + t * ray[0]; to[1] = ey + t * ray[1]; to[2] = eye[2] + t * ray[2] - nozzle;
    float dist = sqrtf(to[0] * to[0] + to[1] * to[1]);
    if (depth > 0.0f && dist < TOO_CLOSE && flat > 1e-6f) {
        float push = (TOO_CLOSE - dist) / sqrtf(flat);
        to[0] += push * ray[0]; to[1] += push * ray[1];
    }
    return to[0] * to[0] + to[1] * to[1] >= 0.01f;
}

#define CONTROLS 0x110b2766u
static int g_gooigi;
static uint64_t controlled_character(void) {
    static uint64_t last;
    uint64_t list = r64(G(0x1bd2cd8)), ids = list ? r64(list + 8) : 0, first = 0, same = 0;
    int first_i = 0, same_i = 0;
    for (uint32_t i = 0; ids && i < r32(list) && i < 8; i++) {
        uint64_t o = object_at(r32(ids + i * 4ull) & 0x1ffff), controls = o ? component(o, CONTROLS) : 0;
        if (!controls || r32(controls + 0x544)) continue;
        if (*(uint8_t *)(uintptr_t)(controls + 0x666)) { g_gooigi = i > 0; return last = o; }
        if (!first) { first = o; first_i = (int)i; }
        if (o == last) { same = o; same_i = (int)i; }
    }
    g_gooigi = (same ? same_i : first_i) > 0;
    return last = same ? same : first;
}

static uint64_t read_character(uint64_t o, uint64_t character, const float *pos, ULONGLONG now) {
    static ULONGLONG last_free;
    uint64_t controls = component(o, CONTROLS), use = component(o, 0x15088e2cu);
    uint64_t movement = r64(character + 0x38), action = r64(character + 0x88), how = movement ? r64(movement) : 0;
    g_using = how == G(0x16b02f8);
    g_in_control = *(uint8_t *)(uintptr_t)(controls + 0x479);      /* 0 on doors, dialogs, the Virtual Boo, celebrations, slams and the strobulb, theres more but im too lazy */
    if (g_in_control || (how == G(0x16afae8) && action && r32(action + 0x30))) last_free = now;
    g_busy = g_using || now - last_free > 500;
    g_locked = *(uint8_t *)(uintptr_t)(controls + 0x494);
    g_near_something = use && r32(use + 0x20);
    memcpy(g_position, pos, sizeof g_position);
    return how;
}

static void animate_crosshair(float size, int on_item, uint64_t o, ULONGLONG now) {
    static ULONGLONG last, fired;
    static int was_charging;
    static float open, rainbow;
    const uint64_t controls = component(o, CONTROLS), vacuum = component(o, 0x40fe1b29u);
    const int resting = g_busy || g_locked || !vacuum;
    const int charging = !resting && *(const uint8_t *)(uintptr_t)(controls + 0x400);
    const int dark_light = !resting && *(const uint8_t *)(uintptr_t)(controls + 0x6d8);
    const int vacuuming = !resting && r32(vacuum + 0xd8);
    const int suction_shot = !resting && *(const uint8_t *)(uintptr_t)(vacuum + 0x310);
    const float charge = charging ? *(const float *)(uintptr_t)(controls + 0x6ec) / FULL_CHARGE : 0;
    if (was_charging && !charging && !resting && !g_in_control) fired = now;
    was_charging = charging;
    const float step = 1 - expf(-(float)(now - last) / 60.0f);
    open += ((float)(vacuuming != 0) - open) * step;
    rainbow += ((float)(dark_light != 0) - rainbow) * step;
    last = now;
    display_crosshair(suction_shot ? -1 : size, on_item | g_gooigi << 1, open, fmaxf(0, fminf(1, charge)), fmaxf(0, 1 - (float)(now - fired) / FLASH_MS), rainbow);
}

void lm3_mouse_aim(Ctx *c, uint64_t out) {
    static ULONGLONG aim_until, last_played, aimed;
    static uint32_t frames;
    static float depth;
    (void)c;
    game_aim.aiming = game_aim.keyboard = game_aim.running = 0;
    game_aim.snappy = 0;
    g_near_something = g_busy = g_locked = g_in_control = g_using = 0;
    const ULONGLONG now = GetTickCount64();
    if (game_aim.frames_played != frames) { frames = game_aim.frames_played; last_played = now; }

    uint64_t o = in_gameplay() ? controlled_character() : 0, character = o ? component(o, 0x169064bdu) : 0;
    const float *pos = position_of(o);
    if (!pos || !character) { display_crosshair(0, 0, 0, 0, 0, 0); return; }
    if (game_aim.character != character) aim_until = 0;
    game_aim.character = character;
    const uint64_t how = read_character(o, character, pos, now);
    static int from_duck;
    if (how == G(0x16afc60)) from_duck = 1;
    else if (how != G(0x16afae8) && how != G(0x16aff88)) from_duck = 0;
    if (how == G(0x16b01d0) || (from_duck && how != G(0x16afc60))) { display_crosshair(0, 0, 0, 0, 0, 0); return; }
    if (nnhid_pad_in_use()) { display_crosshair(0, 0, 0, 0, 0, 0); return; }
    const uint64_t vacuum = component(o, 0x40fe1b29u);
    const int pulling = how == G(0x16b0060) || (vacuum && *(const uint8_t *)(uintptr_t)(vacuum + 0x308) && !*(const uint8_t *)(uintptr_t)(vacuum + 0x2f6));
    game_aim.snappy = !pulling && gfx_options()->snappy_moves;
    game_aim.running = gfx_options()->run_key ? nnhid_run_held() ? 2 : 1 : 0;
    game_aim.keyboard = 1;

    const uint32_t aim_buttons = g_near_something ? AIM_BUTTONS & ~(BUTTON_A | BUTTON_X) : AIM_BUTTONS;
    if (g_busy || g_locked) aim_until = 0;
    else if (r64(out + 8) & aim_buttons) aim_until = now + KEEP_AIMING_MS;
    else if (g_near_something) aim_until = 0;

    float cursor_x, cursor_y, ray[3], to[3];
    if (!game_cam_seq || !display_cursor_ndc(&cursor_x, &cursor_y)) return;
    const float *cam = game_cam_ring[game_cam_seq & 15u].m, *proj = cam + 16, *inv = cam + 48, eye[3] = {inv[3], inv[7], inv[11]};
    for (int r = 0; r < 3; r++) ray[r] = inv[r * 4] * cursor_x / proj[0] + inv[r * 4 + 1] * cursor_y / proj[5] - inv[r * 4 + 2];
    const float under = depth_under_cursor(cam, pos, cursor_y);
    depth = depth > 0.0f && under > 0.0f && now - aimed < 200 ? depth + (under - depth) * (1 - expf(-(float)(now - aimed) / DEPTH_SMOOTH_MS)) : under;
    aimed = now;
    const float *item = !gfx_options()->item_snap ? NULL : item_near_cursor(cam, pos, cursor_x, cursor_y);
    const int on_title = now - last_played > 1000;
    animate_crosshair(on_title ? 0 : depth > 0.0f ? proj[5] * CROSSHAIR_SIZE / depth : 0.001f, item != NULL, o, now);

    if (now >= aim_until || !g_in_control || pulling || !aim_from_nozzle(pos, eye, ray, depth, item, to)) return;
    const float to_angle = 65536.0f / 6.2831853f, reach = fmaxf(TOO_CLOSE, sqrtf(to[0] * to[0] + to[1] * to[1]));
    const float pitch = atan2f(to[2], sqrtf(reach * reach - NOZZLE_SIDE * NOZZLE_SIDE)), heading = atan2f(to[1], to[0]) + asinf(NOZZLE_SIDE / reach);
    game_aim.heading = (uint16_t)(int32_t)lroundf(heading * to_angle);
    game_aim.pitch = (uint16_t)(int32_t)lroundf(-fmaxf(-MAX_PITCH, fminf(MAX_PITCH, pitch)) * to_angle);
    game_aim.aiming = 1;
}

/* runs when the game reads player 1's pad, at least once a frame. Returning 1 gives the game an idle pad */
int lm3_debug_tick(Ctx *c, uint64_t pad) {
    static unsigned t;
    if (!(t++ & 7)) commands(c);
    level_start(c);
    if (level_menu_names()) { g_panel.open = 0; return 0; }
    if (panel(c, pad)) return 1;
    if (!g_panel.open) pcmenu_debug_list("", NULL, -1, 0, NULL);
    return 0;
}
