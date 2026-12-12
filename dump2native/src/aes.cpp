#include "aes.h"

namespace hl {
namespace {

struct Tables {
    uint8_t sbox[256], inv[256];
    uint32_t te[4][256], td[4][256];

    static uint8_t mul(uint8_t a, uint8_t b) {
        uint8_t r = 0;
        while (b) {
            if (b & 1) r ^= a;
            a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1B : 0));
            b >>= 1;
        }
        return r;
    }
    static uint32_t ror8(uint32_t w) { return (w >> 8) | (w << 24); }

    Tables() {
        // the S-box from the multiplicative inverse in GF(2^8) and the affine map
        uint8_t p = 1, q = 1;
        do {
            p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0)); // p * 3
            q ^= (uint8_t)(q << 1);                               // q / 3
            q ^= (uint8_t)(q << 2);
            q ^= (uint8_t)(q << 4);
            if (q & 0x80) q ^= 0x09;
            auto rotl = [](uint8_t x, int n) { return (uint8_t)((x << n) | (x >> (8 - n))); };
            sbox[p] = (uint8_t)(q ^ rotl(q, 1) ^ rotl(q, 2) ^ rotl(q, 3) ^ rotl(q, 4) ^ 0x63);
        } while (p != 1);
        sbox[0] = 0x63;
        for (int i = 0; i < 256; i++) inv[sbox[i]] = (uint8_t)i;
        for (int i = 0; i < 256; i++) {
            uint8_t s = sbox[i];
            uint32_t e = (uint32_t)mul(s, 2) << 24 | (uint32_t)s << 16 | (uint32_t)s << 8 | mul(s, 3);
            uint8_t v = inv[i];
            uint32_t d = (uint32_t)mul(v, 14) << 24 | (uint32_t)mul(v, 9) << 16 | (uint32_t)mul(v, 13) << 8 | mul(v, 11);
            for (int k = 0; k < 4; k++) {
                te[k][i] = e;
                td[k][i] = d;
                e = ror8(e);
                d = ror8(d);
            }
        }
    }
};

const Tables& T() { static const Tables t; return t; }

inline uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
inline void put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

} // namespace

Aes128::Aes128(const uint8_t key[16]) {
    const Tables& t = T();
    for (int i = 0; i < 4; i++) ek_[i] = get32(key + 4 * i);
    uint8_t rcon = 1;
    for (int i = 4; i < 44; i++) {
        uint32_t w = ek_[i - 1];
        if (i % 4 == 0) {
            w = (w << 8) | (w >> 24); // RotWord
            w = (uint32_t)t.sbox[w >> 24] << 24 | (uint32_t)t.sbox[(w >> 16) & 255] << 16 | (uint32_t)t.sbox[(w >> 8) & 255] << 8 | t.sbox[w & 255];
            w ^= (uint32_t)rcon << 24;
            rcon = (uint8_t)((rcon << 1) ^ ((rcon & 0x80) ? 0x1B : 0));
        }
        ek_[i] = ek_[i - 4] ^ w;
    }
    // the equivalent inverse cipher: round keys reversed, InvMixColumns on the middle ones
    for (int r = 0; r <= 10; r++)
        for (int j = 0; j < 4; j++) {
            uint32_t w = ek_[(10 - r) * 4 + j];
            if (r != 0 && r != 10)
                w = t.td[0][t.sbox[w >> 24]] ^ t.td[1][t.sbox[(w >> 16) & 255]] ^ t.td[2][t.sbox[(w >> 8) & 255]] ^ t.td[3][t.sbox[w & 255]];
            dk_[r * 4 + j] = w;
        }
}

void Aes128::encrypt_block(uint8_t b[16]) const {
    const Tables& t = T();
    uint32_t s0 = get32(b) ^ ek_[0], s1 = get32(b + 4) ^ ek_[1], s2 = get32(b + 8) ^ ek_[2], s3 = get32(b + 12) ^ ek_[3];
    for (int r = 1; r < 10; r++) {
        const uint32_t* k = ek_ + 4 * r;
        uint32_t t0 = t.te[0][s0 >> 24] ^ t.te[1][(s1 >> 16) & 255] ^ t.te[2][(s2 >> 8) & 255] ^ t.te[3][s3 & 255] ^ k[0];
        uint32_t t1 = t.te[0][s1 >> 24] ^ t.te[1][(s2 >> 16) & 255] ^ t.te[2][(s3 >> 8) & 255] ^ t.te[3][s0 & 255] ^ k[1];
        uint32_t t2 = t.te[0][s2 >> 24] ^ t.te[1][(s3 >> 16) & 255] ^ t.te[2][(s0 >> 8) & 255] ^ t.te[3][s1 & 255] ^ k[2];
        uint32_t t3 = t.te[0][s3 >> 24] ^ t.te[1][(s0 >> 16) & 255] ^ t.te[2][(s1 >> 8) & 255] ^ t.te[3][s2 & 255] ^ k[3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
    const uint32_t* k = ek_ + 40;
    auto last = [&](uint32_t a, uint32_t b2, uint32_t c, uint32_t d, uint32_t rk) {
        return ((uint32_t)t.sbox[a >> 24] << 24 | (uint32_t)t.sbox[(b2 >> 16) & 255] << 16 | (uint32_t)t.sbox[(c >> 8) & 255] << 8 | t.sbox[d & 255]) ^ rk;
    };
    put32(b, last(s0, s1, s2, s3, k[0]));
    put32(b + 4, last(s1, s2, s3, s0, k[1]));
    put32(b + 8, last(s2, s3, s0, s1, k[2]));
    put32(b + 12, last(s3, s0, s1, s2, k[3]));
}

void Aes128::decrypt_block(uint8_t b[16]) const {
    const Tables& t = T();
    uint32_t s0 = get32(b) ^ dk_[0], s1 = get32(b + 4) ^ dk_[1], s2 = get32(b + 8) ^ dk_[2], s3 = get32(b + 12) ^ dk_[3];
    for (int r = 1; r < 10; r++) {
        const uint32_t* k = dk_ + 4 * r;
        uint32_t t0 = t.td[0][s0 >> 24] ^ t.td[1][(s3 >> 16) & 255] ^ t.td[2][(s2 >> 8) & 255] ^ t.td[3][s1 & 255] ^ k[0];
        uint32_t t1 = t.td[0][s1 >> 24] ^ t.td[1][(s0 >> 16) & 255] ^ t.td[2][(s3 >> 8) & 255] ^ t.td[3][s2 & 255] ^ k[1];
        uint32_t t2 = t.td[0][s2 >> 24] ^ t.td[1][(s1 >> 16) & 255] ^ t.td[2][(s0 >> 8) & 255] ^ t.td[3][s3 & 255] ^ k[2];
        uint32_t t3 = t.td[0][s3 >> 24] ^ t.td[1][(s2 >> 16) & 255] ^ t.td[2][(s1 >> 8) & 255] ^ t.td[3][s0 & 255] ^ k[3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
    const uint32_t* k = dk_ + 40;
    auto last = [&](uint32_t a, uint32_t b2, uint32_t c, uint32_t d, uint32_t rk) {
        return ((uint32_t)t.inv[a >> 24] << 24 | (uint32_t)t.inv[(b2 >> 16) & 255] << 16 | (uint32_t)t.inv[(c >> 8) & 255] << 8 | t.inv[d & 255]) ^ rk;
    };
    put32(b, last(s0, s3, s2, s1, k[0]));
    put32(b + 4, last(s1, s0, s3, s2, k[1]));
    put32(b + 8, last(s2, s1, s0, s3, k[2]));
    put32(b + 12, last(s3, s2, s1, s0, k[3]));
}

} // namespace hl
