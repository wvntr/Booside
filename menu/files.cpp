#include "files.h"
#include <shlobj.h>
#include <algorithm>
#include <fstream>
#include <iterator>

static bool can_write(const fs::path& folder) {
    fs::path test = folder / ".write-test";
    bool ok = (bool)std::ofstream(test);
    std::error_code ec;
    fs::remove(test, ec);
    return ok;
}
Folders find_folders() {
    char self[4096], env[4096];
    GetModuleFileNameA(nullptr, self, sizeof self);
    Folders f;
    f.repo = fs::path(self).parent_path();
    DWORD n = GetEnvironmentVariableA("HL_DATA", env, sizeof env);
    if (n && n < sizeof env) f.data = fs::absolute(env);
    else if (!can_write(f.repo) && GetEnvironmentVariableA("LOCALAPPDATA", env, sizeof env)) f.data = fs::path(env) / "hotel-luigi";
    else f.data = f.repo;
    if (f.data != f.repo) SetEnvironmentVariableA("HL_DATA", f.data.string().c_str());// dump2native and the game read it too
    std::error_code ec;
    fs::create_directories(f.data / "config", ec);
    fs::create_directories(f.build(), ec);
    return f;
}

std::string read_file(const fs::path& file) {
    std::ifstream f(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
std::string json_text(const std::string& json, const std::string& key, size_t from) {
    size_t at = json.find("\"" + key + "\"", from);
    if (at == std::string::npos) return "";
    at = json.find_first_not_of(" \t\r\n:", at + key.size() + 2);
    if (at == std::string::npos || json[at] != '"') return "";
    std::string text;
    for (at++; at < json.size() && json[at] != '"'; at++) {
        if (json[at] == '\\' && at + 1 < json.size()) at++;
        text += json[at];
    }
    return text;
}
bool save_mod_switch(const fs::path& ini, const std::string& mod, bool on) {
    std::vector<std::string> lines;
    std::ifstream in(ini);
    for (std::string l; std::getline(in, l);) lines.push_back(trim(l));
    in.close();
    const std::string line = mod + " = " + (on ? "on" : "off");
    auto old = std::find_if(lines.begin(), lines.end(), [&](const std::string& l) { return trim(l.substr(0, l.find('='))) == mod; });
    auto section = std::find(lines.begin(), lines.end(), "[mods]");
    if (old != lines.end()) *old = line;
    else if (section != lines.end()) lines.insert(section + 1, line);
    else lines.insert(lines.end(), {"[mods]", line});

    fs::path temp = ini;
    temp += ".tmp";
    std::ofstream out(temp);
    for (const std::string& l : lines) out << l << '\n';
    out.close();
    if (!out) return false;
    std::error_code ec;
    fs::rename(temp, ini, ec);
    return !ec;
}

static std::string quoted(const std::string& s) {
    if (!s.empty() && s.find_first_of(" \t\"") == std::string::npos) return s;
    std::string q = "\"";
    size_t slashes = 0;
    for (char c : s) {
        if (c == '"') q.append(slashes + 1, '\\');
        slashes = c == '\\' ? slashes + 1 : 0;
        q += c;
    }
    return q.append(slashes, '\\') + "\"";
}
bool Program::start(const std::vector<std::string>& command, const fs::path& folder, const fs::path& log) {
    close();
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
    HANDLE out = INVALID_HANDLE_VALUE;
    if (!log.empty()) out = CreateFileA(log.string().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, CREATE_ALWAYS, 0, nullptr);
    else if (CreatePipe(&pipe, &out, &inherit, 0)) SetHandleInformation(pipe, HANDLE_FLAG_INHERIT, 0);
    if (out == INVALID_HANDLE_VALUE) return false;

    HANDLE in = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOA si = {};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = si.hStdError = out;
    std::string line;
    for (const std::string& s : command) line += (line.empty() ? "" : " ") + quoted(s);
    PROCESS_INFORMATION pi = {};
    BOOL ok = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, folder.string().c_str(), &si, &pi);
    CloseHandle(out);
    CloseHandle(in);
    if (!ok) { close(); return false; }
    if (log.empty()) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = {};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        job = CreateJobObjectA(nullptr, nullptr);
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof limit);
        AssignProcessToJobObject(job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    process = pi.hProcess;
    return true;
}
std::string Program::output() {
    std::string text;
    char buf[4096];
    DWORD ready = 0, n = 0;
    while (pipe && PeekNamedPipe(pipe, nullptr, 0, nullptr, &ready, nullptr) && ready && ReadFile(pipe, buf, std::min<DWORD>(ready, sizeof buf), &n, nullptr) && n)
        text.append(buf, n);
    return text;
}
bool Program::ended(DWORD wait_ms) {
    if (!process || WaitForSingleObject(process, wait_ms) != WAIT_OBJECT_0) return false;
    DWORD code = 0;
    GetExitCodeProcess(process, &code);
    exit_code = (int)code;
    CloseHandle(process);
    process = nullptr;
    return true;
}
void Program::stop() {
    if (job) TerminateJobObject(job, 1);
}
void Program::close() {
    for (HANDLE* h : {&process, &job, &pipe}) {
        if (*h) CloseHandle(*h);
        *h = nullptr;
    }
}
std::string run(const std::vector<std::string>& command, const fs::path& folder, int& exit_code) {
    Program p;
    std::string text;
    exit_code = -1;
    if (!p.start(command, folder)) return "";
    while (!p.ended(20)) text += p.output();
    text += p.output();
    exit_code = p.exit_code;
    return text;
}

std::string pick_path(HWND owner, bool folder, const wchar_t* name, const wchar_t* types) {
    IFileOpenDialog* dialog = nullptr;
    IShellItem* item = nullptr;
    PWSTR wide = nullptr;
    std::string path;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return "";
    COMDLG_FILTERSPEC filter = {name, types};
    if (folder) dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    else dialog->SetFileTypes(1, &filter);
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wide)))
        path = fs::path(wide).string();
    CoTaskMemFree(wide);
    if (item) item->Release();
    dialog->Release();
    return path;
}
bool make_shortcut(const fs::path& program) {
    PWSTR desktop = nullptr;
    IShellLinkW* link = nullptr;
    IPersistFile* file = nullptr;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)) && SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)));
    if (ok) {
        link->SetPath(program.wstring().c_str());
        link->SetArguments(L"--play");
        link->SetWorkingDirectory(program.parent_path().wstring().c_str());
        ok = SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))) && SUCCEEDED(file->Save((fs::path(desktop) / "Booside.lnk").wstring().c_str(), TRUE));
    }
    if (file) file->Release();
    if (link) link->Release();
    CoTaskMemFree(desktop);
    return ok;
}
