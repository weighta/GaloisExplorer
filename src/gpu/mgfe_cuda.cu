/* mgfe_cuda.cu - optional CUDA backend (bin\mgfe_cuda.dll) of the Multi-Galois Field Explorer. SPEC 3, 8.5.
 *
 * Exports exactly the flat C ABI of src/core/gpu_abi.h:
 *   int mgfe_gpu_info_get(mgfe_gpu_info *out);
 *   int mgfe_gpu_batch(const mgfe_batch_desc *d, mgfe_batch_result *out,
 *                      volatile const int *cancel, volatile uint32_t *progress);
 *
 * One GPU thread runs one chain (one solar system = one IRR). All chains of a batch share the field size
 * GF(p^k), the matrix size n, the rule and the start digits (SPEC 2.3); chain i uses irrs[i*(k+1) ..].
 *
 * Chain semantics (identical to chain_run, chain.h / SPEC 3.2; "count" = planets stored = rounds + 1).
 * Round r = rounds+1 makes its tests in chain_run's order:
 *     A_r = first row of C(P_{r-1})^-1        singular        -> CH_BLOCKED, rounds = r-1 (dead planet P_{r-1})
 *     rule 1 and A_r has a 0 entry                            -> CH_BLOCKED_ZERO, rounds = r-1, last = P_{r-1}
 *                                                                (no planet is produced: not a zero event)
 *     P_r = E(A_r) (rule 0/1: x^-1, 0->0; rule 2: x^p; rule 3: x^-p, 0->0)
 *     P_r == P_0                                              -> CH_LOOP, loop_len = rounds = r, last = P_{r-1}
 *                                                                (zero event if A_r has a 0 entry)
 *     count == max_planets                                    -> CH_CAPPED, rounds = max_planets-1, P_r discarded
 *                                                                (not a zero event; last = P_{max_planets-1})
 *     otherwise P_r is the next planet (zero event if A_r has a 0 entry, every rule).
 *   The block and loop tests come before the cap test, so a loop of length exactly max_planets is a loop and a
 *   dead planet in the last slot is a block (as chain_run and batch_chain_summary).
 *   final_hash = gpu_abi.h hash over the base-p digits (element-major) of the last stored planet.
 *
 * Circulant inverse: C(a)C(b) = C(a*b mod t^n - 1), so the first row of C(c)^-1 is the inverse of the
 * polynomial c(t) in GF(q)[t]/(t^n - 1); it exists iff gcd(c(t), t^n - 1) = 1. All kernels compute it with
 * the extended Euclidean algorithm over GF(q)[t] (O(n^2) field operations and O(n) element arrays instead of
 * an n x n Gauss-Jordan matrix). n = 4 has closed forms (c^-1 = c^3 / c(1)^4 in characteristic 2, see kbin;
 * c^-1 = c(-t)(alpha - beta t^2) / (alpha^2 - beta^2) in any characteristic, see g4_inverse). The entrywise
 * inverses of a round share one field inversion (Montgomery's trick).
 *
 * Kernels (chosen per batch: kbin if p == 2 and k <= 32, else klog if q = p^k <= 2^20, else kgen)
 *   klog  p odd, q <= 2^20 (the whole default universe of odd characteristic). The host maps every chain's field
 *         isomorphically onto one canonical copy K0 (x -> a root of the chain's IRR, found through the minimal
 *         polynomials of the cyclotomic cosets, which also proves irreducibility); elements are discrete logs,
 *         sums use one shared Zech table. The host maps the last planets back to each chain's basis for hashing.
 *   kbin  p == 2, k <= 32. An element is a uint32 bit mask (bit t = coefficient of x^t). Carry-less products are
 *         computed with ordinary integer multiplications on bit-sliced operands (no CLMUL on GPUs), reduction
 *         mod the chain's IRR f by Barrett reduction (two more carry-less products, constants per chain),
 *         inversion by the binary extended Euclidean algorithm. Irreducibility is verified on the host (Rabin).
 *   kgen  every other p < 2^32, k <= 64. Elements are k base-p digits in per-chain device scratch (interleaved
 *         across chains so that warps access memory coalesced); the operands of a product and the inversion
 *         state live in shared memory. Schoolbook products in register tiles of 8 output digits, reduced mod f
 *         top-down and mod p by exact Barrett reduction; sums are accumulated lazily in 32, 64 or 96 bits
 *         depending on (2k-1)(p-1)^2 (MODE 2/1/0). Inversion by the extended Euclidean algorithm in GF(p)[x]
 *         with scalar inverses from a table (p <= 2^16) or by Fermat (also k == 1). Irreducibility is verified
 *         on the GPU (Rabin's test, kirr) before the chains run.
 *
 * Windows TDR safety: no kernel runs unbounded. Every launch advances each chain by at most `slice` rounds
 * (per-chain state lives in device memory) and covers at most one resident wave of chains; the slice adapts to
 * the measured kernel time (target ~25 ms, never planned beyond 100 ms at running clocks). A round itself cannot be
 * split, so configurations whose single round is estimated above ~60 ms (n ~16, k ~64, p > 2^28) return
 * GFX_ERR_UNSUPPORTED (CPU fallback). After the GPU has idled, its clocks need a few hundred ms of load to ramp up,
 * and the first launches of a batch can take up to ~3x their running time (measured: a 37 ms round took 114 ms
 * after 20 s idle); with the 60 ms acceptance limit that stays below ~200 ms, far from the 2 s TDR limit. *cancel is checked and *progress (finished chains) updated between
 * launches; when the batch ends, finished or cancelled, *progress = count (as the CPU batch, which counts cancelled
 * chains too). Every kernel is loaded in mgfe_gpu_info_get (CUDA 12 loads modules lazily on first use, which put up
 * to ~150 ms of module loading into the first timed launch of each kernel), and host waits block instead of
 * spinning (cudaDeviceScheduleBlockingSync, blocking events). IRR checks return the codes of gf_init: not monic or
 * x | f GFX_ERR_REDUCIBLE, a coefficient >= p GFX_ERR_RANGE.
 * Environment variable MGFE_CUDA_TRACE: print every launch's time to stderr (diagnostics).
 *
 * No mutable global state; all device memory is per call and freed on every path. C-style host code; the only
 * C++ used are template parameters to specialise kernels at compile time.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cuda_runtime.h>
#include "gpu_abi.h"

#define MGFE_EXPORT extern "C" __declspec(dllexport)

/* gfx_err values (gfx_common.h) - this file includes only gpu_abi.h, so they are mirrored here */
#define E_OK            0
#define E_ARG         (-1)
#define E_NOMEM       (-2)
#define E_NOT_PRIME   (-3)
#define E_REDUCIBLE   (-4)
#define E_RANGE       (-5)
#define E_CANCELLED   (-7)
#define E_UNSUPPORTED (-9)

/* chain_status values (chain.h) */
#define S_RUNNING      1u
#define S_BLOCKED      2u
#define S_BLOCKED_ZERO 3u
#define S_LOOP         4u
#define S_CAPPED       5u
#define S_CANCELLED    6u

/* chain_rule values (chain.h) */
#define R_INV          0u
#define R_INV_STRICT   1u
#define R_FROB         2u
#define R_INV_FROB     3u

#define MAX_N      16u      /* MAT_MAX_N */
#define MAX_K_BIN  32u      /* binary kernel: element fits one uint32 */
#define MAX_K_GEN  64u      /* general kernel limit (GF_MAX_K is 128; larger k -> GFX_ERR_UNSUPPORTED) */

#define ERR_FLAG_REDUCIBLE 1u   /* a nonzero element had no inverse: the modulus is not irreducible */

#define HASH_ADD 0x9E3779B97F4A7C15ull
#define HASH_MUL 0x100000001B3ull

/* Kernel parameters (passed by value). All per-chain arrays are interleaved: word w of chain i is at
 * [w * T + i], T = count rounded up to a multiple of 32, so consecutive threads touch consecutive words. */
typedef struct {
    uint32_t p, k, n, rule, max_planets, count;
    uint32_t lo, hi;            /* chains [lo, hi) are handled by this launch */
    uint32_t slice;             /* at most this many rounds (kbin/kgen) or Frobenius steps (kirr) per chain */
    uint32_t T;                 /* interleave stride, >= count */
    uint32_t mask;              /* binary: 2^k - 1 */
    uint32_t W;                 /* general: scratch words per chain */
    unsigned long long bm;      /* general: Barrett constant floor(2^64 / p) */
    uint32_t bm32;              /* general: floor(2^32 / p) */
    uint32_t r64;               /* general: 2^64 mod p */
    unsigned long long jmask;   /* kirr: bit j set if j = k / r for a prime r | k (Rabin gcd checks) */
    uint32_t *status, *rounds, *zeros;
    uint32_t *cur;              /* binary: current rows, element e of chain i at cur[e*T + i] */
    const uint32_t *start;      /* binary: n bit masks; general: n*k digits, element-major */
    const uint32_t *c0, *c1;    /* binary: g = f mod x^k, mu' = floor(x^2k / f) mod x^k (per chain [i])
                                   general: f digits (k+1) and (p - f_j) mod p digits (k), interleaved */
    uint32_t *scr;              /* general: scratch words [w*T + i] */
    const uint32_t *itab;       /* general: table of inverses mod p (p <= 2^16), else NULL */
    uint32_t *ctl;              /* ctl[0] = finished chains (atomic), ctl[1] = error flags (atomic or) */
    uint32_t qm1, lneg, ltwo;   /* log kernel: q-1, log(-1), log(2) */
    const uint32_t *zech;       /* log kernel: Zech table, q-1 entries */
} kparams;

/* ===================================================================================================== */
/*                                   characteristic 2, k <= 32: bit masks                                */
/* ===================================================================================================== */

/* Carry-less product of x, y < 2^16 with integer multiplications. Bits are split into 3 classes by position
 * mod 3 (masks M0, M1, M2). An integer product x_a * y_b only has terms at positions = a + b (mod 3); at any
 * position at most 6 such one-bit terms meet (a 16-bit operand has <= 6 bits per class), and 6 < 8, so the
 * count fits in 3 bits and its carries never reach the next position of the same class (3 places higher).
 * Hence (sum of products of class j) & Mj holds the parity of every count of class j, i.e. the carry-less
 * product restricted to class j, and products of one class may be combined with XOR. 9 IMADs instead of a
 * 16-step shift/xor loop. The result has degree <= 30. */
__device__ __forceinline__ uint32_t clmul16(uint32_t x, uint32_t y)
{
    const uint32_t M0 = 0x49249249u, M1 = 0x92492492u, M2 = 0x24924924u;
    uint32_t x0 = x & M0, x1 = x & M1, x2 = x & M2;
    uint32_t y0 = y & M0, y1 = y & M1, y2 = y & M2;
    uint32_t z0 = (x0 * y0) ^ (x1 * y2) ^ (x2 * y1);
    uint32_t z1 = (x0 * y1) ^ (x1 * y0) ^ (x2 * y2);
    uint32_t z2 = (x0 * y2) ^ (x1 * y1) ^ (x2 * y0);
    return (z0 & M0) | (z1 & M1) | (z2 & M2);
}

/* Same for x, y < 2^32 with 4 classes (position mod 4): <= 8 bits per class, a count <= 8 < 16 fits in 4 bits.
 * 16 32x32->64 multiplications. */
__device__ __forceinline__ uint64_t clmul32(uint32_t x, uint32_t y)
{
    const uint32_t m0 = 0x11111111u, m1 = 0x22222222u, m2 = 0x44444444u, m3 = 0x88888888u;
    uint64_t x0 = x & m0, x1 = x & m1, x2 = x & m2, x3 = x & m3;
    uint64_t y0 = y & m0, y1 = y & m1, y2 = y & m2, y3 = y & m3;
    uint64_t z0 = (x0 * y0) ^ (x1 * y3) ^ (x2 * y2) ^ (x3 * y1);
    uint64_t z1 = (x0 * y1) ^ (x1 * y0) ^ (x2 * y3) ^ (x3 * y2);
    uint64_t z2 = (x0 * y2) ^ (x1 * y1) ^ (x2 * y0) ^ (x3 * y3);
    uint64_t z3 = (x0 * y3) ^ (x1 * y2) ^ (x2 * y1) ^ (x3 * y0);
    return (z0 & 0x1111111111111111ull) | (z1 & 0x2222222222222222ull) |
           (z2 & 0x4444444444444444ull) | (z3 & 0x8888888888888888ull);
}

/* bit t of x -> bit 2t (the square of a binary polynomial before reduction) */
__device__ __forceinline__ uint32_t spread16(uint32_t x)
{
    x = (x | (x << 8)) & 0x00FF00FFu;
    x = (x | (x << 4)) & 0x0F0F0F0Fu;
    x = (x | (x << 2)) & 0x33333333u;
    x = (x | (x << 1)) & 0x55555555u;
    return x;
}
__device__ __forceinline__ uint64_t spread32(uint32_t v)
{
    uint64_t x = v;
    x = (x | (x << 16)) & 0x0000FFFF0000FFFFull;
    x = (x | (x << 8)) & 0x00FF00FF00FF00FFull;
    x = (x | (x << 4)) & 0x0F0F0F0F0F0F0F0Full;
    x = (x | (x << 2)) & 0x3333333333333333ull;
    x = (x | (x << 1)) & 0x5555555555555555ull;
    return x;
}

/* Per-chain binary field: f = x^k + g (deg g < k), mu = floor(x^2k / f) = x^k + mu' (deg mu' < k). */
typedef struct {
    uint32_t k, g, mu, mask;
    uint64_t f;
} bfld;

/* Barrett reduction of a carry-less product c (deg c <= 2k-2) mod f. With c = hi*x^k + lo (deg hi <= k-2):
 * quot(c, f) = quot(hi*x^k, f) = (hi * mu) >> k exactly for polynomials (the degree argument leaves no
 * correction step), and (hi*mu) >> k = hi ^ ((hi*mu') >> k). Then c mod f = (c ^ q*f) mod x^k = (c ^ q*g) mod x^k
 * because q*x^k only touches bits >= k. */
template <int KW> struct BOps;

template <> struct BOps<16> {       /* k <= 16: all products fit 32 bits */
    static __device__ __forceinline__ uint32_t red(const bfld &F, uint32_t c)
    {
        uint32_t hi = c >> F.k;
        uint32_t q = hi ^ (clmul16(hi, F.mu) >> F.k);
        return (c ^ clmul16(q, F.g)) & F.mask;
    }
    static __device__ __forceinline__ uint32_t mul(const bfld &F, uint32_t a, uint32_t b) { return red(F, clmul16(a, b)); }
    /* a*b + c*d with a single reduction */
    static __device__ __forceinline__ uint32_t mul2(const bfld &F, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
    {
        return red(F, clmul16(a, b) ^ clmul16(c, d));
    }
    static __device__ __forceinline__ uint32_t sqr(const bfld &F, uint32_t a) { return red(F, spread16(a)); }
    /* binary extended Euclid (Hankerson et al., Alg. 2.48): invariants g1*a = u, g2*a = v (mod f),
     * deg g1, deg g2 < k; every step cancels the top bit of u, so it ends after <= 2k steps. Returns 0 if
     * gcd(a, f) != 1 (impossible for irreducible f and a != 0). */
    static __device__ __forceinline__ uint32_t inv(const bfld &F, uint32_t a)
    {
        uint32_t u = a, v = (uint32_t)F.f, g1 = 1u, g2 = 0u;
        while (u > 1u) {
            int j = __clz(v) - __clz(u);               /* deg u - deg v */
            if (j < 0) { uint32_t t = u; u = v; v = t; t = g1; g1 = g2; g2 = t; j = -j; }
            u ^= v << j;
            g1 ^= g2 << j;
        }
        return u ? g1 : 0u;
    }
};

template <> struct BOps<32> {       /* k <= 32: 64-bit products, f needs 33 bits */
    static __device__ __forceinline__ uint32_t red(const bfld &F, uint64_t c)
    {
        uint32_t hi = (uint32_t)(c >> F.k);
        uint32_t q = hi ^ (uint32_t)(clmul32(hi, F.mu) >> F.k);
        return ((uint32_t)c ^ (uint32_t)clmul32(q, F.g)) & F.mask;
    }
    static __device__ __forceinline__ uint32_t mul(const bfld &F, uint32_t a, uint32_t b) { return red(F, clmul32(a, b)); }
    static __device__ __forceinline__ uint32_t mul2(const bfld &F, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
    {
        return red(F, clmul32(a, b) ^ clmul32(c, d));
    }
    static __device__ __forceinline__ uint32_t sqr(const bfld &F, uint32_t a) { return red(F, spread32(a)); }
    static __device__ __forceinline__ uint32_t inv(const bfld &F, uint32_t a)
    {
        uint64_t u = a, v = F.f;
        uint32_t g1 = 1u, g2 = 0u;
        while (u > 1ull) {
            int j = __clzll(v) - __clzll(u);
            if (j < 0) { uint64_t t = u; u = v; v = t; uint32_t s = g1; g1 = g2; g2 = s; j = -j; }
            u ^= v << j;
            g1 ^= g2 << j;
        }
        return u ? g1 : 0u;
    }
};

/* First row of C(c)^-1 = c(t)^-1 mod (t^n - 1) over GF(2^k), extended Euclid on (t^n - 1, c(t)) tracking only
 * the cofactor of c: r_j = s_j * c (mod t^n - 1). Every quotient has degree >= 1, so deg s_{j+1} =
 * deg s_j + deg q_j strictly grows and stays <= n - 1 (s arrays of n entries suffice; ds is exact).
 * Returns 1 (d written), 0 (singular: the last nonzero remainder is not a constant), -1 (an element had no
 * inverse: modulus not irreducible). */
template <int KW>
__device__ int b_circ_inv(const bfld &F, uint32_t n, const uint32_t *c, uint32_t *d)
{
    typedef BOps<KW> O;
    uint32_t R[2][MAX_N + 1], S[2][MAX_N + 1];
    int dr[2], ds[2];
    for (uint32_t i = 0; i <= n; ++i) { R[0][i] = 0u; R[1][i] = 0u; S[0][i] = 0u; S[1][i] = 0u; }
    R[0][0] = 1u; R[0][n] = 1u; dr[0] = (int)n;        /* r_0 = t^n - 1 = t^n + 1 in characteristic 2 */
    dr[1] = -1;
    for (uint32_t i = 0; i < n; ++i) { R[1][i] = c[i]; if (c[i]) dr[1] = (int)i; }
    S[1][0] = 1u; ds[0] = -1; ds[1] = 0;                /* s_0 = 0, s_1 = 1 */
    int a = 0, b = 1;
    for (;;) {
        const int db = dr[b];
        if (db < 0) return 0;
        if (db == 0) {                                   /* r_b = g != 0 constant: c^-1 = s_b / g */
            const uint32_t gi = O::inv(F, R[b][0]);
            if (!gi) return -1;
            for (uint32_t i = 0; i < n; ++i) d[i] = ((int)i <= ds[b]) ? O::mul(F, S[b][i], gi) : 0u;
            return 1;
        }
        const uint32_t il = O::inv(F, R[b][db]);
        if (!il) return -1;
        int da = dr[a];
        while (da >= db) {                               /* r_a -= q t^s r_b, s_a -= q t^s s_b */
            const int s = da - db;
            const uint32_t q = O::mul(F, R[a][da], il);
            for (int i = 0; i < db; ++i) R[a][i + s] ^= O::mul(F, q, R[b][i]);
            R[a][da] = 0u;
            for (int i = 0; i <= ds[b]; ++i) S[a][i + s] ^= O::mul(F, q, S[b][i]);
            if (ds[b] + s > ds[a]) ds[a] = ds[b] + s;
            do { --da; } while (da >= 0 && R[a][da] == 0u);
        }
        dr[a] = da;
        a ^= 1; b ^= 1;
    }
}

__device__ __forceinline__ unsigned long long hash_mix(unsigned long long h, unsigned long long x)
{
    return (h ^ (x + HASH_ADD + (h << 6) + (h >> 2))) * HASH_MUL;
}

/* Binary kernel: up to P.slice rounds for each running chain in [lo, hi).
 * FAST4 (n == 4): in characteristic 2, t^4 - 1 = (t - 1)^4, so c(t)^4 = c_0^4 + c_1^4 + c_2^4 + c_3^4 = sigma^4
 * with sigma = c(1) = c_0 + c_1 + c_2 + c_3: C(c) is singular iff sigma == 0, and c^-1 = c^3 / sigma^4. With
 * P = c_0 + c_2, Q = c_1 + c_3: c^2 = P^2 + Q^2 t^2 and c^3 = sum_j u_j t^j, u_j = P^2 c_j + Q^2 c_{j+2}, so the
 * inverse row is d_j = u_j / sigma^4 (sigma^4 = (P^2 + Q^2)^2) and d_j == 0 iff u_j == 0. Rules 0/1 need
 * 1/d_j = sigma^4 / u_j: one inversion for all four entries (Montgomery's trick). */
template <int KW, int FAST4>
__global__ void __launch_bounds__(256) kbin(kparams P)
{
    typedef BOps<KW> O;
    const uint32_t i = P.lo + blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= P.hi) return;
    uint32_t st = P.status[i];
    if (st != S_RUNNING) return;
    bfld F;
    F.k = P.k; F.mask = P.mask; F.g = P.c0[i]; F.mu = P.c1[i];
    F.f = (uint64_t)F.g | (1ull << F.k);
    const uint32_t T = P.T, n = P.n, rule = P.rule, maxp = P.max_planets;
    uint32_t rounds = P.rounds[i], zeros = P.zeros[i];
    bool bad = false;

    if (FAST4) {
        uint32_t c0 = P.cur[i], c1 = P.cur[T + i], c2 = P.cur[2 * T + i], c3 = P.cur[3 * T + i];
        const uint32_t s0 = P.start[0], s1 = P.start[1], s2 = P.start[2], s3 = P.start[3];
        for (uint32_t it = P.slice; it; --it) {
            const uint32_t pp = c0 ^ c2, qq = c1 ^ c3;
            if (pp == qq) { st = S_BLOCKED; break; }                 /* sigma == 0: P_rounds is singular */
            const uint32_t P2 = O::sqr(F, pp), Q2 = O::sqr(F, qq);
            const uint32_t S4 = O::sqr(F, P2 ^ Q2);
            const uint32_t u0 = O::mul2(F, P2, c0, Q2, c2), u1 = O::mul2(F, P2, c1, Q2, c3);
            const uint32_t u2 = O::mul2(F, P2, c2, Q2, c0), u3 = O::mul2(F, P2, c3, Q2, c1);
            const bool z = (u0 == 0u) | (u1 == 0u) | (u2 == 0u) | (u3 == 0u);
            if (z && rule == R_INV_STRICT) { st = S_BLOCKED_ZERO; break; }   /* no new planet, no zero event */
            uint32_t e0, e1, e2, e3;
            if (rule == R_FROB) {                                      /* e_j = d_j^2 = (u_j / sigma^4)^2 */
                const uint32_t iS = O::inv(F, S4);
                if (!iS) { bad = true; break; }
                e0 = O::sqr(F, O::mul(F, u0, iS)); e1 = O::sqr(F, O::mul(F, u1, iS));
                e2 = O::sqr(F, O::mul(F, u2, iS)); e3 = O::sqr(F, O::mul(F, u3, iS));
            } else {                                                   /* e_j = sigma^4 / u_j, 0 -> 0 */
                const uint32_t v0 = u0 ? u0 : 1u, v1 = u1 ? u1 : 1u, v2 = u2 ? u2 : 1u, v3 = u3 ? u3 : 1u;
                const uint32_t m01 = O::mul(F, v0, v1), m23 = O::mul(F, v2, v3);
                const uint32_t mi = O::inv(F, O::mul(F, m01, m23));
                if (!mi) { bad = true; break; }
                const uint32_t im = O::mul(F, mi, S4);                 /* sigma^4 / (v0 v1 v2 v3) */
                const uint32_t i01 = O::mul(F, im, m23), i23 = O::mul(F, im, m01);
                e0 = u0 ? O::mul(F, i01, v1) : 0u; e1 = u1 ? O::mul(F, i01, v0) : 0u;
                e2 = u2 ? O::mul(F, i23, v3) : 0u; e3 = u3 ? O::mul(F, i23, v2) : 0u;
                if (rule == R_INV_FROB) {                              /* x^-2 = (x^-1)^2 */
                    e0 = O::sqr(F, e0); e1 = O::sqr(F, e1); e2 = O::sqr(F, e2); e3 = O::sqr(F, e3);
                }
            }
            if (e0 == s0 && e1 == s1 && e2 == s2 && e3 == s3) {      /* the closing round: P_r == P_0 */
                zeros += z ? 1u : 0u; ++rounds; st = S_LOOP; break;
            }
            if (rounds + 1u >= maxp) { st = S_CAPPED; break; }       /* count == max_planets: P_r is discarded */
            zeros += z ? 1u : 0u;
            ++rounds;
            c0 = e0; c1 = e1; c2 = e2; c3 = e3;
        }
        P.cur[i] = c0; P.cur[T + i] = c1; P.cur[2 * T + i] = c2; P.cur[3 * T + i] = c3;
    } else {
        uint32_t c[MAX_N], d[MAX_N], pre[MAX_N];
        for (uint32_t e = 0; e < n; ++e) c[e] = P.cur[e * T + i];
        for (uint32_t it = P.slice; it; --it) {
            const int ok = b_circ_inv<KW>(F, n, c, d);
            if (ok == 0) { st = S_BLOCKED; break; }
            if (ok < 0) { bad = true; break; }
            bool z = false;
            for (uint32_t e = 0; e < n; ++e) z |= (d[e] == 0u);
            if (z && rule == R_INV_STRICT) { st = S_BLOCKED_ZERO; break; }   /* no new planet, no zero event */
            if (rule == R_FROB) {
                for (uint32_t e = 0; e < n; ++e) d[e] = O::sqr(F, d[e]);
            } else {                                                   /* Montgomery batch inversion, 0 -> 0 */
                uint32_t acc = 1u;
                for (uint32_t e = 0; e < n; ++e) { if (d[e]) acc = O::mul(F, acc, d[e]); pre[e] = acc; }
                uint32_t ia = O::inv(F, acc);
                if (!ia) { bad = true; break; }
                for (uint32_t e = n - 1; e > 0; --e) {
                    if (d[e]) { const uint32_t t = O::mul(F, ia, pre[e - 1]); ia = O::mul(F, ia, d[e]); d[e] = t; }
                }
                d[0] = d[0] ? ia : 0u;
                if (rule == R_INV_FROB)
                    for (uint32_t e = 0; e < n; ++e) d[e] = O::sqr(F, d[e]);
            }
            bool eq = true;
            for (uint32_t e = 0; e < n; ++e) eq &= (d[e] == P.start[e]);
            if (eq) { zeros += z ? 1u : 0u; ++rounds; st = S_LOOP; break; }   /* the closing round: P_r == P_0 */
            if (rounds + 1u >= maxp) { st = S_CAPPED; break; }               /* count == max_planets: P_r discarded */
            zeros += z ? 1u : 0u;
            ++rounds;
            for (uint32_t e = 0; e < n; ++e) c[e] = d[e];
        }
        for (uint32_t e = 0; e < n; ++e) P.cur[e * T + i] = c[e];
    }
    if (bad) { atomicOr(&P.ctl[1], ERR_FLAG_REDUCIBLE); st = S_CANCELLED; }
    P.rounds[i] = rounds; P.zeros[i] = zeros; P.status[i] = st;
    if (st != S_RUNNING) atomicAdd(&P.ctl[0], 1u);
}

__global__ void kbin_init(kparams P)
{
    const uint32_t i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= P.count) return;
    for (uint32_t e = 0; e < P.n; ++e) P.cur[e * P.T + i] = P.start[e];
    P.status[i] = S_RUNNING; P.rounds[i] = 0u; P.zeros[i] = 0u;
}

/* Results: unfinished chains (cancel) report CH_CANCELLED with the planets reached so far. */
__global__ void kbin_final(kparams P, mgfe_batch_result *res)
{
    const uint32_t i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= P.count) return;
    uint32_t st = P.status[i];
    if (st == S_RUNNING) st = S_CANCELLED;
    unsigned long long h = MGFE_HASH_INIT;
    for (uint32_t e = 0; e < P.n; ++e) {
        const uint32_t v = P.cur[e * P.T + i];
        for (uint32_t t = 0; t < P.k; ++t) h = hash_mix(h, (v >> t) & 1u);
    }
    mgfe_batch_result r;
    r.status = st; r.rounds = P.rounds[i]; r.loop_len = (st == S_LOOP) ? P.rounds[i] : 0u;
    r.zero_events = P.zeros[i]; r.final_hash = h;
    res[i] = r;
}

/* ===================================================================================================== */
/*                  general GF(p^k), p < 2^32, k <= 64: digit arrays, multiply operands in shared memory  */
/* ===================================================================================================== */

/* Per-chain global scratch (word offsets; word w of chain i lives at scr[w*T + i], so a warp reads
 * consecutive words). An element is k consecutive words = k base-p digits, constant term first. */
#define GOFF_CUR(n, k)  (0u)
#define GOFF_R0(n, k)   ((n) * (k))
#define GOFF_R1(n, k)   (GOFF_R0(n, k) + ((n) + 1u) * (k))
#define GOFF_S0(n, k)   (GOFF_R1(n, k) + ((n) + 1u) * (k))
#define GOFF_S1(n, k)   (GOFF_S0(n, k) + ((n) + 1u) * (k))
#define GOFF_PRE(n, k)  (GOFF_S1(n, k) + ((n) + 1u) * (k))
#define GOFF_E0(n, k)   (GOFF_PRE(n, k) + (n) * (k))
#define GOFF_E1(n, k)   (GOFF_E0(n, k) + (k))
#define GOFF_E2(n, k)   (GOFF_E1(n, k) + (k))
#define GWORDS(n, k)    (GOFF_E2(n, k) + (k))

/* Per-thread dynamic shared memory (word offsets; word w of thread x at smem[w*GSB + x], GSB = block size, so a
 * warp's accesses are conflict-free): NF = (p - f_j) mod p and B (second product operand) with 8 zero words on
 * both sides (indices -8 .. k+7 are readable, so blocked loops need no bounds tests), F = f (k+1),
 * A = first operand, C = reduction quotient digits, U, V, GU, GV = extended Euclid state (k+1 each). */
#define SPAD        8u
#define SOFF_NF(k)  (SPAD)                                  /* NF[j] at SOFF_NF + j, j in [-8, k+7] */
#define SOFF_B(k)   ((k) + 3u * SPAD)                       /* after NF's tail pad and B's head pad */
#define SOFF_F(k)   (2u * (k) + 4u * SPAD)
#define SOFF_A(k)   (3u * (k) + 4u * SPAD + 1u)
#define SOFF_C(k)   (4u * (k) + 4u * SPAD + 1u)
#define SOFF_U(k)   (5u * (k) + 4u * SPAD + 1u)
#define SOFF_V(k)   (6u * (k) + 4u * SPAD + 2u)
#define SOFF_GU(k)  (7u * (k) + 4u * SPAD + 3u)
#define SOFF_GV(k)  (8u * (k) + 4u * SPAD + 4u)
#define SWORDS(k)   (9u * (k) + 4u * SPAD + 5u)

typedef unsigned long long ull;

#define GSB 16                  /* threads per block of the general kernels = shared-memory stride */

extern __shared__ uint32_t g_smem[];

typedef struct {
    uint32_t p, k;
    size_t T;                   /* global digit stride */
    ull bm;                     /* floor(2^64 / p) */
    uint32_t bm32;              /* floor(2^32 / p) */
    uint32_t r64;               /* 2^64 mod p */
    const uint32_t *itab;       /* scalar inverse table mod p (p <= 2^16) or NULL */
    uint32_t *NF, *F, *A, *B, *C, *U, *V, *GU, *GV;   /* this thread's shared arrays, index j at [j*GSB] */
} gctx;

/* Barrett reduction, x < 2^64, p < 2^32: bm = floor(2^64/p) = 2^64/p - e (0 <= e < 1), so
 * q = floor(x*bm / 2^64) = floor(x/p - x*e/2^64) is floor(x/p) or floor(x/p) - 1 (x*e/2^64 < 1): r < 2p. */
__device__ __forceinline__ uint32_t g_red(ull x, uint32_t p, ull bm)
{
    const ull q = __umul64hi(x, bm);
    const ull r = x - q * p;
    return (uint32_t)(r >= p ? r - p : r);
}
/* same for x < 2^32 with bm32 = floor(2^32/p) (p >= 2): r < 2p */
__device__ __forceinline__ uint32_t g_red32(uint32_t x, uint32_t p, uint32_t bm32)
{
    const uint32_t q = __umulhi(x, bm32);
    const uint32_t r = x - q * p;
    return r >= p ? r - p : r;
}
__device__ __forceinline__ uint32_t g_mulmod(uint32_t a, uint32_t b, uint32_t p, ull bm)
{
    return g_red((ull)a * b, p, bm);
}
/* scalar inverse by Fermat, a in [1, p) */
__device__ uint32_t g_sinv(uint32_t a, uint32_t p, ull bm)
{
    uint32_t e = p - 2u, r = 1u, b = a;
    while (e) {
        if (e & 1u) r = g_mulmod(r, b, p, bm);
        b = g_mulmod(b, b, p, bm);
        e >>= 1;
    }
    return r;
}

__device__ __forceinline__ uint32_t g_sinv_t(const gctx &G, uint32_t a)
{
    return G.itab ? G.itab[a] : g_sinv(a, G.p, G.bm);
}

/* element helpers on global scratch (digit stride T) */
__device__ __forceinline__ bool g_iszero(const gctx &G, const uint32_t *a)
{
    for (uint32_t t = 0; t < G.k; ++t) if (a[t * G.T]) return false;
    return true;
}
__device__ __forceinline__ void g_copy(const gctx &G, uint32_t *r, const uint32_t *a)
{
    for (uint32_t t = 0; t < G.k; ++t) r[t * G.T] = a[t * G.T];
}
__device__ __forceinline__ void g_setc(const gctx &G, uint32_t *r, uint32_t c)
{
    r[0] = c;
    for (uint32_t t = 1; t < G.k; ++t) r[t * G.T] = 0u;
}
__device__ __forceinline__ void g_sub(const gctx &G, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    const uint32_t p = G.p;
    for (uint32_t t = 0; t < G.k; ++t) {
        const uint32_t x = a[t * G.T], y = b[t * G.T];
        r[t * G.T] = (x >= y) ? x - y : (uint32_t)((ull)x + p - y);
    }
}
__device__ __forceinline__ void g_add(const gctx &G, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    const uint32_t p = G.p;
    for (uint32_t t = 0; t < G.k; ++t) {
        const ull s = (ull)a[t * G.T] + b[t * G.T];
        r[t * G.T] = (uint32_t)(s >= p ? s - p : s);
    }
}

/* Accumulators of the product sums. A sum collects at most k product and k-1 reduction terms, each <= (p-1)^2:
 *   MODE 2: uint32 when (2k-1)(p-1)^2 < 2^32 (e.g. GF(3301^40), every odd-p field with q <= 2^16),
 *   MODE 1: uint64 when (2k-1)(p-1)^2 < 2^64,
 *   MODE 0: 96 bits (uint64 + carry count, < 127 * 2^64) for the largest p; reduced as (lo mod p) + hi * (2^64 mod p). */
typedef struct { ull lo; uint32_t hi; } a96;
template <int MODE> struct gacc { typedef a96 t; };
template <> struct gacc<1> { typedef ull t; };
template <> struct gacc<2> { typedef uint32_t t; };
__device__ __forceinline__ void acc_zero(uint32_t &s) { s = 0u; }
__device__ __forceinline__ void acc_zero(ull &s) { s = 0ull; }
__device__ __forceinline__ void acc_zero(a96 &s) { s.lo = 0ull; s.hi = 0u; }
__device__ __forceinline__ void acc_mac(uint32_t &s, uint32_t a, uint32_t b) { s += a * b; }
__device__ __forceinline__ void acc_mac(ull &s, uint32_t a, uint32_t b) { s += (ull)a * b; }
__device__ __forceinline__ void acc_mac(a96 &s, uint32_t a, uint32_t b)
{
    const ull t = (ull)a * b;
    s.lo += t;
    s.hi += (s.lo < t) ? 1u : 0u;
}
__device__ __forceinline__ uint32_t acc_red(uint32_t s, const gctx &G) { return g_red32(s, G.p, G.bm32); }
__device__ __forceinline__ uint32_t acc_red(ull s, const gctx &G) { return g_red(s, G.p, G.bm); }
__device__ __forceinline__ uint32_t acc_red(const a96 &s, const gctx &G)
{
    return g_red((ull)g_red(s.lo, G.p, G.bm) + (ull)s.hi * G.r64, G.p, G.bm);
}

/* Tile kernels: S[q] += sum_{i=lo}^{hi} X[i] * Y[-(i+q)] (dn, Y = base pointer at position M) or
 * S[q] += sum_i X[i] * Y[q-i] (up, Y at position j0), q = 0..7. The 8 Y values form a window that slides by one
 * per step, so a step needs two shared loads (X[i+1], one new Y), prefetched one step ahead, and 8 independent
 * multiply-adds. Reads one X and one Y beyond the range: X is followed by other shared arrays, Y by its zero pad. */
template <typename acc>
__device__ __forceinline__ void g_tile_dn(acc *S, const uint32_t *X, const uint32_t *Y, int lo, int hi)
{
    if (lo > hi) return;
    uint32_t w[8];
#pragma unroll
    for (int q = 0; q < 8; ++q) w[q] = Y[-(lo + q) * GSB];
    uint32_t x = X[lo * GSB];
    for (int i = lo; i <= hi; ++i) {
        const uint32_t xn = X[(i + 1) * GSB], yn = Y[-(i + 8) * GSB];
#pragma unroll
        for (int q = 0; q < 8; ++q) acc_mac(S[q], x, w[q]);
#pragma unroll
        for (int q = 0; q < 7; ++q) w[q] = w[q + 1];
        w[7] = yn;
        x = xn;
    }
}
template <typename acc>
__device__ __forceinline__ void g_tile_up(acc *S, const uint32_t *X, const uint32_t *Y, int lo, int hi)
{
    if (lo > hi) return;
    uint32_t w[8];
#pragma unroll
    for (int q = 0; q < 8; ++q) w[q] = Y[(q - lo) * GSB];
    uint32_t x = X[lo * GSB];
    for (int i = lo; i <= hi; ++i) {
        const uint32_t xn = X[(i + 1) * GSB], yn = Y[-(i + 1) * GSB];
#pragma unroll
        for (int q = 0; q < 8; ++q) acc_mac(S[q], x, w[q]);
#pragma unroll
        for (int q = 7; q > 0; --q) w[q] = w[q - 1];
        w[0] = yn;
        x = xn;
    }
}

/* r = a*b mod f. The operands are staged in shared memory; every output digit is a register sum.
 * Product digit m: conv_m = sum_i a_i b_(m-i). Reduction: x^m == x^(m-k) * sum_j NF_j x^j for m >= k, so with the
 * quotient digits c_m (m = 2k-2 .. k, computed top-down, stored as C[m-k]) every digit m receives
 * sum_c C[c] * NF[m-c] over the c with c+k > m, 0 <= m-c <= k-1 and c <= k-2:
 *   c_m = (conv_m + sum_{c=m+1-k}^{k-2} C[c] NF[m-c]) mod p        (m >= k)
 *   r_j = (conv_j + sum_{c=0}^{min(j,k-2)} C[c] NF[j-c]) mod p     (j < k)
 * The digits are produced in tiles of 8 consecutive positions held in 8 register sums (g_tile_dn / g_tile_up: one
 * operand digit times a sliding window of 8 digits of the other, 8 independent multiply-adds per step); the zero
 * pads of B and NF make out-of-range terms vanish, so all 8 sums share one loop range. In the top part the sums
 * of a tile first collect the terms of the quotient digits already known (c+k > M); the terms between positions
 * of the same tile are added afterwards in order (a triangle of <= 28 MACs). Each sum still gets at most k
 * product and k-1 reduction terms (see gacc for the accumulator widths). r may alias a and/or b. */
template <int MODE>
__device__ __forceinline__ void g_mul(const gctx &G, uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    const uint32_t k = G.k, p = G.p;
    const size_t T = G.T;
    const ull bm = G.bm;
    if (k == 1u) { r[0] = g_mulmod(a[0], b[0], p, bm); return; }
    uint32_t *A = G.A, *B = G.B, *C = G.C;
    const uint32_t *NF = G.NF;
    for (uint32_t t = 0; t < k; ++t) { A[t * GSB] = a[t * T]; B[t * GSB] = b[t * T]; }
    typedef typename gacc<MODE>::t acc;
    const int K = (int)k;
    /* top tiles: positions M, M-1, .., M-7 (only those >= k are quotient digits) */
    for (int M = 2 * K - 2; M >= K; M -= 8) {
        acc S[8];
#pragma unroll
        for (int q = 0; q < 8; ++q) acc_zero(S[q]);
        const int ilo = (M - 7 - K + 1 > 0) ? M - 7 - K + 1 : 0, ihi = (M < K - 1) ? M : K - 1;
        g_tile_dn<acc>(S, A, B + M * GSB, ilo, ihi);          /* conv: B index M-q-i in [-8, k+6] */
        g_tile_dn<acc>(S, C, NF + M * GSB, M + 1 - K, K - 2); /* known quotient digits: NF index M-q-c in [-6, k-1] */
        uint32_t cv[8];
#pragma unroll
        for (int q = 0; q < 8; ++q) {
            if (M - q < K) break;
            acc t = S[q];
#pragma unroll
            for (int q2 = 0; q2 < q; ++q2) acc_mac(t, cv[q2], NF[(K - q + q2) * GSB]);
            cv[q] = acc_red(t, G);
            C[(M - q - K) * GSB] = cv[q];
        }
    }
    /* low tiles: digits j0 .. j0+7 of the result */
    for (int j0 = 0; j0 < K; j0 += 8) {
        acc S[8];
#pragma unroll
        for (int q = 0; q < 8; ++q) acc_zero(S[q]);
        const int ihi = (j0 + 7 < K - 1) ? j0 + 7 : K - 1;
        g_tile_up<acc>(S, A, B + j0 * GSB, 0, ihi);           /* conv: B index j0+q-i in [-8, k+6] */
        const int che = (j0 + 7 < K - 2) ? j0 + 7 : K - 2;
        g_tile_up<acc>(S, C, NF + j0 * GSB, 0, che);          /* reduction: NF index j0+q-c in [-8, k+6] */
#pragma unroll
        for (int q = 0; q < 8; ++q)
            if (j0 + q < K) r[(size_t)(j0 + q) * T] = acc_red(S[q], G);
    }
}

/* r = a^-1 by the extended Euclidean algorithm in GF(p)[x] on (f, a), state in shared memory, tracking only the
 * cofactor of a: U = GU*a, V = GV*a (mod f). Every quotient has degree >= 1, so deg GU, GV <= k-1. Returns false
 * if a == 0 or gcd(a, f) != 1 (only possible for a reducible f). r may alias a. k == 1: Fermat. */
__device__ __forceinline__ bool g_inv(const gctx &G, uint32_t *r, const uint32_t *a)
{
    const uint32_t k = G.k, p = G.p, sb = GSB;
    const size_t T = G.T;
    const ull bm = G.bm;
    if (k == 1u) {
        if (!a[0]) return false;
        r[0] = g_sinv_t(G, a[0]);
        return true;
    }
    uint32_t *U = G.U, *V = G.V, *GU = G.GU, *GV = G.GV;
    int du = (int)k, dv = -1, dgu = -1, dgv = 0;
    for (uint32_t j = 0; j <= k; ++j) { U[j * sb] = G.F[j * sb]; GU[j * sb] = 0u; GV[j * sb] = 0u; }
    for (uint32_t j = 0; j < k; ++j) { const uint32_t x = a[j * T]; V[j * sb] = x; if (x) dv = (int)j; }
    V[k * sb] = 0u;
    GV[0] = 1u;
    if (dv < 0) return false;
    while (dv > 0) {
        const uint32_t il = g_sinv_t(G, V[dv * sb]);
        while (du >= dv) {
            const int s = du - dv;
            const uint32_t cn = p - g_mulmod(U[du * sb], il, p, bm);      /* -(lc U / lc V), nonzero */
            for (int i = 0; i < dv; ++i) U[(i + s) * sb] = g_red(U[(i + s) * sb] + (ull)cn * V[i * sb], p, bm);
            U[du * sb] = 0u;
            for (int i = 0; i <= dgv; ++i) GU[(i + s) * sb] = g_red(GU[(i + s) * sb] + (ull)cn * GV[i * sb], p, bm);
            if (dgv + s > dgu) dgu = dgv + s;
            do { --du; } while (du >= 0 && U[du * sb] == 0u);
        }
        uint32_t *t = U; U = V; V = t;
        t = GU; GU = GV; GV = t;
        int x = du; du = dv; dv = x;
        x = dgu; dgu = dgv; dgv = x;
    }
    if (dv < 0) return false;                       /* remainder 0 before a constant: gcd non-constant */
    const uint32_t ic = g_sinv_t(G, V[0]);
    for (uint32_t j = 0; j < k; ++j) r[(size_t)j * T] = ((int)j <= dgv) ? g_mulmod(GV[j * sb], ic, p, bm) : 0u;
    return true;
}

/* r = a^p (Frobenius) by square-and-multiply over the bits of p; r must not alias a. */
template <int MODE>
__device__ void g_frob(const gctx &G, uint32_t *r, const uint32_t *a)
{
    const uint32_t p = G.p;
    g_copy(G, r, a);
    for (int b = 30 - __clz(p); b >= 0; --b) {
        g_mul<MODE>(G, r, r, r);
        if ((p >> b) & 1u) g_mul<MODE>(G, r, r, a);
    }
}

/* First row of C(c)^-1 = c(t)^-1 mod (t^n - 1) over GF(p^k), any n: the same extended Euclid as b_circ_inv with
 * element arrays (n+1 elements each). Returns 1 with *dout = the array holding the n result elements, 0 if
 * singular, -1 if an element inversion failed (modulus not irreducible). */
template <int MODE>
__device__ int g_circ_inv(const gctx &G, uint32_t n, const uint32_t *c, uint32_t *R0, uint32_t *R1,
                          uint32_t *S0, uint32_t *S1, uint32_t *E0, uint32_t *E1, uint32_t *E2, uint32_t **dout)
{
    const size_t ek = (size_t)G.k * G.T;            /* element stride */
    uint32_t *R[2], *S[2];
    int dr[2], ds[2];
    R[0] = R0; R[1] = R1; S[0] = S0; S[1] = S1;
    for (uint32_t i = 0; i <= n; ++i) {
        g_setc(G, R0 + i * ek, 0u); g_setc(G, S0 + i * ek, 0u); g_setc(G, S1 + i * ek, 0u);
    }
    g_setc(G, R0, G.p - 1u); g_setc(G, R0 + n * ek, 1u); dr[0] = (int)n;   /* r_0 = t^n - 1 */
    dr[1] = -1;
    for (uint32_t i = 0; i < n; ++i) {
        g_copy(G, R1 + i * ek, c + i * ek);
        if (!g_iszero(G, c + i * ek)) dr[1] = (int)i;
    }
    g_setc(G, R1 + n * ek, 0u);
    g_setc(G, S1, 1u); ds[0] = -1; ds[1] = 0;                               /* s_0 = 0, s_1 = 1 */
    int a = 0, b = 1;
    for (;;) {
        const int db = dr[b];
        if (db < 0) return 0;
        if (db == 0) {
            if (!g_inv(G, E0, R[b])) return -1;
            for (uint32_t i = 0; i < n; ++i) {
                uint32_t *di = S[b] + i * ek;
                if ((int)i <= ds[b]) g_mul<MODE>(G, di, di, E0); else g_setc(G, di, 0u);
            }
            *dout = S[b];
            return 1;
        }
        if (!g_inv(G, E0, R[b] + (size_t)db * ek)) return -1;               /* 1 / lc(r_b) */
        int da = dr[a];
        while (da >= db) {
            const int s = da - db;
            g_mul<MODE>(G, E1, R[a] + (size_t)da * ek, E0);                   /* quotient term q */
            for (int i = 0; i < db; ++i) {
                uint32_t *x = R[a] + (size_t)(i + s) * ek;
                g_mul<MODE>(G, E2, E1, R[b] + (size_t)i * ek);
                g_sub(G, x, x, E2);
            }
            g_setc(G, R[a] + (size_t)da * ek, 0u);
            for (int i = 0; i <= ds[b]; ++i) {
                uint32_t *x = S[a] + (size_t)(i + s) * ek;
                g_mul<MODE>(G, E2, E1, S[b] + (size_t)i * ek);
                g_sub(G, x, x, E2);
            }
            if (ds[b] + s > ds[a]) ds[a] = ds[b] + s;
            do { --da; } while (da >= 0 && g_iszero(G, R[a] + (size_t)da * ek));
        }
        dr[a] = da;
        a ^= 1; b ^= 1;
    }
}

/* Entrywise step of the round (any n): out_e = E(d_e). zm = bit mask of zero entries of d. Rules 0/1/3 invert all
 * nonzero entries with one inversion (Montgomery's trick: prefix products in out[], then walk back).
 * Returns false if the inversion failed (modulus not irreducible). */
template <int MODE>
__device__ bool g_entrywise(const gctx &G, uint32_t n, uint32_t rule, const uint32_t *d, uint32_t zm,
                            uint32_t *out, uint32_t *E0, uint32_t *E1)
{
    const size_t ek = (size_t)G.k * G.T;
    if (rule == R_FROB) {
        for (uint32_t e = 0; e < n; ++e) g_frob<MODE>(G, out + e * ek, d + e * ek);
        return true;
    }
    g_setc(G, E0, 1u);
    for (uint32_t e = 0; e < n; ++e) {                       /* out_e = product of the nonzero d_0..d_e */
        if (!((zm >> e) & 1u)) g_mul<MODE>(G, E0, E0, d + e * ek);
        g_copy(G, out + e * ek, E0);
    }
    if (!g_inv(G, E0, E0)) return false;                     /* E0 = 1 / (product of all nonzero d) */
    for (uint32_t e = n - 1u; e > 0u; --e) {
        uint32_t *oe = out + e * ek;
        if ((zm >> e) & 1u) { g_setc(G, oe, 0u); continue; }
        g_mul<MODE>(G, E1, E0, oe - ek);                      /* 1/d_e = E0 * (product up to e-1) */
        g_mul<MODE>(G, E0, E0, d + e * ek);                   /* E0 = 1 / (product up to e-1) */
        g_copy(G, oe, E1);
    }
    if (zm & 1u) g_setc(G, out, 0u); else g_copy(G, out, E0);
    if (rule == R_INV_FROB) {
        for (uint32_t e = 0; e < n; ++e) {
            if ((zm >> e) & 1u) continue;
            g_frob<MODE>(G, E1, out + e * ek);
            g_copy(G, out + e * ek, E1);
        }
    }
    return true;
}

/* One round for n == 4 in any characteristic. With u = t^2 (u^2 = 1 mod t^4 - 1):
 * c(t) c(-t) = E(u)^2 - u O(u)^2 = alpha + beta u, E = c0 + c2 u, O = c1 + c3 u,
 *   alpha = c0^2 + c2^2 - 2 c1 c3,  beta = 2 c0 c2 - c1^2 - c3^2,
 * and (alpha + beta u)(alpha - beta u) = alpha^2 - beta^2 = N. Hence c^-1 = c(-t) (alpha - beta t^2) / N, C(c) is
 * singular iff N = (alpha - beta)(alpha + beta) = 0 (t -> -t is a ring automorphism, so c(-t) is a unit with c),
 * and the inverse row is d_j = u_j / N with
 *   u0 = c0 alpha - c2 beta, u1 = c3 beta - c1 alpha, u2 = c2 alpha - c0 beta, u3 = c1 beta - c3 alpha.
 * 25 products and one inversion per round instead of ~45 products and 5 inversions for the general Euclid.
 * Workspace W: 20 elements (R0, R1, S0, S1 of the generic layout), E0..E2. Returns 0 if singular, else 1 with
 * u_j in W[11..14], N in W[10] and *zm = zero mask of the inverse row. */
template <int MODE>
__device__ int g4_inverse(const gctx &G, const uint32_t *cur, uint32_t *W, uint32_t *zm)
{
    const size_t ek = (size_t)G.k * G.T;
    const uint32_t *c0 = cur, *c1 = cur + ek, *c2 = cur + 2 * ek, *c3 = cur + 3 * ek;
    uint32_t *q0 = W, *q1 = W + ek, *q2 = W + 2 * ek, *q3 = W + 3 * ek, *h13 = W + 4 * ek, *h02 = W + 5 * ek;
    uint32_t *al = W + 6 * ek, *be = W + 7 * ek, *apb = W + 8 * ek, *amb = W + 9 * ek, *N = W + 10 * ek;
    uint32_t *u = W + 11 * ek, *t = W + 15 * ek;
    g_mul<MODE>(G, q0, c0, c0); g_mul<MODE>(G, q1, c1, c1); g_mul<MODE>(G, q2, c2, c2); g_mul<MODE>(G, q3, c3, c3);
    g_mul<MODE>(G, h13, c1, c3); g_mul<MODE>(G, h02, c0, c2);
    g_add(G, al, q0, q2); g_sub(G, al, al, h13); g_sub(G, al, al, h13);          /* alpha */
    g_add(G, be, h02, h02); g_sub(G, be, be, q1); g_sub(G, be, be, q3);          /* beta */
    g_add(G, apb, al, be); g_sub(G, amb, al, be);
    if (g_iszero(G, apb) || g_iszero(G, amb)) return 0;
    g_mul<MODE>(G, N, amb, apb);
    g_mul<MODE>(G, t, c0, al); g_mul<MODE>(G, u, c2, be); g_sub(G, u, t, u);
    g_mul<MODE>(G, t, c3, be); g_mul<MODE>(G, u + ek, c1, al); g_sub(G, u + ek, t, u + ek);
    g_mul<MODE>(G, t, c2, al); g_mul<MODE>(G, u + 2 * ek, c0, be); g_sub(G, u + 2 * ek, t, u + 2 * ek);
    g_mul<MODE>(G, t, c1, be); g_mul<MODE>(G, u + 3 * ek, c3, al); g_sub(G, u + 3 * ek, t, u + 3 * ek);
    uint32_t z = 0u;
    for (uint32_t j = 0; j < 4u; ++j) if (g_iszero(G, u + j * ek)) z |= 1u << j;
    *zm = z;
    return 1;
}

/* Entrywise step for n == 4 from u_j and N (W as in g4_inverse): e_j = N / u_j (rules 0/1), (N / u_j)^p (rule 3),
 * (u_j / N)^p (rule 2); 0 stays 0. Rules 0/1/3 use one inversion for all four entries. Returns false if an
 * inversion failed (modulus not irreducible). */
template <int MODE>
__device__ bool g4_entrywise(const gctx &G, uint32_t rule, uint32_t *W, uint32_t zm, uint32_t *out,
                             uint32_t *E0, uint32_t *E1, uint32_t *E2)
{
    const size_t ek = (size_t)G.k * G.T;
    uint32_t *N = W + 10 * ek, *u = W + 11 * ek, *t = W + 15 * ek;
    uint32_t *m01 = W + 16 * ek, *m23 = W + 17 * ek, *m = W + 18 * ek, *im = W + 19 * ek;
    if (rule == R_FROB) {
        if (!g_inv(G, im, N)) return false;
        for (uint32_t j = 0; j < 4u; ++j) {
            g_mul<MODE>(G, t, u + j * ek, im);
            g_frob<MODE>(G, out + j * ek, t);
        }
        return true;
    }
    for (uint32_t j = 0; j < 4u; ++j) if ((zm >> j) & 1u) g_setc(G, u + j * ek, 1u);   /* skip zeros */
    g_mul<MODE>(G, m01, u, u + ek); g_mul<MODE>(G, m23, u + 2 * ek, u + 3 * ek);
    g_mul<MODE>(G, m, m01, m23);
    if (!g_inv(G, im, m)) return false;
    g_mul<MODE>(G, im, im, N);                                       /* N / (v0 v1 v2 v3) */
    g_mul<MODE>(G, E0, im, m23); g_mul<MODE>(G, E1, im, m01);         /* N/(v0 v1), N/(v2 v3) */
    g_mul<MODE>(G, out, E0, u + ek); g_mul<MODE>(G, out + ek, E0, u);
    g_mul<MODE>(G, out + 2 * ek, E1, u + 3 * ek); g_mul<MODE>(G, out + 3 * ek, E1, u + 2 * ek);
    for (uint32_t j = 0; j < 4u; ++j) {
        uint32_t *o = out + j * ek;
        if ((zm >> j) & 1u) { g_setc(G, o, 0u); continue; }
        if (rule == R_INV_FROB) { g_frob<MODE>(G, E2, o); g_copy(G, o, E2); }
    }
    return true;
}

/* shared-memory arrays of this thread; the per-chain constants NF and F are loaded once per launch */
__device__ __forceinline__ void g_setup(const kparams &P, uint32_t i, gctx &G)
{
    const uint32_t k = P.k, sb = GSB;
    const size_t T = P.T;
    uint32_t *sm = g_smem + threadIdx.x;
    G.p = P.p; G.k = k; G.T = T; G.bm = P.bm; G.bm32 = P.bm32; G.r64 = P.r64; G.itab = P.itab;
    G.NF = sm + SOFF_NF(k) * sb; G.F = sm + SOFF_F(k) * sb;
    G.A = sm + SOFF_A(k) * sb; G.B = sm + SOFF_B(k) * sb; G.C = sm + SOFF_C(k) * sb;
    G.U = sm + SOFF_U(k) * sb; G.V = sm + SOFF_V(k) * sb; G.GU = sm + SOFF_GU(k) * sb; G.GV = sm + SOFF_GV(k) * sb;
    for (uint32_t j = 0; j < k; ++j) G.NF[j * sb] = P.c1[(size_t)j * T + i];
    for (uint32_t j = 1; j <= SPAD; ++j) {                  /* zero pads of NF and B */
        G.NF[-(int)j * (int)sb] = 0u; G.NF[(k - 1u + j) * sb] = 0u;
        G.B[-(int)j * (int)sb] = 0u; G.B[(k - 1u + j) * sb] = 0u;
    }
    for (uint32_t j = 0; j <= k; ++j) G.F[j * sb] = P.c0[(size_t)j * T + i];
}

/* General kernel: up to P.slice rounds for each running chain in [lo, hi). FAST4: n == 4 closed form. */
template <int MODE, int FAST4>
__global__ void __launch_bounds__(GSB) kgen(kparams P)
{
    const uint32_t i = P.lo + blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= P.hi) return;
    uint32_t st = P.status[i];
    if (st != S_RUNNING) return;
    const uint32_t n = P.n, k = P.k, rule = P.rule, maxp = P.max_planets;
    const size_t T = P.T;
    gctx G;
    g_setup(P, i, G);
    uint32_t *base = P.scr + i;
    uint32_t *CUR = base + (size_t)GOFF_CUR(n, k) * T, *PRE = base + (size_t)GOFF_PRE(n, k) * T;
    uint32_t *R0 = base + (size_t)GOFF_R0(n, k) * T, *R1 = base + (size_t)GOFF_R1(n, k) * T;
    uint32_t *S0 = base + (size_t)GOFF_S0(n, k) * T, *S1 = base + (size_t)GOFF_S1(n, k) * T;
    uint32_t *E0 = base + (size_t)GOFF_E0(n, k) * T, *E1 = base + (size_t)GOFF_E1(n, k) * T;
    uint32_t *E2 = base + (size_t)GOFF_E2(n, k) * T;
    const size_t ek = (size_t)k * T;
    const uint32_t nk = n * k;
    uint32_t rounds = P.rounds[i], zeros = P.zeros[i];
    bool bad = false;
    for (uint32_t it = P.slice; it; --it) {
        uint32_t zm = 0u;
        if (FAST4) {                                         /* R0..S1 are 20 consecutive elements for n == 4 */
            if (!g4_inverse<MODE>(G, CUR, R0, &zm)) { st = S_BLOCKED; break; }
            if (zm && rule == R_INV_STRICT) { st = S_BLOCKED_ZERO; break; }   /* no new planet, no zero event */
            if (!g4_entrywise<MODE>(G, rule, R0, zm, PRE, E0, E1, E2)) { bad = true; break; }
        } else {
            uint32_t *d = 0;
            const int ok = g_circ_inv<MODE>(G, n, CUR, R0, R1, S0, S1, E0, E1, E2, &d);
            if (ok == 0) { st = S_BLOCKED; break; }
            if (ok < 0) { bad = true; break; }
            for (uint32_t e = 0; e < n; ++e) if (g_iszero(G, d + e * ek)) zm |= 1u << e;
            if (zm && rule == R_INV_STRICT) { st = S_BLOCKED_ZERO; break; }   /* no new planet, no zero event */
            if (!g_entrywise<MODE>(G, n, rule, d, zm, PRE, E0, E1)) { bad = true; break; }
        }
        bool eq = true;
        for (uint32_t w = 0; w < nk; ++w) if (PRE[(size_t)w * T] != P.start[w]) { eq = false; break; }
        if (eq) { zeros += zm ? 1u : 0u; ++rounds; st = S_LOOP; break; }      /* the closing round: P_r == P_0 */
        if (rounds + 1u >= maxp) { st = S_CAPPED; break; }                     /* count == max_planets: P_r discarded */
        zeros += zm ? 1u : 0u;
        ++rounds;
        for (uint32_t w = 0; w < nk; ++w) CUR[(size_t)w * T] = PRE[(size_t)w * T];
    }
    if (bad) { atomicOr(&P.ctl[1], ERR_FLAG_REDUCIBLE); st = S_CANCELLED; }
    P.rounds[i] = rounds; P.zeros[i] = zeros; P.status[i] = st;
    if (st != S_RUNNING) atomicAdd(&P.ctl[0], 1u);
}

/* Rabin's irreducibility test on the GPU (SPEC 1.6), resumable: f is irreducible iff x^(p^k) == x (mod f) and
 * gcd(x^(p^(k/r)) - x, f) = 1 for every prime r | k. Y = x^(p^j) lives in E0, j in zeros[i]. A gcd check is an
 * invertibility test of h = Y - x (g_inv fails iff h == 0 or gcd(h, f) != 1). Finished chains count in ctl[0];
 * a reducible modulus sets ERR_FLAG_REDUCIBLE. Only used for k >= 2. */
template <int MODE>
__global__ void __launch_bounds__(GSB) kirr(kparams P)
{
    const uint32_t i = P.lo + blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= P.hi) return;
    if (P.status[i] != S_RUNNING) return;
    const uint32_t n = P.n, k = P.k;
    const size_t T = P.T;
    gctx G;
    g_setup(P, i, G);
    uint32_t *base = P.scr + i;
    uint32_t *Y = base + (size_t)GOFF_E0(n, k) * T, *Z = base + (size_t)GOFF_E1(n, k) * T;
    uint32_t *H = base + (size_t)GOFF_E2(n, k) * T;
    uint32_t j = P.zeros[i], st = S_RUNNING;
    for (uint32_t it = P.slice; it && j < k; --it) {
        g_frob<MODE>(G, Z, Y);
        g_copy(G, Y, Z);
        ++j;
        if (j < k && ((P.jmask >> j) & 1ull)) {
            g_copy(G, H, Y);
            H[T] = (uint32_t)(((ull)H[T] + P.p - 1u) % P.p);         /* h = Y - x */
            if (!g_inv(G, H, H)) { st = S_CANCELLED; break; }
        }
        if (j == k) {
            bool isx = (Y[0] == 0u) && (Y[T] == 1u);
            for (uint32_t t = 2; t < k; ++t) isx = isx && (Y[t * T] == 0u);
            st = isx ? S_LOOP : S_CANCELLED;                         /* S_LOOP marks "passed" here */
        }
    }
    P.zeros[i] = j;
    if (st == S_CANCELLED) atomicOr(&P.ctl[1], ERR_FLAG_REDUCIBLE);
    if (st != S_RUNNING) { P.status[i] = st; atomicAdd(&P.ctl[0], 1u); }
}

/* phase 0: Rabin state (Y = x, j = 0); phase 1: chains (CUR = P_0, counters 0) */
__global__ void kgen_init(kparams P, int phase)
{
    const uint32_t i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= P.count) return;
    const uint32_t n = P.n, k = P.k;
    const size_t T = P.T;
    uint32_t *base = P.scr + i;
    if (phase == 0) {
        uint32_t *Y = base + (size_t)GOFF_E0(n, k) * T;
        for (uint32_t t = 0; t < k; ++t) Y[t * T] = (t == 1u) ? 1u : 0u;
    } else {
        uint32_t *CUR = base + (size_t)GOFF_CUR(n, k) * T;
        for (uint32_t w = 0; w < n * k; ++w) CUR[(size_t)w * T] = P.start[w];
    }
    P.status[i] = S_RUNNING; P.rounds[i] = 0u; P.zeros[i] = 0u;
}

__global__ void kgen_final(kparams P, mgfe_batch_result *res)
{
    const uint32_t i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= P.count) return;
    uint32_t st = P.status[i];
    if (st == S_RUNNING) st = S_CANCELLED;
    const uint32_t *CUR = P.scr + i + (size_t)GOFF_CUR(P.n, P.k) * P.T;
    unsigned long long h = MGFE_HASH_INIT;
    for (uint32_t w = 0; w < P.n * P.k; ++w) h = hash_mix(h, CUR[(size_t)w * P.T]);
    mgfe_batch_result r;
    r.status = st; r.rounds = P.rounds[i]; r.loop_len = (st == S_LOOP) ? P.rounds[i] : 0u;
    r.zero_events = P.zeros[i]; r.final_hash = h;
    res[i] = r;
}

/* ===================================================================================================== */
/*              small fields, p odd, q = p^k <= 2^20: logarithms in one canonical field (Zech)            */
/* ===================================================================================================== */
/* All chains of a batch run in one canonical copy K0 = GF(p)[x]/(f_0) of GF(q). Chain i's field
 * GF(p)[x]/(f_i) maps isomorphically onto K0 by x -> r_i, a root of f_i in K0 (host: h_log_setup); field
 * isomorphisms commute with every step of a round (matrix inverse, entrywise inverse, Frobenius), keep 0 and
 * singularity, and are injective, so the image chain has the same statuses, rounds and zero events, and its last
 * planet maps back to the original one (the host undoes the map before hashing). In K0 an element is its discrete
 * logarithm to a primitive element g (LZ for 0): products, inverses and Frobenius are additions / negations /
 * multiplications mod q-1, a sum is a*(1 + b/a) with the Zech table zech[d] = log(1 + g^d). */
#define LZ 0xFFFFFFFFu

typedef struct {
    uint32_t qm1, lneg, ltwo, p;    /* q-1, log(-1) = (q-1)/2, log 2, p */
    const uint32_t *zech;
} lfld;

__device__ __forceinline__ uint32_t l_addm(uint32_t a, uint32_t b, uint32_t m) { const uint32_t s = a + b; return s >= m ? s - m : s; }
__device__ __forceinline__ uint32_t l_mul(const lfld &F, uint32_t a, uint32_t b) { return (a == LZ || b == LZ) ? LZ : l_addm(a, b, F.qm1); }
__device__ __forceinline__ uint32_t l_inv(const lfld &F, uint32_t a) { return a == 0u ? 0u : F.qm1 - a; }      /* a != LZ */
__device__ __forceinline__ uint32_t l_neg(const lfld &F, uint32_t a) { return a == LZ ? LZ : l_addm(a, F.lneg, F.qm1); }
__device__ __forceinline__ uint32_t l_add(const lfld &F, uint32_t a, uint32_t b)
{
    if (a == LZ) return b;
    if (b == LZ) return a;
    const uint32_t dd = (b >= a) ? b - a : b + F.qm1 - a;           /* log(b/a) */
    const uint32_t z = __ldg(F.zech + dd);                          /* log(1 + b/a), LZ if b = -a */
    return z == LZ ? LZ : l_addm(a, z, F.qm1);
}
__device__ __forceinline__ uint32_t l_sub(const lfld &F, uint32_t a, uint32_t b) { return l_add(F, a, l_neg(F, b)); }
__device__ __forceinline__ uint32_t l_frob(const lfld &F, uint32_t a) { return a == LZ ? LZ : (uint32_t)(((ull)a * F.p) % F.qm1); }

/* c(t)^-1 mod t^n - 1 in log form: b_circ_inv with Zech arithmetic. 1 = ok, 0 = singular. */
__device__ int l_circ_inv(const lfld &F, uint32_t n, const uint32_t *c, uint32_t *d)
{
    uint32_t R[2][MAX_N + 1], S[2][MAX_N + 1];
    int dr[2], ds[2];
    for (uint32_t i = 0; i <= n; ++i) { R[0][i] = LZ; R[1][i] = LZ; S[0][i] = LZ; S[1][i] = LZ; }
    R[0][0] = F.lneg; R[0][n] = 0u; dr[0] = (int)n;                  /* t^n - 1 */
    dr[1] = -1;
    for (uint32_t i = 0; i < n; ++i) { R[1][i] = c[i]; if (c[i] != LZ) dr[1] = (int)i; }
    S[1][0] = 0u; ds[0] = -1; ds[1] = 0;
    int a = 0, b = 1;
    for (;;) {
        const int db = dr[b];
        if (db < 0) return 0;
        if (db == 0) {
            const uint32_t gi = l_inv(F, R[b][0]);
            for (uint32_t i = 0; i < n; ++i) d[i] = ((int)i <= ds[b]) ? l_mul(F, S[b][i], gi) : LZ;
            return 1;
        }
        const uint32_t il = l_inv(F, R[b][db]);
        int da = dr[a];
        while (da >= db) {
            const int s = da - db;
            const uint32_t q = l_mul(F, R[a][da], il);
            for (int i = 0; i < db; ++i) R[a][i + s] = l_sub(F, R[a][i + s], l_mul(F, q, R[b][i]));
            R[a][da] = LZ;
            for (int i = 0; i <= ds[b]; ++i) S[a][i + s] = l_sub(F, S[a][i + s], l_mul(F, q, S[b][i]));
            if (ds[b] + s > ds[a]) ds[a] = ds[b] + s;
            do { --da; } while (da >= 0 && R[a][da] == LZ);
        }
        dr[a] = da;
        a ^= 1; b ^= 1;
    }
}

/* Log kernel: up to P.slice rounds per running chain. cur and the per-chain start (P.c0) hold logarithms.
 * FAST4: n = 4 closed form of g4_inverse with Zech arithmetic (10 table lookups per round). */
template <int FAST4>
__global__ void __launch_bounds__(256) klog(kparams P)
{
    const uint32_t i = P.lo + blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= P.hi) return;
    uint32_t st = P.status[i];
    if (st != S_RUNNING) return;
    lfld F;
    F.qm1 = P.qm1; F.lneg = P.lneg; F.ltwo = P.ltwo; F.p = P.p; F.zech = P.zech;
    const uint32_t T = P.T, n = P.n, rule = P.rule, maxp = P.max_planets;
    uint32_t rounds = P.rounds[i], zeros = P.zeros[i];
    if (FAST4) {
        uint32_t c0 = P.cur[i], c1 = P.cur[T + i], c2 = P.cur[2 * T + i], c3 = P.cur[3 * T + i];
        const uint32_t s0 = P.c0[i], s1 = P.c0[T + i], s2 = P.c0[2 * T + i], s3 = P.c0[3 * T + i];
        for (uint32_t it = P.slice; it; --it) {
            const uint32_t q0 = l_mul(F, c0, c0), q1 = l_mul(F, c1, c1), q2 = l_mul(F, c2, c2), q3 = l_mul(F, c3, c3);
            const uint32_t h13 = l_mul(F, F.ltwo, l_mul(F, c1, c3)), h02 = l_mul(F, F.ltwo, l_mul(F, c0, c2));
            const uint32_t al = l_sub(F, l_add(F, q0, q2), h13);                    /* c0^2 + c2^2 - 2 c1 c3 */
            const uint32_t be = l_sub(F, l_sub(F, h02, q1), q3);                    /* 2 c0 c2 - c1^2 - c3^2 */
            const uint32_t apb = l_add(F, al, be), amb = l_sub(F, al, be);
            if (apb == LZ || amb == LZ) { st = S_BLOCKED; break; }
            const uint32_t N = l_mul(F, amb, apb);
            const uint32_t u0 = l_sub(F, l_mul(F, c0, al), l_mul(F, c2, be)), u1 = l_sub(F, l_mul(F, c3, be), l_mul(F, c1, al));
            const uint32_t u2 = l_sub(F, l_mul(F, c2, al), l_mul(F, c0, be)), u3 = l_sub(F, l_mul(F, c1, be), l_mul(F, c3, al));
            const bool z = (u0 == LZ) | (u1 == LZ) | (u2 == LZ) | (u3 == LZ);
            if (z && rule == R_INV_STRICT) { st = S_BLOCKED_ZERO; break; }       /* no new planet, no zero event */
            uint32_t e0, e1, e2, e3;
            if (rule == R_FROB) {                                                    /* (u_j / N)^p */
                const uint32_t iN = l_inv(F, N);
                e0 = l_frob(F, l_mul(F, u0, iN)); e1 = l_frob(F, l_mul(F, u1, iN));
                e2 = l_frob(F, l_mul(F, u2, iN)); e3 = l_frob(F, l_mul(F, u3, iN));
            } else {                                                                 /* N / u_j, 0 -> 0 */
                e0 = (u0 == LZ) ? LZ : l_mul(F, N, l_inv(F, u0)); e1 = (u1 == LZ) ? LZ : l_mul(F, N, l_inv(F, u1));
                e2 = (u2 == LZ) ? LZ : l_mul(F, N, l_inv(F, u2)); e3 = (u3 == LZ) ? LZ : l_mul(F, N, l_inv(F, u3));
                if (rule == R_INV_FROB) { e0 = l_frob(F, e0); e1 = l_frob(F, e1); e2 = l_frob(F, e2); e3 = l_frob(F, e3); }
            }
            if (e0 == s0 && e1 == s1 && e2 == s2 && e3 == s3) {                  /* the closing round: P_r == P_0 */
                zeros += z ? 1u : 0u; ++rounds; st = S_LOOP; break;
            }
            if (rounds + 1u >= maxp) { st = S_CAPPED; break; }                   /* count == max_planets: P_r discarded */
            zeros += z ? 1u : 0u;
            ++rounds;
            c0 = e0; c1 = e1; c2 = e2; c3 = e3;
        }
        P.cur[i] = c0; P.cur[T + i] = c1; P.cur[2 * T + i] = c2; P.cur[3 * T + i] = c3;
    } else {
        uint32_t c[MAX_N], d[MAX_N];
        for (uint32_t e = 0; e < n; ++e) c[e] = P.cur[e * T + i];
        for (uint32_t it = P.slice; it; --it) {
            if (!l_circ_inv(F, n, c, d)) { st = S_BLOCKED; break; }
            bool z = false;
            for (uint32_t e = 0; e < n; ++e) z |= (d[e] == LZ);
            if (z && rule == R_INV_STRICT) { st = S_BLOCKED_ZERO; break; }       /* no new planet, no zero event */
            for (uint32_t e = 0; e < n; ++e) {
                uint32_t x = d[e];
                if (rule == R_FROB) x = l_frob(F, x);
                else if (x != LZ) { x = l_inv(F, x); if (rule == R_INV_FROB) x = l_frob(F, x); }
                d[e] = x;
            }
            bool eq = true;
            for (uint32_t e = 0; e < n; ++e) eq &= (d[e] == P.c0[e * T + i]);
            if (eq) { zeros += z ? 1u : 0u; ++rounds; st = S_LOOP; break; }      /* the closing round: P_r == P_0 */
            if (rounds + 1u >= maxp) { st = S_CAPPED; break; }                   /* count == max_planets: P_r discarded */
            zeros += z ? 1u : 0u;
            ++rounds;
            for (uint32_t e = 0; e < n; ++e) c[e] = d[e];
        }
        for (uint32_t e = 0; e < n; ++e) P.cur[e * T + i] = c[e];
    }
    P.rounds[i] = rounds; P.zeros[i] = zeros; P.status[i] = st;
    if (st != S_RUNNING) atomicAdd(&P.ctl[0], 1u);
}

__global__ void klog_init(kparams P)
{
    const uint32_t i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= P.count) return;
    for (uint32_t e = 0; e < P.n; ++e) P.cur[e * P.T + i] = P.c0[e * P.T + i];
    P.status[i] = S_RUNNING; P.rounds[i] = 0u; P.zeros[i] = 0u;
}

/* ===================================================================================================== */
/*                                                 host                                                  */
/* ===================================================================================================== */

static int h_is_prime(uint32_t p)
{
    if (p < 2u) return 0;
    if (p % 2u == 0u) return p == 2u;
    for (uint32_t q = 3u; (uint64_t)q * q <= p; q += 2u)
        if (p % q == 0u) return 0;
    return 1;
}

/* bit j set iff j = k / r for a prime r dividing k (the gcd checks of Rabin's test) */
static uint64_t h_rabin_jmask(uint32_t k)
{
    uint64_t m = 0;
    uint32_t x = k;
    for (uint32_t r = 2u; r <= x; ++r) {
        if (x % r) continue;
        m |= 1ull << (k / r);
        while (x % r == 0u) x /= r;
    }
    return m;
}

/* GF(2)[x] helpers for k <= 32 (f has bit k set) */
static uint64_t h_bmulmod(uint64_t a, uint64_t b, uint64_t f, uint32_t k)
{
    uint64_t r = 0;
    for (int i = (int)k - 1; i >= 0; --i) {
        r <<= 1;
        if ((r >> k) & 1u) r ^= f;
        if ((b >> i) & 1u) r ^= a;
    }
    return r;
}
static int h_bdeg(uint64_t a)
{
    int d = -1;
    while (a) { ++d; a >>= 1; }
    return d;
}
static uint64_t h_bgcd(uint64_t a, uint64_t b)
{
    while (b) {
        const int db = h_bdeg(b);
        int da;
        while ((da = h_bdeg(a)) >= db) a ^= b << (da - db);
        const uint64_t t = a; a = b; b = t;
    }
    return a;
}
/* Rabin: f (degree k) irreducible iff x^(2^k) == x mod f and gcd(x^(2^(k/r)) - x, f) = 1 for primes r | k */
static int h_bin_irreducible(uint64_t f, uint32_t k)
{
    uint64_t xs[MAX_K_BIN + 1];
    if (k == 1u) return 1;
    if (!(f & 1u)) return 0;
    xs[0] = 2u;
    for (uint32_t j = 1; j <= k; ++j) xs[j] = h_bmulmod(xs[j - 1], xs[j - 1], f, k);
    if (xs[k] != 2u) return 0;
    const uint64_t jm = h_rabin_jmask(k);
    for (uint32_t j = 1; j < k; ++j)
        if (((jm >> j) & 1u) && h_bgcd(xs[j] ^ 2u, f) != 1u) return 0;
    return 1;
}
/* mu' = floor(x^2k / f) mod x^k: q_j = quot(x^j, f), r_j = x^j mod f, x^(j+1) = (x q_j) f + x r_j */
static uint32_t h_bin_mu(uint64_t f, uint32_t k)
{
    uint64_t q = 0, r = 1;
    for (uint32_t j = 0; j < 2u * k; ++j) {
        q <<= 1; r <<= 1;
        if ((r >> k) & 1u) { r ^= f; q |= 1u; }
    }
    return (uint32_t)(q & ((1ull << k) - 1u));
}

/* ---- log kernel setup (p odd, q <= 2^20): canonical field K0, Zech table, roots of the IRRs ---- */
#define LOG_QMAX (1u << 20)

typedef struct {
    uint32_t p, k, q, qm1;
    uint32_t f0[24];             /* modulus of K0 (k >= 2; q <= 2^20 and p >= 3 give k <= 12) */
    uint32_t *ex, *lg, *zech;    /* ex[i] = g^i, lg[c] = log c (lg[0] = LZ), zech[d] = log(1 + g^d) */
    uint32_t *minv;              /* per chain k x k matrix mod p: digits in K0 -> digits of the chain's basis */
} hlog;

/* product in K0 of canonical integers (base-p digits, constant first) */
static uint32_t hk_mul(const hlog *H, uint32_t a, uint32_t b)
{
    const uint32_t p = H->p, k = H->k;
    if (k == 1u) return (uint32_t)((uint64_t)a * b % p);
    uint32_t da[24], db[24];
    uint64_t t[48];
    for (uint32_t j = 0; j < k; ++j) { da[j] = a % p; a /= p; db[j] = b % p; b /= p; }
    for (uint32_t j = 0; j < 2u * k; ++j) t[j] = 0;
    for (uint32_t i = 0; i < k; ++i)
        for (uint32_t j = 0; j < k; ++j) t[i + j] = (t[i + j] + (uint64_t)da[i] * db[j]) % p;
    for (int m = 2 * (int)k - 2; m >= (int)k; --m) {
        const uint64_t c = t[m];
        if (c) for (uint32_t j = 0; j < k; ++j) t[m - k + j] = (t[m - k + j] + c * (p - H->f0[j])) % p;
    }
    uint32_t r = 0;
    for (int j = (int)k - 1; j >= 0; --j) r = r * p + (uint32_t)t[j];
    return r;
}
static uint32_t hk_pow(const hlog *H, uint32_t a, uint32_t e)
{
    uint32_t r = 1u;
    while (e) { if (e & 1u) r = hk_mul(H, r, a); a = hk_mul(H, a, a); e >>= 1; }
    return r;
}
static int hk_primitive(const hlog *H, uint32_t g, const uint32_t *pr, int npr)
{
    if (hk_pow(H, g, H->qm1) != 1u) return 0;
    for (int i = 0; i < npr; ++i) if (hk_pow(H, g, H->qm1 / pr[i]) == 1u) return 0;
    return 1;
}
static uint32_t hl_add(const hlog *H, uint32_t a, uint32_t b)
{
    if (a == LZ) return b;
    if (b == LZ) return a;
    const uint32_t dd = (b >= a) ? b - a : b + H->qm1 - a, z = H->zech[dd];
    return z == LZ ? LZ : (a + z >= H->qm1 ? a + z - H->qm1 : a + z);
}
static uint32_t hl_mul(const hlog *H, uint32_t a, uint32_t b)
{
    if (a == LZ || b == LZ) return LZ;
    return a + b >= H->qm1 ? a + b - H->qm1 : a + b;
}
static void h_log_free(hlog *H)
{
    free(H->ex); free(H->lg); free(H->zech); free(H->minv);
    H->ex = H->lg = H->zech = H->minv = NULL;
}

/* Builds K0, its log/Zech tables, every chain's start row as logarithms (startlog[e*T + i]) and the inverse basis
 * maps. The root r_i = g^e_i of f_i is found through the minimal polynomials of the cyclotomic cosets
 * {e p^j mod q-1} of size k: a monic degree-k polynomial is irreducible iff it is such a minimal polynomial, so a
 * missing entry means f_i is reducible. Cost O(q k) for the table plus O(count * k^3). */
static int h_log_setup(const mgfe_batch_desc *d, uint32_t T, hlog *H, uint32_t *startlog)
{
    const uint32_t p = d->p, k = d->k, n = d->n, count = d->count;
    memset(H, 0, sizeof *H);
    H->p = p; H->k = k;
    uint32_t q = 1u;
    for (uint32_t j = 0; j < k; ++j) q *= p;
    H->q = q; H->qm1 = q - 1u;
    uint32_t pr[24];
    int npr = 0;
    {
        uint32_t x = H->qm1;
        for (uint32_t r = 2u; (uint64_t)r * r <= x; ++r) if (x % r == 0u) { pr[npr++] = r; while (x % r == 0u) x /= r; }
        if (x > 1u) pr[npr++] = x;
    }
    /* K0: prefer an IRR of the batch for which x is primitive (exp table by shifts); else irrs[0] and a search */
    uint32_t g = 0u;
    if (k == 1u) {
        for (uint32_t c = 2u; c < p && !g; ++c) if (hk_primitive(H, c, pr, npr)) g = c;
    } else {
        for (uint32_t i = 0; i < count && i < 64u && !g; ++i) {
            memcpy(H->f0, d->irrs + (size_t)i * (k + 1u), (k + 1u) * sizeof(uint32_t));
            if (hk_primitive(H, p, pr, npr)) g = p;                        /* canonical integer of x is p */
        }
        if (!g) {
            memcpy(H->f0, d->irrs, (k + 1u) * sizeof(uint32_t));
            for (uint32_t c = 2u; c < q && !g; ++c) if (hk_primitive(H, c, pr, npr)) g = c;
        }
    }
    if (!g) return E_REDUCIBLE;                                            /* no primitive element: f_0 reducible */
    H->ex = (uint32_t *)malloc((size_t)q * sizeof(uint32_t));
    H->lg = (uint32_t *)malloc((size_t)q * sizeof(uint32_t));
    H->zech = (uint32_t *)malloc((size_t)q * sizeof(uint32_t));
    if (!H->ex || !H->lg || !H->zech) return E_NOMEM;
    for (uint32_t c = 0; c < q; ++c) H->lg[c] = LZ;
    {
        uint32_t c = 1u;
        for (uint32_t i = 0; i < H->qm1; ++i) {
            if (H->lg[c] != LZ) return E_REDUCIBLE;                        /* order of g < q-1: not a field */
            H->ex[i] = c; H->lg[c] = i;
            if (g == p && k >= 2u) {                                       /* c * x: shift the digits up, reduce */
                const uint32_t top = c / (q / p), low = c % (q / p);
                uint32_t dg[24], w = low * p;
                for (uint32_t j = 0; j < k; ++j) { dg[j] = w % p; w /= p; }
                if (top) for (uint32_t j = 0; j < k; ++j) dg[j] = (uint32_t)((dg[j] + (uint64_t)top * (p - H->f0[j])) % p);
                c = 0u;
                for (int j = (int)k - 1; j >= 0; --j) c = c * p + dg[j];
            } else c = hk_mul(H, c, g);
        }
        if (c != 1u) return E_REDUCIBLE;
    }
    for (uint32_t dd = 0; dd < H->qm1; ++dd) {                            /* 1 + g^d: add 1 to the constant digit */
        const uint32_t c = H->ex[dd], c0 = c % p, c1 = c - c0 + (c0 + 1u) % p;
        H->zech[dd] = c1 ? H->lg[c1] : LZ;
    }
    if (k == 1u) {
        for (uint32_t e = 0; e < n; ++e) {
            const uint32_t a = d->start_digits[e];
            for (uint32_t i = 0; i < count; ++i) startlog[(size_t)e * T + i] = a ? H->lg[a] : LZ;
        }
        return E_OK;
    }
    /* minimal polynomials of the size-k cosets: code (sum c_t p^t, t <= k) -> e */
    size_t cap = 64;
    while (cap < 2u * (size_t)(q / k) + 64u) cap <<= 1;
    uint64_t *codes = (uint64_t *)malloc(cap * sizeof(uint64_t));
    uint32_t *vals = (uint32_t *)malloc(cap * sizeof(uint32_t));
    uint8_t *seen = (uint8_t *)calloc(((size_t)q + 7u) / 8u, 1);
    H->minv = (uint32_t *)malloc((size_t)count * k * k * sizeof(uint32_t));
    int rc = E_OK;
    if (!codes || !vals || !seen || !H->minv) { rc = E_NOMEM; goto out; }
    for (size_t j = 0; j < cap; ++j) codes[j] = UINT64_MAX;
    for (uint32_t e = 1u; e < H->qm1; ++e) {
        if (seen[e >> 3] & (1u << (e & 7u))) continue;
        uint32_t roots[24], s = 0u, x = e;
        do {
            seen[x >> 3] |= (uint8_t)(1u << (x & 7u));
            if (s < 24u) roots[s] = x;
            ++s;
            x = (uint32_t)((uint64_t)x * p % H->qm1);
        } while (x != e);
        if (s != k) continue;
        uint32_t P[25];                                                    /* prod (y - g^root) in log form */
        P[0] = 0u;
        for (uint32_t t = 1; t <= k; ++t) P[t] = LZ;
        for (uint32_t j = 0; j < k; ++j) {
            const uint32_t nr = hl_mul(H, roots[j], H->qm1 / 2u);           /* -root (p odd: -1 = g^((q-1)/2)) */
            for (uint32_t t = j + 1u; t >= 1u; --t) P[t] = hl_add(H, P[t - 1], hl_mul(H, nr, P[t]));
            P[0] = hl_mul(H, nr, P[0]);
        }
        uint64_t code = 0;
        for (int t = (int)k; t >= 0; --t) {
            const uint32_t c = (P[t] == LZ) ? 0u : H->ex[P[t]];
            if (c >= p) { rc = E_RANGE; goto out; }                       /* not in GF(p): cannot happen */
            code = code * p + c;
        }
        size_t h = (size_t)((code * 0x9E3779B97F4A7C15ull) >> 20) & (cap - 1u);
        while (codes[h] != UINT64_MAX) h = (h + 1u) & (cap - 1u);
        codes[h] = code; vals[h] = e;
    }
    for (uint32_t i = 0; i < count && rc == E_OK; ++i) {
        const uint32_t *f = d->irrs + (size_t)i * (k + 1u);
        uint64_t code = 0;
        for (int t = (int)k; t >= 0; --t) code = code * p + f[t];
        size_t h = (size_t)((code * 0x9E3779B97F4A7C15ull) >> 20) & (cap - 1u);
        while (codes[h] != UINT64_MAX && codes[h] != code) h = (h + 1u) & (cap - 1u);
        if (codes[h] != code) { rc = E_REDUCIBLE; break; }
        const uint32_t er = vals[h];                                      /* r_i = g^er */
        for (uint32_t e = 0; e < n; ++e) {                                /* start element sum a_t r^t */
            uint32_t acc = LZ;
            for (uint32_t t = 0; t < k; ++t) {
                const uint32_t a = d->start_digits[e * k + t];
                if (a) acc = hl_add(H, acc, hl_mul(H, H->lg[a], (uint32_t)((uint64_t)er * t % H->qm1)));
            }
            startlog[(size_t)e * T + i] = acc;
        }
        /* B[s][t] = digit s of r^t; minv = B^-1 mod p (Gauss-Jordan; B is invertible since r generates K0) */
        uint32_t B[12][24];
        for (uint32_t t = 0; t < k; ++t) {
            uint32_t c = H->ex[(uint64_t)er * t % H->qm1];
            for (uint32_t s2 = 0; s2 < k; ++s2) { B[s2][t] = c % p; c /= p; }
        }
        for (uint32_t s2 = 0; s2 < k; ++s2) for (uint32_t t = 0; t < k; ++t) B[s2][k + t] = (s2 == t);
        for (uint32_t col = 0; col < k && rc == E_OK; ++col) {
            uint32_t pv = col;
            while (pv < k && !B[pv][col]) ++pv;
            if (pv == k) { rc = E_RANGE; break; }
            for (uint32_t t = 0; t < 2u * k; ++t) { const uint32_t x2 = B[pv][t]; B[pv][t] = B[col][t]; B[col][t] = x2; }
            uint64_t inv = 1, b = B[col][col], ee = p - 2u;                /* Fermat mod p */
            while (ee) { if (ee & 1u) inv = inv * b % p; b = b * b % p; ee >>= 1; }
            for (uint32_t t = 0; t < 2u * k; ++t) B[col][t] = (uint32_t)(B[col][t] * inv % p);
            for (uint32_t r2 = 0; r2 < k; ++r2) {
                const uint64_t m = B[r2][col];
                if (r2 == col || !m) continue;
                for (uint32_t t = 0; t < 2u * k; ++t) B[r2][t] = (uint32_t)((B[r2][t] + (p - m) * B[col][t]) % p);
            }
        }
        for (uint32_t s2 = 0; s2 < k; ++s2)
            for (uint32_t t = 0; t < k; ++t) H->minv[((size_t)i * k + s2) * k + t] = B[s2][k + t];
    }
out:
    free(codes); free(vals); free(seen);
    return rc;
}

/* Any CUDA failure (no device, out of device memory, launch failure) maps to GFX_ERR_UNSUPPORTED so that the
 * caller falls back to the CPU; host allocation failures return GFX_ERR_NOMEM. */
static int h_cuda_err(cudaError_t e)
{
    (void)e;
    cudaGetLastError();                                  /* clear non-sticky errors of this thread */
    return E_UNSUPPORTED;
}

/* Host waits block instead of spinning. With the default flags every cudaEventSynchronize / cudaStreamSynchronize
 * busy-waits, so one CPU core ran at 100 % for the whole batch (264 s of CPU time for a 264 s GPU galaxy), taken from
 * the UI and render threads. A launch lasts ~25 ms, so the microseconds of wake-up latency cost nothing. The events
 * are created with cudaEventBlockingSync as well, and the slice loop waits on events only, so the waits block even
 * on a runtime that refuses to change the flags of an initialised device. */
static cudaError_t h_blocking_sync(void)
{
    cudaError_t e = cudaSetDeviceFlags(cudaDeviceScheduleBlockingSync);
    if (e == cudaErrorSetOnActiveProcess) {              /* older runtimes: the blocking events still apply */
        cudaGetLastError();
        e = cudaSuccess;
    }
    return e;
}

static cudaError_t h_event_create(cudaEvent_t *ev)
{
    return cudaEventCreateWithFlags(ev, cudaEventBlockingSync);   /* timing stays enabled */
}

static double h_minf(double a, double b) { return a < b ? a : b; }
static double h_maxf(double a, double b) { return a > b ? a : b; }

#define SLICE_MAX      (1u << 22)
#define TARGET_MS      25.0          /* aim per launch */
#define HARD_MS        100.0         /* never plan a launch beyond this */

typedef void (*kern_fn)(kparams);

/* Runs kernel `fn` in slices over all chains until ctl[0] == count, an error flag, a CUDA error or a cancel.
 * Chains are launched in groups of at most `group` threads (one resident wave), so the time of a launch is the
 * time of its slowest thread. The slice adapts to the measured time of the previous launch. */
static int h_run_slices(kern_fn fn, kparams *P, uint32_t bs, size_t smem, uint32_t group, uint32_t slice0,
                        cudaStream_t s, cudaEvent_t ev0, cudaEvent_t ev1,
                        volatile const int *cancel, volatile uint32_t *progress, int report_progress, int trace)
{
    uint32_t slice = slice0 ? slice0 : 1u;
    uint32_t ctl[2];
    cudaError_t e;
    for (;;) {
        if (cancel && *cancel) return E_CANCELLED;
        float worst = 0.0f;
        for (uint32_t lo = 0; lo < P->count; lo += group) {
            const uint32_t hi = (P->count - lo > group) ? lo + group : P->count;
            P->lo = lo; P->hi = hi; P->slice = slice;
            const uint32_t blocks = (hi - lo + bs - 1u) / bs;
            if ((e = cudaEventRecord(ev0, s)) != cudaSuccess) return h_cuda_err(e);
            fn<<<blocks, bs, smem, s>>>(*P);
            if ((e = cudaGetLastError()) != cudaSuccess) return h_cuda_err(e);
            if ((e = cudaEventRecord(ev1, s)) != cudaSuccess) return h_cuda_err(e);
            if ((e = cudaEventSynchronize(ev1)) != cudaSuccess) return h_cuda_err(e);
            float ms = 0.0f;
            if ((e = cudaEventElapsedTime(&ms, ev0, ev1)) != cudaSuccess) return h_cuda_err(e);
            if (ms > worst) worst = ms;
            if (trace)
                fprintf(stderr, "[mgfe_cuda] %s chains %u..%u slice %u: %.2f ms\n", report_progress ? "chain" : "rabin",
                        lo, hi - 1u, slice, ms);
            if (cancel && *cancel) break;
        }
        if ((e = cudaMemcpyAsync(ctl, P->ctl, sizeof ctl, cudaMemcpyDeviceToHost, s)) != cudaSuccess) return h_cuda_err(e);
        /* wait on the (blocking) event rather than the stream: no busy-waiting even with the default device flags */
        if ((e = cudaEventRecord(ev1, s)) != cudaSuccess || (e = cudaEventSynchronize(ev1)) != cudaSuccess) return h_cuda_err(e);
        if (ctl[1] & ERR_FLAG_REDUCIBLE) return E_REDUCIBLE;
        if (report_progress && progress) *progress = ctl[0];
        if (ctl[0] >= P->count) return E_OK;
        /* next slice: scale towards TARGET_MS, at most x8 up / x4 down per step, never beyond HARD_MS */
        double f = TARGET_MS / h_maxf((double)worst, 0.05);
        f = h_maxf(0.25, h_minf(8.0, f));
        double ns = (double)slice * f;
        if (worst > 0.0f) ns = h_minf(ns, (double)slice * HARD_MS / (double)worst);
        slice = (ns < 1.0) ? 1u : (ns > (double)SLICE_MAX ? SLICE_MAX : (uint32_t)ns);
    }
}

/* The whole batch on the log kernel (p odd, q <= 2^20). Results and hashes are produced on the host: the last
 * planets are copied back and mapped to each chain's own basis (minv) before hashing. */
static int h_batch_log(const mgfe_batch_desc *d, mgfe_batch_result *out, volatile const int *cancel,
                       volatile uint32_t *progress, int trace)
{
    const uint32_t p = d->p, k = d->k, n = d->n, count = d->count;
    const uint32_t T = (count + 31u) & ~31u;
    hlog H;
    uint32_t *h_start = (uint32_t *)calloc((size_t)n * T, sizeof(uint32_t));
    uint32_t *h_st = (uint32_t *)malloc(3u * (size_t)T * sizeof(uint32_t));
    uint32_t *h_cur = (uint32_t *)malloc((size_t)n * T * sizeof(uint32_t));
    uint32_t *d_st = NULL, *d_ctl = NULL, *d_start = NULL, *d_cur = NULL, *d_zech = NULL;
    cudaStream_t s = NULL;
    cudaEvent_t ev0 = NULL, ev1 = NULL;
    cudaError_t e;
    kparams P;
    int rc;
    memset(&H, 0, sizeof H);
    memset(&P, 0, sizeof P);
    if (!h_start || !h_st || !h_cur) { rc = E_NOMEM; goto done; }
    rc = h_log_setup(d, T, &H, h_start);
    if (rc != E_OK) goto done;
    if ((e = cudaSetDevice(0)) != cudaSuccess || (e = h_blocking_sync()) != cudaSuccess ||
        (e = cudaStreamCreateWithFlags(&s, cudaStreamNonBlocking)) != cudaSuccess ||
        (e = h_event_create(&ev0)) != cudaSuccess || (e = h_event_create(&ev1)) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_st, 3u * (size_t)T * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_ctl, 2u * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_start, (size_t)n * T * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_cur, (size_t)n * T * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_zech, (size_t)H.qm1 * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMemcpyAsync(d_start, h_start, (size_t)n * T * sizeof(uint32_t), cudaMemcpyHostToDevice, s)) != cudaSuccess ||
        (e = cudaMemcpyAsync(d_zech, H.zech, (size_t)H.qm1 * sizeof(uint32_t), cudaMemcpyHostToDevice, s)) != cudaSuccess ||
        (e = cudaMemsetAsync(d_ctl, 0, 2u * sizeof(uint32_t), s)) != cudaSuccess) {
        rc = h_cuda_err(e); goto done;
    }
    P.p = p; P.k = k; P.n = n; P.rule = d->rule; P.max_planets = d->max_planets; P.count = count; P.T = T;
    P.qm1 = H.qm1; P.lneg = H.qm1 / 2u; P.ltwo = H.lg[2]; P.zech = d_zech;
    P.status = d_st; P.rounds = d_st + T; P.zeros = d_st + 2u * (size_t)T;
    P.cur = d_cur; P.c0 = d_start; P.ctl = d_ctl;
    {
        int dev = 0, sms = 1, nb = 1;
        const uint32_t bs = 32u;
        kern_fn fn = (n == 4u) ? klog<1> : klog<0>;
        cudaGetDevice(&dev);
        cudaDeviceGetAttribute(&sms, cudaDevAttrMultiProcessorCount, dev);
        klog_init<<<(count + 255u) / 256u, 256, 0, s>>>(P);
        if ((e = cudaGetLastError()) != cudaSuccess) { rc = h_cuda_err(e); goto done; }
        if (cudaOccupancyMaxActiveBlocksPerMultiprocessor(&nb, fn, (int)bs, 0) != cudaSuccess || nb < 1) { cudaGetLastError(); nb = 1; }
        rc = h_run_slices(fn, &P, bs, 0, (uint32_t)nb * (uint32_t)sms * bs, 64u, s, ev0, ev1, cancel, progress, 1, trace);
    }
    if (rc != E_OK && rc != E_CANCELLED) goto done;
    if ((e = cudaMemcpyAsync(h_st, d_st, 3u * (size_t)T * sizeof(uint32_t), cudaMemcpyDeviceToHost, s)) != cudaSuccess ||
        (e = cudaMemcpyAsync(h_cur, d_cur, (size_t)n * T * sizeof(uint32_t), cudaMemcpyDeviceToHost, s)) != cudaSuccess ||
        (e = cudaStreamSynchronize(s)) != cudaSuccess) {
        rc = h_cuda_err(e); goto done;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t st = h_st[i];
        if (st == S_RUNNING) st = S_CANCELLED;
        unsigned long long hsh = MGFE_HASH_INIT;
        for (uint32_t el = 0; el < n; ++el) {
            const uint32_t L = h_cur[(size_t)el * T + i];
            uint32_t c = (L == LZ) ? 0u : H.ex[L], dg[24];
            for (uint32_t t = 0; t < k; ++t) { dg[t] = c % p; c /= p; }
            for (uint32_t s2 = 0; s2 < k; ++s2) {
                uint64_t a = dg[s2];
                if (k >= 2u) {                                            /* back to the chain's own basis */
                    const uint32_t *mrow = H.minv + ((size_t)i * k + s2) * k;
                    a = 0;
                    for (uint32_t t = 0; t < k; ++t) a = (a + (uint64_t)mrow[t] * dg[t]) % p;
                }
                hsh = (hsh ^ (a + HASH_ADD + (hsh << 6) + (hsh >> 2))) * HASH_MUL;
            }
        }
        out[i].status = st; out[i].rounds = h_st[T + i]; out[i].loop_len = (st == S_LOOP) ? h_st[T + i] : 0u;
        out[i].zero_events = h_st[2u * (size_t)T + i]; out[i].final_hash = hsh;
    }
    if (progress && (rc == E_OK || rc == E_CANCELLED)) *progress = count;   /* as batch_run_cpu: cancelled chains count */
done:
    if (s) cudaStreamSynchronize(s);
    if (d_zech) cudaFree(d_zech);
    if (d_cur) cudaFree(d_cur);
    if (d_start) cudaFree(d_start);
    if (d_ctl) cudaFree(d_ctl);
    if (d_st) cudaFree(d_st);
    if (ev1) cudaEventDestroy(ev1);
    if (ev0) cudaEventDestroy(ev0);
    if (s) cudaStreamDestroy(s);
    h_log_free(&H);
    free(h_cur); free(h_st); free(h_start);
    cudaGetLastError();
    return rc;
}

MGFE_EXPORT int mgfe_gpu_info_get(mgfe_gpu_info *out)
{
    if (!out) return E_ARG;
    memset(out, 0, sizeof *out);
    out->abi_version = MGFE_GPU_ABI_VERSION;
    int nd = 0;
    cudaError_t e = cudaGetDeviceCount(&nd);
    if (e != cudaSuccess || nd <= 0) {
        snprintf(out->error, sizeof out->error, "no usable CUDA device (%s)",
                 e != cudaSuccess ? cudaGetErrorString(e) : "device count is 0");
        cudaGetLastError();
        return E_UNSUPPORTED;
    }
    cudaDeviceProp pr;
    if ((e = cudaGetDeviceProperties(&pr, 0)) != cudaSuccess) {
        snprintf(out->error, sizeof out->error, "cudaGetDeviceProperties failed (%s)", cudaGetErrorString(e));
        cudaGetLastError();
        return E_UNSUPPORTED;
    }
    strncpy(out->name, pr.name, sizeof out->name - 1);
    out->mem_bytes = (uint64_t)pr.totalGlobalMem;
    out->cc_major = pr.major;
    out->cc_minor = pr.minor;
    out->sm_count = pr.multiProcessorCount;
    if (pr.major * 10 + pr.minor < 75) {
        snprintf(out->error, sizeof out->error, "compute capability %d.%d is below the required 7.5", pr.major, pr.minor);
        return E_UNSUPPORTED;
    }
    /* a kernel image for this device must exist (sm_86 binary or compute_75 PTX) */
    cudaFuncAttributes fa;
    if ((e = cudaSetDevice(0)) != cudaSuccess || (e = h_blocking_sync()) != cudaSuccess ||
        (e = cudaFuncGetAttributes(&fa, kbin<16, 1>)) != cudaSuccess) {
        snprintf(out->error, sizeof out->error, "no usable kernel image for this device (%s)", cudaGetErrorString(e));
        cudaGetLastError();
        return E_UNSUPPORTED;
    }
    /* Load every kernel now (gpu_load may take its time) instead of lazily inside the first timed launch of each,
     * which made cold launches take up to 195 ms (CUDA 12 loads modules on first use by default). A failure here
     * only means a kernel loads later. */
    {
        const void *const K[] = {
            (const void *)kbin<16, 0>, (const void *)kbin<16, 1>, (const void *)kbin<32, 0>, (const void *)kbin<32, 1>,
            (const void *)kbin_init, (const void *)kbin_final,
            (const void *)kgen<0, 0>, (const void *)kgen<0, 1>, (const void *)kgen<1, 0>, (const void *)kgen<1, 1>,
            (const void *)kgen<2, 0>, (const void *)kgen<2, 1>, (const void *)kirr<0>, (const void *)kirr<1>,
            (const void *)kirr<2>, (const void *)kgen_init, (const void *)kgen_final,
            (const void *)klog<0>, (const void *)klog<1>, (const void *)klog_init};
        for (size_t i = 0; i < sizeof K / sizeof K[0]; ++i)
            if (cudaFuncGetAttributes(&fa, K[i]) != cudaSuccess) cudaGetLastError();
    }
    out->available = 1;
    return E_OK;
}

MGFE_EXPORT int mgfe_gpu_batch(const mgfe_batch_desc *d, mgfe_batch_result *out,
                               volatile const int *cancel, volatile uint32_t *progress)
{
    if (!d || !out) return E_ARG;
    if (d->abi_version != MGFE_GPU_ABI_VERSION) return E_UNSUPPORTED;
    if (progress) *progress = 0u;
    if (d->count == 0u) return E_OK;
    const uint32_t p = d->p, k = d->k, n = d->n, count = d->count;
    if (!d->irrs || !d->start_digits) return E_ARG;
    if (n < 1u || n > MAX_N || k < 1u || d->rule > R_INV_FROB || d->max_planets < 1u || p < 2u) return E_ARG;
    if (k > MAX_K_GEN) return E_UNSUPPORTED;
    if (!h_is_prime(p)) return E_NOT_PRIME;
    for (uint32_t w = 0; w < n * k; ++w)
        if (d->start_digits[w] >= p) return E_RANGE;
    for (uint32_t i = 0; i < count; ++i) {                       /* monic, digits < p, x does not divide f */
        const uint32_t *f = d->irrs + (size_t)i * (k + 1u);
        if (f[k] != 1u) return E_REDUCIBLE;                       /* the codes and their order of gf_init (CPU) */
        for (uint32_t j = 0; j < k; ++j) if (f[j] >= p) return E_RANGE;
        if (k >= 2u && f[0] == 0u) return E_REDUCIBLE;
    }
    if ((uint64_t)count + 31u > 0xFFFFFFFFull) return E_RANGE;
    const int trace = getenv("MGFE_CUDA_TRACE") != NULL;     /* per-launch timing on stderr (diagnostics) */
#ifndef MGFE_CUDA_NO_LOG                                        /* test switch: -DMGFE_CUDA_NO_LOG compares kgen */
    {                                                           /* small odd-characteristic fields: log kernel */
        uint64_t q = 1u;
        for (uint32_t j = 0; j < k && q <= LOG_QMAX; ++j) q *= p;
        if (p != 2u && q <= LOG_QMAX) return h_batch_log(d, out, cancel, progress, trace);
    }
#endif
    const int binary = (p == 2u && k <= MAX_K_BIN);
    const uint32_t T = (count + 31u) & ~31u;

    /* kgen accumulation mode (gacc): 2 = uint32 sums if (2k-1)(p-1)^2 < 2^32, 1 = uint64 sums if < 2^64, else 0 = 96 bits */
    const uint64_t pm1sq = (uint64_t)(p - 1u) * (p - 1u);
    const int mode = (pm1sq == 0u || (uint64_t)(2u * k - 1u) <= 0xFFFFFFFFull / pm1sq) ? 2
                   : ((uint64_t)(2u * k - 1u) <= UINT64_MAX / pm1sq ? 1 : 0);
    const uint32_t W = binary ? 0u : GWORDS(n, k);

    /* TDR guard: a single round of one chain cannot be split across launches, so refuse (CPU fallback) when one
     * round would take more than ~60 ms. Cycle model of one thread measured on sm_86 (warp of 16 chains): product
     * ~5.1k^2+300k (MODE 2), 21.9k^2+300k (MODE 1), 40k^2+750k (MODE 0; 31k^2 underestimated GF((2^31-1)^57) 16x16 by
     * 30 %: 58.8 ms modelled, 70-78 ms measured per single-round launch); inversion ~1900k (inverse table) or
     * 2200k+27000 (Fermat); a round = 25 products + 1 inversion for n = 4, (2n^2+3n) products + (n+2) inversions
     * otherwise, + n Frobenius maps (1.5 log2 p products each) for rules 2/3. The extreme corner (n >= ~15,
     * k >= ~60, p > 2^28) exceeds the budget; e.g. n = 16, k = 64, p = 2^31-1 measures 78 ms per round. */
    if (!binary) {
        int clk = 0;
        if (cudaDeviceGetAttribute(&clk, cudaDevAttrClockRate, 0) != cudaSuccess || clk <= 0) { cudaGetLastError(); clk = 1000000; }
        const double kk = (double)k, nn = (double)n;
        const double M = (mode == 2) ? 5.1 * kk * kk + 300.0 * kk : (mode == 1 ? 21.9 * kk * kk + 300.0 * kk : 40.0 * kk * kk + 750.0 * kk);
        const double I = (p <= 65536u) ? 1900.0 * kk : 2200.0 * kk + 27000.0;
        double cyc = (n == 4u) ? 1.4 * (25.0 * M + I) : 1.2 * ((2.0 * nn * nn + 3.0 * nn) * M + (nn + 2.0) * I);
        if (d->rule == R_FROB || d->rule == R_INV_FROB) {
            int bits = 0;
            for (uint32_t x = p; x; x >>= 1) ++bits;
            cyc += 1.2 * nn * 1.5 * bits * M;
        }
        if (cyc / (double)clk > 60.0) return E_UNSUPPORTED;    /* clk in kHz: cycles / kHz = ms */
    }

    uint32_t *h_c0 = NULL, *h_c1 = NULL, *h_start = NULL, *h_itab = NULL;
    uint32_t *d_st = NULL, *d_ctl = NULL, *d_start = NULL, *d_c0 = NULL, *d_c1 = NULL, *d_cur = NULL, *d_scr = NULL;
    uint32_t *d_itab = NULL;
    mgfe_batch_result *d_res = NULL;
    cudaStream_t s = NULL;
    cudaEvent_t ev0 = NULL, ev1 = NULL;
    cudaError_t e;
    int rc = E_OK;
    kparams P;
    memset(&P, 0, sizeof P);

    /* ---- host-side per-chain constants ---- */
    const size_t c0w = binary ? (size_t)T : (size_t)(k + 1u) * T;
    const size_t c1w = binary ? (size_t)T : (size_t)k * T;
    const size_t stw = binary ? (size_t)n : (size_t)n * k;
    h_c0 = (uint32_t *)calloc(c0w, sizeof(uint32_t));
    h_c1 = (uint32_t *)calloc(c1w, sizeof(uint32_t));
    h_start = (uint32_t *)calloc(stw, sizeof(uint32_t));
    if (!h_c0 || !h_c1 || !h_start) { rc = E_NOMEM; goto done; }
    if (binary) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t *f = d->irrs + (size_t)i * (k + 1u);
            uint64_t fb = 0;
            for (uint32_t j = 0; j <= k; ++j) fb |= (uint64_t)f[j] << j;
            if (!h_bin_irreducible(fb, k)) { rc = E_REDUCIBLE; goto done; }
            h_c0[i] = (uint32_t)(fb & ((1ull << k) - 1u));
            h_c1[i] = h_bin_mu(fb, k);
        }
        for (uint32_t e2 = 0; e2 < n; ++e2) {
            uint32_t v = 0;
            for (uint32_t t = 0; t < k; ++t) v |= d->start_digits[e2 * k + t] << t;
            h_start[e2] = v;
        }
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t *f = d->irrs + (size_t)i * (k + 1u);
            for (uint32_t j = 0; j <= k; ++j) h_c0[(size_t)j * T + i] = f[j];
            for (uint32_t j = 0; j < k; ++j) h_c1[(size_t)j * T + i] = f[j] ? p - f[j] : 0u;
        }
        memcpy(h_start, d->start_digits, stw * sizeof(uint32_t));
        if (p <= 65536u) {                       /* scalar inverses: inv(i) = -(p / i) * inv(p mod i) mod p */
            h_itab = (uint32_t *)malloc((size_t)p * sizeof(uint32_t));
            if (!h_itab) { rc = E_NOMEM; goto done; }
            h_itab[0] = 0u;
            h_itab[1] = 1u;
            for (uint32_t x = 2; x < p; ++x)
                h_itab[x] = (uint32_t)((uint64_t)(p - p / x) * h_itab[p % x] % p);
        }
    }

    /* ---- device ---- */
    if ((e = cudaSetDevice(0)) != cudaSuccess || (e = h_blocking_sync()) != cudaSuccess) { rc = h_cuda_err(e); goto done; }
    if ((e = cudaStreamCreateWithFlags(&s, cudaStreamNonBlocking)) != cudaSuccess) { rc = h_cuda_err(e); goto done; }
    if ((e = h_event_create(&ev0)) != cudaSuccess || (e = h_event_create(&ev1)) != cudaSuccess) { rc = h_cuda_err(e); goto done; }
    if ((e = cudaMalloc((void **)&d_st, 3u * (size_t)T * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_ctl, 2u * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_start, stw * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_c0, c0w * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_c1, c1w * sizeof(uint32_t))) != cudaSuccess ||
        (e = cudaMalloc((void **)&d_res, (size_t)count * sizeof(mgfe_batch_result))) != cudaSuccess) {
        rc = h_cuda_err(e); goto done;
    }
    if (binary) {
        if ((e = cudaMalloc((void **)&d_cur, (size_t)n * T * sizeof(uint32_t))) != cudaSuccess) { rc = h_cuda_err(e); goto done; }
    } else {
        if ((e = cudaMalloc((void **)&d_scr, (size_t)W * T * sizeof(uint32_t))) != cudaSuccess) { rc = h_cuda_err(e); goto done; }
        if (h_itab && ((e = cudaMalloc((void **)&d_itab, (size_t)p * sizeof(uint32_t))) != cudaSuccess ||
                       (e = cudaMemcpyAsync(d_itab, h_itab, (size_t)p * sizeof(uint32_t), cudaMemcpyHostToDevice, s)) != cudaSuccess)) {
            rc = h_cuda_err(e); goto done;
        }
    }
    if ((e = cudaMemcpyAsync(d_start, h_start, stw * sizeof(uint32_t), cudaMemcpyHostToDevice, s)) != cudaSuccess ||
        (e = cudaMemcpyAsync(d_c0, h_c0, c0w * sizeof(uint32_t), cudaMemcpyHostToDevice, s)) != cudaSuccess ||
        (e = cudaMemcpyAsync(d_c1, h_c1, c1w * sizeof(uint32_t), cudaMemcpyHostToDevice, s)) != cudaSuccess ||
        (e = cudaMemsetAsync(d_ctl, 0, 2u * sizeof(uint32_t), s)) != cudaSuccess) {
        rc = h_cuda_err(e); goto done;
    }

    P.p = p; P.k = k; P.n = n; P.rule = d->rule; P.max_planets = d->max_planets; P.count = count;
    P.T = T; P.W = W;
    P.mask = (k >= 32u) ? 0xFFFFFFFFu : ((1u << k) - 1u);
    P.bm = (p == 2u) ? (1ull << 63) : (UINT64_MAX / p);
    P.bm32 = (p == 2u) ? (1u << 31) : (0xFFFFFFFFu / p);
    P.r64 = (uint32_t)((UINT64_MAX % p + 1u) % p);
    P.jmask = h_rabin_jmask(k);
    P.status = d_st; P.rounds = d_st + T; P.zeros = d_st + 2u * (size_t)T;
    P.cur = d_cur; P.start = d_start; P.c0 = d_c0; P.c1 = d_c1;
    P.scr = d_scr; P.ctl = d_ctl; P.itab = d_itab;

    {
        int dev = 0, sms = 1, nb = 1;
        cudaGetDevice(&dev);
        cudaDeviceGetAttribute(&sms, cudaDevAttrMultiProcessorCount, dev);
        const uint32_t ib = (count + 255u) / 256u;
        kern_fn fn;
        uint32_t bs, slice0;
        size_t smem = 0;
        if (binary) {
            const int fast = (n == 4u);
            fn = (k <= 16u) ? (fast ? kbin<16, 1> : kbin<16, 0>) : (fast ? kbin<32, 1> : kbin<32, 0>);
            bs = 32u;
            slice0 = 64u;
            kbin_init<<<ib, 256, 0, s>>>(P);
        } else {
            /* GSB = 16 threads per block, SWORDS(k) shared words each (k = 64: 39 KB per block) */
            bs = GSB;
            smem = (size_t)GSB * SWORDS(k) * sizeof(uint32_t);
            /* Rabin's test for every modulus first (k >= 2), then the chains */
            if (k >= 2u) {
                kern_fn fi = (mode == 2) ? kirr<2> : (mode == 1 ? kirr<1> : kirr<0>);
                if ((e = cudaOccupancyMaxActiveBlocksPerMultiprocessor(&nb, fi, (int)bs, smem)) != cudaSuccess || nb < 1) nb = 1;
                kgen_init<<<ib, 256, 0, s>>>(P, 0);
                if ((e = cudaGetLastError()) != cudaSuccess) { rc = h_cuda_err(e); goto done; }
                rc = h_run_slices(fi, &P, bs, smem, (uint32_t)nb * (uint32_t)sms * bs, 1u, s, ev0, ev1, cancel, progress, 0, trace);
                if (rc == E_CANCELLED) kgen_init<<<ib, 256, 0, s>>>(P, 1);   /* report all chains at P_0 */
                if (rc != E_OK) goto finish;
                if ((e = cudaMemsetAsync(d_ctl, 0, 2u * sizeof(uint32_t), s)) != cudaSuccess) { rc = h_cuda_err(e); goto done; }
            }
            if (n == 4u) fn = (mode == 2) ? kgen<2, 1> : (mode == 1 ? kgen<1, 1> : kgen<0, 1>);
            else         fn = (mode == 2) ? kgen<2, 0> : (mode == 1 ? kgen<1, 0> : kgen<0, 0>);
            slice0 = 1u;
            kgen_init<<<ib, 256, 0, s>>>(P, 1);
        }
        if ((e = cudaGetLastError()) != cudaSuccess) { rc = h_cuda_err(e); goto done; }
        if ((e = cudaOccupancyMaxActiveBlocksPerMultiprocessor(&nb, fn, (int)bs, smem)) != cudaSuccess || nb < 1) nb = 1;
        rc = h_run_slices(fn, &P, bs, smem, (uint32_t)nb * (uint32_t)sms * bs, slice0, s, ev0, ev1, cancel, progress, 1, trace);
    }

finish:
    /* results (also after a cancel: finished chains keep their outcome, the others report CH_CANCELLED) */
    if (rc == E_OK || rc == E_CANCELLED) {
        const uint32_t fb = (count + 255u) / 256u;
        if (binary) kbin_final<<<fb, 256, 0, s>>>(P, d_res);
        else        kgen_final<<<fb, 256, 0, s>>>(P, d_res);
        if ((e = cudaGetLastError()) != cudaSuccess ||
            (e = cudaMemcpyAsync(out, d_res, (size_t)count * sizeof(mgfe_batch_result), cudaMemcpyDeviceToHost, s)) != cudaSuccess ||
            (e = cudaStreamSynchronize(s)) != cudaSuccess) {
            rc = h_cuda_err(e); goto done;
        }
        if (progress) *progress = count;          /* finished or cancelled: every chain is accounted for (as the CPU) */
    }

done:
    if (s) cudaStreamSynchronize(s);
    if (d_itab) cudaFree(d_itab);
    if (d_scr) cudaFree(d_scr);
    if (d_cur) cudaFree(d_cur);
    if (d_res) cudaFree(d_res);
    if (d_c1) cudaFree(d_c1);
    if (d_c0) cudaFree(d_c0);
    if (d_start) cudaFree(d_start);
    if (d_ctl) cudaFree(d_ctl);
    if (d_st) cudaFree(d_st);
    if (ev1) cudaEventDestroy(ev1);
    if (ev0) cudaEventDestroy(ev0);
    if (s) cudaStreamDestroy(s);
    free(h_itab);
    free(h_start);
    free(h_c1);
    free(h_c0);
    cudaGetLastError();
    return rc;
}
