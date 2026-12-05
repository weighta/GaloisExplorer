/* batch.c - many chains at once (all solar systems of a galaxy): streaming chain summaries, the multi-threaded CPU
 * reference, GPU dispatch and the throughput benchmark. SPEC 3.2, 8.4, 8.5.
 * Part of the Multi-Galois Field Explorer (MGFE).
 *
 * Summaries (batch_chain_summary)
 *   The same chain as chain_run (chain.h, SPEC 3.2) without storing planets: only P0, the current planet `cur`, the
 *   next planet `nx`, the inverse row and the circulant scratch are kept, so a summary needs O(n w) memory whatever
 *   the chain length. Round r inverts cur = P_{r-1}; the tests are made in chain_run's order:
 *       cancel -> cur singular                     CH_BLOCKED       (cur is the dead planet)
 *              -> strict rule, inverse has a 0     CH_BLOCKED_ZERO  (cur is the last planet; not a zero event)
 *              -> nx == P0                         CH_LOOP          (the closing round counts as a zero event if it
 *                                                                    inverted a 0)
 *              -> count == max_planets             CH_CAPPED        (nx is discarded)
 *              -> nx becomes cur, count++          (zero event if the round inverted a 0)
 *   `count` is the number of planets chain_run would have stored at that point, so rounds = count - 1
 *   (CH_LOOP: rounds = loop_len = count) and the last stored planet is always `cur`:
 *   final_hash = batch_hash_row(cur) for every outcome (BLOCKED: the dead planet, LOOP: P_{L-1},
 *   CAPPED: P_{max-1}, BLOCKED_ZERO: P_rounds, CANCELLED: the last planet reached). No symmetry detection.
 *   The cancel flag is read every 64 rounds (every round for multi-limb fields, whose rounds are slow).
 *
 * Round implementations (all give identical field elements; inverses and Frobenius images are unique):
 *   BIN4  GF(2^k) log tables, n = 4, every rule. With e = c0+c2, o = c1+c3, sigma = e+o (characteristic 2):
 *         A = e^2, B = o^2, D = sigma^4 = det C(c), and the inverse row is d = N / D with
 *         N = (c0 A + c2 B, c3 B + c1 A, c2 A + c0 B, c1 B + c3 A) (the n = 4 closed form of mat.c, signs vanish).
 *         Everything is done on logarithms: entrywise inverse D / N_j, inverse-Frobenius (D / N_j)^2, Frobenius
 *         (N_j / D)^2; d_j = 0 exactly when N_j = 0 (zero event). A zero factor (some c_j, e or o = 0) has no
 *         logarithm and takes the generic single-limb path for that round.
 *   W1    single-limb fields: circ_inverse_row (mat.c closed forms / elimination) + inline entrywise maps
 *         (inverse table; prime fields above GF_PRIME_TABLE_MAX have no table and use Montgomery's simultaneous
 *         inversion: one extended Euclid per round instead of n).
 *   GEN   multi-limb (GF_POLY) fields: circ_inverse_row + gf_frobenius per entry; the entrywise inverses by
 *         simultaneous inversion (1 gf_inv + 3(n-1) gf_mul) except for binary fields with k <= 32, whose inversion is
 *         as cheap as two products (GF(3301^40) 4x4: 25 -> 15 us per round).
 *
 * batch_run_cpu: one gf_field per chain, built inside the worker from d->irrs and freed right after (table fields with
 *   q >= 4096 and at least 8 chains: one shared table field, see below); the start row is
 *   gf_from_digits of d->start_digits (the digits do not depend on the IRR, SPEC 2.3). The pool is created per call
 *   (`threads` - 1 workers; the calling thread helps in gfx_parallel_for) and destroyed before returning: no global
 *   state, any thread may call concurrently, and a call from a worker of another pool still runs in parallel
 *   (threads_win32.c only serialises nesting inside the same pool). Pool creation costs well under a millisecond
 *   per worker, negligible against a galaxy batch. For log-table fields the thread count is capped so that the
 *   per-worker tables stay below ~1 GiB together (only matters near q = 2^20 on many-core machines). The first
 *   per-chain error (reducible IRR, out of memory) stops the chains not yet started and is returned (failed chains
 *   report CH_EMPTY). Chains stopped by a cancel report CH_CANCELLED with the planets reached (never started:
 *   rounds 0 and the hash of P0); the call then returns GFX_ERR_CANCELLED. progress is reset to 0 and counts every
 *   finished chain (also cancelled and failed ones), so it ends at count.
 *
 * batch_run: BATCH_AUTO uses the GPU when a backend is loaded and the batch has more chains than the measured
 *   break-even of its field family (auto_prefers_gpu: from about 64 chains for binary fields with 21 <= k <= 32 to
 *   6,000 for binary k > 32, scaled by the CPU thread count). BATCH_GPU and BATCH_AUTO fall back to
 *   the CPU when the GPU path returns GFX_ERR_UNSUPPORTED (no backend, k beyond the backend's limit, a crashed
 *   backend) or GFX_ERR_NOMEM (device memory); *used reports the device that produced the results.
 *
 * batch_run_cpu, table fields (q <= 2^20, k >= 2): one table field K0 for the whole batch and a field isomorphism per
 *   chain (see "One table field for a whole batch"); GF(2^20), 2000 chains: 7.3 s -> 0.1 s of setup.
 *
 * batch_benchmark: rounds per second of a random workload in GF(p^k), n x n, RULE_INV (see the function comment).
 */
#include "batch.h"
#include "mat.h"
#include "poly.h"
#include "threads.h"
#include "gpu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64) || defined(_M_ARM64)) && !defined(_M_ARM64EC)
#include <intrin.h>
#define BT_HAVE_UMULH 1
#else
#define BT_HAVE_UMULH 0
#endif

#define EL(base, i, w) ((base) + (size_t)(i) * (w))
#define SUMMARY_STACK_LIMBS 2048u   /* summary work buffers up to 8 KB live on the stack */
#define AUTO_GPU_MAX_K 64u          /* the CUDA backend's limit (MAX_K_GEN in mgfe_cuda.cu); larger k: CPU */
#define MAX_POOL_THREADS 1025u      /* gfx_pool caps the workers at 1024; the caller is one more */

/* ================================================================================================
 * row hash (gpu_abi.h): base-p digits of the n elements, element-major, constant term first
 * ============================================================================================== */

uint64_t batch_hash_row(const gf_field *F, uint32_t n, const gf_limb *row)
{
    uint64_t h = MGFE_HASH_INIT;
    uint32_t d[GF_MAX_K], i, t;
    if (!F || !row || F->w == 0 || F->k == 0 || F->k > GF_MAX_K) return h;
    for (i = 0; i < n; i++) {
        gf_to_digits(F, EL(row, i, F->w), d);
        /* gfx_hash_mix(h, x) = (h ^ (x + 0x9E3779B97F4A7C15 + (h << 6) + (h >> 2))) * 0x100000001B3: the ABI formula */
        for (t = 0; t < F->k; t++) h = gfx_hash_mix(h, d[t]);
    }
    return h;
}

/* the same hash straight from a digit array (P0 of a batch chain needs no field) */
static uint64_t hash_digits(const uint32_t *d, size_t cnt)
{
    uint64_t h = MGFE_HASH_INIT;
    size_t i;
    for (i = 0; i < cnt; i++) h = gfx_hash_mix(h, d[i]);
    return h;
}

/* ================================================================================================
 * one round
 * ============================================================================================== */

enum { BK_BIN4 = 0, BK_W1 = 1, BK_GEN = 2 };

typedef struct {
    const gf_field *F;
    uint32_t n, w, rl;
    chain_rule rule;
    int kind;
    gf_limb *A;                /* the inverse row A_r = I(P_{r-1}), n elements */
    gf_limb *tmp;              /* one element (BK_GEN) */
    gf_limb *scratch;          /* CIRC_SCRATCH_LIMBS(n, w) */
    /* single-limb fields */
    const uint32_t *ex, *lg;   /* GF_TABLE: antilog (2(q-1) entries) and log tables, else NULL */
    const uint32_t *iv;        /* inverse table or NULL */
    uint32_t m;                /* GF_TABLE: q - 1 */
    uint32_t pm;               /* GF_TABLE: p mod (q - 1) (Frobenius multiplies logarithms by p) */
    uint32_t p;
    uint64_t bm;               /* GF_PRIME: Barrett constant floor((2^64 - 1) / p) */
    bool mont;                 /* simultaneous inversion: GF_PRIME without inverse table, GF_POLY (see summary_core) */
} bround;

static inline bool limbs_zero(const gf_limb *a, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < len; i++)
        if (a[i]) return false;
    return true;
}

static inline bool limbs_equal(const gf_limb *a, const gf_limb *b, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < len; i++)
        if (a[i] != b[i]) return false;
    return true;
}

static inline uint64_t bt_umulh(uint64_t a, uint64_t b)
{
#if BT_HAVE_UMULH
    return __umulh(a, b);
#else
    const uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    const uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    const uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
#endif
}

/* a*b mod p for a, b < p < 2^32: x = a*b < p^2 < 2^64, the Barrett quotient floor(x*bm / 2^64) is at most 2 below
 * floor(x/p), so at most two corrections */
static inline uint32_t bt_mulmod(const bround *X, uint32_t a, uint32_t b)
{
    const uint64_t x = (uint64_t)a * b;
    uint64_t r = x - bt_umulh(x, X->bm) * X->p;
    if (r >= X->p) r -= X->p;
    if (r >= X->p) r -= X->p;
    return (uint32_t)r;
}

/* a^p for a nonzero single-limb element: identity in GF(p); g^l -> g^(l p mod (q-1)) with tables */
static inline uint32_t w1_frob(const bround *X, uint32_t a)
{
    if (!X->ex) return a;
    return X->ex[(uint32_t)(((uint64_t)X->lg[a] * X->pm) % X->m)];
}

/* nx = E(A) entrywise (0 stays 0); returns true when A has a 0 entry (zero-inversion event, SPEC 3.4) */
static bool w1_entrywise(const bround *X, const uint32_t *A, uint32_t *nx)
{
    const uint32_t n = X->n;
    uint32_t j;
    bool z = false;
    if (X->rule == RULE_FROB) {
        for (j = 0; j < n; j++) {
            const uint32_t a = A[j];
            if (a == 0) {
                z = true;
                nx[j] = 0;
            } else {
                nx[j] = w1_frob(X, a);
            }
        }
        return z;
    }
    if (X->iv) {
        for (j = 0; j < n; j++) {
            z |= (A[j] == 0);
            nx[j] = X->iv[A[j]];                  /* inv_tab[0] = 0 */
        }
    } else if (X->mont) {
        /* Montgomery's simultaneous inversion: pre[j] = product of the nonzero A[0..j]; invert the total once, then
         * walk back: with ia = 1/pre[j], 1/A[j] = ia * pre[j-1] and 1/pre[j-1] = ia * A[j]. Zero entries are
         * skipped (pre[j] = pre[j-1]) and stay 0. */
        uint32_t pre[MAT_MAX_N], acc = 1u, ia;
        for (j = 0; j < n; j++) {
            if (A[j]) acc = bt_mulmod(X, acc, A[j]);
            else z = true;
            pre[j] = acc;
        }
        ia = gf1_inv_slow(X->F, acc);             /* acc != 0: a product of nonzero residues */
        for (j = n; j-- > 0;) {
            if (A[j] == 0) {
                nx[j] = 0;
                continue;
            }
            nx[j] = j ? bt_mulmod(X, ia, pre[j - 1u]) : ia;
            ia = bt_mulmod(X, ia, A[j]);
        }
    } else {
        for (j = 0; j < n; j++) {
            z |= (A[j] == 0);
            nx[j] = gf1_inv(X->F, A[j]);
        }
    }
    if (X->rule == RULE_INV_FROB)
        for (j = 0; j < n; j++)
            if (nx[j]) nx[j] = w1_frob(X, nx[j]);
    return z;
}

/* single-limb round: false when c is singular */
static bool round_w1(const bround *X, const gf_limb *c, gf_limb *nx, bool *zero)
{
    if (!circ_inverse_row(X->F, X->n, c, X->A, X->scratch)) return false;
    *zero = w1_entrywise(X, X->A, nx);
    return true;
}

/* multi-limb round */
static bool round_gen(const bround *X, const gf_limb *c, gf_limb *nx, bool *zero)
{
    const gf_field *F = X->F;
    const uint32_t w = X->w;
    uint32_t j;
    bool z = false;
    if (!circ_inverse_row(F, X->n, c, X->A, X->scratch)) return false;
    if (X->mont && X->rule != RULE_FROB) {
        /* Montgomery's simultaneous inversion in place: first nx_j = pre_j = product of the nonzero A_0..A_j, then
         * one inversion ia = 1/pre_{n-1} and a backward pass. When entry j is reached, nx_{j-1} still holds
         * pre_{j-1}, so 1/A_j = ia * pre_{j-1}, and then ia <- ia * A_j = 1/pre_{j-1}. Zero entries keep
         * pre_j = pre_{j-1}, leave ia unchanged and become 0. Costs 1 inversion + 3(n-1) products instead of n
         * inversions (an inversion costs 4-12 products in these fields, measured). */
        const uint32_t n = X->n;
        gf_limb *ia = X->tmp;
        for (j = 0; j < n; j++) {
            const gf_limb *a = EL(X->A, j, w);
            gf_limb *o = EL(nx, j, w);
            const bool az = limbs_zero(a, w);
            z |= az;
            if (j == 0) {
                if (az) gf_set_one(F, o);
                else memcpy(o, a, w * sizeof(gf_limb));
            } else if (az) {
                memcpy(o, EL(nx, j - 1u, w), w * sizeof(gf_limb));
            } else {
                gf_mul(F, o, EL(nx, j - 1u, w), a);
            }
        }
        gf_inv(F, ia, EL(nx, n - 1u, w));                  /* nonzero: a product of nonzero elements (or 1) */
        for (j = n; j-- > 0;) {
            const gf_limb *a = EL(X->A, j, w);
            gf_limb *o = EL(nx, j, w);
            if (limbs_zero(a, w)) {
                memset(o, 0, w * sizeof(gf_limb));
                continue;
            }
            if (j == 0) {
                memcpy(o, ia, w * sizeof(gf_limb));
            } else {
                gf_mul(F, o, ia, EL(nx, j - 1u, w));
                gf_mul(F, ia, ia, a);
            }
        }
        if (X->rule == RULE_INV_FROB)
            for (j = 0; j < n; j++) {
                gf_limb *o = EL(nx, j, w);
                if (!limbs_zero(o, w)) gf_frobenius(F, o, o);
            }
        *zero = z;
        return true;
    }
    for (j = 0; j < X->n; j++) {
        const gf_limb *a = EL(X->A, j, w);
        gf_limb *o = EL(nx, j, w);
        if (limbs_zero(a, w)) {
            z = true;
            memset(o, 0, w * sizeof(gf_limb));
            continue;
        }
        switch (X->rule) {
        case RULE_FROB:
            gf_frobenius(F, o, a);
            break;
        case RULE_INV_FROB:
            gf_inv(F, X->tmp, a);
            gf_frobenius(F, o, X->tmp);
            break;
        default:
            gf_inv(F, o, a);
            break;
        }
    }
    *zero = z;
    return true;
}

static inline bool cancelled(volatile const int *c1, volatile const int *c2)
{
    return (c1 && *c1) || (c2 && *c2);
}

/* ================================================================================================
 * the streaming chain
 * ============================================================================================== */

typedef struct {
    chain_status status;
    uint32_t count;            /* planets chain_run would have stored */
    uint32_t zeros;
    const gf_limb *last;       /* the last stored planet */
} srun;

/* GF(2^k) log tables, n = 4 (see the file comment). cur: 4 limbs, holds the last stored planet on return. */
static int run_bin4(const bround *X, const gf_limb *p0, gf_limb *cur, uint32_t max_planets, volatile const int *c1,
                    volatile const int *c2, srun *R)
{
    const uint32_t *ex = X->ex, *lg = X->lg, m = X->m;
    const bool strict = (X->rule == RULE_INV_STRICT);
    const int mode = X->rule == RULE_FROB ? 1 : (X->rule == RULE_INV_FROB ? 2 : 0);
    const uint32_t s0 = p0[0], s1 = p0[1], s2 = p0[2], s3 = p0[3];
    uint32_t a0 = s0, a1 = s1, a2 = s2, a3 = s3, count = 1, zeros = 0;
    chain_status st;
    int rc = GFX_OK;

    for (;;) {
        uint32_t nx[4];
        bool zero;
        if (((count - 1u) & 63u) == 0 && cancelled(c1, c2)) {
            st = CH_CANCELLED;
            rc = GFX_ERR_CANCELLED;
            break;
        }
        {
            const uint32_t e = a0 ^ a2, o = a1 ^ a3, s = e ^ o;
            if (s == 0) {                                             /* det = sigma^4 = 0: cur is the dead planet */
                st = CH_BLOCKED;
                break;
            }
            if ((a0 == 0) | (a1 == 0) | (a2 == 0) | (a3 == 0) | (e == 0) | (o == 0)) {
                gf_limb c[4];
                c[0] = a0;
                c[1] = a1;
                c[2] = a2;
                c[3] = a3;
                if (!round_w1(X, c, nx, &zero)) {                     /* cannot happen for sigma != 0 */
                    st = CH_BLOCKED;
                    break;
                }
            } else {
                /* logs: lA = log e^2, lB = log o^2, lD = log sigma^4, each reduced into [0, m); the exp table has
                 * 2m entries, so l_j + lA, lD + m - log N_j and 2 l (l < m) are valid indices */
                const uint32_t l0 = lg[a0], l1 = lg[a1], l2 = lg[a2], l3 = lg[a3];
                uint32_t lA = lg[e] << 1, lB = lg[o] << 1, lD = lg[s] << 2, N[4], j;
                if (lA >= m) lA -= m;
                if (lB >= m) lB -= m;
                if (lD >= 2u * m) lD -= 2u * m;
                if (lD >= m) lD -= m;
                N[0] = ex[l0 + lA] ^ ex[l2 + lB];
                N[1] = ex[l3 + lB] ^ ex[l1 + lA];
                N[2] = ex[l2 + lA] ^ ex[l0 + lB];
                N[3] = ex[l1 + lB] ^ ex[l3 + lA];
                zero = (N[0] == 0) | (N[1] == 0) | (N[2] == 0) | (N[3] == 0);
                if (mode == 0) {                                      /* x -> 1/x:  D / N_j */
                    for (j = 0; j < 4; j++) nx[j] = N[j] ? ex[lD + m - lg[N[j]]] : 0u;
                } else if (mode == 2) {                               /* x -> 1/x^2: (D / N_j)^2 */
                    for (j = 0; j < 4; j++) {
                        uint32_t l;
                        if (!N[j]) {
                            nx[j] = 0;
                            continue;
                        }
                        l = lD + m - lg[N[j]];
                        if (l >= m) l -= m;
                        nx[j] = ex[2u * l];
                    }
                } else {                                              /* x -> x^2: (N_j / D)^2 */
                    for (j = 0; j < 4; j++) {
                        uint32_t l;
                        if (!N[j]) {
                            nx[j] = 0;
                            continue;
                        }
                        l = lg[N[j]] + m - lD;
                        if (l >= m) l -= m;
                        nx[j] = ex[2u * l];
                    }
                }
            }
        }
        if (zero && strict) {
            st = CH_BLOCKED_ZERO;
            break;
        }
        if (nx[0] == s0 && nx[1] == s1 && nx[2] == s2 && nx[3] == s3) {
            zeros += zero ? 1u : 0u;                                  /* the closing round produced P_L = P_0 */
            st = CH_LOOP;
            break;
        }
        if (count >= max_planets) {
            st = CH_CAPPED;
            break;
        }
        zeros += zero ? 1u : 0u;
        a0 = nx[0];
        a1 = nx[1];
        a2 = nx[2];
        a3 = nx[3];
        count++;
    }
    cur[0] = a0;
    cur[1] = a1;
    cur[2] = a2;
    cur[3] = a3;
    R->status = st;
    R->count = count;
    R->zeros = zeros;
    R->last = cur;
    return rc;
}

/* every other field: cur and nx are swapped instead of copied */
static int run_generic(const bround *X, const gf_limb *p0, gf_limb *cur, gf_limb *nx, uint32_t max_planets,
                       volatile const int *c1, volatile const int *c2, srun *R)
{
    const uint32_t rl = X->rl;
    const uint32_t mask = (X->kind == BK_GEN) ? 0u : 63u;
    uint32_t count = 1, zeros = 0;
    chain_status st;
    int rc = GFX_OK;

    for (;;) {
        bool zero = false, ok;
        gf_limb *t;
        if (((count - 1u) & mask) == 0 && cancelled(c1, c2)) {
            st = CH_CANCELLED;
            rc = GFX_ERR_CANCELLED;
            break;
        }
        ok = (X->kind == BK_GEN) ? round_gen(X, cur, nx, &zero) : round_w1(X, cur, nx, &zero);
        if (!ok) {
            st = CH_BLOCKED;
            break;
        }
        if (zero && X->rule == RULE_INV_STRICT) {
            st = CH_BLOCKED_ZERO;
            break;
        }
        if (nx[0] == p0[0] && limbs_equal(nx, p0, rl)) {
            zeros += zero ? 1u : 0u;
            st = CH_LOOP;
            break;
        }
        if (count >= max_planets) {
            st = CH_CAPPED;
            break;
        }
        zeros += zero ? 1u : 0u;
        t = cur;
        cur = nx;
        nx = t;
        count++;
    }
    R->status = st;
    R->count = count;
    R->zeros = zeros;
    R->last = cur;
    return rc;
}

/* The summary with two cancel flags (the caller's and the batch's internal abort flag). last_out (n * w limbs, may be
 * NULL) receives the last stored planet, the row final_hash is computed from. */
static int summary_core(const gf_field *F, uint32_t n, const gf_limb *start_row, chain_rule rule, uint32_t max_planets,
                        mgfe_batch_result *out, volatile const int *c1, volatile const int *c2, gf_limb *last_out)
{
    gf_limb stackbuf[SUMMARY_STACK_LIMBS];
    gf_limb *work, *p0, *cur, *nx;
    bround X;
    srun R;
    size_t need;
    int rc;

    if (out) memset(out, 0, sizeof *out);
    if (!F || !start_row || !out || F->w == 0 || n == 0 || n > MAT_MAX_N || (uint32_t)rule > (uint32_t)RULE_INV_FROB ||
        max_planets == 0)
        return GFX_ERR_ARG;

    memset(&X, 0, sizeof X);
    X.F = F;
    X.n = n;
    X.w = F->w;
    X.rl = n * F->w;
    X.rule = rule;
    X.p = F->p;
    X.iv = F->inv_tab;
    if (F->kind == GF_TABLE) {
        X.ex = F->exp_tab;
        X.lg = F->log_tab;
        X.m = (uint32_t)F->q - 1u;
        X.pm = F->p % X.m;
    } else if (F->kind == GF_PRIME) {
        X.bm = UINT64_MAX / F->p;
        X.mont = (F->inv_tab == NULL);
    } else {
        /* GF_POLY: an inversion costs ~2 products for binary fields up to k = 32 (gf.c fast path) but 4-12 products
         * otherwise (measured: GF(3301^40) 9x, GF(3^20) 6x, GF(2^64) 12x); simultaneous inversion pays off above 3x */
        X.mont = !(F->p == 2 && F->k <= 32);
    }
    if (F->w > 1) X.kind = BK_GEN;
    else if (F->kind == GF_TABLE && F->p == 2 && n == 4 && X.ex && X.lg) X.kind = BK_BIN4;
    else X.kind = BK_W1;

    /* work: p0 | cur | nx | A | tmp | scratch */
    need = 4u * (size_t)X.rl + X.w + CIRC_SCRATCH_LIMBS(n, X.w);
    work = need <= SUMMARY_STACK_LIMBS ? stackbuf : (gf_limb *)malloc(need * sizeof(gf_limb));
    if (!work) return GFX_ERR_NOMEM;
    p0 = work;
    cur = p0 + X.rl;
    nx = cur + X.rl;
    X.A = nx + X.rl;
    X.tmp = X.A + X.rl;
    X.scratch = X.tmp + X.w;
    memcpy(p0, start_row, X.rl * sizeof(gf_limb));
    memcpy(cur, start_row, X.rl * sizeof(gf_limb));

    if (X.kind == BK_BIN4) rc = run_bin4(&X, p0, cur, max_planets, c1, c2, &R);
    else rc = run_generic(&X, p0, cur, nx, max_planets, c1, c2, &R);

    out->status = (uint32_t)R.status;
    out->zero_events = R.zeros;
    if (R.status == CH_LOOP) {
        out->rounds = R.count;
        out->loop_len = R.count;
    } else {
        out->rounds = R.count - 1u;
        out->loop_len = 0;
    }
    out->final_hash = batch_hash_row(F, n, R.last);
    if (last_out) memcpy(last_out, R.last, X.rl * sizeof(gf_limb));
    if (work != stackbuf) free(work);
    return rc;
}

int batch_chain_summary(const gf_field *F, uint32_t n, const gf_limb *start_row, chain_rule rule,
                        uint32_t max_planets, mgfe_batch_result *out, volatile const int *cancel)
{
    return summary_core(F, n, start_row, rule, max_planets, out, cancel, NULL, NULL);
}

/* ================================================================================================
 * One table field for a whole batch (GF_TABLE sizes)
 *
 * Building GF_TABLE tables costs O(q) with random memory access (GF(2^20): about 20 MB per field); with a field per
 * chain, 2000 chains of GF(2^20) spent 7.3 s on 24 threads building tables. All IRRs of degree k define isomorphic
 * fields, so the batch builds ONE table field K0 (from the first IRR) and maps chain i's field GF(p)[x]/(f_i) onto K0
 * by x -> r_i, a root of f_i in K0:   phi_i(sum_t d_t x^t) = sum_t d_t r_i^t.
 * phi_i is a field isomorphism, and the matrix inverse, the entrywise inverse (0 -> 0), the Frobenius and every
 * equality and zero test commute with it, so the chain run in K0 from phi_i(P0) is the image of chain i: the same
 * status, rounds, loop length and zero events. Its last planet is mapped back with phi_i^-1 before hashing: the
 * digits of phi_i(a) in K0's basis are M_i d (column t of M_i = digits of r_i^t), so d = M_i^-1 (digits); M_i is
 * invertible over GF(p) because 1, r_i, ..., r_i^(k-1) are independent (r_i has degree k).
 * Roots: every element of K0 of degree k is a root of exactly one IRR of degree k, its minimal polynomial
 * prod_s (X - a^(p^s)). With a = g^j the conjugates are g^(j p^s mod (q-1)): the cyclotomic coset of j. The cosets
 * are walked once (a bitmap of the visited logarithms); for each coset of size k the minimal polynomial is formed in
 * K0 (k^2 table products; its coefficients land in GF(p), canonical integers < p) and looked up among the batch's
 * IRRs by its code sum_(j<k) f_j p^j < q (a direct table, chains with equal IRRs chained). About q k table
 * operations in all, once per batch; the walk stops when every IRR has a root. An IRR without a root (reducible,
 * not monic, a coefficient >= p) makes the batch use per-chain fields, whose gf_init reports the exact error.
 * ============================================================================================== */

#define ISO_MIN_Q      4096u     /* below this a table costs microseconds: per-chain fields are as fast */
#define ISO_MIN_CHAINS 8u

typedef struct {
    gf_field K0;               /* table field of irrs[0] */
    uint32_t *root;            /* count entries: canonical integer of a root of irrs[i] in K0 */
} iso_ctx;

static void iso_free(iso_ctx *I)
{
    gf_free(&I->K0);
    free(I->root);
    I->root = NULL;
}

/* code of a monic polynomial of degree k without its leading term: sum_(j<k) f_j p^j (< q); UINT32_MAX if a
 * coefficient is >= p or the polynomial is not monic */
static uint32_t iso_code(const uint32_t *f, uint32_t p, uint32_t k)
{
    uint32_t c = 0, j;
    if (f[k] != 1u) return UINT32_MAX;
    for (j = k; j-- > 0;) {
        if (f[j] >= p) return UINT32_MAX;
        c = c * p + f[j];
    }
    return c;
}

static int iso_setup(const mgfe_batch_desc *d, uint32_t q, iso_ctx *I)
{
    const uint32_t p = d->p, k = d->k, n1 = q - 1u, count = d->count;
    uint32_t *head = NULL, *next = NULL, *conj = NULL, found = 0, i, j;
    uint8_t *seen = NULL;
    int rc = GFX_OK;

    memset(I, 0, sizeof *I);
    rc = gf_init(&I->K0, p, k, d->irrs);
    if (rc != GFX_OK || I->K0.kind != GF_TABLE) {
        if (rc == GFX_OK) rc = GFX_ERR_UNSUPPORTED;
        goto fail;
    }
    I->root = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)count);
    head = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)q);
    next = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)count);
    seen = (uint8_t *)calloc((size_t)n1 / 8u + 1u, 1);
    conj = (uint32_t *)malloc(sizeof(uint32_t) * k);
    if (!I->root || !head || !next || !seen || !conj) {
        rc = GFX_ERR_NOMEM;
        goto fail;
    }
    for (j = 0; j < q; j++) head[j] = UINT32_MAX;
    for (i = count; i-- > 0;) {                          /* lists in increasing chain order */
        const uint32_t c = iso_code(d->irrs + (size_t)i * (k + 1u), p, k);
        if (c == UINT32_MAX) {
            rc = GFX_ERR_REDUCIBLE;                      /* per-chain gf_init reports the exact error */
            goto fail;
        }
        next[i] = head[c];
        head[c] = i;
        I->root[i] = UINT32_MAX;
    }
    for (j = 1; j < n1 && found < count; j++) {
        uint32_t sz = 0, e = j, s, t, c[GF_MAX_K + 1], code = 0;
        bool ok = true;
        if (seen[j >> 3] & (1u << (j & 7u))) continue;
        do {                                             /* the coset of j: j p^s mod (q - 1) */
            seen[e >> 3] |= (uint8_t)(1u << (e & 7u));
            if (sz < k) conj[sz] = e;
            sz++;
            e = (uint32_t)(((uint64_t)e * p) % n1);
        } while (e != j);
        if (sz != k) continue;                           /* degree sz < k: a root of an IRR of lower degree */
        /* c(X) = prod_s (X - g^conj[s]), coefficients c[0..k], c[k] = 1 */
        c[0] = 1u;
        for (s = 0; s < k; s++) {
            const uint32_t a = I->K0.exp_tab[conj[s]];
            c[s + 1] = c[s];
            for (t = s; t >= 1; t--) c[t] = gf1_sub(&I->K0, c[t - 1], gf1_mul(&I->K0, a, c[t]));
            c[0] = gf1_neg(&I->K0, gf1_mul(&I->K0, a, c[0]));
        }
        for (t = k; t-- > 0;) {
            if (c[t] >= p) ok = false;                   /* cannot happen: the coefficients lie in GF(p) */
            code = code * p + c[t];
        }
        if (!ok || code >= q) continue;
        for (i = head[code]; i != UINT32_MAX; i = next[i]) {
            I->root[i] = I->K0.exp_tab[j];
            found++;
        }
        head[code] = UINT32_MAX;                         /* each IRR needs one root */
    }
    if (found < count) rc = GFX_ERR_REDUCIBLE;           /* some IRR has no root of degree k: not irreducible */
fail:
    free(head);
    free(next);
    free(seen);
    free(conj);
    if (rc != GFX_OK) iso_free(I);
    return rc;
}

/* d = M^-1 y over GF(p) (k <= 20): Gauss-Jordan on [M | y] for one vector at a time is enough here, as only the last
 * planet (n elements) is mapped back. M (column t = K0 digits of r^t) is invertible (see the section comment). */
static void iso_solve(const uint32_t *M, uint32_t k, uint32_t p, const uint32_t *y, uint32_t *dout)
{
    uint32_t A[20][21], r, c, i;
    for (r = 0; r < k; r++) {
        for (c = 0; c < k; c++) A[r][c] = M[r * k + c];
        A[r][k] = y[r];
    }
    for (c = 0; c < k; c++) {
        uint32_t piv = c, inv;
        while (piv < k && A[piv][c] == 0) piv++;
        if (piv == k) continue;                          /* singular: cannot happen */
        if (piv != c)
            for (i = 0; i <= k; i++) {
                const uint32_t t = A[c][i];
                A[c][i] = A[piv][i];
                A[piv][i] = t;
            }
        inv = (uint32_t)gfx_powmod_u64(A[c][c], p - 2u, p);
        for (i = c; i <= k; i++) A[c][i] = (uint32_t)((uint64_t)A[c][i] * inv % p);
        for (r = 0; r < k; r++) {
            const uint32_t f = A[r][c];
            if (r == c || f == 0) continue;
            for (i = c; i <= k; i++) A[r][i] = (uint32_t)((A[r][i] + (uint64_t)(p - f) * A[c][i]) % p);
        }
    }
    for (r = 0; r < k; r++) dout[r] = A[r][k];
}

/* ================================================================================================
 * CPU batch
 * ============================================================================================== */

/* basic descriptor checks shared by the CPU paths (the GPU loader has its own) */
static int check_desc(const mgfe_batch_desc *d, const mgfe_batch_result *out)
{
    size_t i, nd;
    if (!d) return GFX_ERR_ARG;
    if (d->abi_version != MGFE_GPU_ABI_VERSION) return GFX_ERR_ARG;   /* uninitialised or foreign descriptor */
    if (d->count == 0) return GFX_OK;
    if (!out || !d->irrs || !d->start_digits) return GFX_ERR_ARG;
    if (d->p < 2 || d->k < 1 || d->k > GF_MAX_K || d->n < 1 || d->n > MAT_MAX_N || d->rule > (uint32_t)RULE_INV_FROB ||
        d->max_planets < 1)
        return GFX_ERR_ARG;
    if (!gfx_is_prime_u64(d->p)) return GFX_ERR_NOT_PRIME;
    nd = (size_t)d->n * d->k;
    for (i = 0; i < nd; i++)
        if (d->start_digits[i] >= d->p) return GFX_ERR_RANGE;     /* as the GPU backend */
    return GFX_OK;
}

typedef struct {
    const mgfe_batch_desc *d;
    mgfe_batch_result *out;
    volatile const int *cancel;
    volatile uint32_t *progress;
    volatile int abort;        /* set by the first failing chain: the others stop */
    gfx_mutex lock;            /* guards err */
    int err;
    uint64_t start_hash;       /* hash of P0 (reported by chains that never started) */
    const iso_ctx *iso;        /* one shared table field for every chain (NULL: a field per chain) */
} cpu_job;

static void cpu_job_fail(cpu_job *J, int rc)
{
    gfx_mutex_lock(&J->lock);
    if (J->err == GFX_OK) J->err = rc;
    gfx_mutex_unlock(&J->lock);
    gfx_atomic_store_int(&J->abort, 1);
}

static void cpu_chain(void *arg, uint32_t i, uint32_t worker)
{
    cpu_job *J = (cpu_job *)arg;
    const mgfe_batch_desc *d = J->d;
    mgfe_batch_result *r = &J->out[i];
    gf_limb row[MAT_MAX_N * GF_MAX_K];         /* n * w limbs, 8 KB at most */
    gf_field F;
    uint32_t e;
    int rc;
    (void)worker;

    memset(r, 0, sizeof *r);
    r->status = (uint32_t)CH_CANCELLED;
    r->final_hash = J->start_hash;
    if (gfx_atomic_load_int(&J->abort) || (J->cancel && *J->cancel)) goto done;   /* never started */

    if (J->iso) {
        /* the chain in the shared field K0 through phi_i: x -> r_i (see "One table field for a whole batch") */
        const gf_field *K = &J->iso->K0;
        const uint32_t k = d->k, p = d->p, rt = J->iso->root[i];
        uint32_t pw[20], M[20 * 20], y[20], dg[20], t;
        gf_limb last[MAT_MAX_N];
        pw[0] = 1u;
        for (t = 1; t < k; t++) pw[t] = gf1_mul(K, pw[t - 1], rt);
        for (t = 0; t < k; t++) {                  /* column t of M = K0 digits of r^t */
            uint32_t v = pw[t], s;
            for (s = 0; s < k; s++) {
                M[s * k + t] = v % p;
                v /= p;
            }
        }
        for (e = 0; e < d->n; e++) {
            const uint32_t *ds = d->start_digits + (size_t)e * k;
            uint32_t a = 0;
            for (t = 0; t < k; t++)
                if (ds[t]) a = gf1_add(K, a, gf1_mul(K, ds[t], pw[t]));   /* a digit is the constant ds[t] of K0 */
            row[e] = a;
        }
        rc = summary_core(K, d->n, row, (chain_rule)d->rule, d->max_planets, r, J->cancel, &J->abort, last);
        if (rc == GFX_OK || rc == GFX_ERR_CANCELLED) {
            uint64_t h = MGFE_HASH_INIT;
            for (e = 0; e < d->n; e++) {           /* back to chain i's basis: d = M^-1 (K0 digits) */
                uint32_t v = last[e];
                for (t = 0; t < k; t++) {
                    y[t] = v % p;
                    v /= p;
                }
                iso_solve(M, k, p, y, dg);
                for (t = 0; t < k; t++) h = gfx_hash_mix(h, dg[t]);
            }
            r->final_hash = h;
        }
        goto check;
    }
    rc = gf_init(&F, d->p, d->k, d->irrs + (size_t)i * (d->k + 1u));
    if (rc == GFX_OK) {
        for (e = 0; e < d->n; e++) gf_from_digits(&F, row + (size_t)e * F.w, d->start_digits + (size_t)e * d->k);
        rc = summary_core(&F, d->n, row, (chain_rule)d->rule, d->max_planets, r, J->cancel, &J->abort, NULL);
    }
    gf_free(&F);                               /* also safe after a failed gf_init */
check:
    if (rc != GFX_OK && rc != GFX_ERR_CANCELLED) {
        memset(r, 0, sizeof *r);               /* CH_EMPTY: no result for this chain */
        r->final_hash = J->start_hash;
        cpu_job_fail(J, rc);
    }
done:
    if (J->progress) gfx_atomic_inc_u32(J->progress);
}

int batch_run_cpu(const mgfe_batch_desc *d, mgfe_batch_result *out, uint32_t threads, volatile const int *cancel,
                  volatile uint32_t *progress)
{
    cpu_job J;
    gfx_pool *pool = NULL;
    iso_ctx iso;
    uint32_t nt, i;
    uint64_t q = 0;
    bool table = false;
    int rc;

    if (progress) gfx_atomic_store_u32(progress, 0);
    rc = check_desc(d, out);
    if (rc != GFX_OK || d->count == 0) return rc;

    memset(&J, 0, sizeof J);
    memset(&iso, 0, sizeof iso);
    J.d = d;
    J.out = out;
    J.cancel = cancel;
    J.progress = progress;
    J.err = GFX_OK;
    J.start_hash = hash_digits(d->start_digits, (size_t)d->n * d->k);
    gfx_mutex_init(&J.lock);

    table = d->k >= 2 && gfx_ipow_u64(d->p, d->k, &q) && q <= GF_TABLE_MAX_Q;
    if (table && q >= ISO_MIN_Q && d->count >= ISO_MIN_CHAINS && iso_setup(d, (uint32_t)q, &iso) == GFX_OK)
        J.iso = &iso;                                  /* one table field for all chains */

    nt = threads ? threads : gfx_cpu_count();
    if (nt > d->count) nt = d->count;
    if (nt > MAX_POOL_THREADS) nt = MAX_POOL_THREADS;
    if (table && !J.iso) {
        /* every worker holds one GF_TABLE field at a time: antilog (2q), log, inverse and, for odd p, Zech tables,
         * about 20 bytes per element (q = 2^20: ~20 MB). Keep the concurrent tables below ~1 GiB. */
        uint64_t maxt = (1ull << 30) / (20u * q + 4096u);
        if (maxt < 1) maxt = 1;
        if (nt > maxt) nt = (uint32_t)maxt;
    }
    if (nt > 1) pool = gfx_pool_create(nt - 1u);   /* NULL on failure: gfx_parallel_for then runs sequentially */
    gfx_parallel_for(pool, d->count, cpu_chain, &J);
    gfx_pool_destroy(pool);
    if (J.iso) iso_free(&iso);

    if (J.err != GFX_OK) return J.err;
    for (i = 0; i < d->count; i++)
        if (out[i].status == (uint32_t)CH_CANCELLED) return GFX_ERR_CANCELLED;
    return GFX_OK;
}

/* ================================================================================================
 * GPU and dispatch
 * ============================================================================================== */

int batch_run_gpu(const mgfe_batch_desc *d, mgfe_batch_result *out, volatile const int *cancel,
                  volatile uint32_t *progress)
{
    return gpu_batch(d, out, cancel, progress);   /* GFX_ERR_UNSUPPORTED when no backend is loaded */
}

/* BATCH_AUTO. One GPU thread runs one chain and is 20 to 200 times slower per round than one CPU thread, and a GPU
 * batch takes as long as its longest chain, while the CPU threads share the total work. So the GPU wins only above a
 * break-even number of chains, which depends on the backend's kernel family and on how fast the CPU arithmetic of
 * the field is. Chains at which both devices take the same time, measured with galaxy-like batches (sampled IRRs,
 * one start, max planets 20,000 and 200,000) on an RTX 3090 against 24 CPU threads, together with the verify report:
 *   p = 2, k <= 20  (GPU kbin, CPU log tables)       n = 4: 460-2,900 (smaller fields higher)   n = 6, 8: 320-4,200
 *   p = 2, 21..32   (GPU kbin, CPU polynomials)      n = 4: 40-45
 *   p odd, q <= 2^20 (GPU klog)                      n = 4: q < 4096: 800-1,950, q < 32768: 200-840, larger 120-330;
 *                                                    n = 6: 570-1,300
 *   p odd, q > 2^20 (GPU kgen)                       400-1,100 (GF(3301^40): 390-510, GF(65537^2): 1,080)
 *   p = 2, k > 32   (GPU kgen, one bit per word)     4,300-5,400 (GF(2^40) galaxy: GPU 264 s, CPU 6.6 s)
 * The thresholds sit at the upper end of each range (near a threshold both devices take about as long) and scale
 * with the CPU thread count. The old rule (any batch of 32 chains or more) sent e.g. GF(2^64) 256 chains to a GPU
 * 23x slower than the CPU. */
static bool auto_prefers_gpu(const mgfe_batch_desc *d)
{
    uint64_t q = 0;
    double G;
    const bool fits = gfx_ipow_u64(d->p, d->k, &q);
    if (d->k > AUTO_GPU_MAX_K || d->count == 0) return false;   /* beyond the backend's limit */
    if (d->p == 2u && d->k <= 20u) G = d->n != 4u ? 2500.0 : d->k <= 12u ? 3000.0 : d->k <= 16u ? 2000.0 : 1500.0;
    else if (d->p == 2u && d->k <= 32u) G = d->n == 4u ? 64.0 : 128.0;
    else if (d->p != 2u && fits && q <= GF_TABLE_MAX_Q) G = (q < 4096u ? 1500.0 : q < 32768u ? 700.0 : 300.0) * (d->n == 4u ? 1.0 : 3.0);
    else if (d->p == 2u) G = 6000.0;
    else G = 1000.0;
    return (double)d->count >= G * (double)gfx_cpu_count() / 24.0;
}

int batch_run(const mgfe_batch_desc *d, mgfe_batch_result *out, batch_device dev, volatile const int *cancel,
              volatile uint32_t *progress, batch_device *used)
{
    int rc;
    if (used) *used = BATCH_CPU;
    if ((uint32_t)dev > (uint32_t)BATCH_AUTO) return GFX_ERR_ARG;
    if (dev == BATCH_GPU || (dev == BATCH_AUTO && d && gpu_is_loaded() && auto_prefers_gpu(d))) {
        rc = batch_run_gpu(d, out, cancel, progress);
        if (rc != GFX_ERR_UNSUPPORTED && rc != GFX_ERR_NOMEM) {
            if (used) *used = BATCH_GPU;
            return rc;
        }
        /* no usable backend for this batch: the CPU reference gives identical results */
    }
    return batch_run_cpu(d, out, 0, cancel, progress);
}

/* ================================================================================================
 * benchmark (SPEC 8.4)
 *
 * Workload: GF(p^k) with a deterministic random IRR (poly_sampler; k = 1: the prime field), n x n, RULE_INV,
 * random starts (invertible ones when found within 16 tries). Throughput = round attempts per second, where a chain
 * that ends without a loop also counts its last (failed or discarded) round: work = rounds + (status != CH_LOOP).
 *   CPU: one shared field, gfx_cpu_count() threads, each chain a different random start (built in parallel and not
 *        timed); field construction is not included (it is per batch, not per round).
 *   GPU: whole batches through gpu_batch at the chain count of a default galaxy (SPEC 8.2): all N_p(k) IRRs when
 *        there are at most 4,096, else 256 sampled ones (mgfe_cli's default sample). One GPU thread runs one chain
 *        and the GPU's rate grows almost linearly with the chain count up to its resident capacity, so the former
 *        fixed 2,048 chains overstated the rate of a 256-chain galaxy 4-10x. Up to 64 distinct sampled IRRs are
 *        repeated to that count; all chains start from one random row (the ABI shares the start digits); the
 *        backend's per-call setup is included. k beyond the backend's limit (64) returns 0 at once.
 * Budget: no single run may take more than a small part of `seconds`. The first run is one round per chain (CPU:
 * one chain per thread), which measures the cost of a round however slow the field is (16x16 over GF(17^64): ~3 ms
 * per round; the former first run of 192 chains x 256 rounds took 7 s against a 0.1 s budget). Every later run is
 * sized from the previous one to last about a tenth of the budget, at most 16x longer (the cap grows while most
 * chains reach it, otherwise the number of chains), and the loop stops when the predicted next run would overrun the
 * budget. Only the field construction and a first run whose single round exceeds the budget can exceed it.
 * Measured on a 24-thread desktop: GF(2^8) 4x4 ~1e9 rounds/s, GF(2^16) 4x4 ~3.6e8, GF(3301^40) 4x4 ~6.6e5 (CPU).
 * GPU (leftovers): a batch call has a fixed cost a besides its rounds - allocation, uploads, the Rabin test of every
 * modulus (GF_POLY), launches - and then b per chain-round: GF(3301^40) a ~11 ms with 1,024 chains, ~35 ms with
 * 8,192, ~60-70 ms with 16,384; GF(3301^64) x 64 ~30 ms; GF(4294967291^64) x 64 ~0.3 s. The rate was total work /
 * total time over one-round calls (estimates 32-64x too long), so the rate is now 1 / b and a the fixed cost
 * (batch_benchmark_ex), from a least-squares line t = a + b w through the runs (from three runs on without the first,
 * whose call also carries the process's first allocations on the device). The first run is one round per chain;
 * every later one is sized from an upper bound of b to 60 % of what is left of the budget (at most 16x the cap
 * before). The bound: the slope plus the noise of a call (15 % of the shortest run + 1.5 ms) over the spread of the
 * runs' work, never above the plain time per round of any run. A fit counts once its per-round part reaches half
 * the fixed part and twice the noise. The leftovers review found the first version (all of a call counted as rounds
 * until the fit counted) stuck at one or two runs whenever a call took more than ~0.3 of the budget: GF(3301^40) with
 * 16,384 chains (72 ms calls) estimated 6.0 min for 25-27 s, GF(3301^64) x 64 25-52 s for 9 s, GF(4294967291^64) x 64
 * (a first call of 0.38 s) 30 min for 20 s. So the budget grows to 8 first calls (at most BENCH_GPU_MAX_SECONDS), a
 * fit that never counts returns its bound (info->bound: the estimate says "up to") instead of a one-round rate, and
 * once the fit counts the benchmark starts no run that would make it last longer than the batch it measures for
 * (job_work) is predicted to (GF(2^21) x 64: 0.16 s of benchmark for a 0.04 s batch). The chain count can be given
 * (batch_benchmark_ex), since the GPU's rate grows with it (GF(3301^40): 256 chains 3.2 x 10^5, 1,024 chains
 * 1.3 x 10^6 rounds/s).
 * ============================================================================================== */

#define BENCH_GPU_SAMPLE 256u        /* chains of a sampled galaxy (mgfe_cli DEFAULT_SAMPLE) */
#define BENCH_GPU_ENUM   4096u       /* enumeration limit (SPEC 8.2) */
#define BENCH_GPU_MAX_CHAINS 65536u  /* batch_benchmark_ex: more chains are measured at this count (the GPU is full) */
#define BENCH_GPU_MAX_SECONDS 2.0    /* the GPU's budget grows to 8 first calls, never beyond this */
#define BENCH_GPU_MAX_RUNS 32u

typedef struct {
    const gf_field *F;
    uint32_t n, max_planets;
    gf_limb *starts;           /* chains * n * w limbs */
    mgfe_batch_result *res;
    uint64_t seed;             /* chain i's start comes from seed and i */
    gf_limb *scratch;          /* per worker id: CIRC_SCRATCH_LIMBS(n, w) + w limbs */
} bench_job;

static void bench_chain(void *arg, uint32_t i, uint32_t worker)
{
    bench_job *B = (bench_job *)arg;
    (void)worker;
    summary_core(B->F, B->n, B->starts + (size_t)i * B->n * B->F->w, RULE_INV, B->max_planets, &B->res[i], NULL,
                 NULL, NULL);
}

static uint64_t work_of(const mgfe_batch_result *r, uint32_t cnt)
{
    uint64_t s = 0;
    uint32_t i;
    for (i = 0; i < cnt; i++) s += (uint64_t)r[i].rounds + (r[i].status != (uint32_t)CH_LOOP ? 1u : 0u);
    return s;
}

/* random element of F */
static void rand_element(const gf_field *F, uint64_t *rng, gf_limb *a)
{
    if (F->kind != GF_POLY) {
        gf_from_u64(F, a, gfx_rand_below(rng, F->q));
    } else {
        uint32_t d[GF_MAX_K], t;
        for (t = 0; t < F->k; t++) d[t] = (uint32_t)gfx_rand_below(rng, F->p);
        gf_from_digits(F, a, d);
    }
}

/* random start rows, invertible when one is found within 16 tries */
static void rand_starts(const gf_field *F, uint32_t n, uint32_t cnt, uint64_t *rng, gf_limb *rows, gf_limb *scratch,
                        gf_limb *det)
{
    const uint32_t w = F->w;
    uint32_t i, j, tries;
    for (i = 0; i < cnt; i++) {
        gf_limb *r = rows + (size_t)i * n * w;
        for (tries = 0; tries < 16; tries++) {
            for (j = 0; j < n; j++) rand_element(F, rng, EL(r, j, w));
            if (circ_det(F, n, r, det, scratch)) break;
        }
    }
}

/* chain i's start (parallel; per-worker scratch) */
static void bench_start(void *arg, uint32_t i, uint32_t worker)
{
    bench_job *B = (bench_job *)arg;
    const size_t cs = CIRC_SCRATCH_LIMBS(B->n, B->F->w);
    gf_limb *scr = B->scratch + (size_t)worker * (cs + B->F->w);
    uint64_t rng = B->seed ^ (0x9E3779B97F4A7C15ull * ((uint64_t)i + 1u));
    rand_starts(B->F, B->n, 1, &rng, B->starts + (size_t)i * B->n * B->F->w, scr, scr + cs);
}

/* one IRR of degree k over GF(p) (k = 1: x), deterministic */
static bool bench_irr(uint32_t p, uint32_t k, uint64_t seed, poly_sampler *S, bool init, uint32_t *f)
{
    if (k == 1) {
        f[0] = 0;
        f[1] = 1;
        return true;
    }
    if (init) poly_sampler_init(S, p, k, seed);
    return poly_sampler_next(S, f);
}

/* growth factor for the next run: towards a tenth of the budget, between 2x and 16x (1x once a run is that long) */
static double bench_growth(double dt, double seconds)
{
    double f;
    if (dt >= 0.1 * seconds) return 1.0;
    f = 0.1 * seconds / (dt > 1e-5 ? dt : 1e-5);
    return f < 2.0 ? 2.0 : (f > 16.0 ? 16.0 : f);
}

static double bench_cpu(uint32_t p, uint32_t k, uint32_t n, double seconds, uint32_t *runs_out)
{
    const double t_begin = gfx_now();
    uint32_t irr[GF_MAX_K + 1];
    poly_sampler S;
    gf_field F;
    gfx_pool *pool = NULL;
    gf_limb *starts = NULL, *scratch = NULL;
    mgfe_batch_result *res = NULL;
    uint32_t threads, chains, chains_max, cap = 1, good_cap = 0;
    uint64_t seed = 0x4D47464542454E43ull ^ ((uint64_t)p << 20) ^ ((uint64_t)k << 8) ^ n, total_work = 0, bal_work = 0;
    double total_time = 0.0, rate = 0.0, t_starts = 0.0, bal_time = 0.0;

    if (!bench_irr(p, k, 0x4D474645u, &S, true, irr)) return 0.0;
    if (gf_init(&F, p, k, irr) != GFX_OK) {
        gf_free(&F);
        return 0.0;
    }
    threads = gfx_cpu_count();
    if (threads > MAX_POOL_THREADS) threads = MAX_POOL_THREADS;
    chains = threads;
    /* more chains only while their start rows stay below ~32 MB */
    chains_max = (uint32_t)((32u << 20) / ((size_t)n * F.w * sizeof(gf_limb)));
    if (chains_max > (1u << 16)) chains_max = 1u << 16;
    if (chains_max < chains) chains_max = chains;
    starts = (gf_limb *)malloc((size_t)chains_max * n * F.w * sizeof(gf_limb));
    res = (mgfe_batch_result *)malloc((size_t)chains_max * sizeof *res);
    scratch = (gf_limb *)malloc(((size_t)threads + 1u) * (CIRC_SCRATCH_LIMBS(n, F.w) + F.w) * sizeof(gf_limb));
    if (!starts || !scratch || !res) goto out;
    if (threads > 1) pool = gfx_pool_create(threads - 1u);   /* worker ids 0 .. threads - 1: scratch has threads + 1 */

    for (;;) {
        bench_job B;
        double t0, t1, dt, f, pred;
        uint64_t wk;
        B.F = &F;
        B.n = n;
        B.max_planets = cap;
        B.starts = starts;
        B.res = res;
        B.scratch = scratch;
        B.seed = seed;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        t0 = gfx_now();
        gfx_parallel_for(pool, chains, bench_start, &B);
        t1 = gfx_now();
        t_starts = t1 - t0;
        t0 = t1;
        gfx_parallel_for(pool, chains, bench_chain, &B);
        t1 = gfx_now();
        wk = work_of(res, chains);
        total_work += wk;
        dt = t1 - t0;
        total_time += dt;
        if (runs_out) (*runs_out)++;
        if (getenv("MGFE_BENCH_TRACE"))                      /* diagnostics: one line per run on stderr */
            fprintf(stderr, "[bench] CPU GF(%u^%u) %ux%u, %u chains, cap %u: %.2f ms (+ %.2f ms starts), work %llu: %.4g rounds/s\n",
                    p, k, n, n, chains, cap, dt * 1e3, t_starts * 1e3, (unsigned long long)wk, dt > 0.0 ? (double)wk / dt : 0.0);
        /* a run in which (nearly) every chain reached the cap kept every thread busy to its end: the rate counts those
           runs only (when they hold at least 30 % of the time). In the others chains ended early (blocks, rings) and the
           threads that finished waited for the longest chain - with one chain per thread GF(2^16) measured 2.4-3.2 x 10^8
           rounds/s at a cap of 342,330, its 4,080-chain batch ran at 4.0 x 10^8 (leftovers) */
        if ((double)wk >= 0.9 * (double)chains * (double)cap) {
            bal_work += wk;
            bal_time += dt;
            if (cap > good_cap) good_cap = cap;
        }
        /* the next run: a longer cap helps only if most chains reach it, otherwise more chains */
        f = bench_growth(dt + t_starts, seconds);
        pred = (dt + t_starts) * f;
        if (t1 - t_begin + 1.25 * pred > seconds) break;
        if (good_cap && cap > good_cap && chains < chains_max) {
            /* chains ended well before this cap: back to the longest cap they all reached, with as many more chains as
               keep the run as long as planned */
            const double c = (double)chains * ((double)cap / (double)good_cap) * f;
            chains = c > (double)chains_max ? chains_max : (uint32_t)c;
            cap = good_cap;
        } else if (f > 1.0) {
            if (2u * wk >= (uint64_t)chains * cap && cap < (1u << 24)) {
                const double c = (double)cap * f;
                cap = c > (double)(1u << 24) ? (1u << 24) : (uint32_t)c;
            } else if (chains < chains_max) {
                const double c = (double)chains * f;
                chains = c > (double)chains_max ? chains_max : (uint32_t)c;
            } else if (cap < (1u << 24)) {
                const double c = (double)cap * f;
                cap = c > (double)(1u << 24) ? (1u << 24) : (uint32_t)c;
            }
        }
    }
    if (bal_time > 0.0 && bal_time >= 0.3 * total_time) rate = (double)bal_work / bal_time;
    else if (total_time > 0.0) rate = (double)total_work / total_time;
out:
    gfx_pool_destroy(pool);
    free(starts);
    free(scratch);
    free(res);
    gf_free(&F);
    return rate;
}

static double bench_gpu(uint32_t p, uint32_t k, uint32_t n, double seconds, uint32_t chains, double job_work,
                        batch_bench_info *info)
{
    const double t_begin = gfx_now();
    const uint32_t distinct_max = 64u;
    const bool trace = getenv("MGFE_BENCH_TRACE") != NULL;   /* diagnostics: one line per run on stderr */
    uint32_t *irrs = NULL, *digits = NULL, distinct = 0, i, cap = 1, count = BENCH_GPU_SAMPLE, m = 0;
    poly_sampler S;
    gf_field F;
    gf_limb *row = NULL, *scratch = NULL, *det = NULL;
    mgfe_batch_result *res = NULL;
    mgfe_batch_desc d;
    uint64_t rng = 0x4D47464547505521ull ^ ((uint64_t)p << 20) ^ ((uint64_t)k << 8) ^ n, exact = 0;
    /* runs: work (chain-rounds) and time; the fit a + b w, the upper bound b_up of b, and the line through the
       shortest fitted run (w_lo, t_lo) */
    double rw[BENCH_GPU_MAX_RUNS], rt[BENCH_GPU_MAX_RUNS];
    double rate = 0.0, lg = 0.0, budget = seconds, a = 0.0, b = 0.0, b_up = 0.0, w_lo = 0.0, t_lo = 0.0;
    bool trusted = false;

    memset(&F, 0, sizeof F);
    if (!gpu_is_loaded() || k > AUTO_GPU_MAX_K) return 0.0;   /* beyond the backend's limit: nothing to measure */
    /* the batch's chain count, else the chain count of a default galaxy (SPEC 8.2) */
    if (chains) count = chains < BENCH_GPU_MAX_CHAINS ? chains : BENCH_GPU_MAX_CHAINS;
    else if (k == 1) count = 1;
    else if (poly_count_irreducible(p, k, &exact, &lg) && exact <= BENCH_GPU_ENUM) count = exact ? (uint32_t)exact : 1u;
    irrs = (uint32_t *)malloc((size_t)count * (k + 1u) * sizeof(uint32_t));
    digits = (uint32_t *)malloc((size_t)n * k * sizeof(uint32_t));
    res = (mgfe_batch_result *)malloc((size_t)count * sizeof *res);
    if (!irrs || !digits || !res) goto out;
    for (i = 0; i < distinct_max && i < count; i++) {
        /* sampling stops after a twentieth of the budget (a fifth before the leftovers pass: the runs need it more): for
         * huge degrees (k = 64, p near 2^32) one Rabin-tested IRR costs tens of ms, and 64 of them froze the caller for
         * 3 s against a 0.1 s budget. The chains' timing hardly depends on which IRRs they use. */
        if (i > 0 && gfx_now() - t_begin > 0.05 * seconds) break;
        if (!bench_irr(p, k, 0x4D474645u, &S, i == 0, irrs + (size_t)i * (k + 1u))) break;
        distinct++;
        if (k == 1) break;
    }
    if (distinct == 0) goto out;
    for (i = distinct; i < count; i++)
        memcpy(irrs + (size_t)i * (k + 1u), irrs + (size_t)(i % distinct) * (k + 1u), (k + 1u) * sizeof(uint32_t));
    /* one random start, invertible under the first IRR if possible; its digits serve every chain */
    if (gf_init(&F, p, k, irrs) != GFX_OK) goto out;
    row = (gf_limb *)malloc((size_t)n * F.w * sizeof(gf_limb));
    scratch = (gf_limb *)malloc(CIRC_SCRATCH_LIMBS(n, F.w) * sizeof(gf_limb));
    det = (gf_limb *)malloc((size_t)F.w * sizeof(gf_limb));
    if (!row || !scratch || !det) goto out;
    rand_starts(&F, n, 1, &rng, row, scratch, det);
    for (i = 0; i < n; i++) gf_to_digits(&F, EL(row, i, F.w), digits + (size_t)i * k);

    memset(&d, 0, sizeof d);
    d.abi_version = MGFE_GPU_ABI_VERSION;
    d.p = p;
    d.k = k;
    d.n = n;
    d.rule = (uint32_t)RULE_INV;
    d.count = count;
    d.irrs = irrs;
    d.start_digits = digits;
    for (;;) {
        double t0, t1, dt, now, left, want, w_hi = 0.0, noise, sw = 0.0, st = 0.0, sww = 0.0, swt = 0.0;
        uint32_t j, s0, ns;
        uint64_t wk;
        int rc;
        d.max_planets = cap;
        t0 = gfx_now();
        rc = gpu_batch(&d, res, NULL, NULL);
        t1 = gfx_now();
        if (rc != GFX_OK) {
            m = 0;                                           /* e.g. the backend refuses this size: not supported */
            break;
        }
        dt = t1 - t0;
        wk = work_of(res, count);
        rw[m] = (double)(wk ? wk : 1u);
        rt[m] = dt > 1e-7 ? dt : 1e-7;
        m++;
        /* a first call this slow leaves no room for the runs a fit needs within the budget: up to 8 first calls */
        if (m == 1) budget = fmax(seconds, fmin(BENCH_GPU_MAX_SECONDS, 8.0 * rt[0]));
        /* the line t = a + b w (a = the call's fixed cost, b = time per chain-round), from three runs on without the
           first one (GF(4294967291^64) x 64: 0.37 s against 0.29-0.32 s for the later one-round calls) */
        s0 = m >= 3 ? 1u : 0u;
        ns = m - s0;
        for (j = s0; j < m; j++) {
            sw += rw[j];
            st += rt[j];
            sww += rw[j] * rw[j];
            swt += rw[j] * rt[j];
            if (j == s0 || rw[j] < w_lo) {
                w_lo = rw[j];
                t_lo = rt[j];
            }
            if (rw[j] > w_hi) w_hi = rw[j];
        }
        a = 0.0;
        b = 0.0;
        if (ns >= 2 && w_hi > w_lo) {
            const double den = (double)ns * sww - sw * sw;
            if (den > 0.0) b = ((double)ns * swt - sw * st) / den;
            a = (st - b * sw) / (double)ns;
            if (a < 0.0) {                                   /* through the origin instead */
                a = 0.0;
                b = swt / sww;
            }
            if (b < 0.0) b = 0.0;                            /* a slope lost in the noise of the fixed part */
        }
        /* the noise of a call (8-11 % of a 30-70 ms call on a loaded machine, 1-4 % otherwise, and hiccups of 1-2 ms:
           GF(2^21) x 64 once took 3.5 ms for a 2.1 ms run, which doubled a slope from runs of 1-3 ms) and the upper
           bound of b it allows; any run's plain time per round is one too (a >= 0) */
        noise = 0.15 * t_lo + 1.5e-3;
        b_up = rt[0] / rw[0];
        for (j = 1; j < m; j++)
            if (rt[j] / rw[j] < b_up) b_up = rt[j] / rw[j];
        if (ns >= 2 && w_hi > w_lo && b + noise / (w_hi - w_lo) < b_up) b_up = b + noise / (w_hi - w_lo);
        trusted = ns >= 2 && b > 0.0 && b * (w_hi - w_lo) >= 0.5 * a && b * (w_hi - w_lo) >= 2.0 * noise;
        now = gfx_now();
        if (trace)
            fprintf(stderr, "[bench] GPU GF(%u^%u) %ux%u, %u chains, cap %u: %.2f ms, work %llu; fit a %.2f ms, b %.4g us, "
                            "bound %.4g us%s; %.0f of %.0f ms used\n",
                    p, k, n, n, count, cap, dt * 1e3, (unsigned long long)wk, a * 1e3, b * 1e6, b_up * 1e6,
                    trusted ? "" : " (not yet)", (now - t_begin) * 1e3, budget * 1e3);
        if (cap >= (1u << 24) || m >= BENCH_GPU_MAX_RUNS) break;
        /* the next cap: the run predicted from the shortest fitted run and the bound within 60 % of what is left */
        left = budget - (now - t_begin);
        if (ns >= 2) want = (w_lo + (0.6 * left - t_lo) / b_up) / (double)count;
        else want = 0.6 * left / (b_up * (double)count);
        if (want > 16.0 * (double)cap) want = 16.0 * (double)cap;
        if (want > (double)(1u << 24)) want = (double)(1u << 24);
        if (!(want >= 2.0 * (double)cap)) break;
        /* measuring longer than the batch itself will take is pointless (GF(2^21) x 64: 0.16 s for a 0.04 s batch):
           no run that would take the benchmark past the predicted batch. Only a fit that counts stops early: the rate
           is cached for the field, size and chain count, and a bound from a run or two would be far too low for a
           later, longer batch (a higher planet limit) */
        if (job_work > 0.0 && trusted &&
            (now - t_begin) + t_lo + b_up * (floor(want) * (double)count - w_lo) > a + job_work * b)
            break;
        cap = (uint32_t)want;
    }
    if (m >= 1) {
        if (trusted) {
            rate = 1.0 / b;                                  /* per-round throughput; a = the call's fixed cost */
            if (info) info->fixed_seconds = a;
        } else {
            /* the fit never counted: its bound (a lower bound of the rate), through the shortest fitted run */
            rate = 1.0 / b_up;
            if (info) {
                info->bound = true;
                info->fixed_seconds = m >= 2 && t_lo > b_up * w_lo ? t_lo - b_up * w_lo : 0.0;
            }
        }
        if (info) info->runs = m;
    }
out:
    free(irrs);
    free(digits);
    free(res);
    free(row);
    free(scratch);
    free(det);
    gf_free(&F);
    return rate;
}

batch_device batch_auto_device(const mgfe_batch_desc *d)
{
    return (d && gpu_is_loaded() && auto_prefers_gpu(d)) ? BATCH_GPU : BATCH_CPU;
}

double batch_benchmark_ex(uint32_t p, uint32_t k, uint32_t n, batch_device dev, double seconds, uint32_t chains,
                          double job_work, batch_bench_info *info)
{
    const double t0 = gfx_now();
    double rate = 0.0;
    if (info) memset(info, 0, sizeof *info);
    if (p < 2 || k < 1 || k > GF_MAX_K || n < 1 || n > MAT_MAX_N || !gfx_is_prime_u64(p)) return 0.0;
    if (!(seconds > 0.0)) seconds = 0.1;
    if (!(job_work > 0.0) || !isfinite(job_work)) job_work = 0.0;
    if (dev == BATCH_AUTO) dev = gpu_is_loaded() ? BATCH_GPU : BATCH_CPU;
    if (dev == BATCH_GPU) rate = bench_gpu(p, k, n, seconds, chains, job_work, info);
    else if (dev == BATCH_CPU) rate = bench_cpu(p, k, n, seconds, info ? &info->runs : NULL);
    if (info) info->seconds = gfx_now() - t0;
    return rate;
}

double batch_benchmark(uint32_t p, uint32_t k, uint32_t n, batch_device dev, double seconds)
{
    return batch_benchmark_ex(p, k, n, dev, seconds, 0u, 0.0, NULL);
}
