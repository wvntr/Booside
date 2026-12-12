// Running programs (clang, the linker, the game) and reading what they print: std::process::Command's part of the Rust tool.
#pragma once
#include "util.h"
#include <optional>

namespace hl {

// a program, its arguments and the changes to the environment it starts with (nullopt: unset)
struct Command {
    std::string program;
    std::vector<std::string> args;
    std::vector<std::pair<std::string, std::optional<std::string>>> env;
    std::optional<fs::path> cwd;

    Command() = default;
    explicit Command(std::string p) : program(std::move(p)) {}
    Command& arg(const std::string& a) { args.push_back(a); return *this; }
    Command& add(const std::vector<std::string>& a) { args.insert(args.end(), a.begin(), a.end()); return *this; }
    Command& set_env(const std::string& k, const std::string& v) { env.emplace_back(k, v); return *this; }
    Command& remove_env(const std::string& k) { env.emplace_back(k, std::nullopt); return *this; }
};

struct RunResult {
    std::optional<int> code; // none: the time limit killed it
    std::string out;         // stdout and stderr interleaved
    double secs = 0;
};

// runs cmd with no stdin; limit: seconds. A program that cannot start gives code -1 and the reason as its output.
RunResult run(const Command& cmd, std::optional<uint64_t> limit = std::nullopt);

// true when the program ran and exited with 0, its output dropped
bool run_ok(const Command& cmd);

// shutil.which: the first PATH folder that has `name` as a program
std::optional<std::string> which(const std::string& name);

} // namespace hl
