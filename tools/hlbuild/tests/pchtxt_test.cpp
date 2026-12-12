// ports of the Rust unit tests of pchtxt.rs, among them the random mod folders whose output is the golden
// testdata/golden/pchtxt_mods.txt (made by pchtxt.py, then matched by the Rust port, now by this one). The generator
// keeps the Rust program's order of calls to the random numbers: every draw is its own statement.
#include "golden.h"
#include "nso.h"
#include "pchtxt.h"
#include "py.h"
#include "test.h"
#include <algorithm>
#include <cstdio>
#include <map>

using namespace hl;
using namespace hl::pchtxt;

namespace {

struct Rng {
    uint64_t s;
    uint64_t u() { // splitmix64
        s += 0x9e3779b97f4a7c15ull;
        uint64_t z = (s ^ (s >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    double f() { return (double)(u() >> 11) / (double)(1ull << 53); }
    bool p(double x) { return f() < x; }
    size_t range(size_t lo, size_t hi) { return lo + (size_t)(u() % (hi - lo)); }
    template <class T> T pick(std::initializer_list<T> xs) { return *(xs.begin() + range(0, xs.size())); }
};

const std::vector<std::string> WORDS = {"Speed", "Infinite magic", "No HUD", "Camera", "FPS", "", "", "Fix", "Fix", "Unlock = all",
                                         "Gr\xC3\xB6\xC3\x9F" "e", "\xE8\xA6\x96\xE7\x82\xB9"};
const size_t TEXT = 0x3000; // the stand-in's text size
const int CASES = 60;

std::string hexw(unsigned long long v, int width) { char b[40]; std::snprintf(b, sizeof b, "%0*llx", width, v); return b; }
std::string join(const std::vector<std::string>& v, const std::string& sep) { std::string o; for (size_t i = 0; i < v.size(); i++) o += (i ? sep : "") + v[i]; return o; }
std::string pick_word(Rng& r) { return WORDS[r.range(0, WORDS.size())]; }

std::string gen_pchtxt(Rng& r, const std::string& bid) {
    std::vector<std::string> out;
    if (r.p(0.9)) {
        std::string id;
        if (r.p(0.95)) id = bid;
        else {
            uint64_t a = r.u(), b = r.u();
            uint32_t c = (uint32_t)r.u();
            id = hexw(a, 16) + hexw(b, 16) + hexw(c, 8);
        }
        out.push_back("@nsobid-" + id);
    }
    size_t shift = 0;
    if (r.p(0.3)) { out.push_back("@flag offset_shift 0x100"); shift = 0x100; }
    size_t nblocks = r.range(1, 5);
    for (size_t bi = 0; bi < nblocks; bi++) {
        if (r.p(0.8)) out.push_back("// " + pick_word(r));
        if (r.p(0.2)) out.push_back(r.pick<std::string>({"@little-endian", "@big-endian", "@flag little-endian", "# a comment", ""}));
        out.push_back(r.pick<std::string>({"@enabled", "@enabled", "@disabled"}));
        size_t nrecs = r.range(0, 5);
        for (size_t ri = 0; ri < nrecs; ri++) {
            size_t off = r.range(0, TEXT - 64) + 0x100 - shift;
            double k = r.f();
            std::string val;
            if (k < 0.5) {
                int w = (int)(2 * r.range(1, 9));
                uint64_t v = r.u();
                val = hexw(v, w); // a minimum width, as Python's %0*x: 15 digits are an odd count
            } else if (k < 0.75) {
                val = "\"" + r.pick<std::string>({"abc", "a\\nb", "\\x41\\x42", "q\\\"x", "\\101\\7", "\\u00e9", "tab\\there", "\xC3\xA9"}) + "\"";
            } else if (k < 0.77) { // mistakes and odd escapes
                val = "\"" + r.pick<std::string>({"\\u4e2d", "\\x4", "\\q", "\xE6\xBC\xA2"}) + "\"";
            } else if (k < 0.78) val = "abc"; // an odd number of digits
            else if (k < 0.79) {
                off = r.pick<size_t>({TEXT * 64, 0}); // outside the program / before it
                val = "aabb";
            } else {
                uint32_t v = (uint32_t)r.u();
                val = hexw(v, 8);
            }
            std::string end = r.p(0.98) ? r.pick<std::string>({"", "", " // note", "\t"}) : "zz";
            out.push_back(hexw(off, 1) + " " + val + end);
        }
    }
    if (r.p(0.1)) { out.push_back("@stop"); out.push_back("garbage after stop"); }
    return join(out, "\n") + r.pick<std::string>({"\n", "", "\r\n"});
}

Bytes gen_ips(Rng& r, bool big) {
    std::string head = big ? "IPS32" : "PATCH";
    Bytes out(head.begin(), head.end());
    size_t n = r.range(0, 6);
    for (size_t i = 0; i < n; i++) {
        uint32_t off = (uint32_t)(r.range(0, TEXT - 64) + 0x100);
        for (int b = big ? 0 : 1; b < 4; b++) out.push_back((uint8_t)(off >> (24 - 8 * b)));
        if (r.p(0.3)) {
            out.push_back(0); out.push_back(0);
            uint16_t len = (uint16_t)r.range(1, 40);
            out.push_back((uint8_t)(len >> 8)); out.push_back((uint8_t)len);
            out.push_back((uint8_t)r.u());
        } else {
            size_t m = r.range(1, 12);
            Bytes data;
            for (size_t k = 0; k < m; k++) data.push_back((uint8_t)r.u());
            out.push_back((uint8_t)(data.size() >> 8)); out.push_back((uint8_t)data.size());
            out.insert(out.end(), data.begin(), data.end());
        }
    }
    std::string eof = big ? "EEOF" : "EOF";
    out.insert(out.end(), eof.begin(), eof.end());
    if (r.p(0.2)) out.resize(out.size() - 2); // truncated
    return out;
}

void put_file(const fs::path& p, const Bytes& data) {
    fs::create_directories(p.parent_path());
    write_file(p, data);
}

// a mods folder in `d`; -> the text of its mods.ini
std::string make_case(Rng& r, const fs::path& d, const std::string& bid) {
    std::vector<std::string> names;
    size_t nmods = r.range(1, 5);
    for (size_t mi = 0; mi < nmods; mi++) {
        std::string m = r.pick<std::string>({"Speed Mod", "cam", "Zeta", "alpha", "\xC3\x9Cnicode mod", "x"});
        size_t nfiles = r.range(1, 4);
        for (size_t fi = 0; fi < nfiles; fi++) {
            std::string sub = r.pick<std::string>({"", "exefs/", "exefs/", "Extra/"});
            std::string name;
            Bytes data;
            if (r.p(0.3)) {
                // the upper-case name is 48 digits long: beside '<bid>.ips' it would be the same file on NTFS
                size_t which = r.range(0, 3);
                if (which == 0) { size_t n = r.pick<size_t>({40, 64, 32}); name = bid.substr(0, n) + ".ips"; }
                else if (which == 1) name = "notabuildid.ips";
                else name = py::to_upper(bid.substr(0, 48)) + ".IPS";
                bool big = r.p(0.5);
                data = gen_ips(r, big);
            } else {
                name = r.pick<std::string>({"main", "patch", "Patch2", "readme"}) + ".pchtxt";
                std::string t = gen_pchtxt(r, bid);
                data.assign(t.begin(), t.end());
                if (r.p(0.1)) data.insert(data.begin(), {0xef, 0xbb, 0xbf});
            }
            std::string rel = r.p(0.85) ? m + "/" + sub + name : name;
            put_file(d / utf8_path(rel), data);
            names.push_back(rel);
        }
        if (r.p(0.2)) fs::create_directories(d / utf8_path(m) / "romfs");
    }
    if (r.p(0.3)) fs::create_directories(d / "Texture pack" / utf8_path(r.pick<std::string>({"romfs", "inner/romfs"})));
    std::vector<std::string> ini{"[mods]"};
    for (auto& n : names) {
        if (r.p(0.3)) {
            std::string k;
            switch (r.range(0, 6)) {
            case 0: k = n; break;
            case 1: k = n.substr(0, n.find('/')); break;
            case 2: k = py::to_upper(n); break;
            case 3: k = n + " :: #1"; break;
            case 4: k = n + "::" + pick_word(r); break;
            default: k = n + "  ::  #2";
            }
            ini.push_back(k + " = " + r.pick<std::string>({"off", "on", "OFF ; why", "0", "yes", "maybe"}));
        }
    }
    ini.push_back(r.pick<std::string>({"", "[other]\nx = off", "; comment"}));
    return join(ini, "\n") + "\n";
}

// text, rodata and data at file offset 0x1000 + image offset, as nso2elf writes them
Bytes stand_in_elf(Rng& r) {
    Bytes e(0x1000, 0);
    const uint8_t magic[7] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    std::copy(magic, magic + 7, e.begin());
    put_u64(e, 0x20, 0x40);
    const uint8_t sizes[4] = {0x38, 0, 3, 0};
    std::copy(sizes, sizes + 4, e.begin() + 0x36);
    const size_t segs[3][2] = {{0, TEXT}, {TEXT, 0x800}, {TEXT + 0x800, 0x400}};
    for (int i = 0; i < 3; i++) {
        size_t p = 0x40 + 0x38 * i, va = segs[i][0], n = segs[i][1];
        e[p] = 1;
        put_u64(e, p + 8, 0x1000 + va); put_u64(e, p + 16, va); put_u64(e, p + 24, va); put_u64(e, p + 32, n); put_u64(e, p + 40, n);
    }
    for (size_t i = 0; i < TEXT + 0xc00; i++) e.push_back((uint8_t)r.u());
    return e;
}

std::string sha_hex(const Bytes& b) { return hex(sha256(b.data(), b.size())); }

} // namespace

// random mod folders: `mods-tree` with and without the main, then `mods-apply` (exit code, stdout, stderr, the ELF)
TEST(random_mod_folders) {
    fs::path t = fs::temp_directory_path() / "hl_pchtxt_cpp";
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t);
    Rng r{1};
    Bytes nso(0x100, 0);
    std::memcpy(nso.data(), "NSO0", 4);
    for (size_t i = 0x40; i < 0x54; i++) nso[i] = (uint8_t)r.u(); // a GNU build ID: 20 bytes, then zeros
    std::string bid = hex(nso.data() + 0x40, 0x20);
    Bytes elf = stand_in_elf(r);
    fs::path main = t / "main.nso";
    write_file(main, nso);
    write_file(t / "main.elf", elf);
    std::string g;
    int applied = 0, failed = 0;
    for (int i = 0; i < CASES; i++) {
        fs::path d = t / ("case" + std::to_string(i)), mods = d / "mods";
        fs::create_directories(mods);
        std::string ini = make_case(r, mods, bid);
        write_file(d / "mods.ini", Bytes(ini.begin(), ini.end()));
        Settings settings = read_settings(d / "mods.ini");
        g += "== case " + std::to_string(i) + "\n";
        for (int w = 0; w < 2; w++) {
            g += w == 0 ? "-- tree\n" : "-- tree without main\n";
            try {
                auto lines = tree(mods, w == 0 ? std::optional<fs::path>(main) : std::nullopt, settings);
                g += join(lines, "\n") + "\n";
            } catch (const ModError& e) { g += std::string("error: ") + e.what() + "\n"; }
        }
        std::string out;
        Bytes patched = elf;
        try {
            auto m = load_mods(mods, main, settings);
            size_t n = apply(patched, m, [&](const std::string& l) { out += l + "\n"; });
            applied++;
            g += "-- apply exit 0\n" + out + std::to_string(n) + " bytes patched -> out.elf\n-- elf " + sha_hex(patched) + "\n";
        } catch (const ModError& e) {
            failed++;
            g += "-- apply exit 1\n" + out + "error: " + e.what() + "\n-- elf none\n";
        }
    }
    fs::remove_all(t, ec);
    CHECK(applied > 5 && failed > 5); // the cases must reach both sides
    std::replace(g.begin(), g.end(), '\\', '/'); // rel() keeps '\\' on Windows
    golden_check("pchtxt_mods.txt", g);
}

static std::string esc(const std::string& s) { try { auto b = unescape(s); return std::string(b.begin(), b.end()); } catch (const Error& e) { return std::string("ERR:") + e.what(); } }

TEST(unescape_is_pythons_unicode_escape) {
    CHECK_EQ(esc("\\x41\\x42"), std::string("AB"));
    CHECK_EQ(esc("\\101\\7"), std::string("A\x07"));
    CHECK_EQ(esc("\\u00e9"), std::string("\xe9"));
    CHECK_EQ(esc("q\\\"x"), std::string("q\"x"));
    CHECK_EQ(esc("\\q"), std::string("\\q"));
    CHECK_EQ(esc("tab\\there"), std::string("tab\there"));
    CHECK_EQ(esc("\xC3\xA9"), std::string("\xe9"));
    CHECK_EQ(esc("\\x4"), std::string("ERR:'unicodeescape' codec can't decode bytes in position 0-2: truncated \\xXX escape"));
    CHECK_EQ(esc("\\u4e2d"), std::string("ERR:'latin-1' codec can't encode character '\\u4e2d' in position 0: ordinal not in range(256)"));
    CHECK_EQ(esc("\xE6\xBC\xA2"), std::string("ERR:'latin-1' codec can't encode character '\\u6f22' in position 0: ordinal not in range(256)"));
    CHECK_EQ(esc("a\\"), std::string("ERR:'unicodeescape' codec can't decode byte 0x5c in position 1: \\ at end of string"));
    CHECK_EQ(esc("\\U0011ffff"), std::string("ERR:'unicodeescape' codec can't decode bytes in position 0-9: illegal Unicode character"));
}

static std::string ips_str(const Bytes& d) {
    try {
        std::string s;
        for (auto& r : parse_ips(d, "p")) s += std::to_string(r.off) + ":" + hex(r.data) + ":" + std::to_string(r.where) + ";";
        return s;
    } catch (const ModError& e) { return std::string("ERR:") + e.what(); }
}
static Bytes cat(std::initializer_list<Bytes> parts) { Bytes o; for (auto& p : parts) o.insert(o.end(), p.begin(), p.end()); return o; }
static Bytes bs(const char* s) { return Bytes(s, s + std::strlen(s)); }

TEST(ips_eof_truncation_size_and_rle) {
    Bytes ips = cat({bs("PATCH"), {0, 1, 0x10, 0, 2, 0xaa, 0xbb}, {0, 1, 0x20, 0, 0, 0, 5, 0x7f}, bs("EOF")});
    std::string want = "16:aabb:1;32:7f7f7f7f7f:2;";
    CHECK_EQ(ips_str(ips), want);
    CHECK_EQ(ips_str(cat({ips, {0, 0x10, 0}})), want); // EOF and a truncation size
    CHECK_EQ(ips_str(Bytes(ips.begin(), ips.end() - 2)), std::string("ERR:p: ends without EOF"));
    // a record at offset 0x454f46 ('EOF') is not the end when more than a truncation size follows
    CHECK_EQ(ips_str(cat({bs("PATCHEOF"), {0, 2, 1, 2}, bs("EOF")})), std::to_string(0x454f46 - 0x100) + ":0102:1;");
    CHECK_EQ(ips_str(cat({bs("IPS32"), {0, 0, 1, 0x10, 0, 1, 9}, bs("EEOF")})), std::string("16:09:1;"));
    CHECK_EQ(ips_str(bs("IPS")), std::string("ERR:p: not an IPS / IPS32 file"));
}

TEST(settings_keys_and_build_ids) {
    fs::path ini = fs::temp_directory_path() / "hl_pchtxt_ini_cpp";
    std::string text = "\xEF\xBB\xBF[mods]\ncam = off ; why\nb = on;x\nc=off\t#x\nx = maybe\n; y = off\n[other]\nd = off\n[ Mods ]\n"
                       "e/f.pchtxt  ::  #2 = Yes\ng = a = on\r\nh = 0\n";
    write_file(ini, Bytes(text.begin(), text.end()));
    Settings s = read_settings(ini);
    fs::remove(ini);
    std::map<std::string, bool> got(s.begin(), s.end());
    std::map<std::string, bool> want{{"c", false}, {"cam", false}, {"e/f.pchtxt :: #2", true}, {"g = a", true}, {"h", false}};
    CHECK(got == want);
    CHECK_EQ(norm_key("  Cam\\Exefs\\Main.pchtxt::Speed  "), std::string("cam/exefs/main.pchtxt :: speed"));
    CHECK_EQ(norm_key("x  ::  #2"), std::string("x :: #2"));
    CHECK_EQ(norm_key("a :: b::c"), std::string("a :: b :: c"));
    std::vector<Block> blocks;
    for (const char* t : {"Speed", "", "Fix", "Fix"}) blocks.push_back({t, true, {}});
    CHECK((block_keys("m\\f.pchtxt", blocks) == std::vector<std::string>{"m/f.pchtxt :: Speed", "m/f.pchtxt :: #2", "m/f.pchtxt :: #3", "m/f.pchtxt :: #4"}));
    CHECK(same_build("ABC000", "abc") && same_build("abc", "abc0") && same_build("0", "00"));
    CHECK(!same_build("abc0001", "abc"));
}

TEST(code_cave_in_segment_page_padding) {
    const int64_t H = NSO_HEADER;
    Bytes base_elf = nso2elf(read_file(fs::path(HL_TESTDATA) / "fake_main" / "main.nso")).elf;
    auto segs0 = load_segments(base_elf);
    CHECK_EQ(segs0.size(), (size_t)3);
    int64_t text_sz = segs0[0].filesz, ro_va = segs0[1].vaddr, ro_sz = segs0[1].filesz, data_va = segs0[2].vaddr, data_sz = segs0[2].filesz;
    // fake_main has trailing page padding after .text and .rodata, and .shstrtab right after .data
    CHECK(segs0[0].pad_end > text_sz && segs0[0].pad_end == ro_va);
    CHECK(segs0[1].pad_end > ro_va + ro_sz && segs0[1].pad_end == data_va);
    CHECK_EQ(segs0[2].pad_end, data_va + data_sz);

    // Patch 1064 bytes into .text page padding + 2 unaligned bytes further into the cave + 32 bytes into .rodata padding
    Bytes cave(1064);
    for (size_t i = 0; i < cave.size(); i++) cave[i] = (uint8_t)(i & 0xff);
    Bytes ro_blob(32, 0x55);
    std::vector<Mod> mods{{"live_cloth.pchtxt", "Live Cloth",
                           {{text_sz, cave, "live_cloth.pchtxt:4"}, {text_sz + 0x430, {0xaa, 0xbb}, "live_cloth.pchtxt:5"}, {ro_va + ro_sz, ro_blob, "live_cloth.pchtxt:6"}}}};
    Bytes patched = base_elf;
    std::vector<std::string> logs;
    size_t n = apply(patched, mods, [&](const std::string& l) { logs.push_back(l); });
    CHECK_EQ(n, (size_t)(1064 + 2 + 32));

    // PT_LOAD[0] grew and rounded up to 4 bytes (PF_X); PT_LOAD[1] grew to cover rodata padding
    auto segs1 = load_segments(patched);
    CHECK_EQ(segs1[0].filesz, text_sz + 0x434);
    CHECK_EQ(segs1[0].memsz, text_sz + 0x434);
    CHECK_EQ(segs1[1].filesz, ro_sz + 32);
    CHECK_EQ(segs1[1].memsz, ro_sz + 32);
    // Bytes landed at file offset 0x1000 + vaddr
    CHECK(std::equal(cave.begin(), cave.end(), patched.begin() + 0x1000 + text_sz));
    CHECK(std::equal(ro_blob.begin(), ro_blob.end(), patched.begin() + 0x1000 + ro_va + ro_sz));
    // the .text section header's sh_size is not touched: the lifter reads orig_text_size from it (checked with the lifter's Image, once ported)
    auto has_log = [&](const std::string& part) { return std::any_of(logs.begin(), logs.end(), [&](const std::string& l) { return l.find(part) != std::string::npos; }); };
    CHECK(has_log("segment 0x0 extended"));
    char buf[64];
    std::snprintf(buf, sizeof buf, "segment 0x%llx extended", (unsigned long long)ro_va);
    CHECK(has_log(buf));

    // IPS32 patching into the same .text code cave also works
    Bytes ips = bs("IPS32");
    uint32_t off = (uint32_t)(text_sz + H);
    for (int b = 0; b < 4; b++) ips.push_back((uint8_t)(off >> (24 - 8 * b)));
    ips.push_back((uint8_t)(cave.size() >> 8)); ips.push_back((uint8_t)cave.size());
    ips.insert(ips.end(), cave.begin(), cave.end());
    for (char c : std::string("EEOF")) ips.push_back((uint8_t)c);
    Mod ips_mod{"mod.ips", "", {}};
    for (auto& rc : parse_ips(ips, "mod.ips")) ips_mod.recs.push_back({rc.off, rc.data, "mod.ips:" + std::to_string(rc.where)});
    Bytes patched_ips = base_elf;
    apply(patched_ips, {ips_mod}, [](const std::string&) {});
    CHECK_EQ(load_segments(patched_ips)[0].filesz, text_sz + 1064);

    // Refusals: crossing out of .text page padding into .rodata, past .rodata into .data, or past .data into .shstrtab
    struct { int64_t off; size_t len; } bad[] = {{ro_va - 4, 8}, {data_va - 4, 8}, {data_va + data_sz, 4}};
    for (auto& b : bad) {
        Bytes e = base_elf;
        bool threw = false;
        try { apply(e, {{"bad.pchtxt", "", {{b.off, Bytes(b.len, 1), "bad.pchtxt:1"}}}}, [](const std::string&) {}); } catch (const ModError&) { threw = true; }
        CHECK(threw);
    }
}
