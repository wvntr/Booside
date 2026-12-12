#include "nso.h"
#include <algorithm>
#include <format>
#include <map>

namespace hl {

// an LZ4 block of exactly `size` bytes (lz4_flex's safe decode: malformed or short data is an error)
static Bytes lz4_block(const uint8_t* in, size_t n, size_t size) {
    Bytes out;
    out.reserve(size);
    size_t i = 0;
    auto rd = [&]() -> unsigned { if (i >= n) throw Error("LZ4: input ends early"); return in[i++]; };
    while (i < n) {
        unsigned tok = rd();
        size_t lit = tok >> 4;
        if (lit == 15) { unsigned b; do { b = rd(); lit += b; } while (b == 255); }
        if (lit > n - i) throw Error("LZ4: literal past the end of the input");
        if (out.size() + lit > size) throw Error("LZ4: output larger than expected");
        out.insert(out.end(), in + i, in + i + lit);
        i += lit;
        if (i == n) break; // the last sequence has literals only
        size_t off = rd();
        off |= (size_t)rd() << 8;
        if (off == 0 || off > out.size()) throw Error("LZ4: bad match offset");
        size_t len = tok & 15;
        if (len == 15) { unsigned b; do { b = rd(); len += b; } while (b == 255); }
        len += 4;
        if (out.size() + len > size) throw Error("LZ4: output larger than expected");
        size_t from = out.size() - off;
        for (size_t k = 0; k < len; k++) out.push_back(out[from + k]); // may overlap: byte by byte
    }
    if (out.size() != size) throw Error("LZ4: output smaller than expected");
    return out;
}

namespace {
struct Elf {
    Bytes names{0};
    std::vector<Bytes> secs{Bytes(64, 0)};
    static void le(Bytes& s, uint64_t v, int n) { for (int i = 0; i < n; i++) s.push_back((uint8_t)(v >> (8 * i))); }
    void sec(const char* name, uint32_t typ, uint64_t fl, uint64_t addr, uint64_t off, uint64_t size, uint32_t link, uint32_t info, uint64_t align, uint64_t ent) {
        uint32_t ni = (uint32_t)names.size();
        for (const char* c = name; *c; c++) names.push_back((uint8_t)*c);
        names.push_back(0);
        Bytes s;
        le(s, ni, 4); le(s, typ, 4);
        for (uint64_t v : {fl, addr, off, size}) le(s, v, 8);
        le(s, link, 4); le(s, info, 4); le(s, align, 8); le(s, ent, 8);
        secs.push_back(std::move(s));
    }
};
} // namespace

Converted nso2elf(const Bytes& d) {
    if (d.size() < 0x100 || std::memcmp(d.data(), "NSO0", 4) != 0) throw Error("not an NSO file");
    Converted res;
    auto& report = res.report;
    uint32_t flags = u32_at(d, 12);
    std::vector<std::pair<size_t, Bytes>> segs;
    const size_t hdr[3][2] = {{0x10, 0x60}, {0x20, 0x64}, {0x30, 0x68}};
    for (int i = 0; i < 3; i++) {
        size_t ho = hdr[i][0], cso = hdr[i][1];
        size_t foff = u32_at(d, ho), moff = u32_at(d, ho + 4), size = u32_at(d, ho + 8), csz = u32_at(d, cso);
        if (foff > d.size() || csz > d.size() - foff) throw Error("NSO segment past the end of the file");
        Bytes raw;
        if (flags & (1u << i)) {
            try { raw = lz4_block(d.data() + foff, csz, size); }
            catch (const Error& e) { throw Error(std::format("segment {}: {}", i, e.what())); }
        } else raw.assign(d.begin() + foff, d.begin() + foff + csz);
        if (raw.size() != size) throw Error(std::format("segment {}: {} bytes, the header says {}", i, raw.size(), size));
        bool ok = sha256(raw.data(), raw.size()) == Bytes(d.begin() + 0xA0 + i * 0x20, d.begin() + 0xC0 + i * 0x20);
        res.hashes_ok &= ok;
        report.push_back(std::format("seg {} vaddr {:x} size {:x} sha256 {}", i, moff, size, ok ? "OK" : "MISMATCH"));
        segs.emplace_back(moff, std::move(raw));
    }
    size_t bss = u32_at(d, 0x3c);
    report.push_back("build id " + hex(d.data() + 0x40, 0x14));
    const auto& [tv, text] = segs[0];
    const auto& [rv, ro] = segs[1];
    const auto& [dv, data] = segs[2];
    Bytes mem(dv + data.size(), 0);
    for (auto& [v, r] : segs) std::copy(r.begin(), r.end(), mem.begin() + v);
    // MOD0 -> dynamic
    size_t m = u32_at(text, 4);
    if (m > mem.size() || mem.size() - m < 4 || std::memcmp(mem.data() + m, "MOD0", 4) != 0) throw Error("no MOD0 header");
    int64_t dyn_off = i32_at(mem, m + 4);
    int64_t bss_s = i32_at(mem, m + 8), bss_e = i32_at(mem, m + 12);
    size_t dynv = (size_t)((int64_t)m + dyn_off);
    std::map<int64_t, uint64_t> tags;
    size_t n = 0;
    for (;;) {
        int64_t t = (int64_t)u64_at(mem, dynv + n * 16);
        uint64_t v = u64_at(mem, dynv + n * 16 + 8);
        n++;
        if (t == 0) break;
        tags.emplace(t, v); // the first of a tag wins
    }
    size_t dynsz = n * 16;
    auto tag = [&](int64_t t) -> uint64_t {
        auto it = tags.find(t);
        if (it == tags.end()) throw Error(std::format("DYNAMIC has no tag {}", t));
        return it->second;
    };
    size_t symtab = tag(6), strtab = tag(5), strsz = tag(10);
    size_t nsym = tags.count(4) ? u32_at(mem, tags[4] + 4) : (strtab - symtab) / 24;
    report.push_back(std::format("dynamic {:x} dynsym {:x} ({} syms) dynstr {:x}", dynv, symtab, nsym, strtab));
    const size_t OFF = 0x1000;
    Elf e;
    auto o = [&](size_t v) { return (uint64_t)(OFF + v); };
    e.sec(".text", 1, 6, tv, o(tv), text.size(), 0, 0, 16, 0);
    if (!(rv <= symtab && symtab + nsym * 24 <= strtab)) throw Error("dynsym / dynstr not in the order nso2elf expects");
    e.sec(".rodata", 1, 2, rv, o(rv), symtab - rv, 0, 0, 16, 0);
    e.sec(".dynsym", 11, 2, symtab, o(symtab), nsym * 24, 4, 1, 8, 24);
    e.sec(".dynstr", 3, 2, strtab, o(strtab), strsz, 0, 0, 1, 0);
    size_t r1 = strtab + strsz;
    e.sec(".rodata.1", 1, 2, r1, o(r1), (uint64_t)(rv + ro.size()) - r1, 0, 0, 1, 0);
    e.sec(".data", 1, 3, dv, o(dv), dynv - dv, 0, 0, 16, 0);
    e.sec(".dynamic", 6, 3, dynv, o(dynv), dynsz, 4, 0, 8, 16);
    size_t d1 = dynv + dynsz;
    e.sec(".data.1", 1, 3, d1, o(d1), dv + data.size() - d1, 0, 0, 1, 0);
    e.sec(".bss", 8, 3, (uint64_t)bss_s, o(dv + data.size()), (uint64_t)(bss_e - bss_s), 0, 0, 16, 0);
    size_t shstr_i = e.secs.size();
    size_t shstr_off = OFF + mem.size();
    e.sec(".shstrtab", 3, 0, 0, shstr_off, 0, 0, 0, 1, 0);
    put_u64(e.secs.back(), 32, e.names.size());
    size_t shoff = (shstr_off + e.names.size() + 7) & ~(size_t)7;
    Bytes& out = res.elf;
    out.reserve(shoff + e.secs.size() * 64);
    auto put = [&](uint64_t v, int w) { Elf::le(out, v, w); };
    out.insert(out.end(), {(uint8_t)0x7f, (uint8_t)'E', (uint8_t)'L', (uint8_t)'F', (uint8_t)2, (uint8_t)1, (uint8_t)1});
    out.insert(out.end(), 9, 0);
    put(3, 2); put(183, 2); put(1, 4); put(0, 8); put(0x40, 8); put(shoff, 8); put(0, 4);
    for (uint64_t v : std::initializer_list<uint64_t>{0x40, 0x38, 4, 0x40, e.secs.size(), (uint64_t)shstr_i}) put(v, 2);
    auto phdr = [&](uint32_t t, uint32_t fl, size_t v, size_t fsz, size_t msz, uint64_t al) {
        put(t, 4); put(fl, 4);
        for (uint64_t x : {(uint64_t)(OFF + v), (uint64_t)v, (uint64_t)v, (uint64_t)fsz, (uint64_t)msz, al}) put(x, 8);
    };
    phdr(1, 5, tv, text.size(), text.size(), 0x1000);
    phdr(1, 4, rv, ro.size(), ro.size(), 0x1000);
    int64_t msz = std::max({(int64_t)data.size(), bss_e - (int64_t)dv, (int64_t)(data.size() + bss)});
    phdr(1, 6, dv, data.size(), (size_t)msz, 0x1000);
    phdr(2, 6, dynv, dynsz, dynsz, 8);
    out.resize(OFF, 0);
    out.insert(out.end(), mem.begin(), mem.end());
    out.insert(out.end(), e.names.begin(), e.names.end());
    out.resize(shoff, 0);
    for (auto& s : e.secs) out.insert(out.end(), s.begin(), s.end());
    return res;
}

} // namespace hl
