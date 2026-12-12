// ports of the Rust unit tests of lifter/mod.rs and the game module: the digest of 4,000,000 random words is the
// golden testdata/golden/lift_words.sha256, so every statement the lifter writes is pinned byte for byte.
#include "game.h"
#include "golden.h"
#include "lifter.h"
#include "test.h"
#include <cstdio>

using namespace hl;
using namespace hl::lifter;

namespace {

struct Rng {
    uint64_t s;
    uint64_t next() { // splitmix64
        s += 0x9e3779b97f4a7c15ull;
        uint64_t z = (s ^ (s >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    template <class T> T pick(std::initializer_list<T> xs) { return *(xs.begin() + next() % xs.size()); }
};

// random words: 35% FP / SIMD, 20% loads and stores, 10% data processing (register), 35% any; the entry and end around
// pc pick between goto and call. Gives each word's lift-words input line and the line it prints
void lift_words(size_t n, const std::function<void(const std::string&, const std::string&)>& each) {
    Rng r{1};
    for (size_t i = 0; i < n; i++) {
        uint64_t k = r.next() % 100;
        uint32_t w = (uint32_t)r.next();
        if (k < 35) w |= 7u << 25;
        else if (k < 55) w = (w & ~(0xfu << 25)) | (r.pick<uint32_t>({4, 6, 12, 14}) << 25);
        else if (k < 65) w = (w & ~(0xfu << 25)) | (r.pick<uint32_t>({5, 13}) << 25);
        int64_t pc = 0x7100000000ll + (int64_t)(r.next() % (1u << 22)) * 4;
        int64_t before = r.pick<int64_t>({0, 4, 64, 4096});
        int64_t after = r.pick<int64_t>({4, 8, 256, 1 << 16});
        int64_t entry = pc - before, end = pc + after;
        auto [s, br] = lift_word(w, pc, entry, end);
        char in[96];
        std::snprintf(in, sizeof in, "%x %llx %llx %llx\n", w, (unsigned long long)pc, (unsigned long long)entry, (unsigned long long)end);
        each(in, std::string(br ? "BR " : "") + s + "\n");
    }
}

} // namespace

TEST(lift_words_digest) {
    Sha256 h;
    // HL_LIFT_DUMP=<folder>: the input words and this build's lines there, to diff against another build's `lift-words`
    const char* dump = std::getenv("HL_LIFT_DUMP");
    FILE* fi = dump ? std::fopen((std::string(dump) + "/lift_words.in").c_str(), "wb") : nullptr;
    FILE* fo = dump ? std::fopen((std::string(dump) + "/lift_words.cpp.txt").c_str(), "wb") : nullptr;
    lift_words(4000000, [&](const std::string& in, const std::string& line) {
        h.update((const uint8_t*)line.data(), line.size());
        if (fi) { std::fwrite(in.data(), 1, in.size(), fi); std::fwrite(line.data(), 1, line.size(), fo); }
    });
    if (fi) { std::fclose(fi); std::fclose(fo); }
    golden_check("lift_words.sha256", hex(h.finish()) + "\n");
}

// ldaxp / stlxp ([Recomps#1]) for every register and both sizes: register 31 is xzr / wzr, never SP
TEST(exclusive_pairs) {
    auto x = [](uint32_t n) { return n == 31 ? std::string("0ULL") : "c->x[" + std::to_string(n) + "]"; };
    auto w32 = [](uint32_t n) { return n == 31 ? std::string("0U") : "(uint32_t)c->x[" + std::to_string(n) + "]"; };
    auto dst = [](uint32_t n, const std::string& t) { return n == 31 ? "(void)(" + t + ");" : "c->x[" + std::to_string(n) + "] = (uint64_t)(" + t + ");"; };
    for (int sf = 0; sf < 2; sf++) {
        for (uint32_t i = 0; i < 32 * 32 * 32; i++) {
            uint32_t rt = i & 31, rt2 = (i >> 5) & 31, rn = i >> 10;
            uint32_t ins = (uint32_t)sf << 30 | rt2 << 10 | rn << 5 | rt;
            std::string t1 = sf ? "t1" : "(uint32_t)t", t2 = sf ? "t2" : "t >> 32";
            auto s = lift_word(0x887F8000 | ins, 0x7101000000, 0x7100000000, 0x7102000000).first;
            for (const std::string& want : {dst(rt, t1), dst(rt2, t2), "uint64_t a = c->x[" + std::to_string(rn) + "];"})
                if (s.find(want) == std::string::npos) { CHECK(s.find(want) != std::string::npos); std::printf("  ldaxp %08x: %s lacks %s\n", 0x887F8000 | ins, s.c_str(), want.c_str()); return; }
            for (uint32_t rs = 0; rs < 32; rs++) {
                std::string e = sf ? "stx128(c, c->x[" + std::to_string(rn) + "], " + x(rt) + ", " + x(rt2) + ")"
                                   : "stx64(c, c->x[" + std::to_string(rn) + "], (uint64_t)(uint32_t)" + w32(rt) + " | ((uint64_t)(uint32_t)" + w32(rt2) + " << 32))";
                std::string want = rs == 31 ? "(void)(" + e + ");" : "c->x[" + std::to_string(rs) + "] = (uint32_t)(" + e + ");";
                auto s2 = lift_word(0x88208000 | rs << 16 | ins, 0x7101000000, 0x7100000000, 0x7102000000).first;
                if (s2.find(want) == std::string::npos) { CHECK(s2.find(want) != std::string::npos); std::printf("  stlxp %08x: %s lacks %s\n", 0x88208000 | rs << 16 | ins, s2.c_str(), want.c_str()); return; }
            }
        }
    }
}

namespace {
Image fake_image(bool game, uint32_t word_at_drs) {
    int64_t base = 0x7100000000ll;
    size_t off = (size_t)(0x710045daacll - base), spin = (size_t)(0x71007a9d54ll - base);
    Image im;
    im.img.assign(0x1000 + spin + 4, 0);
    auto put = [&](size_t at, uint32_t w) { for (int i = 0; i < 4; i++) im.img[at + i] = (uint8_t)(w >> (8 * i)); };
    put(0x1000 + off, word_at_drs);
    uint32_t ws[3] = {0x91002268, 0x88dffd08, 0x35ffffc8};
    for (int i = 0; i < 3; i++) put(0x1000 + spin - 8 + 4 * i, ws[i]);
    im.base = base;
    im.file_off = 0x1000;
    im.text_size = im.orig_text_size = (int64_t)(spin + 4);
    im.game = game;
    return im;
}
} // namespace

TEST(drs_patch_applies_and_lifts_to_unconditional_branch) {
    CHECK_EQ(lift_word(0x54002568, 0x710045daac, 0x710045d420, 0x7100460000).first, std::string("if (cond(c, 8)) goto L_710045df58;"));
    CHECK_EQ(lift_word(0x1400012b, 0x710045daac, 0x710045d420, 0x7100460000).first, std::string("goto L_710045df58;"));

    Image im = fake_image(true, 0x54002568);
    game::patches(im);
    CHECK(im.patches.at(0x710045daac) == 0x1400012b);
    CHECK(im.patches.at(0x71007a9d4c) == 0x94000001);
    auto bl = lift_word(0x94000001, 0x71007a9d4c, 0x71007a9b90, 0x71007a9f80).first;
    CHECK(bl.find("f_71007a9d50(c);") != std::string::npos); // FullEnv turns this target into h_group_wait

    Image bad = fake_image(true, 0xd503201f);
    bool threw = false;
    try { game::patches(bad); } catch (const Error&) { threw = true; }
    CHECK(threw);

    Image other = fake_image(false, 0xd503201f);
    game::patches(other);
    CHECK(other.patches.empty());
}
