#pragma once
#include "util.h"
#include <optional>

namespace hl {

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
    std::optional<int> code;
    std::string out;
    double secs = 0;
};

RunResult run(const Command& cmd, std::optional<uint64_t> limit = std::nullopt);

bool run_ok(const Command& cmd);

std::optional<std::string> which(const std::string& name);

}
