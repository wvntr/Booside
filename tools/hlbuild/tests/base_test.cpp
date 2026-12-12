// ports of the Rust unit tests of util, py, layout, target and nso
#include "layout.h"
#include "nso.h"
#include "py.h"
#include "target.h"
#include "test.h"
#include <cmath>

using namespace hl;

TEST(repr_matches_python) {
    struct { double v; const char* want; } cases[] = {
        {0.5, "0.5"}, {std::ldexp(1.0, -5), "0.03125"}, {std::ldexp(1.0, -14), "6.103515625e-05"},
        {std::ldexp(1.0, -64), "5.421010862427522e-20"}, {std::ldexp(1.0, 64), "1.8446744073709552e+19"},
        {std::ldexp(1.0, 50), "1125899906842624.0"}, {std::ldexp(1.0, 54), "1.8014398509481984e+16"}, {31.0, "31.0"},
        {-0.125, "-0.125"}, {0.0001, "0.0001"}, {1e16, "1e+16"}, {-1.9375, "-1.9375"}, {std::ldexp(1.0, -25), "2.9802322387695312e-08"},
    };
    for (auto& c : cases) CHECK_EQ(py_repr(c.v), std::string(c.want));
}

TEST(sha256_vectors) {
    auto h = [](const std::string& s) { return hex(sha256((const uint8_t*)s.data(), s.size())); };
    CHECK_EQ(h(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(h("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK_EQ(h(std::string(1000, 'a')), std::string("41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"));
}

TEST(small_formats) {
    CHECK_EQ(hx(255), std::string("ff"));
    CHECK_EQ(hx(-255), std::string("-ff"));
    CHECK_EQ(fmt_secs(65.0), std::string("1m05s"));
    CHECK_EQ(fmt_secs(4.24), std::string("4.2s"));
    CHECK_EQ(sext(0x80, 8), (int64_t)-128);
    CHECK_EQ(bits(0xF0, 7, 4), 15u);
}

TEST(spellings) {
    using namespace hl::py;
    CHECK_EQ(repr_str("ab"), std::string("'ab'"));
    CHECK_EQ(repr_str("it's"), std::string("\"it's\""));
    CHECK_EQ(repr_str("a\tb\\"), std::string("'a\\tb\\\\'"));
    CHECK_EQ(repr_str("\xC3\xA9\xE6\xBC\xA2"), std::string("'\xC3\xA9\xE6\xBC\xA2'"));
    CHECK_EQ(repr_bytes(std::string("PAT\0", 4)), std::string("b'PAT\\x00'"));
    CHECK_EQ(json_str("a\"\xC3\xA9\xF0\x9F\x98\x80"), std::string("\"a\\\"\\u00e9\\ud83d\\ude00\""));
    CHECK((splitlines("a\r\nb\rc\n\nd") == std::vector<std::string>{"a", "b", "c", "", "d"}));
    CHECK((splitlines("a\n") == std::vector<std::string>{"a"}));
    CHECK(int0("0x100") == 256);
    CHECK(int0("-0x1_0") == -16);
    CHECK(int0("256") == 256);
    CHECK(!int0("0100"));
    CHECK(int0("0") == 0);
    struct { double v; int p; const char* want; } g[] = {
        {0.1656, 4, "0.1656"}, {123456.0, 4, "1.235e+05"}, {1e-5, 4, "1e-05"}, {0.0001, 4, "0.0001"}, {100.0, 4, "100"},
        {1234.5, 4, "1234"}, {9.99995, 4, "10"}, {-0.0, 4, "-0"}, {0.25, 1, "0.2"}, {std::nan(""), 4, "nan"},
    };
    for (auto& c : g) CHECK_EQ(fmt_g(c.v, c.p), std::string(c.want));
}

TEST(program_folders) {
    using layout::folders_in;
    fs::path r = "/w";
    auto a = folders_in(r, std::nullopt, 0);
    CHECK(a.targets == fs::path("/w/targets") && a.build == fs::path("/w/build") && a.gen == fs::path("/w/runtime/gen"));
    auto b = folders_in(r, std::nullopt, 1);
    CHECK(b.targets == fs::path("/w/targets/program1") && b.build == fs::path("/w/build/program1") && b.gen == fs::path("/w/build/program1/gen"));
    auto c = folders_in(r, fs::path("/d"), 0);
    CHECK(c.targets == fs::path("/d/targets") && c.build == fs::path("/d/build") && c.gen == fs::path("/d/build/gen"));
    CHECK(folders_in(r, fs::path("/d"), 1).build == fs::path("/d/build/program1"));
}

TEST(cpu_levels) {
    using V = std::vector<std::string>;
    CHECK(level_flags(1) == V{});
    CHECK(level_flags(2) == V{"-march=x86-64-v2"});
    CHECK(level_flags(3) == V{"-march=x86-64-v3"});
    CHECK(resolve_level_flags(1, [](const V&) -> bool { throw std::runtime_error("level 1 must not probe"); }) == V{});
    CHECK(resolve_level_flags(3, [](const V&) { return true; }) == V{"-march=x86-64-v3"});
    // Clang < 12 rejects -march=x86-64-vN: fall back to equivalent -m... feature flags, else baseline
    auto no_v = [](const V& f) { for (auto& a : f) if (a.rfind("-march=x86-64-v", 0) == 0) return false; return true; };
    CHECK(resolve_level_flags(2, no_v) == level_feature_flags(2));
    CHECK(resolve_level_flags(3, no_v) == level_feature_flags(3));
    CHECK(resolve_level_flags(3, [](const V&) { return false; }) == V{});
    CHECK(host_level() >= 1 && host_level() <= 3);
    Target other = host_target() == Target::Windows ? Target::Linux : Target::Windows;
    CHECK_EQ(selected_level(other), 1); // a build for another system never takes this PC's level
}

TEST(nso2elf_of_the_stand_ins) {
    for (const char* n : {"main.nso", "sdk.nso"}) {
        Converted c = nso2elf(read_file(fs::path(HL_TESTDATA) / "fake_main" / n));
        CHECK(c.hashes_ok);
        CHECK(c.elf.size() > 0x1000 && std::memcmp(c.elf.data(), "\x7f" "ELF", 4) == 0);
    }
    bool threw = false;
    try { nso2elf(Bytes(0x200, 0)); } catch (const Error&) { threw = true; }
    CHECK(threw);
}
