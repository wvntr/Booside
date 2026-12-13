#include "game.h"
#include "py.h"
#include <format>

namespace hl::game {
using lifter::Image;

// lm3/lifter/fps_counters.txt, put here by CMake (gen/fps_counters_data.inc)
static const char* const FPS_COUNTERS_TXT =
#include "fps_counters_data.inc"
    ;

bool is_game(const Bytes& img) {
    uint64_t phoff = u64_at(img, 0x20);
    size_t phnum = u16_at(img, 0x38);
    int seen = 0;
    std::optional<size_t> ro;
    for (size_t i = 0; i < phnum; i++) {
        size_t p = (size_t)phoff + i * 0x38;
        if (u32_at(img, p) == 1 && seen++ == 1) { ro = p; break; }
    }
    if (!ro) return false;
    size_t off = (size_t)u64_at(img, *ro + 8);
    size_t len = std::min<size_t>(u32_at(img, off + 4), 0x200);
    if (off + 8 + len > img.size()) return false;
    static const std::string tail = "\\NeoPlumNX64_dist.nss";
    return len >= tail.size() && std::equal(tail.begin(), tail.end(), img.begin() + off + 8 + len - tail.size());
}

const std::vector<HostOverride> HOST_OVERRIDES = {
    // the screen's width / height as a float (reached through a pointer only): graphics.ini aspect_ratio
    {0x7100067be0, "aspect"},
    // FrameTimer::Update (reached through a pointer only): at 60 fps and above the time a hitch takes is still stepped
    {0x710079f320, "frame_timer"},
    // Archive::Unload (reached through vtable 0x7101692190+0x18 only): drain deferred entity deletions before a synchronous unload frees their assets
    {0x710001e6f0, "archive_unload"},
    // TAA Halton(2,3) NDC jitter (0x442a40, called by camera projection 0x67b454 and TemporalAAResolve 0x443998):
    // scale by the active upscaler render size/phase count when upscaling is on, or divide by live scene render scale (#94)
    {0x7100442a40, "taa_jitter"},
    // RenderCamera::Update (f_710067b130): publish the main 3D scene camera's matrices to game_cam_ring for upscaling and frame generation
    {0x710067b130, "cam_update"},
    // the mouse aim: the heading step, the velocity of the two walks (reached through pointers) and the player's controls
    {0x710030ee40, "angle_step"},
    {0x710030ea80, "walk_step"},
    {0x710030fa70, "run_step"},
    {0x710033c510, "player_controls"},
    // not a function: the target of the bl patched in at 0x710073ff00 (Luigi's turn), see patches()
    {0x710073ff04, "luigi_turn"},
    // the HUD's two "which state now" functions (reached through pointers only): graphics.ini hud = off sends story play
    // to the state the game itself uses before the save's mbHUDUnlocked is set (#118)
    {0x71000cf8f0, "hud_state_a"},
    {0x71000cf9d0, "hud_state_b"},
    // the job system's "try to run one job" (0x71007a4354, 0x71007a9184, 0x71007a963c, 0x71007a9d0c): a try that ran
    // nothing but says "try again now" is a poll, and back-to-back polls go through the idle backoff
    {0x71007a91e0, "job_try"},
    // not a function: the target of the bl patched in at 0x71007a9d4c (JobGroup wait's last spin), see patches()
    {0x71007a9d50, "group_wait"},
};

void patches(Image& im) {
    if (!im.game) return;
    struct P { int64_t addr; uint32_t want, repl; const char* desc; };
    static const P PATCHES[] = {
        // dynamic resolution scaling: skip the per-frame scale update in f_710045d420 so the scale float at
        // 0x71017cec88 stays at its initial 1.0 (b.hi 0x710045df58 -> b 0x710045df58)
        {0x710045daac, 0x54002568, 0x1400012b, "dynamic resolution branch"},
        // JobGroup wait f_71007a9b90: once every job of the group is taken it spins with no yield until the last one
        // finishes (add x8, x19, #8; ldar w8, [x8]; cbnz w8, 0x71007a9d4c), a whole host core while other workers run
        // them. The add becomes a bl whose target is only a key for HOST_OVERRIDES (h_group_wait waits for the same
        // word with os_threads.c's idle backoff) and the load and branch become nops (Linux high CPU temps)
        {0x71007a9d4c, 0x91002268, 0x94000001, "job group wait spin: bl h_group_wait"},
        {0x71007a9d50, 0x88dffd08, 0xd503201f, "job group wait spin: nop"},
        {0x71007a9d54, 0x35ffffc8, 0xd503201f, "job group wait spin: nop"},
        // the player state machine f_710073ab20 turns Luigi once a frame: heading (+0x98) += the turn its controls asked
        // for (ldrh w9, [x20, #0x98]; add w8, w9, w8; strh w8, [x20, #0x98]). The load becomes a bl to h_luigi_turn (the
        // mouse aim gives the heading itself) and the add a nop
        {0x710073ff00, 0x79413289, 0x94000001, "luigi turn: bl h_luigi_turn"},
        {0x710073ff04, 0x0b080128, 0xd503201f, "luigi turn: nop"},
    };
    for (const P& p : PATCHES) {
        std::optional<uint32_t> got;
        if (p.addr >= im.base && p.addr + 4 <= im.text_end()) got = im.raw_word(p.addr);
        if (got != p.want)
            throw Error(std::format("main: patch {} at {:#x}: expected {:08x}, got {}", p.desc, (uint64_t)p.addr, p.want,
                                    got ? std::format("{:08x}", *got) : std::string("out of range")));
        im.patches[p.addr] = p.repl;
    }
    im.fps_counters = counters();
}

std::unordered_set<int64_t> counters() {
    std::unordered_set<int64_t> out;
    std::string txt = FPS_COUNTERS_TXT;
    for (auto& line : py::splitlines(txt)) {
        auto w = py::split_whitespace(line);
        if (w.empty() || w[0][0] == '#') continue;
        size_t used = 0;
        int64_t v;
        try { v = (int64_t)std::stoull(w[0], &used, 16); } catch (...) { used = 0; }
        if (used != w[0].size()) throw Error("fps_counters.txt: a hex store address");
        out.insert(v);
    }
    return out;
}

} // namespace hl::game
