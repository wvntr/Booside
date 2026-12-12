// The developer's and CI's commands: check-freestanding, smoke, fake-nso, fps-census and lprof (freestanding_check.rs,
// smoke.rs, fake.rs, fps_census.rs and lprof.rs of the Rust tool).
#pragma once
#include "util.h"
#include <array>
#include <functional>
#include <optional>
#include <set>

namespace hl {

// `hlbuild check-freestanding`: the code compiled on the player's PC comes out the same with runtime/freestanding (no libc
// headers, as `compile` and `link` build it) as with the system's C library headers, byte for byte.
namespace freestanding {
std::vector<std::string> calls(const std::string& s);  // the f_<hex> functions `s` calls (the regex \b(f_[0-9a-f]+)\( )
bool parse_ok(const std::vector<std::string>& args);   // every option takes a value: a misspelled one would silently skip a check
int main(const std::vector<std::string>& args);        // args after the command
}

// `hlbuild smoke`: tables, lift, compile and link on the stand-in modules, then the program runs until it has mapped the stand-in main
namespace smoke {
struct Opts { std::optional<fs::path> prebuilt; std::vector<fs::path> libs; std::optional<std::string> wine; };
std::set<std::string> game_only(const std::string& shim);
Opts parse(const std::vector<std::string>& args); // throws Error with the usage
void main(const std::vector<std::string>& args);  // throws Error
}

// `hlbuild fake-nso`: stand-in modules with no game code (testdata/fake_main)
namespace fake {
struct Rng {
    uint64_t s;
    uint64_t next();
    size_t below(size_t n) { return (size_t)(next() % n); }
    size_t range(size_t lo, size_t hi) { return lo + below(hi - lo); }
    double unit() { return (double)(next() >> 11) / (double)(1ull << 53); }
};
std::string gen_c(size_t n, Rng& r);
// the NSO of an ELF whose PT_LOADs are text (at 0), rodata and data; also the three segment sizes. Throws Error.
std::pair<Bytes, std::array<size_t, 3>> elf2nso(const Bytes& elf);
struct Args { fs::path out; size_t n; uint64_t seed; std::vector<fs::path> extra; std::vector<std::string> ld; };
Args parse(const std::vector<std::string>& args); // throws Error
void main(const std::vector<std::string>& args);
}

// `hlbuild fps-census`: the frame-rate census report
namespace fpscensus {
std::vector<std::string> report(const std::string& at60, const std::string& above, const std::string& site_list, bool every); // throws Error
}

// `hlbuild lprof`: the report of an HL_LPROF sample file (runtime/lprof.c, Linux)
namespace lprof {
using Syms = std::vector<std::pair<uint64_t, std::string>>;
Syms elf_syms(const Bytes& d); // (address, name) of the symbols `nm -n --defined-only` lists as t, T, W or i, or of `nm -D`
Syms file_syms(const std::string& path);
std::vector<std::string> report(const std::string& text, size_t nthr, size_t nfn, const std::function<Syms(const std::string&)>& syms);
}

} // namespace hl
