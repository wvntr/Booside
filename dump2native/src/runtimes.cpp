#include "runtimes.h"
#include "layout.h"
#include "proc.h"
#include "py.h"
#include <algorithm>
#include <cstdio>
#include <format>

namespace hl::runtimes {
using std::format;

// NVIDIA's DLSS SDK v310.9.16 (DLSS and DLSS frame generation).
static const std::pair<const char*, const char*> DLSS_REPO = {"NVIDIA/DLSS", "9981c6350dc58c0ce21f024fd65e31e851c31689"};
// AMD's FidelityFX SDK v2.4.0: FSR 4.1.2 and its frame generation, for Vulkan.
static const std::pair<const char*, const char*> FSR_REPO = {"GPUOpen-LibrariesAndSDKs/FidelityFX-SDK", "7539ae8b6568ad29ed78a753404351daf3b5cca7"};
// Intel's XeSS SDK v3.0.2: XeSS Super Resolution 2.0.2 (libxess.dll, which has the Vulkan interface).
static const std::pair<const char*, const char*> XESS_REPO = {"intel/xess", "8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0"};

static const File NVIDIA_LICENSE = {"LICENSE.txt", "d4216e39ebef5f9b50a6712ebb37beeb5379862a67733a9999c651f21592aaf0", "LICENSE-NVIDIA-RTX-SDKS.txt"};

std::vector<File> files(Vendor v) {
    switch (v) {
    case Vendor::Nvidia:
#if defined(_WIN32)
        return {{"lib/Windows_x86_64/rel/nvngx_dlss.dll", "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e", "nvngx_dlss.dll"},
                {"lib/Windows_x86_64/rel/nvngx_dlssg.dll", "8d59d49b36410dd6b62fef2503a5871d347415bd85d943fa0848563a95dd50c7", "nvngx_dlssg.dll"},
                NVIDIA_LICENSE};
#elif defined(__linux__) && defined(__x86_64__)
        // (frame generation is Windows only here: nvn_vk_fg.c)
        return {{"lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.310.9.16", "30982c937afed85c96b8d313323de9a650a2eec6de1bb0f714b21750f4ce98f6", "libnvidia-ngx-dlss.so.310.9.16"},
                NVIDIA_LICENSE};
#else
        return {};
#endif
    case Vendor::Amd:
#if defined(_WIN32)
        return {{"Kits/FidelityFX/signedbin/amd_fidelityfx_loader_vk.dll", "38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9", "amd_fidelityfx_loader_vk.dll"},
                {"Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll", "4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7", "amd_fidelityfx_upscaler_vk.dll"},
                {"Kits/FidelityFX/signedbin/amd_fidelityfx_framegeneration_vk.dll", "d002dabff8c5e71eaa715fc99438cd4dc81230262a7897b16bc402efec3498b4", "amd_fidelityfx_framegeneration_vk.dll"},
                {"Kits/FidelityFX/docs/license.md", "32357259b965d6a8001e9e508ba60eda6034027c5923a7d226ffbaff813c2bfb", "LICENSE-AMD-FSR-SDK.md"}};
#else
        return {}; // FSR 4 runs on Windows only (nvn_vk_fsr4.c)
#endif
    default:
#if defined(_WIN32)
        return {{"bin/libxess.dll", "251659dd84a3e84de67c886a4186e01f3eca49b00641906fe38bb6b807e5d5b7", "libxess.dll"},
                {"LICENSE.txt", "784be42c39a4a4d03cf85d88e15e59d75828fca773ce45b8dbfffbd7eaf208df", "LICENSE-INTEL-XESS-SDK.txt"}};
#else
        return {}; // XeSS runs on Windows only (nvn_vk_xess.c)
#endif
    }
}

static std::pair<const char*, const char*> repo_of(Vendor v) { return v == Vendor::Nvidia ? DLSS_REPO : v == Vendor::Amd ? FSR_REPO : XESS_REPO; }

const char* what(Vendor v) {
    switch (v) {
    case Vendor::Nvidia: return "NVIDIA DLSS (DLSS SDK v310.9.16)";
    case Vendor::Amd: return "AMD FSR 4 (FSR SDK v2.4.0)";
    default: return "Intel XeSS (XeSS SDK v3.0.2)";
    }
}

std::vector<Vendor> parse_list(const std::string& text) {
    std::vector<Vendor> out;
    size_t a = 0;
    while (a <= text.size()) {
        size_t z = text.find(',', a);
        if (z == std::string::npos) z = text.size();
        std::string n = py::trim(text.substr(a, z - a));
        a = z + 1;
        if (n.empty()) continue;
        std::string l = n;
        for (auto& c : l) if (c >= 'A' && c <= 'Z') c += 32;
        Vendor v;
        if (l == "nvidia") v = Vendor::Nvidia;
        else if (l == "amd") v = Vendor::Amd;
        else if (l == "intel") v = Vendor::Intel;
        else throw Error(format("--accept-licenses: {} is not nvidia, amd or intel", py::repr_str(n)));
        if (std::find(out.begin(), out.end(), v) == out.end()) out.push_back(v);
    }
    return out;
}

namespace {

// the system's curl (Windows 10 and 11 ship it in System32, taken by its full path), HTTPS only
void download(const std::string& url, const fs::path& to) {
#ifdef _WIN32
    const char* r = std::getenv("SystemRoot");
    std::string curl = r ? std::string(r) + "\\System32\\curl.exe" : "curl";
#else
    std::string curl = "curl";
#endif
    Command c(curl);
    c.add({"-q", "-sSfL", "--proto", "=https", "--proto-redir", "=https", "--connect-timeout", "20",
           // a stalled connection (under 1 KB/s for a minute) gives up, and --retry tries again
           "--speed-limit", "1024", "--speed-time", "60", "--retry", "3", "-o", path_utf8(to), url});
    RunResult r2 = run(c);
    if (r2.code == std::optional<int>(-1) && r2.secs == 0.0) throw Error(format("{} did not start: {}", curl, r2.out));
    if (r2.code != std::optional<int>(0)) throw Error("download failed: " + py::trim(py::lossy_utf8(Bytes(r2.out.begin(), r2.out.end()))));
}

// The name of a file of `f`'s kind that is not the pinned one: `f` itself in another version, or on Linux any
// libnvidia-ngx-dlss.so.<version> (runtime/nvn_vk_dlss.c dlss_file takes any). In `root`'s build/ too, beside the game's
// program, where the game takes the player's own as well (dlss_find, fsr4_find): every file of that kind there is theirs.
std::optional<std::string> other_version(const fs::path& root, const File& f, const std::function<bool(const File&)>& pinned) {
    fs::path build = root / "build";
    std::string name = f.name;
    std::error_code ec;
    size_t i = name.find(".so.");
    if (i != std::string::npos) {
        std::string stem = name.substr(0, i + 3);
        const std::pair<fs::path, std::string> dirs[] = {{root, ""}, {build, "build/"}};
        for (auto& [dir, shown] : dirs) {
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                std::string n = path_utf8(it->path().filename());
                if (n.rfind(stem, 0) == 0 && (!shown.empty() || n != name || !pinned(f))) return shown + n;
            }
            ec.clear();
        }
        return std::nullopt;
    }
    if (fs::exists(build / utf8_path(name), ec)) return "build/" + name;
    if (fs::exists(root / utf8_path(name), ec) && !pinned(f)) return name;
    return std::nullopt;
}

void fetch_vendor(const fs::path& root, Vendor v, const Say& say) {
    auto fl = files(v);
    if (fl.empty()) { say(format("runtimes: {}: not used on this system", what(v))); return; }
    auto pinned = [&](const File& f) {
        try { return sha256_file(root / utf8_path(f.name)) == f.sha256; } catch (const Error&) { return false; }
    };
    // a program file of another version is the player's own: theirs stays, and nothing of this vendor's is mixed in
    for (auto& f : fl) {
        if (std::string(f.name).rfind("LICENSE", 0) == 0) continue;
        if (auto name = other_version(root, f, pinned)) {
            say(format("runtimes: {}: {} is already there in another version, left as it is", what(v), *name));
            return;
        }
    }
    auto [repo, commit] = repo_of(v);
    // every file downloaded and checked first, then all put in place: a failed download leaves no half set behind
    std::vector<std::pair<fs::path, fs::path>> ready;
    std::optional<std::pair<fs::path, std::string>> failed;
    for (auto& f : fl) {
        if (pinned(f)) continue;
        // (a leading dot: the game and the launcher take any libnvidia-ngx-dlss.so* for the library)
        fs::path part = root / utf8_path(format(".{}.download", f.name));
        say(format("runtimes: downloading {} from github.com/{}", f.name, repo));
        std::string url = format("https://raw.githubusercontent.com/{}/{}/{}", repo, commit, f.path);
        try {
            download(url, part);
            std::string h = sha256_file(part);
            if (h == f.sha256) ready.emplace_back(part, root / utf8_path(f.name));
            else failed = {part, format("{}: its SHA-256 is {}, not the pinned {}", f.name, h, f.sha256)};
        } catch (const Error& e) { failed = {part, format("{}: {}", f.name, e.what())}; }
        if (failed) break;
    }
    if (failed) {
        std::error_code ec;
        fs::remove(failed->first, ec);
        for (auto& [p, d] : ready) fs::remove(p, ec);
        throw Error(failed->second);
    }
    for (auto& [part, dest] : ready) {
        // (an older pinned copy in use by a running game cannot be replaced on Windows; the error says so)
        std::error_code ec;
        fs::rename(part, dest, ec);
        if (ec) {
            std::error_code e2;
            fs::remove(part, e2);
            throw Error(path_utf8(dest) + ": " + ec.message());
        }
    }
    say(format("runtimes: {}: ready", what(v)));
}

} // namespace

void fetch(const fs::path& root, const std::vector<Vendor>& vendors, const Say& say) {
    std::optional<std::string> first_err;
    for (Vendor v : vendors) {
        try { fetch_vendor(root, v, say); }
        catch (const Error& e) {
            say(format("runtimes: {}: {}", what(v), e.what()));
            if (!first_err) first_err = format("{}: {}", what(v), e.what());
        }
    }
    if (first_err) throw Error(*first_err);
}

int main(const fs::path& repo, const std::vector<std::string>& args) {
    std::vector<Vendor> vendors;
    for (size_t i = 0; i < args.size(); i++) {
        std::optional<std::string> list;
        const std::string& a = args[i];
        if (a.rfind("--accept-licenses=", 0) == 0) list = a.substr(18);
        else if (a == "--accept-licenses" && i + 1 < args.size()) list = args[++i];
        if (!list) continue;
        try {
            for (Vendor x : parse_list(*list)) if (std::find(vendors.begin(), vendors.end(), x) == vendors.end()) vendors.push_back(x);
        } catch (const Error& e) {
            std::fprintf(stderr, "dump2native runtimes: %s\n", e.what());
            return 2;
        }
    }
    if (vendors.empty()) {
        std::fprintf(stderr, "usage: dump2native runtimes --accept-licenses <nvidia,amd,intel> [--repo <folder>]\n");
        return 2;
    }
    try { fetch(layout::data_root(repo), vendors, [](const std::string& l) { std::puts(l.c_str()); }); }
    catch (const Error&) { return 1; }
    return 0;
}

} // namespace hl::runtimes
