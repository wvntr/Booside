// ports of the Rust unit tests of lifter/eh.rs: the whole lift of the stand-in main (testdata/fake_main) against the
// golden testdata/golden/lift_main.txt, and the code caves a mod puts in the page padding after .text
#include "eh.h"
#include "fps.h"
#include "golden.h"
#include "nso.h"
#include "pchtxt.h"
#include "test.h"
#include <algorithm>
#include <cstdio>
#include <format>

using namespace hl;
using namespace hl::lifter;
using std::format;

namespace {

fs::path temp_dir(const char* tag) {
    fs::path d = fs::temp_directory_path() / (std::string("hlbuild-") + tag);
    std::error_code ec;
    fs::remove_all(d, ec);
    return d;
}

std::string sha_hex(const Bytes& b) { return hex(sha256(b.data(), b.size())); }

} // namespace

// the committed stand-in main as `hlbuild nso2elf` and `hlbuild lift --no-patches` make it: the conversion's report and
// ELF, every file of the lift and the counts it logs
TEST(lift_fake_main) {
    CHECK(!fps::census_on()); // HLBUILD_FPS_CENSUS=1 adds the census to the lift: run the tests without it
    Converted c = nso2elf(read_file(fs::path(HL_TESTDATA) / "fake_main" / "main.nso"));
    std::string m;
    for (size_t i = 0; i < c.report.size(); i++) m += (i ? "\n" : "") + c.report[i];
    m += "\n" + sha_hex(c.elf) + "  main.elf\n";
    fs::path dir = temp_dir("lift-cpp");
    std::vector<std::string> log;
    eh::lift_main(Image::main(c.elf), dir, [&](const std::string& l) { log.push_back(l); });
    std::vector<std::string> names;
    for (auto& e : fs::directory_iterator(dir)) names.push_back(path_utf8(e.path().filename()));
    std::sort(names.begin(), names.end());
    for (auto& n : names) m += sha_hex(read_file(dir / n)) + "  " + n + "\n";
    for (auto& l : log) {
        // without the "(3s)" each step took
        std::string t = l;
        size_t i = l.rfind(" (");
        if (i != std::string::npos && l.size() >= 2 && l.compare(l.size() - 2, 2, "s)") == 0) {
            std::string num = l.substr(i + 2, l.size() - 2 - (i + 2));
            if (std::all_of(num.begin(), num.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) {
                t = l.substr(0, i);
                while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
            }
        }
        m += t + "\n";
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    golden_check("lift_main.txt", m);
}

TEST(lift_code_cave_hooks_and_literal_pool) {
    Bytes elf = nso2elf(read_file(fs::path(HL_TESTDATA) / "fake_main" / "main.nso")).elf;
    Image orig_im = Image::main(elf);
    auto orig_starts = orig_im.compute_starts();
    // Pick a real function in fake_main with room for a mid-function B detour
    int64_t hook_fn = 0;
    bool found = false;
    for (int64_t a : orig_starts) if (extent(orig_starts, a, orig_im.orig_text_end()) - a >= 0x20) { hook_fn = a; found = true; break; }
    CHECK(found);
    int64_t hook_pc = hook_fn + 8;
    int64_t mid_return = hook_pc + 4;
    int64_t base = orig_im.base;
    int64_t cave1 = orig_im.orig_text_end();
    int64_t cave2_pre = cave1 + 0xd0;         // backward-branch target before cave2_entry
    int64_t cave2_entry = cave2_pre + 12;     // tests `goto L_<entry>;` when reachable PCs start before entry

    auto enc_b = [](int64_t pc, int64_t dst) -> uint32_t { return 0x14000000u | (((uint32_t)((dst - pc) >> 2)) & 0x03ffffffu); };
    auto enc_bl = [](int64_t pc, int64_t dst) -> uint32_t { return 0x94000000u | (((uint32_t)((dst - pc) >> 2)) & 0x03ffffffu); };
    auto enc_cbz_x = [](uint32_t rt, int64_t pc, int64_t dst) -> uint32_t { return 0xb4000000u | ((((uint32_t)((dst - pc) >> 2)) & 0x7ffffu) << 5) | rt; };
    auto enc_cbnz_x = [](uint32_t rt, int64_t pc, int64_t dst) -> uint32_t { return 0xb5000000u | ((((uint32_t)((dst - pc) >> 2)) & 0x7ffffu) << 5) | rt; };
    auto enc_ldr_s_lit = [](uint32_t rt, int64_t pc, int64_t dst) -> uint32_t { return 0x1c000000u | ((((uint32_t)((dst - pc) >> 2)) & 0x7ffffu) << 5) | rt; };

    // Cave 1 at cave1: cbz x0, +0x18 (skip over the inline literal pool); b +0x18; the pool (float 1.0f, a bogus
    // out-of-range B, a bogus out-of-range BL, a bogus mrs tpidr); ldr s0, [pc, #-0x10]; bl cave2_entry; b mid_return
    int64_t lit_float = cave1 + 0x08, lit_tpidr = cave1 + 0x14;
    std::vector<uint32_t> cave1_words = {
        enc_cbz_x(0, cave1 + 0x00, cave1 + 0x18),
        enc_b(cave1 + 0x04, cave1 + 0x18),
        0x3f800000, // 1.0f (data)
        0x14ffffff, // looks like B way outside .text (data - must not be lifted)
        0x94ffffff, // looks like BL way outside .text (data - must not be lifted)
        0xd53bd040, // looks like mrs x0, tpidr_el0 (data - must not be lifted)
        enc_ldr_s_lit(0, cave1 + 0x18, lit_float),
        enc_bl(cave1 + 0x1c, cave2_entry),
        enc_b(cave1 + 0x20, mid_return),
    };
    // Cave 2 at cave2_pre: add x0, x0, #7; mrs x1, tpidr_el0 (reachable); ret; then cave2_entry: cbnz x0, cave2_pre;
    // movz w0, #99; ret
    std::vector<uint32_t> cave2_words = {0x91001c00, 0xd53bd041, 0xd65f03c0, enc_cbnz_x(0, cave2_entry, cave2_pre), 0x52800c60, 0xd65f03c0};
    auto to_bytes = [](const std::vector<uint32_t>& ws) { Bytes b; for (uint32_t w : ws) for (int i = 0; i < 4; i++) b.push_back((uint8_t)(w >> (8 * i))); return b; };
    uint32_t hook = enc_b(hook_pc, cave1);
    Bytes hook_bytes;
    for (int i = 0; i < 4; i++) hook_bytes.push_back((uint8_t)(hook >> (8 * i)));
    std::vector<pchtxt::Mod> mods{{"cave.pchtxt", "Code Cave",
                                   {{hook_pc - base, hook_bytes, "cave.pchtxt:1"}, {cave1 - base, to_bytes(cave1_words), "cave.pchtxt:2"}, {cave2_pre - base, to_bytes(cave2_words), "cave.pchtxt:3"}}}};
    pchtxt::apply(elf, mods, [](const std::string&) {});

    Image im = Image::main(elf);
    CHECK_EQ(im.orig_text_size, orig_im.orig_text_size);
    CHECK_EQ(im.text_size, (cave2_entry + 12) - base);

    fs::path dir = temp_dir("cave-cpp");
    std::vector<std::string> log;
    eh::lift_main(im, dir, [&](const std::string& l) { log.push_back(l); });

    // Zero unimplemented words (literal pool and zero gap were not lifted as instructions)
    CHECK(std::any_of(log.begin(), log.end(), [](const std::string& l) { return l.find("not translated: 0") != std::string::npos; }));
    std::string funcs_h = [&] { auto b = read_file(dir / "funcs.h"); return std::string(b.begin(), b.end()); }();
    auto has = [](const std::string& s, const std::string& p) { return s.find(p) != std::string::npos; };
    CHECK(has(funcs_h, format("void f_{}(Ctx *c);", hx(cave1))));
    CHECK(has(funcs_h, format("void f_{}(Ctx *c);", hx(cave2_entry))));
    CHECK(has(funcs_h, format("void f_{}(Ctx *c);", hx(mid_return))));

    // Inspect lifted C for cave1 and cave2_entry
    std::string all_c;
    for (auto& e : fs::directory_iterator(dir)) {
        std::string n = path_utf8(e.path().filename());
        if (n.rfind("c_", 0) == 0 && n.size() > 2 && n.compare(n.size() - 2, 2, ".c") == 0) { auto b = read_file(e.path()); all_c += std::string(b.begin(), b.end()); }
    }
    // Cave 1 skips the literal pool labels, loads lit_float via rdv, calls cave2_entry, and jumps back to mid_return
    CHECK(!has(all_c, format("L_{}:", hx(lit_float))));
    CHECK(!has(all_c, format("L_{}:", hx(lit_tpidr))));
    CHECK(has(all_c, format("rdv(0x{}ULL, 4)", hx(lit_float))));
    CHECK(has(all_c, format("f_{}(c);", hx(cave2_entry))));
    CHECK(has(all_c, format("f_{}(c); return; }}", hx(mid_return))));
    // Original .text functions stop at orig_text_end (never bleed into cave1)
    size_t count = 0;
    std::string lab = format("L_{}:", hx(cave1));
    for (size_t p = 0; (p = all_c.find(lab, p)) != std::string::npos; p += lab.size()) count++;
    CHECK_EQ(count, (size_t)1);
    // Cave 2 emits `goto L_<cave2_entry>;` because cave2_pre < cave2_entry is reachable
    size_t cave2_pos = all_c.find(format("void f_{}(Ctx *c)", hx(cave2_entry)));
    CHECK(cave2_pos != std::string::npos);
    std::string cave2_body = all_c.substr(cave2_pos, 600);
    CHECK(has(cave2_body, format("goto L_{};", hx(cave2_entry))));
    CHECK(has(cave2_body, format("L_{}:", hx(cave2_pre))));
    std::error_code ec;
    fs::remove_all(dir, ec);
}
