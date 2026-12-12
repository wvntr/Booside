// ports of the Rust unit tests of lifter/jumptable.rs and lifter/fps.rs
#include "fps.h"
#include "jumptable.h"
#include "test.h"

using namespace hl;
using namespace hl::lifter;

// a byte table reached by a `b.ls` past the bound's own block (a join into the table's run), its entries at
// base + 0x3010 in a read-only segment; without the cmp the bound is unknown and the full list stays
TEST(bounded_table_through_a_join) {
    const int64_t E = 0x7100001000ll;
    auto code = [](uint32_t cmp) {
        return std::vector<uint32_t>{
            cmp,        // cmp w0, #2
            0x54000069, // b.ls E+0x10
            0x52800000, // mov w0, #0
            0xd65f03c0, // ret
            0xd0000009, // adrp x9, E+0x2000
            0x91004129, // add x9, x9, #0x10
            0x1000008a, // adr x10, E+0x28
            0x3860492b, // ldrb w11, [x9, w0, uxtw]
            0x8b0b094a, // add x10, x10, x11, lsl #2
            0xd61f0140, // br x10
            0xd65f03c0, 0xd65f03c0, 0xd65f03c0,
        };
    };
    // an ELF header with one read-only PT_LOAD: vaddr 0x3000 at file offset 0x100
    Bytes img(0x200, 0);
    auto put = [&](size_t o, uint64_t v, int n) { for (int i = 0; i < n; i++) img[o + i] = (uint8_t)(v >> (8 * i)); };
    put(0x20, 0x40, 8); put(0x38, 1, 2); put(0x40, 1, 4); put(0x44, 4, 4); put(0x48, 0x100, 8); put(0x50, 0x3000, 8); put(0x60, 0x100, 8);
    img[0x110] = 0; img[0x111] = 1; img[0x112] = 2;
    struct Case { uint32_t cmp; std::optional<std::vector<int64_t>> want; };
    for (auto& c : {Case{0x7100081f, std::vector<int64_t>{E + 0x28, E + 0x2c, E + 0x30}}, Case{0xd503201f, std::nullopt}}) {
        auto words = code(c.cmp);
        int64_t end = E + 4 * (int64_t)words.size();
        Image im;
        im.img = img;
        im.base = 0x7100000000ll;
        im.file_off = 0;
        im.text_size = im.orig_text_size = 0x3000;
        for (size_t i = 0; i < words.size(); i++) im.patches[E + 4 * (int64_t)i] = words[i];
        Lines lines;
        for (size_t i = 0; i < words.size(); i++) lines.emplace_back(E + 4 * (int64_t)i, lift_word(words[i], E + 4 * (int64_t)i, E, end).first);
        auto t = jumptable::decode(im, E, lines, {}, {});
        CHECK_EQ(t.sites, (size_t)1);
        std::optional<std::vector<int64_t>> got;
        if (t.targets) got = std::vector<int64_t>(t.targets->begin(), t.targets->end());
        CHECK(got == c.want);
    }
}

TEST(fps_forms) {
    using namespace fps;
    // ldr w8, [x19, #0x10]; ldur s0, [x0, #-4]; str w8, [x19, #0x10]; ldp: not a single load
    auto a = ldst(0xb9401268);
    CHECK(a && a->load && !a->fp && a->size == 4 && a->rt == 8 && a->rn == 19 && a->off == 0x10);
    auto b = ldst(0xbc5fc000);
    CHECK(b && b->load && b->fp && b->size == 4 && b->rt == 0 && b->rn == 0 && b->off == -4);
    auto c = ldst(0xb9001268);
    CHECK(c && !c->load && !c->fp && c->size == 4 && c->rt == 8 && c->rn == 19 && c->off == 0x10);
    CHECK(!ldst(0x29400000));
    // add w8, w8, #1; subs w9, w8, #1; add w8, w8, #2 is not one
    CHECK(addsub_imm(0x11000508) == (std::tuple<uint32_t, uint32_t, int32_t>{8, 8, 1}));
    CHECK(addsub_imm(0x71000509) == (std::tuple<uint32_t, uint32_t, int32_t>{9, 8, -1}));
    CHECK(addsub_imm(0x11000908) == (std::tuple<uint32_t, uint32_t, int32_t>{8, 8, 2}));
    // add w8, w8, w9; sub w8, w9, w8
    CHECK(addsub_reg(0x0b090108) == (std::tuple<uint32_t, uint32_t, uint32_t, bool>{8, 8, 9, false}));
    CHECK(addsub_reg(0x4b080128) == (std::tuple<uint32_t, uint32_t, uint32_t, bool>{8, 9, 8, true}));
    // fadd s0, s0, s1; fsub s2, s3, s4
    CHECK(faddsub(0x1e212800) == (std::tuple<uint32_t, uint32_t, uint32_t, bool>{0, 0, 1, false}));
    CHECK(faddsub(0x1e243862) == (std::tuple<uint32_t, uint32_t, uint32_t, bool>{2, 3, 4, true}));
    // b.lt, cbz w8, tbnz w8, #3 are not the end of straight-line code; b, bl, ret are
    CHECK(!is_flow(0x5400004b) && !is_flow(0x34000048) && !is_flow(0x37180048));
    CHECK(is_flow(0x14000002) && is_flow(0x94000002) && is_flow(0xd65f03c0));
    // csel w8, w9, wzr, gt
    CHECK(csel(0x1a9fc128) == (std::tuple<uint32_t, uint32_t, uint32_t>{8, 9, 31}));
    // cmp w8, #1 writes no register
    CHECK(!addsub_imm(0x7100051f));
    // mov x19, x2 and adds w8, w8, w9 write their register; stp x29, x30, [sp, #16] does not
    CHECK(writes_gpr(0xaa0203f3, 19) && writes_gpr(0x2b090108, 8) && !writes_gpr(0xa9017bfd, 29));
    // b.lt (condition 11) and cbz w8 write no register
    CHECK(!writes_gpr(0x5400006b, 11) && !writes_gpr(0x34000048, 8));
}

// the store through a copy of the base and the store reached by a conditional branch (the stick tracker's forms,
// 0x710055a7ec: its first octant through x0 / x19, the double-push window counted down on two paths)
TEST(fps_site_paths) {
    using namespace fps;
    const uint32_t words[23] = {
        // ldr w8, [x0, #0x178]; mov x20, x1; mov x19, x0; subs w9, w8, #1; b.lt +12; mov w8, w9; str w9, [x19, #0x178]; ret
        0xb9417808, 0xaa0103f4, 0xaa0003f3, 0x71000509, 0x5400006b, 0x2a0903e8, 0xb9017a69, 0xd65f03c0,
        // 0x20: ldr w8, [x19, #0x1ec]; subs w8, w8, #1; b.lt +8; str w8, [x19, #0x1ec]; ret
        0xb941ee68, 0x71000508, 0x5400004b, 0xb901ee68, 0xd65f03c0,
        // 0x34: ldr w8, [x19, #0x1ec]; subs w8, w8, #1; b.ge 0x2c; b 0x30
        0xb941ee68, 0x71000508, 0x54ffff8a, 0x17fffffc,
        // 0x44: ldr w8, [x0, #16]; mov x19, x0; mov x19, x2; sub w8, w8, #1; str w8, [x19, #16]; ret: another object
        0xb9401008, 0xaa0003f3, 0xaa0203f3, 0x51000508, 0xb9001268, 0xd65f03c0,
    };
    Image im;
    im.img.assign(0x1000, 0);
    for (uint32_t w : words) for (int i = 0; i < 4; i++) im.img.push_back((uint8_t)(w >> (8 * i)));
    const int64_t b = 0x7100000000ll;
    im.base = b;
    im.file_off = 0x1000;
    im.text_size = im.orig_text_size = 4 * 23;
    auto ss = sites(im, b, b + 4 * 23);
    struct R { int64_t load, op, store; uint32_t base; int64_t off; };
    std::vector<R> got;
    for (auto& s : ss) got.push_back({s.load - b, s.op - b, s.store - b, s.base, s.off});
    std::vector<R> want = {{0x00, 0x0c, 0x18, 0, 0x178}, {0x20, 0x24, 0x2c, 19, 0x1ec}, {0x34, 0x38, 0x2c, 19, 0x1ec}};
    CHECK_EQ(got.size(), want.size());
    for (size_t i = 0; i < got.size() && i < want.size(); i++)
        CHECK(got[i].load == want[i].load && got[i].op == want[i].op && got[i].store == want[i].store && got[i].base == want[i].base && got[i].off == want[i].off);
    CHECK(cond_target(0x54ffff8a, b + 0x3c) == std::optional<int64_t>(b + 0x2c));
    CHECK(!cond_target(0x17fffffc, b + 0x40));
}
