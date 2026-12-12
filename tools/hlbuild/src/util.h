// Small helpers shared by the steps: little-endian reads, sign extension, number formatting in Python's spelling (the
// lifted C keeps the bytes the Python build wrote, so that no player's objects are compiled again).
#pragma once
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace hl {

using Bytes = std::vector<uint8_t>;
namespace fs = std::filesystem;

// every failure of a step: main prints "hlbuild: <what>" and exits 1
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

Bytes sha256(const uint8_t* p, size_t n);
std::string sha256_file(const fs::path& path); // throws Error when the file cannot be read

Bytes read_file(const fs::path& p);            // throws Error
void write_file(const fs::path& p, const Bytes& b);
bool write_if_changed(const fs::path& p, const Bytes& content); // keeps file times when nothing changed

} // namespace hl
