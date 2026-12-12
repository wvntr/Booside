#include "layout.h"
#include <atomic>

namespace hl::layout {

static std::atomic<uint32_t> g_program{0};
static std::optional<fs::path> g_data;

void set_data(const fs::path& d) { if (!g_data) g_data = d; }
fs::path data_root(const fs::path& repo) { return g_data ? *g_data : repo; }
bool has_data() { return g_data.has_value(); }
void set_program(uint32_t p) { g_program = p; }
uint32_t program() { return g_program; }

static std::string sub_of(uint32_t p) { return p == 0 ? "" : "program" + std::to_string(p); }
std::string sub() { return sub_of(program()); }

Folders folders(const fs::path& repo, uint32_t p) { return folders_in(repo, g_data, p); }

Folders folders_in(const fs::path& repo, const std::optional<fs::path>& data, uint32_t p) {
    fs::path d = data ? *data : repo;
    if (p == 0) return {d / "targets", d / "build", data ? d / "build" / "gen" : repo / "runtime" / "gen"};
    fs::path b = d / "build" / sub_of(p);
    return {d / "targets" / sub_of(p), b, b / "gen"};
}

fs::path game(const fs::path& repo) { return repo / "games" / GAME_NAME; }
fs::path targets(const fs::path& repo) { return folders(repo, program()).targets; }
fs::path build(const fs::path& repo) { return folders(repo, program()).build; }
fs::path gen(const fs::path& repo) { return folders(repo, program()).gen; }

} // namespace hl::layout
