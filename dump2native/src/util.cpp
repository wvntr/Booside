#include "util.h"
#include <algorithm>
#include <charconv>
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
    // shortest round-trip digits (the closest of the shortest, as Rust's {:e} and Python's repr write them)
    char e[64];
    {
        auto r = std::to_chars(e, e + sizeof e - 1, v, std::chars_format::scientific);
        *r.ptr = 0;
        int digits = 0;
        for (char* c = e; c < r.ptr && *c != 'e'; c++) if (*c >= '0' && *c <= '9') digits++;
        if (digits >= 17) std::snprintf(e, sizeof e, "%.16e", v); // 17 digits: no shorter form, so the correctly rounded one
    }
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

Bytes sha256(const uint8_t* p, size_t n) {
    Sha256 s;
    s.update(p, n);
    return s.finish();
}

std::string sha256_file(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw Error(path.string() + ": cannot open");
    Sha256 s;
    std::vector<uint8_t> buf(1 << 20);
    while (f) {
        f.read(reinterpret_cast<char*>(buf.data()), (std::streamsize)buf.size());
        s.update(buf.data(), (size_t)f.gcount());
    }
    return hex(s.finish());
}

std::string path_utf8(const fs::path& p) {
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path utf8_path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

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

#include <atomic>
#include <exception>
#include <mutex>
namespace hl {
void parallel_for(size_t n, size_t threads, const std::function<void(size_t)>& job) {
    if (!threads) threads = std::max<size_t>(1, std::thread::hardware_concurrency());
    threads = std::min(threads, n);
    std::atomic<size_t> next{0};
    std::exception_ptr err;
    std::mutex mu;
    auto work = [&] {
        for (;;) {
            size_t i = next.fetch_add(1);
            if (i >= n) return;
            try { job(i); }
            catch (...) {
                std::lock_guard<std::mutex> g(mu);
                if (!err) err = std::current_exception();
                next = n; // nothing more is started
                return;
            }
        }
    };
    std::vector<std::thread> pool;
    for (size_t t = 1; t < threads; t++) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    if (err) std::rethrow_exception(err);
}
} // namespace hl
