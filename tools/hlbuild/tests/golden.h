// Golden files of the regression tests, in testdata/golden: HLBUILD_BLESS=1 rewrites them.
#pragma once
#include "test.h"
#include "util.h"
#include <cstdlib>

inline void golden_check(const char* name, const std::string& actual) {
    namespace fs = std::filesystem;
    fs::path p = fs::path(HL_TESTDATA) / "golden" / name;
    if (std::getenv("HLBUILD_BLESS")) {
        fs::create_directories(p.parent_path());
        hl::write_file(p, hl::Bytes(actual.begin(), actual.end()));
        return;
    }
    hl::Bytes b = hl::read_file(p);
    std::string want(b.begin(), b.end());
    if (want == actual) return;
    fs::path got = fs::temp_directory_path() / (std::string("hlbuild-golden-") + name);
    hl::write_file(got, hl::Bytes(actual.begin(), actual.end()));
    size_t i = 0;
    while (i < want.size() && i < actual.size() && want[i] == actual[i]) i++;
    size_t ls = want.rfind('\n', i == 0 ? 0 : i - 1);
    ls = ls == std::string::npos ? 0 : ls + 1;
    auto line = [&](const std::string& s) { size_t e = s.find('\n', ls); return s.substr(ls, e == std::string::npos ? std::string::npos : e - ls); };
    std::printf("  FAIL %s differs from the golden at byte %zu (new output: %s)\n    want %s\n    got  %s\n", name, i, got.string().c_str(), line(want).c_str(), line(actual).c_str());
    g_failures++;
}
