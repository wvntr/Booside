// ports of the Rust unit tests of freestanding_check.rs, smoke.rs, fake.rs, fps_census.rs and lprof.rs
#include "devtools.h"
#include "nso.h"
#include "test.h"
#include <cstring>

using namespace hl;
using Strs = std::vector<std::string>;

static Strs words(const std::string& s) { Strs v; size_t a = 0; while (a < s.size()) { size_t z = s.find(' ', a); if (z == std::string::npos) z = s.size(); v.push_back(s.substr(a, z - a)); a = z + 1; } return v; }
static std::string joinl(const Strs& v) { std::string o; for (size_t i = 0; i < v.size(); i++) o += (i ? "\n" : "") + v[i]; return o; }

TEST(freestanding_calls_as_the_regex) {
    auto c = freestanding::calls("f_71a(c); xf_1(c); _f_2(c); f_3g(c); f_(c); f_4 (c); (f_5b)(c); &f_6(c); f_71A(c); f_8(f_9(c));");
    CHECK((c == Strs{"f_71a", "f_6", "f_8", "f_9"}));
}

TEST(freestanding_options) {
    CHECK(freestanding::parse_ok(words("--words 10 --tables runtime/gen --target windows")));
    CHECK(!freestanding::parse_ok(words("--table runtime/gen")));
    CHECK(!freestanding::parse_ok(words("--words")));
}

TEST(smoke_game_functions) {
    // a definition, an indented line, no digits, upper case and another prefix do not count
    std::string shim = joinl({"B3_FN void f_7100b382c0(Ctx *c);", "void f_71007e1fe4(Ctx *c);  /* x */", "void f_7100b382c0(Ctx *c) {", " void f_7100aaaaaa(Ctx *c);",
                              "void f_71(Ctx *c);", "void f_7100ABCDEF(Ctx *c);", "void f_7200aaaaaa(Ctx *c);"});
    auto o = smoke::game_only(shim);
    CHECK((Strs(o.begin(), o.end()) == Strs{"f_71007e1fe4", "f_7100b382c0"}));
}

TEST(smoke_args) {
    auto o = smoke::parse(words("--lib a.so --repo r --prebuilt p --lib b.dll --target windows --wine wine64"));
    CHECK(o.prebuilt == std::optional<fs::path>("p"));
    CHECK((o.libs == std::vector<fs::path>{"a.so", "b.dll"}));
    CHECK(o.wine == std::optional<std::string>("wine64"));
    bool a = false, b = false;
    try { smoke::parse({"--lib"}); } catch (const Error&) { a = true; }
    try { smoke::parse({"--jobs", "4"}); } catch (const Error&) { b = true; }
    CHECK(a && b);
}

static const char* AT60 = "updates 100\na1 1000 10 900 50 50 0 100 0.5 0.1 1\nb2 1000 10 900 50 50 0 100 0.5 0.1 1\nc3 1000 10 900 50 50 0 100 1 0.1 2\n"
                          "d4 1000 10 900 50 50 0 100 0.65 0.1 1\ne5 10 1 5 0 0 0 10 1 1 1\nf6 10 1 5 0 0 0 10 1 1 1\ng7 10 1 5 0 0 0 10 1 1 1\n";
static const char* ABOVE = "updates 200\na1 1 1 1 1 1 1 1 1 1 1\nb2 1000 10 900 50 50 0 100 0.5 0.1 1\nc3 2000 10 1800 100 100 1500 200 0.5 -1 2\n"
                           "d4 2000 10 1800 100 100 0 200 0.5 0.1 1\ne5 20 1 10 0 0 0 20 1 1 1\ng7 10 1 5 0 0 0 10 0 0 0\nh8 10 1 5 0 0 0 10 1 1 1\nshort line\n"
                           "a1 2000 12 1800 100 100 500 200 0.5 1e-05 123456\n";
static const char* SITES = "# store function load op kind field\na1 f_a 0 0 f32+reg [x19 +16]\nc3 f_c 0 0 int32+1 [x8 +0]\n";

TEST(fps_census_classes_and_rows) {
    std::string head = "# clock updates: 100 at 60, 200 above; sites seen in both: 6";
    std::string a1 = "a1 f_a f32+reg   [x19 +16]      |     2000    12  90.0  25.0 1.00 |        0.5        0.5  1.00 | 1e-05, 1.235e+05";
    std::string tail = "# per-update sites (30+ repeat visits, half or more in consecutive updates): frame-locked 1, own clock 1, scaled 1, other 1";
    CHECK((fpscensus::report(AT60, ABOVE, SITES, false) == Strs{head, a1, tail}));
    Strs all = {head, a1, "c3 f_c int32+1   [x8 +0]        |     2000    10  90.0  75.0 1.00 |          1        0.5  2.00 | -1, 2",
                "d4 ? ?         ?              |     2000    10  90.0   0.0 1.00 |       0.65        0.5  1.30 | 0.1, 1",
                "b2 ? ?         ?              |     1000    10  90.0   0.0 0.50 |        0.5        0.5  1.00 | 0.1, 1",
                "e5 ? ?         ?              |       20     1 100.0   0.0 1.00 |          1          1  1.00 | 1, 1", tail};
    CHECK(fpscensus::report(AT60, ABOVE, SITES, true) == all);
}

TEST(lprof_report_of_a_sample) {
    std::string text = "# lprof 1.0 s, 7 samples, 1 rounds\nS 10 Main Thread 560000000050 5600000000a0 @1\nS 10 Main Thread 7f0000001010 5600000000b4\n"
                       "S 10 Main Thread 7f0000002000 5600000000a0 @3\nS 11 - 999 5600000000a0 5600000000a0 @3\nS 12 cafe 5600000000a0 @4\nS 13 beef dead 5600000000a0 @4\n"
                       "S 14 idle 7f0000002000 @5\nM 560000000000-560000001000 r-xp 00000000 00:00 0 /x/game.so\nM 7f0000000000-7f0000001000 r--p 00000000 00:00 0 /usr/lib/libc.so.6\n"
                       "M 7f0000001000-7f0000003000 r-xp 00001000 00:00 0 /usr/lib/libc.so.6\nM 7f0000004000-7f0000005000 rw-p 00000000 00:00 0 [heap]\n";
    auto syms = [](const std::string& f) -> lprof::Syms {
        if (f == "/x/game.so") return {{0xa0, "f_a"}, {0xb0, "f_b2"}, {0xb0, "f_b"}};
        if (f == "/usr/lib/libc.so.6") return {{0x1000, "memcpy@@GLIBC_2.2.5"}, {0x2000, "__futex_abstimed_wait64@@GLIBC_PRIVATE"}};
        return {};
    };
    std::string want = "7 samples, 5 threads; busy = innermost frame not waiting in libc\n"
        "  thread 10 Main_Thread                  busy  66.7% of 3 samples\n  thread 11 -                            busy 100.0% of 1 samples\n"
        "  thread 12 cafe                         busy 100.0% of 1 samples\n  thread 13 beef                         busy 100.0% of 1 samples\n"
        "  thread 14 idle                         busy   0.0% of 1 samples\n\n"
        "== thread 10 Main_Thread: 2 busy samples (percentages of those)\n  self:\n     50.0%  game.so+50\n     50.0%  libc.so.6:memcpy@@GLIBC_2.2.5\n  incl:\n"
        "     50.0%  game.so+50\n     50.0%  game.so:f_a\n     50.0%  libc.so.6:memcpy@@GLIBC_2.2.5\n     50.0%  game.so:f_b2\n\n"
        "== thread 11 -: 1 busy samples (percentages of those)\n  self:\n    100.0%  ?999\n  incl:\n    100.0%  ?999\n    100.0%  game.so:f_a\n\n"
        "== thread 12 cafe: 1 busy samples (percentages of those)\n  self:\n    100.0%  game.so:f_a\n  incl:\n    100.0%  game.so:f_a\n\n"
        "== thread 13 beef: 1 busy samples (percentages of those)\n  self:\n    100.0%  ?dead\n  incl:\n    100.0%  ?dead\n    100.0%  game.so:f_a";
    CHECK_EQ(joinl(lprof::report(text, 6, 25, syms)), want);
    CHECK(lprof::elf_syms(Bytes{0x7f, 'E', 'L', 'F', 1, 1}).empty());
}

TEST(fake_args) {
    auto a = fake::parse(words("o.nso --ld --no-relax 40 --extra x.s --seed 7 --ld -init=f"));
    CHECK(a.out == fs::path("o.nso") && a.n == 40 && a.seed == 7 && (a.extra == std::vector<fs::path>{"x.s"}));
    CHECK((a.ld == Strs{"--no-relax", "-init=f"}));
    CHECK(fake::parse({"o"}).n == 300);
    bool t = false;
    try { fake::parse({"o", "--ld"}); } catch (const Error&) { t = true; }
    CHECK(t);
}

TEST(fake_gen_c_is_seeded) {
    fake::Rng r1{1}, r2{1}, r3{2};
    std::string a = fake::gen_c(30, r1);
    CHECK(a == fake::gen_c(30, r2));
    CHECK(a != fake::gen_c(30, r3));
    size_t n = 0;
    for (size_t p = 0; (p = a.find("i64 g", p)) != std::string::npos; p += 5) n++;
    CHECK_EQ(n, (size_t)60);
    std::string end = "= {g0, g3, g6, g9, g12, g15, g18, g21, g24, g27};\n";
    CHECK(a.size() >= end.size() && a.compare(a.size() - end.size(), end.size(), end) == 0);
}

// an ELF of 3 PT_LOADs (and a PT_DYNAMIC) -> NSO -> nso2elf gives the segments, the bss and the build ID back
TEST(fake_nso_round_trip) {
    Bytes text(0x22, 0);
    auto p32 = [](Bytes& b, size_t o, uint32_t v) { for (int k = 0; k < 4; k++) b[o + k] = (uint8_t)(v >> (8 * k)); };
    p32(text, 4, 8);
    std::memcpy(&text[8], "MOD0", 4);
    const uint32_t mv[3] = {0x2000 - 8, 0x2040 - 8, 0x2060 - 8};
    for (size_t k = 0; k < 3; k++) p32(text, 12 + 4 * k, mv[k]);
    Bytes ro(0x40);
    for (size_t i = 0; i < 0x40; i++) ro[i] = i < 0x19 ? 0 : (uint8_t)i; // a null symbol, then an empty dynstr
    Bytes data;
    auto p64 = [](Bytes& b, uint64_t v) { for (int k = 0; k < 8; k++) b.push_back((uint8_t)(v >> (8 * k))); };
    for (auto [t, v] : {std::pair<uint64_t, uint64_t>{6, 0x1000}, {5, 0x1018}, {10, 1}, {0, 0}}) { p64(data, t); p64(data, v); }
    Bytes elf(0x40, 0);
    std::memcpy(elf.data(), "\x7f" "ELF", 4);
    elf[0x20] = 0x40;
    elf[0x38] = 4;
    struct S { uint32_t t; uint64_t off, va; const Bytes* d; uint64_t msz; };
    for (S s : {S{1, 0x1000, 0, &text, 0x22}, S{2, 0x1200, 0x2000, &data, 0x40}, S{1, 0x1100, 0x1000, &ro, 0x40}, S{1, 0x1200, 0x2000, &data, 0x60}}) {
        Bytes h;
        for (int k = 0; k < 4; k++) h.push_back((uint8_t)(s.t >> (8 * k)));
        for (int k = 0; k < 4; k++) h.push_back(0);
        for (uint64_t v : {s.off, s.va, s.va, (uint64_t)s.d->size(), s.msz, (uint64_t)0x1000}) p64(h, v);
        elf.insert(elf.end(), h.begin(), h.end());
    }
    elf.resize(0x1300, 0);
    std::copy(text.begin(), text.end(), elf.begin() + 0x1000);
    std::copy(ro.begin(), ro.end(), elf.begin() + 0x1100);
    std::copy(data.begin(), data.end(), elf.begin() + 0x1200);
    auto [nso, sizes] = fake::elf2nso(elf);
    CHECK((sizes == std::array<size_t, 3>{0x24, 0x40, 0x40}));
    CHECK(nso[12] == 7 && u32_at(nso, 0x3c) == 0x20);
    Converted c = nso2elf(nso);
    CHECK(c.hashes_ok);
    text.resize(0x24, 0);
    Bytes all = text;
    all.insert(all.end(), ro.begin(), ro.end());
    all.insert(all.end(), data.begin(), data.end());
    Bytes id = sha256(all.data(), all.size());
    CHECK_EQ(c.report[3], "build id " + hex(id.data(), 20));
    const std::pair<size_t, const Bytes*> segs[] = {{0, &text}, {0x1000, &ro}, {0x2000, &data}};
    for (auto& [va, d] : segs) CHECK(std::equal(d->begin(), d->end(), c.elf.begin() + 0x1000 + va));
    bool t = false;
    try { fake::elf2nso(Bytes(elf.begin(), elf.begin() + 0x40 + 0x38 * 2)); } catch (const Error& e) { t = std::string(e.what()) == "a segment past the end of the file"; }
    CHECK(t);
}
