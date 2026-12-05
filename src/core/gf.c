/* gf.c - finite field GF(p^k) arithmetic (SPEC 1.3, 1.7, 1.8). Part of the Multi-Galois Field Explorer (MGFE).
 *
 * Three implementations behind one interface (gf.h):
 *   GF_PRIME (k = 1)              residue mod p in one limb; inverse table for p <= 2^20, else extended Euclid.
 *   GF_TABLE (k >= 2, q <= 2^20)  canonical integer in one limb; exp/log tables of a primitive element g, the exp
 *                                 table doubled so log sums need no modulo; Zech logarithms make p > 2 addition
 *                                 O(1); inverse table.
 *   GF_POLY  (otherwise)          k limbs = coefficients (the layout gf.h prescribes). Internally one of three
 *                                 kernels:
 *     - p = 2: limbs are packed into <= 2 machine words; products are carry-less (PCLMULQDQ when the CPU has
 *       it, else a 4-bit window), reduced with nibble tables of x^(k+i) mod f; inverse by binary extended Euclid.
 *     - small odd p (p < 2^15 and k (p-1)^2 < 2^32), SSE2: products and reductions are 16-bit multiply-add pairs
 *       (pmaddwd) into exact 32-bit lanes, 4 output coefficients per vector.
 *     - otherwise scalar schoolbook with 64-bit accumulators.
 *     All kernels reduce with the precomputed rows x^(k+i) mod f and compute the Frobenius a -> a^p as one
 *     matrix-vector product with the rows x^(ip) mod f (it is GF(p)-linear). Inverse for odd p by extended Euclid
 *     in GF(p)[x] with a table of inverses mod p (p <= 2^16).
 *
 * F->poly_ctx is an opaque gf_ctx (this file only): for GF_POLY it holds the tables above; for GF_PRIME and GF_POLY
 * it also caches the prime factors of q-1 (when q-1 < 2^64) for gf_mult_order. GF_TABLE has none.
 * Nothing is mutated after gf_init, so a field can be shared by any number of threads. Element operations never
 * allocate: they use stack buffers (at most ~10 KB, in gf_pow).
 */
#include "gf.h"
#include "poly.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif
#if defined(_M_X64) || defined(_M_AMD64) || defined(__SSE2__)
#include <emmintrin.h>
#define GF_SSE2 1
#else
#define GF_SSE2 0
#endif
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64)) && !defined(_M_ARM64EC)
#include <wmmintrin.h>
#define GF_PCLMUL 1
#else
#define GF_PCLMUL 0
#endif

typedef struct gf_ctx {
    uint32_t  p, k;
    int       big;          /* p >= 2^16: sums of products need carry folding (acc_add) */
    uint64_t  bm;           /* Barrett constant floor((2^64 - 1) / p) */
    uint64_t  c64;          /* 2^64 mod p */
    uint32_t *red;          /* GF_POLY: (k-1) rows of k coefficients, row i = x^(k+i) mod f */
    uint32_t *frob;         /* GF_POLY, odd p: k rows of k coefficients, row i = x^(i*p) mod f */
    uint32_t *pinv;         /* GF_POLY, p <= 2^16: inverses mod p */
    /* SSE2 kernels (small odd p) */
    int       simd;
    uint32_t  k4;           /* k rounded up to a multiple of 4 */
    uint32_t  kp;           /* ceil(k/2): coefficient pairs */
    uint32_t  khp;          /* floor(k/2) = ceil((k-1)/2): pairs of high product coefficients */
    int32_t  *rr;           /* khp x k4: red[2i][j] | red[2i+1][j] << 16 */
    int32_t  *fr;           /* kp x k4:  frob[2i][j] | frob[2i+1][j] << 16 */
    /* packed kernels (p = 2) */
    int       bin;
    int       clmul;        /* CPU has PCLMULQDQ */
    uint64_t  fw[3];        /* f as a bit mask (bit k set) */
    uint32_t  nnib;         /* ceil((k-1)/4) nibbles in the high half of a product */
    uint64_t *rnib;         /* nnib x 16 x 2 words: nibble v at position t -> sum of x^(k+4t+b) mod f over bits b of v */
    /* q - 1 */
    bool      qm1_known;    /* q - 1 < 2^64 */
    uint64_t  qm1;
    bool      fac_known;
    uint32_t  nfac;         /* distinct prime factors of q - 1 (a 64-bit number has at most 15) */
    uint64_t  fac[16];
} gf_ctx;

/* ------------------------------------------------------------------------------------------------
 * word helpers (same as in poly.c; kept static so each file stands alone)
 * ---------------------------------------------------------------------------------------------- */
static inline uint64_t umulh64(uint64_t a, uint64_t b)
{
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64)) && !defined(_M_ARM64EC)
    return __umulh(a, b);
#elif defined(__SIZEOF_INT128__)
    return (uint64_t)(((unsigned __int128)a * b) >> 64);
#else
    uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
#endif
}

static inline uint32_t bitlen64(uint64_t x)
{
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
    unsigned long idx;
    return _BitScanReverse64(&idx, x) ? (uint32_t)idx + 1u : 0u;
#elif defined(__GNUC__)
    return x ? 64u - (uint32_t)__builtin_clzll(x) : 0u;
#else
    uint32_t n = 0;
    while (x) { n++; x >>= 1; }
    return n;
#endif
}

/* x mod p for any 64-bit x: the Barrett estimate is the quotient or one less, so one correction suffices */
static inline uint32_t bred(const gf_ctx *C, uint64_t x)
{
    uint64_t r = x - umulh64(x, C->bm) * C->p;
    return (uint32_t)(r >= C->p ? r - C->p : r);
}

/* acc + t, re-adding a lost 2^64 as 2^64 mod p (cannot wrap twice since (p-1)^2 + p < 2^64) */
static inline uint64_t acc_add(uint64_t acc, uint64_t t, uint64_t c64)
{
    acc += t;
    if (acc < t) acc += c64;
    return acc;
}

static inline uint32_t addp(uint32_t a, uint32_t b, uint32_t p)
{
    uint64_t s = (uint64_t)a + b;
    return (uint32_t)(s >= p ? s - p : s);
}
static inline uint32_t subp(uint32_t a, uint32_t b, uint32_t p)
{
    return a >= b ? a - b : (uint32_t)((uint64_t)a + p - b);
}

static int cpu_has_pclmul(void)
{
#if GF_PCLMUL
    int info[4];
    __cpuid(info, 1);
    return (info[2] >> 1) & 1;            /* CPUID.1:ECX bit 1 = PCLMULQDQ */
#else
    return 0;
#endif
}

/* ------------------------------------------------------------------------------------------------
 * GF_POLY, scalar kernels. Exactness: with p < 2^16 every product is < 2^32 and an accumulator receives fewer than
 * 2k <= 256 of them (< 2^40); with p >= 2^16 sums go through acc_add.
 * ---------------------------------------------------------------------------------------------- */

/* c[0 .. 2k-2] (unreduced) -> r[0 .. k-1]. The high coefficients c[k+i] are final after the product, so they are
 * reduced independently and folded in with the rows x^(k+i) mod f (no serial dependency). */
static void pk_fold(const gf_ctx *C, uint64_t *c, uint32_t *r)
{
    const uint32_t k = C->k;
    uint32_t i, j;
    if (!C->big) {
        for (i = 0; i + 1 < k; i++) {
            const uint64_t h = bred(C, c[k + i]);
            const uint32_t *row = C->red + (size_t)i * k;
            if (!h) continue;
            for (j = 0; j < k; j++) c[j] += h * row[j];
        }
    } else {
        const uint64_t c64 = C->c64;
        for (i = 0; i + 1 < k; i++) {
            const uint64_t h = bred(C, c[k + i]);
            const uint32_t *row = C->red + (size_t)i * k;
            if (!h) continue;
            for (j = 0; j < k; j++) c[j] = acc_add(c[j], h * row[j], c64);
        }
    }
    for (j = 0; j < k; j++) r[j] = bred(C, c[j]);
}

static void pk_mul_scalar(const gf_ctx *C, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    const uint32_t k = C->k;
    uint64_t c[2 * GF_MAX_K];
    uint32_t i, j;
    memset(c, 0, sizeof(uint64_t) * (2u * k - 1u));
    if (!C->big) {
        for (i = 0; i < k; i++) {
            const uint64_t ai = a[i];
            uint64_t *ci = c + i;
            if (!ai) continue;
            for (j = 0; j < k; j++) ci[j] += ai * b[j];
        }
    } else {
        const uint64_t c64 = C->c64;
        for (i = 0; i < k; i++) {
            const uint64_t ai = a[i];
            uint64_t *ci = c + i;
            if (!ai) continue;
            for (j = 0; j < k; j++) ci[j] = acc_add(ci[j], ai * b[j], c64);
        }
    }
    pk_fold(C, c, r);   /* a and b are no longer read: r may alias them */
}

static void pk_sqr_scalar(const gf_ctx *C, uint32_t *r, const uint32_t *a)
{
    const uint32_t k = C->k;
    uint64_t c[2 * GF_MAX_K];
    uint32_t i, j;
    memset(c, 0, sizeof(uint64_t) * (2u * k - 1u));
    if (!C->big) {
        for (i = 0; i < k; i++) {
            const uint64_t ai = a[i];
            uint64_t *ci = c + i;
            if (!ai) continue;
            for (j = i + 1; j < k; j++) ci[j] += ai * a[j];
        }
        for (i = 0; i + 1 < 2u * k; i++) c[i] <<= 1;           /* each cross product occurs twice */
        for (i = 0; i < k; i++) c[2u * i] += (uint64_t)a[i] * a[i];
    } else {
        const uint64_t c64 = C->c64;
        for (i = 0; i < k; i++) {
            const uint64_t ai = a[i];
            uint64_t *ci = c + i;
            if (!ai) continue;
            for (j = i + 1; j < k; j++) {
                const uint64_t t = ai * a[j];
                ci[j] = acc_add(acc_add(ci[j], t, c64), t, c64);
            }
        }
        for (i = 0; i < k; i++) c[2u * i] = acc_add(c[2u * i], (uint64_t)a[i] * a[i], c64);
    }
    pk_fold(C, c, r);
}

/* r = a^p = sum_i a_i (x^p)^i: the Frobenius map is GF(p)-linear because (u+v)^p = u^p + v^p and c^p = c */
static void pk_frob_scalar(const gf_ctx *C, uint32_t *r, const uint32_t *a)
{
    const uint32_t k = C->k;
    uint64_t c[GF_MAX_K];
    uint32_t i, j;
    memset(c, 0, sizeof(uint64_t) * k);
    for (i = 0; i < k; i++) {
        const uint64_t ai = a[i];
        const uint32_t *row = C->frob + (size_t)i * k;
        if (!ai) continue;
        if (!C->big) {
            for (j = 0; j < k; j++) c[j] += ai * row[j];
        } else {
            for (j = 0; j < k; j++) c[j] = acc_add(c[j], ai * row[j], C->c64);
        }
    }
    for (j = 0; j < k; j++) r[j] = bred(C, c[j]);
}

/* ------------------------------------------------------------------------------------------------
 * GF_POLY, SSE2 kernels for small odd p.
 * pmaddwd multiplies 8 pairs of signed 16-bit values and adds adjacent products into 4 32-bit lanes. With
 * X = (u0, u1) broadcast and lane t of Y = (v_t, w_t) a lane gets u0 v_t + u1 w_t. Coefficients are < 2^15, so
 * they are positive int16 and each pair sum is < 2^31; every lane then accumulates exactly the products of one
 * output coefficient, at most k of them, and k (p-1)^2 < 2^32 keeps the unsigned 32-bit sum exact.
 * ---------------------------------------------------------------------------------------------- */
#if GF_SSE2
#define BB_OFF 4

/* c[0 .. 2k-2] = a*b exactly, as 32-bit values */
static void pk_prod_sse2(const gf_ctx *C, const uint32_t *a, const uint32_t *b, uint32_t *c)
{
    const uint32_t k = C->k, kp = C->kp, m4 = (2u * k - 1u + 3u) & ~3u;
    int32_t bb[BB_OFF + 2 * GF_MAX_K + 8];
    __m128i xa[(GF_MAX_K + 1) / 2];
    uint32_t i, m;
    /* bb[BB_OFF + s] = b_s | b_(s-1) << 16 (b outside [0, k) is 0), so lane t of a load at s = m - i holds
     * (b_(m+t-i), b_(m+t-i-1)): paired with (a_i, a_(i+1)) both products belong to c_(m+t). */
    memset(bb, 0, sizeof(int32_t) * (BB_OFF + m4 + 4));
    bb[BB_OFF] = (int32_t)b[0];
    for (i = 1; i < k; i++) bb[BB_OFF + i] = (int32_t)(b[i] | (b[i - 1] << 16));
    bb[BB_OFF + k] = (int32_t)(b[k - 1] << 16);
    for (i = 0; i < kp; i++) {
        uint32_t lo = a[2 * i], hi = (2 * i + 1 < k) ? a[2 * i + 1] : 0;
        xa[i] = _mm_set1_epi32((int)(lo | (hi << 16)));
    }
    for (m = 0; m < m4; m += 4) {
        /* only pairs (i, i+1) with m - k <= i <= m + 3 touch b inside [0, k) */
        uint32_t lo2 = (m > k) ? (m - k) >> 1 : 0, hi2 = (m + 3) >> 1, i2;
        __m128i acc = _mm_setzero_si128();
        if (hi2 > kp - 1) hi2 = kp - 1;
        for (i2 = lo2; i2 <= hi2; i2++)
            acc = _mm_add_epi32(acc, _mm_madd_epi16(xa[i2], _mm_loadu_si128((const __m128i *)(bb + BB_OFF + m - 2 * i2))));
        _mm_storeu_si128((__m128i *)(c + m), acc);
    }
}

/* r = c mod f, c from pk_prod_sse2 */
static void pk_fold_sse2(const gf_ctx *C, const uint32_t *c, uint32_t *r)
{
    const uint32_t k = C->k, k4 = C->k4, khp = C->khp;
    uint32_t h[GF_MAX_K + 2], fold[GF_MAX_K + 4];
    __m128i hp[GF_MAX_K / 2 + 1];
    uint32_t i, j;
    for (i = 0; i + 1 < k; i++) h[i] = bred(C, c[k + i]);
    h[k - 1] = 0;
    h[k] = 0;
    for (i = 0; i < khp; i++) hp[i] = _mm_set1_epi32((int)(h[2 * i] | (h[2 * i + 1] << 16)));
    for (j = 0; j < k4; j += 4) {
        const int32_t *col = C->rr + j;
        __m128i acc = _mm_setzero_si128();
        for (i = 0; i < khp; i++)
            acc = _mm_add_epi32(acc, _mm_madd_epi16(hp[i], _mm_loadu_si128((const __m128i *)(col + (size_t)i * k4))));
        _mm_storeu_si128((__m128i *)(fold + j), acc);
    }
    for (j = 0; j < k; j++) r[j] = bred(C, (uint64_t)c[j] + fold[j]);   /* both < 2^32 */
}

static void pk_mul_sse2(const gf_ctx *C, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    uint32_t c[2 * GF_MAX_K + 4];
    pk_prod_sse2(C, a, b, c);
    pk_fold_sse2(C, c, r);
}

static void pk_frob_sse2(const gf_ctx *C, uint32_t *r, const uint32_t *a)
{
    const uint32_t k = C->k, k4 = C->k4, kp = C->kp;
    uint32_t acc32[GF_MAX_K + 4], i, j;
    __m128i xa[(GF_MAX_K + 1) / 2];
    for (i = 0; i < kp; i++) {
        uint32_t lo = a[2 * i], hi = (2 * i + 1 < k) ? a[2 * i + 1] : 0;
        xa[i] = _mm_set1_epi32((int)(lo | (hi << 16)));
    }
    for (j = 0; j < k4; j += 4) {
        const int32_t *col = C->fr + j;
        __m128i acc = _mm_setzero_si128();
        for (i = 0; i < kp; i++)
            acc = _mm_add_epi32(acc, _mm_madd_epi16(xa[i], _mm_loadu_si128((const __m128i *)(col + (size_t)i * k4))));
        _mm_storeu_si128((__m128i *)(acc32 + j), acc);
    }
    for (j = 0; j < k; j++) r[j] = bred(C, acc32[j]);
}
#endif

/* ------------------------------------------------------------------------------------------------
 * GF_POLY, p = 2: packed bit kernels (k <= 128, so an element fits in two words and f in three)
 * ---------------------------------------------------------------------------------------------- */
static inline uint64_t spread32(uint64_t x)    /* x < 2^32: bit i -> bit 2i (squaring in GF(2)[x]) */
{
    x = (x | (x << 16)) & 0x0000FFFF0000FFFFull;
    x = (x | (x << 8)) & 0x00FF00FF00FF00FFull;
    x = (x | (x << 4)) & 0x0F0F0F0F0F0F0F0Full;
    x = (x | (x << 2)) & 0x3333333333333333ull;
    x = (x | (x << 1)) & 0x5555555555555555ull;
    return x;
}

/* limbs (0/1) <-> bit masks. With SSE2, 4 limbs at a time: bit 0 of each lane is shifted into the sign bit and
 * collected with movemask; groups of 4 never straddle a 64-bit word. */
static void bin_pack(const gf_ctx *C, const uint32_t *a, uint64_t *w)
{
    const uint32_t k = C->k;
    uint64_t acc[2] = { 0, 0 };
    uint32_t i = 0;
#if GF_SSE2
    for (; i + 4 <= k; i += 4) {
        const __m128i v = _mm_loadu_si128((const __m128i *)(a + i));
        const uint64_t m = (uint64_t)(uint32_t)_mm_movemask_ps(_mm_castsi128_ps(_mm_slli_epi32(v, 31)));
        acc[i >> 6] |= m << (i & 63u);
    }
#endif
    for (; i < k; i++) acc[i >> 6] |= (uint64_t)(a[i] & 1u) << (i & 63u);
    w[0] = acc[0];
    w[1] = acc[1];
}

#if GF_SSE2
static const uint32_t g_nib_limbs[16][4] = {
    { 0, 0, 0, 0 }, { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 1, 1, 0, 0 }, { 0, 0, 1, 0 }, { 1, 0, 1, 0 }, { 0, 1, 1, 0 }, { 1, 1, 1, 0 },
    { 0, 0, 0, 1 }, { 1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 1, 1, 0, 1 }, { 0, 0, 1, 1 }, { 1, 0, 1, 1 }, { 0, 1, 1, 1 }, { 1, 1, 1, 1 }
};
#endif

static void bin_unpack(const gf_ctx *C, const uint64_t *w, uint32_t *a)
{
    const uint32_t k = C->k;
    uint32_t i = 0;
#if GF_SSE2
    for (; i + 4 <= k; i += 4) {
        const uint32_t nib = (uint32_t)(w[i >> 6] >> (i & 63u)) & 15u;
        _mm_storeu_si128((__m128i *)(a + i), _mm_loadu_si128((const __m128i *)g_nib_limbs[nib]));
    }
#endif
    for (; i < k; i++) a[i] = (uint32_t)(w[i >> 6] >> (i & 63u)) & 1u;
}

/* 64 x 64 -> 128 carry-less product */
static inline void clmul64(const gf_ctx *C, uint64_t a, uint64_t b, uint64_t *lo, uint64_t *hi)
{
#if GF_PCLMUL
    if (C->clmul) {
        __m128i r = _mm_clmulepi64_si128(_mm_cvtsi64_si128((long long)a), _mm_cvtsi64_si128((long long)b), 0x00);
        *lo = (uint64_t)_mm_cvtsi128_si64(r);
        *hi = (uint64_t)_mm_cvtsi128_si64(_mm_srli_si128(r, 8));
        return;
    }
#else
    (void)C;
#endif
    {
        /* 4-bit window: T[v] = a * v for v < 16 (up to 67 bits), then Horner over the nibbles of b */
        uint64_t tl[16], th[16], l = 0, h = 0;
        uint32_t v;
        int s;
        tl[0] = 0; th[0] = 0;
        tl[1] = a; th[1] = 0;
        for (v = 2; v < 16; v += 2) {
            tl[v] = tl[v >> 1] << 1;
            th[v] = (th[v >> 1] << 1) | (tl[v >> 1] >> 63);
            tl[v + 1] = tl[v] ^ a;
            th[v + 1] = th[v];
        }
        for (s = 60; s >= 0; s -= 4) {
            h = (h << 4) | (l >> 60);
            l <<= 4;
            v = (uint32_t)(b >> s) & 15u;
            l ^= tl[v];
            h ^= th[v];
        }
        *lo = l;
        *hi = h;
    }
}

/* P[0..3] (degree <= 2k-2; P[4], P[5] must be 0) mod f -> r[0..1] */
static void bin_reduce(const gf_ctx *C, const uint64_t *P, uint64_t *r)
{
    const uint32_t k = C->k, w = k >> 6, s = k & 63u;
    uint64_t h0, h1, r0, r1;
    uint32_t t;
    /* H = P >> k (k-1 bits) */
    h0 = (P[w] >> s) | (s ? P[w + 1] << (64u - s) : 0);
    h1 = (P[w + 1] >> s) | (s ? P[w + 2] << (64u - s) : 0);
    /* low k bits */
    if (k < 64) { r0 = P[0] & ((1ull << k) - 1u); r1 = 0; }
    else if (k == 64) { r0 = P[0]; r1 = 0; }
    else if (k < 128) { r0 = P[0]; r1 = P[1] & ((1ull << (k - 64)) - 1u); }
    else { r0 = P[0]; r1 = P[1]; }
    /* x^k H == sum over the nibbles of H of the precomputed x^(k+4t) * nibble mod f */
    for (t = 0; t < C->nnib; t++) {
        const uint32_t v = (uint32_t)((t < 16 ? h0 >> (4u * t) : h1 >> (4u * t - 64u)) & 15u);
        const uint64_t *e = C->rnib + ((size_t)t * 16u + v) * 2u;
        r0 ^= e[0];
        r1 ^= e[1];
    }
    r[0] = r0;
    r[1] = r1;
}

static void bin_mulw(const gf_ctx *C, const uint64_t *a, const uint64_t *b, uint64_t *r)
{
    uint64_t P[6] = { 0, 0, 0, 0, 0, 0 };
    clmul64(C, a[0], b[0], &P[0], &P[1]);
    if (C->k > 64) {
        uint64_t l, h;
        clmul64(C, a[1], b[1], &P[2], &P[3]);
        clmul64(C, a[0], b[1], &l, &h);
        P[1] ^= l; P[2] ^= h;
        clmul64(C, a[1], b[0], &l, &h);
        P[1] ^= l; P[2] ^= h;
    }
    bin_reduce(C, P, r);
}

static void bin_sqrw(const gf_ctx *C, const uint64_t *a, uint64_t *r)
{
    uint64_t P[6];
    P[0] = spread32(a[0] & 0xFFFFFFFFull);
    P[1] = spread32(a[0] >> 32);
    P[2] = spread32(a[1] & 0xFFFFFFFFull);
    P[3] = spread32(a[1] >> 32);
    P[4] = 0;
    P[5] = 0;
    bin_reduce(C, P, r);
}

static void bin_mul(const gf_ctx *C, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    uint64_t A[2], B[2], R[2];
    bin_pack(C, a, A);
    bin_pack(C, b, B);
    bin_mulw(C, A, B, R);
    bin_unpack(C, R, r);
}

static void bin_sqr(const gf_ctx *C, uint32_t *r, const uint32_t *a)
{
    uint64_t A[2], R[2];
    bin_pack(C, a, A);
    bin_sqrw(C, A, R);
    bin_unpack(C, R, r);
}

static int deg3(const uint64_t *x)   /* degree of a 3-word polynomial, -1 for 0 */
{
    if (x[2]) return 127 + (int)bitlen64(x[2]);
    if (x[1]) return 63 + (int)bitlen64(x[1]);
    return (int)bitlen64(x[0]) - 1;
}

static void xor_shl3(uint64_t *d, const uint64_t *s, uint32_t j)   /* d ^= s << j (3 words, j < 192) */
{
    const uint32_t w = j >> 6, b = j & 63u;
    int i;
    for (i = 2; i >= (int)w; i--) {
        const int src = i - (int)w;
        uint64_t v = s[src] << b;
        if (b && src >= 1) v |= s[src - 1] >> (64u - b);
        d[i] ^= v;
    }
}

/* Binary extended Euclid (Hankerson-Menezes-Vanstone, Alg. 2.48): invariants g1*a == u, g2*a == v (mod f);
 * each step cancels the leading term of the longer of u, v; deg g1, deg g2 < k throughout. */
static bool bin_inv(const gf_ctx *C, uint32_t *r, const uint32_t *a)
{
    uint64_t A[2], u[3], v[3], g1[3] = { 1, 0, 0 }, g2[3] = { 0, 0, 0 }, t;
    int i;
    bin_pack(C, a, A);
    if (!A[0] && !A[1]) {
        memset(r, 0, sizeof(uint32_t) * C->k);
        return false;
    }
    if (C->k <= 63) {
        /* f fits in one word: same algorithm on single words */
        uint64_t uu = A[0], vv = C->fw[0], h1 = 1, h2 = 0;
        while (uu != 1) {
            int j = (int)bitlen64(uu) - (int)bitlen64(vv);
            if (j < 0) {
                t = uu; uu = vv; vv = t;
                t = h1; h1 = h2; h2 = t;
                j = -j;
            }
            uu ^= vv << j;
            h1 ^= h2 << j;
        }
        A[0] = h1;
        A[1] = 0;
        bin_unpack(C, A, r);
        return true;
    }
    u[0] = A[0]; u[1] = A[1]; u[2] = 0;
    v[0] = C->fw[0]; v[1] = C->fw[1]; v[2] = C->fw[2];
    while (!(u[0] == 1 && u[1] == 0 && u[2] == 0)) {
        int j = deg3(u) - deg3(v);
        if (j < 0) {
            for (i = 0; i < 3; i++) {
                t = u[i]; u[i] = v[i]; v[i] = t;
                t = g1[i]; g1[i] = g2[i]; g2[i] = t;
            }
            j = -j;
        }
        xor_shl3(u, v, (uint32_t)j);
        xor_shl3(g1, g2, (uint32_t)j);
    }
    bin_unpack(C, g1, r);
    return true;
}

/* ------------------------------------------------------------------------------------------------
 * GF_POLY dispatch
 * ---------------------------------------------------------------------------------------------- */
static void pk_mul(const gf_ctx *C, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    if (C->bin) { bin_mul(C, r, a, b); return; }
#if GF_SSE2
    if (C->simd) { pk_mul_sse2(C, r, a, b); return; }
#endif
    pk_mul_scalar(C, r, a, b);
}

static void pk_sqr(const gf_ctx *C, uint32_t *r, const uint32_t *a)
{
    if (C->bin) { bin_sqr(C, r, a); return; }
#if GF_SSE2
    if (C->simd) { pk_mul_sse2(C, r, a, a); return; }
#endif
    pk_sqr_scalar(C, r, a);
}

static void pk_frob(const gf_ctx *C, uint32_t *r, const uint32_t *a)
{
    if (C->bin) { bin_sqr(C, r, a); return; }      /* p = 2: a^p = a^2 */
#if GF_SSE2
    if (C->simd) { pk_frob_sse2(C, r, a); return; }
#endif
    pk_frob_scalar(C, r, a);
}

/* T[off + j] += c * v[j] for j <= n, exact in 64 bits (carry folding for big p) */
static inline void axpy64(const gf_ctx *C, uint64_t *T, uint64_t c, const uint32_t *v, int n)
{
    int j;
    if (!c) return;
    if (!C->big) {
        for (j = 0; j <= n; j++) T[j] += c * v[j];
    } else {
        for (j = 0; j <= n; j++) T[j] = acc_add(T[j], c * v[j], C->c64);
    }
}

/* Inverse for odd p: extended Euclid on (f, a) keeping r_i == s_i * a (mod f). Each step first computes the whole
 * quotient q = r0 div r1 (its coefficients depend only on the top deg(q)+1 coefficients, O(deg(q)^2) work), then
 * forms r0 - q r1 and s0 - q s1 with 64-bit accumulators and a single reduction per coefficient. Typically
 * deg q = 1, so this halves the modular reductions of the term-by-term method. While deg r1 >= 1 every s has
 * degree < k (deg s_i = k - deg r_(i-1)), so k+1 entries suffice. */
static bool pk_inv(const gf_ctx *C, const uint32_t *f, uint32_t *out, const uint32_t *a)
{
    const uint32_t k = C->k, p = C->p;
    uint32_t R0[GF_MAX_K + 1], R1[GF_MAX_K + 1], S0[GF_MAX_K + 1], S1[GF_MAX_K + 1], NQ[GF_MAX_K + 1];
    uint64_t T[GF_MAX_K + 1];
    uint32_t *r0 = R0, *r1 = R1, *s0 = S0, *s1 = S1, *t;
    int d0 = (int)k, d1, ds0 = -1, ds1 = 0, dt, j, u;
    uint32_t ci;
    if (C->bin) return bin_inv(C, out, a);
    memcpy(R0, f, sizeof(uint32_t) * (k + 1));
    memcpy(R1, a, sizeof(uint32_t) * k);
    R1[k] = 0;
    d1 = (int)k - 1;
    while (d1 >= 0 && R1[d1] == 0) d1--;
    if (d1 < 0) { memset(out, 0, sizeof(uint32_t) * k); return false; }
    memset(S0, 0, sizeof(uint32_t) * (k + 1));
    memset(S1, 0, sizeof(uint32_t) * (k + 1));
    S1[0] = 1;
    while (d1 > 0) {
        const uint32_t lc = r1[d1];
        const uint32_t inv = C->pinv ? C->pinv[lc] : gfp_inv(lc, p);
        const int dq = d0 - d1;
        int dsn;
        /* quotient, top-down: q_u = (r0[d1+u] - sum_{v>u} q_v r1[d1+u-v]) / lc(r1); stored negated */
        for (u = dq; u >= 0; u--) {
            uint32_t acc = r0[d1 + u];
            int v;
            for (v = u + 1; v <= dq && d1 + u - v >= 0; v++)
                acc = addp(acc, bred(C, (uint64_t)NQ[v] * r1[d1 + u - v]), p);
            acc = bred(C, (uint64_t)acc * inv);
            NQ[u] = acc ? p - acc : 0;
        }
        /* r0 <- r0 - q r1 (degrees >= d1 cancel by construction) */
        for (j = 0; j < d1; j++) T[j] = r0[j];
        for (u = 0; u <= dq && u < d1; u++) axpy64(C, T + u, NQ[u], r1, d1 - 1 - u);
        for (j = 0; j < d1; j++) r0[j] = bred(C, T[j]);
        for (j = d1; j <= d0; j++) r0[j] = 0;
        d0 = d1 - 1;
        while (d0 >= 0 && r0[d0] == 0) d0--;
        /* s0 <- s0 - q s1 */
        dsn = (dq + ds1 > ds0) ? dq + ds1 : ds0;
        for (j = 0; j <= dsn; j++) T[j] = (j <= ds0) ? s0[j] : 0;
        for (u = 0; u <= dq; u++) axpy64(C, T + u, NQ[u], s1, ds1);
        for (j = 0; j <= dsn; j++) s0[j] = bred(C, T[j]);
        ds0 = dsn;
        t = r0; r0 = r1; r1 = t;
        t = s0; s0 = s1; s1 = t;
        dt = d0; d0 = d1; d1 = dt;
        dt = ds0; ds0 = ds1; ds1 = dt;
    }
    if (d1 < 0) { memset(out, 0, sizeof(uint32_t) * k); return false; }   /* not invertible (cannot happen) */
    ci = C->pinv ? C->pinv[r1[0]] : gfp_inv(r1[0], p);
    for (j = 0; j < (int)k; j++) out[j] = (j <= ds1) ? bred(C, (uint64_t)s1[j] * ci) : 0;
    return true;
}

static void pk_set_one(uint32_t k, uint32_t *r)
{
    memset(r, 0, sizeof(uint32_t) * k);
    r[0] = 1;
}

/* r = a^e for a multiword exponent (little-endian words). Binary for short exponents, else a fixed 4-bit window. */
static void pk_pow_words(const gf_ctx *C, uint32_t *r, const uint32_t *a, const uint64_t *e, uint32_t nw)
{
    const uint32_t k = C->k;
    int top = (int)nw - 1;
    uint32_t bits, i;
    while (top >= 0 && e[top] == 0) top--;
    if (top < 0) { pk_set_one(k, r); return; }
    bits = 64u * (uint32_t)top + bitlen64(e[top]);
    if (C->bin) {
        /* p = 2: stay packed for the whole ladder */
        uint64_t A[2], acc[2];
        int b;
        bin_pack(C, a, A);
        acc[0] = A[0];
        acc[1] = A[1];
        for (b = (int)bits - 2; b >= 0; b--) {
            bin_sqrw(C, acc, acc);
            if ((e[b >> 6] >> (b & 63)) & 1u) bin_mulw(C, acc, A, acc);
        }
        bin_unpack(C, acc, r);
        return;
    }
    {
        uint32_t base[GF_MAX_K], acc[GF_MAX_K];
        memcpy(base, a, sizeof(uint32_t) * k);
        if (bits <= 32) {
            int b;
            memcpy(acc, base, sizeof(uint32_t) * k);        /* top bit */
            for (b = (int)bits - 2; b >= 0; b--) {
                pk_sqr(C, acc, acc);
                if ((e[0] >> b) & 1u) pk_mul(C, acc, acc, base);
            }
        } else {
            uint32_t tab[16][GF_MAX_K];
            uint32_t ni;
            bool started = false;
            memcpy(tab[1], base, sizeof(uint32_t) * k);
            pk_sqr(C, tab[2], base);
            for (i = 3; i < 16; i++) pk_mul(C, tab[i], tab[i - 1], base);
            for (ni = (bits + 3u) / 4u; ni-- > 0; ) {
                /* 4-bit nibbles never straddle a 64-bit word */
                uint32_t nib = (uint32_t)(e[(ni * 4u) / 64u] >> ((ni * 4u) % 64u)) & 15u;
                if (started) {
                    pk_sqr(C, acc, acc);
                    pk_sqr(C, acc, acc);
                    pk_sqr(C, acc, acc);
                    pk_sqr(C, acc, acc);
                    if (nib) pk_mul(C, acc, acc, tab[nib]);
                } else if (nib) {
                    memcpy(acc, tab[nib], sizeof(uint32_t) * k);
                    started = true;
                }
            }
        }
        memcpy(r, acc, sizeof(uint32_t) * k);
    }
}

/* ------------------------------------------------------------------------------------------------
 * small helpers on digit vectors (used while building tables)
 * ---------------------------------------------------------------------------------------------- */
static void digits_of_u64(uint64_t v, uint32_t p, uint32_t k, uint32_t *d)
{
    uint32_t i;
    for (i = 0; i < k; i++) {
        d[i] = (uint32_t)(v % p);
        v /= p;
    }
}

static uint32_t canon_small(const uint32_t *d, uint32_t p, uint32_t k)   /* value < 2^20 */
{
    uint32_t v = 0, i;
    for (i = k; i-- > 0; ) v = v * p + d[i];
    return v;
}

static bool digits_is_one(const uint32_t *d, uint32_t k)
{
    uint32_t i;
    if (d[0] != 1) return false;
    for (i = 1; i < k; i++)
        if (d[i]) return false;
    return true;
}

/* out = a^e mod f on digit vectors via polymod_mul (only used for a handful of exponentiations) */
static void dpow(uint32_t p, uint32_t k, const uint32_t *f, const uint32_t *a, uint64_t e, uint32_t *out)
{
    uint64_t scratch[2 * GF_MAX_K];
    uint32_t base[GF_MAX_K];
    memcpy(base, a, sizeof(uint32_t) * k);
    memset(out, 0, sizeof(uint32_t) * k);
    out[0] = 1;
    while (e) {
        if (e & 1u) polymod_mul(p, k, f, out, base, out, scratch);
        e >>= 1;
        if (e) polymod_mul(p, k, f, base, base, base, scratch);
    }
}

/* ------------------------------------------------------------------------------------------------
 * construction
 * ---------------------------------------------------------------------------------------------- */
static gf_ctx *ctx_new(uint32_t p, uint32_t k)
{
    gf_ctx *C = (gf_ctx *)calloc(1, sizeof(gf_ctx));
    if (!C) return NULL;
    C->p = p;
    C->k = k;
    C->big = p >= (1u << 16);
    C->bm = UINT64_MAX / p;
    C->c64 = (0u - (uint64_t)p) % p;
    return C;
}

static void ctx_free(gf_ctx *C)
{
    if (!C) return;
    free(C->red);
    free(C->frob);
    free(C->pinv);
    free(C->rr);
    free(C->fr);
    free(C->rnib);
    free(C);
}

static void ctx_factor_qm1(gf_ctx *C, const gf_field *F)
{
    uint64_t pr[64];
    uint32_t ex[64], n, i;
    if (F->q) { C->qm1 = F->q - 1; C->qm1_known = true; }
    else if (F->p == 2 && F->k == 64) { C->qm1 = UINT64_MAX; C->qm1_known = true; }
    if (!C->qm1_known) return;
    n = (C->qm1 >= 2) ? gfx_factor_u64(C->qm1, pr, ex) : 0;
    for (i = 0; i < n && i < 16; i++) C->fac[i] = pr[i];
    C->nfac = n;
    C->fac_known = true;
}

static int build_prime(gf_field *F)
{
    const uint32_t p = F->p;
    gf_ctx *C;
    if (p <= GF_PRIME_TABLE_MAX) {
        uint32_t *inv = (uint32_t *)malloc(sizeof(uint32_t) * p), i;
        if (!inv) return GFX_ERR_NOMEM;
        F->inv_tab = inv;
        inv[0] = 0;
        inv[1] = 1;
        /* p = (p/i) i + (p mod i)  =>  i^-1 = -(p/i) (p mod i)^-1  (mod p) */
        for (i = 2; i < p; i++) inv[i] = (uint32_t)((uint64_t)(p - p / i) * inv[p % i] % p);
    }
    C = ctx_new(p, 1);
    if (!C) return GFX_ERR_NOMEM;
    F->poly_ctx = C;
    ctx_factor_qm1(C, F);
    return GFX_OK;
}

/* least canonical integer g >= p (constants lie in GF(p) and cannot generate GF(q)* for k >= 2), i.e. starting
 * with x itself, whose order is q-1: g^((q-1)/r) != 1 for every prime r | q-1 */
static uint32_t find_generator(const gf_field *F, const uint64_t *pr, uint32_t np)
{
    const uint32_t p = F->p, k = F->k, q = (uint32_t)F->q, n = q - 1;
    uint32_t g, i, gd[GF_MAX_K], t[GF_MAX_K];
    for (g = p; g < q; g++) {
        bool ok = true;
        digits_of_u64(g, p, k, gd);
        for (i = 0; i < np && ok; i++) {
            dpow(p, k, F->irr, gd, n / pr[i], t);
            if (digits_is_one(t, k)) ok = false;
        }
        if (ok) return g;
    }
    return 0;
}

/* exp/log walk for p = 2: canonical integers are bit masks, products are carry-less */
static int walk_gf2(gf_field *F, uint32_t g, uint32_t *expt, uint32_t *logt)
{
    const uint32_t k = F->k, n = (uint32_t)F->q - 1;
    uint32_t full = 0, e = 1, i, j, v, mj[32], tb[3][256];
    for (i = 0; i <= k; i++)
        if (F->irr[i]) full |= 1u << i;
    if (g != 2) {
        /* e -> g e is GF(2)-linear: g e = XOR of g x^j over the set bits j of e. Byte tables (k <= 20, so at most
         * 3 bytes) turn every step into three lookups. */
        mj[0] = g;
        for (j = 1; j < k; j++) {
            mj[j] = mj[j - 1] << 1;
            if (mj[j] >> k) mj[j] ^= full;
        }
        for (i = 0; i < 3; i++)
            for (v = 0; v < 256; v++) {
                uint32_t acc = 0, b;
                for (b = 0; b < 8; b++)
                    if (((v >> b) & 1u) && 8 * i + b < k) acc ^= mj[8 * i + b];
                tb[i][v] = acc;
            }
    }
    for (i = 0; i < n; i++) {
        if (logt[e] != UINT32_MAX) return GFX_ERR_REDUCIBLE;   /* g^i repeated early: impossible for a field */
        expt[i] = e;
        logt[e] = i;
        if (g == 2) {
            e <<= 1;
            if (e >> k) e ^= full;
        } else {
            e = tb[0][e & 255u] ^ tb[1][(e >> 8) & 255u] ^ tb[2][(e >> 16) & 255u];
        }
    }
    return e == 1 ? GFX_OK : GFX_ERR_REDUCIBLE;
}

/* x mod p for x < 2^22 and p <= 1024 (all table-walk values): with m = ceil(2^32 / p),
 * x m / 2^32 = x/p + x (m - 2^32/p) / 2^32 < x/p + 2^-10 <= floor(x/p) + 1 (the fraction of x/p is <= 1 - 1/p),
 * so (x m) >> 32 is the exact quotient. Replaces a hardware division in the walk below. */
static inline uint32_t fmod_small(uint32_t x, uint32_t p, uint64_t m)
{
    return x - (uint32_t)(((uint64_t)x * m) >> 32) * p;
}

static void mulx_small(uint32_t *e, const uint32_t *negf, uint32_t p, uint64_t m, uint32_t k)   /* p <= 1024 */
{
    const uint32_t top = e[k - 1];
    uint32_t j;
    for (j = k - 1; j >= 1; j--) e[j] = fmod_small(e[j - 1] + top * negf[j], p, m);
    e[0] = fmod_small(top * negf[0], p, m);
}

/* exp/log walk for odd p on digit vectors: e <- e * g with g = sum g_d x^d costs O(k deg g) */
static int walk_odd(gf_field *F, uint32_t g, uint32_t *expt, uint32_t *logt)
{
    const uint32_t p = F->p, k = F->k, n = (uint32_t)F->q - 1;
    const uint64_t m = ((1ull << 32) + p - 1) / p;
    uint32_t e[GF_MAX_K], t[GF_MAX_K], acc[GF_MAX_K], gd[GF_MAX_K], negf[GF_MAX_K], pw[GF_MAX_K];
    uint32_t i, j, d, dg;
    bool gx;
    digits_of_u64(g, p, k, gd);
    dg = k - 1;
    while (dg > 0 && gd[dg] == 0) dg--;
    gx = (dg == 1 && gd[1] == 1 && gd[0] == 0);
    for (j = 0; j < k; j++) negf[j] = (p - F->irr[j]) % p;
    pw[0] = 1;
    for (j = 1; j < k; j++) pw[j] = pw[j - 1] * p;            /* p^(k-1) < q <= 2^20 */
    memset(e, 0, sizeof e);
    e[0] = 1;
    for (i = 0; i < n; i++) {
        uint32_t v = 0;
        for (j = 0; j < k; j++) v += e[j] * pw[j];             /* canonical integer: independent products */
        if (logt[v] != UINT32_MAX) return GFX_ERR_REDUCIBLE;
        expt[i] = v;
        logt[v] = i;
        if (gx) {
            mulx_small(e, negf, p, m, k);
        } else if (dg == 1) {
            /* g = c1 x + c0 (the search finds these first): coefficient j of e g is
             * c1 (e_(j-1) + top negf_j) + c0 e_j, one pass downwards; the sum is < 3 p^2 < 2^22 */
            const uint32_t c0 = gd[0], c1 = gd[1], u = fmod_small(c1 * e[k - 1], p, m);
            for (j = k - 1; j >= 1; j--) e[j] = fmod_small(c1 * e[j - 1] + u * negf[j] + c0 * e[j], p, m);
            e[0] = fmod_small(u * negf[0] + c0 * e[0], p, m);
        } else {
            for (j = 0; j < k; j++) acc[j] = fmod_small(gd[0] * e[j], p, m);
            memcpy(t, e, sizeof(uint32_t) * k);
            for (d = 1; d <= dg; d++) {
                mulx_small(t, negf, p, m, k);
                if (gd[d])
                    for (j = 0; j < k; j++) acc[j] = fmod_small(acc[j] + gd[d] * t[j], p, m);
            }
            memcpy(e, acc, sizeof(uint32_t) * k);
        }
    }
    return canon_small(e, p, k) == 1 ? GFX_OK : GFX_ERR_REDUCIBLE;
}

static int build_table(gf_field *F)
{
    const uint32_t p = F->p, q = (uint32_t)F->q, n = q - 1;
    uint64_t pr[64];
    uint32_t ex[64], np, g, i;
    uint32_t *expt, *logt, *invt, *zecht = NULL;
    int rc;

    np = gfx_factor_u64(n, pr, ex);
    g = find_generator(F, pr, np);
    if (!g) return GFX_ERR_REDUCIBLE;

    expt = (uint32_t *)malloc(sizeof(uint32_t) * 2u * n);
    logt = (uint32_t *)malloc(sizeof(uint32_t) * q);
    invt = (uint32_t *)malloc(sizeof(uint32_t) * q);
    if (p > 2) zecht = (uint32_t *)malloc(sizeof(uint32_t) * n);
    F->exp_tab = expt;
    F->log_tab = logt;
    F->inv_tab = invt;
    F->zech_tab = zecht;
    if (!expt || !logt || !invt || (p > 2 && !zecht)) return GFX_ERR_NOMEM;

    for (i = 0; i < q; i++) logt[i] = UINT32_MAX;
    rc = (p == 2) ? walk_gf2(F, g, expt, logt) : walk_odd(F, g, expt, logt);
    if (rc != GFX_OK) return rc;
    for (i = 0; i < n; i++) expt[n + i] = expt[i];          /* doubled: log a + log b < 2n needs no modulo */

    invt[0] = 0;
    for (i = 1; i < q; i++) invt[i] = expt[n - logt[i]];     /* g^(n - log a); index n = 0 via the doubling */

    if (p > 2) {
        /* Zech logarithm: 1 + g^i. Adding 1 changes only the constant digit (canonical integer mod p),
         * without carries: v + 1, or v - (p-1) when that digit is p-1. */
        for (i = 0; i < n; i++) {
            const uint32_t v = expt[i];
            const uint32_t w = (v % p == p - 1) ? v - (p - 1) : v + 1;
            zecht[i] = w ? logt[w] : UINT32_MAX;
        }
    }
    F->gen = g;
    return GFX_OK;
}

/* x^p mod f by left-to-right square-and-multiply; multiplying by x is a shift plus one reduction row */
static void pk_x_pow_p(const gf_ctx *C, uint32_t *X1)
{
    const uint32_t k = C->k, p = C->p;
    uint32_t j;
    int b;
    pk_set_one(k, X1);
    for (b = (int)bitlen64(p) - 1; b >= 0; b--) {
        pk_sqr(C, X1, X1);
        if ((p >> b) & 1u) {
            const uint32_t top = X1[k - 1];
            for (j = k - 1; j >= 1; j--) X1[j] = addp(X1[j - 1], bred(C, (uint64_t)top * C->red[j]), p);
            X1[0] = bred(C, (uint64_t)top * C->red[0]);
        }
    }
}

static int build_poly(gf_field *F)
{
    const uint32_t p = F->p, k = F->k;
    gf_ctx *C = ctx_new(p, k);
    uint32_t i, j, X1[GF_MAX_K];
    if (!C) return GFX_ERR_NOMEM;
    F->poly_ctx = C;
    C->red = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(k - 1) * k);
    if (!C->red) return GFX_ERR_NOMEM;

    /* reduction rows: x^k == -(f_0 + ... + f_{k-1} x^{k-1}); x^(k+i+1) = x * x^(k+i) */
    for (j = 0; j < k; j++) C->red[j] = F->irr[j] ? p - F->irr[j] : 0;
    for (i = 1; i + 1 < k; i++) {
        const uint32_t *prev = C->red + (size_t)(i - 1) * k;
        uint32_t *row = C->red + (size_t)i * k;
        const uint32_t top = prev[k - 1];
        row[0] = bred(C, (uint64_t)top * C->red[0]);
        for (j = 1; j < k; j++) row[j] = addp(prev[j - 1], bred(C, (uint64_t)top * C->red[j]), p);
    }

    if (p == 2) {
        /* packed kernels; the Frobenius is squaring, so no matrix is needed */
        uint32_t t, v, b;
        for (j = 0; j <= k; j++)
            if (F->irr[j]) C->fw[j >> 6] |= 1ull << (j & 63u);
        C->nnib = (k - 1 + 3) / 4;
        C->rnib = (uint64_t *)calloc((size_t)C->nnib * 16u * 2u, sizeof(uint64_t));
        if (!C->rnib) return GFX_ERR_NOMEM;
        for (t = 0; t < C->nnib; t++) {
            for (v = 1; v < 16; v++) {
                uint64_t *e = C->rnib + ((size_t)t * 16u + v) * 2u;
                for (b = 0; b < 4; b++) {
                    const uint32_t row = 4u * t + b;
                    if (!((v >> b) & 1u) || row + 1 >= k) continue;   /* the high half has k-1 bits */
                    for (j = 0; j < k; j++)
                        if (C->red[(size_t)row * k + j]) e[j >> 6] ^= 1ull << (j & 63u);
                }
            }
        }
        C->clmul = cpu_has_pclmul();
        C->bin = 1;
    } else {
        if (p <= (1u << 16)) {
            C->pinv = (uint32_t *)malloc(sizeof(uint32_t) * p);
            if (!C->pinv) return GFX_ERR_NOMEM;
            C->pinv[0] = 0;
            C->pinv[1] = 1;
            for (i = 2; i < p; i++) C->pinv[i] = (uint32_t)((uint64_t)(p - p / i) * C->pinv[p % i] % p);
        }
#if GF_SSE2
        if (p < (1u << 15) && (uint64_t)k * (uint64_t)(p - 1) * (uint64_t)(p - 1) < (1ull << 32)) {
            C->k4 = (k + 3u) & ~3u;
            C->kp = (k + 1u) / 2u;
            C->khp = k / 2u;
            C->rr = (int32_t *)calloc((size_t)C->khp * C->k4, sizeof(int32_t));
            if (!C->rr) return GFX_ERR_NOMEM;
            for (i = 0; i < C->khp; i++) {
                for (j = 0; j < k; j++) {
                    uint32_t lo = C->red[(size_t)(2 * i) * k + j];
                    uint32_t hi = (2 * i + 1 < k - 1) ? C->red[(size_t)(2 * i + 1) * k + j] : 0;
                    C->rr[(size_t)i * C->k4 + j] = (int32_t)(lo | (hi << 16));
                }
            }
            C->simd = 1;
        }
#endif
        C->frob = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)k * k);
        if (!C->frob) return GFX_ERR_NOMEM;
        pk_x_pow_p(C, X1);
        pk_set_one(k, C->frob);
        memcpy(C->frob + k, X1, sizeof(uint32_t) * k);
        for (i = 2; i < k; i++) pk_mul(C, C->frob + (size_t)i * k, C->frob + (size_t)(i - 1) * k, X1);
#if GF_SSE2
        if (C->simd) {
            C->fr = (int32_t *)calloc((size_t)C->kp * C->k4, sizeof(int32_t));
            if (!C->fr) return GFX_ERR_NOMEM;
            for (i = 0; i < C->kp; i++) {
                for (j = 0; j < k; j++) {
                    uint32_t lo = C->frob[(size_t)(2 * i) * k + j];
                    uint32_t hi = (2 * i + 1 < k) ? C->frob[(size_t)(2 * i + 1) * k + j] : 0;
                    C->fr[(size_t)i * C->k4 + j] = (int32_t)(lo | (hi << 16));
                }
            }
        }
#endif
    }
    ctx_factor_qm1(C, F);
    return GFX_OK;
}

int gf_init(gf_field *F, uint32_t p, uint32_t k, const uint32_t *irr)
{
    uint32_t i;
    uint64_t q;
    int rc;
    if (!F) return GFX_ERR_ARG;
    memset(F, 0, sizeof *F);
    if (k < 1 || k > GF_MAX_K) return GFX_ERR_RANGE;
    if (p < 2 || !gfx_is_prime_u64(p)) return GFX_ERR_NOT_PRIME;
    if (k == 1) {
        /* SPEC 1.2: every monic linear modulus gives the same arithmetic; the field is stored with irr = x */
        if (irr) {
            if (irr[1] != 1) return GFX_ERR_REDUCIBLE;
            if (irr[0] >= p) return GFX_ERR_RANGE;
        }
        F->irr[0] = 0;
        F->irr[1] = 1;
    } else {
        if (!irr) return GFX_ERR_ARG;
        if (irr[k] != 1) return GFX_ERR_REDUCIBLE;
        for (i = 0; i < k; i++)
            if (irr[i] >= p) return GFX_ERR_RANGE;
        if (!poly_is_irreducible(p, k, irr)) return GFX_ERR_REDUCIBLE;
        memcpy(F->irr, irr, sizeof(uint32_t) * (k + 1));
    }
    F->p = p;
    F->k = k;
    F->q = gfx_ipow_u64(p, k, &q) ? q : 0;
    F->log2q = (double)k * log2((double)p);
    if (k == 1) {
        F->kind = GF_PRIME;
        F->w = 1;
        rc = build_prime(F);
    } else if (F->q != 0 && F->q <= GF_TABLE_MAX_Q) {
        F->kind = GF_TABLE;
        F->w = 1;
        rc = build_table(F);
    } else {
        F->kind = GF_POLY;
        F->w = k;
        rc = build_poly(F);
    }
    if (rc != GFX_OK) gf_free(F);
    return rc;
}

void gf_free(gf_field *F)
{
    if (!F) return;
    free(F->exp_tab);
    free(F->log_tab);
    free(F->zech_tab);
    free(F->inv_tab);
    ctx_free((gf_ctx *)F->poly_ctx);
    memset(F, 0, sizeof *F);
}

/* ------------------------------------------------------------------------------------------------
 * single-limb slow paths
 * ---------------------------------------------------------------------------------------------- */
uint32_t gf1_add_slow(const gf_field *F, uint32_t a, uint32_t b)
{
    uint32_t n, la, lb, d, z;
    if (F->p == 2) return a ^ b;
    if (F->kind == GF_PRIME) return addp(a, b, F->p);
    if (a == 0) return b;
    if (b == 0) return a;
    /* a + b = g^la (1 + g^(lb-la)) = g^(la + zech(lb - la)) */
    n = (uint32_t)F->q - 1;
    la = F->log_tab[a];
    lb = F->log_tab[b];
    d = (lb >= la) ? lb - la : lb + n - la;
    z = F->zech_tab[d];
    if (z == UINT32_MAX) return 0;            /* b = -a */
    return F->exp_tab[la + z];                /* la + z < 2n */
}

uint32_t gf1_neg_slow(const gf_field *F, uint32_t a)
{
    if (F->p == 2 || a == 0) return a;
    if (F->kind == GF_PRIME) return F->p - a;
    /* -1 = g^(n/2) for odd q, so -a = g^(log a + n/2) */
    return F->exp_tab[F->log_tab[a] + ((uint32_t)F->q - 1) / 2];
}

uint32_t gf1_inv_slow(const gf_field *F, uint32_t a)
{
    if (a == 0) return 0;
    if (F->kind == GF_TABLE) return F->exp_tab[((uint32_t)F->q - 1) - F->log_tab[a]];
    return gfp_inv(a, F->p);
}

/* ------------------------------------------------------------------------------------------------
 * element basics
 * ---------------------------------------------------------------------------------------------- */
void gf_set_zero(const gf_field *F, gf_limb *r) { memset(r, 0, sizeof(gf_limb) * F->w); }

void gf_set_one(const gf_field *F, gf_limb *r)
{
    memset(r, 0, sizeof(gf_limb) * F->w);
    r[0] = 1;
}

bool gf_is_zero(const gf_field *F, const gf_limb *a)
{
    uint32_t i;
    for (i = 0; i < F->w; i++)
        if (a[i]) return false;
    return true;
}

bool gf_is_one(const gf_field *F, const gf_limb *a)
{
    uint32_t i;
    if (a[0] != 1) return false;
    for (i = 1; i < F->w; i++)
        if (a[i]) return false;
    return true;
}

bool gf_equal(const gf_field *F, const gf_limb *a, const gf_limb *b)
{
    return memcmp(a, b, sizeof(gf_limb) * F->w) == 0;   /* representations are canonical */
}

void gf_copy(const gf_field *F, gf_limb *r, const gf_limb *a)
{
    if (r != a) memmove(r, a, sizeof(gf_limb) * F->w);
}

/* ------------------------------------------------------------------------------------------------
 * arithmetic
 * ---------------------------------------------------------------------------------------------- */
void gf_add(const gf_field *F, gf_limb *r, const gf_limb *a, const gf_limb *b)
{
    uint32_t i;
    if (F->kind != GF_POLY) { r[0] = gf1_add(F, a[0], b[0]); return; }
    if (F->p == 2) {
        for (i = 0; i < F->k; i++) r[i] = a[i] ^ b[i];
    } else {
        for (i = 0; i < F->k; i++) r[i] = addp(a[i], b[i], F->p);
    }
}

void gf_sub(const gf_field *F, gf_limb *r, const gf_limb *a, const gf_limb *b)
{
    uint32_t i;
    if (F->kind != GF_POLY) { r[0] = gf1_sub(F, a[0], b[0]); return; }
    if (F->p == 2) {
        for (i = 0; i < F->k; i++) r[i] = a[i] ^ b[i];
    } else {
        for (i = 0; i < F->k; i++) r[i] = subp(a[i], b[i], F->p);
    }
}

void gf_neg(const gf_field *F, gf_limb *r, const gf_limb *a)
{
    uint32_t i;
    if (F->kind != GF_POLY) { r[0] = gf1_neg(F, a[0]); return; }
    for (i = 0; i < F->k; i++) r[i] = (F->p == 2 || a[i] == 0) ? a[i] : F->p - a[i];
}

void gf_mul(const gf_field *F, gf_limb *r, const gf_limb *a, const gf_limb *b)
{
    if (F->kind != GF_POLY) { r[0] = gf1_mul(F, a[0], b[0]); return; }
    pk_mul((const gf_ctx *)F->poly_ctx, r, a, b);
}

void gf_sqr(const gf_field *F, gf_limb *r, const gf_limb *a)
{
    if (F->kind == GF_TABLE) {
        r[0] = a[0] ? F->exp_tab[2u * F->log_tab[a[0]]] : 0;
        return;
    }
    if (F->kind == GF_PRIME) { r[0] = gf1_mul(F, a[0], a[0]); return; }
    pk_sqr((const gf_ctx *)F->poly_ctx, r, a);
}

bool gf_inv(const gf_field *F, gf_limb *r, const gf_limb *a)
{
    if (F->kind != GF_POLY) {
        r[0] = gf1_inv(F, a[0]);
        return a[0] != 0;
    }
    return pk_inv((const gf_ctx *)F->poly_ctx, F->irr, r, a);   /* r = 0 and false for a == 0 */
}

/* e mod m for a multiword exponent (Horner over the words, base 2^64) */
static uint64_t exp_mod(const uint64_t *e, uint32_t nw, uint64_t m)
{
    uint64_t r = 0, two64 = (0u - m) % m;
    uint32_t i;
    if (m == 1) return 0;
    for (i = nw; i-- > 0; ) {
        uint64_t s = gfx_mulmod_u64(r, two64, m), t = e[i] % m, u = s + t;
        if (u < s || u >= m) u -= m;
        r = u;
    }
    return r;
}

static bool exp_is_zero(const uint64_t *e, uint32_t nw)
{
    uint32_t i;
    for (i = 0; i < nw; i++)
        if (e[i]) return false;
    return true;
}

void gf_pow(const gf_field *F, gf_limb *r, const gf_limb *a, const uint64_t *e, uint32_t e_words)
{
    if (!e || e_words == 0 || exp_is_zero(e, e_words)) { gf_set_one(F, r); return; }   /* a^0 = 1, also 0^0 */
    if (gf_is_zero(F, a)) { gf_set_zero(F, r); return; }
    switch (F->kind) {
    case GF_PRIME: {
        /* a^(p-1) = 1 for a != 0, so the exponent can be reduced mod p-1 */
        uint64_t x = exp_mod(e, e_words, (uint64_t)F->p - 1u);
        r[0] = (uint32_t)gfx_powmod_u64(a[0], x, F->p);
        return;
    }
    case GF_TABLE: {
        const uint64_t n = F->q - 1;
        const uint64_t x = exp_mod(e, e_words, n);
        r[0] = F->exp_tab[(uint64_t)F->log_tab[a[0]] * x % n];
        return;
    }
    default: {
        const gf_ctx *C = (const gf_ctx *)F->poly_ctx;
        if (C->qm1_known) {
            uint64_t x = exp_mod(e, e_words, C->qm1);
            if (x == 0) { gf_set_one(F, r); return; }
            pk_pow_words(C, r, a, &x, 1);
        } else {
            pk_pow_words(C, r, a, e, e_words);
        }
        return;
    }
    }
}

void gf_pow_u64(const gf_field *F, gf_limb *r, const gf_limb *a, uint64_t e)
{
    gf_pow(F, r, a, &e, 1);
}

void gf_frobenius(const gf_field *F, gf_limb *r, const gf_limb *a)
{
    switch (F->kind) {
    case GF_PRIME:
        r[0] = a[0];
        return;
    case GF_TABLE: {
        const uint64_t n = F->q - 1;
        r[0] = a[0] ? F->exp_tab[(uint64_t)F->log_tab[a[0]] * F->p % n] : 0;
        return;
    }
    default:
        pk_frob((const gf_ctx *)F->poly_ctx, r, a);
        return;
    }
}

/* ------------------------------------------------------------------------------------------------
 * conversions (SPEC 1.3)
 * ---------------------------------------------------------------------------------------------- */
void gf_from_u64(const gf_field *F, gf_limb *r, uint64_t v)
{
    if (F->kind != GF_POLY) {
        r[0] = (uint32_t)(v % F->q);
        return;
    }
    if (F->q) v %= F->q;
    digits_of_u64(v, F->p, F->k, r);   /* q == 0 means p^k > 2^64 > v: all digits fit */
}

bool gf_to_u64(const gf_field *F, const gf_limb *a, uint64_t *v)
{
    uint64_t x = 0;
    int i;
    if (F->kind != GF_POLY) {
        if (v) *v = a[0];
        return true;
    }
    i = (int)F->k - 1;
    while (i >= 0 && a[i] == 0) i--;
    for (; i >= 0; i--) {
        if (x > (UINT64_MAX - a[i]) / F->p) return false;
        x = x * F->p + a[i];
    }
    if (v) *v = x;
    return true;
}

void gf_to_digits(const gf_field *F, const gf_limb *a, uint32_t *digits)
{
    if (F->kind == GF_POLY) {
        memcpy(digits, a, sizeof(uint32_t) * F->k);
    } else if (F->kind == GF_PRIME) {
        digits[0] = a[0];
    } else if (F->p == 2) {
        uint32_t i;
        for (i = 0; i < F->k; i++) digits[i] = (a[0] >> i) & 1u;
    } else {
        digits_of_u64(a[0], F->p, F->k, digits);
    }
}

void gf_from_digits(const gf_field *F, gf_limb *r, const uint32_t *digits)
{
    const uint32_t p = F->p;
    uint32_t i;
    if (F->kind == GF_POLY) {
        for (i = 0; i < F->k; i++) r[i] = digits[i] >= p ? digits[i] % p : digits[i];
    } else if (F->kind == GF_PRIME) {
        r[0] = digits[0] >= p ? digits[0] % p : digits[0];
    } else {
        uint32_t v = 0;
        for (i = F->k; i-- > 0; ) v = v * p + (digits[i] >= p ? digits[i] % p : digits[i]);
        r[0] = v;
    }
}

uint32_t gf_canon_mod(const gf_field *F, const gf_limb *a, uint32_t m)
{
    uint64_t r = 0, pm;
    uint32_t i;
    if (m == 0) return 0;
    if (F->kind != GF_POLY) return a[0] % m;
    pm = F->p % m;
    for (i = F->k; i-- > 0; ) r = (r * pm + a[i]) % m;   /* r < m < 2^32: r * pm + a_i < 2^64 */
    return (uint32_t)r;
}

uint64_t gf_hash(const gf_field *F, const gf_limb *a)
{
    uint32_t d[GF_MAX_K], i;
    uint64_t h = 0xCBF29CE484222325ull;
    gf_to_digits(F, a, d);
    for (i = 0; i < F->k; i++) h = gfx_hash_mix(h, d[i]);
    return h;
}

/* ------------------------------------------------------------------------------------------------
 * text
 * ---------------------------------------------------------------------------------------------- */
typedef struct { char *buf; size_t n, len; } sbuf_t;

static void sb_puts(sbuf_t *s, const char *str)
{
    while (*str && s->len + 1 < s->n) s->buf[s->len++] = *str++;
    s->buf[s->len] = '\0';
}

static void sb_u64(sbuf_t *s, uint64_t v)
{
    char t[24];
    snprintf(t, sizeof t, "%llu", (unsigned long long)v);
    sb_puts(s, t);
}

int gf_format(const gf_field *F, const gf_limb *a, char *buf, size_t n, int style)
{
    sbuf_t s;
    uint32_t d[GF_MAX_K], i;
    uint64_t v;
    if (!buf || n == 0) return 0;
    s.buf = buf;
    s.n = n;
    s.len = 0;
    buf[0] = '\0';
    if (!F || !a) { sb_puts(&s, "?"); return (int)s.len; }

    if (style == 1) {
        static const char hx[] = "0123456789ABCDEF";
        if (F->p == 2) {
            /* bit i = coefficient of x^i; ceil(k/4) hex digits, zero padded */
            uint32_t nh = (F->k + 3u) / 4u, h;
            char t[2] = { 0, 0 };
            gf_to_digits(F, a, d);
            sb_puts(&s, "0x");
            for (h = nh; h-- > 0; ) {
                uint32_t nib = 0, b;
                for (b = 0; b < 4; b++)
                    if (4u * h + b < F->k && d[4u * h + b]) nib |= 1u << b;
                t[0] = hx[nib];
                sb_puts(&s, t);
            }
            return (int)s.len;
        }
        if (gf_to_u64(F, a, &v)) {
            char t[40];
            int width = F->q ? (int)((bitlen64(F->q - 1) + 3u) / 4u) : 1;
            snprintf(t, sizeof t, "0x%0*llX", width, (unsigned long long)v);
            sb_puts(&s, t);
            return (int)s.len;
        }
        style = 0;
    }
    if (style == 2) {
        bool first = true;
        gf_to_digits(F, a, d);
        for (i = F->k; i-- > 0; ) {
            if (!d[i]) continue;
            if (!first) sb_puts(&s, " + ");
            first = false;
            if (i == 0) {
                sb_u64(&s, d[i]);
            } else {
                if (d[i] != 1) sb_u64(&s, d[i]);
                sb_puts(&s, "x");
                if (i > 1) { sb_puts(&s, "^"); sb_u64(&s, i); }
            }
        }
        if (first) sb_puts(&s, "0");
        return (int)s.len;
    }
    /* style 0 */
    if (gf_to_u64(F, a, &v)) {
        sb_u64(&s, v);
    } else {
        gf_to_digits(F, a, d);
        sb_puts(&s, "[");
        for (i = 0; i < F->k; i++) {
            if (i) sb_puts(&s, ",");
            sb_u64(&s, d[i]);
        }
        sb_puts(&s, "]_");
        sb_u64(&s, F->p);
    }
    return (int)s.len;
}

/* ------------------------------------------------------------------------------------------------
 * structure (SPEC 1.8)
 * ---------------------------------------------------------------------------------------------- */
uint32_t gf_subfield_degree(const gf_field *F, const gf_limb *a)
{
    gf_limb cur[GF_MAX_K];
    uint32_t d;
    if (F->k == 1) return 1;
    gf_frobenius(F, cur, a);
    for (d = 1; d < F->k; d++) {
        if (F->k % d == 0 && gf_equal(F, cur, a)) return d;   /* cur = a^(p^d) */
        gf_frobenius(F, cur, cur);
    }
    return F->k;                                              /* a^(p^k) = a always */
}

uint64_t gf_mult_order(const gf_field *F, const gf_limb *a)
{
    const gf_ctx *C;
    gf_limb t[GF_MAX_K];
    uint64_t ord;
    uint32_t i;
    if (gf_is_zero(F, a)) return 0;
    if (F->kind == GF_TABLE) {
        /* a = g^l has order n / gcd(l, n) */
        const uint64_t n = F->q - 1;
        return n / gfx_gcd_u64(F->log_tab[a[0]], n);
    }
    C = (const gf_ctx *)F->poly_ctx;
    if (!C || !C->fac_known) return 0;
    /* start from q-1 and strip each prime while the power stays 1 */
    ord = C->qm1;
    for (i = 0; i < C->nfac; i++) {
        const uint64_t r = C->fac[i];
        while (ord % r == 0) {
            gf_pow_u64(F, t, a, ord / r);
            if (!gf_is_one(F, t)) break;
            ord /= r;
        }
    }
    return ord;
}
