// booside.exe: pick your dump, build the game and play it. Graphics and controls are in the game's F1 menu.
// --play starts the game without ts
// you can use --data <path> to store the files somewhere else too
#include "files.h"
#include "update.h"
#include <objbase.h>
#include <shellapi.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <future>
#include <sstream>
#include "../runtime/pcmenu_ui.cpp"// ImGui and drawing

#ifndef HL_VERSION
#define HL_VERSION "dev"
#endif

static const ImVec4 RED(1, 0.45f, 0.4f, 1), YELLOW(1, 0.85f, 0.35f, 1), GREEN(0.5f, 0.9f, 0.5f, 1);

struct Step { const char *name, *label; float share; };// progress bar
static const Step STEPS[] = {{"deps", "Checking tools", 0.01f}, {"verify", "Checking if your dump is alright", 0.06f}, {"convert", "Unpacking", 0.01f},
                             {"mods", "Applying mods", 0.01f}, {"tables", "Reading SDK", 0.04f}, {"lift", "Translating", 0.2f},
                             {"compile", "Compiling", 0.47f}, {"link", "Linking", 0.18f}, {"check", "Almost there!", 0.02f}};
struct Mod { std::string key, name, note; bool on, code; };
struct Upscaler { const char *name, *vendor, *license, *files[2]; };
static const Upscaler UPSCALERS[] = {
    {"DLSS", "nvidia", "NVIDIA RTX SDKs license (github.com/NVIDIA/DLSS)", {"nvngx_dlss.dll"}},
    {"FSR 4", "amd", "AMD FSR SDK license (github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK)", {"amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll"}},
    {"XeSS", "intel", "Intel Simplified Software License (github.com/intel/xess)", {"libxess.dll"}}};

static Folders g_folders;
static HWND g_window;
static std::string g_dump, g_update_file, g_keys;
static bool g_move_dump, g_modified_dump, g_dump_differs;
static std::string g_message;
static ImVec4 g_message_color;
static std::vector<Mod> g_mods;
static std::string g_mods_error;

enum class Job { none, build, download };
static Job g_job = Job::none;
static Program g_program;
static std::string g_unread, g_log;
static int g_step = -1, g_compiled, g_to_compile;
static bool g_stopped;

static std::future<Release> g_looking;
static std::future<std::string> g_installing;
static Release g_release;

static void say(const ImVec4& color, const std::string& text) { g_message = text; g_message_color = color; }

// build
static std::string build_tool() {
    for (const fs::path& p : {g_folders.repo / "build/dump2native.exe", g_folders.repo / "dump2native/build-cpp/dump2native.exe"})
        if (fs::exists(p)) return p.string();
    return "";
}
static bool start_tool(Job job, const std::vector<std::string>& args) {
    std::vector<std::string> command = {build_tool(), args[0], "--repo", g_folders.repo.string()};
    command.insert(command.end(), args.begin() + 1, args.end());
    g_unread.clear(); g_log.clear(); g_message.clear();
    g_step = -1; g_compiled = g_to_compile = 0; g_stopped = false;
    if (command[0].empty()) { say(RED, "d2n missing."); return false; }
    if (!g_program.start(command, g_folders.repo)) { say(RED, "Couldn't start d2n."); return false; }
    g_job = job;
    return true;
}
static std::string extension(const std::string& path) {
    std::string e = fs::path(path).extension().string();
    for (char& c : e) c = (char)tolower((unsigned char)c);
    return e;
}
static bool is_package() { std::string e = extension(g_dump); return e == ".xci" || e == ".nsp" || e == ".nup"; }
static bool needs_keys() { return is_package() && extension(g_dump) != ".nup"; }
static void start_build() {
    std::vector<std::string> args = {"setup", "--dump", g_dump};
    if (is_package() && !g_update_file.empty()) args.insert(args.end(), {"--update", g_update_file});
    if (needs_keys()) args.insert(args.end(), {"--keys", g_keys});
    if (g_move_dump) args.push_back("--move-dump");
    if (g_modified_dump) args.push_back("--accept-modified");
    std::error_code ec;
    if (start_tool(Job::build, args)) fs::remove(g_folders.build() / "built_version", ec);
}
static bool is_built() { return fs::exists(g_folders.build() / "booside-runtime.exe") && fs::exists(g_folders.build() / "game.dll") && fs::exists(g_folders.data / "targets/exefs/main.elf"); }
static bool is_outdated() { return strcmp(HL_VERSION, "dev") && trim(read_file(g_folders.build() / "built_version")) != HL_VERSION; }

static void read_line(const std::string& line) {
    int i, n;
    char name[32];
    if (sscanf(line.c_str(), "[%d/%d] %31[a-z]", &i, &n, name) == 3)
        for (int k = 0; k < IM_ARRAYSIZE(STEPS); k++)
            if (!strcmp(STEPS[k].name, name)) g_step = k;
    if (line.find("--accept-modified") != std::string::npos) g_dump_differs = true;
    g_log += line + "\n";
}
static void read_compiled() { // self-explanatory, six seven ms heehehehehehhesorry
    static ULONGLONG at;
    if (g_step < 0 || strcmp(STEPS[g_step].name, "compile") || GetTickCount64() - at < 67) return;
    at = GetTickCount64();
    std::ifstream f(g_folders.build() / "logs/compile.log", std::ios::binary | std::ios::ate);
    std::streamoff size = f ? (std::streamoff)f.tellg() : 0;
    f.seekg(std::max<std::streamoff>(0, size - 4096));
    for (std::string l; std::getline(f, l);) sscanf(l.c_str(), "[%d/%d]", &g_compiled, &g_to_compile);
}
static void follow_job() {
    if (g_job == Job::none) return;
    bool ended = g_program.ended();
    g_unread += g_program.output();
    for (size_t nl; (nl = g_unread.find('\n')) != std::string::npos; g_unread.erase(0, nl + 1)) read_line(g_unread.substr(0, g_unread.find_last_not_of("\r\n", nl) + 1));
    read_compiled();
    if (!ended) return;
    if (!g_unread.empty()) read_line(g_unread);
    const Job job = g_job;
    g_job = Job::none;
    const std::string text = trim(g_log), last = trim(text.substr(text.find_last_of('\n') + 1));
    if (g_stopped) say(YELLOW, "Paused.");
    else if (g_program.exit_code && g_dump_differs && !g_modified_dump) say(RED, "Hey! We noticed that some of your dump files are different from the original version. If you still want to build it anyway, enable \"Use a modified dump\".");
    else if (g_program.exit_code) say(RED, last.empty() ? "d2n error, see build/logs." : last);
    else if (job == Job::download) say(GREEN, last);
    else {
        std::ofstream(g_folders.build() / "built_version") << HL_VERSION;
        say(GREEN, "The game is ready!");
    }
}

// cool part
static int play() {
    const fs::path run_folder = g_folders.build() / "run", log = run_folder / "booside-runtime.log";
    auto old_log = [&](int i) { return run_folder / ("booside-runtime." + std::to_string(i) + ".log"); };
    std::error_code ec;
    fs::create_directories(run_folder, ec);
    for (int i = 3; i >= 1; i--) fs::rename(old_log(i), old_log(i + 1), ec);
    fs::rename(log, old_log(1), ec);
    auto env = [](const char* name, const std::string& value) {
        if (!GetEnvironmentVariableA(name, nullptr, 0)) SetEnvironmentVariableA(name, value.c_str());
    };
    env("HL_ROMFS", (g_folders.data / "targets/romfs").string());
    env("HL_VK_MISSING", "warn");
    if (g_folders.data != g_folders.repo) {// the sdl3 dll is in the build folder
        static char path[32768];
        GetEnvironmentVariableA("PATH", path, sizeof path);
        SetEnvironmentVariableA("PATH", ((g_folders.repo / "build").string() + ";" + path).c_str());
    }
    Program game;
    if (!game.start({(g_folders.build() / "booside-runtime.exe").string(), (g_folders.data / "targets/exefs/main.elf").string()}, run_folder, log)) return -1;
    if (g_window) ShowWindow(g_window, SW_HIDE);
    while (!game.ended(50))
        for (MSG m; PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageA(&m);
    if (g_window) { ShowWindow(g_window, SW_SHOW); SetForegroundWindow(g_window); }
    return game.exit_code;
}

// mods, i didnt really test this
static void list_mods() {
    g_mods.clear(); g_mods_error.clear();
    const fs::path folder = g_folders.data / "mods";
    if (!fs::exists(folder) || build_tool().empty()) return;
    int code;
    std::string out = run({build_tool(), "mods-tree", "--repo", g_folders.repo.string(), folder.string()}, g_folders.repo, code);
    if (code) { g_mods_error = trim(out); return; }
    std::istringstream lines(out);
    for (std::string l; std::getline(lines, l);) {// mod <key> <on> <name> <note> <romfs>
        std::vector<std::string> part;
        std::istringstream row(trim(l) + "\t");
        for (std::string p; std::getline(row, p, '\t');) part.push_back(p);
        part.resize(6);
        if (part[0] == "mod") g_mods.push_back({part[1], part[3], part[4], part[2] == "1", part[5] != "romfs-only"});
        else if (part[0] == "state" && part[1] == "error") g_mods_error = part[2];
    }
}

// screen
static void path_row(const char* label, std::string& path, const wchar_t* name, const wchar_t* types, bool can_be_folder) {
    ImGui::PushID(label);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::TableNextColumn();
    ImGui::BeginDisabled();
    std::string shown = path.empty() ? "No file selected." : path;
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText("##path", shown.data(), shown.size() + 1, ImGuiInputTextFlags_ReadOnly);
    ImGui::EndDisabled();
    ImGui::TableNextColumn();
    std::string picked;
    if (can_be_folder) {
        if (ImGui::Button("Folder...")) picked = pick_path(g_window, true, nullptr, nullptr);
        ImGui::SameLine();
    }
    if (ImGui::Button("File...")) picked = pick_path(g_window, false, name, types);
    if (!picked.empty()) {
        path = picked;
        g_dump_differs = g_modified_dump = false;
    }
    ImGui::PopID();
}
static void game_tab(bool busy) {
    ImGui::BeginDisabled(busy);
    if (ImGui::BeginTable("paths", 3, ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 4);
        ImGui::TableSetupColumn("path", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("pick", ImGuiTableColumnFlags_WidthFixed);
    path_row("Game", g_dump, L"Switch Game (.nup, .xci, .nsp)", L"*.nup;*.xci;*.nsp", true);
    if (is_package()) path_row("Update", g_update_file, L"Update 1.4.0 (.nup, .nsp)", L"*.nup;*.nsp", false);
    if (needs_keys()) path_row("Keys", g_keys, L"prod.keys", L"*.keys", false);
        ImGui::EndTable();
    }
    if (!is_package()) ImGui::Checkbox("Move files here instead of copying", &g_move_dump);
    if (g_dump_differs) ImGui::Checkbox("Use a modified dump", &g_modified_dump);
    ImGui::EndDisabled();
    if (g_job == Job::build && g_step >= 0) {
        float done = 0;
        for (int i = 0; i < g_step; i++) done += STEPS[i].share;
        std::string label = STEPS[g_step].label;
        if (!strcmp(STEPS[g_step].name, "compile") && g_to_compile) {
            done += STEPS[g_step].share * (float)g_compiled / (float)g_to_compile;
            label += " " + std::to_string(g_compiled) + "/" + std::to_string(g_to_compile);
        }
        ImGui::ProgressBar(done, ImVec2(-FLT_MIN, 0), label.c_str());
    }
    ImGui::Spacing();
    ImGui::BeginChild("log", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::TextUnformatted(g_log.empty() ? "can you name 3 countries that start with the letter r? rectangle?" : g_log.c_str());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1);
    ImGui::EndChild();
}
static void mods_tab(bool busy) {
    const fs::path folder = g_folders.data / "mods";
    if (ImGui::Button("Open mods folder")) {
        std::error_code ec;
        fs::create_directories(folder, ec);
        ShellExecuteA(g_window, "open", folder.string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) list_mods();
    if (!g_mods_error.empty()) ImGui::TextColored(RED, "%s", g_mods_error.c_str());
    if (g_mods.empty()) ImGui::TextUnformatted("No mods here yet.");
    ImGui::BeginDisabled(busy);
    for (Mod& m : g_mods) {
        ImGui::PushID(m.key.c_str());
        if (ImGui::Checkbox(m.name.c_str(), &m.on)) {
            if (!save_mod_switch(g_folders.data / "config/mods.ini", m.key, m.on)) { m.on = !m.on; say(RED, "Couldn't write mods.ini."); }
            else if (m.code) say(YELLOW, "Hey! This mod changes the game's code, press Rebuild to apply it.");
        }
        if (!m.note.empty()) { ImGui::SameLine(); ImGui::TextDisabled("%s", m.note.c_str()); }
        ImGui::PopID();
    }
    ImGui::EndDisabled();
}
static void extras_tab(bool busy) {
    const ImVec2 wide(ImGui::GetFontSize() * 11, 0);
    ImGui::Spacing();
    for (const Upscaler& u : UPSCALERS) {
        bool have = true;
        for (const char* f : u.files)
            if (f && !fs::exists(g_folders.data / f) && !fs::exists(g_folders.build() / f)) have = false;
        ImGui::BeginDisabled(busy || have);
        if (ImGui::Button((have ? std::string(u.name) + " is installed" : std::string("Download ") + u.name).c_str(), wide)) start_tool(Job::download, {"runtimes", "--accept-licenses", u.vendor});
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextWrapped("By downloading it you accept the %s.", u.license);
    }
}
static const char* hint(bool built, bool outdated) {
    if (g_job == Job::build) return "You can close the window and resume the buildanytime.";
    if (g_job == Job::download) return "Downloading...";
    if (outdated) return "Hi! Booside updated since last time, press Rebuild before playing!";
    if (built) return "You already have a build, press Play whenever you want!";
    if (g_dump.empty()) return "Select your game to start.";
    if (needs_keys() && g_keys.empty()) return "Don't forget your prod.keys too!";
    return "Press Build when you're ready, it takes a few minutes!";
}
static void screen() {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    const float em = ImGui::GetFontSize();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.2f, em * 1.1f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(em * 0.6f, em * 0.4f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.6f, em * 0.6f));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(em * 0.4f, em * 0.3f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, em * 0.35f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, em * 0.35f);
    ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, em * 0.35f);
    ImGui::Begin("Booside", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    const bool busy = g_job != Job::none || g_installing.valid(), built = is_built(), outdated = built && is_outdated();
    const ImVec2 big(em * 8, em * 2.4f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.52f, 0.28f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.62f, 0.34f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.15f, 0.44f, 0.24f, 1));

    ImGui::BeginDisabled(busy || !built || outdated);
    if (ImGui::Button("Play", big)) {
        int code = play();
        if (code) say(RED, "Exit with code " + std::to_string(code) + ".");
        else g_message.clear();
    }
    ImGui::EndDisabled();
    ImGui::PopStyleColor(3);
    ImGui::SameLine();
    if (g_job != Job::none) {
        if (ImGui::Button("Stop", big)) { g_stopped = true; g_program.stop(); }
    } else {
        ImGui::BeginDisabled(busy || g_dump.empty() || (needs_keys() && g_keys.empty()));
        if (ImGui::Button(built ? "Rebuild" : "Build", big)) start_build();
        ImGui::EndDisabled();
    }
    if (!g_release.tag.empty()) {
        ImGui::SameLine();
        ImGui::BeginDisabled(busy);
        if (ImGui::Button(("Update to " + g_release.tag).c_str(), ImVec2(0, big.y))) {
            say(YELLOW, "Installing " + g_release.tag + "...");
            g_installing = std::async(std::launch::async, install_update, g_release, g_folders.repo);
        }
        ImGui::EndDisabled();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, g_message.empty() ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : g_message_color);
    ImGui::TextWrapped("%s", g_message.empty() ? hint(built, outdated) : g_message.c_str());
    ImGui::PopStyleColor();
    ImGui::Spacing();
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Game")) { game_tab(busy); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Mods")) { mods_tab(busy); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Extra")) { extras_tab(busy); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::End();
    ImGui::PopStyleVar(7);
}

// window
static std::vector<uint8_t> g_pixels;
static int g_width, g_height, g_wheel;
static bool g_held, g_clicked;

static LRESULT CALLBACK on_message(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), g_width, -g_height, 1, 32, BI_RGB}};
        if (!g_pixels.empty()) SetDIBitsToDevice(dc, 0, 0, g_width, g_height, 0, 0, 0, g_height, g_pixels.data(), &bi, DIB_RGB_COLORS);
        EndPaint(w, &ps);
        return 0;
    }
    if (msg == WM_LBUTTONDOWN) { g_held = g_clicked = true; SetCapture(w); }
    if (msg == WM_LBUTTONUP) { g_held = false; ReleaseCapture(); }
    if (msg == WM_MOUSEWHEEL) g_wheel += GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
    if (msg == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcA(w, msg, wp, lp);
}
static UiInput read_input() {
    UiInput in = {-1, -1};
    POINT p;
    GetCursorPos(&p);
    const bool covered = WindowFromPoint(p) != g_window;
    ScreenToClient(g_window, &p);
    if (!covered && p.x >= 0 && p.y >= 0 && p.x < g_width && p.y < g_height) { in.mx = p.x; in.my = p.y; }
    in.click = g_held || g_clicked; g_clicked = false;
    in.wheel = g_wheel; g_wheel = 0;
    if (GetForegroundWindow() != g_window) return in;
    auto held = [](int key) { return GetKeyState(key) < 0; };
    in.up = held(VK_UP); in.down = held(VK_DOWN); in.left = held(VK_LEFT); in.right = held(VK_RIGHT);
    in.ok = held(VK_RETURN); in.back = held(VK_ESCAPE);
    return in;
}
static void draw() {
    RECT r;
    GetClientRect(g_window, &r);
    if (r.right <= 0 || r.bottom <= 0) return;// minimized
    if (r.right != g_width || r.bottom != g_height) {
        g_width = r.right; g_height = r.bottom;
        g_pixels.assign((size_t)g_width * g_height * 4, 0);
    }
    UiInput in = read_input();
    ui_begin(g_width, g_height, (float)GetDpiForWindow(g_window) / 96, &in);
    screen();
    if (ui_end(g_pixels.data(), g_width, g_height)) InvalidateRect(g_window, nullptr, FALSE);
}
static void follow_update() {
    auto ready = [](auto& f) { return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
    if (ready(g_looking)) g_release = g_looking.get();
    if (!ready(g_installing)) return;
    std::string error = g_installing.get();
    if (!error.empty()) { say(RED, error); return; }
    ShellExecuteA(nullptr, "open", (g_folders.repo / "booside.exe").string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    ExitProcess(0);
}

int main(int argc, char** argv) {
    bool play_now = false;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--play") play_now = true;
        else if (arg == "--data" && i + 1 < argc) SetEnvironmentVariableA("HL_DATA", argv[++i]);
        else if (arg.starts_with("--data=")) SetEnvironmentVariableA("HL_DATA", arg.c_str() + 7);
    }
    g_folders = find_folders();
    if (play_now && is_built() && !is_outdated()) return play();

    std::error_code ec;
    fs::remove_all(g_folders.repo / "build/update", ec);// last update garbage
    const std::string state = read_file(g_folders.build() / "setup_state.json");
    g_dump = json_text(state, "dump"); g_update_file = json_text(state, "update"); g_keys = json_text(state, "keys");
    list_mods();
    g_looking = std::async(std::launch::async, find_update, std::string(HL_VERSION));

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSA wc = {};
    wc.lpfnWndProc = on_message;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = "booside";
    RegisterClassA(&wc);
    const int dpi = (int)GetDpiForSystem();
    g_window = CreateWindowA("booside", "Booside " HL_VERSION, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 980 * dpi / 96, 640 * dpi / 96, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(g_window, SW_SHOW);

    for (ULONGLONG last_input = GetTickCount64();;) {
        for (MSG m; PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE);) {
            if (m.message == WM_QUIT) ExitProcess(0); // without waiting GitHub answers
            if (m.message != WM_PAINT) last_input = GetTickCount64();
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        follow_job();
        follow_update();
        draw();
        MsgWaitForMultipleObjects(0, nullptr, FALSE, GetTickCount64() - last_input < 1000 ? 16 : 100, QS_ALLINPUT); // 10fps
    }
}
