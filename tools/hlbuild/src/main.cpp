// hlbuild: from your own dump to a runnable build. Commands are ported one by one from the Rust tool.
#include <algorithm>
#include "layout.h"
#include "compile.h"
#include "devtools.h"
#include "py.h"
#include "eh.h"
#include "game.h"
#include "link.h"
#include "nso.h"
#include "nvn_procs.h"
#include "pchtxt.h"
#include "runtimes.h"
#include "setup.h"
#include "tables.h"
#include "util.h"
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>

using namespace hl;

[[noreturn]] static void die(const std::string& msg);

// the checkout: --repo <dir>, else the current folder
static fs::path repo_root(const std::vector<std::string>& args) {
    for (size_t i = 0; i + 1 < args.size(); i++) if (args[i] == "--repo") return utf8_path(args[i + 1]);
    return fs::current_path();
}

// mods-tree <mods folder> [<main NSO>] / mods-apply <mods folder> <main NSO> <in.elf> <out.elf>  [--ini=<mods.ini>]
static int mods_command(const std::vector<std::string>& args) {
    fs::path ini = layout::data_root(repo_root(args)) / "config" / "mods.ini";
    std::vector<std::string> rest;
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i].rfind("--ini=", 0) == 0) ini = utf8_path(args[i].substr(6));
        else if (i > 0 && args[i].rfind("--", 0) != 0 && args[i - 1] != "--repo") rest.push_back(args[i]);
    }
    auto settings = pchtxt::read_settings(ini);
    try {
        if (args[0] == "mods-tree" && !rest.empty()) {
            std::optional<fs::path> nso;
            if (rest.size() > 1) nso = utf8_path(rest[1]);
            auto lines = pchtxt::tree(utf8_path(rest[0]), nso, settings);
            for (size_t i = 0; i < lines.size(); i++) std::printf("%s%s", i ? "\n" : "", lines[i].c_str());
            std::printf("\n");
        } else if (rest.size() == 4) {
            auto mods = pchtxt::load_mods(utf8_path(rest[0]), utf8_path(rest[1]), settings);
            Bytes elf = read_file(rest[2]);
            size_t n = pchtxt::apply(elf, mods, [](const std::string& l) { std::puts(l.c_str()); });
            write_file(rest[3], elf);
            std::printf("%zu bytes patched -> %s\n", n, rest[3].c_str());
        } else die("usage: see tools/hlbuild/README.md");
    } catch (const pchtxt::ModError& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}

[[noreturn]] static void die(const std::string& msg) {
    std::fprintf(stderr, "hlbuild: %s\n", msg.c_str());
    std::exit(1);
}

static int run(std::vector<std::string> args) {
    // the data folder (layout.h): --data <folder>, else HL_DATA (the launcher sets it)
    std::optional<std::string> data;
    if (auto it = std::find(args.begin(), args.end(), "--data"); it != args.end()) {
        if (it + 1 == args.end()) die("--data needs a folder");
        data = *(it + 1);
        args.erase(it, it + 2);
    } else if (const char* e = std::getenv("HL_DATA"); e && *e) data = e;
    if (data) {
        fs::path d = fs::absolute(utf8_path(*data)).lexically_normal(); // as Rust's std::path::absolute: C:\\x, not C:/x
        std::error_code ec;
        fs::create_directories(d, ec);
        if (ec) die(d.string() + ": " + ec.message());
        layout::set_data(d);
    }
    if (auto it = std::find(args.begin(), args.end(), "--program"); it != args.end()) {
        char* end = nullptr;
        unsigned long p = it + 1 != args.end() ? std::strtoul((it + 1)->c_str(), &end, 10) : 0;
        if (it + 1 == args.end() || end == (it + 1)->c_str() || *end) die("--program needs a number");
        layout::set_program((uint32_t)p);
        args.erase(it, it + 2);
    }
    const std::string cmd = args.empty() ? "" : args[0];
    if (cmd == "nso2elf" && args.size() == 3) {
        Converted c = nso2elf(read_file(args[1]));
        for (auto& l : c.report) std::puts(l.c_str());
        write_file(args[2], c.elf);
        std::printf("wrote %s %zu\n", args[2].c_str(), c.elf.size());
        return 0;
    }
    if (cmd == "mods-tree" || cmd == "mods-apply") return mods_command(args);
    if (cmd == "lift-words") {
        // lines "<word hex> <pc hex> <entry hex> <end hex>" on stdin -> one statement per line
        std::string line;
        while (std::getline(std::cin, line)) {
            std::istringstream is(line);
            unsigned long long f[4];
            for (auto& v : f) if (!(is >> std::hex >> v)) die("lift-words: four hex numbers a line");
            auto [s, br] = lifter::lift_word((uint32_t)f[0], (int64_t)f[1], (int64_t)f[2], (int64_t)f[3]);
            std::cout << (br ? "BR " : "") << s << "\n";
        }
        return 0;
    }
    if (cmd == "compile") {
        // the compile step on build/gen_eh on its own (developers)
        std::string repo = path_utf8(repo_root(args));
        std::string clang = compile::find_clang(repo);
        size_t jobs = default_jobs();
        for (size_t i = 0; i + 1 < args.size(); i++) if (args[i] == "--jobs") jobs = (size_t)std::strtoul(args[i + 1].c_str(), nullptr, 10);
        Target t = target_from_args(args);
        // shortcut: no child_env yet (setup's environment for the programs it starts, ported with setup)
        compile::run_step(repo, clang, t, jobs, setup::child_env, [](const std::string& l) { std::puts(l.c_str()); });
        return 0;
    }
    auto rest = [&] { return std::vector<std::string>(args.begin() + 1, args.end()); };
    auto positional = [&] {
        std::vector<std::string> v;
        for (size_t i = 1; i < args.size(); i++) if (args[i].rfind("--", 0) != 0 && args[i - 1] != "--repo") v.push_back(args[i]);
        return v;
    };
    auto print_all = [](const std::vector<std::string>& lines) { for (auto& l : lines) std::puts(l.c_str()); };
    if (cmd == "check-freestanding") return freestanding::main(rest());
    if (cmd == "smoke") { smoke::main(rest()); return 0; }
    if (cmd == "fake-nso") { fake::main(rest()); return 0; }
    if (cmd == "fps-census") {
        // fps-census <census at 60> <census above 60> [<fps_sites.txt>] [--all]
        auto files = positional();
        if (files.size() < 2) die("usage: see tools/hlbuild/README.md");
        auto rd = [](const std::string& p) { try { Bytes b = read_file(utf8_path(p)); return std::string(b.begin(), b.end()); } catch (const Error& e) { die(p + ": " + e.what()); } };
        fs::path sites = files.size() > 2 ? utf8_path(files[2]) : layout::build(repo_root(args)) / "gen_eh" / "fps_sites.txt";
        bool every = std::find(args.begin(), args.end(), "--all") != args.end();
        print_all(fpscensus::report(rd(files[0]), rd(files[1]), rd(path_utf8(sites)), every));
        return 0;
    }
    if (cmd == "lprof") {
        // lprof <lprof.txt> [threads (6)] [functions per list (25)]
        auto p = positional();
        auto count = [&](size_t i, size_t d) { if (i >= p.size()) return d; char* e = nullptr; unsigned long long v = std::strtoull(p[i].c_str(), &e, 10); if (p[i].empty() || *e) die("lprof: " + p[i] + " is not a count"); return (size_t)v; };
        if (p.empty()) die("usage: see tools/hlbuild/README.md");
        Bytes d;
        try { d = read_file(utf8_path(p[0])); } catch (const Error& e) { die(p[0] + ": " + e.what()); }
        print_all(lprof::report(py::lossy_utf8(d), count(1, 6), count(2, 25), lprof::file_syms));
        return 0;
    }
    if (cmd == "setup") return setup::main(std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "runtimes") return runtimes::main(repo_root(args), std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "link") {
        // the link step on its own (developers): build/game.so, and the runtime when not prebuilt
        fs::path repo = repo_root(args);
        // shortcut: no child_env yet (ported with setup)
        link::run_step(repo, compile::find_clang(repo), target_from_args(args), setup::child_env, [](const std::string& l) { std::puts(l.c_str()); });
        return 0;
    }
    if (cmd == "runtime") {
        // the prebuilt runtime of a release (CI): hlbuild runtime --out <dir> [--repo <dir>] [--target windows]
        fs::path repo = repo_root(args);
        auto it = std::find(args.begin(), args.end(), "--out");
        if (it == args.end() || it + 1 == args.end()) die("runtime: --out <dir>");
        link::make_prebuilt(repo, compile::find_clang(repo), target_from_args(args), utf8_path(*(it + 1)), [](const std::string& l) { std::puts(l.c_str()); });
        return 0;
    }
    if (cmd == "tables" && args.size() == 2) {
        tables::run(utf8_path(args[1]), [](const std::string& l) { std::puts(l.c_str()); });
        return 0;
    }
    if (cmd == "nvn-procs") {
        // nvn-procs [<sdk.elf>] [name...]: the sdk's NVN entry points, by default all of targets/exefs/sdk.elf's
        std::vector<std::string> names;
        for (size_t i = 1; i < args.size(); i++) if (args[i].rfind("--", 0) != 0 && args[i - 1] != "--repo") names.push_back(args[i]);
        fs::path path = layout::targets(repo_root(args)) / "exefs" / "sdk.elf";
        if (!names.empty() && names[0].size() >= 4 && names[0].compare(names[0].size() - 4, 4, ".elf") == 0) { path = utf8_path(names[0]); names.erase(names.begin()); }
        for (auto& l : nvn::listing(nvn::procs(read_file(path)), names)) std::puts(l.c_str());
        return 0;
    }
    if (cmd == "lift" && args.size() >= 3) {
        lifter::Image im = lifter::Image::main(read_file(args[1]));
        if (std::find(args.begin(), args.end(), "--no-patches") == args.end()) game::patches(im);
        lifter::eh::lift_main(im, args[2], [](const std::string& l) { std::puts(l.c_str()); });
        return 0;
    }
    if (cmd == "sha256" && args.size() == 2) {
        std::puts(sha256_file(args[1]).c_str());
        return 0;
    }
    die(cmd.empty() ? "usage: see tools/hlbuild/README.md" : "'" + cmd + "' is not ported to C++ yet");
}

int main(int argc, char** argv) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY); // lines end in \n alone, as the logs and the goldens have them
#endif
    try {
        return run(std::vector<std::string>(argv + 1, argv + argc));
    } catch (const std::exception& e) {
        die(e.what());
    }
}
