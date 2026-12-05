/* insight.c - suggestions and analysis for one solar system (the "decode assistant"). SPEC 3.5, 4.2, 5, 6, 7.4.
 * Part of the Multi-Galois Field Explorer (MGFE).
 *
 * Every insight is one or two plain-ASCII sentences (at most 300 characters, enforced by insights_add) with
 * concrete numbers and the status of the fact: computed exactly here, proven (SPEC), verified on this chain, or
 * observed in the research. Planet numbers in the texts count rounds from the start P_0 (negative before it);
 * insight.planet is the chain index (start_index + round) to fly to. Levels:
 *   INS_STRIKING  proven structure of this chain (a symmetric copy of the start, the DET block structure) or a
 *                 statistically significant word excess (Poisson p < 0.001 and shuffle z > 3);
 *   INS_NOTABLE   unusual facts (a ring, a confined start, a rare word, a result that contradicts the research);
 *   INS_INFO      everything else.
 * Word hits are always set against the expected accidental count (SPEC 7.4), never presented as a message.
 *
 * DET blocks (insight_det_blocks, SPEC 4.2). For a ring of length L with determinants d_j (all nonzero: every planet
 * of a ring was inverted), let S = { s mod L : d_{j+s} = mu_s d_j for all j, for some constant mu_s }. S is a
 * subgroup of Z/L (mu_{s+t} = mu_s mu_t), so its least positive element b divides L and every shift with a constant
 * ratio is a multiple of b. The search therefore tries only the divisors b < L of L in increasing order
 * (mu = d_b / d_0, then d_{(j+b) mod L} = mu d_j is checked for every j; a wrong b usually fails at once).
 * Then d_{j+tb} = mu^t d_j, and b | L gives mu^(L/b) = 1. The DET stream repeats with period b * ord(mu)
 * (ord(mu) divides L/b and is found by repeated multiplication); no shorter period exists because a period is
 * itself a shift with ratio 1, hence a multiple of b.
 *
 * Symmetric copies (SPEC 3.5). R g = phi(g) R for every g of the group G (phi inverts the rotation part; for the
 * inverting rules it keeps lambda), so P_k = g P_0 gives P_{k+j} = phi^j(g) P_j for every j: the rounds at which
 * the chain meets G P_0 are closed under addition, a subgroup of Z/L for a ring. Hence the ring length is a multiple
 * of the first such round k, and a blocked chain never contains a symmetric copy. Without a Frobenius part,
 * det(g c) = lambda^n (-1)^(s(n-1)) det(c) (a rotation by s is a cyclic permutation of the columns; multipliers and
 * the reflection permute rows and columns alike), which is the DET ratio mu for the inverting rules.
 *
 * Singular planets. C(c) is singular iff c(t) = sum c_j t^j shares a root with t^n - 1. In characteristic p with
 * n = p^a m, gcd(m, p) = 1: t^n - 1 = (t^m - 1)^(p^a), so C(c) is invertible iff the m x m circulant of the folded
 * row f_r = sum_{j = r mod m} c_j is (SPEC 6, 6x6). For m = 1 (n a power of p) every n-th root of unity is 1 and
 * det C(c) = (c_0 + ... + c_{n-1})^n (4x4 in characteristic 2: sigma^4, SPEC 4.2).
 *
 * Thread safety: no global state; any number of solar systems can be analysed concurrently.
 */
#include "insight.h"
#include "mat.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INSIGHT_MAX_CHARS 500u      /* longest insight text in bytes (the buffer holds 512; 300 cut the MICRO verdict) */
#define SCAN_POLY_BUDGET 20000u     /* multi-limb fields: invariants checked on at most this many planets */
#define TOP_WORDS 5u                /* notable words reported */
#define EL(base, i, w) ((base) + (size_t)(i) * (w))

/* ================================================================================================
 * the list
 * ============================================================================================== */

/* cut to INSIGHT_MAX_CHARS bytes: back up to a UTF-8 boundary and preferably a space, then "..." */
static void clip_text(char *s)
{
    size_t cut, sp;
    if (strlen(s) <= INSIGHT_MAX_CHARS) return;
    cut = INSIGHT_MAX_CHARS - 3u;
    while (cut > 0 && ((unsigned char)s[cut] & 0xC0u) == 0x80u) cut--;
    sp = cut;
    while (sp > INSIGHT_MAX_CHARS / 2u && s[sp] != ' ') sp--;
    if (s[sp] == ' ') cut = sp;
    memcpy(s + cut, "...", 4);
}

void insights_add(insights *I, insight_level lv, insight_kind kd, uint32_t planet, const char *fmt, ...)
{
    insight *x;
    va_list ap;
    if (!I || !fmt) return;
    if (I->n == I->cap) {
        const size_t nc = I->cap ? 2u * I->cap : 16u;
        insight *nv;
        if (nc > SIZE_MAX / sizeof(insight)) return;
        nv = (insight *)realloc(I->v, nc * sizeof *nv);
        if (!nv) return;                       /* out of memory: this insight is dropped */
        I->v = nv;
        I->cap = nc;
    }
    x = &I->v[I->n];
    memset(x, 0, sizeof *x);
    x->level = lv;
    x->kind = kd;
    x->planet = planet;
    va_start(ap, fmt);
    vsnprintf(x->text, sizeof x->text, fmt, ap);
    va_end(ap);
    x->text[sizeof x->text - 1u] = '\0';
    clip_text(x->text);
    I->n++;
}

void insights_free(insights *I)
{
    if (!I) return;
    free(I->v);
    I->v = NULL;
    I->n = I->cap = 0;
}

/* ================================================================================================
 * formatting helpers
 * ============================================================================================== */

/* 1380 -> "1,380" */
static const char *fmt_u64(uint64_t v, char *buf, size_t cap)
{
    char t[32];
    int len, i, lead;
    size_t o = 0;
    if (cap == 0) return buf;
    len = snprintf(t, sizeof t, "%llu", (unsigned long long)v);
    if (len <= 0) {
        buf[0] = '\0';
        return buf;
    }
    lead = len % 3 ? len % 3 : 3;
    for (i = 0; i < len && o + 2 < cap; i++) {
        if (i > 0 && (i - lead) % 3 == 0) buf[o++] = ',';
        buf[o++] = t[i];
    }
    buf[o] = '\0';
    return buf;
}

/* a non-negative count with separators: 1180.46 -> "1,180.5", 2.913 -> "2.91", 0.0004 -> "0.0004", 3.0 -> "3" */
static const char *fmt_real(double v, char *buf, size_t cap)
{
    char ip[32];
    double r;
    if (!(v >= 0.0) || v > 1e18) {
        snprintf(buf, cap, "%.3g", v);
        return buf;
    }
    if (v == floor(v) && v < 1e15) return fmt_u64((uint64_t)v, buf, cap);
    if (v < 0.01) {
        snprintf(buf, cap, "%.1g", v);
        return buf;
    }
    if (v < 10.0) {
        snprintf(buf, cap, "%.2f", v);
        return buf;
    }
    r = floor(v * 10.0 + 0.5) / 10.0;
    fmt_u64((uint64_t)r, ip, sizeof ip);
    snprintf(buf, cap, "%s.%d", ip, (int)((r - floor(r)) * 10.0 + 0.5) % 10);
    return buf;
}

/* field element, compact: the decimal canonical integer when it fits (also for p = 2: insight prose is always
 * decimal, whatever number format the panels use), else the base-p digits shortened to "[d0,d1,d2,...,d(k-1)]_p"
 * (constant term first) */
static const char *el_text(const gf_field *F, const gf_limb *a, char *buf, size_t cap)
{
    uint64_t v;
    if (gf_to_u64(F, a, &v)) {
        snprintf(buf, cap, "%llu", (unsigned long long)v);
        return buf;
    }
    {
        uint32_t d[GF_MAX_K];
        gf_to_digits(F, a, d);
        snprintf(buf, cap, "[%u,%u,%u,...,%u]_%u", d[0], d[1], d[2], d[F->k - 1u], F->p);
    }
    return buf;
}

static const char *plural(uint64_t v) { return v == 1 ? "" : "s"; }

/* "planet 46" relative to P0 (negative before the start) */
static long long rel(const chain_t *C, uint32_t idx) { return (long long)idx - (long long)C->start_index; }

/* short stream names used in the texts */
static const char *const SNAME[XS_COUNT] = {"Row", "Macro (DET)", "Micro"};

/* ================================================================================================
 * DET blocks (SPEC 4.2)
 * ============================================================================================== */

/* d_{(j+b) mod L} == mu d_j for all j? */
static bool det_shift_ok(const gf_field *F, uint32_t L, const gf_limb *dets, uint32_t b, const gf_limb *mu)
{
    const uint32_t w = F->w;
    gf_limb t[GF_MAX_K];
    uint32_t j;
    if (F->kind != GF_POLY) {
        const uint32_t m = mu[0];
        for (j = 0; j < L; j++) {
            uint32_t jb = j + b;
            if (jb >= L) jb -= L;
            if (gf1_mul(F, m, dets[j]) != dets[jb]) return false;
        }
        return true;
    }
    for (j = 0; j < L; j++) {
        uint32_t jb = j + b;
        if (jb >= L) jb -= L;
        gf_mul(F, t, mu, EL(dets, j, w));
        if (!gf_equal(F, t, EL(dets, jb, w))) return false;
    }
    return true;
}

/* try block length b (b | L): sets mu and the period on success */
static bool det_try(const gf_field *F, uint32_t L, const gf_limb *dets, const gf_limb *inv0, uint32_t b, gf_limb *mu,
                    uint64_t *period)
{
    gf_limb x[GF_MAX_K];
    uint32_t ord = 1;
    gf_mul(F, mu, EL(dets, b, F->w), inv0);                 /* mu = d_b / d_0 */
    if (!det_shift_ok(F, L, dets, b, mu)) return false;
    /* ord(mu) by repeated multiplication; mu^(L/b) = 1 bounds the loop */
    gf_copy(F, x, mu);
    while (!gf_is_one(F, x)) {
        if (++ord > L / b) return false;                     /* impossible for a consistent cyclic stream */
        gf_mul(F, x, x, mu);
    }
    *period = (uint64_t)b * ord;
    return true;
}

/* least b | L, b < L, with a constant ratio (see the file comment); dets: L nonzero elements */
static bool det_blocks_scan(const gf_field *F, uint32_t L, const gf_limb *dets, uint32_t *b_out, gf_limb *mu_out,
                            uint64_t *period_out)
{
    gf_limb inv0[GF_MAX_K], mu[GF_MAX_K];
    uint64_t period = 0;
    uint32_t d, r;
    if (L < 2 || !gf_inv(F, inv0, dets)) return false;
    /* divisors in increasing order: d = 1, 2, ... while d^2 <= L, then L / r for r from the last such d down to 2 */
    for (d = 1; (uint64_t)d * d <= L; d++) {
        if (L % d) continue;
        if (d < L && det_try(F, L, dets, inv0, d, mu, &period)) {
            *b_out = d;
            gf_copy(F, mu_out, mu);
            *period_out = period;
            return true;
        }
    }
    for (r = d; r-- > 2;) {
        uint32_t b;
        if (L % r) continue;
        b = L / r;
        if (b <= r) continue;                                  /* b = r = sqrt(L) was tried above */
        if (det_try(F, L, dets, inv0, b, mu, &period)) {
            *b_out = b;
            gf_copy(F, mu_out, mu);
            *period_out = period;
            return true;
        }
    }
    return false;
}

static bool is_ring(const chain_t *C)
{
    return C && C->F && C->rows && C->status == CH_LOOP && C->loop_len >= 1 && C->n >= 1 && C->n <= MAT_MAX_N &&
           (uint64_t)C->start_index + C->loop_len <= C->count;
}

/* determinants of the ring planets P_0 .. P_{L-1} (malloc'ed); NULL if one is singular or memory runs out */
static gf_limb *ring_dets(const chain_t *C, uint32_t L)
{
    const gf_field *F = C->F;
    const uint32_t w = F->w;
    gf_limb *dets = (gf_limb *)malloc((size_t)L * w * sizeof(gf_limb));
    gf_limb *scr = (gf_limb *)malloc(CIRC_SCRATCH_LIMBS(C->n, w) * sizeof(gf_limb));
    uint32_t j;
    if (!dets || !scr) {
        free(dets);
        free(scr);
        return NULL;
    }
    for (j = 0; j < L; j++) {
        if (!circ_det(F, C->n, chain_row(C, C->start_index + j), EL(dets, j, w), scr)) {
            free(dets);
            free(scr);
            return NULL;
        }
    }
    free(scr);
    return dets;
}

bool insight_det_blocks(const chain_t *C, uint32_t *block_len, gf_limb *mu, uint64_t *period)
{
    gf_limb m[GF_MAX_K];
    gf_limb *dets;
    uint32_t b = 0;
    uint64_t per = 0;
    bool ok;
    if (block_len) *block_len = 0;
    if (period) *period = 0;
    if (mu && C && C->F && C->F->w >= 1 && C->F->w <= GF_MAX_K) memset(mu, 0, (size_t)C->F->w * sizeof(gf_limb));
    if (!is_ring(C) || C->loop_len < 2) return false;
    dets = ring_dets(C, C->loop_len);
    if (!dets) return false;
    ok = det_blocks_scan(C->F, C->loop_len, dets, &b, m, &per);
    free(dets);
    if (!ok) return false;
    if (block_len) *block_len = b;
    if (mu) memcpy(mu, m, (size_t)C->F->w * sizeof(gf_limb));
    if (period) *period = per;
    return true;
}

/* ================================================================================================
 * insight_solar: shared state
 * ============================================================================================== */

typedef struct {
    const chain_t *C;
    const gf_field *F;
    uint32_t n, w, s;                  /* s = chain index of P0 */
    bool det_found;
    uint32_t det_b;
    uint64_t det_period;
    gf_limb det_mu[GF_MAX_K];
    uint32_t notable[XS_COUNT];        /* notable words per stream */
    uint32_t notable_planet[XS_COUNT]; /* chain index of the rarest notable word per stream */
} ictx;

/* ---------------------------------------------------------------- the chain itself ------------------------- */

/* the simplest true reason why the circulant with first row `row` is singular (see the file comment) */
static void singular_reason(const gf_field *F, uint32_t n, const gf_limb *row, char *buf, size_t cap)
{
    const uint32_t w = F->w, p = F->p;
    gf_limb sum[GF_MAX_K], alt[GF_MAX_K];
    char terms[48];
    uint32_t m = n, j;
    bool allzero = true;
    for (j = 0; j < n; j++)
        if (!gf_is_zero(F, EL(row, j, w))) allzero = false;
    if (allzero) {
        snprintf(buf, cap, "it is the zero matrix");
        return;
    }
    while (m % p == 0) m /= p;                               /* n = p^a m, gcd(m, p) = 1 */
    gf_set_zero(F, sum);
    gf_set_zero(F, alt);
    for (j = 0; j < n; j++) {
        gf_add(F, sum, sum, EL(row, j, w));
        if (j & 1u) gf_sub(F, alt, alt, EL(row, j, w));
        else gf_add(F, alt, alt, EL(row, j, w));
    }
    if (n <= 4) {
        size_t o = 0;
        for (j = 0; j < n && o + 8 < sizeof terms; j++) o += (size_t)snprintf(terms + o, sizeof terms - o, "%sc%u", j ? "+" : "", j);
    } else {
        snprintf(terms, sizeof terms, "c0+...+c%u", n - 1u);
    }
    if (gf_is_zero(F, sum)) {
        if (m == 1) {                                        /* n = p^a: det = (sum)^n */
            if (p == 2) snprintf(buf, cap, "its row XORs to 0 (characteristic 2, %ux%u: det = (%s)^%u)", n, n, terms, n);
            else snprintf(buf, cap, "its entries sum to 0 (characteristic %u, %ux%u: det = (%s)^%u)", p, n, n, terms, n);
        } else if (p == 2) {
            snprintf(buf, cap, "its row XORs to 0 (the all-ones vector is in its kernel)");
        } else {
            snprintf(buf, cap, "its entries sum to 0 (the all-ones vector is in its kernel)");
        }
        return;
    }
    if (n % 2u == 0 && gf_is_zero(F, alt)) {
        snprintf(buf, cap, "its alternating sum c0-c1+c2-... is 0 (the vector (1,-1,1,...,-1) is in its kernel)");
        return;
    }
    if (m < n && m > 1) {
        if (p == 2 && n == 6)
            snprintf(buf, cap, "its pair sums c_r+c_(r+3) form a singular 3x3 circulant (in characteristic 2 a 6x6 "
                               "circulant is invertible iff that one is)");
        else
            snprintf(buf, cap, "its folded row (sums of the entries %u apart) is a singular %ux%u circulant "
                               "(characteristic %u: t^%u-1 = (t^%u-1)^%u)", m, m, m, p, n, m, n / m);
        return;
    }
    if (n <= 4) {
        static const char *const POLY[5] = {"", "c0", "c0+c1 t", "c0+c1 t+c2 t^2", "c0+c1 t+c2 t^2+c3 t^3"};
        snprintf(buf, cap, "its row polynomial %s shares a root with t^%u-1 (det = 0)", POLY[n], n);
    } else {
        snprintf(buf, cap, "its row polynomial c0+c1 t+...+c%u t^%u shares a root with t^%u-1 (det = 0)", n - 1u, n - 1u, n);
    }
}

static void ins_chain(const ictx *X, insights *out)
{
    const chain_t *C = X->C;
    char a[32], why[200];
    switch (C->status) {
    case CH_LOOP:
        fmt_u64(C->loop_len, a, sizeof a);
        if (C->loop_len == 1)
            insights_add(out, INS_NOTABLE, INSK_CHAIN, X->s,
                         "Fixed point: P_1 = P_0 (a ring of 1 planet). Your matrix maps to itself under the round (%s rule).",
                         chain_rule_name(C->rule));
        else
            insights_add(out, INS_NOTABLE, INSK_CHAIN, UINT32_MAX,
                         "A ring of %s planets: the chain returns to your matrix after %s rounds (P_%u = P_0) and "
                         "then repeats forever.", a, a, C->loop_len);
        break;
    case CH_BLOCKED: {
        const uint32_t dead = X->s + C->rounds;
        if (dead >= C->count) break;
        singular_reason(X->F, X->n, chain_row(C, dead), why, sizeof why);
        fmt_u64(C->rounds, a, sizeof a);
        if (C->rounds == 0)
            insights_add(out, INS_INFO, INSK_CHAIN, dead,
                         "Your starting matrix is singular, so the chain is blocked after 0 rounds: %s.", why);
        else
            insights_add(out, INS_INFO, INSK_CHAIN, dead, "Blocked after %s round%s: planet %s has no inverse because %s.",
                         a, plural(C->rounds), a, why);
        break;
    }
    case CH_BLOCKED_ZERO: {
        const uint32_t last = X->s + C->rounds;
        fmt_u64(C->rounds, a, sizeof a);
        insights_add(out, INS_INFO, INSK_CHAIN, last < C->count ? last : UINT32_MAX,
                     "Strict rule: the chain ends after %s round%s because the inverse of planet %s contains a 0 entry, "
                     "which inverse-strict does not allow (the plain inverse rule would keep 0 as 0 and go on).", a,
                     plural(C->rounds), a);
        break;
    }
    case CH_CAPPED:
        fmt_u64(C->count - C->start_index, a, sizeof a);
        insights_add(out, INS_INFO, INSK_CHAIN, C->count - 1u,
                     "Unterminated within the limit: %s planets were computed without a block or a return to your "
                     "matrix. Raise the planet limit to continue the chain.", a);
        break;
    case CH_CANCELLED:
        fmt_u64(C->count, a, sizeof a);
        insights_add(out, INS_INFO, INSK_CHAIN, UINT32_MAX,
                     "Computation cancelled after %s planets; the facts below refer to those planets only.", a);
        break;
    default:
        break;
    }
    if (C->back_rounds > 0 || C->back_root_found) {
        fmt_u64(C->back_rounds, a, sizeof a);
        if (C->back_root_found)
            insights_add(out, INS_INFO, INSK_CHAIN, 0,
                         "Walking backwards, the chain begins %s round%s before your matrix at its root (planet -%s): "
                         "the root's entrywise inverse is singular, so nothing precedes it (SPEC 3.3).", a,
                         plural(C->back_rounds), a);
        else
            insights_add(out, INS_INFO, INSK_CHAIN, 0,
                         "Walking backwards: %s planets before your matrix without reaching the root (the backward "
                         "limit stopped the walk).", a);
    }
}

/* ---------------------------------------------------------------- symmetric copy --------------------------- */

/* g P0 as text, applied in chain.h order: Frobenius, multiplier, rotation, scaling. "0x5D * rot^2(P0)" */
static void group_text(const gf_field *F, uint32_t n, const chain_symcopy *g, char *buf, size_t cap)
{
    char inner[160], t[160], lam[64];
    snprintf(inner, sizeof inner, "P0");
    if (g->frob) {
        snprintf(t, sizeof t, "Frob^%u(%s)", g->frob, inner);
        memcpy(inner, t, sizeof inner);
    }
    if (g->mult != 1) {
        if (g->mult == n - 1u) snprintf(t, sizeof t, "reflect(%s)", inner);
        else snprintf(t, sizeof t, "mult%u(%s)", g->mult, inner);
        memcpy(inner, t, sizeof inner);
    }
    if (g->rot) {
        snprintf(t, sizeof t, "rot^%u(%s)", g->rot, inner);
        memcpy(inner, t, sizeof inner);
    }
    if (!gf_is_one(F, g->lambda)) snprintf(buf, cap, "%s * %s", el_text(F, g->lambda, lam, sizeof lam), inner);
    else snprintf(buf, cap, "%s", inner);
}

static void ins_symmetry(const ictx *X, insights *out)
{
    const chain_t *C = X->C;
    const chain_symcopy *g = &C->sym;
    char gt[200], a[32], b[32];
    uint32_t k = g->round, idx;
    if (!g->found || k == 0) return;
    idx = X->s + k;
    group_text(X->F, X->n, g, gt, sizeof gt);
    switch (C->status) {
    case CH_LOOP:
        fmt_u64(C->loop_len, a, sizeof a);
        if (C->loop_len % k == 0) {
            fmt_u64(C->loop_len / k, b, sizeof b);
            insights_add(out, INS_STRIKING, INSK_SYMMETRY, idx,
                         "Planet %u is a symmetric copy of your start: P_%u = %s. Proven (SPEC 3.5): such a copy forces "
                         "a ring whose length is a multiple of %u, and indeed %s = %u x %s.", k, k, gt, k, a, k, b);
        } else {
            insights_add(out, INS_NOTABLE, INSK_SYMMETRY, idx,
                         "Planet %u is a symmetric copy of your start (P_%u = %s), but the ring length %s is not a "
                         "multiple of %u, which contradicts SPEC 3.5. Please report this chain.", k, k, gt, a, k);
        }
        break;
    case CH_CAPPED:
    case CH_CANCELLED:
        insights_add(out, INS_STRIKING, INSK_SYMMETRY, idx,
                     "Planet %u is a symmetric copy of your start: P_%u = %s. Proven (SPEC 3.5): the chain must close "
                     "into a ring whose length is a multiple of %u, beyond the computed planets. Raise the planet limit "
                     "to see it close.", k, k, gt, k);
        break;
    case CH_BLOCKED_ZERO:
        insights_add(out, INS_NOTABLE, INSK_SYMMETRY, idx,
                     "Planet %u is a symmetric copy of your start (P_%u = %s). Under the plain inverse rule this forces "
                     "a ring (SPEC 3.5); the strict rule stopped first at a zero inversion.", k, k, gt);
        break;
    default:
        insights_add(out, INS_NOTABLE, INSK_SYMMETRY, idx,
                     "Planet %u was recorded as a symmetric copy of your start (P_%u = %s), yet the chain is %s; this "
                     "contradicts SPEC 3.5. Please report this chain.", k, k, gt, chain_status_name(C->status));
        break;
    }
}

/* ---------------------------------------------------------------- DET stream structure --------------------- */

/* mu predicted by the symmetric copy for the inverting rules without Frobenius part: lambda^n (-1)^(rot (n-1)) */
static bool sym_predicts_mu(const ictx *X, const gf_limb *mu)
{
    const chain_t *C = X->C;
    const gf_field *F = X->F;
    gf_limb e[GF_MAX_K];
    if (!C->sym.found || C->sym.frob != 0 || C->sym.round != X->det_b) return false;
    if (C->rule != RULE_INV && C->rule != RULE_INV_STRICT) return false;
    gf_pow_u64(F, e, C->sym.lambda, X->n);
    if (((uint64_t)C->sym.rot * (X->n - 1u)) & 1u) gf_neg(F, e, e);
    return gf_equal(F, e, mu);
}

static void ins_det(ictx *X, const xstream *xs, insights *out)
{
    const chain_t *C = X->C;
    const gf_field *F = X->F;
    char a[32], b[32], mu[64];
    if (is_ring(C) && C->loop_len >= 2) {
        const uint32_t L = C->loop_len;
        const gf_limb *dets = NULL;
        gf_limb *own = NULL;
        /* the DET stream's values when they were kept for the whole ring, else computed here */
        if (xs && xs[XS_DET].kind == XS_DET && xs[XS_DET].values && xs[XS_DET].F == F && xs[XS_DET].first_planet == X->s &&
            xs[XS_DET].planets >= L) {
            uint32_t j;
            dets = xs[XS_DET].values;
            for (j = 0; j < L; j++)
                if (gf_is_zero(F, EL(dets, j, X->w))) dets = NULL;
        }
        if (!dets) dets = own = ring_dets(C, L);
        if (dets) X->det_found = det_blocks_scan(F, L, dets, &X->det_b, X->det_mu, &X->det_period);
        free(own);
        if (dets && X->det_found) {
            const uint64_t reps = L / X->det_period;
            char tail[64], expl[200];
            el_text(F, X->det_mu, mu, sizeof mu);
            fmt_u64(X->det_period, b, sizeof b);
            if (reps > 1) snprintf(tail, sizeof tail, ", %llu times per lap", (unsigned long long)reps);
            else snprintf(tail, sizeof tail, " (the whole ring)");
            expl[0] = '\0';
            if (sym_predicts_mu(X, X->det_mu)) {
                char lam[64];
                /* the sign (-1)^(rot (n-1)) of the rotation only matters in odd characteristic; long elements
                 * (multi-limb fields) are named, not printed, to keep the text short */
                const char *sign = (F->p != 2 && (((uint64_t)C->sym.rot * (X->n - 1u)) & 1u)) ? " x (-1)" : "";
                el_text(F, C->sym.lambda, lam, sizeof lam);
                if (strlen(lam) <= 12)
                    snprintf(expl, sizeof expl, " This follows from the symmetric copy at planet %u: mu = %s^%u%s (SPEC 4.2).",
                             X->det_b, lam, X->n, sign);
                else
                    snprintf(expl, sizeof expl, " This follows from the symmetric copy at planet %u: mu = lambda^%u%s "
                             "(SPEC 4.2).", X->det_b, X->n, sign);
            }
            insights_add(out, INS_STRIKING, INSK_DET_BLOCKS, X->s + X->det_b,
                         "Macro (DET) stream in blocks of %u: det(P_(j+%u)) = mu * det(P_j) for every j of the ring, "
                         "mu = %s (checked). It repeats every %s value%s%s.%s", X->det_b, X->det_b, mu, b,
                         plural(X->det_period), tail, expl);
        } else if (dets) {
            fmt_u64(L, a, sizeof a);
            insights_add(out, INS_INFO, INSK_DET_BLOCKS, UINT32_MAX,
                         "No DET block structure: no shift b < %s maps the determinants of the ring to a constant "
                         "multiple of themselves (checked).", a);
        }
    }
    if (X->n == 4 && F->p == 2)
        insights_add(out, INS_INFO, INSK_DET_BLOCKS, UINT32_MAX,
                     "In characteristic 2 a 4x4 circulant has det = (c0+c1+c2+c3)^4 (proven, SPEC 4.2): each DET value "
                     "is the 4th power of the XOR of that planet's row.");
}

/* ---------------------------------------------------------------- J, K and zero inversions ----------------- */

static void ins_jk(const ictx *X, insights *out)
{
    const chain_t *C = X->C;
    const gf_field *F = X->F;
    gf_limb J0[GF_MAX_K], K0[GF_MAX_K], J[GF_MAX_K], K[GF_MAX_K], Kp[GF_MAX_K], Jb[GF_MAX_K], Kc[GF_MAX_K];
    uint32_t limit = C->count, i, defined = 0, j_bad = 0, first_jbad = UINT32_MAX, kz = 0, kz_change = 0, k_other = 0;
    uint32_t first_kchange = UINT32_MAX, first_kother = UINT32_MAX, zero_planets = 0, ref = UINT32_MAX;
    bool have_ref = false, prev_ok = false, capped_scan = false;
    char j0[64], k0[64], a[32], b[32], c[32];

    if (X->n != 4 || F->p != 2) return;
    if (C->rule != RULE_INV && C->rule != RULE_INV_STRICT) {
        /* J and K are invariants of the inverse rule (SPEC 5.2); the Frobenius rules move them every round */
        if (X->s < C->count && jk_compute(F, 4, chain_row(C, X->s), J0, K0, NULL, NULL))
            insights_add(out, INS_INFO, INSK_JK, X->s,
                         "J = %s and K = %s at your start (SPEC 5). They are invariants of the inverse rule; under the "
                         "%s rule they are not expected to stay constant, so they are not tracked.",
                         el_text(F, J0, j0, sizeof j0), el_text(F, K0, k0, sizeof k0), chain_rule_name(C->rule));
        return;
    }
    if (F->w > 1 && limit > SCAN_POLY_BUDGET) {
        limit = SCAN_POLY_BUDGET;
        capped_scan = true;
    }
    /* reference: P0, or the first planet where J and K are defined */
    if (X->s < C->count && jk_compute(F, 4, chain_row(C, X->s), J0, K0, NULL, NULL)) {
        have_ref = true;
        ref = X->s;
    }
    for (i = 0; i < limit; i++) {
        const bool zero = C->flags && (C->flags[i] & PL_ZERO_INV);
        const bool ok = jk_compute(F, 4, chain_row(C, i), J, K, NULL, NULL);
        zero_planets += zero ? 1u : 0u;
        if (!ok) {
            prev_ok = false;
            continue;
        }
        if (!have_ref) {
            gf_copy(F, J0, J);
            gf_copy(F, K0, K);
            have_ref = true;
            ref = i;
        }
        defined++;
        if (!gf_equal(F, J, J0)) {
            if (j_bad++ == 0) {
                first_jbad = i;
                gf_copy(F, Jb, J);
            }
        }
        /* K between consecutive planets: the round into planet i (only when it has a stored predecessor) */
        if (prev_ok && i > 0) {
            if (zero) kz++;
            if (!gf_equal(F, K, Kp)) {
                if (zero) {
                    kz_change++;
                    if (first_kchange == UINT32_MAX) first_kchange = i;
                } else if (k_other++ == 0) {
                    first_kother = i;
                    gf_copy(F, Kc, K);
                }
            }
        }
        gf_copy(F, Kp, K);
        prev_ok = true;
    }
    /* the closing round of a ring: P_{L-1} -> P_0 */
    if (C->status == CH_LOOP && !capped_scan && C->loop_len >= 1 && C->flags) {
        const uint32_t last = X->s + C->loop_len - 1u;
        gf_limb Kl[GF_MAX_K], Jl[GF_MAX_K];
        if (jk_compute(F, 4, chain_row(C, last), Jl, Kl, NULL, NULL) &&
            jk_compute(F, 4, chain_row(C, X->s), J, K, NULL, NULL)) {
            const bool zero = (C->flags[X->s] & PL_ZERO_INV) != 0;
            if (zero) kz++;
            if (!gf_equal(F, K, Kl)) {
                if (zero) {
                    kz_change++;
                    if (first_kchange == UINT32_MAX) first_kchange = X->s;
                } else if (k_other++ == 0) {
                    first_kother = X->s;
                    gf_copy(F, Kc, K);
                }
            }
        }
    }
    if (!have_ref) {
        insights_add(out, INS_INFO, INSK_JK, UINT32_MAX,
                     "J and K (SPEC 5) are undefined on every planet checked: c0+c2 = 0 or c1+c3 = 0 each time.");
        return;
    }
    el_text(F, J0, j0, sizeof j0);
    el_text(F, K0, k0, sizeof k0);
    fmt_u64(defined, a, sizeof a);
    if (j_bad == 0) {
        insights_add(out, INS_INFO, INSK_JK, ref,
                     "J = %s and K = %s at %s (4x4 invariants in characteristic 2, SPEC 5). J is the same on all %s "
                     "planets where it is defined%s (verified here, as the research predicts).", j0, k0,
                     ref == X->s ? "your start" : "the first planet where they are defined", a,
                     capped_scan ? " among the first 20,000" : "");
    } else {
        char jb[64];
        insights_add(out, INS_NOTABLE, INSK_JK, first_jbad,
                     "J changes along this chain: J = %s at planet %lld but %s at planet %lld (%u planets differ). This "
                     "contradicts the research observation that J never changes (SPEC 5.2); please report it.", j0,
                     rel(C, ref), el_text(F, Jb, jb, sizeof jb), rel(C, first_jbad), j_bad);
    }
    if (k_other > 0) {
        char kc[64];
        insights_add(out, INS_NOTABLE, INSK_JK, first_kother,
                     "K changes at planet %lld (to %s) although that round inverted no 0 entry; the research found K "
                     "constant except at zero-inversion events (SPEC 5.2). %u such change%s; please report it.",
                     rel(C, first_kother), el_text(F, Kc, kc, sizeof kc), k_other, plural(k_other));
    } else if (zero_planets == 0) {
        /* a walk back stopped by its limit is not the whole chain: the planets checked (leftovers review) */
        if (C->zero_events == 0 && !capped_scan && (C->start_index == 0 || C->back_root_found))
            insights_add(out, INS_INFO, INSK_JK, UINT32_MAX,
                         "No zero-inversion events, and K stays %s along the whole chain (verified here; K can only "
                         "change where a 0 entry is inverted, SPEC 5.2).", k0);
        else
            insights_add(out, INS_INFO, INSK_JK, UINT32_MAX,
                         "K stays %s on the %s planets checked, which contain no zero-inversion event (verified here; K "
                         "can only change where a 0 entry is inverted, SPEC 5.2).", k0, fmt_u64(limit, b, sizeof b));
    } else {
        char d[32], where[128] = "";
        fmt_u64(kz, b, sizeof b);
        fmt_u64(zero_planets, c, sizeof c);
        fmt_u64(kz_change, d, sizeof d);
        if (C->start_index > 0 && !capped_scan) {
            /* after a walk back to the root the stored chain starts before P0: say so, since the galaxy list and the
               CLI count only the rounds after P0 (SPEC 3.3, 3.4); a walk stopped by its limit is not the whole chain
               (leftovers review) */
            uint32_t after = 0;
            char af[32], wb[32];
            for (i = C->start_index + 1u; i < C->count; i++)
                if (C->flags && (C->flags[i] & PL_ZERO_INV)) after++;
            if (C->back_root_found)
                snprintf(where, sizeof where, " in the whole chain from the root (%s after P0)", fmt_u64(after, af, sizeof af));
            else
                snprintf(where, sizeof where, " from planet -%s on, where the walk back stopped short of the root (%s after P0)",
                         fmt_u64(C->start_index, wb, sizeof wb), fmt_u64(after, af, sizeof af));
        }
        if (kz_change > 0)
            insights_add(out, INS_INFO, INSK_JK, first_kchange,
                         "%s zero-inversion event%s%s (round%s whose inverse had a 0 entry; those planets wear a "
                         "zero-inversion ring). K changed at %s of the %s where K is defined on both sides, first at "
                         "planet %lld, and nowhere else (verified here, SPEC 5.2).", c, plural(zero_planets), where,
                         plural(zero_planets), d, b, rel(C, first_kchange));
        else
            insights_add(out, INS_INFO, INSK_JK, UINT32_MAX,
                         "%s zero-inversion event%s%s (round%s whose inverse had a 0 entry; those planets wear a "
                         "zero-inversion ring); K stays %s across %s where it is defined (verified here).", c,
                         plural(zero_planets), where, plural(zero_planets), k0, zero_planets == 1 ? "it" : "all of them");
    }
}

/* zero-inversion events for chains without J/K */
static void ins_zero(const ictx *X, insights *out)
{
    const chain_t *C = X->C;
    uint32_t i, first = UINT32_MAX, cnt = 0;
    char a[32];
    if (X->n == 4 && X->F->p == 2 && (C->rule == RULE_INV || C->rule == RULE_INV_STRICT)) return;   /* with K */
    if (!C->flags || C->zero_events == 0) return;
    for (i = 0; i < C->count; i++)
        if (C->flags[i] & PL_ZERO_INV) {
            /* a loop's P0 carries the flag of the closing round L, the last round of the lap: name the first event in
             * round order (as the CLI's "first in round r"), P0 only when it is the only one */
            if (first == UINT32_MAX && !(C->status == CH_LOOP && i == C->start_index)) first = i;
            cnt++;
        }
    if (!cnt) return;
    if (first == UINT32_MAX) first = C->start_index;
    fmt_u64(cnt, a, sizeof a);
    {
        /* after a walk back to the root the count covers the whole chain; the galaxy list and the CLI count the rounds
           after P0 only (SPEC 3.3, 3.4) */
        char where[128] = "";
        if (C->start_index > 0) {
            uint32_t after = 0;
            char af[32], wb[32];
            for (i = C->start_index + 1u; i < C->count; i++)
                if (C->flags[i] & PL_ZERO_INV) after++;
            if (C->back_root_found)
                snprintf(where, sizeof where, " in the whole chain from the root (%s after P0)", fmt_u64(after, af, sizeof af));
            else                                         /* the walk stopped at its limit (leftovers review) */
                snprintf(where, sizeof where, " from planet -%s on, where the walk back stopped short of the root (%s after P0)",
                         fmt_u64(C->start_index, wb, sizeof wb), fmt_u64(after, af, sizeof af));
        }
        insights_add(out, INS_INFO, INSK_CHAIN, first,
                     "%s zero-inversion event%s%s: round%s whose inverse had a 0 entry, which the entrywise step kept as 0 "
                     "(%s). The first is planet %lld.", a, plural(cnt), where, plural(cnt),
                     cnt == 1 ? "that planet wears a zero-inversion ring" : "those planets wear zero-inversion rings",
                     rel(C, first));
    }
}

/* ---------------------------------------------------------------- mirror rows and conserved quantities ------ */

typedef bool (*cq_fn)(const gf_field *F, const gf_limb *row, gf_limb *out);

/* symmetric 5x5 (a,b,c,c,b): F = U/Y, U = (a^2+bc)(b^2+bc+c^2) - 3abc(b+c), Y = a(b+c)(b^2+c^2) - 2bc(a^2+bc) */
static bool cq_sym5(const gf_field *F, const gf_limb *row, gf_limb *out)
{
    const uint32_t w = F->w;
    const gf_limb *a = row, *b = row + w, *c = row + 2u * w;
    gf_limb a2[GF_MAX_K], bc[GF_MAX_K], b2[GF_MAX_K], c2[GF_MAX_K], s[GF_MAX_K], t[GF_MAX_K], U[GF_MAX_K],
        Y[GF_MAX_K], three[GF_MAX_K], two[GF_MAX_K];
    /* the integers 3 and 2 as field elements: constants 3 mod p and 2 mod p (canonical integer 3 would be x in
     * GF(3^k)) */
    gf_from_u64(F, three, 3u % F->p);
    gf_from_u64(F, two, 2u % F->p);
    gf_sqr(F, a2, a);
    gf_mul(F, bc, b, c);
    gf_sqr(F, b2, b);
    gf_sqr(F, c2, c);
    gf_add(F, s, a2, bc);                    /* a^2 + bc */
    gf_add(F, t, b2, bc);
    gf_add(F, t, t, c2);                     /* b^2 + bc + c^2 */
    gf_mul(F, U, s, t);
    gf_add(F, t, b, c);                      /* b + c */
    gf_mul(F, t, t, bc);
    gf_mul(F, t, t, a);
    gf_mul(F, t, t, three);                  /* 3abc(b+c) */
    gf_sub(F, U, U, t);
    gf_add(F, t, b, c);
    gf_mul(F, t, t, a);                      /* a(b+c) */
    gf_add(F, Y, b2, c2);
    gf_mul(F, Y, Y, t);                      /* a(b+c)(b^2+c^2) */
    gf_mul(F, t, bc, s);
    gf_mul(F, t, t, two);                    /* 2bc(a^2+bc) */
    gf_sub(F, Y, Y, t);
    if (gf_is_zero(F, Y)) return false;
    gf_inv(F, t, Y);
    gf_mul(F, out, U, t);
    return true;
}

/* symmetric 6x6 (a,b,c,d,c,b), characteristic 2: H1 = a/d + d/a */
static bool cq_sym6_h1(const gf_field *F, const gf_limb *row, gf_limb *out)
{
    const uint32_t w = F->w;
    const gf_limb *a = row, *d = row + 3u * w;
    gf_limb x[GF_MAX_K], y[GF_MAX_K];
    if (gf_is_zero(F, a) || gf_is_zero(F, d)) return false;
    gf_inv(F, x, d);
    gf_mul(F, x, x, a);
    gf_inv(F, y, a);
    gf_mul(F, y, y, d);
    gf_add(F, out, x, y);
    return true;
}

/* symmetric 6x6 (a,b,c,d,c,b), characteristic 2: H2 = (ab+cd)^3 / [ad(a+c)(b+d)(b+c)^2] */
static bool cq_sym6_h2(const gf_field *F, const gf_limb *row, gf_limb *out)
{
    const uint32_t w = F->w;
    const gf_limb *a = row, *b = row + w, *c = row + 2u * w, *d = row + 3u * w;
    gf_limb num[GF_MAX_K], den[GF_MAX_K], t[GF_MAX_K];
    gf_mul(F, num, a, b);
    gf_mul(F, t, c, d);
    gf_add(F, num, num, t);
    gf_sqr(F, t, num);
    gf_mul(F, num, num, t);                  /* (ab+cd)^3 */
    gf_mul(F, den, a, d);
    gf_add(F, t, a, c);
    gf_mul(F, den, den, t);
    gf_add(F, t, b, d);
    gf_mul(F, den, den, t);
    gf_add(F, t, b, c);
    gf_sqr(F, t, t);
    gf_mul(F, den, den, t);
    if (gf_is_zero(F, den)) return false;
    gf_inv(F, t, den);
    gf_mul(F, out, num, t);
    return true;
}

/* symmetric 6x6 (a,b,c,d,c,b), characteristic 3: F3 = ((ad)^2 + (bc)^2 + (ad+bc)(ab+cd)) / (ab-cd)^2 */
static bool cq_sym6_f3(const gf_field *F, const gf_limb *row, gf_limb *out)
{
    const uint32_t w = F->w;
    const gf_limb *a = row, *b = row + w, *c = row + 2u * w, *d = row + 3u * w;
    gf_limb ad[GF_MAX_K], bc[GF_MAX_K], ab[GF_MAX_K], cd[GF_MAX_K], num[GF_MAX_K], t[GF_MAX_K], u[GF_MAX_K];
    gf_mul(F, ad, a, d);
    gf_mul(F, bc, b, c);
    gf_mul(F, ab, a, b);
    gf_mul(F, cd, c, d);
    gf_sqr(F, num, ad);
    gf_sqr(F, t, bc);
    gf_add(F, num, num, t);
    gf_add(F, t, ad, bc);
    gf_add(F, u, ab, cd);
    gf_mul(F, t, t, u);
    gf_add(F, num, num, t);
    gf_sub(F, t, ab, cd);
    gf_sqr(F, t, t);
    if (gf_is_zero(F, t)) return false;
    gf_inv(F, u, t);
    gf_mul(F, out, num, u);
    return true;
}

/* Check one conserved quantity of the inverse rule along the chain (between consecutive planets where it is
 * defined) and report it. As for K (SPEC 5.2), a round that inverted a 0 entry is not the rational map x -> 1/x
 * (0 stays 0), so a change there is expected; a change in any other round would contradict the research. */
static void check_cq(const ictx *X, cq_fn fn, const char *name, const char *note, insights *out)
{
    const chain_t *C = X->C;
    const gf_field *F = X->F;
    gf_limb v0[GF_MAX_K], v[GF_MAX_K], vp[GF_MAX_K], vb[GF_MAX_K];
    uint32_t limit = C->count, i, defined = 0, at_zero = 0, other = 0, first_other = UINT32_MAX, ref = UINT32_MAX;
    bool have = false, prev_ok = false;
    char a[32], s0[64], s1[64];
    if (F->w > 1 && limit > SCAN_POLY_BUDGET) limit = SCAN_POLY_BUDGET;
    if (fn(F, chain_row(C, X->s), v0)) {
        have = true;
        ref = X->s;
    }
    for (i = 0; i < limit; i++) {
        const bool zero = C->flags && (C->flags[i] & PL_ZERO_INV);
        if (!fn(F, chain_row(C, i), v)) {
            prev_ok = false;
            continue;
        }
        if (!have) {
            gf_copy(F, v0, v);
            have = true;
            ref = i;
        }
        defined++;
        if (prev_ok && i > 0 && !gf_equal(F, v, vp)) {
            if (zero) at_zero++;
            else if (other++ == 0) {
                first_other = i;
                gf_copy(F, vb, v);
            }
        }
        gf_copy(F, vp, v);
        prev_ok = true;
    }
    if (!have) return;
    el_text(F, v0, s0, sizeof s0);
    fmt_u64(defined, a, sizeof a);
    if (other > 0)
        insights_add(out, INS_NOTABLE, INSK_JK, first_other,
                     "%s is %s at planet %lld but %s at planet %lld, a round without zero inversion, although the "
                     "research found it conserved (%s). Please report this chain.", name, s0, rel(C, ref),
                     el_text(F, vb, s1, sizeof s1), rel(C, first_other), note);
    else if (at_zero > 0)
        insights_add(out, INS_INFO, INSK_JK, ref,
                     "%s = %s at %s; it changes only at %u zero-inversion round%s (0 stays 0 there instead of being "
                     "inverted) and is conserved in every other round (verified here; %s).", name, s0,
                     ref == X->s ? "your start" : "the first planet where it is defined", at_zero, plural(at_zero), note);
    else
        insights_add(out, INS_INFO, INSK_JK, ref,
                     "%s = %s on %s %s planet%s where it is defined (verified here; %s).", name, s0,
                     defined == 1 ? "the" : "all", defined == 1 ? "only" : a, defined == 1 ? "" : "s", note);
}

static void ins_mirror(const ictx *X, insights *out)
{
    const chain_t *C = X->C;
    const gf_field *F = X->F;
    const gf_limb *p0;
    uint32_t j, n = X->n;
    if (n < 3 || X->s >= C->count) return;
    p0 = chain_row(C, X->s);
    for (j = 1; j < n; j++)
        if (!gf_equal(F, EL(p0, j, X->w), EL(p0, n - j, X->w))) return;
    insights_add(out, INS_INFO, INSK_SYMMETRY, UINT32_MAX,
                 "Your start is a mirror row (c_j = c_(n-j)): every round keeps this reflection symmetry (proven, SPEC "
                 "3.5), so all planets are mirror rows.%s",
                 n == 6 ? " Mirror 6x6 starts loop far more often than general ones (33-38% against about 1 in 6,000 "
                          "in GF(256), observed)." : "");
    if (C->rule != RULE_INV && C->rule != RULE_INV_STRICT) return;   /* the invariants belong to the inverse rule */
    if (n == 5)
        check_cq(X, cq_sym5, "F = U/Y", "conserved for symmetric 5x5 rows in every characteristic, SPEC 6", out);
    if (n == 6 && F->p == 2) {
        check_cq(X, cq_sym6_h1, "H1 = a/d + d/a", "conserved for symmetric 6x6 rows in characteristic 2, SPEC 6", out);
        check_cq(X, cq_sym6_h2, "H2 = (ab+cd)^3/[ad(a+c)(b+d)(b+c)^2]", "SPEC 6, characteristic 2", out);
    }
    if (n == 6 && F->p == 3)
        check_cq(X, cq_sym6_f3, "F3 = ((ad)^2+(bc)^2+(ad+bc)(ab+cd))/(ab-cd)^2", "SPEC 6, characteristic 3", out);
}

/* 3x3 rings: lengths divide 6(q-1) in all GF(256) research runs (SPEC 6) */
static void ins_size_notes(const ictx *X, insights *out)
{
    const chain_t *C = X->C;
    const gf_field *F = X->F;
    char a[32], b[32];
    if (X->n == 3 && C->status == CH_LOOP && F->q > 1 && F->q - 1u <= UINT64_MAX / 6u) {
        const uint64_t m = 6u * (F->q - 1u);
        fmt_u64(C->loop_len, a, sizeof a);
        fmt_u64(m, b, sizeof b);
        if (m % C->loop_len == 0)
            insights_add(out, INS_INFO, INSK_CHAIN, UINT32_MAX,
                         "The ring length %s divides 6(q-1) = %s, as for every 3x3 circulant ring in the GF(256) "
                         "research (verified there, SPEC 6).", a, b);
        else
            insights_add(out, INS_NOTABLE, INSK_CHAIN, UINT32_MAX,
                         "The ring length %s does not divide 6(q-1) = %s, unlike every 3x3 circulant ring in the GF(256) "
                         "research (SPEC 6).", a, b);
    }
}

/* ---------------------------------------------------------------- the start (encoding) --------------------- */

static void ins_start(const ictx *X, const start_info *si, insights *out)
{
    const gf_field *F = X->F;
    const bool spread = si->used == MAP_SPREAD;
    if (F->k > 1 && si->subfield_degree >= 1 && si->subfield_degree < F->k) {
        if (si->subfield_degree == 1 && si->used == MAP_DIRECT && !si->folded)
            /* literal rows (SPEC 2.5, 2.6): an entry is a constant exactly when its number is below p */
            insights_add(out, INS_NOTABLE, INSK_SUBFIELD, UINT32_MAX,
                         "Your numbers are all below %u, so in GF(%u^%u) they are constants of GF(%u): every solar system "
                         "runs the same chain (SPEC 2.6). They differ only when the row has a number >= %u.", F->p, F->p,
                         F->k, F->p, F->p);
        else if (si->subfield_degree == 1)
            insights_add(out, INS_NOTABLE, INSK_SUBFIELD, UINT32_MAX,
                         "Every entry of the start is a constant of GF(%u), so every solar system of this galaxy runs the "
                         "same chain (SPEC 1.8, 2.6).", F->p);
        else
            insights_add(out, INS_NOTABLE, INSK_SUBFIELD, UINT32_MAX,
                         "Your start lies in the subfield GF(%u^%u) of GF(%u^%u): the chain never leaves it (SPEC 1.8), "
                         "so this solar system behaves like a chain over the smaller field.", F->p,
                         si->subfield_degree, F->p, F->k);
    }
    if (si->folded)
        insights_add(out, INS_INFO, INSK_SUBFIELD, UINT32_MAX,
                     "Some input symbols were too large for the %s and were reduced mod %s, so different strings can "
                     "give the same start.", spread ? "prime field" : "field", spread ? "p" : "q");
    if (si->summed)
        insights_add(out, INS_INFO, INSK_SUBFIELD, UINT32_MAX,
                     "Your string has more symbols than the row has entries (%u): symbols %u apart were added together, "
                     "so their order is partly lost. The matrix size 'string length' keeps them apart (up to 16).",
                     X->n, X->n);
    if (si->padded)
        insights_add(out, INS_INFO, INSK_SUBFIELD, UINT32_MAX,
                     "Your string is shorter than the row (%u entries): the missing entries are 0.", X->n);
    if (si->singular)
        insights_add(out, INS_NOTABLE, INSK_SUBFIELD, UINT32_MAX,
                     "Your start is singular in every solar system of this galaxy: its coefficient columns share a factor "
                     "with t^%u - 1 (proven, SPEC 2.3), so every chain is blocked after 0 rounds whatever the IRR.", X->n);
    if (si->repaired)
        insights_add(out, INS_INFO, INSK_SUBFIELD, UINT32_MAX,
                     "Spread changed one coefficient of your start: as written it would have been singular in every "
                     "solar system (SPEC 2.3). The start note says which.");
    if (si->note[0])
        insights_add(out, INS_INFO, INSK_SUBFIELD, UINT32_MAX, "Start mapping %s: %s.", map_name(si->used), si->note);
}

/* ================================================================================================
 * stream statistics with structure-aware baselines (SPEC 7.4)
 *
 * The i.i.d. letter model behind the SPEC 7.4 expectation and the letter shuffle is wrong for two kinds of streams:
 *   MICRO   the C(n,2)^2 minors of a circulant are only K distinct polynomials (n = 4: 36 minors, K = 8): minor
 *           (r1,r2;c1,c2) = c[c1-r1] c[c2-r2] - c[c2-r1] c[c1-r2] (indices mod n) depends only on the ordered pair
 *           of unordered index pairs (A, B) = ({c1-r1, c2-r2}, {c2-r1, c1-r2}), and (B, A) is its negative. So
 *           within a planet many letters are forced equal (characteristic 2) or tied by negation (odd p), and a word
 *           fits a window only if its letters repeat in the same places. Shuffling letters destroys these ties, so
 *           random MICRO streams look like "fewer hits than chance" (about -9 % for n = 4).
 *   runes29 the transliteration emits fixed digraphs (TH EO NG OE AE IA EA) and never K Q V Z; shuffling letters
 *           breaks the digraphs and creates letter pairs runes never produce.
 * insight_stream_stats therefore permutes the stream's independent units instead: classes of minors (all minors of
 * one class in one planet move together, as a (+, -) pair of letter codes) or whole runes. A loop whose stream repeats
 * exactly (a symmetric copy with lambda^2 = 1, SPEC 3.5) is permuted inside one period, which is then repeated, so
 * the baseline repeats as often as the stream does and z needs no correction.
 * ============================================================================================== */

#define CODE_NONE 0xFFu

/* rune index (0..28) whose transliteration is exactly s[0..len), or -1 */
static int rune_index_of(const char *s, uint64_t len)
{
    uint32_t r;
    for (r = 0; r < 29u; r++) {
        const char *t = rune_latin(r);
        if (strlen(t) == len && memcmp(t, s, (size_t)len) == 0) return (int)r;
    }
    return -1;
}

/* One letter code per stream value: the letter itself for mod26 / mod26-a1 ('A'..'Z' or '.'), the rune index 0..28
 * for runes29 (recovered from the transliteration through text_src; the 29 transliterations are distinct). */
static uint8_t *stream_codes(const xstream *X)
{
    uint8_t *c;
    uint64_t i, j;
    if (!X || !X->text || X->length == 0 || X->length >= (uint64_t)SIZE_MAX) return NULL;
    c = (uint8_t *)malloc((size_t)X->length);
    if (!c) return NULL;
    if (X->lmode != LET_RUNES29) {
        if (X->text_len != X->length) {
            free(c);
            return NULL;
        }
        memcpy(c, X->text, (size_t)X->length);
        return c;
    }
    if (!X->text_src) {
        free(c);
        return NULL;
    }
    for (i = 0, j = 0; i < X->length; i++) {
        uint64_t e = j;
        int r;
        while (e < X->text_len && X->text_src[e] == i) e++;
        r = rune_index_of(X->text + j, e - j);
        if (r < 0) {
            free(c);
            return NULL;
        }
        c[i] = (uint8_t)r;
        j = e;
    }
    return c;
}

/* Least T < planets with T | planets such that the cyclic stream repeats after T planets (code[i] == code[i + T per]
 * for every i: as T per divides the length, that is a full period); 0 if none or not a loop. */
static uint32_t stream_period(const xstream *X, const uint8_t *code)
{
    const uint64_t L = X->length, per = X->per_planet;
    uint32_t T;
    if (!X->cyclic || !code || X->planets < 2 || per == 0) return 0;
    for (T = 1; T < X->planets; T++) {
        uint64_t lag, i;
        if (X->planets % T) continue;
        lag = (uint64_t)T * per;
        for (i = 0; i + lag < L && code[i] == code[i + lag]; i++) {}
        if (i + lag >= L) return T;
    }
    return 0;
}

/* Classes of identical minors of an n x n circulant in SPEC 4.3 slot order (see the section comment). cls[s] = class
 * of slot s, neg[s] = 1 if minor s is the negative of its class representative (the class's first slot);
 * rep[2c] / rep[2c+1] = first slot of class c with neg 0 / 1 (UINT32_MAX if none). Returns the number of classes. */
static uint32_t micro_classes(uint32_t n, uint16_t *cls, uint8_t *neg, uint32_t *rep)
{
    int32_t *id = (int32_t *)malloc(sizeof(int32_t) * (size_t)n * n * n * n);
    uint32_t r1, r2, c1, c2, s = 0, K = 0, i;
    if (!id) return 0;
    for (i = 0; i < n * n * n * n; i++) id[i] = -1;
    for (r1 = 0; r1 < n; r1++)
        for (r2 = r1 + 1; r2 < n; r2++)
            for (c1 = 0; c1 < n; c1++)
                for (c2 = c1 + 1; c2 < n; c2++, s++) {
                    const uint32_t a = (c1 + n - r1) % n, b = (c2 + n - r2) % n;     /* A = {a, b} */
                    const uint32_t c = (c2 + n - r1) % n, d = (c1 + n - r2) % n;     /* B = {c, d} */
                    const uint32_t a0 = a < b ? a : b, a1 = a < b ? b : a, b0 = c < d ? c : d, b1 = c < d ? d : c;
                    const uint32_t kab = ((a0 * n + a1) * n + b0) * n + b1, kba = ((b0 * n + b1) * n + a0) * n + a1;
                    if (id[kab] >= 0) {
                        cls[s] = (uint16_t)id[kab];
                        neg[s] = 0;
                    } else if (id[kba] >= 0) {
                        cls[s] = (uint16_t)id[kba];
                        neg[s] = 1;
                    } else {
                        id[kab] = (int32_t)K;
                        rep[2 * K] = rep[2 * K + 1] = UINT32_MAX;
                        cls[s] = (uint16_t)K++;
                        neg[s] = 0;
                    }
                    if (rep[2u * cls[s] + neg[s]] == UINT32_MAX) rep[2u * cls[s] + neg[s]] = s;
                }
    free(id);
    return K;
}

/* ---- rune boundaries (runes29): a word must start and end on them, never cut a rune's transliteration ----
 * A boundary bit array marks the letter positions where a rune starts; bit L (the end of the text) is set too. For a
 * cyclic text the first bits are repeated after position L, so a window that wraps reads its end bit there. */
#define RB_MAXW 255u   /* the longest dictionary word (DICT_WORD_MAX in dict.c): the wrap copy of a surrogate text */
static bool rb_bit(const uint64_t *b, uint64_t i) { return (b[i >> 6] >> (i & 63u)) & 1u; }
static void rb_set(uint64_t *b, uint64_t i) { b[i >> 6] |= 1ull << (i & 63u); }

/* words for L letters and windows up to maxw letters (with the wrap copy and two spare words) */
static size_t rb_words(uint64_t L, uint32_t maxw) { return (size_t)((L + maxw + 1u) / 64u + 3u); }

/* finish a boundary array whose bits [0, L) are set: the end bit, and for a cyclic text the wrap copy of [0, maxw] */
static void rb_finish(uint64_t *b, uint64_t L, uint32_t maxw, bool cyclic)
{
    uint64_t i;
    if (!cyclic || L == 0) { rb_set(b, L); return; }
    for (i = 0; i <= maxw; i++)
        if (rb_bit(b, i % L)) rb_set(b, L + i);
}

static unsigned popcount64(uint64_t x)
{
    x = x - ((x >> 1) & 0x5555555555555555ull);
    x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0Full;
    return (unsigned)((x * 0x0101010101010101ull) >> 56);
}

/* the rune-start bits of a runes29 stream from its text_src (NULL without one, or out of memory) */
static uint64_t *rb_of_stream(const xstream *X, uint32_t maxw)
{
    const uint64_t L = X->text_len;
    uint64_t *b, i;
    if (!X->text_src || L == 0 || L >= ((uint64_t)SIZE_MAX >> 4)) return NULL;
    b = (uint64_t *)calloc(rb_words(L, maxw), sizeof(uint64_t));
    if (!b) return NULL;
    for (i = 0; i < L; i++)
        if (i == 0 || X->text_src[i] != X->text_src[i - 1]) rb_set(b, i);
    rb_finish(b, L, maxw, X->cyclic);
    return b;
}

/* does the window [pos, pos + len) of an L-letter text start and end on boundaries? */
static bool rb_aligned(const uint64_t *b, uint64_t L, bool cyclic, uint64_t pos, uint64_t len)
{
    if (pos >= L || len == 0 || len > L) return false;
    if (!cyclic && pos + len > L) return false;
    return rb_bit(b, pos) && rb_bit(b, pos + len);
}

/* W[m] = boundary pairs m letters apart with the first one inside the text: the rune-aligned windows of m letters
 * (none longer than the text). One AND + popcount per 64 positions and lag (6.7M letters, 255 lags: a few ms). */
static void rb_windows(const uint64_t *b, uint64_t L, uint32_t maxw, double *W)
{
    const uint64_t nw = (L + 63u) / 64u;
    uint32_t m;
    for (m = 1; m <= maxw; m++) {
        uint64_t i, cnt = 0;
        const uint64_t ws = m / 64u, r = m % 64u;
        if ((uint64_t)m > L) { W[m] = 0.0; continue; }
        for (i = 0; i < nw; i++) {
            uint64_t a = b[i], s;
            if (i + 1u == nw && (L & 63u)) a &= (1ull << (L & 63u)) - 1u;        /* only starts inside the text */
            s = r ? (b[i + ws] >> r) | (b[i + ws + 1u] << (64u - r)) : b[i + ws];
            cnt += (uint64_t)popcount64(a & s);
        }
        W[m] = (double)cnt;
    }
}

size_t insight_keep_rune_aligned(const xstream *X, dict_hits *h)
{
    size_t i, o = 0;
    if (!X || !h || !h->v || X->lmode != LET_RUNES29 || !X->text_src) return 0;
    for (i = 0; i < h->n; i++)
        if (xstream_window_aligned(X, h->v[i].pos, h->v[i].len)) h->v[o++] = h->v[i];
    i = h->n - o;
    h->n = o;
    return i;
}

void insight_stream_windows(const xstream *X, uint32_t maxw, double *W)
{
    uint64_t *b;
    uint32_t m;
    if (!W) return;
    if (maxw > 255u) maxw = 255u;
    for (m = 0; m <= maxw; m++) W[m] = 0.0;
    if (!X || !X->text) return;
    if (X->lmode != LET_RUNES29 || !X->text_src || !(b = rb_of_stream(X, maxw))) {
        dict_letter_windows(X->text, X->text_len, X->cyclic, maxw, W);
        return;
    }
    rb_windows(b, X->text_len, maxw, W);
    free(b);
}

/* hits of a surrogate text under the stats filter (same as the observed count); with rune boundaries only the hits
   that start and end on them (runes29) */
static bool count_hits(const dict *D, const char *t, uint64_t len, bool cyclic, uint32_t min_len, uint8_t mask,
                       const uint64_t *rb, double *n, volatile const int *cancel)
{
    dict_hits h;
    size_t i, c = 0;
    memset(&h, 0, sizeof h);
    if (dict_search_ex(D, t, len, cyclic, min_len, mask, &h, cancel) != GFX_OK) {   /* a cancel too: false */
        dict_hits_free(&h);
        return false;
    }
    if (!rb) c = h.n;
    else
        for (i = 0; i < h.n; i++)
            if (rb_aligned(rb, len, cyclic, h.v[i].pos, h.v[i].len)) c++;
    *n = (double)c;
    dict_hits_free(&h);
    return true;
}

/* gcd for the affine planet permutations */
static uint64_t gcd64(uint64_t a, uint64_t b)
{
    while (b) {
        const uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* runes29: the SPEC 7.4 expectation over rune-aligned windows only. dict_stats_compute counted every letter window;
 * under the i.i.d. letter model the expectation of length m is (windows of m letters) x (sum over the words of
 * prod f), so each length is rescaled by aligned / all windows (lengths >= 32 share the bucket of 32). */
static void rune_expected(const xstream *X, dict_stats *out)
{
    double Wa[DICT_MAXLEN_STATS + 1], Wl[DICT_MAXLEN_STATS + 1];
    uint64_t *b = rb_of_stream(X, DICT_MAXLEN_STATS);
    uint32_t m;
    if (!b) return;
    Wa[0] = 0.0;
    rb_windows(b, X->text_len, DICT_MAXLEN_STATS, Wa);
    free(b);
    dict_letter_windows(X->text, X->text_len, X->cyclic, DICT_MAXLEN_STATS, Wl);
    out->expected_total = 0.0;
    for (m = 1; m <= DICT_MAXLEN_STATS; m++) {
        out->expected_by_len[m] = Wl[m] > 0.0 ? out->expected_by_len[m] * (Wa[m] / Wl[m]) : 0.0;
        out->expected_total += out->expected_by_len[m];
    }
    out->poisson_p = dict_poisson_tail(out->expected_total, (uint64_t)out->observed_total);
}

void insight_stream_stats(const xstream *X, const dict *D, uint32_t min_len, uint8_t lang_mask,
                          const dict_hits *hits, uint32_t shuffles, uint64_t seed, dict_stats *out)
{
    insight_stream_stats_ex(X, D, min_len, lang_mask, hits, shuffles, seed, out, NULL);
}

void insight_stream_stats_ex(const xstream *X, const dict *D, uint32_t min_len, uint8_t lang_mask,
                             const dict_hits *hits, uint32_t shuffles, uint64_t seed, dict_stats *out,
                             volatile const int *cancel)
{
    const bool runes = X && X->lmode == LET_RUNES29;
    const bool micro = X && X->kind == XS_MICRO && X->n >= 3 && X->per_planet == X->n * (X->n - 1u) / 2u * (X->n * (X->n - 1u) / 2u);
    uint8_t *code = NULL, *blk = NULL, *neg = NULL;
    uint16_t *cls = NULL;
    uint32_t *rep = NULL, T = 0, R = 1, K = 0;
    uint64_t *amap = NULL, *srb = NULL;
    char *text = NULL;
    uint64_t B = 0, i, rng = seed ^ 0x5EED5EED0D1C7ull;
    double mean = 0.0, m2 = 0.0;
    uint32_t done = 0, s;
    size_t srb_words = 0;
    dict_hits aligned;

    if (!out) return;
    memset(&aligned, 0, sizeof aligned);
    if (cancel && *cancel) {
        memset(out, 0, sizeof *out);
        out->cancelled = true;
        return;
    }
    if (!X || !X->text) {
        dict_stats_compute(D, NULL, 0, false, min_len, lang_mask, hits, 0, seed, out);
        return;
    }
    code = stream_codes(X);
    if (code && X->cyclic) {
        T = stream_period(X, code);
        if (T) R = X->planets / T;
    }
    if (!runes && !micro && R == 1) {     /* no structure the letter shuffle misses */
        free(code);
        dict_stats_compute_ex(D, X->text, X->text_len, X->cyclic, min_len, lang_mask, hits, shuffles, seed, out, cancel);
        out->period_reps = 1;
        return;
    }
    if (runes && hits && X->text_src && hits->n) {
        /* only words that start and end on rune boundaries count (a runic reader takes whole runes) */
        aligned.v = (dict_hit *)malloc(sizeof(dict_hit) * hits->n);
        if (aligned.v) {
            aligned.cap = hits->n;
            for (i = 0; i < hits->n; i++)
                if (xstream_window_aligned(X, hits->v[i].pos, hits->v[i].len)) aligned.v[aligned.n++] = hits->v[i];
            hits = &aligned;
        }
    }
    dict_stats_compute_ex(D, X->text, X->text_len, X->cyclic, min_len, lang_mask, hits, 0, seed, out, cancel);
    if (out->cancelled) goto done;
    if (runes && X->text_src) rune_expected(X, out);
    out->period_reps = R;
    out->null_kind = micro ? DICT_NULL_MINOR_CLASSES : runes ? DICT_NULL_RUNES : DICT_NULL_LETTERS_PERIOD;
    if (!shuffles || !D || !code || out->letters == 0) goto done;
    if (runes) {
        /* the rune boundaries of each surrogate text (its words must not cut a rune either) */
        srb_words = rb_words(X->text_len, RB_MAXW);
        srb = (uint64_t *)malloc(sizeof(uint64_t) * srb_words);
        if (!srb) goto done;
    }

    /* one block = one period (T planets) or the whole stream: B values; surrogates repeat it R times */
    if (!T) T = X->planets;
    B = (uint64_t)T * X->per_planet;
    blk = (uint8_t *)malloc((size_t)B);
    text = (char *)malloc((size_t)X->text_len + 1);
    if (!blk || !text) goto done;
    if (micro) {
        const uint32_t per = X->per_planet;
        cls = (uint16_t *)malloc(sizeof(uint16_t) * per);
        neg = (uint8_t *)malloc(per);
        rep = (uint32_t *)malloc(sizeof(uint32_t) * 2u * per);
        amap = (uint64_t *)malloc(sizeof(uint64_t) * 2u * per);
        if (!cls || !neg || !rep || !amap) goto done;
        K = micro_classes(X->n, cls, neg, rep);
        if (!K) goto done;
        if (X->F && X->F->p == 2)                     /* -m = m: every member shows the representative's letter */
            for (s = 0; s < per; s++) neg[s] = 0;
    }
    for (s = 0; s < shuffles; s++) {
        uint64_t pos = 0, r;
        double x, dlt;
        if (cancel && *cancel) {
            out->cancelled = true;                    /* between shuffles: the numbers so far are not valid */
            goto done;
        }
        if (micro) {
            /* class c of surrogate planet j comes from planet a_c j + b_c (mod T), gcd(a_c, T) = 1: a permutation of
             * the planets per class; a + and a - member read the source planet's + and - representatives */
            const uint32_t per = X->per_planet;
            uint32_t c, j;
            for (c = 0; c < K; c++) {
                uint64_t a = 1;
                if (T > 1)
                    do a = 1u + gfx_rand_below(&rng, T - 1u); while (gcd64(a, T) != 1u);
                amap[2 * c] = a;
                amap[2 * c + 1] = T > 1 ? gfx_rand_below(&rng, T) : 0u;
            }
            for (j = 0; j < T; j++)
                for (i = 0; i < per; i++) {
                    const uint32_t c2 = cls[i];
                    const uint64_t src = (amap[2 * c2] * j + amap[2 * c2 + 1]) % T;
                    uint32_t from = rep[2u * c2 + neg[i]];
                    if (from == UINT32_MAX) from = rep[2u * c2];          /* cannot happen: slot i itself qualifies */
                    blk[(uint64_t)j * per + i] = code[src * per + from];
                }
        } else {
            /* Fisher-Yates over the block's values (runes) or its letters ('.' of mod26-a1 stays in place) */
            uint64_t *idx = NULL, nl = 0;
            memcpy(blk, code, (size_t)B);
            if (runes) {
                for (i = B; i > 1; i--) {
                    const uint64_t jj = gfx_rand_below(&rng, i);
                    const uint8_t t = blk[i - 1];
                    blk[i - 1] = blk[jj];
                    blk[jj] = t;
                }
            } else {
                idx = (uint64_t *)malloc(sizeof(uint64_t) * (size_t)B);
                if (!idx) goto done;
                for (i = 0; i < B; i++)
                    if (blk[i] >= 'A' && blk[i] <= 'Z') idx[nl++] = i;
                for (i = nl; i > 1; i--) {
                    const uint64_t jj = gfx_rand_below(&rng, i);
                    const uint8_t t = blk[idx[i - 1]];
                    blk[idx[i - 1]] = blk[idx[jj]];
                    blk[idx[jj]] = t;
                }
                free(idx);
            }
        }
        /* letters of the block, repeated R times (the permutations keep the multiset, so the length is unchanged) */
        if (srb) memset(srb, 0, sizeof(uint64_t) * srb_words);
        for (r = 0; r < R; r++)
            for (i = 0; i < B; i++) {
                if (runes) {
                    const char *t = rune_latin(blk[i]);
                    if (srb && pos < X->text_len) rb_set(srb, pos);     /* this rune starts here */
                    while (*t && pos < X->text_len) text[pos++] = *t++;
                } else if (pos < X->text_len) {
                    text[pos++] = (char)blk[i];
                }
            }
        if (pos != X->text_len) goto done;            /* cannot happen; never compare streams of other lengths */
        text[pos] = '\0';
        if (srb) rb_finish(srb, pos, RB_MAXW, X->cyclic);
        if (!count_hits(D, text, pos, X->cyclic, min_len, lang_mask, srb, &x, cancel)) {
            if (cancel && *cancel) out->cancelled = true;
            goto done;
        }
        dlt = x - mean;
        mean += dlt / (double)(done + 1u);
        m2 += dlt * (x - mean);
        done++;
    }
    out->shuffles = done;
    out->shuffle_mean = mean;
    out->shuffle_sd = done > 1 ? sqrt(m2 / (double)(done - 1u)) : 0.0;
    out->z_shuffle = out->shuffle_sd > 0.0 ? (out->observed_total - mean) / out->shuffle_sd : 0.0;
done:
    free(code);
    free(blk);
    free(text);
    free(cls);
    free(neg);
    free(rep);
    free(amap);
    free(srb);
    free(aligned.v);
}

double insight_random_ioc(const xstream *X)
{
    /* values uniform on [lo, q) (DET: determinants of planets are nonzero, lo = 1); letter of v by the mapping */
    const gf_field *F = X ? X->F : NULL;
    const uint64_t lo = (X && X->kind == XS_DET) ? 1u : 0u;
    double s = 0.0;
    uint32_t i;
    if (!F || F->q == 0 || F->q > (1ull << 40)) {
        /* q >= 2^40: residues mod 26 / 29 are uniform to within 1e-10 */
        if (!X || X->lmode != LET_RUNES29) return 1.0 / 26.0;
    }
    if (X->lmode == LET_RUNES29) {
        double g[29], lf[26], tot = 0.0;
        uint32_t r;
        memset(lf, 0, sizeof lf);
        for (r = 0; r < 29u; r++) {
            if (F && F->q && F->q <= (1ull << 40)) {
                const uint64_t n = F->q - lo, first = lo % 29u;
                const uint64_t off = (r + 29u - (uint32_t)first) % 29u;   /* rune r first appears at lo + off */
                g[r] = off < n ? (double)((n - off - 1u) / 29u + 1u) / (double)n : 0.0;
            } else {
                g[r] = 1.0 / 29.0;
            }
        }
        for (r = 0; r < 29u; r++) {
            const char *t = rune_latin(r);
            for (; *t; t++) {
                lf[*t - 'A'] += g[r];
                tot += g[r];
            }
        }
        if (tot <= 0.0) return 1.0 / 26.0;
        for (i = 0; i < 26u; i++) s += (lf[i] / tot) * (lf[i] / tot);
        return s;
    }
    {
        /* mod26: letter v mod 26 for v in [lo, q); mod26-a1: letter (v - 1) mod 26 for v in [max(lo,1), q) */
        const uint64_t a = (X->lmode == LET_MOD26_A1) ? (lo ? lo : 1u) : lo, n = F->q - a;
        if (n == 0) return 1.0 / 26.0;
        for (i = 0; i < 26u; i++) {
            const uint64_t base = (X->lmode == LET_MOD26_A1) ? a - 1u : a;   /* letter index of value a */
            const uint64_t off = (i + 26u - (uint32_t)(base % 26u)) % 26u;
            const double c = off < n ? (double)((n - off - 1u) / 26u + 1u) : 0.0;
            s += (c / (double)n) * (c / (double)n);
        }
        return s;
    }
}

bool insight_word_notable(const dict_stats *st, uint32_t len)
{
    const uint32_t b = len < DICT_MAXLEN_STATS ? len : DICT_MAXLEN_STATS;
    if (!st || len == 0) return false;
    return st->expected_by_len[b] < 0.01;
}

/* ---------------------------------------------------------------- word statistics -------------------------- */

/* Verdict for each stream. The numbers are SPEC 7.4's; the wording is this module's:
 *   per period     a loop whose stream repeats exactly R times per lap (a symmetric copy with lambda^2 = 1, or the
 *                  DET block structure) contains every word R times: counts are judged per period (obs / R against
 *                  lambda / R), and a z from a plain letter shuffle (which destroys the period) is divided by sqrt(R);
 *   expectation    lambda = the SPEC 7.4 i.i.d. expectation, except for MICRO and runes29 streams, whose letters are
 *                  not independent (see insight_stream_stats): there lambda = the mean of the structure-aware
 *                  baseline, and without that baseline no verdict is given;
 *   chain spread   the streams of different chains scatter around any shuffle baseline by a few percent more than the
 *                  shuffles do (a chain's planets share its invariants, e.g. J in characteristic 2, SPEC 5); over 300
 *                  random GF(256) 4x4 starts the excess was 2 % (ROW), 9 % (DET) and 3.4 % (MICRO) of the mean. That
 *                  spread is added to the variance: z = (obs - mean) / sqrt(sd^2 + (f mean)^2), and for lambda >= 25
 *                  the tails are normal with variance lambda + (f lambda)^2 (Poisson tails below). Without it about 15 %
 *                  of random MICRO loops got a "fewer" or "more" verdict;
 *   small counts   z is used only with at least 5 hits per period both observed and on average in the baseline (a
 *                  normal score of 1 hit against 0.05 +- 0.22 means nothing); otherwise the tails decide:
 *   more           P(X >= obs) < 0.001 (and z > 3 if usable): striking; P(X >= obs) < 0.01, or z > 2 with
 *                  P(X >= obs) < 0.05: somewhat more;
 *   fewer          obs < lambda and z < -2 (if usable) or P(X <= obs) < 0.01.
 * The index of coincidence is compared with the stream's own random baseline (insight_random_ioc): with few distinct
 * letters (GF(13), runes29) random letters have a much larger IoC than 1/26, and the language values do not apply. */
static const double CHAIN_SPREAD[XS_COUNT] = {0.02, 0.09, 0.034};   /* ROW, DET, MICRO: see above */

/* the numbers behind a verdict (ins_stats and insight_stream_judgement); fallback_reps: the repetition known from the
 * DET block structure when the stream itself is not given (0 = none) */
static void judge_stream(const xstream *xk, int k, uint32_t n, const dict_stats *S, double fallback_reps,
                         insight_judgement *J)
{
    const bool runes = xk && xk->lmode == LET_RUNES29;
    const bool micro = (k == XS_MICRO && n >= 3);
    const bool aware = S->null_kind != DICT_NULL_LETTERS;
    const bool have_z = S->shuffles > 1 && S->shuffle_sd > 0.0;
    double reps = 1.0, lam, obs, mean_p, z = S->z_shuffle;
    uint64_t obs_k;
    memset(J, 0, sizeof *J);
    J->judged = !(micro || runes) || (aware && have_z);
    J->random_ioc = xk ? insight_random_ioc(xk) : 1.0 / 26.0;
    J->chain_spread = (k >= 0 && k < XS_COUNT) ? CHAIN_SPREAD[k] : 0.0;
    /* exact repetition: from the stats (insight_stream_stats), else from the stream, else DET's block structure */
    if (S->period_reps > 1) {
        reps = (double)S->period_reps;
    } else if (S->period_reps == 0) {
        if (xk && xk->cyclic) {
            uint8_t *code = stream_codes(xk);
            const uint32_t T = stream_period(xk, code);
            free(code);
            if (T) reps = (double)(xk->planets / T);
        } else if (!xk && fallback_reps > 1.0) {
            reps = fallback_reps;
        }
    }
    J->baseline_mean = (micro || runes) && aware && have_z;
    lam = J->baseline_mean ? S->shuffle_mean : S->expected_total;
    lam /= reps;
    obs = S->observed_total / reps;
    mean_p = S->shuffle_mean / reps;
    obs_k = (uint64_t)floor(obs + 0.5);
    if (have_z) {
        /* shuffle sd per period: a period-aware baseline repeats its block (sd scales with R), a plain letter shuffle
         * of a periodic stream does not (sd scales with sqrt(R)) */
        const double sd_p = S->shuffle_sd / (aware ? reps : sqrt(reps)), sys = J->chain_spread * mean_p;
        z = (obs - mean_p) / sqrt(sd_p * sd_p + sys * sys);
    }
    if (lam >= 25.0) {
        /* large counts: normal tails with the Poisson variance plus the chain-to-chain spread */
        const double sys = J->chain_spread * lam, zl = (obs - lam) / sqrt(lam + sys * sys);
        J->p_more = 0.5 * erfc(zl / sqrt(2.0));
        J->p_less = 0.5 * erfc(-zl / sqrt(2.0));
        J->normal_tails = true;
    } else {
        J->p_more = dict_poisson_tail(lam, obs_k);
        J->p_less = 1.0 - dict_poisson_tail(lam, obs_k + 1u);
    }
    J->reps = reps;
    J->observed = obs;
    J->expected = lam;
    J->have_z = have_z;
    J->z = z;
    J->z_ok = have_z && obs >= 5.0 && mean_p >= 5.0;
    if (!J->judged) J->verdict = INSV_NOT_JUDGED;
    else if (J->p_more < 0.001 && (!J->z_ok || z > 3.0)) J->verdict = INSV_MORE;
    else if (J->p_more < 0.01 || (J->z_ok && z > 2.0 && J->p_more < 0.05)) J->verdict = INSV_SOMEWHAT_MORE;
    else if (obs < lam && (J->z_ok ? z < -2.0 : J->p_less < 0.01)) J->verdict = INSV_FEWER;
    else J->verdict = INSV_CHANCE;
    /* the IoC of ONE period: a stream that repeats R times has every letter count R times, which inflates the IoC of
     * the lap (sum n_i^2 = R^2 sum m_i^2); IoC N (N - 1) + N = sum n_i^2 gives the period's counts back */
    J->ioc = S->ioc;
    if (reps > 1.0 && S->letters > 1) {
        const double N = (double)S->letters, M = N / reps;
        if (M > 1.0) {
            const double sum_m2 = (S->ioc * N * (N - 1.0) + N) / (reps * reps);
            J->ioc = (sum_m2 - M) / (M * (M - 1.0));
        }
    }
    /* the language values apply only to letters that could be language: mod26 over a large field, and never to MICRO,
     * whose minors are tied within a planet (SPEC 4.3: equal or opposite classes) */
    J->language_ioc = fabs(J->random_ioc - 1.0 / 26.0) <= 0.004 && !micro;
    /* an IoC near English / German also needs the letter profile of that language (chi2 per letter, the same for one
     * period as for the lap): a chain confined to a subfield, or one rich in zeros, has a language-like IoC from a few
     * frequent letters, not from language */
    J->profile_en = S->letters > 0 && S->chi2_en / (double)S->letters <= 0.5;
    J->profile_de = S->letters > 0 && S->chi2_de / (double)S->letters <= 0.5;
}

void insight_stream_judgement(const xstream *X, int kind, uint32_t n, const dict_stats *S, insight_judgement *out)
{
    if (!out) return;
    if (!S) {
        memset(out, 0, sizeof *out);
        return;
    }
    judge_stream((X && X->text) ? X : NULL, kind, n, S, 0.0, out);
}

uint32_t insight_micro_classes(uint32_t n, uint16_t *cls, uint8_t *neg, uint32_t *rep)
{
    if (n < 2 || n > MAT_MAX_N || !cls || !neg || !rep) return 0;
    return micro_classes(n, cls, neg, rep);
}

static void ins_stats(const ictx *X, const xstream *xs, const dict_stats *st, insights *out)
{
    int k;
    bool micro_note = false, runes_note = false;
    for (k = 0; k < XS_COUNT; k++) {
        const dict_stats *S = &st[k];
        const xstream *xk = (xs && xs[k].text) ? &xs[k] : NULL;
        const bool runes = xk && xk->lmode == LET_RUNES29;
        const bool micro = (k == XS_MICRO && X->n >= 3);
        const bool aware = S->null_kind != DICT_NULL_LETTERS;
        const bool have_z = S->shuffles > 1 && S->shuffle_sd > 0.0;
        const double r_ioc = xk ? insight_random_ioc(xk) : 1.0 / 26.0;
        double reps, lam, obs, z, p_more;
        insight_level lv = INS_INFO;
        insight_judgement J;
        const char *verdict, *near;
        char ob[32], ex[32], zs[112], sm[32], sd[32], io[220], pp[48], cov[200];
        if (S->text_len == 0) continue;
        cov[0] = '\0';
        if (xk && X->C && xk->planets < X->C->count) {
            /* the stream (so every count of this verdict) stops early to keep memory bounded: the verdict itself says
             * which planets it covers, and so does its toast (the first sentence) */
            char c1[32], c2[32], c3[32];
            snprintf(cov, sizeof cov, " (planets %s..%s of %s only: the rest is not searched, to bound memory)",
                     fmt_u64(xk->first_planet, c1, sizeof c1), fmt_u64((uint64_t)xk->first_planet + xk->planets - 1u, c2, sizeof c2),
                     fmt_u64(X->C->count, c3, sizeof c3));
        }
        judge_stream(xk, k, X->n, S,
                     (k == XS_DET && X->det_found && X->det_period < X->C->loop_len) ? (double)(X->C->loop_len / X->det_period)
                                                                                    : 0.0,
                     &J);
        reps = J.reps;
        lam = J.expected;
        obs = J.observed;
        z = J.z;
        p_more = J.p_more;
        switch (J.verdict) {
        case INSV_NOT_JUDGED: verdict = "not judged (this stream needs the baseline that keeps its structure)"; break;
        case INSV_MORE:
            lv = reps > 1.0 ? INS_NOTABLE : INS_STRIKING;
            verdict = "more hits than chance (statistically significant; still not evidence of a message)";
            break;
        case INSV_SOMEWHAT_MORE: lv = INS_NOTABLE; verdict = "somewhat more hits than chance"; break;
        case INSV_FEWER: verdict = "fewer hits than chance"; break;
        default: verdict = "consistent with chance"; break;
        }
        fmt_u64((uint64_t)S->observed_total, ob, sizeof ob);
        fmt_real(lam * reps, ex, sizeof ex);
        if (have_z)
            snprintf(zs, sizeof zs, "; %sshuffle %s +- %s, z = %+.1f",
                     S->null_kind == DICT_NULL_MINOR_CLASSES ? "minor-class " : S->null_kind == DICT_NULL_RUNES ? "rune " : "",
                     fmt_real(S->shuffle_mean, sm, sizeof sm), fmt_real(S->shuffle_sd, sd, sizeof sd), z);
        else
            zs[0] = '\0';
        if (lam >= 25.0)
            snprintf(pp, sizeof pp, "p%s = %.2g with %.3g%% chain spread", reps > 1.0 ? " per period" : "", p_more, 100.0 * CHAIN_SPREAD[k]);
        else
            snprintf(pp, sizeof pp, "%s = %.2g", reps > 1.0 ? "Poisson p per period" : "Poisson p", p_more);
        if (J.language_ioc) {
            const double v = J.ioc, dr = fabs(v - r_ioc), de = fabs(v - 0.066), dd = fabs(v - 0.076);
            if (v > 0.09) near = "above both languages (a few letters dominate)";
            else if (v < 0.83 * r_ioc) near = "flatter than random letters";
            else if (dr <= de && dr <= dd) near = "closest to random letters";
            else if (de <= dd) near = J.profile_en ? "closest to English" : "near the English value, but the letter profile is not English: "
                                                                            "a skew from the structure, not language";
            else near = J.profile_de ? "closest to German" : "near the German value, but the letter profile is not German: a skew "
                                                             "from the structure, not language";
            snprintf(io, sizeof io, "IoC %.4f%s (random %.4f, EN 0.066, DE 0.076): %s", v, reps > 1.0 ? " per period" : "",
                     r_ioc, near);
        } else if (micro) {
            const double q = J.ioc / r_ioc;
            near = q > 1.15 ? "above random" : q < 0.87 ? "flatter than random" : "close to random";
            snprintf(io, sizeof io, "IoC %.4f%s vs %.4f for random values: %s; a circulant's minors are tied (SPEC 4.3): "
                     "structure, not language", J.ioc, reps > 1.0 ? " per period" : "", r_ioc, near);
        } else {
            const double q = J.ioc / r_ioc;
            near = q > 1.15 ? "above random" : q < 0.87 ? "flatter than random" : "close to random";
            snprintf(io, sizeof io, "IoC %.4f%s vs %.4f for random values in this alphabet (language values do not apply): %s",
                     J.ioc, reps > 1.0 ? " per period" : "", r_ioc, near);
        }
        if (S->letters < 100)
            insights_add(out, lv, INSK_STATS, UINT32_MAX,
                         "%s stream%s: %s word hit%s vs %s expected by chance (%s%s): %s. Short stream (%llu letter%s): "
                         "letter statistics are not meaningful.", SNAME[k], cov, ob, plural((uint64_t)S->observed_total), ex,
                         pp, zs, verdict, (unsigned long long)S->letters, plural(S->letters));
        else
            insights_add(out, lv, INSK_STATS, UINT32_MAX,
                         "%s stream%s: %s word hit%s vs %s expected by chance (%s%s): %s. %s; best Caesar shift EN %d, "
                         "DE %d.", SNAME[k], cov, ob, plural((uint64_t)S->observed_total), ex, pp, zs, verdict, io,
                         S->caesar_en, S->caesar_de);
        if (reps > 1.0) {
            char o1[32], e1[32], rp[32];
            insights_add(out, INS_INFO, INSK_STATS, UINT32_MAX,
                         "%s caveat: the stream repeats exactly %s times per lap, so every word occurs that often; per "
                         "period that is %s hit%s vs %s expected, and the verdict above is per period.", SNAME[k],
                         fmt_u64((uint64_t)reps, rp, sizeof rp), fmt_real(obs, o1, sizeof o1), obs == 1.0 ? "" : "s",
                         fmt_real(lam, e1, sizeof e1));
        }
        if (micro && !micro_note) {
            const uint32_t pairs = X->n * (X->n - 1u) / 2u, per = pairs * pairs;
            uint16_t *cls = (uint16_t *)malloc(sizeof(uint16_t) * per);
            uint8_t *neg = (uint8_t *)malloc(per);
            uint32_t *rep = (uint32_t *)malloc(sizeof(uint32_t) * 2u * per);
            uint32_t K = (cls && neg && rep) ? micro_classes(X->n, cls, neg, rep) : 0u, biggest = 0, c, s;
            char e1[32];
            micro_note = true;
            for (c = 0; c < K; c++) {
                uint32_t sz = 0;
                for (s = 0; s < per; s++) sz += cls[s] == c;
                if (sz > biggest) biggest = sz;
            }
            if (K)
                insights_add(out, INS_INFO, INSK_STATS, UINT32_MAX,
                             "Micro caveat: the %u minors of a %ux%u circulant take only %u distinct values per planet "
                             "(classes of up to %u equal minors%s, SPEC 4.3), so its letters are not independent: the "
                             "i.i.d. formula expects %s hits; %s", per, X->n, X->n, K, biggest,
                             X->F->p == 2 ? "" : " up to sign", fmt_real(S->expected_total, e1, sizeof e1),
                             aware && have_z ? "the verdict uses a shuffle that moves whole classes." :
                                               "no verdict without the class-preserving shuffle.");
            free(cls);
            free(neg);
            free(rep);
        }
        if (runes && !runes_note) {
            char e1[32];
            runes_note = true;
            insights_add(out, INS_INFO, INSK_STATS, UINT32_MAX,
                         "Runes caveat: rune letters come in fixed digraphs (TH EO NG OE AE IA EA) and never as K Q V Z, "
                         "and a word counts only on whole runes (OE D EA never reads OEDE), so the i.i.d. letter formula "
                         "(%s hits in the %s stream, rune-aligned windows) overstates chance; %s",
                         fmt_real(S->expected_total, e1, sizeof e1), SNAME[k],
                         aware && have_z ? "the verdicts use a shuffle of whole runes." :
                                           "no verdict without the rune-preserving shuffle.");
        }
    }
}

/* ---------------------------------------------------------------- notable words ---------------------------- */

typedef struct {
    uint32_t id;
    uint8_t stream;
    uint8_t wraps;
    uint16_t len;
    uint64_t pos;              /* first occurrence */
    uint32_t count;
    double expected;
} nword;

static int cmp_stream_id_pos(const void *a, const void *b)
{
    const nword *x = (const nword *)a, *y = (const nword *)b;
    if (x->stream != y->stream) return x->stream < y->stream ? -1 : 1;
    if (x->id != y->id) return x->id < y->id ? -1 : 1;
    if (x->pos != y->pos) return x->pos < y->pos ? -1 : 1;
    return 0;
}

static int cmp_rarity(const void *a, const void *b)
{
    const nword *x = (const nword *)a, *y = (const nword *)b;
    if (x->expected != y->expected) return x->expected < y->expected ? -1 : 1;
    if (x->len != y->len) return x->len > y->len ? -1 : 1;
    if (x->stream != y->stream) return x->stream < y->stream ? -1 : 1;
    return x->id < y->id ? -1 : (x->id > y->id ? 1 : 0);
}

static const char *lang_text(uint8_t langs)
{
    const bool en = (langs & (1u << LANG_EN)) != 0, de = (langs & (1u << LANG_DE)) != 0;
    if (en && de) return "EN+DE";
    if (en) return "EN";
    if (de) return "DE";
    return "user list";
}

/* letter frequencies of a text (when no statistics were given) */
static void text_freq(const char *t, uint64_t len, double f[26])
{
    uint64_t cnt[26], N = 0, i;
    int c;
    memset(cnt, 0, sizeof cnt);
    for (i = 0; i < len; i++) {
        const uint32_t x = (uint32_t)(unsigned char)t[i] - 65u;
        if (x <= 25u) cnt[x]++;
    }
    for (c = 0; c < 26; c++) N += cnt[c];
    for (c = 0; c < 26; c++) f[c] = N ? (double)cnt[c] / (double)N : 0.0;
}

static void ins_words(ictx *X, const xstream *xs, const dict *D, const dict_hits *hits, const dict_stats *st,
                      insights *out)
{
    nword *v = NULL;
    size_t total = 0, n = 0, i, cap;
    uint32_t reported = 0;
    int k;
    for (k = 0; k < XS_COUNT; k++) total += hits[k].n;
    if (total == 0) return;
    cap = total;
    v = (nword *)malloc(cap * sizeof *v);
    if (!v) return;
    /* 1. every hit, grouped by (stream, word) */
    for (k = 0; k < XS_COUNT; k++) {
        for (i = 0; i < hits[k].n; i++) {
            const dict_hit *h = &hits[k].v[i];
            nword *x;
            if (xs && !xstream_window_aligned(&xs[k], h->pos, h->len)) continue;   /* runes29: cuts a rune */
            x = &v[n++];
            x->id = h->id;
            x->stream = (uint8_t)k;
            x->wraps = h->wraps;
            x->len = h->len;
            x->pos = h->pos;
            x->count = 1;
            x->expected = 0.0;
        }
    }
    qsort(v, n, sizeof *v, cmp_stream_id_pos);
    /* 2. collapse runs and keep the notable words. Expected count of one word = (letter-only windows of its length)
     * x prod f (SPEC 7.4; mod26-a1 streams contain '.', which breaks words, so the windows are fewer than the text
     * length). Notable: no word of that length is expected even once in a hundred streams (insight_word_notable),
     * which implies the SPEC condition and avoids flagging every 5-letter hit of a long stream. */
    {
        size_t o = 0, r = 0;
        int last_stream = -1;
        double freq[26], W[256];
        uint64_t tlen = 0;
        bool cyclic = false, usable = false, have_w = false;
        while (r < n) {
            size_t e = r + 1;
            nword g = v[r];
            const char *word;
            if ((int)g.stream != last_stream) {
                last_stream = g.stream;
                usable = false;
                cyclic = xs ? xs[g.stream].cyclic : (X->C->status == CH_LOOP);
                if (st && st[g.stream].text_len) {
                    memcpy(freq, st[g.stream].letter_freq, sizeof freq);
                    tlen = st[g.stream].text_len;
                    usable = true;
                } else if (xs && xs[g.stream].text) {
                    text_freq(xs[g.stream].text, xs[g.stream].text_len, freq);
                    tlen = xs[g.stream].text_len;
                    usable = true;
                }
                have_w = xs && xs[g.stream].text;
                if (have_w) insight_stream_windows(&xs[g.stream], 255u, W);   /* runes29: rune-aligned windows */
            }
            while (e < n && v[e].stream == g.stream && v[e].id == g.id) e++;
            g.count = (uint32_t)(e - r);
            word = dict_word(D, g.id);
            if (usable && word) {
                if (have_w && g.len <= 255u)
                    g.expected = W[g.len] * dict_word_expected(freq, word, g.len, g.len, false);   /* x prod f */
                else
                    g.expected = dict_word_expected(freq, word, g.len, tlen, cyclic);
                if (st && st[g.stream].text_len ? insight_word_notable(&st[g.stream], g.len) : (g.len >= 6 || g.expected < 0.01))
                    v[o++] = g;
            }
            r = e;
        }
        n = o;
    }
    if (n == 0) {
        free(v);
        return;
    }
    for (i = 0; i < n; i++) X->notable[v[i].stream]++;
    qsort(v, n, sizeof *v, cmp_rarity);
    for (k = 0; k < XS_COUNT; k++) X->notable_planet[k] = UINT32_MAX;
    /* 3. report the rarest ones */
    for (i = 0; i < n; i++) {
        const nword *g = &v[i];
        uint32_t planet = UINT32_MAX, slot = 0, b;
        char where[64], ctx[120], e1[32];
        if (xs && xs[g->stream].text) xstream_locate(&xs[g->stream], g->pos, &planet, &slot);
        if (X->notable_planet[g->stream] == UINT32_MAX) X->notable_planet[g->stream] = planet;
        if (reported >= TOP_WORDS) continue;
        reported++;
        if (planet != UINT32_MAX)
            snprintf(where, sizeof where, " at planet %lld%s", rel(X->C, planet), g->wraps ? " (wrapping around the ring)" : "");
        else
            where[0] = '\0';
        ctx[0] = '\0';
        b = g->len < DICT_MAXLEN_STATS ? g->len : DICT_MAXLEN_STATS;
        if (st && st[g->stream].text_len)
            snprintf(ctx, sizeof ctx, " All %u%s-letter words in this stream: %u found vs %s expected.", b,
                     b == DICT_MAXLEN_STATS ? "+" : "", st[g->stream].observed_by_len[b],
                     fmt_real(st[g->stream].expected_by_len[b], e1, sizeof e1));
        insights_add(out, INS_NOTABLE, INSK_WORDS, planet,
                     "Word %s (%u letters, %s) in the %s stream%s: expected %.2g times by chance in this stream, found "
                     "%u.%s A hit alone is no evidence of a message (SPEC 7.4).", dict_word(D, g->id), g->len,
                     lang_text(dict_word_langs(D, g->id)), SNAME[g->stream], where, g->expected, g->count, ctx);
    }
    free(v);
}

/* ---------------------------------------------------------------- tips ------------------------------------- */

static void ins_tips(const ictx *X, insights *out)
{
    const chain_t *C = X->C;
    int k, best = -1;
    if (C->sym.found && C->sym.round > 0 && X->s + C->sym.round < C->count)
        insights_add(out, INS_INFO, INSK_TIP, X->s + C->sym.round,
                     "Tip: fly to planet %u and compare it with your start in the Planet tab: it is the same matrix up "
                     "to the symmetry above.", C->sym.round);
    if (C->status == CH_BLOCKED && C->rounds > 0)
        insights_add(out, INS_INFO, INSK_TIP, X->s + C->rounds,
                     "Tip: fly to planet %u, the dead planet, to see the singular matrix.%s", C->rounds,
                     (!C->back_root_found && (C->rule == RULE_INV || C->rule == RULE_INV_STRICT))
                         ? " Walking backwards finds the root where this chain begins (SPEC 3.3)." : "");
    for (k = 0; k < XS_COUNT; k++)
        if (X->notable[k] && (best < 0 || X->notable[k] > X->notable[best])) best = k;
    if (best >= 0)
        insights_add(out, INS_INFO, INSK_TIP, X->notable_planet[best],
                     "Tip: open the %s stream: it has the most notable words (%u; a word of their length is expected "
                     "less than once in a hundred such streams).", SNAME[best], X->notable[best]);
}

/* ================================================================================================
 * entry point
 * ============================================================================================== */

void insight_solar(const chain_t *C, const start_info *si, const xstream *xs, const dict *D,
                   const dict_hits *hits, const dict_stats *st, insights *out)
{
    ictx X;
    int k;
    if (!out || !C || !C->F || !C->rows || C->count == 0 || C->n == 0 || C->n > MAT_MAX_N ||
        C->start_index >= C->count)
        return;
    memset(&X, 0, sizeof X);
    X.C = C;
    X.F = C->F;
    X.n = C->n;
    X.w = C->F->w;
    X.s = C->start_index;
    for (k = 0; k < XS_COUNT; k++) X.notable_planet[k] = UINT32_MAX;

    ins_chain(&X, out);
    ins_symmetry(&X, out);
    ins_det(&X, xs, out);
    ins_jk(&X, out);
    ins_zero(&X, out);
    ins_mirror(&X, out);
    ins_size_notes(&X, out);
    if (si) ins_start(&X, si, out);
    if (st) ins_stats(&X, xs, st, out);
    if (hits && D) ins_words(&X, xs, D, hits, st, out);
    ins_tips(&X, out);
}
