// ports of the Rust unit tests of nup.rs: a .nup as SPEC.md lays it out, raw extents
#include "nup.h"
#include "test.h"
#include "zstd_fixture.h"
#include <fstream>
#include <map>

using namespace hl;
using Files = std::vector<std::pair<std::string, std::string>>;
struct Pkg { uint64_t tid; uint8_t kind; uint32_t ver; Files exefs, romfs; };

static const uint32_t NO_DIR = 0xFFFFFFFFu;
static std::map<std::string, std::string> g_zstd; // content -> its zstd frame, for the files stored with codec 1
static void put(Bytes& b, uint64_t v, int n) { for (int i = 0; i < n; i++) b.push_back((uint8_t)(v >> (8 * i))); }
static void set(Bytes& b, size_t o, uint64_t v, int n) { for (int i = 0; i < n; i++) b[o + i] = (uint8_t)(v >> (8 * i)); }

static Bytes build(const std::vector<Pkg>& pkgs) {
    std::string pool;
    auto name = [&](const std::string& s) { uint32_t o = (uint32_t)pool.size(); pool += s; return std::pair<uint32_t, uint32_t>{o, (uint32_t)s.size()}; };
    struct Node { bool dir; size_t id; };
    std::vector<std::pair<uint32_t, uint32_t>> dirs;
    std::vector<std::vector<Node>> tree;
    std::vector<std::pair<std::pair<uint32_t, uint32_t>, std::string>> files;
    struct Rec { uint64_t tid; uint32_t root, e, r, ver; uint8_t kind; };
    std::vector<Rec> recs;
    for (auto& p : pkgs) {
        size_t root = dirs.size();
        dirs.push_back(name(""));
        tree.emplace_back();
        auto sub = [&](const std::string& label, const Files& list) {
            size_t d = dirs.size();
            dirs.push_back(name(label));
            tree.emplace_back();
            tree[root].push_back({true, d});
            for (auto& [path, data] : list) {
                size_t parent = d;
                std::string leaf = path;
                if (auto s = path.find('/'); s != std::string::npos) {
                    size_t sd = dirs.size();
                    dirs.push_back(name(path.substr(0, s)));
                    tree.emplace_back();
                    tree[d].push_back({true, sd});
                    parent = sd;
                    leaf = path.substr(s + 1);
                }
                files.push_back({name(leaf), data});
                tree[parent].push_back({false, files.size() - 1});
            }
            return (uint32_t)d;
        };
        uint32_t e = p.exefs.empty() ? NO_DIR : sub("exefs", p.exefs);
        uint32_t r = sub("romfs", p.romfs);
        recs.push_back({p.tid, (uint32_t)root, e, r, p.ver, p.kind});
    }
    size_t nd = dirs.size();
    std::vector<uint32_t> children;
    std::vector<std::pair<uint32_t, uint32_t>> slots;
    for (auto& t : tree) {
        slots.push_back({(uint32_t)children.size(), (uint32_t)t.size()});
        for (auto& n : t) children.push_back((uint32_t)(n.dir ? n.id : nd + n.id));
    }
    size_t toc_len = 48 + recs.size() * 0x40 + nd * 0x18 + files.size() * 0x50 + children.size() * 4 + pool.size();
    size_t blob = (0x80 + toc_len + 15) & ~(size_t)15;
    Bytes body, toc{'T', 'O', 'C', 1};
    put(toc, recs.size(), 4);
    for (uint64_t v : {(uint64_t)nd, (uint64_t)files.size(), (uint64_t)(toc_len - pool.size()), (uint64_t)pool.size(), (uint64_t)0}) put(toc, v, 8);
    for (auto& r : recs) {
        Bytes p(0x40, 0);
        set(p, 0, r.tid, 8); set(p, 8, r.root, 4); set(p, 12, r.e, 4); set(p, 16, r.r, 4); set(p, 20, r.ver, 4); p[24] = r.kind;
        toc.insert(toc.end(), p.begin(), p.end());
    }
    for (size_t i = 0; i < dirs.size(); i++) {
        for (uint32_t v : {dirs[i].first, dirs[i].second, slots[i].first, slots[i].second}) put(toc, v, 4);
        put(toc, 0, 8);
    }
    for (auto& [nm, data] : files) {
        auto z = g_zstd.find(data);
        const std::string& stored = z != g_zstd.end() ? z->second : data;
        uint64_t at = data.empty() ? 0 : blob + body.size();
        Bytes r(0x50, 0);
        set(r, 0, nm.first, 4); set(r, 4, nm.second, 4); set(r, 8, data.size(), 8); set(r, 16, at, 8); set(r, 24, stored.size(), 8);
        if (z != g_zstd.end()) r[64] = 1;
        Bytes d = sha256((const uint8_t*)data.data(), data.size());
        std::copy(d.begin(), d.end(), r.begin() + 32);
        toc.insert(toc.end(), r.begin(), r.end());
        body.insert(body.end(), stored.begin(), stored.end());
        while (body.size() % 16) body.push_back(0);
    }
    for (uint32_t c : children) put(toc, c, 4);
    toc.insert(toc.end(), pool.begin(), pool.end());
    Bytes f(0x80, 0);
    std::memcpy(f.data(), "NUP\x01", 4);
    set(f, 4, 0x80, 2); set(f, 6, 1, 2); set(f, 8, 0x80, 8); set(f, 16, toc.size(), 8);
    Bytes d = sha256(toc.data(), toc.size());
    std::copy(d.begin(), d.end(), f.begin() + 24);
    set(f, 56, blob, 8); set(f, 72, recs.size(), 4);
    f.insert(f.end(), toc.begin(), toc.end());
    f.resize(blob, 0);
    f.insert(f.end(), body.begin(), body.end());
    set(f, 64, f.size(), 8);
    return f;
}

static fs::path tmp(const char* tag) {
    fs::path d = fs::temp_directory_path() / (std::string("hlbuild-nup-") + tag);
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    return d;
}
static void save(const fs::path& p, const Bytes& b) { write_file(p, b); }
static std::string rd(const fs::path& p) { Bytes b = read_file(p); return std::string(b.begin(), b.end()); }
static std::string err_of(const std::function<void()>& f) { try { f(); } catch (const Error& e) { return e.what(); } return ""; }
static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }
static const uint64_t TID = 0x0100DCA0064A6000ull;
static const nup::Say quiet = [](const std::string&) {};

TEST(base_with_update_lays_the_update_over_the_base) {
    fs::path t = tmp("merged");
    save(t / "game.nup", build({
        {TID, 0, 0, {{"main", "base main"}, {"main.npdm", "npdm"}}, {{"a.pkz", "base a"}, {"movie/m.mp4", "movie"}}},
        {TID | 0x800, 1, 0x40000, {{"main", "new main"}}, {{"a.pkz", "new a"}, {"b.pkz", "new b"}}}}));
    nup::unpack(t / "game.nup", std::nullopt, t / "out", quiet);
    CHECK_EQ(rd(t / "out/exefs/main"), std::string("new main"));
    CHECK(!fs::exists(t / "out/exefs/main.npdm")); // the update's ExeFS is whole: nothing of the base's
    CHECK_EQ(rd(t / "out/romfs/a.pkz"), std::string("new a"));
    CHECK_EQ(rd(t / "out/romfs/b.pkz"), std::string("new b"));
    CHECK_EQ(rd(t / "out/romfs/movie/m.mp4"), std::string("movie"));
    fs::remove_all(t);
}

TEST(base_only_then_update_from_a_second_nup) {
    fs::path t = tmp("second");
    save(t / "game.nup", build({{TID, 0, 0, {{"main", "base main"}}, {{"a.pkz", "base a"}}}}));
    save(t / "upd.nup", build({{TID | 0x800, 1, 0x40000, {{"main", "new main"}}, {{"a.pkz", "new a"}}}}));
    nup::unpack(t / "game.nup", std::nullopt, t / "a", quiet);
    CHECK_EQ(rd(t / "a/exefs/main"), std::string("base main"));
    nup::unpack(t / "game.nup", t / "upd.nup", t / "b", quiet);
    CHECK_EQ(rd(t / "b/exefs/main"), std::string("new main"));
    CHECK_EQ(rd(t / "b/romfs/a.pkz"), std::string("new a"));
    nup::apply_update(t / "upd.nup", t / "a", quiet); // the update over a game unpacked from an .xci or .nsp
    CHECK_EQ(rd(t / "a/exefs/main"), std::string("new main"));
    CHECK(has(err_of([&] { nup::unpack(t / "game.nup", t / "game.nup", t / "c", quiet); }), "no update in it"));
    CHECK(has(err_of([&] { nup::unpack(t / "upd.nup", std::nullopt, t / "c", quiet); }), "only holds an update"));
    fs::remove_all(t);
}

TEST(a_damaged_package_is_refused) {
    fs::path t = tmp("bad");
    Bytes pkg = build({{TID, 0, 0, {{"main", "base main"}}, {{"a.pkz", "base a"}}}});
    save(t / "ok.nup", pkg);
    nup::unpack(t / "ok.nup", std::nullopt, t / "ok", quiet);
    std::string s(pkg.begin(), pkg.end());
    size_t at = s.rfind("base a"); // in a file's contents: its SHA-256 no longer matches
    pkg[at] ^= 1;
    save(t / "data.nup", pkg);
    CHECK(has(err_of([&] { nup::unpack(t / "data.nup", std::nullopt, t / "o", quiet); }), "SHA-256"));
    pkg[0x90] ^= 1; // in the table of contents
    save(t / "toc.nup", pkg);
    CHECK(has(err_of([&] { nup::unpack(t / "toc.nup", std::nullopt, t / "o", quiet); }), "SHA-256"));
    save(t / "x.nup", Bytes{'P', 'K', 3, 4, ' ', 'n', 'o', 't', ' ', 'a', ' ', 'n', 'u', 'p'});
    CHECK(!err_of([&] { nup::unpack(t / "x.nup", std::nullopt, t / "o", quiet); }).empty());
    fs::remove_all(t);
}

TEST(nup_names) {
    CHECK(nup::is_nup("C:/games/Luigi.NUP") && nup::is_nup("game.nup") && !nup::is_nup("game.nsp") && !nup::is_nup("nup"));
}

static std::string zstd_raw() {
    std::string s;
    for (int i = 0; i < 2000; i++) s += "Luigi's Mansion 3 room " + std::to_string(i) + ". ";
    uint32_t x = 1;
    for (int i = 0; i < 1500; i++) { x = (x * 1103515245u + 12345u) & 0x7fffffffu; s += (char)((x >> 16) & 255); }
    return s;
}

TEST(a_zstd_file_is_unpacked_and_checked) {
    fs::path t = tmp("zstd");
    std::string raw = zstd_raw();
    CHECK_EQ(raw.size(), kRawLen);
    g_zstd[raw] = std::string((const char*)ZFRAME, sizeof ZFRAME);
    save(t / "game.nup", build({{TID, 0, 0, {{"main", "m"}}, {{"big.pkz", raw}}}}));
    nup::unpack(t / "game.nup", std::nullopt, t / "out", quiet);
    CHECK(rd(t / "out/romfs/big.pkz") == raw);
    // a frame cut short is refused, not written as if whole
    std::string cut((const char*)ZFRAME, sizeof ZFRAME / 2);
    g_zstd[raw] = cut;
    save(t / "cut.nup", build({{TID, 0, 0, {{"main", "m"}}, {{"big.pkz", raw}}}}));
    CHECK(!err_of([&] { nup::unpack(t / "cut.nup", std::nullopt, t / "out2", quiet); }).empty());
    g_zstd.clear();
    fs::remove_all(t);
}
