// Every NVN entry point of YOUR sdk by name, read from the sdk's own proc table, and what runtime/nvn_sdk.c's GPU
// model points at (`dump2native nvn-procs` lists them). Nothing is hard-coded; Witch Time's docs/RE_NOTES.md "NVN" has the details.
#pragma once
#include "lifter.h"
#include <map>

namespace hl::nvn {

// R_AARCH64_RELATIVE relocations: slot -> addend, in the order Python's dict keeps them (first insertion)
struct Rel {
    std::vector<uint64_t> order;
    std::unordered_map<uint64_t, int64_t> map;
    static Rel read(const Bytes& d);
    std::optional<int64_t> get(int64_t k) const;
};

// name -> sdk offset of every NVN entry point; throws Error when the sdk has no proc table
std::map<std::string, int64_t> procs(const Bytes& d);

// `dump2native nvn-procs`: "addr <offset> <name>" per name (every entry point when none is given), for lm3/lifter/sdklift_roots.txt
std::vector<std::string> listing(const std::map<std::string, int64_t>& table, const std::vector<std::string>& names);

std::optional<size_t> find(const Bytes& hay, const std::string& needle);

// Offset of the method table (vtable + 0x10) of the class whose typeinfo name is typeinfo_name (nvn_procs.vtable).
int64_t vtable(const Bytes& d, const std::string& typeinfo_name);

// What nvn_sdk.c's device model points at, by key.
std::map<std::string, int64_t> gpu_model(const Bytes& d);

} // namespace hl::nvn
