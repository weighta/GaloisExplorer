/* poly.c - polynomials over GF(p): Rabin irreducibility, Gauss counting, enumeration, sampling, naming,
 * and the low-level residue arithmetic modulo a monic polynomial. SPEC 1.4 - 1.6.
 * Part of the Multi-Galois Field Explorer (MGFE).
 *
 * Coefficient arrays are indexed by power (f[0] = constant term). No mutable global state: every function is
 * thread-safe. Working storage lives on the stack (at most a few KB) except the k x k Frobenius matrix of the
 * irreducibility test for k > 32 (one malloc per test, with a malloc-free fallback).
 *
 * Exactness for any p < 2^32 (SPEC 1.7): coefficient products are < p^2 < 2^64.
 *   - p < 2^16: a product is < 2^32, so up to 2^32 of them can be summed in a uint64 before reducing.
 *     Every accumulator in this file receives at most 2k <= 256 products (< 2^40).
 *   - p >= 2^16: sums are accumulated with acc_add(), which folds a lost 2^64 carry back in as (2^64 mod p).
 */
#include "poly.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

/* ------------------------------------------------------------------------------------------------
 * word helpers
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

/* number of significant bits (0 for 0) */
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

/* ------------------------------------------------------------------------------------------------
 * arithmetic modulo a 32-bit prime
 * ---------------------------------------------------------------------------------------------- */
typedef struct {
    uint32_t p;
    int      big;    /* p >= 2^16: sums of products need carry folding */
    uint64_t bm;     /* Barrett constant floor((2^64 - 1) / p) */
    uint64_t c64;    /* 2^64 mod p */
} pmod_t;

static void pmod_init(pmod_t *M, uint32_t p)
{
    M->p = p;
    M->big = p >= (1u << 16);
    M->bm = UINT64_MAX / p;
    M->c64 = (0u - (uint64_t)p) % p;
}

/* x mod p for any 64-bit x. Barrett: with m = floor((2^64-1)/p) >= 2^64/p - 1 the estimate
 * floor(x*m / 2^64) is the true quotient or one less (x*m/2^64 > x/p - 1), so r < 2p before the correction. */
static inline uint32_t pm_red(const pmod_t *M, uint64_t x)
{
    uint64_t r = x - umulh64(x, M->bm) * M->p;
    return (uint32_t)(r >= M->p ? r - M->p : r);
}
static inline uint32_t pm_mul(const pmod_t *M, uint32_t a, uint32_t b) { return pm_red(M, (uint64_t)a * b); }
static inline uint32_t pm_add(uint32_t a, uint32_t b, uint32_t p)
{
    uint64_t s = (uint64_t)a + b;
    return (uint32_t)(s >= p ? s - p : s);
}
static inline uint32_t pm_sub(uint32_t a, uint32_t b, uint32_t p)
{
    return a >= b ? a - b : (uint32_t)((uint64_t)a + p - b);
}
/* acc + t, keeping the result congruent mod p when the 64-bit sum wraps: the lost 2^64 is re-added as
 * c64 = 2^64 mod p. After a wrap the low word is < t <= (p-1)^2, and (p-1)^2 + p < 2^64 for p < 2^32,
 * so adding c64 cannot wrap again. */
static inline uint64_t acc_add(uint64_t acc, uint64_t t, uint64_t c64)
{
    acc += t;
    if (acc < t) acc += c64;
    return acc;
}

uint32_t gfp_inv(uint32_t a, uint32_t p)
{
    /* extended Euclid on (p, a): t0*a == r0 (mod p) is kept invariant; |t| <= p so int64 never overflows */
    uint64_t r0 = p, r1;
    int64_t t0 = 0, t1 = 1;
    if (p < 2) return 0;
    r1 = a % p;
    if (r1 == 0) return 0;
    while (r1) {
        uint64_t q = r0 / r1, r2 = r0 - q * r1;
        int64_t t2 = t0 - (int64_t)q * t1;
        r0 = r1; r1 = r2;
        t0 = t1; t1 = t2;
    }
    /* r0 = gcd = 1 for prime p */
    if (t0 < 0) t0 += p;
    return (uint32_t)t0;
}

/* ------------------------------------------------------------------------------------------------
 * residues modulo a monic f of degree k
 * ---------------------------------------------------------------------------------------------- */
typedef struct {
    pmod_t   M;
    uint32_t k;
    uint32_t negf[GF_MAX_K];   /* x^k == sum_j negf[j] x^j (mod f), negf[j] = -f_j mod p */
} pmctx_t;

static void pmctx_init(pmctx_t *C, uint32_t p, uint32_t k, const uint32_t *f)
{
    uint32_t j;
    pmod_init(&C->M, p);
    C->k = k;
    for (j = 0; j < k; j++) {
        uint32_t c = f[j] >= p ? f[j] % p : f[j];
        C->negf[j] = c ? p - c : 0;
    }
}

/* c[0 .. 2k-2] = a*b, unreduced (each entry congruent mod p to the true coefficient) */
static void pm_poly_mul(const pmctx_t *C, const uint32_t *a, const uint32_t *b, uint64_t *c)
{
    const uint32_t k = C->k;
    uint32_t i, j;
    memset(c, 0, sizeof(uint64_t) * (2u * k - 1u));
    if (!C->M.big) {
        for (i = 0; i < k; i++) {
            const uint64_t ai = a[i];
            uint64_t *ci = c + i;
            if (!ai) continue;
            for (j = 0; j < k; j++) ci[j] += ai * b[j];
        }
    } else {
        const uint64_t c64 = C->M.c64;
        for (i = 0; i < k; i++) {
            const uint64_t ai = a[i];
            uint64_t *ci = c + i;
            if (!ai) continue;
            for (j = 0; j < k; j++) ci[j] = acc_add(ci[j], ai * b[j], c64);
        }
    }
}

/* c[0 .. 2k-2] = a^2 using a_i a_j = a_j a_i (about half the products of pm_poly_mul) */
static void pm_poly_sqr(const pmctx_t *C, const uint32_t *a, uint64_t *c)
{
    const uint32_t k = C->k;
    uint32_t i, j;
    memset(c, 0, sizeof(uint64_t) * (2u * k - 1u));
    if (!C->M.big) {
        for (i = 0; i < k; i++) {
            const uint64_t ai = a[i];
            uint64_t *ci = c + i;
            if (!ai) continue;
            for (j = i + 1; j < k; j++) ci[j] += ai * a[j];
        }
        for (i = 0; i + 1 < 2u * k; i++) c[i] <<= 1;             /* cross terms count twice: < k p^2 */
        for (i = 0; i < k; i++) c[2u * i] += (uint64_t)a[i] * a[i];
    } else {
        const uint64_t c64 = C->M.c64;
        for (i = 0; i < k; i++) {
            const uint64_t ai = a[i];
            uint64_t *ci = c + i;
            if (!ai) continue;
            for (j = i + 1; j < k; j++) {
                uint64_t t = ai * a[j];
                ci[j] = acc_add(acc_add(ci[j], t, c64), t, c64);
            }
        }
        for (i = 0; i < k; i++) c[2u * i] = acc_add(c[2u * i], (uint64_t)a[i] * a[i], c64);
    }
}

/* Reduce the unreduced product c[0 .. 2k-2] modulo f into out[0 .. k-1] (c is destroyed).
 * Top-down: x^i = x^(i-k) x^k == x^(i-k) * sum_j negf_j x^j, which only touches lower powers. */
static void pm_poly_reduce(const pmctx_t *C, uint64_t *c, uint32_t *out)
{
    const uint32_t k = C->k;
    uint32_t i, j;
    for (i = 2u * k - 1u; i-- > k; ) {
        uint64_t t = pm_red(&C->M, c[i]);
        uint64_t *d = c + (i - k);
        if (!t) continue;
        if (!C->M.big) {
            for (j = 0; j < k; j++) d[j] += t * C->negf[j];
        } else {
            for (j = 0; j < k; j++) d[j] = acc_add(d[j], t * C->negf[j], C->M.c64);
        }
    }
    for (j = 0; j < k; j++) out[j] = pm_red(&C->M, c[j]);
}

/* out = a * x mod f (out may alias a). Also correct for k == 1: x == -f_0. */
static void pm_mulx(const pmctx_t *C, const uint32_t *a, uint32_t *out)
{
    const uint32_t k = C->k, p = C->M.p, top = a[k - 1];
    uint32_t j;
    for (j = k - 1; j >= 1; j--) out[j] = pm_add(a[j - 1], pm_mul(&C->M, top, C->negf[j]), p);
    out[0] = pm_mul(&C->M, top, C->negf[0]);
}

static void pm_set_one(uint32_t k, uint32_t *r)
{
    memset(r, 0, sizeof(uint32_t) * k);
    r[0] = 1;
}

static bool pm_is_one(uint32_t k, const uint32_t *r)
{
    uint32_t j;
    if (r[0] != 1) return false;
    for (j = 1; j < k; j++)
        if (r[j]) return false;
    return true;
}

/* out = x^e mod f, left-to-right binary; multiplying by x is a cheap shift */
static void pm_powx(const pmctx_t *C, uint64_t e, uint32_t *out, uint64_t *scratch)
{
    int b;
    pm_set_one(C->k, out);
    if (!e) return;
    for (b = (int)bitlen64(e) - 1; b >= 0; b--) {
        if (!pm_is_one(C->k, out)) {
            pm_poly_sqr(C, out, scratch);
            pm_poly_reduce(C, scratch, out);
        }
        if ((e >> b) & 1u) pm_mulx(C, out, out);
    }
}

/* out = a^e mod f (out may alias a) */
static void pm_pow(const pmctx_t *C, const uint32_t *a, uint64_t e, uint32_t *out, uint64_t *scratch)
{
    uint32_t base[GF_MAX_K];
    int b;
    memcpy(base, a, sizeof(uint32_t) * C->k);
    pm_set_one(C->k, out);
    for (b = (int)bitlen64(e) - 1; b >= 0; b--) {
        pm_poly_sqr(C, out, scratch);
        pm_poly_reduce(C, scratch, out);
        if ((e >> b) & 1u) {
            pm_poly_mul(C, out, base, scratch);
            pm_poly_reduce(C, scratch, out);
        }
    }
}

static int poly_deg(const uint32_t *a, int n)   /* degree of a[0..n-1], -1 for zero */
{
    while (n > 0 && a[n - 1] == 0) n--;
    return n - 1;
}

/* gcd(f, g) == 1 ? f monic of degree k, g of degree < k. Plain Euclid in GF(p)[x]. */
static bool pm_coprime(const pmod_t *M, uint32_t k, const uint32_t *f, const uint32_t *g)
{
    uint32_t A[GF_MAX_K + 1], B[GF_MAX_K + 1];
    uint32_t *a = A, *b = B, *t;
    const uint32_t p = M->p;
    int da = (int)k, db, dt, j;
    memcpy(A, f, sizeof(uint32_t) * (k + 1));
    memcpy(B, g, sizeof(uint32_t) * k);
    B[k] = 0;
    db = poly_deg(B, (int)k);
    if (db < 0) return false;                    /* gcd(f, 0) = f */
    for (;;) {
        uint32_t inv;
        if (db == 0) return true;                /* nonzero constant divisor: gcd is 1 */
        inv = gfp_inv(b[db], p);
        while (da >= db) {                       /* a <- a mod b */
            uint32_t c = pm_mul(M, a[da], inv);
            int sh = da - db;
            for (j = 0; j <= db; j++) a[sh + j] = pm_sub(a[sh + j], pm_mul(M, c, b[j]), p);
            while (da >= 0 && a[da] == 0) da--;
        }
        if (da < 0) return false;                /* b | a: gcd = b, degree >= 1 */
        t = a; a = b; b = t;
        dt = da; da = db; db = dt;
    }
}

/* distinct prime divisors of k (k <= 128 has at most 3) */
static uint32_t small_prime_divisors(uint32_t k, uint32_t *out)
{
    uint32_t n = 0, d;
    for (d = 2; d * d <= k; d++) {
        if (k % d == 0) {
            out[n++] = d;
            while (k % d == 0) k /= d;
        }
    }
    if (k > 1) out[n++] = k;
    return n;
}

static bool is_rabin_index(uint32_t k, uint32_t i, const uint32_t *pr, uint32_t npr)
{
    uint32_t t;
    for (t = 0; t < npr; t++)
        if (k / pr[t] == i) return true;
    return false;
}

/* ------------------------------------------------------------------------------------------------
 * Rabin's test (SPEC 1.6): f irreducible  <=>  x^(p^k) == x (mod f)  and  gcd(x^(p^(k/r)) - x, f) = 1 for every
 * prime r | k. X_i = x^(p^i) mod f is obtained by iterating the Frobenius map X -> X^p.
 * ---------------------------------------------------------------------------------------------- */

/* --- p = 2, k <= 63: residues are bit masks in one word --- */
static inline uint64_t spread32(uint64_t x)    /* x < 2^32: bit i -> bit 2i (squaring in GF(2)[x]) */
{
    x = (x | (x << 16)) & 0x0000FFFF0000FFFFull;
    x = (x | (x << 8)) & 0x00FF00FF00FF00FFull;
    x = (x | (x << 4)) & 0x0F0F0F0F0F0F0F0Full;
    x = (x | (x << 2)) & 0x3333333333333333ull;
    x = (x | (x << 1)) & 0x5555555555555555ull;
    return x;
}

/* (hi:lo), degree <= 2k-2, reduced modulo x^k + fl (fl = low k bits of f) */
static uint64_t gf2_reduce(uint64_t hi, uint64_t lo, uint64_t fl, uint32_t k)
{
    int i;
    for (i = (int)(2u * k) - 2; i >= (int)k; i--) {
        uint64_t bit = (i >= 64) ? (hi >> (i - 64)) & 1u : (lo >> i) & 1u;
        if (bit) {
            uint32_t s = (uint32_t)i - k;                       /* x^i = x^s x^k == x^s fl */
            if (i >= 64) hi ^= 1ull << (i - 64); else lo ^= 1ull << i;
            lo ^= fl << s;
            if (s) hi ^= fl >> (64u - s);
        }
    }
    return lo;
}

static uint64_t gf2_gcd(uint64_t a, uint64_t b)
{
    while (b) {
        uint32_t db = bitlen64(b), da;
        uint64_t t;
        while ((da = bitlen64(a)) >= db) a ^= b << (da - db);
        t = a; a = b; b = t;
    }
    return a;
}

static bool rabin_gf2(uint32_t k, const uint32_t *f)
{
    uint64_t fl = 0, F, X = 2;                                  /* X = x */
    uint32_t pr[8], npr, i;
    for (i = 0; i < k; i++)
        if (f[i] & 1u) fl |= 1ull << i;
    F = fl | (1ull << k);
    npr = small_prime_divisors(k, pr);
    for (i = 1; i <= k; i++) {
        X = gf2_reduce(spread32(X >> 32), spread32(X & 0xFFFFFFFFull), fl, k);   /* X_i = X_{i-1}^2 */
        if (i == k) return X == 2;
        if (is_rabin_index(k, i, pr, npr) && gf2_gcd(F, X ^ 2u) != 1) return false;
    }
    return false;
}

/* --- general p (and p = 2 with k >= 64) --- */
static bool rabin_generic(uint32_t p, uint32_t k, const uint32_t *f)
{
    pmctx_t C;
    uint64_t scratch[2 * GF_MAX_K];
    uint32_t X1[GF_MAX_K], cur[GF_MAX_K], nxt[GF_MAX_K], T[GF_MAX_K];
    uint32_t qstack[32 * 32];
    uint32_t *Q = NULL;
    uint32_t pr[8], npr, i, j;
    bool result = false;

    pmctx_init(&C, p, k, f);
    npr = small_prime_divisors(k, pr);

    pm_powx(&C, p, X1, scratch);                     /* X_1 = x^p mod f by square-and-multiply */
    /* Necessary for k >= 2: no root in GF(p), i.e. gcd(x^p - x, f) = 1. This is also Rabin's condition for
     * i = 1 when k is prime. Most reducible candidates fail here, before the expensive part. */
    memcpy(T, X1, sizeof(uint32_t) * k);
    T[1] = pm_sub(T[1], 1, p);
    if (!pm_coprime(&C.M, k, f, T)) return false;
    if (k <= 3) return true;                         /* a reducible f of degree 2 or 3 has a linear factor */

    /* The Frobenius map g -> g^p is GF(p)-linear on GF(p)[x]/(f) (the ring has characteristic p and c^p = c for
     * c in GF(p)), so g^p = sum_j g_j (x^p)^j. With the rows Q_j = (x^p)^j mod f one Frobenius step costs one
     * k x k matrix-vector product instead of ~2 log2(p) polynomial multiplications. For p = 2 plain squaring
     * is cheaper than building Q. */
    if (p > 2) {
        Q = (k <= 32) ? qstack : (uint32_t *)malloc(sizeof(uint32_t) * k * k);
        /* if malloc fails, fall back to square-and-multiply below (same result, slower) */
    }
    if (Q) {
        pm_set_one(k, Q);
        memcpy(Q + k, X1, sizeof(uint32_t) * k);
        for (j = 2; j < k; j++) {
            pm_poly_mul(&C, Q + (size_t)(j - 1) * k, X1, scratch);
            pm_poly_reduce(&C, scratch, Q + (size_t)j * k);
        }
    }

    memcpy(cur, X1, sizeof(uint32_t) * k);           /* cur = X_i, i = 1 */
    for (i = 1; i < k; i++) {
        if (i > 1 && is_rabin_index(k, i, pr, npr)) {
            memcpy(T, cur, sizeof(uint32_t) * k);
            T[1] = pm_sub(T[1], 1, p);
            if (!pm_coprime(&C.M, k, f, T)) goto done;
        }
        if (Q) {
            /* nxt = sum_j cur_j Q_j  (Frobenius) */
            memset(scratch, 0, sizeof(uint64_t) * k);
            for (j = 0; j < k; j++) {
                const uint64_t cj = cur[j];
                const uint32_t *row = Q + (size_t)j * k;
                uint32_t t;
                if (!cj) continue;
                if (!C.M.big) {
                    for (t = 0; t < k; t++) scratch[t] += cj * row[t];
                } else {
                    for (t = 0; t < k; t++) scratch[t] = acc_add(scratch[t], cj * row[t], C.M.c64);
                }
            }
            for (j = 0; j < k; j++) nxt[j] = pm_red(&C.M, scratch[j]);
        } else {
            pm_pow(&C, cur, p, nxt, scratch);
        }
        memcpy(cur, nxt, sizeof(uint32_t) * k);
    }
    /* cur = X_k: irreducible iff X_k == x */
    result = (cur[1] == 1);
    for (j = 0; j < k && result; j++)
        if (j != 1 && cur[j]) result = false;
done:
    if (Q && Q != qstack) free(Q);
    return result;
}

bool poly_is_irreducible(uint32_t p, uint32_t k, const uint32_t *f)
{
    uint32_t i;
    if (!f || p < 2 || k == 0 || k > GF_MAX_K) return false;
    if (f[k] != 1) return false;
    for (i = 0; i < k; i++)
        if (f[i] >= p) return false;
    if (k == 1) return true;                      /* every monic linear polynomial is irreducible */
    if (f[0] == 0) return false;                  /* x | f */
    if (p <= 97) {
        /* pre-filter: no root in GF(p) (Horner at every a != 0; a = 0 is f_0 != 0) */
        uint32_t a;
        for (a = 1; a < p; a++) {
            uint32_t v = 1;
            int t;
            for (t = (int)k - 1; t >= 0; t--) v = (v * a + f[t]) % p;
            if (v == 0) return false;
        }
        if (k <= 3) return true;                  /* degree 2 or 3 without a root */
    }
    if (p == 2 && k <= 63) return rabin_gf2(k, f);
    return rabin_generic(p, k, f);
}

/* ------------------------------------------------------------------------------------------------
 * low-level public residue arithmetic
 * ---------------------------------------------------------------------------------------------- */
void polymod_mul(uint32_t p, uint32_t k, const uint32_t *f, const uint32_t *a, const uint32_t *b,
                 uint32_t *out, uint64_t *scratch)
{
    pmctx_t C;
    if (k == 0 || p < 2 || !f || !a || !b || !out || !scratch) return;
    pmctx_init(&C, p, k, f);
    pm_poly_mul(&C, a, b, scratch);               /* reads a, b completely before out is written */
    pm_poly_reduce(&C, scratch, out);
}

bool polymod_inv(uint32_t p, uint32_t k, const uint32_t *f, const uint32_t *a, uint32_t *out)
{
    /* Extended Euclid on (f, a) keeping r_i == s_i * a (mod f). Reduction is done one leading term at a time,
     * so no quotient polynomial is stored. While deg r1 >= 1 every s has degree < k, so k+1 entries suffice. */
    uint32_t R0[GF_MAX_K + 1], R1[GF_MAX_K + 1], S0[GF_MAX_K + 1], S1[GF_MAX_K + 1];
    uint32_t *r0 = R0, *r1 = R1, *s0 = S0, *s1 = S1, *t;
    pmod_t M;
    int d0, d1, ds0, ds1, dt, j;
    uint32_t ci;

    if (!out) return false;
    if (k == 0 || p < 2 || !f || !a) return false;
    pmod_init(&M, p);
    for (j = 0; j <= (int)k; j++) R0[j] = f[j] >= p ? f[j] % p : f[j];
    for (j = 0; j < (int)k; j++) R1[j] = a[j] >= p ? a[j] % p : a[j];
    R1[k] = 0;
    d0 = (int)k;
    d1 = poly_deg(R1, (int)k);
    if (d1 < 0) { memset(out, 0, sizeof(uint32_t) * k); return false; }
    memset(S0, 0, sizeof S0);
    memset(S1, 0, sizeof S1);
    S1[0] = 1;
    ds0 = -1; ds1 = 0;

    while (d1 > 0) {
        uint32_t inv = gfp_inv(r1[d1], p);
        while (d0 >= d1) {
            uint32_t c = pm_mul(&M, r0[d0], inv);   /* lc(r0) / lc(r1) */
            int sh = d0 - d1;
            for (j = 0; j <= d1; j++) r0[sh + j] = pm_sub(r0[sh + j], pm_mul(&M, c, r1[j]), p);
            for (j = 0; j <= ds1; j++) s0[sh + j] = pm_sub(s0[sh + j], pm_mul(&M, c, s1[j]), p);
            if (sh + ds1 > ds0) ds0 = sh + ds1;
            while (d0 >= 0 && r0[d0] == 0) d0--;
        }
        t = r0; r0 = r1; r1 = t;
        t = s0; s0 = s1; s1 = t;
        dt = d0; d0 = d1; d1 = dt;
        dt = ds0; ds0 = ds1; ds1 = dt;
    }
    if (d1 < 0) {                                  /* gcd(a, f) has degree >= 1: no inverse (f reducible) */
        memset(out, 0, sizeof(uint32_t) * k);
        return false;
    }
    /* r1 is a nonzero constant c with s1 * a == c (mod f) */
    ci = gfp_inv(r1[0], p);
    for (j = 0; j < (int)k; j++) out[j] = (j <= ds1) ? pm_mul(&M, s1[j], ci) : 0;
    return true;
}

/* ------------------------------------------------------------------------------------------------
 * counting (SPEC 1.5): N_p(k) = (1/k) sum_{d | k} mu(d) p^(k/d)
 * ---------------------------------------------------------------------------------------------- */
typedef struct { uint64_t lo, hi; } u128_t;

static bool u128_mul_u64(u128_t *a, uint64_t m)    /* a *= m, false on overflow */
{
    uint64_t h1, l1, h2, l2, hi;
    l1 = a->lo * m; h1 = umulh64(a->lo, m);
    l2 = a->hi * m; h2 = umulh64(a->hi, m);
    if (h2) return false;
    hi = h1 + l2;
    if (hi < h1) return false;
    a->lo = l1;
    a->hi = hi;
    return true;
}

static bool u128_add(u128_t *a, u128_t b)          /* a += b, false on overflow */
{
    uint64_t lo = a->lo + b.lo, carry = lo < b.lo, hi = a->hi + b.hi;
    bool ovf = hi < b.hi;
    uint64_t hi2 = hi + carry;
    if (hi2 < hi) ovf = true;
    a->lo = lo;
    a->hi = hi2;
    return !ovf;
}

static void u128_sub(u128_t *a, u128_t b)          /* a -= b, a >= b */
{
    uint64_t borrow = a->lo < b.lo;
    a->lo -= b.lo;
    a->hi = a->hi - b.hi - borrow;
}

static void u128_div_u32(u128_t *a, uint32_t d)    /* a /= d */
{
    uint64_t qhi = a->hi / d, r = a->hi % d, t, q1, q0;
    t = (r << 32) | (a->lo >> 32);                  /* r < d < 2^32: no overflow, quotient digit < 2^32 */
    q1 = t / d; r = t % d;
    t = (r << 32) | (a->lo & 0xFFFFFFFFull);
    q0 = t / d;
    a->hi = qhi;
    a->lo = (q1 << 32) | q0;
}

bool poly_count_irreducible(uint32_t p, uint32_t k, uint64_t *exact, double *log10_count)
{
    uint32_t divs[64], nd, i;
    u128_t pos = { 0, 0 }, neg = { 0, 0 };
    bool ok = true;
    double lp, corr = 0.0, lg;

    if (p < 2 || k == 0) {
        if (log10_count) *log10_count = -HUGE_VAL;
        if (exact) *exact = 0;
        return p >= 2;                            /* k = 0: exactly 0 irreducibles of degree 0 */
    }
    nd = gfx_divisors_u32(k, divs, 64);
    lp = log10((double)p);
    for (i = 0; i < nd; i++) {
        uint32_t d = divs[i], e = k / d, t;
        int mu = gfx_moebius_u32(d);
        if (!mu) continue;
        /* relative size of the term against p^k, for an accurate log10 when the exact value is unavailable */
        if (d > 1) corr += (double)mu * pow(10.0, ((double)e - (double)k) * lp);
        if (ok) {
            u128_t term = { 1, 0 };
            for (t = 0; t < e && ok; t++) ok = u128_mul_u64(&term, p);
            if (ok) ok = u128_add(mu > 0 ? &pos : &neg, term);
        }
    }
    lg = (double)k * lp + log1p(corr) / log(10.0) - log10((double)k);
    if (ok) {
        u128_sub(&pos, neg);                      /* the sum is positive */
        u128_div_u32(&pos, k);                    /* exact by Gauss's theorem */
        if (pos.hi == 0) {
            if (exact) *exact = pos.lo;
            if (log10_count) *log10_count = log10((double)pos.lo);
            return true;
        }
    }
    if (log10_count) *log10_count = lg;
    return false;
}

/* ------------------------------------------------------------------------------------------------
 * enumeration in increasing code order
 * ---------------------------------------------------------------------------------------------- */
void poly_iter_init(poly_iter *it, uint32_t p, uint32_t k)
{
    if (!it) return;
    memset(it, 0, sizeof *it);
    it->p = p;
    it->k = k;
    it->done = (p < 2 || k == 0 || k > GF_MAX_K);
    if (!it->done) it->cur[k] = 1;                /* start at x^k (code p^k), before every candidate */
}

/* Advance the odometer f_0 (lowest digit) .. f_{k-1}; f_0 only takes the values 1..p-1 because x | f
 * otherwise. Returns false when every candidate has been visited. */
static bool iter_advance(poly_iter *it)
{
    const uint32_t p = it->p, k = it->k;
    uint32_t i;
    if (!it->started) {
        it->started = true;
        it->cur[0] = 1;
        for (i = 1; i < k; i++) it->cur[i] = 0;
        return true;
    }
    if (++it->cur[0] < p) return true;
    it->cur[0] = 1;
    for (i = 1; i < k; i++) {
        if (++it->cur[i] < p) return true;
        it->cur[i] = 0;
    }
    return false;
}

bool poly_iter_next(poly_iter *it, uint32_t *f_out)
{
    if (!it || it->done) return false;
    if (it->k == 1) {                              /* SPEC 1.2: GF(p) has exactly one solar system, "x" */
        it->started = true;
        it->done = true;
        it->cur[0] = 0;
        it->cur[1] = 1;
        if (f_out) { f_out[0] = 0; f_out[1] = 1; }
        return true;
    }
    for (;;) {
        if (!iter_advance(it)) {
            it->done = true;
            return false;
        }
        if (poly_is_irreducible(it->p, it->k, it->cur)) {
            if (f_out) memcpy(f_out, it->cur, sizeof(uint32_t) * (it->k + 1));
            return true;
        }
    }
}

/* ------------------------------------------------------------------------------------------------
 * deterministic sampling
 *
 * Candidates are the monic f with f_0 != 0: M = (p-1) p^(k-1) of them, numbered by
 * index = (f_0 - 1) + (p-1) * (f_1 + p f_2 + ... ). When M fits in 64 bits the sampler walks a keyed
 * pseudo-random permutation of [0, 2^b) (b = bits of M-1) and skips values >= M ("cycle walking"), so no
 * candidate is ever tested twice and the accepted irreducibles are all distinct until the space is
 * exhausted. When M >= 2^64 candidates are drawn independently at random (repeats are then impossible in
 * practice: there are more than 2^64 / k irreducibles).
 * In permutation mode `state` holds the key (fixed) and `tries` the permutation position; in random mode
 * `state` is the splitmix64 state and `tries` counts candidates.
 * ---------------------------------------------------------------------------------------------- */
static bool sampler_space(uint32_t p, uint32_t k, uint64_t *M)
{
    uint64_t m = p - 1u;
    uint32_t i;
    for (i = 1; i < k; i++) {
        if (m > UINT64_MAX / p) return false;
        m *= p;
    }
    *M = m;
    return true;
}

/* keyed bijection of [0, 2^b): every step (xor/add a key, multiply by an odd constant, x ^= x >> s with s >= 1)
 * is invertible modulo 2^b */
static uint64_t perm_bits(uint64_t x, uint64_t k1, uint64_t k2, uint32_t b)
{
    const uint64_t mask = (b >= 64) ? UINT64_MAX : ((1ull << b) - 1u);
    const uint32_t s = (b + 1u) / 2u;
    x = (x ^ k1) & mask;
    x = (x * 0x9E3779B97F4A7C15ull) & mask;
    x ^= x >> s;
    x = (x + k2) & mask;
    x = (x * 0xBF58476D1CE4E5B9ull) & mask;
    x ^= x >> s;
    x = (x * 0x94D049BB133111EBull) & mask;
    x ^= x >> s;
    return x;
}

static void index_to_poly(uint64_t idx, uint32_t p, uint32_t k, uint32_t *f)
{
    uint32_t j;
    f[0] = 1u + (uint32_t)(idx % (p - 1u));
    idx /= (p - 1u);
    for (j = 1; j < k; j++) {
        f[j] = (uint32_t)(idx % p);
        idx /= p;
    }
    f[k] = 1;
}

void poly_sampler_init(poly_sampler *s, uint32_t p, uint32_t k, uint64_t seed)
{
    uint64_t h = 0xCBF29CE484222325ull;
    if (!s) return;
    h = gfx_hash_mix(h, p);
    h = gfx_hash_mix(h, k);
    h = gfx_hash_mix(h, seed);
    s->p = p;
    s->k = k;
    s->state = h;
    s->tries = 0;
}

/* the next candidate of the sequence (k >= 2), untested; false when the permutation is exhausted. The permutation
 * mode skips the values >= M without counting them against the caller's budget (the caller's loop of
 * poly_sampler_next counts every position, so `skipped` reports how many positions this call consumed). */
static bool sampler_candidate(poly_sampler *s, uint32_t *cand, uint64_t *positions)
{
    const uint32_t p = s->p, k = s->k;
    uint64_t M, used = 0;
    uint32_t j;
    if (sampler_space(p, k, &M)) {
        const uint32_t b = (M > 1) ? bitlen64(M - 1) : 1u;
        const uint64_t total = (b >= 64) ? UINT64_MAX : (1ull << b);
        uint64_t st = s->state, k1 = gfx_splitmix64(&st), k2 = gfx_splitmix64(&st);
        while (s->tries < total) {
            const uint64_t y = perm_bits(s->tries++, k1, k2, b);
            used++;
            if (y >= M) continue;
            index_to_poly(y, p, k, cand);
            if (positions) *positions = used;
            return true;
        }
        if (positions) *positions = used;
        return false;                              /* every candidate visited */
    }
    cand[0] = 1u + (uint32_t)gfx_rand_below(&s->state, p - 1u);
    for (j = 1; j < k; j++) cand[j] = (uint32_t)gfx_rand_below(&s->state, p);
    cand[k] = 1;
    s->tries++;
    if (positions) *positions = 1;
    return true;
}

bool poly_sampler_candidate(poly_sampler *s, uint32_t *cand)
{
    if (!s || !cand || s->p < 2 || s->k == 0 || s->k > GF_MAX_K) return false;
    if (s->k == 1) {
        cand[0] = 0;
        cand[1] = 1;
        s->tries++;
        return true;
    }
    return sampler_candidate(s, cand, NULL);
}

bool poly_sampler_next(poly_sampler *s, uint32_t *f_out)
{
    uint32_t cand[GF_MAX_K + 1];
    uint32_t p, k;
    uint64_t budget;
    if (!s || !f_out) return false;
    p = s->p;
    k = s->k;
    if (p < 2 || k == 0 || k > GF_MAX_K) return false;
    if (k == 1) {                                  /* SPEC 1.2 convention: the single solar system "x" */
        f_out[0] = 0;
        f_out[1] = 1;
        s->tries++;
        return true;
    }
    budget = 1000000ull + 10000ull * k;            /* guards against an endless loop (e.g. p not prime) */
    for (;;) {
        uint64_t used = 0;
        const bool got = sampler_candidate(s, cand, &used);
        /* every position (also a skipped one of the permutation) counts against the budget, as before */
        if (used > budget) return false;
        budget -= used;
        if (!got) return false;
        if (poly_is_irreducible(p, k, cand)) {
            memcpy(f_out, cand, sizeof(uint32_t) * (k + 1));
            return true;
        }
        if (budget == 0) return false;
    }
}

/* ------------------------------------------------------------------------------------------------
 * names (SPEC 1.4)
 * ---------------------------------------------------------------------------------------------- */
typedef struct { char *buf; size_t n, len; } sbuf_t;

static void sb_init(sbuf_t *s, char *buf, size_t n)
{
    s->buf = buf;
    s->n = n;
    s->len = 0;
    if (buf && n) buf[0] = '\0';
}

static void sb_puts(sbuf_t *s, const char *str)
{
    if (!s->buf || !s->n) return;
    while (*str && s->len + 1 < s->n) s->buf[s->len++] = *str++;
    s->buf[s->len] = '\0';
}

static void sb_u64(sbuf_t *s, uint64_t v)
{
    char t[24];
    snprintf(t, sizeof t, "%llu", (unsigned long long)v);
    sb_puts(s, t);
}

void poly_format(uint32_t p, uint32_t k, const uint32_t *f, char *buf, size_t n)
{
    sbuf_t s;
    bool first = true;
    uint32_t i;
    (void)p;
    if (!buf || !n) return;
    sb_init(&s, buf, n);
    if (!f) { sb_puts(&s, "?"); return; }
    for (i = k + 1; i-- > 0; ) {
        uint32_t c = f[i];
        if (!c) continue;
        if (!first) sb_puts(&s, " + ");
        first = false;
        if (i == 0) {
            sb_u64(&s, c);
        } else {
            if (c != 1) sb_u64(&s, c);
            sb_puts(&s, "x");
            if (i > 1) { sb_puts(&s, "^"); sb_u64(&s, i); }
        }
    }
    if (first) sb_puts(&s, "0");
}

bool poly_code_u64(uint32_t p, uint32_t k, const uint32_t *f, uint64_t *code)
{
    uint64_t v = 0;
    uint32_t i;
    if (!f || p < 2) return false;
    for (i = k + 1; i-- > 0; ) {                  /* Horner from the leading coefficient */
        if (v > (UINT64_MAX - f[i]) / p) return false;
        v = v * p + f[i];
    }
    if (code) *code = v;
    return true;
}

void poly_label(uint32_t p, uint32_t k, const uint32_t *f, char *buf, size_t n)
{
    poly_label_fmt(p, k, f, GFX_NUMFMT_DEC, buf, n);
}

void poly_label_fmt(uint32_t p, uint32_t k, const uint32_t *f, int fmt, char *buf, size_t n)
{
    uint64_t code;
    if (!buf || !n) return;
    if (!f) { snprintf(buf, n, "?"); return; }
    if (poly_code_u64(p, k, f, &code)) {
        if (p == 2 && fmt == GFX_NUMFMT_HEX) snprintf(buf, n, "0x%llX", (unsigned long long)code);
        else snprintf(buf, n, "%llu", (unsigned long long)code);
    } else {
        /* stable hash label: h = mix over (p, k, f_0 .. f_k), folded to 32 bits */
        uint64_t h = 0xCBF29CE484222325ull;
        uint32_t i;
        h = gfx_hash_mix(h, p);
        h = gfx_hash_mix(h, k);
        for (i = 0; i <= k; i++) h = gfx_hash_mix(h, f[i]);
        snprintf(buf, n, "f#%08X", (unsigned)(uint32_t)(h ^ (h >> 32)));
    }
}

/* ------------------------------------------------------------------------------------------------
 * parsing
 * ---------------------------------------------------------------------------------------------- */
#define BN_LIMBS 132   /* > 32 * 129 bits: any code of a degree <= GF_MAX_K polynomial with p < 2^32 */

static int is_space_c(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* integer code in base 10 or 16 -> base-p digits (constant first) */
static int parse_code(uint32_t p, const char *s, const char *e, uint32_t base, uint32_t *coef, uint32_t *k_out)
{
    uint32_t bn[BN_LIMBS];
    uint32_t nl = 0, i, nd = 0;
    if (s == e) return GFX_ERR_PARSE;
    for (; s < e; s++) {
        int v = hexval((unsigned char)*s);
        uint64_t carry;
        if (v < 0 || (uint32_t)v >= base) return GFX_ERR_PARSE;
        carry = (uint64_t)v;
        for (i = 0; i < nl; i++) {                  /* bn = bn * base + v */
            uint64_t t = (uint64_t)bn[i] * base + carry;
            bn[i] = (uint32_t)t;
            carry = t >> 32;
        }
        if (carry) {
            if (nl == BN_LIMBS) return GFX_ERR_RANGE;
            bn[nl++] = (uint32_t)carry;
        }
    }
    while (nl > 0) {                                /* repeated division by p */
        uint64_t r = 0;
        for (i = nl; i-- > 0; ) {
            uint64_t cur = (r << 32) | bn[i];
            bn[i] = (uint32_t)(cur / p);
            r = cur % p;
        }
        while (nl > 0 && bn[nl - 1] == 0) nl--;
        if (nd > GF_MAX_K) return GFX_ERR_RANGE;
        coef[nd++] = (uint32_t)r;
    }
    if (nd < 2) return GFX_ERR_RANGE;               /* constant: degree < 1 */
    if (coef[nd - 1] != 1) return GFX_ERR_REDUCIBLE; /* not monic */
    *k_out = nd - 1;
    return GFX_OK;
}

/* "1,2,0,1", "1 2 0 1", "[1, 2, 0, 1]": coefficients constant first */
static int parse_list(uint32_t p, const char *s, const char *e, uint32_t *coef, uint32_t *k_out)
{
    uint32_t n = 0;
    if (e - s >= 2 && ((*s == '[' && e[-1] == ']') || (*s == '{' && e[-1] == '}') || (*s == '(' && e[-1] == ')'))) {
        s++;
        e--;
    }
    while (s < e) {
        uint64_t v = 0;
        int neg = 0, nd = 0;
        while (s < e && (is_space_c((unsigned char)*s) || *s == ',' || *s == ';')) s++;
        if (s == e) break;
        if (*s == '-') { neg = 1; s++; }
        else if (*s == '+') s++;
        while (s < e && *s >= '0' && *s <= '9') {
            if (v < 0x100000000ull) v = v * 10u + (uint64_t)(*s - '0');
            s++;
            nd++;
        }
        if (!nd) return GFX_ERR_PARSE;
        if (s < e && !(is_space_c((unsigned char)*s) || *s == ',' || *s == ';')) return GFX_ERR_PARSE;
        if (v >= p) return GFX_ERR_RANGE;
        if (n > GF_MAX_K) return GFX_ERR_RANGE;
        coef[n++] = (neg && v) ? p - (uint32_t)v : (uint32_t)v;
    }
    if (n < 2) return n ? GFX_ERR_RANGE : GFX_ERR_PARSE;
    if (coef[n - 1] != 1) return GFX_ERR_REDUCIBLE;
    *k_out = n - 1;
    return GFX_OK;
}

/* UTF-8 superscript digit at s (U+2070, U+00B9, U+00B2, U+00B3, U+2074..U+2079): value and byte length */
static int superscript_digit(const char *s, const char *e, int *len)
{
    const unsigned char *u = (const unsigned char *)s;
    if (e - s >= 2 && u[0] == 0xC2) {
        if (u[1] == 0xB9) { *len = 2; return 1; }
        if (u[1] == 0xB2) { *len = 2; return 2; }
        if (u[1] == 0xB3) { *len = 2; return 3; }
    }
    if (e - s >= 3 && u[0] == 0xE2 && u[1] == 0x81) {
        if (u[2] == 0xB0) { *len = 3; return 0; }
        if (u[2] >= 0xB4 && u[2] <= 0xB9) { *len = 3; return u[2] - 0xB0; }
    }
    return -1;
}

static int is_minus_sign(const char *s, const char *e, int *len)   /* '-' or U+2212 */
{
    const unsigned char *u = (const unsigned char *)s;
    if (s < e && *s == '-') { *len = 1; return 1; }
    if (e - s >= 3 && u[0] == 0xE2 && u[1] == 0x88 && u[2] == 0x92) { *len = 3; return 1; }
    return 0;
}

/* "x^8 + x^4 + x^3 + x + 1", "x^3 + 2x + 1", "2*x**2 - x", "x³+2x+1" (terms in any order, each power once) */
static int parse_expr(uint32_t p, const char *s, const char *e, uint32_t *coef, uint32_t *k_out)
{
    bool seen[GF_MAX_K + 1];
    bool first = true;
    int deg;
    const char *q;
    /* accept an optional "f(x) =" / "p =" prefix */
    for (q = e; q > s; q--)
        if (q[-1] == '=') { s = q; break; }
    memset(seen, 0, sizeof seen);
    memset(coef, 0, sizeof(uint32_t) * (GF_MAX_K + 1));
    q = s;
    for (;;) {
        int sign = 1, len, has_coef = 0;
        uint64_t c = 1, ex = 0;
        while (q < e && is_space_c((unsigned char)*q)) q++;
        if (q == e) {
            if (first) return GFX_ERR_PARSE;
            break;
        }
        if (*q == '+') { q++; }
        else if (is_minus_sign(q, e, &len)) { sign = -1; q += len; }
        else if (!first) return GFX_ERR_PARSE;     /* terms must be joined by + or - */
        first = false;
        while (q < e && is_space_c((unsigned char)*q)) q++;
        if (q < e && *q >= '0' && *q <= '9') {
            c = 0;
            while (q < e && *q >= '0' && *q <= '9') {
                if (c < 0x100000000ull) c = c * 10u + (uint64_t)(*q - '0');
                q++;
            }
            has_coef = 1;
            while (q < e && is_space_c((unsigned char)*q)) q++;
            if (q < e && *q == '*' && !(q + 1 < e && q[1] == '*')) {
                q++;
                while (q < e && is_space_c((unsigned char)*q)) q++;
                if (!(q < e && (*q == 'x' || *q == 'X'))) return GFX_ERR_PARSE;
            }
        }
        if (q < e && (*q == 'x' || *q == 'X')) {
            int d;
            q++;
            ex = 1;
            while (q < e && is_space_c((unsigned char)*q)) q++;
            if (q < e && (*q == '^' || (*q == '*' && q + 1 < e && q[1] == '*'))) {
                int brace = 0, nd = 0;
                q += (*q == '^') ? 1 : 2;
                while (q < e && is_space_c((unsigned char)*q)) q++;
                if (q < e && *q == '{') { brace = 1; q++; }
                ex = 0;
                while (q < e && *q >= '0' && *q <= '9') {
                    if (ex < 100000u) ex = ex * 10u + (uint64_t)(*q - '0');
                    q++;
                    nd++;
                }
                if (!nd) return GFX_ERR_PARSE;
                if (brace) {
                    if (!(q < e && *q == '}')) return GFX_ERR_PARSE;
                    q++;
                }
            } else if ((d = superscript_digit(q, e, &len)) >= 0) {
                ex = 0;
                while ((d = superscript_digit(q, e, &len)) >= 0) {
                    if (ex < 100000u) ex = ex * 10u + (uint64_t)d;
                    q += len;
                }
            }
        } else if (!has_coef) {
            return GFX_ERR_PARSE;                  /* empty term */
        }
        if (c >= p) return GFX_ERR_RANGE;
        if (ex > GF_MAX_K) return GFX_ERR_RANGE;
        if (seen[ex]) return GFX_ERR_PARSE;        /* the same power twice */
        seen[ex] = true;
        coef[ex] = (sign < 0 && c) ? p - (uint32_t)c : (uint32_t)c;
    }
    deg = poly_deg(coef, GF_MAX_K + 1);
    if (deg < 1) return GFX_ERR_RANGE;
    if (coef[deg] != 1) return GFX_ERR_REDUCIBLE;
    *k_out = (uint32_t)deg;
    return GFX_OK;
}

int poly_parse(uint32_t p, const char *text, uint32_t *f, uint32_t *k_out)
{
    uint32_t coef[GF_MAX_K + 2];
    uint32_t k = 0;
    const char *s, *e, *t;
    int rc, has_x = 0, all_digits = 1;
    if (!text || !f || p < 2) return GFX_ERR_ARG;
    s = text;
    while (*s && is_space_c((unsigned char)*s)) s++;
    e = s + strlen(s);
    while (e > s && is_space_c((unsigned char)e[-1])) e--;
    if (s == e) return GFX_ERR_PARSE;
    memset(coef, 0, sizeof coef);

    if (e - s > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        int hex = 1;
        for (t = s + 2; t < e; t++)
            if (hexval((unsigned char)*t) < 0) { hex = 0; break; }
        if (hex) {
            rc = parse_code(p, s + 2, e, 16, coef, &k);
            goto finish;
        }
    }
    for (t = s; t < e; t++) {
        if (*t == 'x' || *t == 'X') has_x = 1;
        if (!(*t >= '0' && *t <= '9')) all_digits = 0;
    }
    if (has_x) rc = parse_expr(p, s, e, coef, &k);
    else if (all_digits) rc = parse_code(p, s, e, 10, coef, &k);
    else rc = parse_list(p, s, e, coef, &k);
finish:
    if (rc != GFX_OK) return rc;
    memcpy(f, coef, sizeof(uint32_t) * (k + 1));
    if (k_out) *k_out = k;
    return GFX_OK;
}

/* ------------------------------------------------------------------------------------------------
 * misc
 * ---------------------------------------------------------------------------------------------- */
bool poly_is_primitive(uint32_t p, uint32_t k, const uint32_t *f, bool *known)
{
    pmctx_t C;
    uint64_t scratch[2 * GF_MAX_K], q, qm1, primes[64];
    uint32_t exps[64], np, i, r[GF_MAX_K];
    if (known) *known = true;
    if (!poly_is_irreducible(p, k, f)) return false;
    if (gfx_ipow_u64(p, k, &q)) qm1 = q - 1;
    else if (p == 2 && k == 64) qm1 = UINT64_MAX;
    else {
        if (known) *known = false;
        return false;
    }
    if (f[0] == 0) return false;                  /* k == 1, f = x: x == 0 generates nothing */
    pmctx_init(&C, p, k, f);
    /* x is invertible, so x^(q-1) = 1; x is primitive iff x^((q-1)/r) != 1 for every prime r | q-1 */
    np = (qm1 > 1) ? gfx_factor_u64(qm1, primes, exps) : 0;
    for (i = 0; i < np; i++) {
        pm_powx(&C, qm1 / primes[i], r, scratch);
        if (pm_is_one(k, r)) return false;
    }
    if (qm1 == 1) {                               /* GF(2)*: primitive iff x == 1, i.e. f = x + 1 */
        pm_powx(&C, 1, r, scratch);
        return pm_is_one(k, r);
    }
    return true;
}

uint32_t poly_weight(uint32_t k, const uint32_t *f)
{
    uint32_t i, w = 0;
    if (!f) return 0;
    for (i = 0; i <= k; i++)
        if (f[i]) w++;
    return w;
}

void poly_reciprocal(uint32_t p, uint32_t k, const uint32_t *f, uint32_t *out)
{
    uint32_t tmp[GF_MAX_K + 1], i, inv;
    pmod_t M;
    if (!f || !out || p < 2 || k > GF_MAX_K) return;
    for (i = 0; i <= k; i++) tmp[i] = f[k - i];   /* x^k f(1/x) */
    if (f[0] % p == 0) {                          /* precondition violated: leave the plain reversal */
        memcpy(out, tmp, sizeof(uint32_t) * (k + 1));
        return;
    }
    pmod_init(&M, p);
    inv = gfp_inv(f[0], p);
    for (i = 0; i <= k; i++) out[i] = pm_mul(&M, tmp[i] % p, inv);
}
