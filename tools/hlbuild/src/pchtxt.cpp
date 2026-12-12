#include "pchtxt.h"
#include "py.h"
#include <algorithm>
#include <cstdio>
#include <format>
#include <map>

namespace hl::pchtxt {
using namespace py;

static std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
    return s;
}
static bool starts_with(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
static bool ends_with(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
static std::string trim_end_char(std::string s, char c) { while (!s.empty() && s.back() == c) s.pop_back(); return s; }
static bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

std::string rel_key(const std::string& rel) { return replace_all(rel, "\\", "/"); }

// re.sub(r'\s*::\s*', ' :: ', rel_key(k.strip())).lower()
std::string norm_key(const std::string& k) {
    auto s = decode_utf8(rel_key(trim(k)));
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = i;
        while (j < s.size() && is_space(s[j])) j++;
        if (j + 1 < s.size() && s[j] == ':' && s[j + 1] == ':') {
            size_t k2 = j + 2;
            while (k2 < s.size() && is_space(s[k2])) k2++;
            out += " :: ";
            i = k2;
        } else { push_utf8(out, s[i]); i++; }
    }
    return to_lower(out);
}

Settings read_settings(const fs::path& path) {
    Settings out;
    Bytes b;
    try { b = read_file(path); } catch (const Error&) { return out; }
    std::string text = lossy_utf8(b);
    if (starts_with(text, "\xEF\xBB\xBF")) text.erase(0, 3);
    std::vector<std::string> lines;
    std::string cur;
    for (char c : text) { if (c == '\r' || c == '\n') { lines.push_back(cur); cur.clear(); } else cur += c; }
    lines.push_back(cur);
    std::string sect;
    for (auto& raw : lines) {
        std::string line = trim(raw);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[' && line.back() == ']' && line.size() >= 2) { sect = to_lower(trim(line.substr(1, line.size() - 2))); continue; }
        if (!(sect.empty() || sect == "mods") || line.find('=') == std::string::npos) continue;
        size_t eq = line.rfind('=');
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        // re.split(r'\s[;#]', v)[0]: the value ends before whitespace followed by ; or #
        auto cs = decode_utf8(v);
        size_t cut = cs.size();
        for (size_t i = 0; i + 1 < cs.size(); i++) if (is_space(cs[i]) && (cs[i + 1] == ';' || cs[i + 1] == '#')) { cut = i; break; }
        std::string vv;
        for (size_t i = 0; i < cut; i++) push_utf8(vv, cs[i]);
        vv = to_lower(trim(vv));
        if (vv == "off" || vv == "0" || vv == "no" || vv == "false" || vv == "disabled") out[norm_key(k)] = false;
        else if (vv == "on" || vv == "1" || vv == "yes" || vv == "true" || vv == "enabled") out[norm_key(k)] = true;
    }
    return out;
}

static std::string mod_of(const std::string& rel) { std::string k = rel_key(rel); return k.substr(0, k.find('/')); }
static bool get_or(const Settings& s, const std::string& key, bool d) { auto it = s.find(norm_key(key)); return it == s.end() ? d : it->second; }
bool file_on(const std::string& rel, const Settings& s) { return get_or(s, mod_of(rel), true) && get_or(s, rel, true); }

std::vector<std::string> block_keys(const std::string& rel, const std::vector<Block>& blocks) {
    std::vector<std::string> out;
    for (size_t i = 0; i < blocks.size(); i++) {
        const std::string& t = blocks[i].title;
        size_t same = std::count_if(blocks.begin(), blocks.end(), [&](const Block& b) { return b.title == t; });
        out.push_back(!t.empty() && same == 1 ? rel_key(rel) + " :: " + t : rel_key(rel) + " :: #" + std::to_string(i + 1));
    }
    return out;
}

std::string nso_build_id(const fs::path& path) {
    Bytes b;
    try { b = read_file(path); } catch (const Error& e) { throw ModError(e.what()); }
    if (b.size() < 4 || std::memcmp(b.data(), "NSO0", 4) != 0) throw ModError(path_utf8(path) + " is not an NSO file");
    size_t a = std::min<size_t>(0x40, b.size()), z = std::min<size_t>(0x60, b.size());
    return hex(b.data() + a, z - a);
}

bool same_build(const std::string& a, const std::string& b) { return trim_end_char(to_lower(a), '0') == trim_end_char(to_lower(b), '0'); }

static std::string rel_of(const fs::path& folder, const fs::path& p) {
    fs::path r = p.lexically_relative(folder);
    return path_utf8(r.empty() ? p : r);
}

static void walk(const fs::path& d, std::vector<fs::path>& out) {
    std::error_code ec;
    fs::directory_iterator it(d, ec), end;
    if (ec) return;
    std::vector<fs::path> dirs;
    for (; it != end; it.increment(ec)) {
        if (ec) break;
        fs::path p = it->path();
        std::error_code e2;
        if (fs::is_directory(p, e2)) {
            if (!it->is_symlink(e2)) dirs.push_back(p);
        } else {
            std::string n = to_lower(path_utf8(p.filename()));
            if (ends_with(n, ".pchtxt") || ends_with(n, ".ips")) out.push_back(p);
        }
    }
    std::stable_sort(dirs.begin(), dirs.end(), [](const fs::path& a, const fs::path& b) { return to_lower(path_utf8(a.filename())) < to_lower(path_utf8(b.filename())); });
    for (auto& x : dirs) walk(x, out);
}

std::vector<fs::path> find_mods(const fs::path& folder) {
    std::vector<fs::path> found;
    std::error_code ec;
    if (fs::is_directory(folder, ec)) walk(folder, found);
    std::vector<std::pair<std::string, fs::path>> keyed;
    for (auto& p : found) keyed.emplace_back(to_lower(rel_of(folder, p)), p);
    std::stable_sort(keyed.begin(), keyed.end(), [](auto& a, auto& b) { return a.first < b.first; });
    found.clear();
    for (auto& k : keyed) found.push_back(k.second);
    return found;
}

static Bytes hex_bytes(const std::string& s, bool little) {
    bool ok = !s.empty() && s.size() % 2 == 0 && std::all_of(s.begin(), s.end(), [](char c) { return is_hex(c); });
    if (!ok) throw Error("not an even number of hex digits: " + repr_str(s));
    Bytes b;
    for (size_t i = 0; i < s.size(); i += 2) b.push_back((uint8_t)std::stoi(s.substr(i, 2), nullptr, 16));
    if (little) std::reverse(b.begin(), b.end());
    return b;
}

static std::string latin1_error(uint32_t c, size_t pos) {
    char e[24];
    if (c < 0x10000) std::snprintf(e, sizeof e, "\\u%04x", c); else std::snprintf(e, sizeof e, "\\U%08x", c);
    return std::format("'latin-1' codec can't encode character '{}' in position {}: ordinal not in range(256)", e, pos);
}

Bytes unescape(const std::string& s) {
    std::vector<uint8_t> b;
    size_t ci = 0;
    for (char32_t c : decode_utf8(s)) {
        if (c > 0xff) throw Error(latin1_error(c, ci));
        b.push_back((uint8_t)c);
        ci++;
    }
    std::vector<uint32_t> out;
    size_t i = 0;
    auto bad = [](const std::string& what, size_t a, size_t z) { return Error(std::format("'unicodeescape' codec can't decode bytes in position {}-{}: {}", a, z, what)); };
    auto oct = [](uint8_t c) { return c >= '0' && c <= '7'; };
    while (i < b.size()) {
        if (b[i] != '\\') { out.push_back(b[i]); i++; continue; }
        if (i + 1 >= b.size()) throw Error(std::format("'unicodeescape' codec can't decode byte 0x5c in position {}: \\ at end of string", i));
        uint8_t c = b[i + 1];
        int simple = -1;
        switch (c) {
        case '\\': simple = 0x5c; break;
        case '\'': simple = 0x27; break;
        case '"': simple = 0x22; break;
        case 'a': simple = 7; break;
        case 'b': simple = 8; break;
        case 'f': simple = 12; break;
        case 'n': simple = 10; break;
        case 'r': simple = 13; break;
        case 't': simple = 9; break;
        case 'v': simple = 11; break;
        }
        if (simple >= 0) { out.push_back((uint32_t)simple); i += 2; }
        else if (c == '\n') i += 2;
        else if (oct(c)) {
            uint32_t v = 0;
            size_t j = i + 1;
            while (j < b.size() && j < i + 4 && oct(b[j])) { v = v * 8 + (b[j] - '0'); j++; }
            out.push_back(v);
            i = j;
        } else if (c == 'x' || c == 'u' || c == 'U') {
            size_t n = c == 'x' ? 2 : c == 'u' ? 4 : 8;
            bool ok = i + 2 + n <= b.size();
            for (size_t k = 0; ok && k < n; k++) ok = is_hex((char)b[i + 2 + k]);
            if (!ok) {
                size_t end = i + 2, lim = std::min(b.size(), i + 2 + n);
                for (size_t k = i + 2; k < lim && is_hex((char)b[k]); k++) end = k + 1;
                const char* what = c == 'x' ? "truncated \\xXX escape" : c == 'u' ? "truncated \\uXXXX escape" : "truncated \\UXXXXXXXX escape";
                throw bad(what, i, end - 1);
            }
            uint64_t v = std::stoull(std::string(b.begin() + i + 2, b.begin() + i + 2 + n), nullptr, 16);
            if (v > 0x10ffff) throw bad("illegal Unicode character", i, i + 1 + n);
            out.push_back((uint32_t)v);
            i += 2 + n;
        } else if (c == 'N') throw bad("malformed \\N character escape", i, i + 1);
        else { out.push_back(0x5c); i += 1; }
    }
    Bytes r;
    for (size_t k = 0; k < out.size(); k++) {
        if (out[k] > 0xff) throw Error(latin1_error(out[k], k));
        r.push_back((uint8_t)out[k]);
    }
    return r;
}

// the start of a record line: `<hex offset> <hex bytes | "string">` followed by whitespace, // or the end
static bool record(const std::string& line, std::string& off, std::string& val_out) {
    size_t off_end = 0;
    while (off_end < line.size() && is_hex(line[off_end])) off_end++;
    if (off_end == 0) return false;
    std::string rest = line.substr(off_end);
    std::string val = trim_start(rest);
    if (val.size() == rest.size()) return false; // \s+
    size_t end;
    if (!val.empty() && val[0] == '"') {
        std::string body = val.substr(1);
        auto cps = decode_utf8(body);
        size_t byte = 0;
        std::optional<size_t> close;
        for (size_t i = 0; i < cps.size(); i++) {
            std::string one;
            push_utf8(one, cps[i]);
            size_t at = byte;
            byte += one.size();
            if (cps[i] == '\\') {
                if (i + 1 >= cps.size()) break;
                std::string nx;
                push_utf8(nx, cps[i + 1]);
                byte += nx.size();
                i++;
            } else if (cps[i] == '"') { close = at + 2; break; }
        }
        if (!close) return false;
        end = *close;
    } else {
        size_t n = 0;
        while (n < val.size() && is_hex(val[n])) n++;
        if (n == 0) return false;
        end = n;
    }
    std::string after = val.substr(end);
    bool ws = false;
    if (!after.empty()) { auto c = decode_utf8(after); ws = is_space(c[0]); }
    if (after.empty() || ws || starts_with(after, "//")) {
        off = line.substr(0, off_end);
        val_out = val.substr(0, end);
        return true;
    }
    return false;
}

std::pair<std::optional<std::string>, std::vector<Block>> parse_pchtxt(const std::string& text, const std::string& name) {
    std::optional<std::string> bid;
    __int128 shift = 0;
    bool little = false;
    std::vector<Block> blocks;
    std::string title;
    std::optional<size_t> cur;
    size_t n = 0;
    for (auto& raw : splitlines(text)) {
        n++;
        std::string line = trim(raw);
        if (line.empty()) continue;
        if (starts_with(line, "//")) {
            std::string t = trim(line.substr(2));
            if (!t.empty()) title = t;
            continue;
        }
        if (line[0] == '#') continue;
        if (line[0] == '@') {
            auto parts = split_whitespace(line);
            std::string word = to_lower(parts[0]);
            if (word == "@stop") break;
            if (starts_with(word, "@nsobid-")) {
                auto cps = decode_utf8(parts[0]);
                std::string id;
                for (size_t i = 8; i < cps.size(); i++) push_utf8(id, cps[i]);
                bid = id;
            } else if (word == "@flag") {
                if (parts.size() >= 3 && to_lower(parts[1]) == "offset_shift") {
                    auto v = int0(parts[2]);
                    if (!v) throw ModError(std::format("{} line {}: invalid literal for int() with base 0: {}", name, n, repr_str(parts[2])));
                    shift = *v;
                } else if (parts.size() >= 2 && (to_lower(parts[1]) == "little-endian" || to_lower(parts[1]) == "big-endian")) little = to_lower(parts[1]) == "little-endian";
            } else if (word == "@little-endian" || word == "@big-endian") little = word == "@little-endian";
            else if (word == "@enabled" || word == "@disabled") { blocks.push_back({title, word == "@enabled", {}}); cur = blocks.size() - 1; }
            continue;
        }
        if (!cur) continue;
        std::string off, val;
        if (!record(line, off, val))
            throw ModError(std::format("{} line {}: expected \"<hex offset> <hex bytes>\" or <hex offset> \"string\": {}", name, n, repr_str(raw)));
        Bytes data;
        try { data = val[0] == '"' ? unescape(val.substr(1, val.size() - 2)) : hex_bytes(val, little); }
        catch (const Error& e) { throw ModError(std::format("{} line {}: {}", name, n, e.what())); }
        // i128::from_str_radix(off, 16).unwrap_or(i128::MAX / 2) + shift - NSO_HEADER, then `as i64`
        unsigned __int128 v = 0;
        bool over = false;
        const unsigned __int128 max = ((unsigned __int128)1 << 127) - 1;
        for (char c : off) {
            unsigned d = c <= '9' ? c - '0' : (c | 32) - 'a' + 10;
            if (v > (max - d) / 16) { over = true; break; }
            v = v * 16 + d;
        }
        if (over) v = max / 2;
        unsigned __int128 sum = v + (unsigned __int128)shift - (unsigned __int128)NSO_HEADER;
        blocks[*cur].recs.push_back({(int64_t)(uint64_t)sum, std::move(data), n});
    }
    return {bid, blocks};
}

std::vector<Rec> parse_ips(const Bytes& data, const std::string& name) {
    size_t width;
    std::string eof;
    if (data.size() >= 5 && std::memcmp(data.data(), "PATCH", 5) == 0) { width = 3; eof = "EOF"; }
    else if (data.size() >= 5 && std::memcmp(data.data(), "IPS32", 5) == 0) { width = 4; eof = "EEOF"; }
    else throw ModError(name + ": not an IPS / IPS32 file");
    std::vector<Rec> recs;
    size_t p = 5;
    for (;;) {
        bool at_eof = p <= data.size() && data.size() - p >= width && std::memcmp(data.data() + p, eof.data(), width) == 0;
        if (at_eof && p + width + 4 >= data.size()) break;
        if (p + width + 2 > data.size()) throw ModError(name + ": ends without " + eof);
        int64_t off = 0;
        for (size_t i = 0; i < width; i++) off = off << 8 | data[p + i];
        size_t size = (size_t)data[p + width] << 8 | data[p + width + 1];
        p += width + 2;
        Bytes chunk;
        if (size != 0) {
            size_t a = std::min(p, data.size()), z = std::min(p + size, data.size());
            chunk.assign(data.begin() + a, data.begin() + z);
            p += size;
        } else {
            if (p + 2 > data.size()) throw ModError(name + ": unpack_from requires a buffer of at least 2 bytes");
            size_t count = (size_t)data[p] << 8 | data[p + 1];
            if (p + 3 <= data.size()) chunk.assign(count, data[p + 2]);
            p += 3;
        }
        recs.push_back({off - NSO_HEADER, std::move(chunk), recs.size() + 1});
    }
    return recs;
}

// -> (build id, blocks) of one .pchtxt / .ips file
static std::pair<std::string, std::vector<Block>> read_mod(const fs::path& folder, const fs::path& path) {
    std::string r = rel_of(folder, path);
    Bytes data;
    try { data = read_file(path); } catch (const Error& e) { throw ModError(r + ": " + e.what()); }
    if (ends_with(to_lower(path_utf8(path)), ".ips")) {
        std::string base = path_utf8(path.filename());
        std::string bid = base;
        size_t i = base.rfind('.');
        if (i != std::string::npos && i > 0 && !std::all_of(base.begin(), base.begin() + i, [](char c) { return c == '.'; })) bid = base.substr(0, i);
        if (bid.size() < 2 || bid.size() > 64 || !std::all_of(bid.begin(), bid.end(), [](char c) { return is_hex(c); }))
            throw ModError(r + ": an .ips file is named after the build ID it patches (<build id>.ips)");
        return {bid, {{"", true, parse_ips(data, r)}}};
    }
    std::string text = lossy_utf8(data);
    if (starts_with(text, "\xEF\xBB\xBF")) text.erase(0, 3);
    auto [bid, blocks] = parse_pchtxt(text, r);
    if (!bid || bid->empty()) throw ModError(r + ": no @nsobid-<build id> line, so it is not known which program it patches");
    return {*bid, blocks};
}

static void check_build(const std::string& rel, const std::string& bid, const std::optional<std::string>& want) {
    if (want && !same_build(bid, *want))
        throw ModError(std::format("{} is for build ID {}, but your main is {}: it was written for another version of the game (or another module, "
                                   "e.g. sdk / subsdk). Remove it from the mods folder or switch it off.",
                                   rel, trim_end_char(to_lower(bid), '0'), trim_end_char(*want, '0')));
}

std::vector<Mod> load_mods(const fs::path& folder, const std::optional<fs::path>& main_nso, const Settings& settings) {
    std::optional<std::string> want;
    if (main_nso) want = nso_build_id(*main_nso);
    std::vector<Mod> out;
    for (auto& path : find_mods(folder)) {
        std::string r = rel_of(folder, path);
        if (!file_on(r, settings)) continue;
        auto [bid, blocks] = read_mod(folder, path);
        check_build(r, bid, want);
        auto keys = block_keys(r, blocks);
        for (size_t i = 0; i < blocks.size(); i++) {
            auto& b = blocks[i];
            if (get_or(settings, keys[i], b.enabled) && !b.recs.empty()) {
                Mod m{r, b.title, {}};
                for (auto& rc : b.recs) m.recs.push_back({rc.off, rc.data, r + ":" + std::to_string(rc.where)});
                out.push_back(std::move(m));
            }
        }
    }
    return out;
}

static bool has_romfs(const fs::path& m) {
    std::error_code ec;
    if (!fs::is_directory(m, ec)) return false;
    if (fs::is_directory(m / "romfs", ec)) return true;
    for (fs::directory_iterator it(m, ec), end; !ec && it != end; it.increment(ec)) {
        std::string n = path_utf8(it->path().filename());
        if (!n.empty() && n[0] != '.' && fs::is_directory(it->path() / "romfs", ec)) return true;
    }
    return false;
}

std::optional<std::string> fingerprint(const std::vector<Mod>& mods) {
    Sha256 h;
    bool any = false;
    for (auto& m : mods) for (auto& r : m.recs) {
        uint8_t o[8], l[4];
        for (int i = 0; i < 8; i++) o[i] = (uint8_t)((uint64_t)r.off >> (8 * i));
        for (int i = 0; i < 4; i++) l[i] = (uint8_t)((uint32_t)r.data.size() >> (8 * i));
        h.update(o, 8);
        h.update(l, 4);
        h.update(r.data.data(), r.data.size());
        any |= !r.data.empty();
    }
    if (!any) return std::nullopt;
    return hex(h.finish());
}

std::vector<std::string> tree(const fs::path& folder, const std::optional<fs::path>& main_nso, const Settings& settings) {
    std::optional<std::string> want;
    if (main_nso) want = nso_build_id(*main_nso);
    auto on = [&](const std::string& k, bool d) { return std::string(get_or(settings, k, d) ? "1" : "0"); };
    std::vector<std::vector<std::string>> lines;
    std::vector<std::string> seen;
    auto has = [&](const std::string& m) { return std::find(seen.begin(), seen.end(), m) != seen.end(); };
    for (auto& path : find_mods(folder)) {
        std::string r = rel_of(folder, path);
        std::string m = mod_of(r), rk = rel_key(r);
        bool ips = ends_with(to_lower(path_utf8(path)), ".ips");
        std::vector<Block> blocks;
        std::string note;
        try {
            auto [bid, bl] = read_mod(folder, path);
            if (want && !same_build(bid, *want)) {
                note = "for build ID " + trim_end_char(to_lower(bid), '0') + ", not your main: another version of the game or another module";
            } else {
                blocks = bl;
                if (ips) note = "IPS, " + std::to_string(bl[0].recs.size()) + " record(s)";
            }
        } catch (const ModError& e) { note = replace_all(e.what(), r + ": ", ""); }
        if (!has(m)) {
            seen.push_back(m);
            lines.push_back({"mod", m, on(m, true), m, m == rk ? note : "", has_romfs(folder / utf8_path(m)) ? "romfs" : ""});
        }
        if (m != rk) lines.push_back({"file", rk, on(rk, true), rk.substr(m.size() + 1), note});
        if (!ips) {
            auto keys = block_keys(r, blocks);
            for (size_t i = 0; i < blocks.size(); i++) {
                auto& b = blocks[i];
                std::string label = b.title.empty() ? "block " + keys[i].substr(keys[i].rfind('#') + 1) : b.title;
                lines.push_back({"block", keys[i], on(keys[i], b.enabled), b.enabled ? "1" : "0", std::to_string(b.recs.size()), label});
            }
        }
    }
    std::error_code ec;
    if (fs::is_directory(folder, ec)) {
        std::vector<std::string> ds;
        for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) ds.push_back(path_utf8(it->path().filename()));
        std::stable_sort(ds.begin(), ds.end(), [](auto& a, auto& b) { return to_lower(a) < to_lower(b); });
        for (auto& d : ds) if (!has(d) && has_romfs(folder / utf8_path(d))) lines.push_back({"mod", d, on(d, true), d, "", "romfs-only"});
    }
    try {
        auto mods = load_mods(folder, main_nso, settings);
        lines.push_back({"state", fingerprint(mods).value_or("none"), ""});
    } catch (const ModError& e) { lines.push_back({"state", "error", e.what()}); }
    std::vector<std::string> out;
    for (auto& l : lines) {
        std::string row;
        for (size_t i = 0; i < l.size(); i++) {
            if (i) row += '\t';
            auto w = split_whitespace(l[i]);
            for (size_t k = 0; k < w.size(); k++) { if (k) row += ' '; row += w[k]; }
        }
        out.push_back(row);
    }
    return out;
}

static std::string short_hex(const Bytes& b) {
    if (b.size() <= 16) return hex(b);
    return std::format("{}.. ({} bytes)", hex(b.data(), 16), b.size());
}

static int64_t sat_add(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_add_overflow(a, b, &r)) return b > 0 ? INT64_MAX : INT64_MIN;
    return r;
}

std::vector<LoadSeg> load_segments(const Bytes& elf) {
    uint64_t phoff = u64_at(elf, 0x20);
    size_t phentsize = u16_at(elf, 0x36), phnum = u16_at(elf, 0x38);
    std::vector<LoadSeg> segs;
    for (size_t i = 0; i < phnum; i++) {
        unsigned __int128 pp = (unsigned __int128)phoff + (unsigned __int128)i * phentsize;
        if (pp > SIZE_MAX) continue;
        size_t p = (size_t)pp;
        if (p + 56 > elf.size() || u32_at(elf, p) != 1) continue;
        LoadSeg s{};
        s.phdr_off = p;
        s.flags = u32_at(elf, p + 4);
        s.foff = (int64_t)u64_at(elf, p + 8);
        s.vaddr = (int64_t)u64_at(elf, p + 16);
        s.orig_filesz = s.filesz = (int64_t)u64_at(elf, p + 32);
        s.memsz = (int64_t)u64_at(elf, p + 40);
        int64_t end = sat_add(s.vaddr, s.filesz);
        s.pad_end = s.filesz > 0 ? (sat_add(end, 0xfff) & ~(int64_t)0xfff) : end;
        segs.push_back(s);
    }
    // file offsets of non-ALLOC ELF structures (section header table, .shstrtab, ...) that trailing padding must not touch
    std::vector<int64_t> ceilings{(int64_t)elf.size()};
    int64_t shoff = (int64_t)u64_at(elf, 0x28);
    size_t shentsize = u16_at(elf, 0x3a), shnum = u16_at(elf, 0x3c);
    if (shoff > 0) {
        ceilings.push_back(shoff);
        if (shentsize >= 64 && shnum > 0) {
            for (size_t i = 0; i < shnum; i++) {
                unsigned __int128 pp = (unsigned __int128)(uint64_t)shoff + (unsigned __int128)i * shentsize;
                if (pp > SIZE_MAX) break;
                size_t p = (size_t)pp;
                if (p + 64 > elf.size()) break;
                uint32_t type = u32_at(elf, p + 4);
                uint64_t flags = u64_at(elf, p + 8);
                int64_t off = (int64_t)u64_at(elf, p + 24);
                if (type != 0 && type != 8 && (flags & 2) == 0 && off > 0) ceilings.push_back(off); // non-NULL, non-NOBITS, non-ALLOC
            }
        }
    }
    std::vector<std::pair<int64_t, int64_t>> others;
    for (auto& s : segs) others.emplace_back(s.vaddr, s.foff);
    for (auto& s : segs) {
        int64_t cur_end = sat_add(s.vaddr, s.filesz), cur_fend = sat_add(s.foff, s.filesz), cap = s.pad_end;
        for (auto [ov, of] : others) {
            if (ov > s.vaddr) cap = std::min(cap, ov);
            if (of > s.foff) cap = std::min(cap, sat_add(s.vaddr, of - s.foff));
        }
        for (int64_t fc : ceilings) if (fc >= cur_fend) cap = std::min(cap, sat_add(s.vaddr, fc - s.foff));
        s.pad_end = std::max(cap, cur_end);
    }
    return segs;
}

size_t apply(Bytes& elf, const std::vector<Mod>& mods, const Log& log) {
    if (elf.size() < 0x40 || std::memcmp(elf.data(), "\x7f" "ELF", 4) != 0) throw ModError("not an ELF file");
    auto segs = load_segments(elf);
    std::map<int64_t, std::string> written;
    for (auto& m : mods) {
        log("  " + m.file + (m.title.empty() ? "" : ": " + m.title));
        for (auto& rc : m.recs) {
            if (rc.data.empty()) continue;
            int64_t off = rc.off, n = (int64_t)rc.data.size(), end;
            LoadSeg* seg = nullptr;
            if (!__builtin_add_overflow(off, n, &end))
                for (auto& s : segs) if (s.vaddr <= off && end <= s.pad_end) { seg = &s; break; }
            if (!(off >= 0 && seg))
                throw ModError(std::format("{}: image offset 0x{} (+{} bytes) is outside the program's code and data in the file (offset_shift wrong, or the patch is for another program)",
                                           rc.where, hx(off), rc.data.size()));
            size_t fo = (size_t)(seg->foff + off - seg->vaddr);
            if (fo > elf.size() || rc.data.size() > elf.size() - fo) throw ModError("patch past the end of the file");
            Bytes old(elf.begin() + fo, elf.begin() + fo + rc.data.size());
            std::vector<std::string> over;
            for (int64_t o = off; o < off + n; o++) {
                auto it = written.find(o);
                if (it != written.end() && it->second != m.file) over.push_back(it->second);
            }
            std::sort(over.begin(), over.end());
            over.erase(std::unique(over.begin(), over.end()), over.end());
            std::copy(rc.data.begin(), rc.data.end(), elf.begin() + fo);
            int64_t needed = (off + n) - seg->vaddr;
            if (needed > seg->filesz) {
                int64_t aligned = (seg->flags & 1) ? std::min((needed + 3) & ~(int64_t)3, seg->pad_end - seg->vaddr) : needed;
                seg->filesz = std::max(seg->filesz, aligned);
                seg->memsz = std::max(seg->memsz, seg->filesz);
            }
            for (int64_t o = off; o < off + n; o++) written[o] = m.file;
            std::string ov;
            for (size_t i = 0; i < over.size(); i++) ov += (i ? ", " : "") + over[i];
            log(std::format("    0x{:08x}  {} -> {}{}{}", (uint64_t)off, short_hex(old), short_hex(rc.data), old == rc.data ? "  (unchanged)" : "",
                            over.empty() ? "" : "  (overrides " + ov + ")"));
        }
    }
    for (auto& s : segs) {
        if (s.filesz > s.orig_filesz) {
            size_t p = s.phdr_off;
            put_u64(elf, p + 32, (uint64_t)s.filesz);
            put_u64(elf, p + 40, (uint64_t)s.memsz);
            log(std::format("  segment 0x{:x} extended 0x{:x} -> 0x{:x} (+{} bytes in page padding)", (uint64_t)s.vaddr, (uint64_t)s.orig_filesz, (uint64_t)s.filesz, s.filesz - s.orig_filesz));
        }
    }
    return written.size();
}

} // namespace hl::pchtxt
