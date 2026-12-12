// ports of the Rust unit tests of runtimes.rs
#include "runtimes.h"
#include "test.h"
#include <algorithm>

using namespace hl;
using namespace hl::runtimes;

TEST(parses_vendor_lists) {
    auto v = parse_list("nvidia, AMD,nvidia,intel");
    CHECK((v == std::vector<Vendor>{Vendor::Nvidia, Vendor::Amd, Vendor::Intel}));
    bool threw = false;
    try { parse_list("qualcomm"); } catch (const Error&) { threw = true; }
    CHECK(threw);
}

TEST(pins_are_whole) {
    for (Vendor v : {Vendor::Nvidia, Vendor::Amd, Vendor::Intel})
        for (auto& f : files(v)) {
            std::string h = f.sha256;
            CHECK(h.size() == 64 && std::all_of(h.begin(), h.end(), [](char c) { return std::isxdigit((unsigned char)c) != 0; }));
        }
}

static bool nothing_downloaded(const fs::path& dir) {
    std::vector<std::string> lines;
    fetch(dir, {Vendor::Nvidia, Vendor::Amd, Vendor::Intel}, [&](const std::string& l) { lines.push_back(l); });
    return std::none_of(lines.begin(), lines.end(), [](const std::string& l) { return l.find("downloading") != std::string::npos; });
}

TEST(players_own_copy_is_left_alone) {
    fs::path dir = fs::temp_directory_path() / "hl-runtimes-test-cpp";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    for (Vendor v : {Vendor::Nvidia, Vendor::Amd, Vendor::Intel})
        for (auto& f : files(v)) {
            if (std::string(f.name).rfind("LICENSE", 0) == 0) continue;
            write_file(dir / f.name, Bytes{'o', 'w', 'n'});
            break;
        }
#ifdef __linux__
    write_file(dir / "libnvidia-ngx-dlss.so.1.2.3", Bytes{'o', 'w', 'n'});
#endif
    CHECK(nothing_downloaded(dir));
    fs::remove_all(dir, ec);
}

TEST(players_own_copy_in_build_is_left_alone) {
    fs::path dir = fs::temp_directory_path() / "hl-runtimes-build-test-cpp";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "build");
    for (Vendor v : {Vendor::Nvidia, Vendor::Amd, Vendor::Intel})
        for (auto& f : files(v)) {
            if (std::string(f.name).rfind("LICENSE", 0) == 0) continue;
            write_file(dir / "build" / f.name, Bytes{'o', 'w', 'n'});
            break;
        }
    CHECK(nothing_downloaded(dir));
    fs::remove_all(dir, ec);
}
