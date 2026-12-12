// port of the Rust test of tables.rs: the step on the committed stand-in main and sdk (testdata/fake_main), in a
// temporary tree with no runtime/gen/, against testdata/golden/tables. It runs nvn_procs and sdklift too.
#include "golden.h"
#include "nso.h"
#include "tables.h"
#include "test.h"
#include <algorithm>

using namespace hl;

namespace {
std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
    return s;
}
std::string text_of(const fs::path& p) { auto b = read_file(p); return std::string(b.begin(), b.end()); }
} // namespace

TEST(tables_stand_ins) {
    const char* GOLDEN[] = {"image_layout.h", "imports_all.txt", "sdkdata.c", "nvn_devinfo.h", "sdklift_install.h", "sdklift_gen.c", "nvn_sdk_addrs.h", "sdklift_report.txt"};
    fs::path repo = HL_REPO, fake = fs::path(HL_TESTDATA) / "fake_main", st = repo / "runtime" / "gen_static";
    fs::path t = fs::temp_directory_path() / "hlbuild-tables-cpp";
    std::error_code ec;
    fs::remove_all(t, ec);
    auto put = [&](const std::string& rel, const Bytes& b) {
        fs::path p = t / utf8_path(rel);
        fs::create_directories(p.parent_path());
        write_file(p, b);
    };
    put("targets/exefs/main.elf", nso2elf(read_file(fake / "main.nso")).elf);
    put("targets/exefs/sdk", read_file(fake / "sdk.nso"));
    put("games/lm3/lifter/sdklift_install.txt", read_file(repo / "games" / "lm3" / "lifter" / "sdklift_install.txt"));
    put("games/lm3/lifter/sdklift_roots.txt", read_file(fake / "roots.txt"));
    for (const char* n : tables::STATIC_FILES) put(std::string("runtime/gen_static/") + n, read_file(st / n));

    std::string root = path_utf8(t), log;
    tables::run(t, [&](const std::string& l) { log += replace_all(replace_all(l, root, "<tmp>"), "\\", "/") + "\n"; });
    golden_check("tables/log.txt", log);
    fs::path gen = t / "runtime" / "gen";
    for (const char* n : GOLDEN) golden_check((std::string("tables/") + n).c_str(), text_of(gen / n));
    for (const char* n : tables::STATIC_FILES) CHECK(read_file(gen / n) == read_file(st / n));
    std::vector<std::string> names, want;
    for (auto& e : fs::directory_iterator(gen)) names.push_back(path_utf8(e.path().filename()));
    for (const char* n : GOLDEN) want.push_back(n);
    for (const char* n : tables::STATIC_FILES) want.push_back(n);
    std::sort(names.begin(), names.end());
    std::sort(want.begin(), want.end());
    CHECK(names == want);
    golden_check("tables/sdk.elf.sha256", sha256_file(t / "targets" / "exefs" / "sdk.elf") + "\n");
    fs::remove_all(t, ec);
}
