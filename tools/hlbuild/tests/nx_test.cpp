// ports of the Rust unit tests of nx.rs, with its synthetic NCA3 / PFS0 / BKTR builders, and the AES test vectors
#include "aes.h"
#include "nx.h"
#include "test.h"
#include <algorithm>
#include <array>
#include <format>
#include <fstream>

using namespace hl;
using Exs = std::vector<std::pair<uint64_t, uint32_t>>;

namespace {

Bytes bs(const std::string& s) { return Bytes(s.begin(), s.end()); }
void put(Bytes& b, uint64_t v, int n) { for (int i = 0; i < n; i++) b.push_back((uint8_t)(v >> (8 * i))); }
void set(Bytes& b, size_t o, uint64_t v, int n) { for (int i = 0; i < n; i++) b[o + i] = (uint8_t)(v >> (8 * i)); }
void cat(Bytes& a, const Bytes& b) { a.insert(a.end(), b.begin(), b.end()); }
uint64_t rd64(const Bytes& b, size_t o) { return u64_at(b, o); }
uint32_t rd32(const Bytes& b, size_t o) { return u32_at(b, o); }
std::string str(const Bytes& b) { return std::string(b.begin(), b.end()); }

struct Mem : nx::Storage {
    Bytes d;
    explicit Mem(Bytes b) : d(std::move(b)) {}
    void read(uint64_t off, uint8_t* buf, size_t n) const override {
        if (off + n > d.size()) throw Error("past the end");
        std::memcpy(buf, d.data() + off, n);
    }
};

// ---- the definitions the decryptors are checked against
void xts_encrypt(const uint8_t* key, Bytes& data, size_t sector_size) {
    Aes128 k1(key), k2(key + 16);
    for (size_t s = 0, n = 0; s < data.size(); s += sector_size, n++) {
        uint8_t t[16] = {};
        for (int i = 0; i < 8; i++) t[15 - i] = (uint8_t)((uint64_t)n >> (8 * i));
        k2.encrypt_block(t);
        size_t len = std::min(sector_size, data.size() - s);
        for (size_t o = 0; o + 16 <= len; o += 16) {
            uint8_t* b = data.data() + s + o;
            for (int i = 0; i < 16; i++) b[i] ^= t[i];
            k1.encrypt_block(b);
            for (int i = 0; i < 16; i++) b[i] ^= t[i];
            uint8_t carry = t[15] >> 7;
            for (int j = 15; j >= 1; j--) t[j] = (uint8_t)((t[j] << 1) | (t[j - 1] >> 7));
            t[0] = (uint8_t)((t[0] << 1) ^ (carry ? 0x87 : 0));
        }
    }
}

void ecb_encrypt(const uint8_t* key, uint8_t* data, size_t n) {
    Aes128 c(key);
    for (size_t i = 0; i + 16 <= n; i += 16) c.encrypt_block(data + i);
}

void ctr_xor(const uint8_t* key, uint64_t nca_off, const uint8_t* iv, const Exs& ex, Bytes& data) {
    Aes128 cipher(key);
    size_t i = 0;
    for (size_t idx = 0; idx * 16 < data.size(); idx++) {
        uint64_t at = idx * 16;
        while (i < ex.size() && ex[i].first <= at) i++;
        uint8_t b[16] = {};
        std::memcpy(b, iv, 8);
        if (i > 0) for (int j = 0; j < 4; j++) b[4 + j] = (uint8_t)(ex[i - 1].second >> (24 - 8 * j));
        uint64_t blk = (nca_off + at) >> 4;
        for (int j = 0; j < 8; j++) b[8 + j] = (uint8_t)(blk >> (56 - 8 * j));
        cipher.encrypt_block(b);
        for (size_t k = 0; k < 16 && idx * 16 + k < data.size(); k++) data[idx * 16 + k] ^= b[k];
    }
}

using Files = std::vector<std::pair<std::string, Bytes>>;

Bytes build_pfs0(const Files& entries) {
    Bytes strtab;
    std::vector<uint32_t> name_offs;
    for (auto& [name, d] : entries) {
        name_offs.push_back((uint32_t)strtab.size());
        cat(strtab, bs(name));
        strtab.push_back(0);
    }
    while (strtab.size() % 16) strtab.push_back(0);
    Bytes out = bs("PFS0");
    put(out, entries.size(), 4); put(out, strtab.size(), 4); put(out, 0, 4);
    uint64_t off = 0;
    for (size_t i = 0; i < entries.size(); i++) {
        put(out, off, 8); put(out, entries[i].second.size(), 8); put(out, name_offs[i], 4); put(out, 0, 4);
        off += entries[i].second.size();
    }
    cat(out, strtab);
    for (auto& e : entries) cat(out, e.second);
    return out;
}

Bytes build_romfs(const Files& files) {
    Bytes dirs;
    for (uint32_t w : {0u, UINT32_MAX, UINT32_MAX, files.empty() ? UINT32_MAX : 0u, 0u}) put(dirs, w, 4);
    put(dirs, 0, 4); // root name len = 0
    Bytes ftab, data;
    std::vector<uint32_t> f_offsets;
    uint32_t cur = 0;
    for (auto& f : files) { f_offsets.push_back(cur); cur += (uint32_t)(0x20 + ((f.first.size() + 3) & ~(size_t)3)); }
    for (size_t idx = 0; idx < files.size(); idx++) {
        auto& [name, body] = files[idx];
        uint32_t sibling = idx + 1 < f_offsets.size() ? f_offsets[idx + 1] : UINT32_MAX;
        put(ftab, 0, 4); put(ftab, sibling, 4); put(ftab, data.size(), 8); put(ftab, body.size(), 8); put(ftab, 0, 4); put(ftab, name.size(), 4);
        cat(ftab, bs(name));
        while (ftab.size() % 4) ftab.push_back(0);
        cat(data, body);
    }
    uint64_t d_at = 0x50, f_at = d_at + dirs.size(), data_at = f_at + ftab.size();
    Bytes img;
    for (uint64_t v : {(uint64_t)0x50, (uint64_t)0, (uint64_t)0, d_at, (uint64_t)dirs.size(), (uint64_t)0, (uint64_t)0, f_at, (uint64_t)ftab.size(), data_at}) put(img, v, 8);
    cat(img, dirs); cat(img, ftab); cat(img, data);
    return img;
}

Bytes build_bktr_table(const std::vector<Bytes>& entries, uint64_t total) {
    Bytes t(0x8000, 0);
    set(t, 4, 1, 4); // 1 bucket
    set(t, 8, total, 8);
    set(t, 0x4000 + 4, entries.size(), 4);
    size_t pos = 0x4000 + 0x10;
    for (auto& e : entries) { std::copy(e.begin(), e.end(), t.begin() + pos); pos += e.size(); }
    return t;
}

struct Bktr { Bytes rel_hdr, sub_hdr; uint32_t sub_ctr; };
struct Sec { uint8_t fs_type, crypt; Bytes raw; std::optional<Bktr> bktr; };
using Key32 = std::array<uint8_t, 32>;
using Key16 = std::array<uint8_t, 16>;

Bytes build_nca(const Key32& header_key, const Key16& kak, const Key16& sec_key, uint8_t content_type, uint64_t title_id, uint32_t sdk_ver,
                const std::vector<Sec>& sections, size_t pad_size) {
    Bytes hdr(0xC00, 0);
    std::memcpy(&hdr[0x200], "NCA3", 4);
    hdr[0x205] = content_type;
    hdr[0x206] = 1; // rev 0
    set(hdr, 0x210, title_id, 8);
    set(hdr, 0x21C, sdk_ver, 4);
    uint8_t key_area[0x40] = {};
    std::memcpy(key_area + 0x20, sec_key.data(), 16);
    ecb_encrypt(kak.data(), key_area, 0x40);
    std::memcpy(&hdr[0x300], key_area, 0x40);
    Bytes body;
    uint32_t cur_media = 0xC00u / 0x200;
    for (size_t idx = 0; idx < sections.size(); idx++) {
        const Sec& s = sections[idx];
        Bytes sec = s.raw;
        size_t aligned = (sec.size() + 0x1FF) & ~(size_t)0x1FF;
        sec.resize(std::max<size_t>(aligned, 0x200), 0);
        uint32_t start_media = cur_media, end_media = start_media + (uint32_t)(sec.size() / 0x200);
        cur_media = end_media;
        set(hdr, 0x240 + idx * 0x10, start_media, 4);
        set(hdr, 0x244 + idx * 0x10, end_media, 4);
        size_t sh = 0x400 + idx * 0x200;
        hdr[sh + 2] = s.fs_type;
        hdr[sh + 4] = s.crypt;
        if (s.fs_type == 0) std::memcpy(&hdr[sh + 8], "IVFC", 4); // romfs_level = 0
        uint8_t iv_le[8], iv[8];
        for (int k = 0; k < 8; k++) iv_le[k] = (uint8_t)((uint64_t)(idx + 1) >> (8 * k));
        std::memcpy(&hdr[sh + 0x140], iv_le, 8);
        for (int k = 0; k < 8; k++) iv[k] = iv_le[7 - k];
        if (s.crypt == 3) ctr_xor(sec_key.data(), (uint64_t)start_media * 0x200, iv, {}, sec);
        else if (s.crypt == 4) {
            std::copy(s.bktr->rel_hdr.begin(), s.bktr->rel_hdr.end(), hdr.begin() + sh + 0x100);
            std::copy(s.bktr->sub_hdr.begin(), s.bktr->sub_hdr.end(), hdr.begin() + sh + 0x120);
            uint64_t rel_off = rd64(s.bktr->rel_hdr, 0);
            uint32_t own_ctr = rd32(hdr, sh + 0x140);
            // encrypt section with CTR-EX: data uses sub_ctr, BKTR tables from rel_off use own_ctr
            ctr_xor(sec_key.data(), (uint64_t)start_media * 0x200, iv, {{0, s.bktr->sub_ctr}, {rel_off, own_ctr}}, sec);
        }
        cat(body, sec);
    }
    size_t total = std::max<size_t>(0xC00 + body.size(), pad_size);
    set(hdr, 0x208, total, 8);
    xts_encrypt(header_key.data(), hdr, 0x200);
    Bytes nca = hdr;
    cat(nca, body);
    nca.resize(total, 0);
    return nca;
}

Bytes build_patch_nca(const Key32& header_key, const Key16& kak, const Key16& sec_key, uint64_t title_id, uint32_t sdk_ver, const std::string& main_bytes,
                      uint64_t base_romfs_len, const Bytes& patched_romfs, uint64_t keep_from_base_tail, size_t pad_size) {
    Bytes exefs = build_pfs0({{"main", bs(main_bytes)}});
    // Put the patched prefix in the patch section, and relocate the tail from base RomFS
    size_t patch_prefix_len = patched_romfs.size() - keep_from_base_tail;
    Bytes romfs_sec(patched_romfs.begin(), patched_romfs.begin() + patch_prefix_len);
    size_t pad_to = (romfs_sec.size() + 0x1FF) & ~(size_t)0x1FF;
    romfs_sec.resize(std::max<size_t>(pad_to, 0x200), 0);

    uint64_t rel_off = romfs_sec.size();
    std::vector<Bytes> rel_entries;
    Bytes e0;
    put(e0, 0, 8); put(e0, 0, 8); put(e0, 1, 4); // from patch
    rel_entries.push_back(e0);
    if (keep_from_base_tail > 0) {
        Bytes e1;
        put(e1, patch_prefix_len, 8); put(e1, base_romfs_len - keep_from_base_tail, 8); put(e1, 0, 4); // from base
        rel_entries.push_back(e1);
    }
    Bytes rel_table = build_bktr_table(rel_entries, patched_romfs.size());
    cat(romfs_sec, rel_table);

    uint64_t sub_off = romfs_sec.size();
    uint32_t sub_ctr = 7;
    Bytes sub_e;
    put(sub_e, 0, 8); put(sub_e, 0, 4); put(sub_e, sub_ctr, 4);
    Bytes sub_table = build_bktr_table({sub_e}, rel_off);
    cat(romfs_sec, sub_table);

    Bytes rel_hdr(0x20, 0), sub_hdr(0x20, 0);
    set(rel_hdr, 0, rel_off, 8); set(rel_hdr, 8, rel_table.size(), 8); std::memcpy(&rel_hdr[0x10], "BKTR", 4);
    set(sub_hdr, 0, sub_off, 8); set(sub_hdr, 8, sub_table.size(), 8); std::memcpy(&sub_hdr[0x10], "BKTR", 4);
    return build_nca(header_key, kak, sec_key, 0, title_id, sdk_ver, {{1, 3, exefs, std::nullopt}, {0, 4, romfs_sec, Bktr{rel_hdr, sub_hdr, sub_ctr}}}, pad_size);
}

Bytes build_cnmt_nca(const Key32& header_key, const Key16& kak, const Key16& sec_key, uint64_t title_id, uint32_t version, const Key16& program_nca_id) {
    Bytes cnmt(0x20 + 0x10 + 0x38, 0);
    set(cnmt, 0, title_id, 8);
    set(cnmt, 8, version, 4);
    cnmt[0x0C] = 0x81; // Patch
    set(cnmt, 0x0E, 0x10, 2); // ext header size
    set(cnmt, 0x10, 1, 2);    // 1 content entry
    std::copy(program_nca_id.begin(), program_nca_id.end(), cnmt.begin() + 0x30 + 0x20);
    cnmt[0x30 + 0x36] = 1; // Program
    return build_nca(header_key, kak, sec_key, 1, title_id, 0, {{1, 3, build_pfs0({{"Patch.cnmt", cnmt}}), std::nullopt}}, 0);
}

fs::path tmp(const char* tag) {
    fs::path d = fs::temp_directory_path() / (std::string("hlbuild_nx_") + tag);
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    return d;
}
void save(const fs::path& p, const Bytes& b) { fs::create_directories(p.parent_path()); write_file(p, b); }
void save(const fs::path& p, const std::string& s) { save(p, bs(s)); }
std::string load(const fs::path& p) { return str(read_file(p)); }
std::string err_of(const std::function<void()>& f) { try { f(); } catch (const Error& e) { return e.what(); } return ""; }
bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }
std::string hex16(const Key16& k) { return hex(k.data(), 16); }
std::string hex32(const Key32& k) { return hex(k.data(), 32); }
const nx::Say quiet = [](const std::string&) {};

} // namespace

TEST(aes128_fips197_vector) {
    uint8_t key[16], pt[16], b[16];
    for (int i = 0; i < 16; i++) { key[i] = (uint8_t)i; pt[i] = (uint8_t)(i * 0x11); }
    std::memcpy(b, pt, 16);
    Aes128 c(key);
    c.encrypt_block(b);
    CHECK_EQ(hex(b, 16), std::string("69c4e0d86a7b0430d8cdb78070b4c55a"));
    c.decrypt_block(b);
    CHECK(std::memcmp(b, pt, 16) == 0);
    // FIPS 197 appendix B
    const uint8_t k2[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
    uint8_t p2[16] = {0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d, 0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34};
    Aes128(k2).encrypt_block(p2);
    CHECK_EQ(hex(p2, 16), std::string("3925841d02dc09fbdc118597196a0b32"));
}

TEST(pfs0_and_romfs_tree) {
    // PFS0: two files, "a" (3 bytes) and "bc" (2 bytes)
    Bytes p = bs("PFS0");
    put(p, 2, 4); put(p, 8, 4); put(p, 0, 4);
    for (auto [off, size, name] : {std::tuple<uint64_t, uint64_t, uint32_t>{0, 3, 0}, {3, 2, 2}}) { put(p, off, 8); put(p, size, 8); put(p, name, 4); put(p, 0, 4); }
    cat(p, Bytes{'a', 0, 'b', 'c', 0, 0, 0, 0, 'x', 'y', 'z', 'u', 'v'});
    auto v = nx::container(Mem(p), 0);
    CHECK_EQ(v.size(), (size_t)2);
    CHECK(v[0].name == "a" && v[0].off == 0x10 + 0x30 + 8 && v[0].size == 3);
    CHECK(v[1].name == "bc" && v[1].off == 0x10 + 0x30 + 8 + 3 && v[1].size == 2);

    // RomFS: / holds f (4 bytes) and d/, and d/ holds g (2 bytes)
    auto entry = [](std::initializer_list<uint32_t> words, const std::string& name) {
        Bytes e;
        for (uint32_t w : words) put(e, w, 4);
        put(e, name.size(), 4);
        cat(e, bs(name));
        while (e.size() % 4) e.push_back(0);
        return e;
    };
    const uint32_t none = UINT32_MAX;
    Bytes dirs = entry({0, none, 0x18, 0, 0}, ""); // root: child dir at 0x18, child file at 0
    cat(dirs, entry({0, none, none, 0x24, 0}, "d")); // g follows f, whose name is padded to 4
    auto file = [&](uint64_t data, uint64_t size, const std::string& name) {
        Bytes e;
        put(e, 0, 4); put(e, none, 4); put(e, data, 8); put(e, size, 8); put(e, 0, 4); put(e, name.size(), 4);
        cat(e, bs(name));
        while (e.size() % 4) e.push_back(0);
        return e;
    };
    Bytes files = file(0, 4, "f");
    cat(files, file(4, 2, "g"));
    uint64_t d_at = 0x50, f_at = 0x50 + dirs.size(), data_at = 0x50 + dirs.size() + files.size();
    Bytes img;
    for (uint64_t x : {(uint64_t)0x50, (uint64_t)0, (uint64_t)0, d_at, (uint64_t)dirs.size(), (uint64_t)0, (uint64_t)0, f_at, (uint64_t)files.size(), data_at}) put(img, x, 8);
    cat(img, dirs); cat(img, files); cat(img, bs("ffffgg"));
    auto got = nx::romfs_files(Mem(img));
    std::sort(got.begin(), got.end(), [](auto& a, auto& b) { return a.name < b.name; });
    CHECK_EQ(got.size(), (size_t)2);
    CHECK(got[0].name == "d/g" && got[0].off == data_at + 4 && got[0].size == 2);
    CHECK(got[1].name == "f" && got[1].off == data_at && got[1].size == 4);
}

TEST(xts_round_trip_with_the_big_endian_tweak) {
    // encrypt two sectors by hand (the definition), then decrypt with xts_decrypt
    uint8_t key[32];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
    Bytes plain(0x400);
    for (size_t i = 0; i < plain.size(); i++) plain[i] = (uint8_t)(i * 7);
    Bytes data = plain;
    xts_encrypt(key, data, 0x200);
    CHECK(data != plain);
    nx::xts_decrypt(key, data.data(), data.size(), 0x200);
    CHECK(data == plain);
}

TEST(merged_nsp_and_update_selection) {
    Key32 header_key; header_key.fill(0x11);
    Key16 kak; kak.fill(0x22);
    Key16 sec_key; sec_key.fill(0x33);
    fs::path t = tmp("merged");
    fs::path keys_path = t / "prod.keys";
    save(keys_path, "header_key = " + hex32(header_key) + "\nkey_area_key_application_00 = " + hex16(kak) + "\n");

    Bytes base_romfs = build_romfs({{"a.txt", bs("BASE")}, {"b.txt", bs("KEEP")}});
    Bytes v140_romfs = build_romfs({{"a.txt", bs("V140")}, {"b.txt", bs("KEEP")}});
    Bytes v120_romfs = build_romfs({{"a.txt", bs("V120")}, {"b.txt", bs("KEEP")}});
    // Both base and patched RomFS have identical layout so the last 4 bytes ("KEEP") come from base via BKTR
    Bytes base_nca = build_nca(header_key, kak, sec_key, 0, 0x0100DCA0064A6000ull, 0x00070300,
                               {{1, 3, build_pfs0({{"main", bs("base-main")}}), std::nullopt}, {0, 3, base_romfs, std::nullopt}}, 0x40000); // larger than update NCAs
    Key16 v140_id; v140_id.fill(0xAA);
    Key16 v120_id; v120_id.fill(0xBB);
    Bytes v140_nca = build_patch_nca(header_key, kak, sec_key, 0x0100DCA0064A6800ull, 0x00070302, "v140-main", base_romfs.size(), v140_romfs, 4, 0x18000);
    Bytes v120_nca = build_patch_nca(header_key, kak, sec_key, 0x0100DCA0064A6800ull, 0x00070302, "v120-main", base_romfs.size(), v120_romfs, 4, 0x20000); // deliberately larger than v140_nca to verify CNMT version wins over size
    Bytes cnmt_140 = build_cnmt_nca(header_key, kak, sec_key, 0x0100DCA0064A6800ull, 327680, v140_id);
    Bytes cnmt_120 = build_cnmt_nca(header_key, kak, sec_key, 0x0100DCA0064A6800ull, 131072, v120_id);
    // DLC PublicData NCA (content_type == 5) with non-zero rights and no ticket: must be skipped cleanly
    Bytes dlc(0xC00, 0);
    std::memcpy(&dlc[0x200], "NCA3", 4);
    dlc[0x205] = 5;
    std::fill(dlc.begin() + 0x230, dlc.begin() + 0x240, 0x5A);
    xts_encrypt(header_key.data(), dlc, 0x200);

    // 1. Merged NSP with base + two updates (v1.2.0 & v1.4.0) + CNMTs + DLC NCA
    std::string v140_name = hex16(v140_id) + ".nca", v120_name = hex16(v120_id) + ".nca";
    fs::path merged = t / "merged.nsp";
    save(merged, build_pfs0({{"base.nca", base_nca}, {v120_name, v120_nca}, {v140_name, v140_nca}, {"c120.cnmt.nca", cnmt_120}, {"c140.cnmt.nca", cnmt_140}, {"dlc.nca", dlc}}));
    fs::path out1 = t / "out_merged";
    std::vector<std::string> msgs;
    nx::unpack(merged, std::nullopt, keys_path, std::nullopt, out1, [&](const std::string& l) { msgs.push_back(l); });
    CHECK_EQ(load(out1 / "exefs/main"), std::string("v140-main"));
    CHECK_EQ(load(out1 / "romfs/a.txt"), std::string("V140"));
    CHECK_EQ(load(out1 / "romfs/b.txt"), std::string("KEEP"));
    CHECK(std::any_of(msgs.begin(), msgs.end(), [](auto& m) { return has(m, "merged package"); }));

    // 2. Explicit --update overrides the embedded update in a merged NSP
    fs::path upd = t / "v120.nsp";
    save(upd, build_pfs0({{v120_name, v120_nca}}));
    fs::path out2 = t / "out_override";
    nx::unpack(merged, upd, keys_path, std::nullopt, out2, quiet);
    CHECK_EQ(load(out2 / "exefs/main"), std::string("v120-main"));
    CHECK_EQ(load(out2 / "romfs/a.txt"), std::string("V120"));
    CHECK_EQ(load(out2 / "romfs/b.txt"), std::string("KEEP"));

    // 3. Update-only NSP passed as --dump produces a clear error
    CHECK(has(err_of([&] { nx::unpack(upd, std::nullopt, keys_path, std::nullopt, t / "out_bad", quiet); }), "only contains an update"));

    // 4. Base NSP passed as --update is still rejected
    fs::path base_only = t / "base.nsp";
    save(base_only, build_pfs0({{"base.nca", base_nca}}));
    CHECK(has(err_of([&] { nx::unpack(base_only, base_only, keys_path, std::nullopt, t / "out_bad2", quiet); }), "not an update of a game"));
    std::error_code ec;
    fs::remove_all(t, ec);
}

TEST(title_keys_for_a_personalised_or_missing_ticket) {
    Key32 header_key; header_key.fill(0x11);
    Key16 kak, sec_key, kek, rid;
    kak.fill(0x22); sec_key.fill(0x33); kek.fill(0x44); rid.fill(0xC3);
    fs::path t = tmp("title_keys");
    for (const char* d : {"keys", "pkg", "picked"}) fs::create_directories(t / d);
    fs::path prod = t / "keys" / "prod.keys";
    save(prod, "header_key = " + hex32(header_key) + "\ntitlekek_00 = " + hex16(kek) + "\n");
    // a base NCA with a rights ID: its section key comes from a ticket or title.keys, not the key area
    Bytes nca = build_nca(header_key, kak, sec_key, 0, 0x0100DCA0064A6000ull, 0x00070300,
                          {{1, 3, build_pfs0({{"main", bs("tk-main")}}), std::nullopt}, {0, 3, build_romfs({{"a.txt", bs("TK")}}), std::nullopt}}, 0);
    nx::xts_decrypt(header_key.data(), nca.data(), 0xC00, 0x200);
    std::copy(rid.begin(), rid.end(), nca.begin() + 0x230);
    Bytes head(nca.begin(), nca.begin() + 0xC00);
    xts_encrypt(header_key.data(), head, 0x200);
    std::copy(head.begin(), head.end(), nca.begin());
    Key16 enc_key = sec_key;
    ecb_encrypt(kek.data(), enc_key.data(), 16);
    // RSA-2048 ticket (body at 0x140), personalised
    Bytes tik(0x2C0, 0);
    set(tik, 0, 0x10004, 4);
    std::copy(enc_key.begin(), enc_key.end(), tik.begin() + 0x180);
    tik[0x281] = 1;
    std::string tik_name = hex16(rid) + ".tik";
    fs::path personal = t / "pkg" / "personal.nsp", no_ticket = t / "pkg" / "no_ticket.nsp";
    save(personal, build_pfs0({{"base.nca", nca}, {tik_name, tik}}));
    save(no_ticket, build_pfs0({{"base.nca", nca}}));
    auto line = [&](const Key16& k) { std::string r = hex16(rid); for (auto& c : r) c = (char)std::toupper(c); return r + " = " + hex16(k) + "\n"; };
    fs::path picked = t / "picked" / "my title.keys";
    save(picked, line(enc_key));
    auto run = [&](const fs::path& pkg, const std::optional<fs::path>& tk, const char* out) { return err_of([&] { nx::unpack(pkg, std::nullopt, prod, tk, t / out, quiet); }); };

    // no title.keys anywhere: an error that names the option
    CHECK(has(run(personal, std::nullopt, "o1"), "--title-keys"));
    CHECK(has(run(no_ticket, std::nullopt, "o2"), "--title-keys"));
    // the file given
    CHECK_EQ(run(personal, picked, "o3"), std::string(""));
    CHECK_EQ(load(t / "o3/exefs/main"), std::string("tk-main"));
    CHECK_EQ(load(t / "o3/romfs/a.txt"), std::string("TK"));
    CHECK_EQ(run(no_ticket, picked, "o4"), std::string(""));
    CHECK_EQ(load(t / "o4/exefs/main"), std::string("tk-main"));
    // one beside prod.keys, when none is given
    save(t / "keys" / "title.keys", line(enc_key));
    CHECK_EQ(run(personal, std::nullopt, "o5"), std::string(""));
    CHECK_EQ(load(t / "o5/romfs/a.txt"), std::string("TK"));
    // the file given wins: a wrong key beside prod.keys is not read then
    Key16 wrong; wrong.fill(0x99);
    save(t / "keys" / "title.keys", line(wrong));
    CHECK_EQ(run(personal, picked, "o6"), std::string(""));
    CHECK_EQ(load(t / "o6/exefs/main"), std::string("tk-main"));
    // a --title-keys file that is not there
    CHECK(run(personal, t / "missing.keys", "o7").rfind("--title-keys ", 0) == 0);
    std::error_code ec;
    fs::remove_all(t, ec);
}

// a real package, against an extracted dump of it (diff -r them after):
// HL_NX_GAME=<.xci|.nsp> [HL_NX_UPDATE=<.nsp>] HL_NX_KEYS=<prod.keys> [HL_NX_TITLE_KEYS=<title.keys>] HL_NX_OUT=<folder> hlbuild_tests
TEST(real_package) {
    const char* game = std::getenv("HL_NX_GAME");
    if (!game) return; // skipped: needs a package of the player's own
    auto opt = [](const char* n) -> std::optional<fs::path> { const char* v = std::getenv(n); return v ? std::optional<fs::path>(v) : std::nullopt; };
    nx::unpack(game, opt("HL_NX_UPDATE"), std::getenv("HL_NX_KEYS"), opt("HL_NX_TITLE_KEYS"), std::getenv("HL_NX_OUT"), [](const std::string& l) { std::puts(l.c_str()); });
}
