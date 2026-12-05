/* gfx_common.c - error strings, 64-bit number theory, PRNG helper and count formatting.
 * Part of the Multi-Galois Field Explorer (MGFE). See docs/SPEC.md and gfx_common.h.
 *
 * Everything here is a pure function of its arguments (no mutable global state), so all of it is
 * thread-safe. The only file-scope data are constant tables of small primes. */
#include "gfx_common.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64)) && !defined(_M_ARM64EC)
#define GFX_HAVE_UMUL128 1
#if _MSC_VER >= 1923
#define GFX_HAVE_UDIV128 1
#endif
#elif defined(__SIZEOF_INT128__)
#define GFX_HAVE_INT128 1
#endif

/* ------------------------------------------------------------------------------------------------
 * error strings
 * ---------------------------------------------------------------------------------------------- */
const char *gfx_err_str(int err)
{
    switch (err) {
    case GFX_OK:              return "ok";
    case GFX_ERR_ARG:         return "invalid argument";
    case GFX_ERR_NOMEM:       return "out of memory";
    case GFX_ERR_NOT_PRIME:   return "characteristic p is not prime";
    case GFX_ERR_REDUCIBLE:   return "modulus is not a monic irreducible polynomial of the given degree";
    case GFX_ERR_RANGE:       return "value outside the supported range";
    case GFX_ERR_SINGULAR:    return "matrix is singular";
    case GFX_ERR_CANCELLED:   return "cancelled";
    case GFX_ERR_IO:          return "input/output error";
    case GFX_ERR_UNSUPPORTED: return "not supported";
    case GFX_ERR_PARSE:       return "parse error";
    default:                  return "unknown error";
    }
}

/* ------------------------------------------------------------------------------------------------
 * 128-bit helpers
 * ---------------------------------------------------------------------------------------------- */
/* full 64x64 -> 128 product: returns the low word, *hi = high word */
static inline uint64_t mul128(uint64_t a, uint64_t b, uint64_t *hi)
{
#if defined(GFX_HAVE_UMUL128)
    return _umul128(a, b, hi);
#elif defined(_MSC_VER) && defined(_M_ARM64)
    *hi = __umulh(a, b);
    return a * b;
#elif defined(GFX_HAVE_INT128)
    unsigned __int128 t = (unsigned __int128)a * b;
    *hi = (uint64_t)(t >> 64);
    return (uint64_t)t;
#else
    uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    *hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    return (mid << 32) | (uint32_t)p00;
#endif
}

/* (hi:lo) mod m. Requires hi < m (so the quotient fits in 64 bits and _udiv128 cannot fault). */
static inline uint64_t rem128(uint64_t hi, uint64_t lo, uint64_t m)
{
#if defined(GFX_HAVE_UDIV128)
    uint64_t r;
    (void)_udiv128(hi, lo, m, &r);
    return r;
#elif defined(GFX_HAVE_INT128)
    return (uint64_t)((((unsigned __int128)hi << 64) | lo) % m);
#else
    /* restoring binary long division; r < m holds throughout. A bit shifted out of r (top) means the true
     * value is >= 2^64 > m, so one subtraction (mod 2^64) gives the right remainder. */
    uint64_t r = hi;
    int i;
    for (i = 63; i >= 0; i--) {
        uint64_t top = r >> 63;
        r = (r << 1) | ((lo >> i) & 1u);
        if (top || r >= m) r -= m;
    }
    return r;
#endif
}

uint64_t gfx_mulmod_u64(uint64_t a, uint64_t b, uint64_t m)
{
    uint64_t hi, lo;
    if (m == 0) return a * b;                       /* m = 0 is read as 2^64 */
    if (m == 1) return 0;
    if (((a | b) >> 32) == 0) return (a * b) % m;   /* product fits in 64 bits */
    if (a >= m) a %= m;
    if (b >= m) b %= m;
    lo = mul128(a, b, &hi);                         /* a, b < m  =>  hi < m */
    return rem128(hi, lo, m);
}

uint64_t gfx_powmod_u64(uint64_t a, uint64_t e, uint64_t m)
{
    uint64_t r = 1;
    if (m == 1) return 0;
    if (m == 0) {                                   /* mod 2^64 */
        while (e) {
            if (e & 1u) r *= a;
            a *= a;
            e >>= 1;
        }
        return r;
    }
    a %= m;
    while (e) {
        if (e & 1u) r = gfx_mulmod_u64(r, a, m);
        e >>= 1;
        if (e) a = gfx_mulmod_u64(a, a, m);
    }
    return r;
}

/* ------------------------------------------------------------------------------------------------
 * Montgomery arithmetic modulo an odd n (R = 2^64). Used by Miller-Rabin and Pollard-Brent for n >= 2^32,
 * where it replaces the 128-by-64-bit division of gfx_mulmod_u64 by two multiplications.
 * ---------------------------------------------------------------------------------------------- */
typedef struct {
    uint64_t n;      /* odd modulus */
    uint64_t ninv;   /* n^-1 mod 2^64 */
    uint64_t one;    /* R mod n: Montgomery form of 1 */
    uint64_t r2;     /* R^2 mod n: converts into Montgomery form */
} mont_t;

static void mont_init(mont_t *M, uint64_t n)
{
    uint64_t x = n;                       /* n*n == 1 (mod 8) for odd n: 3 correct bits */
    int i;
    for (i = 0; i < 5; i++) x *= 2u - n * x;   /* Newton step doubles the correct bits: 3,6,12,24,48,96 */
    M->n = n;
    M->ninv = x;
    M->one = (0u - n) % n;                /* 2^64 mod n */
    M->r2 = gfx_mulmod_u64(M->one, M->one, n);
}

/* REDC: (hi:lo) * R^-1 mod n, for hi < n. With m = lo * n^-1 (mod 2^64), m*n has the same low word as hi:lo,
 * so (hi:lo - m*n) / 2^64 = hi - umulh(m, n) exactly, a value in (-n, n). */
static inline uint64_t mont_redc(const mont_t *M, uint64_t hi, uint64_t lo)
{
    uint64_t m = lo * M->ninv, mh;
    (void)mul128(m, M->n, &mh);
    return hi >= mh ? hi - mh : hi - mh + M->n;
}

static inline uint64_t mont_mul(const mont_t *M, uint64_t a, uint64_t b)
{
    uint64_t hi, lo = mul128(a, b, &hi);
    return mont_redc(M, hi, lo);
}

static inline uint64_t mont_to(const mont_t *M, uint64_t a) { return mont_mul(M, a % M->n, M->r2); }

static uint64_t mont_pow(const mont_t *M, uint64_t b, uint64_t e)   /* b, result in Montgomery form */
{
    uint64_t r = M->one;
    while (e) {
        if (e & 1u) r = mont_mul(M, r, b);
        e >>= 1;
        if (e) b = mont_mul(M, b, b);
    }
    return r;
}

/* ------------------------------------------------------------------------------------------------
 * primality: deterministic Miller-Rabin. The bases 2..37 (first 12 primes) are a proven witness set for
 * every n < 3.3 * 10^24, so the answer is exact for all 64-bit n.
 * ---------------------------------------------------------------------------------------------- */
static const uint32_t g_small_primes[] = {
    2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 67, 71, 73, 79, 83, 89, 97,
    101, 103, 107, 109, 113, 127, 131, 137, 139, 149, 151, 157, 163, 167, 173, 179, 181, 191, 193, 197,
    199, 211, 223, 227, 229, 233, 239, 241, 251
};
#define N_SMALL_PRIMES (sizeof g_small_primes / sizeof g_small_primes[0])
static const uint32_t g_mr_bases[12] = { 2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37 };

bool gfx_is_prime_u64(uint64_t n)
{
    uint64_t d;
    uint32_t s = 0, i, r;
    if (n < 2) return false;
    for (i = 0; i < 25; i++) {                   /* primes below 100 */
        if (n == g_small_primes[i]) return true;
        if (n % g_small_primes[i] == 0) return false;
    }
    if (n < 101u * 101u) return true;           /* no prime factor <= 97 and n < 101^2 */
    d = n - 1;
    while ((d & 1u) == 0) { d >>= 1; s++; }

    if (n <= 0xFFFFFFFFull) {
        /* products of residues < 2^32 fit in 64 bits: plain modular arithmetic */
        for (i = 0; i < 12; i++) {
            uint64_t x = 1, b = g_mr_bases[i], e = d;
            while (e) {
                if (e & 1u) x = x * b % n;
                e >>= 1;
                if (e) b = b * b % n;
            }
            if (x == 1 || x == n - 1) continue;
            for (r = 1; r < s; r++) {
                x = x * x % n;
                if (x == n - 1) break;
            }
            if (r == s) return false;
        }
        return true;
    } else {
        mont_t M;
        uint64_t mone;
        mont_init(&M, n);
        mone = n - M.one;                       /* Montgomery form of -1 */
        for (i = 0; i < 12; i++) {
            uint64_t x = mont_pow(&M, mont_to(&M, g_mr_bases[i]), d);
            if (x == M.one || x == mone) continue;
            for (r = 1; r < s; r++) {
                x = mont_mul(&M, x, x);
                if (x == mone) break;
            }
            if (r == s) return false;
        }
        return true;
    }
}

bool gfx_ipow_u64(uint64_t p, uint32_t k, uint64_t *out)
{
    uint64_t r = 1;
    uint32_t i;
    if (p <= 1) {                                /* 0^0 = 1, 0^k = 0, 1^k = 1 */
        r = (k == 0) ? 1 : p;
        if (out) *out = r;
        return true;
    }
    for (i = 0; i < k; i++) {                    /* p >= 2: overflows after at most 64 steps */
        uint64_t hi, lo = mul128(r, p, &hi);
        if (hi) return false;
        r = lo;
    }
    if (out) *out = r;
    return true;
}

/* ------------------------------------------------------------------------------------------------
 * factoring: trial division by the primes below 256, then Pollard-Brent rho (with Miller-Rabin) on the rest
 * ---------------------------------------------------------------------------------------------- */
uint64_t gfx_gcd_u64(uint64_t a, uint64_t b)
{
    while (b) {
        uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static uint64_t isqrt_u64(uint64_t n)
{
    uint64_t r = (uint64_t)sqrt((double)n);
    while (r > 0xFFFFFFFFull || r * r > n) r--;
    while (r < 0xFFFFFFFFull && (r + 1) * (r + 1) <= n) r++;
    return r;
}

/* y -> y^2 + c (mod n) in the Montgomery domain (any fixed polynomial map works for rho) */
static inline uint64_t rho_f(const mont_t *M, uint64_t y, uint64_t c)
{
    uint64_t s = mont_mul(M, y, y);
    uint64_t t = s + c;
    if (t < s || t >= M->n) t -= M->n;
    return t;
}

/* Brent's variant of Pollard rho with batched gcds. n odd, composite, not a perfect square.
 * Returns a nontrivial factor, or 0 if every attempted constant failed (not expected to happen).
 * Differences and products are taken in the Montgomery domain: R is invertible mod n, so gcds are unchanged. */
static uint64_t pollard_brent(uint64_t n)
{
    mont_t M;
    uint64_t c;
    const uint64_t m = 128;
    mont_init(&M, n);
    for (c = 1; c < 256; c++) {
        uint64_t y = (c + 1) % n, x = y, ys = y, q = M.one, g = 1, r = 1, k, i;
        do {
            x = y;
            for (i = 0; i < r; i++) y = rho_f(&M, y, c);
            k = 0;
            do {
                uint64_t lim = (r - k < m) ? r - k : m;
                ys = y;
                for (i = 0; i < lim; i++) {
                    y = rho_f(&M, y, c);
                    q = mont_mul(&M, q, x > y ? x - y : y - x);
                }
                g = gfx_gcd_u64(q, n);
                k += m;
            } while (k < r && g == 1);
            r <<= 1;
        } while (g == 1);
        if (g == n) {                    /* the batch overshot: redo it one step at a time */
            do {
                ys = rho_f(&M, ys, c);
                g = gfx_gcd_u64(x > ys ? x - ys : ys - x, n);
            } while (g == 1);
        }
        if (g != n && g != 1) return g;
    }
    return 0;
}

uint32_t gfx_factor_u64(uint64_t n, uint64_t *primes, uint32_t *exps)
{
    uint64_t f[128], stk[128];
    uint32_t nf = 0, top = 0, i, j, cnt;
    if (n < 2) return 0;

    while ((n & 1u) == 0) { f[nf++] = 2; n >>= 1; }
    for (i = 1; i < N_SMALL_PRIMES && n > 1; i++) {
        uint64_t sp = g_small_primes[i];
        if (sp * sp > n) break;
        while (n % sp == 0) { f[nf++] = sp; n /= sp; }
    }
    if (n > 1) {
        if (n < 257ull * 257ull) {
            f[nf++] = n;                 /* no prime factor below 257 and n < 257^2: prime */
        } else {
            stk[top++] = n;
            while (top) {
                uint64_t m = stk[--top], d, s;
                if (m == 1) continue;
                if (gfx_is_prime_u64(m)) { f[nf++] = m; continue; }
                s = isqrt_u64(m);
                if (s * s == m) { stk[top++] = s; stk[top++] = s; continue; }
                d = pollard_brent(m);
                if (d == 0) {
                    /* fallback (never observed): trial division from 257 upwards */
                    uint64_t t;
                    for (t = 257; t <= s; t += 2)
                        if (m % t == 0) break;
                    d = (t <= s) ? t : m;
                    if (d == m) { f[nf++] = m; continue; }
                }
                stk[top++] = d;
                stk[top++] = m / d;
            }
        }
    }

    /* sort ascending (at most 63 entries) and merge equal primes */
    for (i = 1; i < nf; i++) {
        uint64_t v = f[i];
        j = i;
        while (j > 0 && f[j - 1] > v) { f[j] = f[j - 1]; j--; }
        f[j] = v;
    }
    cnt = 0;
    for (i = 0; i < nf; ) {
        uint32_t e = 0;
        uint64_t v = f[i];
        while (i < nf && f[i] == v) { e++; i++; }
        if (primes) primes[cnt] = v;
        if (exps) exps[cnt] = e;
        cnt++;
    }
    return cnt;
}

int gfx_moebius_u32(uint32_t n)
{
    uint64_t pr[64];
    uint32_t ex[64], c, i;
    if (n == 0) return 0;
    c = gfx_factor_u64(n, pr, ex);
    for (i = 0; i < c; i++)
        if (ex[i] > 1) return 0;
    return (c & 1u) ? -1 : 1;
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

/* Writes the divisors of n in ascending order. Returns the number written: min(d(n), max_out); when truncated
 * the smallest divisors are kept. (d(n) <= 1920 for every 32-bit n, attained at 3491888400.) */
uint32_t gfx_divisors_u32(uint32_t n, uint32_t *out, uint32_t max_out)
{
    uint64_t pr[64];
    uint32_t ex[64], np, i, j, e, cnt = 1;
    uint32_t divs[2048];
    if (n == 0 || !out || max_out == 0) return 0;
    np = gfx_factor_u64(n, pr, ex);
    divs[0] = 1;
    for (i = 0; i < np; i++) {
        uint32_t base_cnt = cnt;
        uint64_t mult = 1;
        for (e = 0; e < ex[i]; e++) {
            mult *= pr[i];
            for (j = 0; j < base_cnt; j++) divs[cnt++] = (uint32_t)(divs[j] * mult);
        }
    }
    qsort(divs, cnt, sizeof divs[0], cmp_u32);
    if (cnt > max_out) cnt = max_out;
    memcpy(out, divs, sizeof(uint32_t) * cnt);
    return cnt;
}

/* ------------------------------------------------------------------------------------------------
 * PRNG
 * ---------------------------------------------------------------------------------------------- */
uint64_t gfx_rand_below(uint64_t *state, uint64_t bound)
{
    uint64_t threshold;
    if (bound == 0) return gfx_splitmix64(state);          /* bound 0 is read as 2^64 */
    /* Reject the lowest (2^64 mod bound) values: the remaining 2^64 - threshold values are an exact multiple
     * of bound, so r % bound is uniform. At most half the draws are rejected. */
    threshold = (0u - bound) % bound;
    for (;;) {
        uint64_t r = gfx_splitmix64(state);
        if (r >= threshold) return r % bound;
    }
}

/* ------------------------------------------------------------------------------------------------
 * formatting
 * ---------------------------------------------------------------------------------------------- */
void gfx_format_count(double log10_value, uint64_t exact, bool exact_valid, char *buf, size_t n)
{
    char tmp[64];
    if (!buf || n == 0) return;
    if (exact_valid && exact < 1000000000000000ull) {
        char digits[32];
        int nd = snprintf(digits, sizeof digits, "%llu", (unsigned long long)exact), i, o = 0;
        for (i = 0; i < nd; i++) {
            if (i > 0 && (nd - i) % 3 == 0) tmp[o++] = ',';
            tmp[o++] = digits[i];
        }
        tmp[o] = '\0';
    } else {
        double lv = log10_value;
        if (!isfinite(lv) && exact_valid) lv = log10((double)exact);
        if (isnan(lv)) {
            strcpy(tmp, "?");
        } else if (isinf(lv)) {
            strcpy(tmp, lv < 0 ? "0" : "inf");
        } else {
            double e = floor(lv);
            double mant = pow(10.0, lv - e);
            mant = floor(mant * 100.0 + 0.5) / 100.0;   /* round to the 2 printed decimals first */
            if (mant >= 10.0) { mant /= 10.0; e += 1.0; }
            snprintf(tmp, sizeof tmp, "%.2fe%lld", mant, (long long)e);
        }
    }
    {
        size_t len = strlen(tmp);
        if (len >= n) len = n - 1;
        memcpy(buf, tmp, len);
        buf[len] = '\0';
    }
}
