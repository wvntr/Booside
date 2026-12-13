// The instruction lifter: AArch64 -> C, one statement per instruction. Ported from ssbu-recomp's tools/lifter/recomp.py
// (GPL-3.0, through B2recomp), writing byte for byte the C it wrote; the tests pin that output.
//
// Every guest function becomes `void f_<addr>(Ctx *c)` working on a register context; guest memory is mapped at its
// real address, so guest pointers are host pointers.
#pragma once
#include "util.h"
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace hl::lifter {

// An nso2elf ELF image and the layout values the lifter needs.
struct Image {
    Bytes img;
    int64_t base = 0;
    size_t file_off = 0;
    int64_t text_size = 0;      // .text segment size (PT_LOAD[0] p_filesz), including any code-cave extension in trailing page padding
    int64_t orig_text_size = 0; // original .text size (.text sh_size) before any code-cave extension; equals text_size when unextended
    int64_t rela = 0, relasz = 0, jmprel = 0, pltrelsz = 0, symtab = 0, strtab = 0;
    std::unordered_map<int64_t, uint32_t> patches;  // instruction patches: address -> the word lifted instead of the binary's
    std::unordered_set<int64_t> fps_counters;       // the frame counters that move by the game time due (main's, as the patches: empty for a stand-in)
    bool game = false; // this main is the game the address tables of game.h are for (game::is_game): only then do its host overrides, patches and frame counters apply

    static Image main(Bytes img); // main.elf: BASE 0x7100000000, layout from the ELF
    uint32_t word(int64_t addr) const;
    uint32_t raw_word(int64_t addr) const; // the word in the file, without patches
    int64_t text_end() const { return base + text_size; }
    int64_t orig_text_end() const { return base + orig_text_size; }
    std::optional<size_t> read_only(int64_t addr, int64_t len) const; // the file offset of [addr, addr + len) when a read-only PT_LOAD holds all of it
    struct Sym { uint32_t name_off; uint8_t info; uint16_t shndx; uint64_t value; };
    Sym sym(int64_t i) const;  // dynamic symbol i
    std::string sym_name(uint32_t name_off) const;
    // Function entries: every BL target, every code address stored in data (relative relocations), code addresses
    // materialised by ADRP+ADD / ADR (not jump-table bases), exported FUNC symbols. (Env.compute_starts)
    std::vector<int64_t> compute_starts() const;
};

// .text size (the first PT_LOAD) and the DYNAMIC tags (first value of each tag).
std::pair<int64_t, std::unordered_map<int64_t, uint64_t>> layout(const Bytes& img);

// the (wmask, tmask) of a bitmask immediate, or none when the encoding is not one
std::optional<std::pair<uint64_t, uint64_t>> decode_bitmasks_opt(uint32_t n, uint32_t imms, uint32_t immr, uint32_t datasize);

// The next function start after entry, capped at text_end (Env.extent).
int64_t extent(const std::vector<int64_t>& starts, int64_t entry, int64_t text_end);

// PLT stubs: which imported symbol a stub calls (Env.plt_symbol / plt_entry).
class Plt {
public:
    std::optional<std::string> symbol(const Image& im, int64_t target);
    struct Entry { int64_t sym; uint16_t shndx; uint64_t value; };
    std::optional<Entry> entry(const Image& im, int64_t target); // when target is a PLT stub

private:
    std::unordered_map<int64_t, std::optional<std::string>> cache_;
    std::unordered_map<int64_t, int64_t> slot_;
    bool loaded_ = false;
    std::unordered_map<int64_t, std::string> syms_;
    std::unordered_map<int64_t, Entry> info_;
};

// How a lifted call or an out-of-function branch is written (Env.call): the main lifter and sdklift differ.
struct CallEnv {
    virtual ~CallEnv() = default;
    virtual std::string call(int64_t target) = 0;
};

struct Unimpl { std::string why; };

// Lifting context for one guest function (address range [entry, end)).
struct Fn {
    int64_t entry, end;
    bool has_br = false;
    // NZCV in the function's local `RcFlags fl` (the frame declares it from c->N..V; local_flags) instead of on Ctx:
    // written back before control leaves the function and read again after a call
    bool fl = false;

    Fn(int64_t e, int64_t z) : entry(e), end(z) {}
    // throws Unimpl
    std::string lift(CallEnv& env, uint32_t w, int64_t pc);

private:
    std::string f(const std::string& name) const;
    const char* carry() const;
    const char* out() const;
    const char* back() const;
    std::string jump(CallEnv& env, int64_t target);
    std::string dp_imm(uint32_t w, int64_t pc);
    std::string branch(CallEnv& env, uint32_t w, int64_t pc);
    struct Addr { std::string pre, addr, post; };
    Addr addr_mode(uint32_t w, uint32_t scale) const;
    std::string loadstore(uint32_t w, int64_t pc);
    std::string dp_reg(uint32_t w);
    std::string fpsimd(uint32_t w);
    std::string simd(uint32_t w);
};

// DUMP2NATIVE_NZCV_LOCAL=0: the flags stay on Ctx (c->N..V), as before
bool local_flags();

using OnUnimpl = std::function<std::optional<std::string>(uint32_t, const std::string&)>;
using Bad = std::vector<std::tuple<int64_t, uint32_t, std::string>>;
using Lines = std::vector<std::pair<int64_t, std::string>>;
// The statements of a specific sorted list of PCs (used for CFG-reachable code-cave functions).
std::pair<Lines, Bad> lift_pcs(const Image& im, CallEnv& env, Fn& f, const std::vector<int64_t>& pcs, const OnUnimpl& on_unimpl);
// The statements of [entry, end): (pc, statement) and the words that did not translate.
std::pair<Lines, Bad> lift_lines(const Image& im, CallEnv& env, Fn& f, const OnUnimpl& on_unimpl);
// For lift-words and the tests: the statement one word lifts to, with calls written as `f_<target>(c);`. -> (text, has_br)
std::pair<std::string, bool> lift_word(uint32_t w, int64_t pc, int64_t entry, int64_t end);

} // namespace hl::lifter
