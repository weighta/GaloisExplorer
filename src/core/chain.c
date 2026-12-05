/* chain.c - the inverse-matrix chain (planets), termination, symmetric copies, roots, J/K (SPEC 3 and 5).
 * Part of the Multi-Galois Field Explorer (MGFE).
 *
 * A round is R = E o I: I = circulant inverse (first rows only, mat.c), E = the rule's entrywise map (0 stays 0).
 * Every rule's E maps 0 -> 0 and nonzero -> nonzero, so the round that produced a planet P inverted a 0
 * (PL_ZERO_INV) exactly when P itself has a 0 entry; the flag is set whenever that round is part of the chain
 * (every stored planet with a stored predecessor, and P0 of a loop whose closing round inverted a 0).
 * zero_events always equals the number of PL_ZERO_INV planets.
 *
 * Forward semantics (chain.h, SPEC 3.2), with count = planets stored:
 *   round r inverts P_{r-1}:  singular        -> CH_BLOCKED, P_{r-1} gets PL_DEAD, rounds = r - 1;
 *                             strict and the inverse has a 0 -> CH_BLOCKED_ZERO, rounds = r - 1 (no new planet);
 *                             P_r == P0       -> CH_LOOP, loop_len = rounds = r (P0 gets PL_ZERO_INV if this
 *                                                 closing round inverted a 0);
 *                             count == max    -> CH_CAPPED, rounds = count - 1 (P_r is discarded);
 *                             else P_r is stored.
 * The loop/block tests come before the cap test, so a loop of length exactly max_planets is reported as a loop
 * and a dead planet stored in the last slot as a block.  R is injective for all four rules (I and E are
 * bijections), so comparing with P0 is a complete loop test (SPEC 3.2 theorem).
 *
 * Fast path: GF(2^k) log-table fields with n = 4 and an inverting rule run the whole round in the log domain
 * (closed form c^-1 = c(t)^3 / sigma^4, see mat.c); everything else goes through circ_inverse_row.
 */
#include "chain.h"
#include "mat.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64) || defined(_M_ARM64)) && !defined(_M_ARM64EC)
#include <intrin.h>
#define CH_HAVE_UMULH 1
#else
#define CH_HAVE_UMULH 0
#endif

#define EL(base, i, w) ((base) + (size_t)(i) * (w))
#define INIT_PLANETS 4096u

/* ================================================================================================
 * names, init, free
 * ============================================================================================== */

const char *chain_rule_name(chain_rule r)
{
    switch (r) {
    case RULE_INV: return "inverse";
    case RULE_INV_STRICT: return "inverse-strict";
    case RULE_FROB: return "frobenius";
    case RULE_INV_FROB: return "inverse-frobenius";
    default: return "unknown";
    }
}

const char *chain_status_name(chain_status s)
{
    switch (s) {
    case CH_EMPTY: return "EMPTY";
    case CH_RUNNING: return "RUNNING";
    case CH_BLOCKED: return "BLOCKED";
    case CH_BLOCKED_ZERO: return "BLOCKED_ZERO";
    case CH_LOOP: return "LOOP";
    case CH_CAPPED: return "CAPPED";
    case CH_CANCELLED: return "CANCELLED";
    default: return "UNKNOWN";
    }
}

void chain_init(chain_t *C)
{
    if (C) memset(C, 0, sizeof *C);
}

void chain_free(chain_t *C)
{
    if (!C) return;
    free(C->rows);
    free(C->flags);
    memset(C, 0, sizeof *C);
}

/* ================================================================================================
 * small helpers
 * ============================================================================================== */

static double now_seconds(void)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static inline bool limbs_equal(const gf_limb *a, const gf_limb *b, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < len; i++)
        if (a[i] != b[i]) return false;
    return true;
}

static inline bool limbs_zero(const gf_limb *a, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < len; i++)
        if (a[i]) return false;
    return true;
}

/* does the row (n elements of w limbs) contain a 0 element? */
static bool row_has_zero(const gf_limb *row, uint32_t n, uint32_t w)
{
    uint32_t j;
    for (j = 0; j < n; j++)
        if (limbs_zero(EL(row, j, w), w)) return true;
    return false;
}

static uint32_t gcd_u32(uint32_t a, uint32_t b)
{
    while (b) {
        const uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static inline uint64_t umulh64(uint64_t a, uint64_t b)
{
#if CH_HAVE_UMULH
    return __umulh(a, b);
#else
    const uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    const uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    const uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
#endif
}

/* single-limb multiplication: log tables, or Barrett reduction for prime fields (the quotient estimate with
 * m = floor((2^64-1)/p) is short by at most 2 because a*b < p^2 < 2^64) */
typedef struct {
    const gf_field *F;
    int table;
    uint32_t p;
    uint64_t bm;
} e1ctx;

static void e1_setup(e1ctx *E, const gf_field *F)
{
    E->F = F;
    E->table = (F->kind == GF_TABLE);
    E->p = F->p;
    E->bm = UINT64_MAX / F->p;
}

static inline uint32_t e1_mul(const e1ctx *E, uint32_t a, uint32_t b)
{
    if (E->table) {
        if (a == 0 || b == 0) return 0;
        return E->F->exp_tab[E->F->log_tab[a] + E->F->log_tab[b]];
    }
    {
        const uint64_t x = (uint64_t)a * b;
        uint64_t r = x - umulh64(x, E->bm) * E->p;
        if (r >= E->p) r -= E->p;
        if (r >= E->p) r -= E->p;
        return (uint32_t)r;
    }
}

/* ================================================================================================
 * one forward round
 * ============================================================================================== */

enum { KR_BIN4 = 0, KR_W1 = 1, KR_GEN = 2 };

typedef struct {
    const gf_field *F;
    uint32_t n, w, rl;
    chain_rule rule;
    int kind;
    gf_limb *scratch;          /* CIRC_SCRATCH_LIMBS(n, w) */
    gf_limb *tmp;              /* one element */
    const uint32_t *ex, *lg;   /* KR_BIN4 */
    uint32_t m;                /* KR_BIN4: q - 1 */
} rctx;

/* single-limb fields: A = I(c) via circ_inverse_row, then nx = E(A) */
static bool round_w1(const rctx *X, const gf_limb *c, gf_limb *A, gf_limb *nx, bool *zero)
{
    const gf_field *F = X->F;
    uint32_t j;
    bool z = false;
    if (!circ_inverse_row(F, X->n, c, A, X->scratch)) return false;
    for (j = 0; j < X->n; j++) {
        uint32_t a = A[j];
        if (a == 0) {
            z = true;
            nx[j] = 0;
            continue;
        }
        switch (X->rule) {
        case RULE_FROB:
            gf_frobenius(F, &nx[j], &a);
            break;
        case RULE_INV_FROB:
            a = gf1_inv(F, a);
            gf_frobenius(F, &nx[j], &a);
            break;
        default:
            nx[j] = gf1_inv(F, a);
            break;
        }
    }
    *zero = z;
    return true;
}

/* multi-limb fields */
static bool round_gen(const rctx *X, const gf_limb *c, gf_limb *A, gf_limb *nx, bool *zero)
{
    const gf_field *F = X->F;
    const uint32_t w = X->w;
    uint32_t j;
    bool z = false;
    if (!circ_inverse_row(F, X->n, c, A, X->scratch)) return false;
    for (j = 0; j < X->n; j++) {
        const gf_limb *a = EL(A, j, w);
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

/* GF(2^k) log tables, n = 4, inverting rules: the whole round in the log domain.
 * With e = c0 + c2, o = c1 + c3, sigma = e + o: A = e^2, B = o^2, D = sigma^4 = det C(c), and the inverse row is
 * d = N / D with N = (c0 A + c2 B, c3 B + c1 A, c2 A + c0 B, c1 B + c3 A) (mat.c, n = 4 closed form).
 * The entrywise inverse of d_j = N_j / D is D / N_j, and d_j = 0 exactly when N_j = 0.
 * Index ranges: logs are < m = q-1 and the exp table holds 2m entries, so l + l' and lD + m - l fit.
 * The inverse row itself is not needed by chain_run and is not computed here. */
static bool round_bin4(const rctx *X, const gf_limb *c, gf_limb *A, gf_limb *nx, bool *zero)
{
    const uint32_t *ex = X->ex, *lg = X->lg, m = X->m;
    const uint32_t c0 = c[0], c1 = c[1], c2 = c[2], c3 = c[3];
    const uint32_t e = c0 ^ c2, o = c1 ^ c3, s = e ^ o;
    uint32_t l0, l1, l2, l3, lA, lB, lD, N0, N1, N2, N3;
    if (s == 0) return false;                                    /* det = sigma^4 = 0 */
    if ((c0 == 0) | (c1 == 0) | (c2 == 0) | (c3 == 0) | (e == 0) | (o == 0))
        return round_w1(X, c, A, nx, zero);                      /* a zero factor: rare, generic path */
    l0 = lg[c0];
    l1 = lg[c1];
    l2 = lg[c2];
    l3 = lg[c3];
    lA = lg[e] << 1;
    if (lA >= m) lA -= m;                                        /* log e^2 */
    lB = lg[o] << 1;
    if (lB >= m) lB -= m;                                        /* log o^2 */
    lD = lg[s] << 2;
    if (lD >= 2u * m) lD -= 2u * m;
    if (lD >= m) lD -= m;                                        /* log sigma^4 */
    N0 = ex[l0 + lA] ^ ex[l2 + lB];
    N1 = ex[l3 + lB] ^ ex[l1 + lA];
    N2 = ex[l2 + lA] ^ ex[l0 + lB];
    N3 = ex[l1 + lB] ^ ex[l3 + lA];
    if ((N0 == 0) | (N1 == 0) | (N2 == 0) | (N3 == 0)) {
        *zero = true;
        nx[0] = N0 ? ex[lD + m - lg[N0]] : 0;
        nx[1] = N1 ? ex[lD + m - lg[N1]] : 0;
        nx[2] = N2 ? ex[lD + m - lg[N2]] : 0;
        nx[3] = N3 ? ex[lD + m - lg[N3]] : 0;
    } else {
        *zero = false;
        nx[0] = ex[lD + m - lg[N0]];
        nx[1] = ex[lD + m - lg[N1]];
        nx[2] = ex[lD + m - lg[N2]];
        nx[3] = ex[lD + m - lg[N3]];
    }
    return true;
}

static inline bool do_round(const rctx *X, const gf_limb *c, gf_limb *A, gf_limb *nx, bool *zero)
{
    switch (X->kind) {
    case KR_BIN4: return round_bin4(X, c, A, nx, zero);
    case KR_W1: return round_w1(X, c, A, nx, zero);
    default: return round_gen(X, c, A, nx, zero);
    }
}

/* ================================================================================================
 * symmetric copies of the start (SPEC 3.5)
 *
 * G = { lambda * Frob^e * mult_a * rot^s }:  (g c)_j = lambda * Frob^e(c)_{a (j - s) mod n}
 * (Frobenius first, then position multiplier c_j -> c_{a j} (a = n-1: reflection), then rotation right by s, then
 * scaling; chain.h).  All images of P0 with lambda divided out (normalised: first nonzero entry = 1) go into an
 * open-addressing hash set keyed by a hash of the normalised vector.  Only Frobenius powers below the period of
 * P0 under Frobenius are used (e.g. a start with entries in GF(p) has period 1).  Slots keep the hash and the
 * group element; the vectors are recomputed from Frob^e(P0) when a hash matches, so every hit is verified
 * exactly.  Equal images are stored once, under the first (e, a, s) in the order e, a, s ascending.
 * ============================================================================================== */

#define SYM_EMPTY UINT32_MAX

typedef struct {
    uint64_t h;
    uint32_t key;              /* (e << 16) | (mult index << 8) | s */
    uint32_t pad;
} sym_slot;

typedef struct {
    bool active;
    const gf_field *F;
    uint32_t n, w, rl;
    e1ctx e1;
    uint32_t nfrob, nmult;
    uint32_t mult[MAT_MAX_N];
    gf_limb *frob;             /* nfrob rows: Frob^e(P0) */
    sym_slot *tab;
    uint32_t bits, mask;
    gf_limb *work;             /* NV (n*n elements) | t1 (row) | t2 (row) | t3 (2 elements) */
    gf_limb *nv, *t1, *t2, *t3;
    uint64_t *eh;              /* n*n element hashes of NV */
} symdet;

static inline uint64_t hmix(uint64_t h, uint64_t v)
{
    h ^= v;
    h *= 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

static inline uint64_t el_hash(const gf_limb *a, uint32_t w)
{
    uint64_t h;
    uint32_t t;
    if (w == 1) return a[0];
    h = 0xCBF29CE484222325ull;
    for (t = 0; t < w; t++) h = (h ^ a[t]) * 0x100000001B3ull;
    return h;
}

static inline uint32_t sym_slot_of(const symdet *S, uint64_t h)
{
    return (uint32_t)((h * 0xD6E8FEB86659FD93ull) >> (64u - S->bits));
}

static inline void s_mul(const symdet *S, gf_limb *r, const gf_limb *a, const gf_limb *b)
{
    if (S->w == 1) r[0] = e1_mul(&S->e1, a[0], b[0]);
    else gf_mul(S->F, r, a, b);
}

static inline void s_inv(const symdet *S, gf_limb *r, const gf_limb *a)
{
    if (S->w == 1) r[0] = gf1_inv(S->F, a[0]);
    else gf_inv(S->F, r, a);
}

static void sym_free(symdet *S)
{
    free(S->frob);
    free(S->tab);
    free(S->work);
    memset(S, 0, sizeof *S);
}

/* source positions of the image (e, a, s): image_j = W[src[j]], src[j] = a (j - s) mod n */
static void sym_src(uint32_t n, uint32_t a, uint32_t s, uint32_t *src)
{
    uint32_t j;
    for (j = 0; j < n; j++) src[j] = (a * ((j + n - s) % n)) % n;
}

/* normalised image of P0 for `key` into out; *rawinv = 1 / (first nonzero entry of the unnormalised image),
 * *j0 = its position.  P0 != 0 is guaranteed while the detector is active. */
static void sym_image(const symdet *S, uint32_t key, gf_limb *out, gf_limb *rawinv, uint32_t *j0)
{
    const uint32_t n = S->n, w = S->w;
    const uint32_t e = key >> 16, ai = (key >> 8) & 0xFFu, s = key & 0xFFu;
    const gf_limb *W = EL(S->frob, (size_t)e * n, w);
    uint32_t src[MAT_MAX_N], j, jz = 0;
    sym_src(n, S->mult[ai], s, src);
    while (jz < n && limbs_zero(EL(W, src[jz], w), w)) jz++;
    s_inv(S, rawinv, EL(W, src[jz], w));
    for (j = 0; j < n; j++) s_mul(S, EL(out, j, w), EL(W, src[j], w), rawinv);
    if (j0) *j0 = jz;
}

static int sym_init(symdet *S, const gf_field *F, uint32_t n, const gf_limb *p0)
{
    const uint32_t w = F->w, rl = n * w, k = F->k;
    uint32_t e, a, i, j, s, total, nslots;
    memset(S, 0, sizeof *S);
    S->F = F;
    S->n = n;
    S->w = w;
    S->rl = rl;
    if (w == 1) e1_setup(&S->e1, F);
    if (limbs_zero(p0, rl)) return GFX_OK;                /* the zero row: nothing to detect (and singular) */

    for (a = 1; a < (n > 1 ? n : 2u); a++)
        if (gcd_u32(a, n) == 1) S->mult[S->nmult++] = a;

    /* Frobenius orbit of P0: Frob^e(P0) for e < period (the period divides k) */
    S->frob = (gf_limb *)malloc((size_t)k * rl * sizeof(gf_limb));
    if (!S->frob) return GFX_ERR_NOMEM;
    memcpy(S->frob, p0, rl * sizeof(gf_limb));
    S->nfrob = 1;
    for (e = 1; e < k; e++) {
        gf_limb *cur = EL(S->frob, (size_t)e * n, w);
        const gf_limb *prev = EL(S->frob, (size_t)(e - 1u) * n, w);
        for (j = 0; j < n; j++) gf_frobenius(F, EL(cur, j, w), EL(prev, j, w));
        if (limbs_equal(cur, S->frob, rl)) break;
        S->nfrob++;
    }

    total = S->nfrob * S->nmult * n;
    S->bits = 4;
    while ((1u << S->bits) < 2u * total) S->bits++;
    nslots = 1u << S->bits;
    S->mask = nslots - 1u;
    S->tab = (sym_slot *)malloc((size_t)nslots * sizeof(sym_slot));
    S->work = (gf_limb *)malloc(((size_t)n * n * w + 2u * (size_t)rl + 2u * w) * sizeof(gf_limb) +
                                (size_t)n * n * sizeof(uint64_t) + sizeof(uint64_t));
    if (!S->tab || !S->work) return GFX_ERR_NOMEM;
    for (i = 0; i < nslots; i++) {
        S->tab[i].key = SYM_EMPTY;
        S->tab[i].h = 0;
        S->tab[i].pad = 0;
    }
    S->nv = S->work;
    S->t1 = S->nv + (size_t)n * n * w;
    S->t2 = S->t1 + rl;
    S->t3 = S->t2 + rl;
    {
        /* 8-byte aligned start for the element hashes */
        uintptr_t p = (uintptr_t)(S->t3 + 2u * w);
        p = (p + 7u) & ~(uintptr_t)7u;
        S->eh = (uint64_t *)p;
    }

    for (e = 0; e < S->nfrob; e++) {
        const gf_limb *W = EL(S->frob, (size_t)e * n, w);
        /* NV[i] = W / W_i for every nonzero W_i, with element hashes */
        for (i = 0; i < n; i++) {
            if (limbs_zero(EL(W, i, w), w)) continue;
            s_inv(S, S->t3, EL(W, i, w));
            for (j = 0; j < n; j++) {
                gf_limb *x = EL(S->nv, (size_t)i * n + j, w);
                s_mul(S, x, EL(W, j, w), S->t3);
                S->eh[i * n + j] = el_hash(x, w);
            }
        }
        for (a = 0; a < S->nmult; a++) {
            for (s = 0; s < n; s++) {
                uint32_t src[MAT_MAX_N], jz = 0, i0, slot;
                const uint32_t key = (e << 16) | (a << 8) | s;
                uint64_t h = 0x243F6A8885A308D3ull;
                bool dup = false;
                sym_src(n, S->mult[a], s, src);
                while (limbs_zero(EL(W, src[jz], w), w)) jz++;
                i0 = src[jz];
                for (j = 0; j < n; j++) h = hmix(h, S->eh[i0 * n + src[j]]);
                slot = sym_slot_of(S, h);
                while (S->tab[slot].key != SYM_EMPTY) {
                    if (S->tab[slot].h == h) {
                        /* same hash: an equal image is kept under its earlier (smaller) group element */
                        sym_image(S, S->tab[slot].key, S->t1, S->t3, NULL);
                        dup = true;
                        for (j = 0; j < n && dup; j++)
                            dup = limbs_equal(EL(S->t1, j, w), EL(S->nv, (size_t)i0 * n + src[j], w), w);
                        if (dup) break;
                    }
                    slot = (slot + 1u) & S->mask;
                }
                if (!dup) {
                    S->tab[slot].h = h;
                    S->tab[slot].key = key;
                }
            }
        }
    }
    S->active = true;
    return GFX_OK;
}

/* Is P a symmetric copy of P0?  On success *key is the group element and lambda (w limbs) the scaling. */
static bool sym_check(symdet *S, const gf_limb *P, uint32_t *key, gf_limb *lambda)
{
    const uint32_t n = S->n, w = S->w;
    uint32_t j, jz = 0, slot;
    uint64_t h = 0x243F6A8885A308D3ull;
    if (!S->active) return false;
    while (jz < n && limbs_zero(EL(P, jz, w), w)) jz++;
    if (jz == n) return false;
    s_inv(S, S->t3, EL(P, jz, w));
    for (j = 0; j < n; j++) {
        gf_limb *x = EL(S->t1, j, w);
        s_mul(S, x, EL(P, j, w), S->t3);
        h = hmix(h, el_hash(x, w));
    }
    slot = sym_slot_of(S, h);
    while (S->tab[slot].key != SYM_EMPTY) {
        if (S->tab[slot].h == h) {
            uint32_t j0 = 0;
            gf_limb *rawinv = S->t3 + w;
            sym_image(S, S->tab[slot].key, S->t2, rawinv, &j0);
            if (limbs_equal(S->t1, S->t2, S->rl)) {
                /* P = lambda * image: lambda = P_j0 / image_j0 */
                s_mul(S, lambda, EL(P, j0, w), rawinv);
                *key = S->tab[slot].key;
                return true;
            }
        }
        slot = (slot + 1u) & S->mask;
    }
    return false;
}

/* ================================================================================================
 * chain_run
 * ============================================================================================== */

static int grow_storage(chain_t *C, uint32_t want, uint32_t rl)
{
    gf_limb *r;
    uint8_t *f;
    if (want <= C->capacity) return GFX_OK;
    r = (gf_limb *)realloc(C->rows, (size_t)want * rl * sizeof(gf_limb));
    if (!r) return GFX_ERR_NOMEM;
    C->rows = r;
    f = (uint8_t *)realloc(C->flags, want);
    if (!f) return GFX_ERR_NOMEM;
    C->flags = f;
    C->capacity = want;
    return GFX_OK;
}

int chain_run(chain_t *C, const gf_field *F, uint32_t n, const gf_limb *start_row, chain_rule rule,
              uint32_t max_planets, bool detect_symmetry, volatile const int *cancel, volatile uint32_t *progress)
{
    const double t0 = now_seconds();
    rctx X;
    symdet S;
    gf_limb *work = NULL, *A, *nx, *p0, *lam;
    uint32_t w, rl, count, zero_events = 0, cap;
    chain_status status = CH_RUNNING;
    int rc = GFX_OK;

    if (!C) return GFX_ERR_ARG;
    /* C is output only: its previous contents are not read (callers may pass an uninitialised struct; storage
     * of an earlier run must be released with chain_free first, or it leaks) */
    memset(C, 0, sizeof *C);
    if (!F || !start_row || F->w == 0 || n == 0 || n > MAT_MAX_N || (uint32_t)rule > (uint32_t)RULE_INV_FROB ||
        max_planets == 0)
        return GFX_ERR_ARG;

    w = F->w;
    rl = n * w;
    memset(&S, 0, sizeof S);
    memset(&X, 0, sizeof X);

    /* work: A | nx | p0 | lambda | tmp | scratch */
    work = (gf_limb *)malloc((3u * (size_t)rl + 2u * w + CIRC_SCRATCH_LIMBS(n, w)) * sizeof(gf_limb));
    /* first allocation: about 256 KB of rows (16 .. INIT_PLANETS planets), then doubling up to max_planets */
    cap = (uint32_t)((256u * 1024u) / ((size_t)rl * sizeof(gf_limb)));
    if (cap < 16u) cap = 16u;
    if (cap > INIT_PLANETS) cap = INIT_PLANETS;
    if (cap > max_planets) cap = max_planets;
    C->rows = (gf_limb *)malloc((size_t)cap * rl * sizeof(gf_limb));
    C->flags = (uint8_t *)malloc(cap);
    if (!work || !C->rows || !C->flags) {
        free(work);
        chain_free(C);
        return GFX_ERR_NOMEM;
    }
    A = work;
    nx = A + rl;
    p0 = nx + rl;
    lam = p0 + rl;
    X.tmp = lam + w;
    X.scratch = X.tmp + w;

    C->F = F;
    C->n = n;
    C->rule = rule;
    C->capacity = cap;
    C->status = CH_RUNNING;
    memcpy(p0, start_row, rl * sizeof(gf_limb));
    memcpy(C->rows, start_row, rl * sizeof(gf_limb));
    C->flags[0] = PL_START;
    count = 1;
    C->count = 1;

    X.F = F;
    X.n = n;
    X.w = w;
    X.rl = rl;
    X.rule = rule;
    if (w > 1) {
        X.kind = KR_GEN;
    } else if (F->kind == GF_TABLE && F->p == 2 && n == 4 && (rule == RULE_INV || rule == RULE_INV_STRICT)) {
        X.kind = KR_BIN4;
        X.ex = F->exp_tab;
        X.lg = F->log_tab;
        X.m = (uint32_t)F->q - 1u;
    } else {
        X.kind = KR_W1;
    }

    if (detect_symmetry) {
        rc = sym_init(&S, F, n, start_row);
        if (rc != GFX_OK) {
            sym_free(&S);
            free(work);
            chain_free(C);
            return rc;
        }
    }

    for (;;) {
        const gf_limb *cur = EL(C->rows, (size_t)(count - 1u) * n, w);
        bool zero = false;
        uint8_t fl;
        uint32_t key;

        if (cancel && *cancel) {
            status = CH_CANCELLED;
            rc = GFX_ERR_CANCELLED;
            break;
        }
        if (!do_round(&X, cur, A, nx, &zero)) {
            C->flags[count - 1u] |= PL_DEAD;              /* P_{count-1} is singular: the dead planet */
            status = CH_BLOCKED;
            break;
        }
        if (zero && rule == RULE_INV_STRICT) {
            status = CH_BLOCKED_ZERO;                       /* round `count` would invert a 0 */
            break;
        }
        if (nx[0] == p0[0] && limbs_equal(nx, p0, rl)) {
            if (zero) {
                C->flags[0] |= PL_ZERO_INV;                  /* the closing round produced P_L = P_0 */
                zero_events++;
            }
            status = CH_LOOP;
            break;
        }
        if (count >= max_planets) {
            status = CH_CAPPED;
            break;
        }
        if (count == C->capacity) {
            uint32_t want = C->capacity > (UINT32_MAX >> 1) ? UINT32_MAX : 2u * C->capacity;
            if (want > max_planets) want = max_planets;
            rc = grow_storage(C, want, rl);
            if (rc != GFX_OK) {
                status = CH_CANCELLED;                       /* out of memory: keep what we have */
                break;
            }
        }
        memcpy(EL(C->rows, (size_t)count * n, w), nx, rl * sizeof(gf_limb));
        fl = zero ? PL_ZERO_INV : 0u;
        zero_events += zero ? 1u : 0u;
        if (S.active && sym_check(&S, nx, &key, lam)) {
            fl |= PL_SYMCOPY;
            if (!C->sym.found) {
                C->sym.found = true;
                C->sym.round = count;
                C->sym.frob = key >> 16;
                C->sym.mult = S.mult[(key >> 8) & 0xFFu];
                C->sym.rot = key & 0xFFu;
                memset(C->sym.lambda, 0, sizeof C->sym.lambda);
                memcpy(C->sym.lambda, lam, w * sizeof(gf_limb));
            }
        }
        C->flags[count] = fl;
        count++;
        if (progress && (count & 1023u) == 0) *progress = count;
    }

    C->count = count;
    C->status = status;
    C->zero_events = zero_events;
    switch (status) {
    case CH_LOOP:
        C->loop_len = count;
        C->rounds = count;
        break;
    default:
        C->loop_len = 0;
        C->rounds = count - 1u;
        break;
    }
    if (progress) *progress = count;
    sym_free(&S);
    free(work);
    C->seconds = now_seconds() - t0;
    if (C->seconds < 0) C->seconds = 0;
    return rc;
}

/* ================================================================================================
 * backward walk (SPEC 3.3): R^-1 = I o E (both involutions for the inverting rules)
 * ============================================================================================== */

int chain_extend_backward(chain_t *C, uint32_t max_back, volatile const int *cancel)
{
    const gf_field *F;
    uint32_t n, w, rl, nb = 0, bcap = 0, i, j;
    gf_limb *work = NULL, *cur, *ent, *prev, *p0, *scratch, *B = NULL;
    bool root = false, strict;
    int rc = GFX_OK;

    if (!C || !C->F || !C->rows || !C->flags || C->count == 0 || C->start_index >= C->count) return GFX_ERR_ARG;
    if (C->rule != RULE_INV && C->rule != RULE_INV_STRICT) return GFX_ERR_UNSUPPORTED;
    if (C->status != CH_BLOCKED && C->status != CH_CAPPED) return GFX_ERR_UNSUPPORTED;   /* loops have no root */
    if (C->back_root_found) return GFX_OK;

    F = C->F;
    n = C->n;
    w = F->w;
    rl = n * w;
    strict = (C->rule == RULE_INV_STRICT);
    work = (gf_limb *)malloc((4u * (size_t)rl + CIRC_SCRATCH_LIMBS(n, w)) * sizeof(gf_limb));
    if (!work) return GFX_ERR_NOMEM;
    cur = work;
    ent = cur + rl;
    prev = ent + rl;
    p0 = prev + rl;
    scratch = p0 + rl;
    memcpy(cur, C->rows, rl * sizeof(gf_limb));                          /* the earliest stored planet */
    memcpy(p0, chain_row(C, C->start_index), rl * sizeof(gf_limb));

    for (;;) {
        if (cancel && *cancel) {
            rc = GFX_ERR_CANCELLED;
            break;
        }
        /* predecessor of cur: I(E(cur)); none when E(cur) is singular (cur is the root).
         * Strict rule: the round into cur had inverse E(cur), so cur needs a 0-free row to have a predecessor. */
        if (strict && row_has_zero(cur, n, w)) {
            root = true;
            break;
        }
        for (j = 0; j < n; j++) {
            if (w == 1) ent[j] = gf1_inv(F, cur[j]);
            else gf_inv(F, EL(ent, j, w), EL(cur, j, w));                /* 0 -> 0 */
        }
        if (!circ_inverse_row(F, n, ent, prev, scratch)) {
            root = true;
            break;
        }
        if (nb >= max_back) break;
        if (limbs_equal(prev, p0, rl)) break;                            /* walked around a loop: no root */
        if (nb == bcap) {
            uint32_t want = bcap ? (bcap > (UINT32_MAX >> 1) ? UINT32_MAX : 2u * bcap) : 1024u;
            gf_limb *nbuf;
            if (want > max_back) want = max_back;
            nbuf = (gf_limb *)realloc(B, (size_t)want * rl * sizeof(gf_limb));
            if (!nbuf) {
                rc = GFX_ERR_NOMEM;
                break;
            }
            B = nbuf;
            bcap = want;
        }
        memcpy(EL(B, (size_t)nb * n, w), prev, rl * sizeof(gf_limb));      /* B[0] is the nearest to planet 0 */
        nb++;
        memcpy(cur, prev, rl * sizeof(gf_limb));
    }

    if (nb > 0 || root) {
        const uint32_t total = C->count + nb;
        gf_limb *rows = C->rows;
        uint8_t *flags = C->flags;
        if (nb > 0) {
            if (total < C->count) {                                       /* uint32 overflow */
                free(B);
                free(work);
                return GFX_ERR_RANGE;
            }
            rows = (gf_limb *)malloc((size_t)total * rl * sizeof(gf_limb));
            flags = (uint8_t *)malloc(total);
            if (!rows || !flags) {
                free(rows);
                free(flags);
                free(B);
                free(work);
                return GFX_ERR_NOMEM;
            }
            for (i = 0; i < nb; i++) {
                /* new planet i (0 = earliest) is B[nb-1-i]; it has a stored predecessor iff i > 0 */
                const gf_limb *src = EL(B, (size_t)(nb - 1u - i) * n, w);
                memcpy(EL(rows, (size_t)i * n, w), src, rl * sizeof(gf_limb));
                flags[i] = PL_BACKWARD;
                if (i > 0 && row_has_zero(src, n, w)) flags[i] |= PL_ZERO_INV;
            }
            memcpy(EL(rows, (size_t)nb * n, w), C->rows, (size_t)C->count * rl * sizeof(gf_limb));
            memcpy(flags + nb, C->flags, C->count);
            /* the old first planet now has a stored predecessor */
            if (row_has_zero(EL(rows, (size_t)nb * n, w), n, w)) flags[nb] |= PL_ZERO_INV;
            free(C->rows);
            free(C->flags);
            C->rows = rows;
            C->flags = flags;
            C->count = total;
            C->capacity = total;
            C->start_index += nb;
            C->back_rounds += nb;
        }
        if (root) {
            C->flags[0] |= PL_ROOT;
            C->back_root_found = true;
        }
        C->zero_events = 0;
        for (i = 0; i < C->count; i++)
            if (C->flags[i] & PL_ZERO_INV) C->zero_events++;
    }
    free(B);
    free(work);
    return rc;
}

/* ================================================================================================
 * inspector helpers
 * ============================================================================================== */

bool chain_planet_inverse(const chain_t *C, uint32_t i, gf_limb *inv_row)
{
    gf_limb sbuf[2048];
    gf_limb *scratch;
    size_t need;
    bool ok;
    if (!C || !C->F || !C->rows || !inv_row || i >= C->count) return false;
    need = CIRC_SCRATCH_LIMBS(C->n, C->F->w);
    scratch = need <= 2048u ? sbuf : (gf_limb *)malloc(need * sizeof(gf_limb));
    if (!scratch) {
        memset(inv_row, 0, (size_t)C->n * C->F->w * sizeof(gf_limb));
        return false;
    }
    ok = circ_inverse_row(C->F, C->n, chain_row(C, i), inv_row, scratch);
    if (!ok) memset(inv_row, 0, (size_t)C->n * C->F->w * sizeof(gf_limb));
    if (scratch != sbuf) free(scratch);
    return ok;
}

/* General test b = g * a (SPEC 3.5), first match in the order Frobenius power, multiplier, rotation. */
bool chain_sym_relation(const gf_field *F, uint32_t n, const gf_limb *a, const gf_limb *b, chain_symcopy *out)
{
    chain_symcopy r;
    gf_limb *buf, *W, *img;
    gf_limb lam[GF_MAX_K], t[GF_MAX_K], inv[GF_MAX_K];
    uint32_t w, rl, e, ma, s, j, jb = 0, k;
    bool found = false;

    memset(&r, 0, sizeof r);
    r.mult = 1;
    if (out) *out = r;
    if (!F || !a || !b || n == 0 || n > MAT_MAX_N || F->w == 0) return false;
    w = F->w;
    rl = n * w;
    while (jb < n && limbs_zero(EL(b, jb, w), w)) jb++;
    if (limbs_zero(a, rl)) {
        if (jb < n) return false;
        r.found = true;                                   /* 0 = g * 0 for every g: the identity */
        gf_set_one(F, r.lambda);
        if (out) *out = r;
        return true;
    }
    if (jb == n) return false;                            /* b = 0 but a != 0 */
    buf = (gf_limb *)malloc(2u * (size_t)rl * sizeof(gf_limb));
    if (!buf) return false;
    W = buf;
    img = buf + rl;
    memcpy(W, a, rl * sizeof(gf_limb));
    k = F->k;
    for (e = 0; e < k && !found; e++) {
        if (e > 0) {
            for (j = 0; j < n; j++) gf_frobenius(F, EL(W, j, w), EL(W, j, w));
            if (limbs_equal(W, a, rl)) break;             /* the Frobenius orbit of a closed */
        }
        for (ma = 1; ma < (n > 1 ? n : 2u) && !found; ma++) {
            if (gcd_u32(ma, n) != 1) continue;
            for (s = 0; s < n && !found; s++) {
                uint32_t src[MAT_MAX_N], jz = 0;
                bool ok = true;
                sym_src(n, ma, s, src);
                for (j = 0; j < n; j++) memcpy(EL(img, j, w), EL(W, src[j], w), w * sizeof(gf_limb));
                while (jz < n && limbs_zero(EL(img, jz, w), w)) jz++;
                if (jz != jb) continue;
                gf_inv(F, inv, EL(img, jb, w));
                gf_mul(F, lam, EL(b, jb, w), inv);        /* lambda = b_jb / img_jb */
                for (j = 0; j < n && ok; j++) {
                    gf_mul(F, t, lam, EL(img, j, w));
                    ok = limbs_equal(t, EL(b, j, w), w);
                }
                if (ok) {
                    found = true;
                    r.found = true;
                    r.frob = e;
                    r.mult = ma;
                    r.rot = s;
                    memcpy(r.lambda, lam, w * sizeof(gf_limb));
                }
            }
        }
    }
    free(buf);
    if (out) *out = r;
    return found;
}

/* ================================================================================================
 * J, K (SPEC 5.1): p = c0 + c2, q = c1 + c3, u = c0 c2 / p^2, v = c1 c3 / q^2, R = (p/q)^2,
 * J = u + v, K = (R + 1/R) u^2 + u + J^2 / R   (characteristic 2, n = 4)
 * ============================================================================================== */

bool jk_compute(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *J, gf_limb *K, gf_limb *R, gf_limb *u)
{
    gf_limb p[GF_MAX_K], q[GF_MAX_K], uu[GF_MAX_K], v[GF_MAX_K], RR[GF_MAX_K], Ri[GF_MAX_K], JJ[GF_MAX_K],
        KK[GF_MAX_K], t1[GF_MAX_K], t2[GF_MAX_K];
    uint32_t w;
    const gf_limb *c0, *c1, *c2, *c3;
    if (!F || !row || F->p != 2 || n != 4) return false;
    w = F->w;
    c0 = row;
    c1 = row + w;
    c2 = row + 2u * w;
    c3 = row + 3u * w;
    gf_add(F, p, c0, c2);
    gf_add(F, q, c1, c3);
    if (gf_is_zero(F, p) || gf_is_zero(F, q)) return false;
    gf_mul(F, t1, c0, c2);                     /* u = c0 c2 / p^2 */
    gf_sqr(F, t2, p);
    gf_inv(F, t2, t2);
    gf_mul(F, uu, t1, t2);
    gf_mul(F, t1, c1, c3);                     /* v = c1 c3 / q^2 */
    gf_sqr(F, t2, q);
    gf_inv(F, t2, t2);
    gf_mul(F, v, t1, t2);
    gf_inv(F, t1, q);                          /* R = (p / q)^2 */
    gf_mul(F, t1, p, t1);
    gf_sqr(F, RR, t1);
    gf_add(F, JJ, uu, v);                      /* J = u + v */
    gf_inv(F, Ri, RR);                         /* K = (R + 1/R) u^2 + u + J^2 / R */
    gf_add(F, t1, RR, Ri);
    gf_sqr(F, t2, uu);
    gf_mul(F, t1, t1, t2);
    gf_add(F, t1, t1, uu);
    gf_sqr(F, t2, JJ);
    gf_mul(F, t2, t2, Ri);
    gf_add(F, KK, t1, t2);
    if (J) memcpy(J, JJ, w * sizeof(gf_limb));
    if (K) memcpy(K, KK, w * sizeof(gf_limb));
    if (R) memcpy(R, RR, w * sizeof(gf_limb));
    if (u) memcpy(u, uu, w * sizeof(gf_limb));
    return true;
}
