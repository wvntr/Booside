/* Shim of the game DLL generated WITH landing-pad resume entries (dump2native/src/lifter/eh.rs).
 * Everything of game_shim.c, plus what the exception unwinder needs from main: the resume table, and the host's
 * nro_catch_call for the functions that have a catch handler. The host finds game_eh_bind with GetProcAddress
 * (nncxxrt.c), so an exe works with either kind of DLL. */
#include "game_shim.c"
#include <stdlib.h>

typedef struct { uint64_t lp; void (*fn)(Ctx *, uint64_t); } NroResume;
extern const NroResume resume_table_main[];
extern const int resume_count_main;

static void (*host_catch_call)(Ctx *, void (*)(Ctx *, uint64_t));
void nro_catch_call(Ctx *c, void (*body)(Ctx *, uint64_t)) { host_catch_call(c, body); }

__declspec(dllexport) void game_eh_bind(void (*catch_call)(Ctx *, void (*)(Ctx *, uint64_t)), const NroResume **table, int *count) {
    host_catch_call = catch_call;
    *table = resume_table_main;
    *count = resume_count_main;
}

/* Host versions of game functions go here: the lifter sends the direct calls of an address listed in HOST_OVERRIDES
 * (../dump2native/mod.rs) to h_<name>(Ctx *c), defined in this file, and so does the function table (calls through a pointer). */

/* graphics.ini aspect_ratio (the 21:9 mod, built in; RECOMPS_ASPECT from gfx_options.c): main's screen-shape function
 * (0x67be0: the screen's width / height) answers the shape asked for. The game's own function still runs: its first
 * call initialises the screen settings. The 16:9 constant the mod also patches: lm3_imports.c lm3_image_options. */
void f_7100067be0(Ctx *c);
void h_aspect(Ctx *c) {
    static float a = -1.0f;     /* whichever thread comes first sets it, each to the same value */
    f_7100067be0(c);
    if (a < 0.0f) { const char *e = getenv("RECOMPS_ASPECT"); a = e ? (float)atof(e) : 0.0f; }
    if (a > 0.0f) { c->v[0].d[0] = c->v[0].d[1] = 0; c->v[0].f[0] = a; }
}

/* graphics.ini hud = off (#118; lm3_imports.c hands it over each pad read): no health, money or map in story play.
 * The HUD object picks its state in two functions: 0xcf8f0 shows it (a level's start, the pause menu closed), 0xcf9d0
 * puts it away (the pause menu opened). In story play (the mode at *(main+0x1c69740)+0x18 is 0) both go to the state at
 * HUD+0x7d08 while the save's mbHUDUnlocked (UserProfileManager, *(main+0x19d0940), +0x3897) is not set: the HUD of the
 * prologue, before Luigi has the Poltergust. With the option off that state is chosen here, as the game does it (leave
 * the old state at [state+0x10], enter the new one at [state]); the save's flag is not touched. Menus, prompts and talk
 * are other objects and stay. ScareScraper and ScreamPark (modes 1, 2) keep their HUD.
 * game_hud_obj: the HUD last shown, for lm3_imports.c to show it again when the option changes in a level. */
__declspec(dllexport) volatile int game_hide_hud;
__declspec(dllexport) volatile uint64_t game_hud_obj;
void f_71000cf8f0(Ctx *c);
void f_71000cf9d0(Ctx *c);
static int hud_hidden(Ctx *c) {
    uint64_t hud = c->x[0], mgr = *(uint64_t *)(uintptr_t)0x71019d0940ULL, mode = *(uint64_t *)(uintptr_t)0x7101c69740ULL;
    if (!game_hide_hud || !hud || !mgr || !mode || *(uint32_t *)(uintptr_t)(mode + 0x18)) return 0;
    uint64_t st = hud + 0x7d08, cur = *(uint64_t *)(uintptr_t)(hud + 0xf0);
    if (cur == st) return 1;
    *(uint64_t *)(uintptr_t)(hud + 0xf8) = hud;
    if (cur && *(uint64_t *)(uintptr_t)cur != *(uint64_t *)(uintptr_t)st) {
        uint64_t leave = *(uint64_t *)(uintptr_t)(cur + 0x10);
        if (leave) { c->x[0] = hud; call_indirect(c, leave); }
    }
    uint64_t enter = *(uint64_t *)(uintptr_t)st;
    *(uint64_t *)(uintptr_t)(hud + 0xf0) = st;
    if (enter) { c->x[0] = *(uint64_t *)(uintptr_t)(hud + 0xf8); call_indirect(c, enter); }
    return 1;
}
void h_hud_state_a(Ctx *c) { game_hud_obj = c->x[0]; if (!hud_hidden(c)) f_71000cf8f0(c); }
void h_hud_state_b(Ctx *c) { if (!hud_hidden(c)) f_71000cf9d0(c); }

/* What the runtime's FSR pass (runtime/nvn_vk_fsr.c) tells the game while it runs: the scene image's size (0 = off) and
 * AMD's jitter phase count. A game that supports FSR shifts its projection by them, each frame, in a host override. */
__declspec(dllexport) volatile int game_fsr_w, game_fsr_h, game_fsr_phases;

/* Live scene render scale (runtime/nvn_vk_draw.c rs_scale / rs_apply; 0 = 1.0): read by h_taa_jitter below so the game's
 * Halton(2,3) camera jitter matches the scaled render target even across live F1 resolution_scale changes. */
__declspec(dllexport) volatile float game_rs_sx, game_rs_sy;

/* Main 3D scene camera ring published by h_cam_update and latched per submission in runtime/nvn_gl.c queue_submit
 * (by game_cam_seq) so the render thread always reads the exact camera that drew the submitted command lists.
 * Matrices are stored transposed into column-vector row-major order to match runtime/nvn_vk_fsr.c F.c3[64]:
 * [0..15] View, [16..31] JitteredProj, [32..47] JitteredVP, [48..63] InvView. */
typedef struct { float m[64]; } GameCam;
__declspec(dllexport) GameCam game_cam_ring[16];
__declspec(dllexport) volatile uint64_t game_cam_seq;
static uint32_t g_taa_phase;

static float lm3_halton(uint32_t idx, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (idx > 0) { f /= (float)base; r += f * (float)(idx % base); idx /= base; }
    return r;
}

/* TAA Halton(2,3) NDC jitter (0x442a40, called by camera projection 0x67b454 and TemporalAAResolve 0x443998; issues #94, #96):
 * when upscaling is active (game_fsr_w/h > 0), replace LM3's 8-phase table and fixed 1920x1080 pixel step with a 1-based
 * Halton(2,3) sequence of length game_fsr_phases scaled to game_fsr_w x game_fsr_h. Otherwise divide the game's NDC jitter
 * by the live scene render scale so it stays +-0.5 scaled pixels above 1x resolution scale. */
void f_7100442a40(Ctx *c);
void h_taa_jitter(Ctx *c) {
    f_7100442a40(c);
    int fw = game_fsr_w, fh = game_fsr_h;
    if (fw > 0 && fh > 0) {
        int ph = game_fsr_phases;
        if (ph < 8) ph = 8;
        uint32_t idx = (g_taa_phase % (uint32_t)ph) + 1u;
        float hx = lm3_halton(idx, 2u) - 0.5f;
        float hy = lm3_halton(idx, 3u) - 0.5f;
        c->v[0].d[0] = c->v[0].d[1] = 0; c->v[0].f[0] = (2.0f / (float)fw) * hx;
        c->v[1].d[0] = c->v[1].d[1] = 0; c->v[1].f[0] = (2.0f / (float)fh) * hy;
        return;
    }
    float sx = game_rs_sx, sy = game_rs_sy;
    if (sx > 0.0f && sx != 1.0f) c->v[0].f[0] /= sx;
    if (sy > 0.0f && sy != 1.0f) c->v[1].f[0] /= sy;
}

/* Unused since the mouse aim turns Luigi through the right stick (debug_menu.c lm3_mouse_aim); kept until the next
 * change to the lifted code, since removing the override relifts the whole game. Was: the mouse aim (matrix = 0: not aiming). The game rewrites Luigi's
 * heading every frame after the pad read (standing still it turns him back), so the aim goes in here, as his transform is
 * set: the matrix is turned about Z to face (x, y), and the controller's heading is left at the same turn. */
__declspec(dllexport) struct { uint64_t matrix, heading; float x, y; uint16_t turn; } game_aim;
void f_7100952c00(Ctx *c);
void h_set_transform(Ctx *c) {
    if (game_aim.matrix && c->x[0] + 8u == game_aim.matrix) {
        float *m = (float *)(uintptr_t)c->x[1];                 /* rows: X axis, Y axis, Z axis, position */
        float len = __builtin_sqrtf(m[0] * m[0] + m[1] * m[1]);
        if (len > 1e-3f) {
            float co = (m[0] * game_aim.x + m[1] * game_aim.y) / len, si = (m[0] * game_aim.y - m[1] * game_aim.x) / len;
            for (int r = 0; r < 3; r++) {
                float x = m[r * 4], y = m[r * 4 + 1];
                m[r * 4] = x * co - y * si;
                m[r * 4 + 1] = x * si + y * co;
            }
            *(uint16_t *)(uintptr_t)game_aim.heading = game_aim.turn;
            *(uint16_t *)(uintptr_t)(game_aim.heading + 2u) = game_aim.turn;
        }
    }
    f_7100952c00(c);
}

/* RenderCamera::Update (f_710067b130): advances the TAA jitter phase once per main-scene update (byte at +648 != 0)
 * and snapshots the updated View (+8), JitteredProj (+72), JitteredVP (+136) and InvView (+200) matrices into
 * game_cam_ring in column-vector row-major order for FSR / DLSS / FSR 4 / Frame Generation. */
void f_710067b130(Ctx *c);
void h_cam_update(Ctx *c) {
    uint64_t cam = c->x[0];
    int main_cam = cam && *(const uint8_t *)(uintptr_t)(cam + 648ULL) != 0;
    if (main_cam) g_taa_phase++;
    f_710067b130(c);
    if (!main_cam) return;
    const float *view = (const float *)(uintptr_t)(cam + 8ULL);
    const float *proj = (const float *)(uintptr_t)(cam + 72ULL);
    const float *jvp  = (const float *)(uintptr_t)(cam + 136ULL);
    const float *invv = (const float *)(uintptr_t)(cam + 200ULL);
    if (proj[11] < -0.5f && proj[3] == 0.0f && proj[7] == 0.0f && proj[15] == 0.0f) {
        uint64_t seq = game_cam_seq + 1u;
        float *dst = game_cam_ring[seq & 15u].m;
        for (int r = 0; r < 4; r++) {
            for (int col = 0; col < 4; col++) {
                dst[0  + r * 4 + col] = view[col * 4 + r];
                dst[16 + r * 4 + col] = proj[col * 4 + r];
                dst[32 + r * 4 + col] = jvp[col * 4 + r];
                dst[48 + r * 4 + col] = invv[col * 4 + r];
            }
        }
        __sync_synchronize();
        game_cam_seq = seq;
    }
}

/* Motion vectors for moving objects (runtime/nvn_vk_fsr.c fsr_mv_last): by the address of an object's constant-buffer
 * slot this frame, the slot it used last frame. A game fills it from a host override of its upload; empty (as here),
 * objects keep the camera's vector. */
typedef struct { volatile uint64_t dst, prev; } GameMvPair;
__declspec(dllexport) GameMvPair game_mv_pairs[1 << 16];

/* graphics.ini frame_rate = 60 .. 120: the game's step keeps the time a hitch takes (cutscene sound ahead of the picture).
 * FrameTimer::Update (0x79f320) steps by 0.8 x the last step + 0.2 x the mean of the middle 7 of the last 11 frame times
 * (main+0x13c91ec, +0x13c90a8), so a long frame is left out of the mean and its time is never stepped, while Wwise plays
 * the cutscene's sound on in real time. A console at 30 fps does not hitch; a PC at 60 and above does, and every hitch put the
 * picture further behind (measured, 100 ms hitches: 95 ms each lost at 120 fps). Here the time not stepped is owed: what
 * is over one step is paid at once, in steps of at most 1/30 s (the game's own at 30 fps), so a hitch's time lands within
 * a few frames of it (one just before a cutscene's sound starts must not put the picture ahead); the rest, the jitter of
 * frames, an eighth a frame, so the game's smoothing still smooths. The timer (main+0x1c73e78), as
 * floats: [2] this frame's time in s (the game caps it at 0.35), [3] the time scale, [4] step x scale, [5] step; [5] is
 * also the game's "last step", so its own value goes back before it runs again. 30 fps (the game as made): unchanged. */
void f_710079f320(Ctx *c);
void h_frame_timer(Ctx *c) {
    static int on = -1;
    static float own;
    static double owed;
    float *t = (float *)(uintptr_t)0x7101c73e78ULL;
    if (on < 0) on = *(const float *)(uintptr_t)0x71013c94dcULL != 100.0f / 3.0f;      /* the frame time lm3_imports.c sets for 60 and above */
    if (!on) { f_710079f320(c); return; }
    if (own > 0.0f) t[5] = own;
    f_710079f320(c);
    own = t[5];
    owed += (double)t[2] - own;
    if (owed > 1.0) owed = 1.0; else if (owed < -1.0) owed = -1.0;      /* a stall longer than a second is not made up */
    double pay = owed > own ? owed - own : owed / 8.0, most = 1.0 / 30.0 - own;
    if (pay > most) pay = most > 0.0 ? most : 0.0; else if (pay < -0.5 * own) pay = -0.5 * own;
    owed -= pay;
    t[5] = own + (float)pay;
    t[4] = t[5] * t[3];
}

/* Gallery / FE synchronous archive unload (Archive::Unload, 0x1e6f0, vtable 0x1692190+0x18): when an entity is marked
 * for deletion (vtable+0x28, 0x9501e0) it is appended to the circular pending-deletion list rooted at EntityManager+0x10
 * (EntityManager = *(main+0x1ca4dc8)), which is only drained inside 30 Hz GameSimulation (0x737780 -> 0x94b600).
 * At frame_rate > 30, FEManager::Update runs every rendered frame while GameSimulation skips 1-3 frames between 30 Hz
 * steps, so Gallery's one-frame-later synchronous bundle unload (0x68dfc0 with async=0 -> 0x1e6f0 with x1=0) frees the
 * bundle's skeleton OBJECTS slots before the pending ghost entity is destroyed and unregistered; Rare Ghosts (Group 3)
 * even unloads on the same frame at 30 fps. RenderManager::RenderFrame (0x464920) then dereferences the freed OBJECTS
 * slot and crashes. Draining the already-queued deletions right before a synchronous archive unload preserves the game's
 * 30 Hz simulation timing while guaranteeing no live entity still references assets the unload is about to free. */
void f_710001e6f0(Ctx *c);
void h_archive_unload(Ctx *c) {
    if ((c->x[1] & 1) == 0) {
        uint64_t mgr = *(const uint64_t *)(uintptr_t)0x7101ca4dc8ULL;
        if (mgr && *(const uint64_t *)(uintptr_t)(mgr + 16)) {
            uint64_t a0 = c->x[0], a1 = c->x[1], a2 = c->x[2], a3 = c->x[3], lr = c->x[30];
            while (*(uint64_t *)(uintptr_t)(mgr + 16)) {
                uint64_t tail = *(uint64_t *)(uintptr_t)(mgr + 16);
                *(uint64_t *)(uintptr_t)(mgr + 16) = 0;
                uint64_t cur = *(uint64_t *)(uintptr_t)(tail + 24);
                for (;;) {
                    uint64_t next = *(uint64_t *)(uintptr_t)(cur + 24);
                    *(uint64_t *)(uintptr_t)(cur + 24) = 0;
                    uint64_t vt = *(uint64_t *)(uintptr_t)cur;
                    c->x[0] = cur;
                    c->x[30] = 0x710094ba64ULL;
                    call_indirect(c, *(const uint64_t *)(uintptr_t)(vt + 128));
                    if (cur == tail) break;
                    cur = next;
                }
            }
            c->x[0] = a0; c->x[1] = a1; c->x[2] = a2; c->x[3] = a3; c->x[30] = lr;
        }
    }
    f_710001e6f0(c);
}

/* The job system's try-to-run-one-job f_71007a91e0 (own queue, global queue). Its results: 1 and 5 after it ran a job,
 * 0 for empty queues, and 2, 4, 6, -6 or (limit << 3) | 4 when it ran nothing because the head entry is a group marker
 * that is not ready yet. Its callers (0x71007a4354, 0x71007a9184, 0x71007a963c, 0x71007a9d0c) try again at once for any
 * non-zero result and wait on their own for 0. So an even, non-zero result is a poll for work another worker is doing,
 * and back-to-back polls back off (os_threads.c os_idle_poll) instead of spinning a whole host core (Linux high CPU temps). */
void f_71007a91e0(Ctx *c);
void os_idle_poll(void);
void h_job_try(Ctx *c) {
    f_71007a91e0(c);
    if (c->x[0] && !(c->x[0] & 1)) os_idle_poll();
}

/* JobGroup wait f_71007a9b90's last spin (patched in at 0x71007a9d4c, dump2native/src/game.cpp patches()): every job of the group
 * x19 is taken and the waiter waits for its pending count (+8) to reach 0 while the other workers finish them. The
 * console spins on its own core here; the same wait with the idle backoff. */
void h_group_wait(Ctx *c) {
    const volatile uint32_t *pending = (const volatile uint32_t *)(uintptr_t)(c->x[19] + 8);
    while (__atomic_load_n(pending, __ATOMIC_ACQUIRE)) os_idle_poll();
}
