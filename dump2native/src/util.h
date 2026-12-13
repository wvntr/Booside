// Small helpers shared by the steps: little-endian reads, sign extension, number formatting in Python's spelling (the
// lifted C keeps the bytes the Python build wrote, so that no player's objects are compiled again).
#pragma once
#include <cstdint>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace hl {

using Bytes = std::vector<uint8_t>;
namespace fs = std::filesystem;

// every failure of a step: main prints "dump2native: <what>" and exits 1
struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

template <class T> T le_at(const Bytes& b, size_t o) {
    if (o > b.size() || sizeof(T) > b.size() - o) throw std::out_of_range("read past the end of the data");
    T v;
    std::memcpy(&v, b.data() + o, sizeof v); // little-endian hosts only (x86-64, AArch64)
    return v;
}
inline uint16_t u16_at(const Bytes& b, size_t o) { return le_at<uint16_t>(b, o); }
inline uint32_t u32_at(const Bytes& b, size_t o) { return le_at<uint32_t>(b, o); }
inline int32_t i32_at(const Bytes& b, size_t o) { return le_at<int32_t>(b, o); }
inline uint64_t u64_at(const Bytes& b, size_t o) { return le_at<uint64_t>(b, o); }
inline int64_t i64_at(const Bytes& b, size_t o) { return le_at<int64_t>(b, o); }
void put_u64(Bytes& b, size_t o, uint64_t v);

// the NUL-terminated string at o (latin-1, returned as UTF-8)
std::string cstr(const Bytes& b, size_t o);

inline uint32_t bits(uint32_t w, uint32_t hi, uint32_t lo) { return (w >> lo) & (uint32_t)((1ull << (hi - lo + 1)) - 1); }
inline int64_t sext(int64_t v, uint32_t n) { return (v & (int64_t(1) << (n - 1))) ? v - (int64_t(1) << n) : v; }

std::string hx(int64_t v);       // Python's "%x" of an int
std::string py_repr(double v);   // Python's repr() of a float
size_t default_jobs();           // half the logical CPUs, 1..24
std::string hex(const uint8_t* p, size_t n);
inline std::string hex(const Bytes& b) { return hex(b.data(), b.size()); }
std::string fmt_secs(double secs);  // "1m05s" or "4.2s"

// SHA-256 (FIPS 180-4), streaming
struct Sha256 {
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

Bytes sha256(const uint8_t* p, size_t n);
std::string sha256_file(const fs::path& path); // throws Error when the file cannot be read

// paths as UTF-8 text, whatever the system's narrow code page (std::filesystem::path::string() is lossy on Windows)
std::string path_utf8(const fs::path& p);
fs::path utf8_path(const std::string& s);

Bytes read_file(const fs::path& p);            // throws Error
void write_file(const fs::path& p, const Bytes& b);
bool write_if_changed(const fs::path& p, const Bytes& content); // keeps file times when nothing changed

} // namespace hl

namespace hl {
// n jobs on up to `threads` threads (0: all CPUs); the first exception stops the rest and is thrown here
void parallel_for(size_t n, size_t threads, const std::function<void(size_t)>& job);
} // namespace hl
