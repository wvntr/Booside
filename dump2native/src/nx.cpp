#include "nx.h"
#include "aes.h"
#include "py.h"
#include <algorithm>
#include <atomic>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace hl::nx {
namespace {

using StoragePtr = std::shared_ptr<const Storage>;
using HexMap = std::unordered_map<std::string, Bytes>;

uint32_t u32le(const Bytes& b, size_t o) { return u32_at(b, o); }
uint64_t u64le(const Bytes& b, size_t o) { return u64_at(b, o); }
Bytes sub(const Bytes& b, size_t a, size_t z) {
    if (a > z || z > b.size()) throw std::out_of_range("range past the end of the data");
    return Bytes(b.begin() + a, b.begin() + z);
}
bool is_hexd(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

// ---------------------------------------------------------------------------------------------- keys
// `name = hex` lines (prod.keys), or `rights ID = title key` lines (title.keys)
HexMap hex_lines(const std::string& text) {
    HexMap m;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        std::string l = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? text.size() + 1 : nl + 1;
        if (!l.empty() && l.back() == '\r') l.pop_back();
        size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        std::string v = py::trim(l.substr(eq + 1));
        if (v.size() % 2 == 0 && std::all_of(v.begin(), v.end(), is_hexd)) {
            Bytes b;
            for (size_t i = 0; i < v.size(); i += 2) b.push_back((uint8_t)std::stoi(v.substr(i, 2), nullptr, 16));
            m[py::to_lower(py::trim(l.substr(0, eq)))] = std::move(b);
        }
    }
    return m;
}

std::string read_text(const fs::path& p, const std::string& label) {
    try {
        Bytes b = read_file(p);
        return std::string(b.begin(), b.end());
    } catch (const Error&) { throw Error(label + path_utf8(p) + ": cannot read"); }
}

// prod.keys, and the title keys of title.keys by rights ID (for a package whose ticket is personalised or missing)
struct Keys {
    HexMap prod, titles;
    static Keys read(const fs::path& p) {
        Keys k;
        k.prod = hex_lines(read_text(p, ""));
        if (!k.prod.count("header_key")) throw Error(path_utf8(p) + ": no header_key in it; give your console's prod.keys");
        return k;
    }
    // title.keys: `given` (--title-keys) alone, else a title.keys in the folder of any of `beside` when there is one
    void read_titles(const std::optional<fs::path>& given, const std::vector<fs::path>& beside) {
        if (given) { titles = hex_lines(read_text(*given, "--title-keys ")); return; }
        for (auto& p : beside) {
            std::error_code ec;
            fs::path f = p.parent_path() / "title.keys";
            if (!fs::is_regular_file(f, ec)) continue;
            try {
                for (auto& [k, v] : hex_lines(read_text(f, ""))) titles[k] = v;
            } catch (const Error&) {}
        }
    }
    const Bytes& get(const std::string& name, size_t len) const {
        auto it = prod.find(name);
        if (it == prod.end() || it->second.size() != len) throw Error("your keys file has no " + name + " (dumped from an older console firmware?)");
        return it->second;
    }
};

// ---------------------------------------------------------------------------------------------- AES
void ecb_decrypt(const uint8_t* key, uint8_t* data, size_t n) {
    Aes128 c(key);
    for (size_t i = 0; i + 16 <= n; i += 16) c.decrypt_block(data + i);
}

} // namespace

void xts_decrypt(const uint8_t* key, uint8_t* data, size_t n, size_t sector_size) {
    Aes128 k1(key), k2(key + 16);
    for (size_t s = 0, idx = 0; s < n; s += sector_size, idx++) {
        size_t len = std::min(sector_size, n - s);
        uint8_t t[16] = {};
        for (int i = 0; i < 8; i++) t[15 - i] = (uint8_t)((uint64_t)idx >> (8 * i)); // the sector number, big-endian u128
        k2.encrypt_block(t);
        for (size_t o = 0; o + 16 <= len; o += 16) {
            uint8_t* b = data + s + o;
            for (int i = 0; i < 16; i++) b[i] ^= t[i];
            k1.decrypt_block(b);
            for (int i = 0; i < 16; i++) b[i] ^= t[i];
            uint8_t carry = 0;
            for (int i = 0; i < 16; i++) {
                uint8_t c = t[i] >> 7;
                t[i] = (uint8_t)((t[i] << 1) | carry);
                carry = c;
            }
            if (carry) t[0] ^= 0x87;
        }
    }
}

namespace {

// ---------------------------------------------------------------------------------------------- storages
// the package file: reads are positional and one at a time (the decryption is what runs on all threads)
struct PFile {
    std::ifstream f;
    std::mutex mu;
    explicit PFile(const fs::path& p) : f(p, std::ios::binary) {
        if (!f) throw Error(path_utf8(p) + ": cannot open");
    }
    void read(uint64_t at, uint8_t* buf, size_t n) {
        std::lock_guard<std::mutex> g(mu);
        f.clear();
        f.seekg((std::streamoff)at);
        f.read(reinterpret_cast<char*>(buf), (std::streamsize)n);
        if ((size_t)f.gcount() != n) throw Error("the package ends early: an incomplete or damaged file");
    }
};

// a part of the package file, from `base`
struct Slice : Storage {
    std::shared_ptr<PFile> f;
    uint64_t base;
    Slice(std::shared_ptr<PFile> f_, uint64_t b) : f(std::move(f_)), base(b) {}
    void read(uint64_t off, uint8_t* buf, size_t n) const override { f->read(base + off, buf, n); }
};

// an NCA section in AES-CTR: the counter is the section's 8 bytes and the offset in the NCA / 16, big-endian. CTR-EX
// (an update's RomFS): `ex` lists from which section offset the counter's second word is another value.
struct Ctr : Storage {
    Slice inner;
    Aes128 cipher;
    uint64_t nca_off;
    uint8_t iv[8];
    std::vector<std::pair<uint64_t, uint32_t>> ex;
    Ctr(Slice s, const uint8_t* key, uint64_t off, const uint8_t* iv_, std::vector<std::pair<uint64_t, uint32_t>> e)
        : inner(std::move(s)), cipher(key), nca_off(off), ex(std::move(e)) { std::memcpy(iv, iv_, 8); }
    void read(uint64_t off, uint8_t* buf, size_t n) const override {
        uint64_t start = off & ~15ull, end = (off + n + 15) & ~15ull;
        Bytes data(end - start);
        inner.read(start, data.data(), data.size());
        size_t i = std::partition_point(ex.begin(), ex.end(), [&](auto& e) { return e.first <= start; }) - ex.begin();
        for (uint64_t k = 0; k < data.size() / 16; k++) {
            uint64_t at = start + k * 16;
            while (i < ex.size() && ex[i].first <= at) i++;
            uint8_t b[16] = {};
            std::memcpy(b, iv, 8);
            if (i > 0) for (int j = 0; j < 4; j++) b[4 + j] = (uint8_t)(ex[i - 1].second >> (24 - 8 * j));
            uint64_t blk = (nca_off + at) >> 4;
            for (int j = 0; j < 8; j++) b[8 + j] = (uint8_t)(blk >> (56 - 8 * j));
            cipher.encrypt_block(b);
            for (int j = 0; j < 16; j++) data[k * 16 + j] ^= b[j];
        }
        std::memcpy(buf, data.data() + (off - start), n);
    }
};

// an update's RomFS section as the game sees it: runs of the update's own data and of the game's RomFS section
struct Indirect : Storage {
    StoragePtr base, patch;
    struct Run { uint64_t virt, phys; bool from_patch; };
    std::vector<Run> map;
    uint64_t end;
    void read(uint64_t off, uint8_t* buf, size_t n) const override {
        while (n) {
            size_t i = std::partition_point(map.begin(), map.end(), [&](const Run& e) { return e.virt <= off; }) - map.begin();
            if (i == 0 || off >= end) throw Error(std::format("the update's RomFS has no data at {:#x}", off));
            const Run& r = map[i - 1];
            uint64_t next = i < map.size() ? map[i].virt : end;
            size_t k = (size_t)std::min<uint64_t>(n, next - off);
            (r.from_patch ? patch : base)->read(r.phys + (off - r.virt), buf, k);
            buf += k;
            n -= k;
            off += k;
        }
    }
};

// a storage seen from `base` on
struct Sub : Storage {
    StoragePtr s;
    uint64_t base;
    Sub(StoragePtr s_, uint64_t b) : s(std::move(s_)), base(b) {}
    void read(uint64_t off, uint8_t* buf, size_t n) const override { s->read(base + off, buf, n); }
};

} // namespace

// ---------------------------------------------------------------------------------------------- containers
std::vector<Ent> container(const Storage& s, uint64_t at) {
    uint8_t h[16];
    s.read(at, h, 16);
    size_t esize;
    if (std::memcmp(h, "PFS0", 4) == 0) esize = 0x18;
    else if (std::memcmp(h, "HFS0", 4) == 0) esize = 0x40;
    else throw Error("not an .nsp or .xci (no PFS0 or HFS0 header)");
    size_t n = u32_at(Bytes(h, h + 16), 4), strings = u32_at(Bytes(h, h + 16), 8);
    if (n > 100000 || strings > (1u << 24)) throw Error("a damaged package (its file table is too large)");
    Bytes t(n * esize + strings);
    if (!t.empty()) s.read(at + 16, t.data(), t.size());
    uint64_t data = at + 16 + t.size();
    std::vector<Ent> out;
    for (size_t i = 0; i < n; i++) {
        size_t no = n * esize + u32le(t, i * esize + 16);
        if (no > t.size()) throw Error("a damaged package (a name out of bounds)");
        size_t z = no;
        while (z < t.size() && t[z]) z++;
        out.push_back({py::lossy_utf8(Bytes(t.begin() + no, t.begin() + z)), data + u64le(t, i * esize), u64le(t, i * esize + 8)});
    }
    return out;
}

namespace {

// the files of an .nsp, or of an .xci's secure partition (where its NCAs are), with their offsets in the file
std::vector<Ent> package_files(const std::shared_ptr<PFile>& f) {
    Slice s(f, 0);
    uint8_t h[4];
    s.read(0, h, 4);
    if (std::memcmp(h, "PFS0", 4) == 0) return container(s, 0);
    for (uint64_t skip : {0ull, 0x1000ull}) { // a card image with its key area in front starts 0x1000 later
        Bytes x(0x40);
        s.read(skip + 0x100, x.data(), 0x40);
        if (std::memcmp(x.data(), "HEAD", 4) == 0) {
            uint64_t root = skip + u64le(x, 0x30);
            for (auto& p : container(s, root)) if (p.name == "secure") return container(s, p.off);
            throw Error("the .xci has no secure partition");
        }
    }
    throw Error("not an .nsp or .xci (no PFS0 or HFS0 header)");
}

// ---------------------------------------------------------------------------------------------- NCA
struct Section { Bytes h; StoragePtr s; };

struct Nca {
    std::shared_ptr<PFile> f;
    uint64_t at; // in the package file
    Bytes header;
    uint8_t key[16]; // the sections' AES-CTR key

    static Nca finish_open(const std::shared_ptr<PFile>& f, uint64_t at, Bytes header, const Keys& keys, const HexMap& tickets) {
        unsigned rev = std::max(header[0x206], header[0x220]);
        rev = rev ? rev - 1 : 0;
        Bytes rights = sub(header, 0x230, 0x240);
        Nca n;
        n.f = f; n.at = at;
        bool any = std::any_of(rights.begin(), rights.end(), [](uint8_t b) { return b != 0; });
        if (any) {
            auto tk = tickets.find(hex(rights));
            const Bytes* tik = tk == tickets.end() ? nullptr : &tk->second;
            const uint8_t* chosen = nullptr;
            if (tik && tik->size() >= 4) {
                size_t body = 4;
                uint32_t kind = u32le(*tik, 0);
                body += (kind == 0x10000 || kind == 0x10003) ? 0x200 + 0x3C : (kind == 0x10001 || kind == 0x10004) ? 0x100 + 0x3C : 0x3C + 0x40;
                if (tik->size() >= body + 0x150 && (*tik)[body + 0x141] == 0) chosen = tik->data() + body + 0x40;
            }
            if (!chosen) {
                auto t = keys.titles.find(hex(rights));
                // a personalised ticket's key is encrypted for one console: title.keys has it the way a common ticket does
                if (t != keys.titles.end() && t->second.size() == 16) chosen = t->second.data();
            }
            if (!chosen) {
                if (!tik) throw Error("the package has no ticket " + hex(rights) + ".tik for its title key, and no title.keys has it (--title-keys <title.keys>)");
                throw Error("the ticket is personalised (tied to one console): give your console's title.keys (--title-keys <title.keys>, or beside prod.keys), or a package with a common ticket");
            }
            std::memcpy(n.key, chosen, 16);
            ecb_decrypt(keys.get(std::format("titlekek_{:02x}", rev), 16).data(), n.key, 16);
        } else {
            static const char* kinds[] = {"application", "ocean", "system"};
            if (header[0x207] >= 3) throw Error("an unknown key area");
            Bytes area = sub(header, 0x300, 0x340);
            ecb_decrypt(keys.get(std::format("key_area_key_{}_{:02x}", kinds[header[0x207]], rev), 16).data(), area.data(), area.size());
            std::memcpy(n.key, area.data() + 0x20, 16);
        }
        n.header = std::move(header);
        return n;
    }

    uint64_t size() const { return u64le(header, 0x208); }
    uint64_t title_id() const { return u64le(header, 0x210); }
    uint32_t sdk_version() const { return u32le(header, 0x21C); }

    // True if any RomFS section uses AES-CTR-EX (BKTR patch against a base game).
    bool is_bktr_patch() const {
        for (size_t i = 0; i < 4; i++)
            if (u32le(header, 0x244 + i * 0x10) != 0 && header[0x402 + i * 0x200] == 0 && header[0x404 + i * 0x200] == 4) return true;
        return false;
    }
    // True if this Program NCA is an update/patch rather than a base game.
    bool is_patch() const { return is_bktr_patch() || (title_id() & 0xFFF) == 0x800; }

    // section i's header (0x200 bytes) and its storage, decrypted as its header says
    Section section(size_t i, std::vector<std::pair<uint64_t, uint32_t>> ex = {}) const {
        uint64_t start = (uint64_t)u32le(header, 0x240 + i * 0x10) * 0x200;
        Bytes h = sub(header, 0x400 + i * 0x200, 0x600 + i * 0x200);
        Slice inner(f, at + start);
        if (h[4] == 1) return {h, std::make_shared<Slice>(inner)};
        if (h[4] == 3 || h[4] == 4) {
            uint8_t iv[8];
            for (int k = 0; k < 8; k++) iv[k] = h[0x140 + 7 - k];
            return {h, std::make_shared<Ctr>(inner, key, start, iv, std::move(ex))};
        }
        throw Error(std::format("section {} is in an encryption this does not read ({})", i, h[4]));
    }

    std::vector<Ent> exefs(size_t i) const {
        Section s = section(i);
        return container(*s.s, u64le(s.h, 0x40)); // the PFS0's offset in the section, after its hash table
    }

    // the section of the given kind (0 RomFS, 1 PFS0) that holds the program's ExeFS / RomFS
    size_t find(uint8_t fs_type) const {
        for (size_t i = 0; i < 4; i++) {
            if (u32le(header, 0x244 + i * 0x10) == 0 || header[0x402 + i * 0x200] != fs_type) continue;
            if (fs_type == 0) return i;
            try {
                for (auto& e : exefs(i)) if (e.name == "main") return i;
            } catch (const std::exception&) {}
        }
        throw Error(std::string("the program has no ") + (fs_type == 0 ? "RomFS" : "ExeFS"));
    }
};

// the RomFS level of a section's IVFC header (its last level)
uint64_t romfs_level(const Bytes& h) {
    if (std::memcmp(h.data() + 8, "IVFC", 4) != 0) throw Error("the RomFS section has no IVFC header");
    return u64le(h, 0x18 + 5 * 0x18);
}

// the BKTR table at section offset `off` (header h: offset, size), flattened over its buckets
std::pair<std::vector<Bytes>, uint64_t> bktr_entries(const Storage& s, const Bytes& h, size_t entry) {
    uint64_t off = u64le(h, 0), size = u64le(h, 8);
    if (std::memcmp(h.data() + 0x10, "BKTR", 4) != 0 || size > (1ull << 30)) throw Error("the update's RomFS has no BKTR tables");
    Bytes t(size);
    if (size) s.read(off, t.data(), size);
    size_t buckets = u32le(t, 4);
    uint64_t total = u64le(t, 8);
    std::vector<Bytes> out;
    for (size_t b = 0; b < buckets; b++) {
        if (0x8000 + b * 0x4000 > t.size()) throw Error("a damaged BKTR table");
        Bytes k = sub(t, 0x4000 + b * 0x4000, 0x8000 + b * 0x4000);
        size_t n = std::min<size_t>(u32le(k, 4), (0x4000 - 0x10) / entry);
        for (size_t i = 0; i < n; i++) out.push_back(sub(k, 0x10 + i * entry, 0x10 + (i + 1) * entry));
    }
    return {out, total};
}

// Best-effort read of a Meta NCA (.cnmt.nca, or a Meta .nca in an .xci) to map each listed `<nca_id>.nca`
// to its PackagedContentMeta title version. Used to pick the newest update when a merged package has more than one.
void cnmt_versions(const Nca& nca, std::unordered_map<std::string, uint32_t>& out) {
    try {
        Section s = nca.section(0);
        if (s.h[2] != 1) return; // section 0 is PFS0
        for (auto& e : container(*s.s, u64le(s.h, 0x40))) {
            std::string low = py::to_lower(e.name);
            if (low.size() < 5 || low.compare(low.size() - 5, 5, ".cnmt") != 0 || e.size < 0x20 || e.size > (1u << 20)) continue;
            Bytes buf(e.size);
            try { s.s->read(e.off, buf.data(), buf.size()); } catch (const Error&) { continue; }
            uint32_t version = u32le(buf, 8);
            size_t ext = (size_t)buf[0x0E] | (size_t)buf[0x0F] << 8, count = (size_t)buf[0x10] | (size_t)buf[0x11] << 8;
            size_t base_off = 0x20 + ext;
            for (size_t i = 0; i < count; i++) {
                size_t o = base_off + i * 0x38;
                if (o + 0x38 > buf.size()) break;
                std::string name = hex(buf.data() + o + 0x20, 16) + ".nca";
                auto it = out.find(name);
                if (it == out.end()) out[name] = version; else it->second = std::max(it->second, version);
            }
        }
    } catch (const std::exception&) {}
}

// the base and/or update program NCAs of a package (merged .nsp/.xci packages carry both; DLC/control/manual NCAs are skipped)
struct Programs { std::optional<Nca> base, patch; };

Programs package_programs(const fs::path& path, const Keys& keys) {
    auto f = std::make_shared<PFile>(path);
    auto files = package_files(f);
    HexMap tickets;
    for (auto& e : files) {
        std::string low = py::to_lower(e.name);
        if (low.size() > 4 && low.compare(low.size() - 4, 4, ".tik") == 0) {
            Bytes t((size_t)std::min<uint64_t>(e.size, 0x1000));
            Slice(f, e.off).read(0, t.data(), t.size());
            tickets[low.substr(0, low.size() - 4)] = std::move(t);
        }
    }
    std::unordered_map<std::string, uint32_t> versions;
    std::vector<Nca> bases;
    std::vector<std::pair<std::string, Nca>> patches;
    const Bytes& header_key = keys.get("header_key", 32);
    for (auto& e : files) {
        std::string low = py::to_lower(e.name);
        if (low.size() < 4 || low.compare(low.size() - 4, 4, ".nca") != 0) continue;
        Bytes header(0xC00);
        try { Slice(f, e.off).read(0, header.data(), header.size()); }
        catch (const Error& er) { throw Error(path_utf8(path) + ": " + e.name + ": " + er.what()); }
        xts_decrypt(header_key.data(), header.data(), header.size(), 0x200);
        if (std::memcmp(header.data() + 0x200, "NCA3", 4) != 0)
            throw Error(path_utf8(path) + ": " + e.name + ": an NCA header does not decrypt (another console's keys, or a damaged package)");
        switch (header[0x205]) {
        case 0: {
            try {
                Nca nca = Nca::finish_open(f, e.off, header, keys, tickets);
                if (nca.is_patch()) patches.emplace_back(low, std::move(nca)); else bases.push_back(std::move(nca));
            } catch (const Error& er) { throw Error(path_utf8(path) + ": " + e.name + ": " + er.what()); }
            break;
        }
        case 1: // Meta (.cnmt.nca in .nsp, or <hash>.nca in .xci): best-effort version lookup
            try { cnmt_versions(Nca::finish_open(f, e.off, header, keys, tickets), versions); } catch (const Error&) {}
            break;
        default: break; // control, manual, data, or DLC public data
        }
    }
    Programs r;
    // max_by_key keeps the last of equal keys
    for (auto& b : bases) if (!r.base || b.size() >= r.base->size()) r.base = b;
    if (!patches.empty()) {
        std::vector<std::pair<std::string, Nca>> matching;
        if (r.base) {
            uint64_t app = r.base->title_id() & ~0xFFFull;
            bool any = std::any_of(patches.begin(), patches.end(), [&](auto& p) { return (p.second.title_id() & ~0xFFFull) == app; });
            for (auto& p : patches) if (!any || (p.second.title_id() & ~0xFFFull) == app) matching.push_back(p);
        } else matching = patches;
        auto key = [&](const std::pair<std::string, Nca>& p) {
            auto v = versions.find(p.first);
            return std::make_tuple(v == versions.end() ? 0u : v->second, p.second.sdk_version(), p.second.size());
        };
        const std::pair<std::string, Nca>* best = nullptr;
        for (auto& p : matching) if (!best || key(p) >= key(*best)) best = &p;
        r.patch = best->second;
    }
    return r;
}

// ---------------------------------------------------------------------------------------------- RomFS
// a path from a package is a label tree, never a way out of the output folder
bool safe_component(const std::string& c) { return !c.empty() && c != "." && c != ".." && c.find_first_of("\\:") == std::string::npos; }

void write_out(const Storage& s, uint64_t at, uint64_t size, const fs::path& to) {
    std::error_code ec;
    if (to.has_parent_path()) {
        fs::create_directories(to.parent_path(), ec);
        if (ec) throw Error(path_utf8(to.parent_path()) + ": " + ec.message());
    }
    std::ofstream w(to, std::ios::binary | std::ios::trunc);
    if (!w) throw Error(path_utf8(to) + ": cannot create");
    Bytes buf(8u << 20);
    uint64_t done = 0;
    while (done < size) {
        size_t n = (size_t)std::min<uint64_t>(size - done, buf.size());
        s.read(at + done, buf.data(), n);
        w.write(reinterpret_cast<const char*>(buf.data()), (std::streamsize)n);
        if (!w) throw Error(path_utf8(to) + ": write failed");
        done += n;
    }
    w.flush();
    if (!w) throw Error(path_utf8(to) + ": write failed");
}

fs::path safe_join(const fs::path& base, const std::string& rel) {
    fs::path p = base;
    size_t a = 0;
    for (;;) {
        size_t z = rel.find('/', a);
        std::string c = rel.substr(a, z == std::string::npos ? std::string::npos : z - a);
        if (!safe_component(c)) throw Error("a damaged package (a file name that leads out of the folder: " + py::repr_str(rel) + ")");
        p /= utf8_path(c);
        if (z == std::string::npos) return p;
        a = z + 1;
    }
}

} // namespace

std::vector<Ent> romfs_files(const Storage& s) {
    Bytes h(0x50);
    s.read(0, h.data(), 0x50);
    if (u64le(h, 0) != 0x50) throw Error("the RomFS header is not readable (wrong keys, or the update does not belong to this game)");
    auto table = [&](size_t o) {
        uint64_t off = u64le(h, o), size = u64le(h, o + 8);
        if (size > (1u << 28)) throw Error("a damaged RomFS");
        Bytes t(size);
        if (size) s.read(off, t.data(), size);
        return t;
    };
    Bytes dirs = table(0x18), files = table(0x38);
    uint64_t data = u64le(h, 0x48);
    auto name = [&](const Bytes& t, size_t e, size_t at) {
        size_t n = u32le(t, e + at - 4);
        if (e + at + n > t.size()) throw Error("a damaged RomFS");
        return py::lossy_utf8(Bytes(t.begin() + e + at, t.begin() + e + at + n));
    };
    std::vector<Ent> out;
    std::vector<std::pair<size_t, std::string>> todo{{0, ""}};
    size_t seen = 0;
    while (!todo.empty()) {
        auto [d, path] = todo.back();
        todo.pop_back();
        if (++seen > 1000000 || d + 0x18 > dirs.size()) throw Error("a damaged RomFS directory table");
        uint32_t c = u32le(dirs, d + 8);
        while (c != UINT32_MAX) {
            todo.emplace_back(c, path + name(dirs, c, 0x18) + "/");
            c = u32le(dirs, (size_t)c + 4);
        }
        uint32_t f = u32le(dirs, d + 12);
        while (f != UINT32_MAX) {
            if ((size_t)f + 0x20 > files.size() || out.size() > 1000000) throw Error("a damaged RomFS file table");
            out.push_back({path + name(files, f, 0x20), data + u64le(files, f + 8), u64le(files, f + 16)});
            f = u32le(files, (size_t)f + 4);
        }
    }
    return out;
}

void unpack(const fs::path& game, const std::optional<fs::path>& update, const fs::path& keys_file, const std::optional<fs::path>& title_keys,
            const fs::path& out, const Say& say) {
    Keys keys = Keys::read(keys_file);
    keys.read_titles(title_keys, {keys_file, game, update ? *update : game});
    Programs gp = package_programs(game, keys);
    std::optional<Nca> upd;
    std::string upd_label;
    if (update) {
        Programs up = package_programs(*update, keys);
        upd = up.patch ? up.patch : up.base;
        if (!upd) throw Error(path_utf8(*update) + ": no program in it (an .nsp of a DLC, or not a game?)");
        upd_label = path_utf8(*update);
    } else { upd = gp.patch; upd_label = path_utf8(game); }
    if (!gp.base) {
        if (upd) throw Error(path_utf8(game) + ": this package only contains an update (no base game); pass the base game as --dump and this file as --update");
        throw Error(path_utf8(game) + ": no program in it (an .nsp of a DLC, or not a game?)");
    }
    const Nca& base = *gp.base;
    if (!update && upd) say("  merged package: applying embedded update");
    // the ExeFS: the update's when there is one (an update's program is whole), else the game's
    const Nca& exe = upd ? *upd : base;
    size_t i = exe.find(1);
    Section es = exe.section(i);
    uint64_t pfs = u64le(exe.header, 0x400 + i * 0x200 + 0x40);
    for (auto& e : container(*es.s, pfs)) write_out(*es.s, e.off, e.size, safe_join(out / "exefs", e.name));
    // the RomFS: the game's, or the update's view of it
    size_t b = base.find(0);
    Section bs = base.section(b);
    StoragePtr romfs;
    if (!upd) romfs = std::make_shared<Sub>(bs.s, romfs_level(bs.h));
    else {
        const Nca& u = *upd;
        std::optional<size_t> p;
        try { p = u.find(0); } catch (const Error& e) {
            if ((u.title_id() & 0xFFF) != 0x800) throw;
        }
        if (!p) romfs = std::make_shared<Sub>(bs.s, romfs_level(bs.h));
        else {
            Section ps = u.section(*p);
            if (ps.h[4] == 4) {
                auto [subs, unused] = bktr_entries(*ps.s, sub(ps.h, 0x120, 0x140), 0x10);
                (void)unused;
                std::vector<std::pair<uint64_t, uint32_t>> ex;
                for (auto& e : subs) ex.emplace_back(u64le(e, 0), u32le(e, 12));
                ex.emplace_back(u64le(ps.h, 0x100), u32le(ps.h, 0x140)); // the tables themselves: the section's own counter
                Section patch = u.section(*p, ex);
                auto [rel, end] = bktr_entries(*patch.s, sub(ps.h, 0x100, 0x120), 0x14);
                auto ind = std::make_shared<Indirect>();
                ind->base = bs.s;
                ind->patch = patch.s;
                for (auto& e : rel) ind->map.push_back({u64le(e, 0), u64le(e, 8), u32le(e, 16) != 0});
                ind->end = end;
                romfs = std::make_shared<Sub>(ind, romfs_level(ps.h));
            } else if ((u.title_id() & 0xFFF) == 0x800) romfs = std::make_shared<Sub>(ps.s, romfs_level(ps.h));
            else throw Error(upd_label + ": not an update of a game (its RomFS has no BKTR patch)");
        }
    }
    auto files = romfs_files(*romfs);
    uint64_t total = 0;
    for (auto& f : files) total += f.size;
    say(std::format("  unpacking {} RomFS files, {:.1f} GB", files.size(), (double)total / 1e9));
    std::atomic<size_t> done{0};
    std::mutex mu;
    parallel_for(files.size(), 0, [&](size_t k) {
        write_out(*romfs, files[k].off, files[k].size, safe_join(out / "romfs", files[k].name));
        size_t d = ++done;
        if (d % 40 == 0) { std::lock_guard<std::mutex> g(mu); say(std::format("  {} of {} RomFS files", d, files.size())); }
    });
}

} // namespace hl::nx
