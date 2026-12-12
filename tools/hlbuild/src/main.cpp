// hlbuild: from your own dump to a runnable build. Commands are ported one by one from the Rust tool.
#include <algorithm>
#include "layout.h"
#include "nso.h"
#include "util.h"
#include <cstdio>
#include <cstdlib>

using namespace hl;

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
        fs::path d = fs::absolute(*data);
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
    if (cmd == "sha256" && args.size() == 2) {
        std::puts(sha256_file(args[1]).c_str());
        return 0;
    }
    die(cmd.empty() ? "usage: see tools/hlbuild/README.md" : "'" + cmd + "' is not ported to C++ yet");
}

int main(int argc, char** argv) {
    try {
        return run(std::vector<std::string>(argv + 1, argv + argc));
    } catch (const std::exception& e) {
        die(e.what());
    }
}
