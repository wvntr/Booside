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

}
