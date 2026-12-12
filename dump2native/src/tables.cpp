#include "tables.h"
#include "layout.h"
#include "lifter.h"
#include "nso.h"
#include "nvn_procs.h"
#include "py.h"
#include "sdklift.h"
#include <algorithm>
#include <array>
#include <format>
#include <map>

namespace hl::tables {
using std::format;

namespace {

struct Elf {
    Bytes b;
    std::vector<std::array<uint64_t, 4>> loads; // PT_LOAD: (file offset, vaddr, file size, memory size)
    std::unordered_map<int64_t, uint64_t> tags;
};

Elf elf_layout(Bytes b) {
    size_t phoff = (size_t)u64_at(b, 0x20);
    size_t phentsize = u16_at(b, 0x36), phnum = u16_at(b, 0x38);
    Elf e;
    std::optional<size_t> dynv;
    for (size_t i = 0; i < phnum; i++) {
        size_t p = phoff + i * phentsize;
        uint32_t t = u32_at(b, p);
        uint64_t off = u64_at(b, p + 8), va = u64_at(b, p + 16), fsz = u64_at(b, p + 32), msz = u64_at(b, p + 40);
        if (t == 1) e.loads.push_back({off, va, fsz, msz});
        else if (t == 2) dynv = (size_t)off;
    }
    if (dynv) {
        size_t d = *dynv;
        for (;;) {
            int64_t tag = (int64_t)u64_at(b, d);
            if (tag == 0) break;
            e.tags.emplace(tag, u64_at(b, d + 8));
            d += 16;
        }
    }
    e.b = std::move(b);
    return e;
}

uint64_t page(uint64_t x) { return (x + 0xfff) & ~(uint64_t)0xfff; }

struct DynSym { std::string name; uint16_t shndx; uint64_t value; };

// .dynsym entries between DT_SYMTAB and DT_STRTAB
std::vector<DynSym> dynsyms(const Elf& e) {
    auto tag = [&](int64_t t) -> uint64_t {
        auto it = e.tags.find(t);
        if (it == e.tags.end()) throw Error(format("main.elf: DYNAMIC has no tag {}", t));
        return it->second;
    };
    size_t sym = (size_t)tag(6), strt = (size_t)tag(5);
    std::vector<DynSym> out;
    for (size_t i = 0; i < (strt - sym) / 24; i++) {
        size_t o = 0x1000 + sym + i * 24;
        size_t no = u32_at(e.b, o);
        uint16_t sh = u16_at(e.b, o + 6);
        uint64_t val = u64_at(e.b, o + 8);
        if (no != 0) out.push_back({cstr(e.b, 0x1000 + strt + no), sh, val});
    }
    return out;
}

// ---- nvn_devinfo: the switch over the pname in nvnDeviceGetInteger and its getter
const int64_t NVN_GETINT_ENTRY = 0x2bfe0c;
const int64_t NVN_GETINT = 0x2c0f30;
const uint32_t LDUR_W0 = 0xb85fc3a0; // ldur w0, [x29, #-4]

// (bl target, bias, bound, table, default target) of a B2-style switch
struct A64Switch { int64_t bl, bias, bound, table; std::optional<int64_t> dflt; };
using Mov = std::optional<std::pair<int64_t, uint32_t>>; // (imm, register)
// (bound, bias, table, base, preset w0) of an adr/ldrb jump table
struct BSwitch { int64_t bound, bias, table, base; Mov preset; };

std::optional<int64_t> bitmask32(uint32_t immr, uint32_t imms) {
    for (uint32_t size : {2u, 4u, 8u, 16u, 32u}) {
        if (size == 32 || (imms & ~(size - 1) & 0x3f) == (0x3f & ~(2 * size - 1))) {
            uint32_t ones = (imms & (size - 1)) + 1;
            if (ones == size) return std::nullopt;
            uint32_t r = immr & (size - 1);
            uint64_t pat = ((uint64_t)1 << ones) - 1;
            pat = ((pat >> r) | (pat << (size - r))) & (((uint64_t)1 << size) - 1);
            int64_t sum = 0;
            for (uint32_t k = 0; k < 32; k += size) sum += (int64_t)(pat << k);
            return sum;
        }
    }
    return std::nullopt;
}

// "mov wD, #imm" as movz or as orr wD, wzr, #bitmask: (imm, D)
Mov mov_imm(uint32_t w) {
    if ((w & 0xff800000) == 0x52800000) return std::make_pair((int64_t)(((w >> 5) & 0xffff)) << (16 * ((w >> 21) & 3)), w & 31);
    if ((w & 0xffc003e0) == 0x320003e0) {
        auto v = bitmask32((w >> 16) & 0x3f, (w >> 10) & 0x3f);
        if (v) return std::make_pair(*v, w & 31);
    }
    return std::nullopt;
}

int64_t adrp_page(int64_t va, uint32_t w) { return (va & ~(int64_t)0xfff) + (sext((int64_t)(((w >> 29) & 3) | (((w >> 5) & 0x7ffff) << 2)), 21) << 12); }

struct Sdk {
    const Bytes& d;
    int64_t text;

    uint32_t ins(int64_t va) const {
        int64_t o = 0x1000 + va;
        if (o < 0 || (size_t)o + 4 > d.size()) throw Error(format("nvn_devinfo: sdk 0x{:x} is outside the sdk", (uint64_t)va));
        return u32_at(d, (size_t)o);
    }

    A64Switch a64_switch(int64_t fn) const {
        int64_t bl = 0;
        std::optional<int64_t> bias, bound, pg, table, dflt;
        for (int64_t va = fn; va < fn + 0x80; va += 4) {
            uint32_t w = ins(va);
            if ((w >> 26) == 0x25) bl = va + 4 * sext((int64_t)(w & 0x3ffffff), 26);
            else if ((w & 0xffc00000) == 0x51000000) bias = (int64_t)((w >> 10) & 0xfff);
            else if ((w & 0xffc0001f) == 0x7100001f) bound = (int64_t)((w >> 10) & 0xfff);
            else if ((w & 0xff00001f) == 0x54000008) dflt = va + 4 * sext((int64_t)((w >> 5) & 0x7ffff), 19);
            else if ((w & 0x9f000000) == 0x90000000) pg = adrp_page(va, w);
            else if ((w & 0xffc00000) == 0x91000000 && pg && !table) table = *pg + (int64_t)((w >> 10) & 0xfff);
            else if ((w & 0xfffffc1f) == 0xd61f0000) {
                if (bound && table) return {bl, bias.value_or(0), *bound, *table, dflt};
                break;
            }
        }
        throw Error(format("nvn_devinfo: no switch at sdk 0x{:x}: not the sdk this port supports", (uint64_t)fn));
    }

    int64_t case_target(const A64Switch& sw, int64_t p) const {
        int64_t i = p - sw.bias;
        if (i < 0 || i > sw.bound) {
            if (!sw.dflt) throw Error("nvn_devinfo: switch without a default");
            return *sw.dflt;
        }
        return sw.table + (int64_t)(int32_t)ins(sw.table + 4 * i);
    }

    std::optional<BSwitch> b_switch(int64_t br) const {
        std::optional<int64_t> bias, bound, pg, table, base;
        Mov preset;
        for (int64_t va = br - 48; va < br; va += 4) {
            uint32_t w = ins(va);
            if ((w & 0xffc00000) == 0x51000000) bias = (int64_t)((w >> 10) & 0xfff);
            else if ((w & 0xffc0001f) == 0x7100001f) bound = (int64_t)((w >> 10) & 0xfff);
            else if ((w & 0x9f000000) == 0x90000000) pg = adrp_page(va, w);
            else if ((w & 0xffc00000) == 0x91000000 && pg) table = *pg + (int64_t)((w >> 10) & 0xfff);
            else if ((w & 0x9f000000) == 0x10000000) base = va + sext((int64_t)((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)), 21);
            else if (auto m = mov_imm(w)) preset = m;
        }
        bool ldrb = false;
        for (int64_t k = 4; k < 20; k += 4) ldrb |= (ins(br - k) & 0xffe0fc00) == 0x38606800;
        if (bound && table && base && ldrb) return BSwitch{*bound, bias.value_or(0), *table, *base, preset};
        return std::nullopt;
    }

    std::optional<int64_t> b_case(const BSwitch& sw, int64_t p) const {
        if (!(0 <= p - sw.bias && p - sw.bias <= sw.bound)) return std::nullopt;
        size_t o = (size_t)(0x1000 + sw.table + p - sw.bias);
        if (o >= d.size()) throw Error("nvn_devinfo: jump table outside the sdk");
        return sw.base + 4 * (int64_t)d[o];
    }

    std::optional<std::pair<BSwitch, std::vector<int64_t>>> find_b3_getint() const {
        for (int64_t br = 0; br < text; br += 4) {
            if ((ins(br) & 0xfffffc1f) != 0xd61f0000) continue;
            auto sw = b_switch(br);
            if (!sw) continue;
            if (sw->bound < 0x40) continue;
            bool all = true;
            const std::pair<int64_t, int64_t> want[] = {{4, 256}, {0xf, 32}, {0x24, 1 << 20}, {0x25, 4096}};
            for (auto [p, v] : want) {
                auto c = b_case(*sw, p);
                bool ok = false;
                if (c) { auto m = mov_imm(ins(*c)); ok = m && m->first == v; }
                if (!ok) { all = false; break; }
            }
            if (!all) continue;
            // the function's entry: the nearest BL target at or before the switch
            std::map<int64_t, std::vector<int64_t>> bls;
            for (int64_t va = 0; va < text; va += 4) {
                uint32_t w = ins(va);
                if ((w >> 26) == 0x25) bls[va + 4 * sext((int64_t)(w & 0x3ffffff), 26)].push_back(va);
            }
            std::optional<int64_t> fn;
            for (auto& [t, v] : bls) if (br - 0x100 < t && t <= br) fn = fn ? std::max(*fn, t) : t;
            if (!fn) throw Error("nvn_devinfo: the getter has no caller");
            return std::make_pair(*sw, bls[*fn]);
        }
        return std::nullopt;
    }

    // nnSdk 7.3.2: nvnDeviceGetInteger (from the proc table) calls a getter that is one switch: cmp w20, #bound / b.hi,
    // adrp + add table of 32-bit offsets, "mov w0, #preset", br. A case is fixed when it is the shared return (the
    // preset) or "mov w0, #imm" followed by the return or a branch to it.
    bool devinfo_732(std::vector<int64_t>& out) const {
        std::map<std::string, int64_t> procs;
        try { procs = nvn::procs(d); } catch (const Error&) { return false; }
        auto pe = procs.find("nvnDeviceGetInteger");
        if (pe == procs.end()) return false;
        int64_t entry = pe->second;
        std::optional<int64_t> getter;
        for (int64_t va = entry; va < entry + 0x30; va += 4) {
            uint32_t w = ins(va);
            if ((w >> 26) == 0x25) { getter = va + 4 * sext((int64_t)(w & 0x3ffffff), 26); break; }
        }
        if (!getter) return false;
        int64_t g = *getter;
        std::optional<int64_t> bound, pg, table, preset, br;
        for (int64_t va = g; va < g + 0x60; va += 4) {
            uint32_t w = ins(va);
            if ((w & 0xffc0001f) == 0x7100001f) bound = (int64_t)((w >> 10) & 0xfff);
            else if ((w & 0x9f000000) == 0x90000000) pg = adrp_page(va, w);
            else if ((w & 0xffc00000) == 0x91000000 && pg && !table && bound) table = *pg + (int64_t)((w >> 10) & 0xfff);
            else if (auto m = mov_imm(w); m && m->second == 0 && table) preset = m->first;
            else if ((w & 0xfffffc1f) == 0xd61f0000) { br = va; break; }
        }
        if (!bound || !table || !br) return false;
        // the shared return: the first "ldp x29, x30" after the br
        std::optional<int64_t> epilogue;
        for (int64_t va = *br + 4; va < *br + 0x20; va += 4) if ((ins(va) & 0xffc07fff) == 0xa9407bfd) { epilogue = va; break; }
        if (!epilogue) return false;
        auto to_epilogue = [&](int64_t va) {
            uint32_t w = ins(va);
            return va == *epilogue || ((w >> 26) == 5 && va + 4 * sext((int64_t)(w & 0x3ffffff), 26) == *epilogue);
        };
        // the case that answers "*out of the inner getter" (ldr w0, [sp, #imm]): the inner getter is the first call,
        // one more switch: sub w9, w8, #bias / cmp w9, #bound, table, "mov w8, #preset", br; a case is "mov w8, #imm"
        // and a branch to the shared store, or the shared store itself (the preset)
        struct Inner { int64_t bias, bound, table; std::optional<int64_t> preset; int64_t store; };
        std::optional<Inner> inner;
        for (int64_t va = g; va < *br; va += 4) {
            uint32_t w = ins(va);
            if ((w >> 26) != 0x25) continue;
            int64_t f = va + 4 * sext((int64_t)(w & 0x3ffffff), 26);
            int64_t ibias = 0;
            std::optional<int64_t> ibound, ipage, itable, ipreset, ibr;
            for (int64_t v2 = f; v2 < f + 0x40; v2 += 4) {
                uint32_t w2 = ins(v2);
                if ((w2 & 0xffc00000) == 0x51000000) ibias = (int64_t)((w2 >> 10) & 0xfff);
                else if ((w2 & 0xffc0001f) == 0x7100001f) ibound = (int64_t)((w2 >> 10) & 0xfff);
                else if ((w2 & 0x9f000000) == 0x90000000) ipage = adrp_page(v2, w2);
                else if ((w2 & 0xffc00000) == 0x91000000 && ipage && !itable) itable = *ipage + (int64_t)((w2 >> 10) & 0xfff);
                else if (auto m = mov_imm(w2); m && m->second == 8 && itable) ipreset = m->first;
                else if ((w2 & 0xfffffc1f) == 0xd61f0000) { ibr = v2; break; }
            }
            if (ibound && itable && ibr) {
                // the shared store: where the first case's unconditional branch goes
                uint32_t w3 = ins(*ibr + 8);
                if ((w3 >> 26) == 5) inner = Inner{ibias, *ibound, *itable, ipreset, *ibr + 8 + 4 * sext((int64_t)(w3 & 0x3ffffff), 26)};
            }
            break;
        }
        auto from_inner = [&](int64_t p) -> int64_t {
            if (!inner) return -1;
            if (p - inner->bias < 0 || p - inner->bias > inner->bound) return 0; // the inner getter's own default: it leaves the caller's zero
            int64_t t = inner->table + (int64_t)(int32_t)ins(inner->table + 4 * (p - inner->bias));
            if (t == inner->store) return inner->preset.value_or(-1);
            uint32_t next = ins(t + 4);
            auto m = mov_imm(ins(t));
            if (m && m->second == 8 && (t + 4 == inner->store || ((next >> 26) == 5 && t + 4 + 4 * sext((int64_t)(next & 0x3ffffff), 26) == inner->store))) return m->first;
            return -1;
        };
        for (int64_t p = 0; p <= *bound; p++) {
            int64_t t = *table + (int64_t)(int32_t)ins(*table + 4 * p);
            int64_t v;
            if (t == *epilogue) v = preset.value_or(-1);
            else if ((ins(t) & 0xffc003ff) == 0xb94003e0 && to_epilogue(t + 4)) v = from_inner(p);
            else {
                auto m = mov_imm(ins(t));
                if (m && m->second == 0 && to_epilogue(t + 4)) v = m->first;
                else v = -1;
            }
            out.push_back(v);
        }
        return true;
    }

    // nvnDeviceGetInteger's answer for every pname (-1 = from the live device), and the line the step prints
    std::pair<std::vector<int64_t>, std::optional<std::string>> devinfo() const {
        std::vector<int64_t> out;
        std::optional<std::string> note;
        uint32_t call = 0x94000000u | ((uint32_t)((NVN_GETINT - NVN_GETINT_ENTRY - 0x1c) / 4) & 0x3ffffff);
        A64Switch outer{0, 0, -1, 0, 0}, inner{0, 0, -1, 0, 0};
        if (ins(NVN_GETINT_ENTRY + 0x1c) == call) {
            outer = a64_switch(NVN_GETINT); // B2's sdk (SDK 3.6.0)
            inner = a64_switch(outer.bl);
        } else {
            auto b3 = find_b3_getint();
            if (devinfo_732(out)) note = "nvn_devinfo: nvnDeviceGetInteger's getter found through the proc table (nnSdk 7.3.2 shape)";
            else if (b3 && b3->second.size() == 1) {
                const BSwitch& getter = b3->first;
                int64_t caller = b3->second[0];
                auto find = [&](int64_t from, int64_t to, const std::function<bool(uint32_t)>& pred) -> int64_t {
                    for (int64_t va = from; va < to; va += 4) if (pred(ins(va))) return va;
                    throw Error("nvn_devinfo: nvnDeviceGetInteger's switch has an unexpected shape");
                };
                int64_t br = find(caller, caller + 0x80, [](uint32_t w) { return (w & 0xfffffc1f) == 0xd61f0000; });
                auto osw_o = b_switch(br);
                if (!osw_o) throw Error("nvn_devinfo: nvnDeviceGetInteger has no jump table");
                const BSwitch& osw = *osw_o;
                int64_t ret = find(br + 4, br + 0x40, [](uint32_t w) { return w == 0xd65f03c0; });
                int64_t epilogue = ret - 12; // the shared return: ldp, ldp, add sp, ret
                for (int64_t p = 0; p <= std::max(osw.bias + osw.bound, getter.bias + getter.bound); p++) {
                    auto t = b_case(osw, p);
                    uint32_t w = t ? ins(*t) : LDUR_W0; // past the bound: the getter's answer
                    Mov m = mov_imm(w);
                    int64_t v;
                    if (t && epilogue <= *t && *t <= ret) {
                        v = (osw.preset && osw.preset->second == 0 && *t == epilogue) ? osw.preset->first : -1;
                    } else if (m && m->second == 0) v = m->first;
                    else if (w == LDUR_W0) {
                        Mov gm;
                        if (auto g = b_case(getter, p)) gm = mov_imm(ins(*g));
                        if (gm && gm->second == 0 && getter.preset && getter.preset->second == 8) v = getter.preset->first; // the getter's shared tail: "*out = w8", w8 preset
                        else if (gm && gm->second == 8) v = gm->first;
                        else v = 0;
                    } else v = -1;
                    out.push_back(v);
                }
                note = format("nvn_devinfo: getter switch and nvnDeviceGetInteger (caller sdk 0x{:x}) found by their constants", (uint64_t)caller);
            } else note = "nvn_devinfo: nvnDeviceGetInteger not found in this sdk: no fixed answers taken";
        }
        for (int64_t p = 0; p <= inner.bias + inner.bound; p++) {
            int64_t t = case_target(outer, p);
            uint32_t w = ins(t);
            int64_t v;
            auto m = mov_imm(w);
            if (m && m->second == 0) v = m->first;
            else if ((w & 0xffc003ff) == 0xb94003e0) {
                // ldr w0, [sp, #..]: what the getter stored (0 = not answered)
                int64_t i = p - inner.bias;
                if (i < 0 || i > inner.bound) v = 0;
                else {
                    uint32_t w2 = ins(case_target(inner, p));
                    auto m2 = mov_imm(w2);
                    if (m2) v = m2->first;
                    else if (w2 == 0xd65f03c0) v = 0;
                    else v = -1;
                }
            } else v = -1;
            out.push_back(v);
        }
        return {out, note};
    }
};

std::string join(const std::vector<std::string>& v, const std::string& sep) {
    std::string o;
    for (size_t i = 0; i < v.size(); i++) o += (i ? sep : "") + v[i];
    return o;
}

} // namespace

Bytes install_header(const fs::path& root) {
    fs::path p = layout::game(root) / "lifter" / "sdklift_install.txt";
    Bytes b;
    try { b = read_file(p); } catch (const Error& e) { throw Error(std::string("sdklift_install.txt: ") + e.what()); }
    std::vector<std::string> install;
    for (auto& l : py::splitlines(py::lossy_utf8(b))) {
        if (py::trim(l).empty() || l[0] == '#') continue;
        install.push_back(py::trim(l));
    }
    std::string f =
        "/* generated by runtime/gen/make_gen.py from lifter/sdklift_install.txt: imports whose host handler is replaced by\n"
        " * the lifted SDK code (installed by nnsdk2.c) */\nstatic const char *const sdk_install_names[] = {\n";
    for (auto& n : install) f += format("    \"{}\",\n", n);
    if (install.empty()) f += "    \"\",\n";
    f += "};\n";
    return Bytes(f.begin(), f.end());
}

void run(const fs::path& root, const Log& log) {
    fs::path gen = layout::gen(root);
    fs::path exefs = layout::targets(root) / "exefs";
    auto rd = [](const fs::path& p) { try { return read_file(p); } catch (const Error& e) { throw Error(path_utf8(p) + ": " + e.what()); } };
    auto wr = [&](const std::string& name, const Bytes& s) { try { write_file(gen / utf8_path(name), s); } catch (const Error& e) { throw Error(name + ": " + e.what()); } };
    auto wrs = [&](const std::string& name, const std::string& s) { wr(name, Bytes(s.begin(), s.end())); };
    // a release (git archive) or a fresh checkout has no runtime/gen/: nothing in it is tracked
    std::error_code ec;
    fs::create_directories(gen, ec);
    if (ec) throw Error(path_utf8(gen) + ": " + ec.message());
    // sdk.elf beside main.elf, where sdklift_rt.c looks for it at run time
    fs::path sdk_elf = exefs / "sdk.elf";
    Converted c = nso2elf(rd(exefs / "sdk"));
    for (auto& l : c.report) log(l);
    write_file(sdk_elf, c.elf);
    log(format("wrote {} {}", path_utf8(sdk_elf), c.elf.size()));

    Elf m = elf_layout(rd(exefs / "main.elf"));
    Elf s = elf_layout(c.elf);
    auto mt = [&](int64_t t) -> uint64_t {
        auto it = m.tags.find(t);
        if (it == m.tags.end()) throw Error(format("main.elf: DYNAMIC has no tag {}", t));
        return it->second;
    };
    auto max_of = [](const Elf& e, auto f) { uint64_t r = 0; for (auto& l : e.loads) r = std::max<uint64_t>(r, f(l)); return r; };
    std::vector<std::pair<std::string, uint64_t>> layout_;
    layout_.push_back({"FILE_IMAGE", max_of(m, [](auto& l) { return l[0] + l[2]; }) - 0x1000});
    layout_.push_back({"IMAGE_SIZE", page(max_of(m, [](auto& l) { return l[1] + l[3]; }))});
    layout_.push_back({"GUEST_RO_END", max_of(m, [](auto& l) { return l[1]; })});
    layout_.push_back({"RELA", mt(7)});
    layout_.push_back({"RELASZ", mt(8)});
    layout_.push_back({"JMPREL", mt(23)});
    layout_.push_back({"PLTRELSZ", mt(2)});
    layout_.push_back({"MAIN_SYMTAB", mt(6)});
    layout_.push_back({"MAIN_STRTAB", mt(5)});
    layout_.push_back({"INIT_ARRAY_OFF", mt(25)});
    layout_.push_back({"INIT_ARRAY_SIZE", mt(27)});
    layout_.push_back({"DT_INIT_OFF", mt(12)});
    layout_.push_back({"SDK_IMAGE_SPAN", page(max_of(s, [](auto& l) { return l[1] + l[3]; }))});
    auto msyms = dynsyms(m);
    std::unordered_map<std::string, uint64_t> exports;
    for (auto& x : msyms) if (x.shndx != 0) exports[x.name] = x.value;
    const std::pair<const char*, const char*> exp_names[] = {{"NNINIT_STARTUP_OFF", "nninitStartup"}, {"NN_MAIN_OFF", "nnMain"}, {"GAME_ALIGNED_ALLOC_OFF", "aligned_alloc"},
                                                              {"GAME_FREE_OFF", "free"}, {"GAME_OPDELETE_OFF", "_ZdlPv"}};
    for (auto& [macro_, name] : exp_names) {
        auto it = exports.find(name);
        if (it == exports.end()) throw Error(format("main.elf exports no {}", name));
        layout_.push_back({macro_, it->second});
    }
    std::string h =
        "/* generated by runtime/gen/make_gen.py from targets/exefs/main.elf and sdk.elf -- do not edit.\n"
        " * [Recomps#1] replaces the SSBU 13.0.4 constants hostrt.c and boot.c had hard-coded. */\n"
        "#ifndef IMAGE_LAYOUT_H\n#define IMAGE_LAYOUT_H\n";
    for (auto& [k, v] : layout_) h += format("#define {:<16} 0x{:x}ULL\n", k, v);
    h += "#endif\n";
    wrs("image_layout.h", h);
    {
        std::vector<std::string> parts;
        for (auto& [k, v] : layout_) parts.push_back(format("{}=0x{:x}", k, v));
        log("image_layout.h: " + join(parts, ", "));
    }

    // imports_all.txt: undefined dynsym of main.elf
    std::vector<std::string> imports;
    for (auto& x : msyms) if (x.shndx == 0) imports.push_back(x.name);
    wrs("imports_all.txt", join(imports, "\n") + "\n");

    // sdkdata.c: values of the nn::util / nn::hid data symbols main imports from the sdk
    const Bytes& d = s.b;
    size_t shoff = (size_t)u64_at(d, 0x28);
    size_t shnum = u16_at(d, 0x3c), shstrndx = u16_at(d, 0x3e);
    auto sh = [&](size_t i) { return std::array<size_t, 3>{u32_at(d, shoff + i * 64), (size_t)u64_at(d, shoff + i * 64 + 24), (size_t)u64_at(d, shoff + i * 64 + 32)}; };
    size_t shstr = sh(shstrndx)[1];
    std::unordered_map<std::string, std::pair<size_t, size_t>> by_name;
    for (size_t i = 0; i < shnum; i++) by_name[cstr(d, shstr + sh(i)[0])] = {sh(i)[1], sh(i)[2]};
    if (!by_name.count(".dynsym") || !by_name.count(".dynstr")) throw Error("sdk.elf: no .dynsym or .dynstr section");
    auto [sym_off, sym_size] = by_name[".dynsym"];
    size_t str_off = by_name[".dynstr"].first;
    std::unordered_map<std::string, std::pair<size_t, size_t>> syms;
    for (size_t i = 0; i < sym_size / 24; i++) {
        size_t o = sym_off + i * 24;
        std::string name = cstr(d, str_off + u32_at(d, o));
        if (u16_at(d, o + 6) != 0 && (d.at(o + 4) & 0xf) == 1) syms[name] = {(size_t)u64_at(d, o + 8), (size_t)u64_at(d, o + 16)};
    }
    struct Found { std::string name; size_t off, len; };
    std::vector<Found> found;
    for (auto& n : imports) {
        // all of nn::hid's data: VibrationNode::DefaultVibrationSampleInterval left at 0 made the game's 5 ms vibration timer a one-shot (no rumble)
        if (n.rfind("_ZN2nn4util", 0) != 0 && n.rfind("_ZN2nn3hid", 0) != 0) continue;
        auto it = syms.find(n);
        if (it == syms.end() || !(0 < it->second.second && it->second.second <= (1u << 20))) continue;
        found.push_back({n, 0x1000 + it->second.first, it->second.second});
    }
    std::string f = "/* generated by runtime/gen/make_gen.py from our sdk module -- do not edit */\n#include \"hostrt.h\"\n\n";
    for (size_t k = 0; k < found.size(); k++) {
        std::vector<std::string> bytes;
        for (size_t i = 0; i < found[k].len; i++) bytes.push_back(std::to_string((unsigned)d.at(found[k].off + i)));
        f += format("static const unsigned char d{}[] = {{{}}};\n", k, join(bytes, ","));
    }
    f += "\nconst SdkData sdk_data[] = {\n";
    for (size_t k = 0; k < found.size(); k++) f += format("  {{ \"{}\", d{}, {} }},\n", found[k].name, k, found[k].len);
    if (found.empty()) f += "  { 0, 0, 0 },\n";
    f += format("}};\nconst int sdk_data_count = {};\n", found.size());
    wrs("sdkdata.c", f);
    log(format("sdkdata.c: {} data symbols from our sdk", found.size()));

    // nvn_devinfo.h: nvnDeviceGetInteger's fixed answers, read from the sdk's own NVN code
    Sdk sdk{d, s.loads.empty() ? 0 : (int64_t)s.loads[0][2]};
    auto [devinfo0, note] = sdk.devinfo();
    if (note) log(*note);
    std::vector<int64_t> devinfo = devinfo0.empty() ? std::vector<int64_t>{-1} : devinfo0;
    std::string g =
        "/* generated by runtime/gen/make_gen.py from YOUR sdk (targets/exefs/sdk.elf) -- do not edit, never publish.\n"
        " * nvnDeviceGetInteger's fixed answers in the sdk's own NVN code, by pname; -1 = the sdk answers from the live\n"
        " * device state (runtime/nvn_stub.c then has the value). */\n";
    g += format("#define NVN_DEVINFO_SDK_COUNT {}\nstatic const int nvn_devinfo_sdk[NVN_DEVINFO_SDK_COUNT] = {{\n", devinfo.size());
    for (size_t i = 0; i < devinfo.size(); i += 8) {
        std::vector<std::string> row;
        for (size_t k = i; k < std::min(devinfo.size(), i + 8); k++) row.push_back(format("{},", devinfo[k]));
        g += "    " + join(row, " ") + "\n";
    }
    g += "};\n";
    wrs("nvn_devinfo.h", g);
    log(format("nvn_devinfo.h: {} of {} nvnDeviceGetInteger answers are fixed numbers in our sdk", std::count_if(devinfo.begin(), devinfo.end(), [](int64_t v) { return v >= 0; }), devinfo.size()));

    // the dump-independent vectors (quad, eh, sdktest, audit lists)
    fs::path st = root / "runtime" / "gen_static";
    for (const char* n : STATIC_FILES) wr(n, rd(st / n));
    // sdklift_install.h, then the SDK lift
    wr("sdklift_install.h", install_header(root));
    sdklift::gen(sdk_elf, layout::game(root) / "lifter" / "sdklift_roots.txt", gen, log);
    log(format("generated inputs written to {}", path_utf8(gen)));
}

} // namespace hl::tables
