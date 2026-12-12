// AES-128 (FIPS 197), blocks of 16 bytes in memory: what the .xci / .nsp reader needs (header XTS, key area ECB, section
// CTR). Table based and portable: about 100-200 MB/s a thread, and the RomFS files are unpacked on all threads.
// shortcut: no AES-NI; use it (and a 4-block pipeline) if unpacking a 7.5 GB RomFS ever feels slow.
#pragma once
#include <cstddef>
#include <cstdint>

namespace hl {

class Aes128 {
public:
    explicit Aes128(const uint8_t key[16]);
    void encrypt_block(uint8_t b[16]) const;
    void decrypt_block(uint8_t b[16]) const;

private:
    uint32_t ek_[44], dk_[44];
};

} // namespace hl
