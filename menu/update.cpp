#include "update.h"
#include <cstdio>

static const char* const LATEST = "https://api.github.com/repos/wvntr/Booside/releases/latest"; // yup, manual and thats it, ill start using ids later
static const std::string ZIP = "-windows-x86_64.zip";

static long long number(const std::string& version) { // -1 is for dev builds!
    int major, minor, patch;
    char rest;
    if (std::sscanf(version.c_str(), "v%d.%d.%d%c", &major, &minor, &patch, &rest) != 3) return -1;
    return (major * 100000ll + minor) * 100000ll + patch;
}
Release find_update(const std::string& version) {
    if (number(version) < 0) return {};
    int code;
    std::string json = run({"curl", "-sSfL", "--max-time", "20", "-H", "Accept: application/vnd.github+json", LATEST}, ".", code);
    Release r;
    r.tag = json_text(json, "tag_name");
    if (code || number(r.tag) <= number(version)) return {};
    for (size_t at = 0; (at = json.find("\"browser_download_url\"", at)) != std::string::npos; at++) {
        r.url = json_text(json, "browser_download_url", at);
        if (!r.url.ends_with(ZIP)) continue;
        size_t digest = json.rfind("\"digest\"", at); // NOTE: GITHUB USES DIGEST BEFORE THE URL
        r.sha256 = digest == std::string::npos ? "" : json_text(json, "digest", digest);
        if (r.sha256.size() != 71 || !r.sha256.starts_with("sha256:")) return {};
        r.sha256.erase(0, 7);
        return r;
    }
    return {};
}
std::string install_update(const Release& release, const fs::path& repo) {
    const fs::path temp = repo / "build" / "update", zip = temp / "update.zip", fresh = temp / "new", old = temp / "old";
    std::error_code ec;
    fs::remove_all(temp, ec);
    fs::create_directories(fresh, ec);
    int code;
    std::string said = run({"curl", "-sSfL", "--connect-timeout", "20", "-o", zip.string(), release.url}, repo, code);
    if (code) return "The download failed: " + trim(said);
    said = run({(repo / "build" / "dump2native.exe").string(), "sha256", zip.string()}, repo, code);
    if (code || said.substr(0, 64) != release.sha256) return "File is corrupted, try again.";
    said = run({"tar", "-xf", zip.string(), "-C", fresh.string()}, repo, code);
    if (code) return "Couldn't unzip: " + trim(said);

    fs::path top;
    for (const auto& e : fs::directory_iterator(fresh, ec)) top = e.path();
    if (top.empty()) return "The download is empty.";
    std::vector<fs::path> files;
    for (const auto& e : fs::recursive_directory_iterator(top, ec))
        if (e.is_regular_file()) files.push_back(e.path().lexically_relative(top));
    if (ec) return "Couldn't read files: " + ec.message();
    for (const fs::path& f : files) {
        if (fs::exists(repo / f, ec)) {
            if (*f.begin() == "config") continue;
            fs::create_directories((old / f).parent_path(), ec);
            fs::rename(repo / f, old / f, ec); // windows doesnt let overwrite but we can move them
            if (ec) return "Could not replace " + f.string() + ": " + ec.message();
        }
        fs::create_directories((repo / f).parent_path(), ec);
        fs::rename(top / f, repo / f, ec);
        if (ec) return "Could not install " + f.string() + ": " + ec.message();
    }
    return "";
}
