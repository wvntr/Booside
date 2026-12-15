// files, settings and programs
#pragma once
#include <windows.h>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

struct Folders {
    fs::path repo;    // exe path
    fs::path data;    // build, settings, mods and saves path, --data and HL_DATA override this btw
    fs::path build() const { return data / "build"; }
};
Folders find_folders();

std::string read_file(const fs::path& file);
std::string trim(const std::string& s);
std::string json_text(const std::string& json, const std::string& key, size_t from = 0); // only for plain string values
bool save_mod_switch(const fs::path& ini, const std::string& mod, bool on);

// headless
class Program {
public:
    Program() = default;
    Program(const Program&) = delete;
    Program& operator=(const Program&) = delete;
    ~Program() { close(); }
    bool start(const std::vector<std::string>& command, const fs::path& folder, const fs::path& log = {});
    std::string output();
    bool ended(DWORD wait_ms = 0);
    void stop();
    int exit_code = 0;

private:
    void close();
    HANDLE process = nullptr, job = nullptr, pipe = nullptr;
};
std::string run(const std::vector<std::string>& command, const fs::path& folder, int& exit_code);

std::string pick_path(HWND owner, bool folder, const wchar_t* name, const wchar_t* types); // "" when cancelled
bool make_shortcut(const fs::path& program);
