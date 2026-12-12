#include "py.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hl::py {

std::vector<char32_t> decode_utf8(const std::string& s) {
    std::vector<char32_t> out;
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        char32_t v = len == 1 ? c : len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
        bool ok = len && i + len <= n;
        for (int k = 1; ok && k < len; k++) {
            unsigned char d = (unsigned char)s[i + k];
            if ((d & 0xC0) != 0x80) ok = false;
            else v = (v << 6) | (d & 0x3F);
        }
        if (ok && ((len == 2 && v < 0x80) || (len == 3 && v < 0x800) || (len == 4 && (v < 0x10000 || v > 0x10FFFF)) || (v >= 0xD800 && v < 0xE000))) ok = false;
        if (!ok) { out.push_back(0xFFFD); i += 1; continue; }
        out.push_back(v);
        i += len;
    }
    return out;
}

void push_utf8(std::string& o, char32_t c) {
    if (c < 0x80) o += (char)c;
    else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    else { o += (char)(0xF0 | (c >> 18)); o += (char)(0x80 | ((c >> 12) & 0x3F)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
}

static std::string fmt(const char* f, unsigned v) {
    char b[16];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

std::string repr_str(const std::string& s) {
    bool has_sq = s.find('\'') != std::string::npos, has_dq = s.find('"') != std::string::npos;
    char32_t q = has_sq && !has_dq ? '"' : '\'';
    std::string out;
    out += (char)q;
    for (char32_t c : decode_utf8(s)) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c == q) { out += '\\'; out += (char)c; }
        else if (c < 0x20 || c == 0x7f || (c >= 0x80 && c < 0xa0) || c == 0xad) out += fmt("\\x%02x", c);
        else if (c == 0x2028 || c == 0x2029 || c == 0xfeff) out += fmt("\\u%04x", c);
        else push_utf8(out, c);
    }
    out += (char)q;
    return out;
}

std::string repr_bytes(const std::string& b) {
    bool has_sq = b.find('\'') != std::string::npos, has_dq = b.find('"') != std::string::npos;
    char q = has_sq && !has_dq ? '"' : '\'';
    std::string out = "b";
    out += q;
    for (unsigned char c : b) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c == (unsigned char)q) { out += '\\'; out += (char)c; }
        else if (c >= 0x20 && c <= 0x7e) out += (char)c;
        else out += fmt("\\x%02x", c);
    }
    out += q;
    return out;
}

std::string json_str(const std::string& s) {
    std::string out = "\"";
    for (char32_t c : decode_utf8(s)) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case 8: out += "\\b"; break;
        case 12: out += "\\f"; break;
        default:
            if (c < 0x20 || c > 0x7e) {
                if (c >= 0x10000) {
                    char32_t v = c - 0x10000;
                    out += fmt("\\u%04x", 0xD800 + (v >> 10));
                    out += fmt("\\u%04x", 0xDC00 + (v & 0x3FF));
                } else out += fmt("\\u%04x", c);
            } else out += (char)c;
        }
    }
    return out + "\"";
}

std::vector<std::string> splitlines(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    bool pending = false; // text since the last break
    auto cps = decode_utf8(s);
    for (size_t i = 0; i < cps.size(); i++) {
        char32_t c = cps[i];
        bool brk = c == '\n' || c == '\r' || c == 0xb || c == 0xc || c == 0x1c || c == 0x1d || c == 0x1e || c == 0x85 || c == 0x2028 || c == 0x2029;
        if (brk) {
            out.push_back(cur);
            cur.clear();
            pending = false;
            if (c == '\r' && i + 1 < cps.size() && cps[i + 1] == '\n') i++;
        } else { push_utf8(cur, c); pending = true; }
    }
    if (pending) out.push_back(cur);
    return out;
}

std::optional<__int128> int0(const std::string& str) {
    size_t a = 0, b = str.size();
    auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; };
    while (a < b && ws(str[a])) a++;
    while (b > a && ws(str[b - 1])) b--;
    std::string t = str.substr(a, b - a);
    bool neg = false;
    if (!t.empty() && t[0] == '-') { neg = true; t.erase(0, 1); }
    else if (!t.empty() && t[0] == '+') t.erase(0, 1);
    std::string lower = t;
    for (auto& c : lower) if (c >= 'A' && c <= 'Z') c += 32;
    int radix = 10;
    std::string digits = lower;
    auto strip = [&](const char* pfx, int r) {
        if (lower.rfind(pfx, 0) == 0) { radix = r; digits = lower.substr(2); if (!digits.empty() && digits[0] == '_') digits.erase(0, 1); return true; }
        return false;
    };
    if (!strip("0x", 16) && !strip("0o", 8) && !strip("0b", 2)) {
        if (lower.size() > 1 && lower[0] == '0' && std::any_of(lower.begin(), lower.end(), [](char c) { return c != '0' && c != '_'; })) return std::nullopt;
    }
    if (digits.empty() || digits.front() == '_' || digits.back() == '_' || digits.find("__") != std::string::npos) return std::nullopt;
    std::string clean;
    for (char c : digits) if (c != '_') clean += c;
    // Rust's from_str_radix, which the port copies: one more sign is accepted in front of the digits
    bool neg2 = false;
    size_t i = 0;
    if (!clean.empty() && (clean[0] == '-' || clean[0] == '+')) { neg2 = clean[0] == '-'; i = 1; }
    if (i >= clean.size()) return std::nullopt;
    const unsigned __int128 lim = (unsigned __int128)1 << 127;
    unsigned __int128 v = 0;
    for (; i < clean.size(); i++) {
        char c = clean[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : 99;
        if (d >= radix) return std::nullopt;
        if (v > (lim - 1 + (neg2 ? 1 : 0) - d) / radix) return std::nullopt; // would pass i128's range
        v = v * radix + d;
    }
    __int128 r = neg2 ? (__int128)(0 - v) : (__int128)v;
    return neg ? -r : r;
}

std::string fmt_g(double v, int p) {
    if (!std::isfinite(v)) return std::isnan(v) ? "nan" : v > 0 ? "inf" : "-inf";
    char buf[512];
    std::snprintf(buf, sizeof buf, "%.*g", std::max(p, 1), v);
    return buf;
}

} // namespace hl::py
