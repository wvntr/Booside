// NSO -> ELF, ported from ssbu-recomp's tools/extract/nso2elf.py (GPL-3.0). LZ4 segments, the SHA-256 of each segment
// checked against the NSO header; reads no keys. The ELF is byte for byte the one nso2elf.py wrote (the lift test's
// golden pins its hash).
#pragma once
#include "util.h"

namespace hl {

struct Converted {
    Bytes elf;
    std::vector<std::string> report; // the conversion's lines: segment hashes, build ID, dynamic
    bool hashes_ok = true;           // every segment's hash matched
};

Converted nso2elf(const Bytes& d); // throws Error

} // namespace hl
