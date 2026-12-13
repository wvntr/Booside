/* [witchtime] The lifted code's fmaf (neon.h F_MLA / F_MLS / F_RECPS / F_RSQRTS, the lifter's FMADD family), defined in the game
 * library by game_shim.c so that those calls stay out of the C library: on a CPU without FMA3 (before Intel Haswell and
 * AMD Piledriver) the C library's fmaf is software, and the UCRT's took most of the game thread (issue 155: 6 fps on an
 * Ivy Bridge). Only game_shim.c and the game's host code (lm3_imports.c) include this: the lifted files do not, so nobody's
 * game compiles again for it.
 *
 * Self-test (CI runs it, dump2native.yml): clang -O1 -DSOFT_FMAF_TEST -x c runtime/soft_fmaf.h -o t && ./t */
#ifndef HL_SOFT_FMAF_H
#define HL_SOFT_FMAF_H
#if defined(__x86_64__)
#include <stdint.h>
#include <string.h>
#include <cpuid.h>
#include <immintrin.h>

/* Without FMA3. The same result as the instruction, bit for bit, in round-to-nearest (the host never leaves it); the
 * method is FreeBSD's and musl's fmaf. x * y is exact in double, so the double sum is the one rounding, and rounding it
 * again to float can only differ from rounding the true sum when the double lies exactly half way between two floats
 * without being exact itself: then the sum's error says which neighbour the true sum is nearer to. */
static float hl_fmaf_soft(float x, float y, float z) {
#pragma STDC FP_CONTRACT OFF
    double xy = (double)x * y;
    double r = xy + z, err;
    uint64_t u;
    memcpy(&u, &r, 8);
    if ((u & 0x1fffffff) != 0x10000000 || (u >> 52 & 0x7ff) == 0x7ff || (r - xy == z && r - z == xy)) return (float)r;
    int neg = (int)(u >> 63);
    err = neg == (z > xy) ? xy - r + z : z - r + xy;
    u += neg == (err < 0) ? 1 : -1;
    memcpy(&r, &u, 8);
    return (float)r;
}

/* Four at once, for host code that stands in for lifted NEON (the CPU skinning job of lm3_imports.c): a * b + c as
 * _mm_fmadd_ps gives it. The double sums of all four lanes; only when one of them is half way between two floats (or
 * not finite, whose low bits can look the same) does the scalar function above decide, lane by lane. */
static inline __attribute__((always_inline)) __m128 hl_fmadd_ps_soft(__m128 a, __m128 b, __m128 c) {
    __m128d lo = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b)), _mm_cvtps_pd(c));
    __m128d hi = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(b, b))), _mm_cvtps_pd(_mm_movehl_ps(c, c)));
    const __m128i low = _mm_set_epi32(0, 0x1fffffff, 0, 0x1fffffff), half = _mm_set_epi32(-1, 0x10000000, -1, 0x10000000);
    __m128i tie = _mm_or_si128(_mm_cmpeq_epi32(_mm_and_si128(_mm_castpd_si128(lo), low), half), _mm_cmpeq_epi32(_mm_and_si128(_mm_castpd_si128(hi), low), half));
    if (__builtin_expect(_mm_movemask_epi8(tie), 0)) {
        float x[4], y[4], z[4];
        _mm_storeu_ps(x, a); _mm_storeu_ps(y, b); _mm_storeu_ps(z, c);
        for (int i = 0; i < 4; i++) x[i] = hl_fmaf_soft(x[i], y[i], z[i]);
        return _mm_loadu_ps(x);
    }
    return _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi));
}

/* the instruction itself (not __builtin_fmaf, which may compile to a call of fmaf: of this file's user) */
__attribute__((target("fma"))) static float hl_fmaf_hw(float x, float y, float z) {
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(x), _mm_set_ss(y), _mm_set_ss(z)));
}

/* FMA3, and an operating system that keeps the AVX registers (the instruction is VEX-coded) */
static int hl_has_fma3(void) {
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || (c & (1u << 12 | 1u << 27)) != (1u << 12 | 1u << 27)) return 0;    /* FMA, OSXSAVE */
    __asm__("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
    return (a & 6) == 6;
}

#ifdef SOFT_FMAF_TEST
#include <stdio.h>
static uint64_t rng_s = 0x9e3779b97f4a7c15ull;
static uint32_t rng(void) { rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17; return (uint32_t)(rng_s >> 16); }
static float bits(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static int same(float a, float b) { return a != a ? b != b : memcmp(&a, &b, 4) == 0; }
__attribute__((target("fma"))) static __m128 hl_fmadd_ps_hw(__m128 a, __m128 b, __m128 c) { return _mm_fmadd_ps(a, b, c); }
int main(void) {
    if (!hl_has_fma3()) { puts("soft_fmaf: no FMA3 here, nothing to compare with"); return 0; }
    long bad = 0, n = 0;
    float vx[4], vy[4], vz[4];
    for (long i = 0; i < 100000000 && bad < 10; i++, n++) {
        float x = bits(rng()), y = bits(rng()), z = bits(rng());
        switch (i & 7) {    /* random bits rarely cancel or tie: steer most cases to where the second rounding matters */
        case 1: z = -x * y; break;                                                     /* cancellation: the product's lost bits */
        case 2: z = x * y * bits(0x3f800000u + (rng() & 0xff)); break;                 /* the same magnitude */
        case 3: z = bits(rng() & 0x80ffffffu); break;                                  /* subnormal and tiny addends */
        case 4: x = bits((rng() & 0x807fffffu) | 0x1e000000u); y = bits((rng() & 0x807fffffu) | 0x1e800000u); break;  /* tiny products */
        case 5: {   /* the double sum lands exactly half way between two floats, the true sum just beside it: (1 + a)(1 - a) = 1 - a * a */
            float a = (float)(1 + (rng() & 127)) * 0x1p-23f;
            z = bits((rng() & 0x807fffffu) | 0x3f800000u); x = (1 + a) * (rng() & 1 ? 0x1p-12f : -0x1p-12f); y = (1 - a) * 0x1p-12f;
            break;
        }
        case 6: x = bits((rng() & 0x80ffffffu) | 0x3f000000u); y = bits((rng() & 0x80ffffffu) | 0x3f000000u); z = bits((rng() & 0x80ffffffu) | 0x3f000000u); break;
        }
        float s = hl_fmaf_soft(x, y, z), h = hl_fmaf_hw(x, y, z);
        if (!same(s, h)) { bad++; printf("soft_fmaf: fmaf(%a, %a, %a) = %a, the instruction gives %a\n", x, y, z, s, h); }
        vx[i & 3] = x; vy[i & 3] = y; vz[i & 3] = z;
        if ((i & 3) == 3) {     /* the same cases four at a time through hl_fmadd_ps_soft */
            float vs[4], vh[4];
            _mm_storeu_ps(vs, hl_fmadd_ps_soft(_mm_loadu_ps(vx), _mm_loadu_ps(vy), _mm_loadu_ps(vz)));
            _mm_storeu_ps(vh, hl_fmadd_ps_hw(_mm_loadu_ps(vx), _mm_loadu_ps(vy), _mm_loadu_ps(vz)));
            for (int k = 0; k < 4; k++) if (!same(vs[k], vh[k])) { bad++; printf("soft_fmaf: four at once: fmaf(%a, %a, %a) = %a, the instruction gives %a\n", vx[k], vy[k], vz[k], vs[k], vh[k]); }
        }
    }
    printf("soft_fmaf: %ld cases, %ld differ\n", n, bad);
    return bad != 0;
}
#endif
#endif
#endif
