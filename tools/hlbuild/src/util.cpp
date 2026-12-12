#include "util.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <thread>

namespace hl {

void put_u64(Bytes& b, size_t o, uint64_t v) {
    if (o > b.size() || 8 > b.size() - o) throw std::out_of_range("write past the end of the data");
    std::memcpy(b.data() + o, &v, 8);
}

std::string cstr(const Bytes& b, size_t o) {
    if (o > b.size()) throw std::out_of_range("string past the end of the data");
    std::string s;
    for (size_t i = o; i < b.size() && b[i]; i++) {
        unsigned c = b[i];
        if (c < 0x80) s += (char)c;
        else { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 0x3F)); }
    }
    return s;
}

std::string hx(int64_t v) {
    char buf[32];
    uint64_t m = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    std::snprintf(buf, sizeof buf, "%llx", (unsigned long long)m);
    return v < 0 ? std::string("-") + buf : std::string(buf);
}

std::string py_repr(double v) {
    if (std::isnan(v)) return "nan";
    if (std::isinf(v)) return v > 0 ? "inf" : "-inf";
    if (v == 0.0) return std::signbit(v) ? "-0.0" : "0.0";
    // shortest round-trip digits: the smallest precision that reads back as v
    char e[64];
    int prec = 0;
    for (; prec < 17; prec++) {
        std::snprintf(e, sizeof e, "%.*e", prec, v);
        if (std::strtod(e, nullptr) == v) break;
    }
    if (prec >= 16) std::snprintf(e, sizeof e, "%.16e", v); // 17 digits: the correctly rounded one, as Python writes it
    std::string s(e);
    auto p = s.find('e');
    std::string mant = s.substr(0, p);
    int exp = std::atoi(s.c_str() + p + 1);
    bool neg = mant[0] == '-';
    std::string digits;
    for (char c : mant) if (c >= '0' && c <= '9') digits += c;
    const char* sign = neg ? "-" : "";
    int n = (int)digits.size();
    if (exp >= -4 && exp < 16) {
        std::string r;
        if (exp >= 0) {
            if (n > exp + 1) r = digits.substr(0, exp + 1) + "." + digits.substr(exp + 1);
            else r = digits + std::string(exp + 1 - n, '0') + ".0";
        } else r = "0." + std::string(-exp - 1, '0') + digits;
        return sign + r;
    }
    std::string m = n > 1 ? digits.substr(0, 1) + "." + digits.substr(1) : digits;
    char tail[16];
    std::snprintf(tail, sizeof tail, "e%c%02d", exp < 0 ? '-' : '+', std::abs(exp));
    return sign + m + tail;
}

size_t default_jobs() {
    size_t n = std::thread::hardware_concurrency();
    if (!n) n = 8;
    return std::clamp<size_t>(n / 2, 1, 24);
}

std::string hex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; i++) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}

std::string fmt_secs(double secs) {
    char buf[48];
    if (secs >= 60.0) {
        uint64_t s = (uint64_t)secs;
        std::snprintf(buf, sizeof buf, "%llum%02llus", (unsigned long long)(s / 60), (unsigned long long)(s % 60));
    } else std::snprintf(buf, sizeof buf, "%.1fs", secs);
    return buf;
}

// ---- SHA-256 (FIPS 180-4)
namespace {
struct Sha {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t buf[64];
    size_t fill = 0;
    uint64_t total = 0;
    static uint32_t rr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void block(const uint8_t* p) {
        static const uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
            0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
            0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
            0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
            0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rr(w[i - 15], 7) ^ rr(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rr(w[i - 2], 17) ^ rr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = hh + (rr(e, 6) ^ rr(e, 11) ^ rr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
            uint32_t t2 = (rr(a, 2) ^ rr(a, 13) ^ rr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void update(const uint8_t* p, size_t n) {
        total += n;
        while (n) {
            size_t k = std::min(n, 64 - fill);
            std::memcpy(buf + fill, p, k);
            fill += k; p += k; n -= k;
            if (fill == 64) { block(buf); fill = 0; }
        }
    }
    Bytes finish() {
        uint64_t bitlen = total * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t z = 0;
        while (fill != 56) update(&z, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bitlen >> (56 - 8 * i));
        update(len, 8);
        Bytes out(32);
        for (int i = 0; i < 8; i++) for (int j = 0; j < 4; j++) out[i * 4 + j] = (uint8_t)(h[i] >> (24 - 8 * j));
        return out;
    }
};
} // namespace

Bytes sha256(const uint8_t* p, size_t n) {
    Sha s;
    s.update(p, n);
    return s.finish();
}

std::string sha256_file(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw Error(path.string() + ": cannot open");
    Sha s;
    std::vector<uint8_t> buf(1 << 20);
    while (f) {
        f.read(reinterpret_cast<char*>(buf.data()), (std::streamsize)buf.size());
        s.update(buf.data(), (size_t)f.gcount());
    }
    return hex(s.finish());
}

Bytes read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) throw Error(p.string() + ": cannot open");
    auto n = f.tellg();
    Bytes b((size_t)n);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(b.data()), n);
    if (!f && n) throw Error(p.string() + ": read failed");
    return b;
}

void write_file(const fs::path& p, const Bytes& b) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(b.data()), (std::streamsize)b.size());
    if (!f) throw Error(p.string() + ": write failed");
}

bool write_if_changed(const fs::path& p, const Bytes& content) {
    std::error_code ec;
    if (fs::is_regular_file(p, ec)) {
        try { if (read_file(p) == content) return false; } catch (const Error&) {}
    }
    write_file(p, content);
    return true;
}

} // namespace hl
