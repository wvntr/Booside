#include "nup.h"
#include "zstd.h"
#include <algorithm>
#include <atomic>
#include <format>
#include <fstream>
#include <map>
#include <mutex>

namespace hl::nup {
namespace {

constexpr uint32_t NO_DIR = 0xFFFFFFFFu;
constexpr uint8_t KIND_BASE = 0, KIND_UPDATE = 1;

struct Package { uint64_t title_id; uint8_t kind; uint32_t version, exefs, romfs; };
struct Dir { std::string name; uint32_t first, count; };
struct Entry { std::string name; uint64_t size, at, stored; Bytes sha256; bool zstd; };

struct Nup {
    fs::path path;
    std::vector<Package> packages;
    std::vector<Dir> dirs;
    std::vector<Entry> files;
    std::vector<uint32_t> children;

    // the superblock and the TOC, checked as SPEC 6.1 asks: its SHA-256, and every offset against the file
    static Nup open(const fs::path& path);
    void walk(uint32_t dir, const std::string& prefix, std::vector<std::pair<std::string, size_t>>& out, int depth) const;
    const Package* newest(uint8_t kind) const {
        const Package* best = nullptr;
        for (auto& p : packages) if (p.kind == kind && (!best || p.version >= best->version)) best = &p;
        return best;
    }
    void write(size_t i, const fs::path& to) const; // one file, decompressed and checked against its SHA-256
};

uint32_t u32le(const Bytes& b, size_t o) { return u32_at(b, o); }
uint64_t u64le(const Bytes& b, size_t o) { return u64_at(b, o); }
Bytes slice(const Bytes& b, size_t o, size_t n) { return Bytes(b.begin() + o, b.begin() + o + n); }

Nup Nup::open(const fs::path& path) {
    auto e = [&](const std::string& m) { return Error(path.string() + ": " + m); };
    std::ifstream f(path, std::ios::binary);
    if (!f) throw e("cannot open");
    f.seekg(0, std::ios::end);
    uint64_t len = (uint64_t)f.tellg();
    f.seekg(0);
    Bytes sb(0x80);
    f.read(reinterpret_cast<char*>(sb.data()), 0x80);
    if (f.gcount() != 0x80) throw e("not a .nup package (too short)");
    if (std::memcmp(sb.data(), "NUP", 3) != 0) throw e("not a .nup package");
    if (sb[3] != 1) throw e(std::format("a .nup of format version {}; this build reads version 1", sb[3]));
    uint64_t toc_off = u64le(sb, 0x08), toc_size = u64le(sb, 0x10), blob = u64le(sb, 0x38), file_size = u64le(sb, 0x40);
    if (file_size != len) throw e(std::format("cut short or damaged ({} bytes, the package says {})", len, file_size));
    unsigned __int128 toc_end = (unsigned __int128)toc_off + toc_size;
    if (toc_off < 0x80 || toc_end > blob || toc_end > len || toc_size > (1ull << 31)) throw e("damaged (the table of contents is out of place)");
    if (u32le(sb, 0x4C) != 0) throw e("uses features this build does not read (unknown flags)");
    Bytes toc(toc_size);
    f.seekg((std::streamoff)toc_off);
    f.read(reinterpret_cast<char*>(toc.data()), (std::streamsize)toc_size);
    if ((uint64_t)f.gcount() != toc_size) throw e("cannot read the table of contents");
    if (sha256(toc.data(), toc.size()) != slice(sb, 0x18, 32)) throw e("damaged (the table of contents' SHA-256 does not match)");
    if (toc.size() < 48 || std::memcmp(toc.data(), "TOC\x01", 4) != 0) throw e("damaged (no table of contents)");
    uint64_t np = u32le(toc, 4), nd = u64le(toc, 8), nf = u64le(toc, 16), pool_off = u64le(toc, 24), pool_size = u64le(toc, 32);
    unsigned __int128 need = (unsigned __int128)np * 0x40 + (unsigned __int128)nd * 0x18 + (unsigned __int128)nf * 0x50 + 48;
    if (!(need <= pool_off && (unsigned __int128)pool_off + pool_size <= toc.size())) throw e("damaged (table of contents out of bounds)");
    if (np != u32le(sb, 0x48) || (pool_off - (uint64_t)need) % 4 != 0) throw e("damaged (table of contents does not add up)");
    auto name = [&](uint32_t off, uint32_t ln) {
        if ((uint64_t)off + ln > pool_size) throw e("damaged (a name out of bounds)");
        return std::string(toc.begin() + pool_off + off, toc.begin() + pool_off + off + ln);
    };
    Nup n;
    n.path = path;
    size_t pos = 48;
    for (uint64_t i = 0; i < np; i++, pos += 0x40) {
        Bytes p = slice(toc, pos, 0x40);
        if ((p[0x19] & ~1) != 0 || p[0x18] >= 5) throw e("uses features this build does not read (unknown package kind or flags)");
        n.packages.push_back({u64le(p, 0), p[0x18], u32le(p, 0x14), u32le(p, 0x0C), u32le(p, 0x10)});
    }
    for (uint64_t i = 0; i < nd; i++, pos += 0x18) {
        Bytes d = slice(toc, pos, 0x18);
        n.dirs.push_back({name(u32le(d, 0), u32le(d, 4)), u32le(d, 8), u32le(d, 12)});
    }
    for (uint64_t i = 0; i < nf; i++, pos += 0x50) {
        Bytes r = slice(toc, pos, 0x50);
        Entry x{name(u32le(r, 0), u32le(r, 4)), u64le(r, 8), u64le(r, 16), u64le(r, 24), slice(r, 32, 32), false};
        if (r[64] > 1) throw e(std::format("a file stored with codec {}, which this build does not read", r[64]));
        x.zstd = r[64] == 1;
        if (x.size > 0 && (x.at < blob || (unsigned __int128)x.at + x.stored > len)) throw e(std::format("damaged ({} lies outside the file)", x.name));
        n.files.push_back(std::move(x));
    }
    for (size_t o = pos; o + 4 <= pool_off; o += 4) n.children.push_back(u32le(toc, o));
    for (auto& d : n.dirs) if ((uint64_t)d.first + d.count > n.children.size()) throw e("damaged (a folder out of bounds)");
    bool bad = std::any_of(n.children.begin(), n.children.end(), [&](uint32_t c) { return c >= nd + nf; });
    for (auto& p : n.packages) for (uint32_t d : {p.exefs, p.romfs}) if (d != NO_DIR && d >= nd) bad = true;
    if (bad) throw e("damaged (a folder out of bounds)");
    return n;
}

void Nup::walk(uint32_t dir, const std::string& prefix, std::vector<std::pair<std::string, size_t>>& out, int depth) const {
    if (depth > 64) return; // a folder inside itself in a damaged package: never loop
    const Dir& d = dirs[dir];
    for (uint32_t k = 0; k < d.count; k++) {
        uint32_t id = children[d.first + k];
        size_t nd = dirs.size();
        const std::string& label = id < nd ? dirs[id].name : files[id - nd].name;
        if (label.empty() || label == "." || label == ".." || label.find_first_of("/\\:") != std::string::npos) continue; // a name is a label, never a path (SPEC 6.1)
        std::string p = prefix.empty() ? label : prefix + "/" + label;
        if (id < nd) walk(id, p, out, depth + 1);
        else out.emplace_back(p, id - nd);
    }
}

void Nup::write(size_t i, const fs::path& to) const {
    const Entry& x = files[i];
    auto e = [&](const std::string& m) { return Error(path.string() + ": " + x.name + ": " + m); };
    std::error_code ec;
    if (to.has_parent_path()) {
        fs::create_directories(to.parent_path(), ec);
        if (ec) throw Error(to.parent_path().string() + ": " + ec.message());
    }
    std::ofstream w(to, std::ios::binary | std::ios::trunc);
    if (!w) throw Error(to.string() + ": cannot create");
    Sha256 h;
    uint64_t done = 0;
    if (x.size > 0) {
        std::ifstream in(path, std::ios::binary);
        if (!in) throw e("cannot open");
        in.seekg((std::streamoff)x.at);
        std::vector<uint8_t> src(1 << 20), dst(4 << 20);
        uint64_t left = x.stored;
        ZSTD_DCtx* ctx = x.zstd ? ZSTD_createDCtx() : nullptr;
        struct Free { ZSTD_DCtx* c; ~Free() { if (c) ZSTD_freeDCtx(c); } } free_ctx{ctx};
        auto sink = [&](const uint8_t* p, size_t n) {
            done += n;
            if (done > x.size) return false;
            h.update(p, n);
            w.write(reinterpret_cast<const char*>(p), (std::streamsize)n);
            if (!w) throw Error(to.string() + ": write failed");
            return true;
        };
        bool over = false, frame_done = false;
        while (left && !over) {
            size_t want = (size_t)std::min<uint64_t>(left, src.size());
            in.read(reinterpret_cast<char*>(src.data()), (std::streamsize)want);
            if ((size_t)in.gcount() != want) throw e("read failed");
            left -= want;
            if (!x.zstd) { if (!sink(src.data(), want)) over = true; continue; }
            ZSTD_inBuffer ib{src.data(), want, 0};
            while (ib.pos < ib.size && !over) {
                ZSTD_outBuffer ob{dst.data(), dst.size(), 0};
                size_t r = ZSTD_decompressStream(ctx, &ob, &ib);
                if (ZSTD_isError(r)) throw e(ZSTD_getErrorName(r));
                frame_done = r == 0;
                if (ob.pos && !sink(dst.data(), ob.pos)) over = true;
            }
        }
        if (x.zstd && !frame_done && !over) throw e("damaged (its zstd frame is cut short)");
    }
    w.flush();
    if (!w) throw Error(to.string() + ": write failed");
    w.close();
    if (done != x.size || h.finish() != x.sha256) throw e("damaged (its contents do not match the package's SHA-256)");
}

std::vector<std::pair<std::string, size_t>> files_of(const Nup& n, uint32_t dir) {
    std::vector<std::pair<std::string, size_t>> v;
    if (dir != NO_DIR) n.walk(dir, "", v, 0);
    return v;
}

struct Pick { const Nup* n; const Package* p; };
// the update to use: the newest one in `update` (a .nup of the update, or of the game with its update), else the
// newest one in the game's own .nup
std::optional<Pick> pick_update(const Nup* game, const Nup* update) {
    if (update) {
        const Package* p = update->newest(KIND_UPDATE);
        if (!p) throw Error(update->path.string() + ": no update in it (a .nup of the base game only?)");
        return Pick{update, p};
    }
    if (game) if (const Package* p = game->newest(KIND_UPDATE)) return Pick{game, p};
    return std::nullopt;
}

struct Job { const Nup* n; size_t i; fs::path to; };

void write_all(const std::vector<Job>& todo, const Say& say) {
    uint64_t total = 0;
    for (auto& j : todo) total += j.n->files[j.i].size;
    say(std::format("  unpacking {} files, {:.1f} GB", todo.size(), (double)total / 1e9));
    std::atomic<size_t> done{0};
    std::mutex mu;
    parallel_for(todo.size(), 0, [&](size_t k) {
        todo[k].n->write(todo[k].i, todo[k].to);
        size_t d = ++done;
        if (d % 40 == 0) { std::lock_guard<std::mutex> g(mu); say(std::format("  {} of {} files", d, todo.size())); }
    });
}

} // namespace

bool is_nup(const std::string& p) {
    std::string l = p;
    for (auto& c : l) if (c >= 'A' && c <= 'Z') c += 32;
    return l.size() >= 4 && l.compare(l.size() - 4, 4, ".nup") == 0;
}

void unpack(const fs::path& game, const std::optional<fs::path>& update, const fs::path& out, const Say& say) {
    Nup g = Nup::open(game);
    std::optional<Nup> u;
    if (update) u = Nup::open(*update);
    const Package* base = g.newest(KIND_BASE);
    if (!base) {
        if (g.newest(KIND_UPDATE)) throw Error(game.string() + ": this .nup only holds an update (no base game); pass the base game as --dump and this file as --update");
        throw Error(game.string() + ": no base game in it (a .nup of DLC only?)");
    }
    auto upd = pick_update(&g, u ? &*u : nullptr);
    if (upd) {
        if ((upd->p->title_id & ~0xFFFull) != (base->title_id & ~0xFFFull))
            throw Error(std::format("{}: its update {:016X} is not for this game ({:016X})", upd->n->path.string(), upd->p->title_id, base->title_id));
        say(std::format("  .nup: base game {:016X} with its update v{} from {}", base->title_id, upd->p->version, upd->n->path.string()));
    } else say(std::format("  .nup: base game {:016X}, no update in it: the package itself has to be the supported version", base->title_id));
    // the ExeFS: the update's when there is one (an update's program is whole), else the game's
    const Nup* en = &g;
    const Package* ep = base;
    if (upd && upd->p->exefs != NO_DIR) { en = upd->n; ep = upd->p; }
    std::vector<Job> todo;
    for (auto& [p, i] : files_of(*en, ep->exefs)) todo.push_back({en, i, out / "exefs" / p});
    // the RomFS: the base's, with the update's files laid over it
    std::map<std::string, std::pair<const Nup*, size_t>> romfs;
    for (auto& [p, i] : files_of(g, base->romfs)) romfs[p] = {&g, i};
    if (upd) for (auto& [p, i] : files_of(*upd->n, upd->p->romfs)) romfs[p] = {upd->n, i};
    for (auto& [p, ni] : romfs) todo.push_back({ni.first, ni.second, out / "romfs" / p});
    write_all(todo, say);
}

void apply_update(const fs::path& update, const fs::path& out, const Say& say) {
    Nup u = Nup::open(update);
    auto pk = pick_update(nullptr, &u);
    say(std::format("  .nup: the update v{} from {}", pk->p->version, update.string()));
    std::vector<Job> todo;
    if (pk->p->exefs != NO_DIR) {
        std::error_code ec;
        fs::remove_all(out / "exefs", ec);
        for (auto& [p, i] : files_of(*pk->n, pk->p->exefs)) todo.push_back({pk->n, i, out / "exefs" / p});
    }
    for (auto& [p, i] : files_of(*pk->n, pk->p->romfs)) todo.push_back({pk->n, i, out / "romfs" / p});
    write_all(todo, say);
}

} // namespace hl::nup
