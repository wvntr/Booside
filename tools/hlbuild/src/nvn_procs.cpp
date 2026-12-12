#include "nvn_procs.h"
#include <algorithm>
#include <format>
#include <set>

namespace hl::nvn {
using std::format;

Rel Rel::read(const Bytes& d) {
    auto [unused, dt] = lifter::layout(d);
    (void)unused;
    auto g = [&](int64_t t) { auto it = dt.find(t); return it == dt.end() ? (int64_t)0 : (int64_t)it->second; };
    int64_t rela = g(7), relasz = g(8);
    Rel r;
    for (int64_t i = 0; i < relasz / 24; i++) {
        size_t o = 0x1000 + (size_t)rela + (size_t)i * 24;
        uint64_t off = u64_at(d, o), info = u64_at(d, o + 8);
        int64_t add = i64_at(d, o + 16);
        if (info == 0x403) {
            auto [it, fresh] = r.map.insert_or_assign(off, add);
            (void)it;
            if (fresh) r.order.push_back(off); // insert returns the old value when there was one: only a first insertion is ordered
        }
    }
    return r;
}

std::optional<int64_t> Rel::get(int64_t k) const {
    if (k < 0) return std::nullopt;
    auto it = map.find((uint64_t)k);
    if (it == map.end()) return std::nullopt;
    return it->second;
}

static std::optional<uint32_t> word(const Bytes& d, int64_t off) {
    int64_t o = 0x1000 + off;
    if (o < 0 || (size_t)o + 4 > d.size()) return std::nullopt;
    return u32_at(d, (size_t)o);
}

namespace {

enum class Kind { Add, Got, Count };

// adrp+add (and adrp+ldr GOT) targets of the code in [lo, hi), and "mov w23, #count - 1"
std::vector<std::pair<Kind, int64_t>> refs(const std::vector<uint32_t>& ws, int64_t lo, int64_t hi) {
    std::unordered_map<uint32_t, int64_t> page;
    std::vector<std::pair<Kind, int64_t>> out;
    size_t l = (size_t)std::max<int64_t>(lo, 0), h = std::min((size_t)std::max<int64_t>(hi, 0), ws.size());
    for (size_t k = l; k < h; k++) {
        uint32_t w = ws[k];
        if ((w & 0x9f000000) == 0x90000000) {
            page[w & 31] = (((int64_t)k * 4) & ~(int64_t)0xfff) + (sext((int64_t)((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)), 21) << 12);
        } else if ((w & 0xffc00000) == 0x91000000 && page.count((w >> 5) & 31)) {
            out.emplace_back(Kind::Add, page[(w >> 5) & 31] + (int64_t)((w >> 10) & 0xfff));
        } else if ((w & 0xffc00000) == 0xf9400000 && page.count((w >> 5) & 31)) {
            out.emplace_back(Kind::Got, page[(w >> 5) & 31] + (int64_t)((w >> 10) & 0xfff) * 8);
        } else if ((w & 0xffe0001f) == 0x52800017) {
            out.emplace_back(Kind::Count, (int64_t)((w >> 5) & 0xffff) + 1);
        } else if ((w & 0xffff03e0) == 0x320003e0) {
            // nnSdk 7.3.2: count - 1 is a run of ones, "orr wN, wzr, #mask"
            out.emplace_back(Kind::Count, (int64_t)1 << (((w >> 10) & 0x3f) + 1));
        }
    }
    return out;
}

std::vector<size_t> find_all(const Bytes& hay, const std::string& needle) {
    std::vector<size_t> out;
    size_t i = 0;
    while (i <= hay.size()) {
        auto it = std::search(hay.begin() + i, hay.end(), needle.begin(), needle.end());
        if (it == hay.end()) break;
        size_t p = (size_t)(it - hay.begin());
        out.push_back(p);
        i = p + needle.size();
    }
    return out;
}

} // namespace

std::optional<size_t> find(const Bytes& hay, const std::string& needle) {
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end());
    if (it == hay.end()) return std::nullopt;
    return (size_t)(it - hay.begin());
}

std::map<std::string, int64_t> procs(const Bytes& d) {
    auto [text, unused] = lifter::layout(d);
    (void)unused;
    Rel rel = Rel::read(d);
    std::string needle("\0DeviceGetInteger\0", 18);
    auto fp = find(d, needle);
    int64_t key = (fp ? (int64_t)*fp : -1) + 1 - 0x1000;
    std::vector<uint32_t> ws;
    for (int64_t i = 0; i < text / 4; i++) ws.push_back(u32_at(d, 0x1000 + 4 * (size_t)i));
    for (int64_t k = 0; k < (int64_t)ws.size(); k++) {
        auto last = refs(ws, k - 1, k + 1);
        if (last.empty() || last.back().first != Kind::Add) continue;
        int64_t names = last.back().second;
        if (!(names <= key && key < names + 0x10000)) continue;
        auto around = refs(ws, k - 24, k + 40);
        std::vector<int64_t> counts, gots;
        for (auto& r : around) {
            if (r.first == Kind::Count) counts.push_back(r.second);
            if (r.first == Kind::Got && rel.get(r.second)) gots.push_back(r.second);
        }
        for (auto& tr : around) {
            if (tr.first != Kind::Add || tr.second == names) continue;
            int64_t table = tr.second;
            for (int64_t count : counts) {
                for (int64_t got : gots) {
                    std::vector<std::string> keys;
                    std::unordered_map<std::string, std::optional<int64_t>> out;
                    bool ok = true;
                    for (int64_t n = 0; n < count; n++) {
                        auto no = word(d, table + 4 * n);
                        if (!no) { ok = false; break; }
                        int64_t q = 0x1000 + names + (int64_t)*no;
                        if (q < 0 || (size_t)q >= d.size() || std::find(d.begin() + q, d.end(), 0) == d.end()) { ok = false; break; }
                        std::string name = "nvn" + cstr(d, (size_t)q);
                        std::optional<int64_t> v = rel.get(*rel.get(got) + 8 * n);
                        if (out.emplace(name, v).second) keys.push_back(name);
                        else out[name] = v;
                    }
                    if (!ok) continue;
                    std::vector<std::string> sorted = keys;
                    std::sort(sorted.begin(), sorted.end());
                    bool all = true;
                    for (auto& [kk, v] : out) if (!(v && *v != 0)) { all = false; break; }
                    if (out.count("nvnDeviceGetInteger") && keys == sorted && all) {
                        std::map<std::string, int64_t> res;
                        for (auto& [kk, v] : out) res[kk] = *v;
                        return res;
                    }
                }
            }
        }
    }
    throw Error("sdk.elf: no NVN proc table found (not nnSdk 7.3.2 or 13.3.2?)");
}

std::vector<std::string> listing(const std::map<std::string, int64_t>& table, const std::vector<std::string>& names_in) {
    std::vector<std::string> names = names_in;
    if (names.empty()) for (auto& [k, v] : table) names.push_back(k);
    std::vector<std::string> out;
    for (auto& n : names) {
        auto it = table.find(n);
        if (it != table.end() && it->second != 0) out.push_back(format("addr {} {}", hx(it->second), n));
        else out.push_back(format("# {}: not in this sdk", n));
    }
    return out;
}

int64_t vtable(const Bytes& d, const std::string& typeinfo_name) {
    Rel rel = Rel::read(d);
    std::string key = typeinfo_name;
    key.push_back('\0');
    std::unordered_set<int64_t> names;
    for (size_t m : find_all(d, key)) names.insert((int64_t)m - 0x1000);
    std::vector<int64_t> ti;
    for (uint64_t k : rel.order) if (names.count(rel.map.at(k))) ti.push_back((int64_t)k - 8);
    int64_t text = lifter::layout(d).first;
    std::vector<int64_t> vt;
    if (!ti.empty()) {
        for (uint64_t ku : rel.order) {
            int64_t k = (int64_t)ku;
            if (rel.map.at(ku) == ti[0] && !rel.get(k - 8) && [&] { int64_t n = rel.get(k + 8).value_or(0); return 0 < n && n < text; }()) vt.push_back(k);
        }
    }
    if (ti.size() != 1 || vt.size() != 1) throw Error("sdk.elf: no single vtable for " + typeinfo_name);
    return vt[0] + 8;
}

std::map<std::string, int64_t> gpu_model(const Bytes& d) {
    Rel rel = Rel::read(d);
    auto p = procs(d);
    auto need = [&](const char* n) -> int64_t {
        auto it = p.find(n);
        if (it == p.end()) throw Error(std::string("sdk.elf: no ") + n);
        return it->second;
    };
    int64_t func = need("nvnTextureBuilderGetStorageAlignment");
    std::vector<uint32_t> ws;
    for (int k = 0; k < 64; k++) ws.push_back(word(d, func + 4 * k).value_or(0));
    std::optional<int64_t> fmt;
    for (int k = 0; k < 63; k++) {
        uint32_t w = ws[k], w2 = ws[k + 1];
        if ((w & 0x9f000000) == 0x90000000 && (w2 & 0xffc00000) == 0xf9400000 && ((w2 >> 5) & 31) == (w & 31)) {
            int64_t page = ((func + 4 * k) & ~(int64_t)0xfff) + (sext((int64_t)((((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)), 21) << 12);
            auto v = rel.get(page + (int64_t)((w2 >> 10) & 0xfff) * 8);
            if (!v) throw Error("NVN format table slot is not relocated");
            fmt = v;
            break;
        }
    }
    std::string needle("\0NVIDIA Tegra/Nintendo Switch\0", 30);
    auto np = find(d, needle);
    int64_t name = (np ? (int64_t)*np : -1) + 1 - 0x1000;
    std::vector<int64_t> desc;
    for (uint64_t k : rel.order) if (rel.map.at(k) == name && word(d, (int64_t)k + 0x10) == std::optional<uint32_t>(0x12b)) desc.push_back((int64_t)k);
    if (!fmt || desc.size() != 1) throw Error("sdk.elf: NVN format table or Tegra X1 descriptor not found");
    int64_t size = need("nvnTextureBuilderGetStorageSize");
    std::optional<int64_t> bl;
    for (int k = 0; k < 32 && !bl; k++) {
        auto w = word(d, size + 4 * k);
        if (w && (*w >> 26) == 0x25) bl = size + 4 * k + 4 * sext((int64_t)(*w & 0x3ffffff), 26);
    }
    if (!bl) throw Error("nvnTextureBuilderGetStorageSize: no call");
    std::optional<int64_t> count;
    for (int64_t n = 0; n < 0x400 && !count; n++)
        for (int64_t k = 0; k < 0x30; k += 8) if (rel.get(*fmt + 0x30 * n + k)) { count = n; break; }
    if (!count) throw Error("NVN format table: no end");
    std::map<std::string, int64_t> m;
    m["format_table"] = *fmt;
    m["format_count"] = *count;
    m["chip_descriptor"] = desc[0];
    m["texture_layout"] = *bl;
    m["vt_nvgpu_device"] = vtable(d, "N8nvrm_gpu5nvgpu15NvRmNvgpuDeviceE");
    m["vt_hal_gm200"] = vtable(d, "N8nvrm_gpu33NvRmGpu_HwHalFunctions_GM200_BaseE");
    return m;
}

} // namespace hl::nvn
