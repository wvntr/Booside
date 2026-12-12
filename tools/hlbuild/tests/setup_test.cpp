// ports of the Rust unit tests of setup.rs
#include "setup.h"
#include "test.h"

using namespace hl;
using namespace hl::setup;

static fs::path tdir(const char* n) {
    fs::path t = fs::temp_directory_path() / n;
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t);
    return t;
}
static std::string txt(const fs::path& p) { auto b = read_file(p); return std::string(b.begin(), b.end()); }
static bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }
static bool ends(const std::string& s, const char* p) { std::string x = p; return s.size() >= x.size() && s.compare(s.size() - x.size(), x.size(), x) == 0; }

TEST(place_folder_copies_resumes_and_moves) {
    fs::path t = tdir("hlbuild_place_cpp");
    fs::path src = t / "dump romfs", dst = t / "targets" / "romfs";
    fs::create_directories(src / "movie");
    write_file(src / "a.pkz", Bytes{'a', 'a'});
    write_file(src / "movie" / "b.webm", Bytes{'b'});
    CHECK(starts(place_folder(dst, src, false), "2 files, 2 copied"));
    CHECK(starts(place_folder(dst, src, false), "2 files, 0 copied"));
    std::error_code ec;
    fs::remove(dst / "a.pkz", ec);
    CHECK(starts(place_folder(dst, src, true), "2 files, 1 moved"));
    CHECK(!fs::exists(src));
    CHECK_EQ(txt(dst / "movie" / "b.webm"), std::string("b"));
    CHECK_EQ(txt(dst / "a.pkz"), std::string("aa"));
    place_folder(dst, src, true); // moved before: in place
    fs::remove_all(t, ec);
}

TEST(place_folder_removes_stale_files_when_copying_but_keeps_them_on_move) {
    fs::path t = tdir("hlbuild_place_stale_cpp");
    fs::path src = t / "src", dst = t / "dst";
    fs::create_directories(src / "movie");
    write_file(src / "a.pkz", Bytes{'p', '1'});
    write_file(src / "movie" / "b.webm", Bytes{'v'});
    fs::create_directories(dst / "old" / "deep");
    write_file(dst / "a.pkz", Bytes{'b', 'i', 'g', 'g', 'e', 'r'});
    write_file(dst / "extra.pkz", Bytes{'x'});
    write_file(dst / "old" / "deep" / "stale.dat", Bytes{'x'});
    std::string msg = place_folder(dst, src, false);
    CHECK(ends(msg, ", 2 stale removed"));
    CHECK_EQ(txt(dst / "a.pkz"), std::string("p1"));
    CHECK(!fs::exists(dst / "extra.pkz") && !fs::exists(dst / "old") && fs::exists(dst / "movie" / "b.webm"));
    write_file(dst / "moved.pkz", Bytes{'k'});
    place_folder(dst, src, true);
    CHECK(fs::exists(dst / "moved.pkz"));
    std::error_code ec;
    fs::remove_all(t, ec);
}

TEST(copy_whole_leaves_the_file_or_nothing) {
    fs::path t = tdir("hlbuild_copy_whole_cpp");
    write_file(t / "a.pkz", Bytes{'a', 'a'});
    write_file(t / "b.pkz.part", Bytes{'c', 'u', 't'});
    copy_whole(t / "a.pkz", t / "b.pkz");
    CHECK_EQ(txt(t / "b.pkz"), std::string("aa"));
    CHECK(!fs::exists(t / "b.pkz.part"));
    bool threw = false;
    try { copy_whole(t / "none.pkz", t / "c.pkz"); } catch (const Error&) { threw = true; }
    CHECK(threw);
    CHECK(!fs::exists(t / "c.pkz"));
    std::error_code ec;
    fs::remove_all(t, ec);
}

TEST(exefs_comes_from_targets_when_the_dump_has_none) {
    fs::path t = tdir("hlbuild_exefs_cpp");
    fs::path dump = t / "dump", targets = t / "targets";
    fs::create_directories(targets / "exefs");
    CHECK(exefs_source(dump, targets) == dump / "exefs"); // nothing kept: the dump's, so the error names it
    write_file(targets / "exefs" / "main", Bytes{'x'});
    CHECK(exefs_source(dump, targets) == targets / "exefs");
    fs::create_directories(dump / "exefs");
    CHECK(exefs_source(dump, targets) == dump / "exefs"); // a dump that is there always wins
    std::error_code ec;
    fs::remove_all(t, ec);
}

TEST(convert_runs_again_when_its_files_are_gone) {
    fs::path t = tdir("hlbuild_lost_cpp");
    fs::create_directories(t / "exefs");
    fs::create_directories(t / "romfs");
    for (const char* f : {"main", "main.elf", "sdk.elf", "subsdk1.elf"}) write_file(t / "exefs" / f, Bytes{'x'});
    write_file(t / "romfs" / "init.data", Bytes{'x'});
    CHECK(!convert_lost(t));
    fs::remove(t / "exefs" / "main.elf");
    CHECK(convert_lost(t));
    write_file(t / "exefs" / "main.elf", Bytes{'x'});
    fs::remove_all(t / "romfs");
    CHECK(convert_lost(t));
    std::error_code ec;
    fs::remove_all(t, ec);
}

TEST(parse_title_keys_flag_and_empty_inputs) {
    auto p = [](std::vector<std::string> v) { return parse(v); };
    CHECK(p({"--title-keys=my title.keys"}).title_keys == std::optional<std::string>(abspath("my title.keys")));
    CHECK(p({"--title-keys", "title.keys"}).title_keys == std::optional<std::string>(abspath("title.keys")));
    CHECK(!p({"--title-keys="}).title_keys);
    CHECK(!p({}).title_keys);
    auto a = p({"--update=", "--keys="});
    CHECK(!a.update && !a.keys);
    auto b = p({"--update=u.nsp", "--keys=prod.keys"});
    CHECK(b.update == std::optional<std::string>(abspath("u.nsp")) && b.keys == std::optional<std::string>(abspath("prod.keys")));
}
