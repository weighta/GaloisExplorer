/* test_core.c - self-contained test runner for the MGFE computational core (no test framework).
 *
 *   mgfe_tests [--quick] [--data DIR] [--only LIST] [--verbose]
 *
 *   --quick       skip the slow checks (chains longer than 30,000 rounds, big random sweeps, GPU batches)
 *   --data DIR    word lists for the dictionary tests (default: <exe dir>data)
 *   --only LIST   comma-separated sections to run: fields, chains, props, encode, dict, batch, literal
 *   --verbose     print extra information lines
 *
 * Every check prints one line: PASS, FAIL (with the mismatching values) or SKIP. Failure details of grouped
 * checks are printed just above their FAIL line, prefixed with "!". The exit code is the number of FAIL lines.
 *
 * Reference values come from docs/SPEC.md section 11 and from the trusted Python research code (gf256_chain.py,
 * circ_lab.py, six_e8b5.py, det_strings4.py, det_structure.py, jk_reference.json, research README section 3).
 * The fixture tables below were generated from those oracles (build/scratch_tests-cli/gen_fixtures.py) and agree
 * with every number quoted in the SPEC. Where the core can only be compared with itself, an independent
 * reference is used where practical: digit-level schoolbook arithmetic, Gaussian elimination written here,
 * a planet-by-planet replay of every chain, and brute-force string search.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <inttypes.h>

#include "gfx_common.h"
#include "gf.h"
#include "poly.h"
#include "mat.h"
#include "chain.h"
#include "encode.h"
#include "extrap.h"
#include "dict.h"
#include "numerology.h"
#include "insight.h"
#include "threads.h"
#include "batch.h"
#include "gpu.h"

#define LONG_CHAIN  30000u      /* --quick skips fixture chains longer than this */
#define BIG_PLANETS 1000000u    /* planet limit for fixture chains (longest fixture loop: 401,880 rounds) */
#define BIGW        72u         /* 64-bit words for p^k (p < 2^32, k <= 128: at most 64 words) */

/* ================================================================================================
 * 0. Infrastructure: reporting, memory, rows, independent reference arithmetic
 * ================================================================================================ */

typedef struct {
    int pass, fail, skip;
    bool quick, verbose;
    const char *only;
    const char *section;
    char data_dir[1024];
} tctx;

static void t_out(const tctx *T, const char *tag, const char *fmt, va_list ap)
{
    printf("%s [%s] ", tag, T->section ? T->section : "main");
    vprintf(fmt, ap);
    putchar('\n');
    fflush(stdout);
}

static bool t_check(tctx *T, bool ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    t_out(T, ok ? "PASS" : "FAIL", fmt, ap);
    va_end(ap);
    if (ok) T->pass++;
    else T->fail++;
    return ok;
}

static void t_skip(tctx *T, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    t_out(T, "SKIP", fmt, ap);
    va_end(ap);
    T->skip++;
}

static void t_info(const tctx *T, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    t_out(T, "    ", fmt, ap);
    va_end(ap);
}

/* A group = many small checks reported as one PASS/FAIL line; the first failures are shown in detail. */
#define TG_SHOWN 5
typedef struct {
    tctx *T;
    char name[256];
    uint64_t n, bad;
} tgroup;

static void tg_begin(tgroup *g, tctx *T, const char *fmt, ...)
{
    va_list ap;
    g->T = T;
    g->n = 0;
    g->bad = 0;
    va_start(ap, fmt);
    vsnprintf(g->name, sizeof g->name, fmt, ap);
    va_end(ap);
}

static bool tg_ok(tgroup *g, bool ok, const char *fmt, ...)
{
    g->n++;
    if (ok) return true;
    g->bad++;
    if (g->bad <= TG_SHOWN) {
        va_list ap;
        printf("  ! [%s] %s: ", g->T->section, g->name);
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
        putchar('\n');
        fflush(stdout);
    }
    return false;
}

static void tg_end(tgroup *g)
{
    if (g->n == 0) {
        t_skip(g->T, "%s (nothing was checked)", g->name);
        return;
    }
    if (g->bad == 0)
        t_check(g->T, true, "%s (%" PRIu64 " checks)", g->name, g->n);
    else
        t_check(g->T, false, "%s (%" PRIu64 " of %" PRIu64 " checks failed, first %s shown above)", g->name,
                g->bad, g->n, g->bad > TG_SHOWN ? "ones" : "all");
}

/* Message buffer collecting the mismatches of one composite check. */
typedef struct {
    char s[2048];
    size_t len;
    int bad;
} msgbuf;

static void mb_init(msgbuf *m)
{
    m->s[0] = 0;
    m->len = 0;
    m->bad = 0;
}

static void mb_add(msgbuf *m, const char *fmt, ...)
{
    va_list ap;
    int k;
    m->bad++;
    if (m->len + 16 >= sizeof m->s) return;
    k = snprintf(m->s + m->len, sizeof m->s - m->len, "%s", m->len ? "; " : " -- MISMATCH: ");
    if (k > 0) m->len += (size_t)k;
    if (m->len >= sizeof m->s) m->len = sizeof m->s - 1;
    va_start(ap, fmt);
    k = vsnprintf(m->s + m->len, sizeof m->s - m->len, fmt, ap);
    va_end(ap);
    if (k > 0) m->len += (size_t)k;
    if (m->len >= sizeof m->s) m->len = sizeof m->s - 1;
}

static void *xcalloc(size_t n, size_t sz)
{
    void *p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p) {
        fprintf(stderr, "FATAL: out of memory (%zu x %zu bytes)\n", n, sz);
        exit(255);
    }
    return p;
}

static gf_limb *el_new(const gf_field *F, size_t count)
{
    return (gf_limb *)xcalloc(count * F->w, sizeof(gf_limb));
}

#define EL(F, base, i) ((base) + (size_t)(i) * (F)->w)

static uint64_t el_u64(const gf_field *F, const gf_limb *a)
{
    uint64_t v = 0;
    if (!gf_to_u64(F, a, &v)) return UINT64_MAX;
    return v;
}

static void row_from_u64(const gf_field *F, uint32_t n, const uint64_t *v, gf_limb *row)
{
    for (uint32_t i = 0; i < n; i++) gf_from_u64(F, EL(F, row, i), v[i]);
}

static bool row_equal(const gf_field *F, uint32_t n, const gf_limb *a, const gf_limb *b)
{
    for (uint32_t i = 0; i < n; i++)
        if (!gf_equal(F, EL(F, a, i), EL(F, b, i))) return false;
    return true;
}

static bool row_is_u64(const gf_field *F, uint32_t n, const gf_limb *row, const uint64_t *v)
{
    for (uint32_t i = 0; i < n; i++)
        if (el_u64(F, EL(F, row, i)) != v[i]) return false;
    return true;
}

static void row_copy(const gf_field *F, uint32_t n, gf_limb *dst, const gf_limb *src)
{
    memcpy(dst, src, (size_t)n * F->w * sizeof(gf_limb));
}

static bool streq_ci(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return false;
        if (!x) return true;
    }
}

/* element as text: two hex digits for fields of at most 256 elements in characteristic 2, else gf_format style 0 */
static void el_text(const gf_field *F, const gf_limb *a, char *buf, size_t sz)
{
    if (F->p == 2 && F->q != 0 && F->q <= 256) snprintf(buf, sz, "%02X", (unsigned)el_u64(F, a));
    else gf_format(F, a, buf, sz, 0);
}

static const char *row_text(const gf_field *F, uint32_t n, const gf_limb *row, char *buf, size_t sz)
{
    size_t len = 0;
    char e[1600];
    if (sz == 0) return buf;
    buf[0] = 0;
    for (uint32_t i = 0; i < n && len + 1 < sz; i++) {
        int k;
        el_text(F, EL(F, row, i), e, sizeof e);
        k = snprintf(buf + len, sz - len, i ? " %s" : "%s", e);
        if (k < 0) break;
        len += (size_t)k;
        if (len >= sz) break;
    }
    return buf;
}

static const char *u64_list(const uint64_t *v, uint32_t n, bool hex, char *buf, size_t sz)
{
    size_t len = 0;
    if (sz == 0) return buf;
    buf[0] = 0;
    for (uint32_t i = 0; i < n && len + 1 < sz; i++) {
        int k = hex ? snprintf(buf + len, sz - len, i ? " %02" PRIX64 : "%02" PRIX64, v[i])
                    : snprintf(buf + len, sz - len, i ? " %" PRIu64 : "%" PRIu64, v[i]);
        if (k < 0) break;
        len += (size_t)k;
        if (len >= sz) break;
    }
    return buf;
}

static void el_rand(const gf_field *F, uint64_t *rng, gf_limb *r)
{
    uint32_t d[GF_MAX_K];
    for (uint32_t t = 0; t < F->k; t++) d[t] = (uint32_t)gfx_rand_below(rng, F->p);
    gf_from_digits(F, r, d);
}

static void el_rand_nonzero(const gf_field *F, uint64_t *rng, gf_limb *r)
{
    do el_rand(F, rng, r);
    while (gf_is_zero(F, r));
}

/* ---------- field construction ---------- */

static bool code_to_poly(uint32_t p, uint32_t k, uint64_t code, uint32_t *f)
{
    for (uint32_t i = 0; i <= k; i++) {
        f[i] = (uint32_t)(code % p);
        code /= p;
    }
    return code == 0 && f[k] == 1;
}

static int field_poly(gf_field *F, uint32_t p, uint32_t k, const uint32_t *f)
{
    memset(F, 0, sizeof *F);
    return gf_init(F, p, k, f);
}

static int field_code(gf_field *F, uint32_t p, uint32_t k, uint64_t code)
{
    uint32_t f[GF_MAX_K + 1];
    memset(F, 0, sizeof *F);
    if (!code_to_poly(p, k, code, f)) return GFX_ERR_ARG;
    return gf_init(F, p, k, f);
}

static int field_first(gf_field *F, uint32_t p, uint32_t k)
{
    uint32_t f[GF_MAX_K + 1];
    poly_iter it;
    memset(F, 0, sizeof *F);
    poly_iter_init(&it, p, k);
    if (!poly_iter_next(&it, f)) return GFX_ERR_ARG;
    return gf_init(F, p, k, f);
}

static int field_sampled(gf_field *F, uint32_t p, uint32_t k, uint64_t seed)
{
    uint32_t f[GF_MAX_K + 1];
    poly_sampler s;
    memset(F, 0, sizeof *F);
    poly_sampler_init(&s, p, k, seed);
    if (!poly_sampler_next(&s, f)) return GFX_ERR_ARG;
    return gf_init(F, p, k, f);
}

/* ---------- independent reference arithmetic on base-p digit vectors (constant term first) ---------- */

typedef struct {
    uint32_t p, k;
    uint32_t f[GF_MAX_K + 1];
} reff;

static void reff_init(reff *R, const gf_field *F)
{
    R->p = F->p;
    R->k = F->k;
    for (uint32_t i = 0; i <= F->k; i++) R->f[i] = F->irr[i];
}

/* Schoolbook product of two residues modulo the monic f. Every coefficient stays below p < 2^32, so each
 * 64-bit product fits and is reduced at once. The reduction uses x^k = -(f_0 + ... + f_{k-1} x^{k-1}),
 * folding the highest coefficient down first. */
static void ref_mul(const reff *R, const uint32_t *a, const uint32_t *b, uint32_t *out)
{
    const uint64_t p = R->p;
    const uint32_t k = R->k;
    uint64_t t[2 * GF_MAX_K];
    for (uint32_t i = 0; i + 1 < 2 * k; i++) t[i] = 0;
    for (uint32_t i = 0; i < k; i++) {
        if (!a[i]) continue;
        for (uint32_t j = 0; j < k; j++) t[i + j] = (t[i + j] + (uint64_t)a[i] * b[j] % p) % p;
    }
    for (uint32_t d = 2 * k - 2; d >= k && k > 1; d--) {
        uint64_t c = t[d];
        if (!c) continue;
        t[d] = 0;
        for (uint32_t i = 0; i < k; i++) t[d - k + i] = (t[d - k + i] + (p - c) * R->f[i] % p) % p;
    }
    for (uint32_t i = 0; i < k; i++) out[i] = (uint32_t)t[i];
}

static bool ref_equal(const reff *R, const uint32_t *a, const uint32_t *b)
{
    return memcmp(a, b, R->k * sizeof(uint32_t)) == 0;
}

static bool ref_is_one(const reff *R, const uint32_t *a)
{
    if (a[0] != 1) return false;
    for (uint32_t i = 1; i < R->k; i++)
        if (a[i]) return false;
    return true;
}

/* a^e, e given as little-endian 64-bit words */
static void ref_pow(const reff *R, const uint32_t *a, const uint64_t *e, uint32_t ew, uint32_t *out)
{
    uint32_t acc[GF_MAX_K], tmp[GF_MAX_K];
    bool started = false;
    memset(acc, 0, sizeof acc);
    acc[0] = 1;
    for (int wi = (int)ew - 1; wi >= 0; wi--)
        for (int b = 63; b >= 0; b--) {
            if (started) {
                ref_mul(R, acc, acc, tmp);
                memcpy(acc, tmp, R->k * sizeof(uint32_t));
            }
            if ((e[wi] >> b) & 1u) {
                ref_mul(R, acc, a, tmp);
                memcpy(acc, tmp, R->k * sizeof(uint32_t));
                started = true;
            }
        }
    memcpy(out, acc, R->k * sizeof(uint32_t));
}

/* p^k - delta as little-endian 64-bit words; returns the number of words */
static uint32_t big_pow_minus(uint32_t p, uint32_t k, uint32_t delta, uint64_t *out)
{
    uint32_t L[GF_MAX_K + 2];
    uint32_t nl = 1, nw;
    uint64_t borrow = delta;
    L[0] = 1;
    for (uint32_t i = 0; i < k; i++) {
        uint64_t carry = 0;
        for (uint32_t j = 0; j < nl; j++) {
            uint64_t v = (uint64_t)L[j] * p + carry;
            L[j] = (uint32_t)v;
            carry = v >> 32;
        }
        if (carry) L[nl++] = (uint32_t)carry;
    }
    for (uint32_t j = 0; j < nl && borrow; j++) {
        uint64_t v = L[j];
        if (v >= borrow) {
            L[j] = (uint32_t)(v - borrow);
            borrow = 0;
        } else {
            L[j] = (uint32_t)(v + 0x100000000ull - borrow);
            borrow = 1;
        }
    }
    nw = (nl + 1) / 2;
    for (uint32_t i = 0; i < nw && i < BIGW; i++)
        out[i] = (uint64_t)L[2 * i] | (2 * i + 1 < nl ? (uint64_t)L[2 * i + 1] << 32 : 0);
    return nw;
}

/* distinct prime factors of n by trial division (n < 2^44 or so in these tests) */
static uint32_t trial_primes(uint64_t n, uint64_t *pr)
{
    uint32_t c = 0;
    for (uint64_t d = 2; d * d <= n; d += (d == 2 ? 1 : 2))
        if (n % d == 0) {
            pr[c++] = d;
            while (n % d == 0) n /= d;
        }
    if (n > 1) pr[c++] = n;
    return c;
}

/* ---------- matrices, rounds and symmetries written independently of chain.c ---------- */

/* determinant of an m x m matrix (row-major, w limbs per entry) by Gaussian elimination */
static void my_det(const gf_field *F, uint32_t m, const gf_limb *src, gf_limb *det)
{
    const uint32_t w = F->w;
    gf_limb *A = el_new(F, (size_t)m * m), *inv = el_new(F, 1), *f = el_new(F, 1), *t = el_new(F, 1);
    memcpy(A, src, (size_t)m * m * w * sizeof(gf_limb));
    gf_set_one(F, det);
    for (uint32_t c = 0; c < m; c++) {
        uint32_t piv = c;
        while (piv < m && gf_is_zero(F, EL(F, A, (size_t)piv * m + c))) piv++;
        if (piv == m) {
            gf_set_zero(F, det);
            break;
        }
        if (piv != c) {
            for (uint32_t j = 0; j < m; j++) {
                gf_copy(F, t, EL(F, A, (size_t)c * m + j));
                gf_copy(F, EL(F, A, (size_t)c * m + j), EL(F, A, (size_t)piv * m + j));
                gf_copy(F, EL(F, A, (size_t)piv * m + j), t);
            }
            gf_neg(F, det, det);
        }
        gf_mul(F, det, det, EL(F, A, (size_t)c * m + c));
        gf_inv(F, inv, EL(F, A, (size_t)c * m + c));
        for (uint32_t r = c + 1; r < m; r++) {
            if (gf_is_zero(F, EL(F, A, (size_t)r * m + c))) continue;
            gf_mul(F, f, EL(F, A, (size_t)r * m + c), inv);
            for (uint32_t j = c; j < m; j++) {
                gf_mul(F, t, f, EL(F, A, (size_t)c * m + j));
                gf_sub(F, EL(F, A, (size_t)r * m + j), EL(F, A, (size_t)r * m + j), t);
            }
        }
    }
    free(A);
    free(inv);
    free(f);
    free(t);
}

/* One forward round of `rule` (SPEC 3.1): out = E(I(row)). false if row is singular.
 * *zero: the matrix inverse contained a 0 entry (a zero-inversion event for the inverting rules). */
static bool my_round(const gf_field *F, uint32_t n, chain_rule rule, const gf_limb *row, gf_limb *out, bool *zero,
                     gf_limb *scratch)
{
    *zero = false;
    if (!circ_inverse_row(F, n, row, out, scratch)) return false;
    for (uint32_t j = 0; j < n; j++) {
        gf_limb *e = EL(F, out, j);
        if (gf_is_zero(F, e)) {
            *zero = true;
            continue;
        }
        if (rule == RULE_FROB) {
            gf_frobenius(F, e, e);
        } else if (rule == RULE_INV_FROB) {
            gf_inv(F, e, e);
            gf_frobenius(F, e, e);
        } else {
            gf_inv(F, e, e);
        }
    }
    return true;
}

static uint32_t gcd_u32(uint32_t a, uint32_t b)
{
    while (b) {
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* g * a with g = lambda * Frob^frob * mult_a * rot^rot, applied in the order documented in chain.h.
 * conv 0: (mult_a c)_j = c_{a j mod n} (SPEC 3.5 "c_j -> c_{a j}"); conv 1: (mult_a c)_{a j} = c_j.
 * The two readings agree whenever a^2 = 1 mod n (always for n = 3, 4, 6). */
static bool sym_apply(const gf_field *F, uint32_t n, const chain_symcopy *g, int conv, const gf_limb *a, gf_limb *out)
{
    gf_limb *f, *m;
    uint32_t ainv = 0, rot;
    if (g->mult == 0 || gcd_u32(g->mult % n, n) != 1) return false;
    for (uint32_t x = 1; x < n + 1; x++)
        if ((uint64_t)x * g->mult % n == 1 % n) {
            ainv = x % n;
            break;
        }
    f = el_new(F, n);
    m = el_new(F, n);
    for (uint32_t j = 0; j < n; j++) {
        gf_copy(F, EL(F, f, j), EL(F, a, j));
        for (uint32_t t = 0; t < g->frob; t++) gf_frobenius(F, EL(F, f, j), EL(F, f, j));
    }
    for (uint32_t j = 0; j < n; j++) {
        uint32_t src = conv == 0 ? (uint32_t)((uint64_t)g->mult * j % n) : (uint32_t)((uint64_t)ainv * j % n);
        gf_copy(F, EL(F, m, j), EL(F, f, src));
    }
    rot = g->rot % n;
    for (uint32_t j = 0; j < n; j++) gf_mul(F, EL(F, out, j), g->lambda, EL(F, m, (j + n - rot) % n));
    free(f);
    free(m);
    return true;
}

static bool sym_consistent(const gf_field *F, uint32_t n, const chain_symcopy *g, const gf_limb *a, const gf_limb *b)
{
    gf_limb *t = el_new(F, n);
    bool ok = false;
    for (int conv = 0; conv < 2 && !ok; conv++)
        if (sym_apply(F, n, g, conv, a, t) && row_equal(F, n, t, b)) ok = true;
    free(t);
    return ok;
}

/* J, K, R, u from the SPEC 5.1 formulas; false when undefined */
static bool my_jk(const gf_field *F, const gf_limb *c, gf_limb *J, gf_limb *K, gf_limb *R, gf_limb *u)
{
    const uint32_t w = F->w;
    gf_limb *t = el_new(F, 8);
    gf_limb *p = t, *q = t + w, *v = t + 2 * w, *x = t + 3 * w, *y = t + 4 * w, *Ri = t + 5 * w;
    bool ok = false;
    if (F->p != 2) goto done;
    gf_add(F, p, EL(F, c, 0), EL(F, c, 2));
    gf_add(F, q, EL(F, c, 1), EL(F, c, 3));
    if (gf_is_zero(F, p) || gf_is_zero(F, q)) goto done;
    gf_mul(F, x, EL(F, c, 0), EL(F, c, 2)); /* u = c0 c2 / p^2 */
    gf_sqr(F, y, p);
    gf_inv(F, y, y);
    gf_mul(F, u, x, y);
    gf_mul(F, x, EL(F, c, 1), EL(F, c, 3)); /* v = c1 c3 / q^2 */
    gf_sqr(F, y, q);
    gf_inv(F, y, y);
    gf_mul(F, v, x, y);
    gf_inv(F, y, q); /* R = (p/q)^2 */
    gf_mul(F, x, p, y);
    gf_sqr(F, R, x);
    gf_add(F, J, u, v); /* J = u + v */
    gf_inv(F, Ri, R);   /* K = (R + 1/R) u^2 + u + J^2 / R */
    gf_add(F, x, R, Ri);
    gf_sqr(F, y, u);
    gf_mul(F, x, x, y);
    gf_add(F, x, x, u);
    gf_sqr(F, y, J);
    gf_mul(F, y, y, Ri);
    gf_add(F, K, x, y);
    ok = true;
done:
    free(t);
    return ok;
}

/* the row hash of gpu_abi.h, written from its definition */
static uint64_t my_hash_row(const gf_field *F, uint32_t n, const gf_limb *row)
{
    uint64_t h = MGFE_HASH_INIT;
    uint32_t d[GF_MAX_K];
    for (uint32_t i = 0; i < n; i++) {
        gf_to_digits(F, EL(F, row, i), d);
        for (uint32_t t = 0; t < F->k; t++)
            h = (h ^ ((uint64_t)d[t] + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2))) * 0x100000001B3ull;
    }
    return h;
}

/* Replays a forward chain planet by planet with my_round and checks the chain.h semantics: flags, termination,
 * and the zero-event count of SPEC 3.4 (every performed round counts, including the round that closes a loop;
 * zero_events must also equal the number of PL_ZERO_INV planets). max_trans > 0 replays only the first
 * max_trans transitions plus the closing/blocking step (and then skips the zero totals). */
static bool verify_chain(const chain_t *C, uint32_t max_trans, char *why, size_t wsz)
{
    const gf_field *F = C->F;
    const uint32_t n = C->n, s = C->start_index, cnt = C->count;
    const bool inv_rule = C->rule != RULE_FROB;
    gf_limb *nx, *scr;
    uint32_t flags_zero = 0, seen_zero = 0, last;
    bool full = true, ok = true, z = false;
    char b1[160], b2[160];

    why[0] = 0;
    if (cnt == 0 || s >= cnt || !C->rows || !C->flags) {
        snprintf(why, wsz, "empty chain (count %u, start_index %u)", cnt, s);
        return false;
    }
    nx = el_new(F, n);
    scr = el_new(F, CIRC_SCRATCH_LIMBS(n, F->w));
    last = cnt - 1;
    if (!(C->flags[s] & PL_START)) {
        snprintf(why, wsz, "PL_START missing on planet %u", s);
        ok = false;
        goto out;
    }
    for (uint32_t i = s; i < cnt; i++) {
        if (C->flags[i] & PL_ZERO_INV) flags_zero++;
        if ((C->flags[i] & PL_DEAD) && i != last) {
            snprintf(why, wsz, "PL_DEAD on planet %u, which is not the last planet", i);
            ok = false;
            goto out;
        }
    }
    for (uint32_t i = s; i < last; i++) {
        if (max_trans && i - s >= max_trans && i + 1 < last) {
            full = false;
            i = last - 1;
        }
        if (!my_round(F, n, C->rule, chain_row(C, i), nx, &z, scr)) {
            snprintf(why, wsz, "planet %u is singular but the chain continued", i);
            ok = false;
            goto out;
        }
        if (!row_equal(F, n, nx, chain_row(C, i + 1))) {
            row_text(F, n, nx, b1, sizeof b1);
            row_text(F, n, chain_row(C, i + 1), b2, sizeof b2);
            snprintf(why, wsz, "R(P_%u) = [%s] but planet %u is [%s]", i - s, b1, i + 1, b2);
            ok = false;
            goto out;
        }
        if (inv_rule && z != ((C->flags[i + 1] & PL_ZERO_INV) != 0)) {
            snprintf(why, wsz, "PL_ZERO_INV on planet %u is %d but the round's inverse %s a 0", i + 1,
                     (C->flags[i + 1] & PL_ZERO_INV) != 0, z ? "contains" : "does not contain");
            ok = false;
            goto out;
        }
        if (z) seen_zero++;
        if (z && C->rule == RULE_INV_STRICT) {
            snprintf(why, wsz, "strict chain continued after a round whose inverse contains a 0 (planet %u)", i + 1);
            ok = false;
            goto out;
        }
    }
    switch (C->status) {
    case CH_BLOCKED: {
        gf_limb *d = el_new(F, 1);
        bool inv = circ_det(F, n, chain_row(C, last), d, scr);
        if (C->count - s != C->rounds + 1) snprintf(why, wsz, "BLOCKED: count %u but rounds %u", cnt - s, C->rounds);
        else if (!(C->flags[last] & PL_DEAD)) snprintf(why, wsz, "BLOCKED: PL_DEAD missing on the last planet");
        else if (inv && !gf_is_zero(F, d)) snprintf(why, wsz, "BLOCKED: the dead planet is invertible");
        free(d);
        if (why[0]) ok = false;
        break;
    }
    case CH_BLOCKED_ZERO:
        if (cnt - s != C->rounds + 1) snprintf(why, wsz, "BLOCKED_ZERO: count %u but rounds %u", cnt - s, C->rounds);
        else if (!my_round(F, n, C->rule, chain_row(C, last), nx, &z, scr) || !z)
            snprintf(why, wsz, "BLOCKED_ZERO but the next inverse has no 0 entry");
        if (why[0]) ok = false;
        break;
    case CH_LOOP:
        if (C->rounds != C->loop_len || cnt - s != C->loop_len)
            snprintf(why, wsz, "LOOP: count %u, rounds %u, loop_len %u disagree", cnt - s, C->rounds, C->loop_len);
        else if (!my_round(F, n, C->rule, chain_row(C, last), nx, &z, scr) || !row_equal(F, n, nx, chain_row(C, s)))
            snprintf(why, wsz, "LOOP: the round after the last planet does not return to P0");
        else if (z) {
            seen_zero++; /* the closing round is a round too (SPEC 3.4); it produces P_L = P_0 */
            if (inv_rule && !(C->flags[s] & PL_ZERO_INV))
                snprintf(why, wsz, "LOOP: the closing round inverted a 0 but P0 lacks PL_ZERO_INV");
        }
        if (why[0]) ok = false;
        break;
    case CH_CAPPED:
        break;
    default:
        snprintf(why, wsz, "unexpected status %s", chain_status_name(C->status));
        ok = false;
        break;
    }
    if (ok && full && inv_rule && (C->zero_events != seen_zero || C->zero_events != flags_zero)) {
        snprintf(why, wsz, "zero_events %u, PL_ZERO_INV planets %u, replayed zero-inversion rounds %u", C->zero_events,
                 flags_zero, seen_zero);
        ok = false;
    }
out:
    free(nx);
    free(scr);
    return ok;
}

/* ================================================================================================
 * Fixture tables (generated from the research oracles; see the header comment)
 * ================================================================================================ */

typedef struct {
    uint32_t mod, loop, len, zeros, first_zero, copy_round, copy_lambda, copy_rot, back;
    uint8_t root[4], dead[4];
} fx4;
typedef struct {
    uint32_t mod, loop, len, zeros;
} fxif;
typedef struct {
    uint32_t p, k, f[5], loop, len, zeros, first_zero, closing_zero, copy_round, copy_lambda, copy_mult, copy_rot,
        back, root[5];
} fx5;
typedef struct {
    uint32_t mod, rounds, zeros, first_zero, back;
    uint8_t root[6], dead[6];
} fx6;
typedef struct {
    uint32_t mod, length, nvals;
    uint8_t v[12];
} fxdet;
typedef struct {
    uint32_t mod, loop, block, mu, period;
} fxblk;

/* ---- generated by build/scratch_tests-cli/gen_fixtures.py from the research oracles ---- */
/* 4x4 circulants over GF(256), rule inverse: one entry per irreducible polynomial (code order).
 * loop: 1 = loop of length len, 0 = blocked after len rounds. zeros = rounds whose matrix inverse had a 0
 * entry (loops: all len rounds), first_zero = first such round (0 = none). Loops: first symmetric copy
 * P_copy = lambda * rot^rot(P_0) (Frobenius 0, multiplier 1). Blocked: backward rounds to the root,
 * the root row and the dead planet. Oracle: circ_lab.GF (research code), closed-form 4x4 inverse. */
static const fx4 FX4_E8B5FCC2[30] = {
    {0x11B, 1, 1380u, 0u, 0u, 46u, 0x5D, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x11D, 1, 100470u, 1530u, 31u, 197u, 0x62, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x12B, 1, 4760u, 0u, 0u, 28u, 0x6F, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x12D, 0, 106u, 2u, 10u, 0u, 0x00, 0, 24u, {0x30, 0xFA, 0xDE, 0x9D}, {0x28, 0x6C, 0xA2, 0xE6}},
    {0x139, 0, 37u, 0u, 0u, 0u, 0x00, 0, 27u, {0x58, 0x23, 0x68, 0x80}, {0x17, 0xA7, 0xEB, 0x5B}},
    {0x13F, 0, 101u, 3u, 3u, 0u, 0x00, 0, 113u, {0xF4, 0xD9, 0xE9, 0x28}, {0xB9, 0x15, 0xB2, 0x1E}},
    {0x14D, 0, 67u, 2u, 19u, 0u, 0x00, 0, 13u, {0xE5, 0xAC, 0x14, 0x60}, {0xDE, 0x17, 0x3B, 0xF2}},
    {0x15F, 1, 5406u, 102u, 24u, 159u, 0xFD, 3, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x163, 0, 6u, 0u, 0u, 0u, 0x00, 0, 210u, {0x13, 0x92, 0xAC, 0xC9}, {0x07, 0x8F, 0x0F, 0x87}},
    {0x165, 1, 23460u, 0u, 0u, 46u, 0xDC, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x169, 0, 33u, 1u, 18u, 0u, 0x00, 0, 211u, {0xCF, 0x11, 0x40, 0xEC}, {0xF0, 0xF4, 0x98, 0x9C}},
    {0x171, 0, 363u, 6u, 3u, 0u, 0x00, 0, 31u, {0xBB, 0x67, 0x06, 0xA1}, {0x6B, 0x0D, 0xFC, 0x9A}},
    {0x177, 1, 19210u, 510u, 9u, 113u, 0x6B, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x17B, 0, 171u, 3u, 48u, 0u, 0x00, 0, 47u, {0x52, 0x76, 0x35, 0x68}, {0x6D, 0x25, 0xEC, 0xA4}},
    {0x187, 0, 44u, 1u, 14u, 0u, 0x00, 0, 328u, {0xD2, 0x84, 0x09, 0x1A}, {0xDA, 0xF6, 0x2A, 0x06}},
    {0x18B, 1, 68850u, 1530u, 31u, 135u, 0x90, 3, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x18D, 0, 31u, 0u, 0u, 0u, 0x00, 0, 25u, {0x6F, 0xC4, 0x91, 0x1F}, {0x57, 0xE1, 0xF3, 0x45}},
    {0x19F, 0, 229u, 4u, 61u, 0u, 0x00, 0, 49u, {0xFA, 0x6D, 0xA7, 0x3F}, {0xC4, 0x59, 0xF8, 0x65}},
    {0x1A3, 0, 40u, 2u, 1u, 0u, 0x00, 0, 8u, {0xDD, 0x91, 0x13, 0x65}, {0x4B, 0xB3, 0x90, 0x68}},
    {0x1A9, 1, 120u, 0u, 0u, 20u, 0xC7, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1B1, 1, 6426u, 102u, 16u, 189u, 0xBE, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1BD, 0, 115u, 3u, 21u, 0u, 0x00, 0, 141u, {0x3D, 0x70, 0xDD, 0xB5}, {0x55, 0x29, 0x1C, 0x60}},
    {0x1C3, 1, 22440u, 510u, 2u, 88u, 0x8B, 0, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1CF, 1, 22950u, 510u, 17u, 90u, 0x7C, 0, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1D7, 0, 196u, 4u, 21u, 0u, 0x00, 0, 124u, {0x1B, 0x14, 0x0E, 0x0C}, {0x15, 0x4A, 0xD4, 0x8B}},
    {0x1DD, 0, 105u, 3u, 17u, 0u, 0x00, 0, 43u, {0xB1, 0x03, 0xEA, 0x6F}, {0x40, 0xF0, 0x50, 0xE0}},
    {0x1E7, 0, 236u, 5u, 12u, 0u, 0x00, 0, 80u, {0xA6, 0x20, 0x41, 0xE0}, {0xC3, 0x0F, 0xE1, 0x2D}},
    {0x1F3, 1, 79050u, 1530u, 15u, 155u, 0x2F, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1F5, 1, 68850u, 1530u, 32u, 135u, 0xF0, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1F9, 1, 1955u, 0u, 0u, 23u, 0x69, 0, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
};
static const fx4 FX4_6D846667[30] = {
    {0x11B, 0, 239u, 5u, 28u, 0u, 0x00, 0, 17u, {0x2E, 0xBD, 0x21, 0x79}, {0xFA, 0x93, 0x4D, 0x24}},
    {0x11D, 1, 1910u, 30u, 41u, 191u, 0xDD, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x12B, 0, 263u, 5u, 54u, 0u, 0x00, 0, 17u, {0x42, 0x71, 0x47, 0xB6}, {0xBE, 0x57, 0x9A, 0x73}},
    {0x12D, 0, 16u, 0u, 0u, 0u, 0x00, 0, 214u, {0xA3, 0x4E, 0x18, 0xDB}, {0x81, 0x75, 0xC0, 0x34}},
    {0x139, 1, 35360u, 1020u, 59u, 104u, 0xEC, 3, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x13F, 1, 2920u, 60u, 47u, 146u, 0x87, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x14D, 1, 26350u, 510u, 25u, 155u, 0x3F, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x15F, 1, 21420u, 0u, 0u, 42u, 0x13, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x163, 1, 2720u, 0u, 0u, 16u, 0x52, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x165, 1, 9690u, 0u, 0u, 19u, 0x11, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x169, 1, 5610u, 0u, 0u, 11u, 0x98, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x171, 1, 2560u, 60u, 16u, 128u, 0x4D, 3, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x177, 0, 40u, 1u, 13u, 0u, 0x00, 0, 42u, {0xB6, 0xE9, 0xF1, 0x6E}, {0xCA, 0x84, 0xE5, 0xAB}},
    {0x17B, 1, 1410u, 30u, 46u, 141u, 0x06, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x187, 0, 174u, 3u, 50u, 0u, 0x00, 0, 144u, {0xEA, 0x82, 0x7C, 0xE3}, {0xB2, 0x3E, 0x40, 0xCC}},
    {0x18B, 0, 73u, 1u, 45u, 0u, 0x00, 0, 309u, {0x2E, 0xF0, 0x74, 0x89}, {0x7D, 0xC0, 0xE7, 0x5A}},
    {0x18D, 1, 1700u, 0u, 0u, 10u, 0x37, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x19F, 0, 219u, 5u, 8u, 0u, 0x00, 0, 93u, {0xF1, 0x3C, 0xC6, 0x34}, {0xB2, 0xA9, 0xF7, 0xEC}},
    {0x1A3, 0, 1u, 0u, 0u, 0u, 0x00, 0, 5u, {0xDF, 0x82, 0x6F, 0xEC}, {0x73, 0x97, 0xF8, 0x1C}},
    {0x1A9, 0, 8u, 0u, 0u, 0u, 0x00, 0, 254u, {0x7C, 0xFD, 0x02, 0xD8}, {0xB3, 0x86, 0x99, 0xAC}},
    {0x1B1, 1, 6120u, 0u, 0u, 12u, 0x3B, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1BD, 1, 66810u, 1530u, 55u, 131u, 0xFE, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1C3, 0, 95u, 2u, 9u, 0u, 0x00, 0, 257u, {0x39, 0xBE, 0xE8, 0x04}, {0x33, 0x24, 0x64, 0x73}},
    {0x1CF, 1, 1260u, 0u, 0u, 42u, 0x49, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1D7, 0, 46u, 0u, 0u, 0u, 0x00, 0, 10u, {0xE3, 0x8F, 0x0C, 0x66}, {0xEB, 0xC0, 0x25, 0x0E}},
    {0x1DD, 1, 496u, 12u, 5u, 124u, 0x01, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1E7, 1, 204000u, 3060u, 15u, 200u, 0x18, 3, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1F3, 0, 15u, 1u, 1u, 0u, 0x00, 0, 113u, {0x66, 0xA3, 0x64, 0x99}, {0x4F, 0xAA, 0x58, 0xBD}},
    {0x1F5, 1, 26690u, 510u, 54u, 157u, 0xE0, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1F9, 0, 23u, 0u, 0u, 0u, 0x00, 0, 33u, {0xA4, 0xAD, 0x4B, 0xD2}, {0x33, 0x63, 0x20, 0x70}},
};
static const fx4 FX4_FCC230C5[30] = {
    {0x11B, 1, 60u, 0u, 0u, 6u, 0xB0, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x11D, 0, 265u, 5u, 56u, 0u, 0x00, 0, 15u, {0x25, 0x24, 0x89, 0xBA}, {0x2D, 0x9C, 0x5D, 0xEC}},
    {0x12B, 0, 64u, 0u, 0u, 0u, 0x00, 0, 4u, {0x24, 0xF1, 0xC2, 0x04}, {0x3E, 0x93, 0xB4, 0x19}},
    {0x12D, 1, 58480u, 1020u, 38u, 172u, 0x6D, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x139, 0, 95u, 2u, 50u, 0u, 0x00, 0, 161u, {0xAB, 0xB1, 0x43, 0x68}, {0xA8, 0x1A, 0x21, 0x93}},
    {0x13F, 0, 43u, 1u, 14u, 0u, 0x00, 0, 55u, {0x47, 0xA5, 0x4A, 0x34}, {0xE0, 0x95, 0x65, 0x10}},
    {0x14D, 0, 33u, 0u, 0u, 0u, 0x00, 0, 47u, {0x49, 0xB8, 0xFD, 0x0D}, {0x27, 0x6E, 0xDA, 0x93}},
    {0x15F, 0, 107u, 4u, 11u, 0u, 0x00, 0, 81u, {0x4F, 0xA9, 0xC8, 0xAB}, {0xB5, 0xC4, 0xCE, 0xBF}},
    {0x163, 1, 104040u, 3060u, 36u, 102u, 0xDB, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x165, 0, 141u, 3u, 3u, 0u, 0x00, 0, 163u, {0x65, 0xC5, 0x29, 0x6D}, {0x83, 0x64, 0xF9, 0x1E}},
    {0x169, 0, 69u, 1u, 40u, 0u, 0x00, 0, 58u, {0x25, 0x92, 0x76, 0xCB}, {0xAA, 0x3A, 0xA1, 0x31}},
    {0x171, 1, 135u, 0u, 0u, 9u, 0x2B, 0, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x177, 0, 17u, 0u, 0u, 0u, 0x00, 0, 42u, {0x2B, 0x66, 0xC6, 0x22}, {0xF4, 0x14, 0xF7, 0x17}},
    {0x17B, 0, 224u, 1u, 98u, 0u, 0x00, 0, 28u, {0x63, 0xE0, 0x35, 0xE3}, {0x90, 0xBC, 0xC3, 0xEF}},
    {0x187, 1, 69360u, 1020u, 57u, 204u, 0x51, 1, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x18B, 0, 132u, 5u, 14u, 0u, 0x00, 0, 34u, {0x4A, 0xB7, 0x39, 0x0B}, {0xED, 0x03, 0x4A, 0xA4}},
    {0x18D, 0, 95u, 2u, 1u, 0u, 0x00, 0, 165u, {0xC3, 0x9C, 0xC9, 0xA6}, {0x35, 0xA3, 0xC3, 0x55}},
    {0x19F, 1, 5355u, 0u, 0u, 21u, 0xE7, 0, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1A3, 0, 12u, 0u, 0u, 0u, 0x00, 0, 200u, {0x02, 0x13, 0x04, 0x19}, {0x92, 0x1E, 0x87, 0x0B}},
    {0x1A9, 0, 239u, 4u, 3u, 0u, 0x00, 0, 167u, {0x7B, 0x42, 0x7F, 0x22}, {0xF2, 0x0D, 0x6C, 0x93}},
    {0x1B1, 1, 191760u, 3060u, 34u, 188u, 0xD4, 3, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1BD, 0, 262u, 5u, 58u, 0u, 0x00, 0, 42u, {0x7C, 0x05, 0xE4, 0x32}, {0x34, 0x1B, 0xB1, 0x9E}},
    {0x1C3, 1, 7140u, 0u, 0u, 14u, 0xF8, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1CF, 0, 124u, 3u, 3u, 0u, 0x00, 0, 188u, {0x33, 0x60, 0x86, 0x5B}, {0x3F, 0x51, 0x25, 0x4B}},
    {0x1D7, 0, 261u, 6u, 18u, 0u, 0x00, 0, 11u, {0xE8, 0x9D, 0x5F, 0x88}, {0x0C, 0x5E, 0x1C, 0x4E}},
    {0x1DD, 1, 11220u, 0u, 0u, 22u, 0xA3, 2, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
    {0x1E7, 0, 227u, 3u, 64u, 0u, 0x00, 0, 33u, {0x0D, 0x88, 0xB9, 0xDA}, {0x1D, 0xE4, 0x17, 0xEE}},
    {0x1F3, 0, 160u, 3u, 11u, 0u, 0x00, 0, 204u, {0xC4, 0x18, 0x81, 0x49}, {0x06, 0xC9, 0x6A, 0xA5}},
    {0x1F5, 0, 84u, 2u, 21u, 0u, 0x00, 0, 198u, {0xBF, 0x4B, 0x33, 0x74}, {0xCF, 0x0E, 0x59, 0x98}},
    {0x1F9, 1, 3876u, 204u, 14u, 76u, 0xA7, 0, 0u, {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00}},
};
/* E8 B5 FC C2, rule inverse-frobenius (x -> x^-2): {mod, loop, len, zero events}. Rule frobenius: loop 8 everywhere. */
static const fxif FX_INVFROB[30] = {
    {0x11B, 1, 2760u, 0u},      {0x11D, 1, 401880u, 6120u}, {0x12B, 1, 4760u, 0u},      {0x12D, 0, 106u, 2u},
    {0x139, 0, 37u, 0u},        {0x13F, 0, 101u, 3u},       {0x14D, 0, 67u, 2u},        {0x15F, 1, 21624u, 408u},
    {0x163, 0, 6u, 0u},         {0x165, 1, 46920u, 0u},     {0x169, 0, 33u, 1u},        {0x171, 0, 363u, 6u},
    {0x177, 1, 76840u, 2040u},  {0x17B, 0, 171u, 3u},       {0x187, 0, 44u, 1u},        {0x18B, 1, 275400u, 6120u},
    {0x18D, 0, 31u, 0u},        {0x19F, 0, 229u, 4u},       {0x1A3, 0, 40u, 2u},        {0x1A9, 1, 120u, 0u},
    {0x1B1, 1, 25704u, 408u},   {0x1BD, 0, 115u, 3u},       {0x1C3, 1, 22440u, 510u},   {0x1CF, 1, 91800u, 2040u},
    {0x1D7, 0, 196u, 4u},       {0x1DD, 0, 105u, 3u},       {0x1E7, 0, 236u, 5u},       {0x1F3, 1, 316200u, 6120u},
    {0x1F5, 1, 275400u, 6120u}, {0x1F9, 1, 15640u, 0u},
};
/* 5x5 circulant {1,6,3,9,0}: the 8 cubics over GF(3) and the 3 quartics over GF(2), code order.
 * {p, k, f (constant first), loop, len, zeros, first_zero, closing-round zero, copy round, lambda, mult, rot,
 *  back rounds, root} */
static const fx5 FX5[11] = {
    {3, 3, {1, 2, 0, 1, 0}, 1, 380u, 100u, 8u, 1, 38u, 2u, 1u, 2u, 0u, {0, 0, 0, 0, 0}},
    {3, 3, {2, 2, 0, 1, 0}, 1, 380u, 100u, 2u, 1, 38u, 2u, 1u, 2u, 0u, {0, 0, 0, 0, 0}},
    {3, 3, {2, 0, 1, 1, 0}, 1, 380u, 100u, 8u, 1, 38u, 2u, 1u, 3u, 0u, {0, 0, 0, 0, 0}},
    {3, 3, {2, 1, 1, 1, 0}, 0, 20u, 2u, 9u, 0, 0u, 0u, 1u, 0u, 15u, {25, 20, 14, 23, 12}},
    {3, 3, {1, 2, 1, 1, 0}, 0, 20u, 2u, 9u, 0, 0u, 0u, 1u, 0u, 15u, {25, 20, 14, 7, 26}},
    {3, 3, {1, 0, 2, 1, 0}, 1, 380u, 100u, 2u, 1, 38u, 2u, 1u, 3u, 0u, {0, 0, 0, 0, 0}},
    {3, 3, {1, 1, 2, 1, 0}, 0, 15u, 5u, 1u, 0, 0u, 0u, 1u, 0u, 20u, {22, 6, 3, 11, 23}},
    {3, 3, {2, 2, 2, 1, 0}, 0, 15u, 5u, 1u, 0, 0u, 0u, 1u, 0u, 20u, {19, 6, 3, 17, 26}},
    {2, 4, {1, 1, 0, 0, 1}, 0, 1u, 1u, 1u, 0, 0u, 0u, 1u, 0u, 1u, {14, 8, 1, 1, 10}},
    {2, 4, {1, 0, 0, 1, 1}, 0, 1u, 1u, 1u, 0, 0u, 0u, 1u, 0u, 0u, {1, 6, 3, 9, 0}},
    {2, 4, {1, 1, 1, 1, 1}, 0, 0u, 0u, 0u, 0, 0u, 0u, 1u, 0u, 1u, {3, 2, 4, 9, 11}},
};
/* 6x6 E8 B5 FC C2 30 C5 over GF(256), rule inverse: all 30 block (six_e8b5_out.txt).
 * {mod, rounds, zero events, first zero round, backward rounds, root, dead planet} */
static const fx6 FX6[30] = {
    {0x11B, 44u, 0u, 0u, 74u, {0x32, 0xDC, 0xD4, 0x6D, 0x05, 0x6A}, {0x3B, 0x69, 0x8C, 0x90, 0xA4, 0x5A}},
    {0x11D, 12u, 1u, 9u, 23u, {0xD1, 0xDF, 0xB4, 0xC5, 0x72, 0x9F}, {0xEC, 0xA0, 0x54, 0x11, 0xC2, 0x6A}},
    {0x12B, 35u, 1u, 8u, 35u, {0x4D, 0x00, 0x2B, 0x06, 0xAD, 0xDE}, {0x82, 0x92, 0x47, 0x64, 0x23, 0xEC}},
    {0x12D, 38u, 0u, 0u, 35u, {0x2F, 0xAD, 0x55, 0xD3, 0x5F, 0x30}, {0x49, 0xDB, 0xBB, 0xDA, 0x6E, 0x74}},
    {0x139, 82u, 2u, 28u, 150u, {0xBE, 0x1B, 0xC9, 0xE6, 0xA4, 0x78}, {0x20, 0x8C, 0x07, 0x3D, 0x3A, 0x9A}},
    {0x13F, 141u, 3u, 55u, 76u, {0xD6, 0x95, 0xBC, 0x06, 0xEC, 0x72}, {0x1A, 0x66, 0x16, 0xB2, 0xD3, 0xE0}},
    {0x14D, 30u, 0u, 0u, 43u, {0xB2, 0x90, 0x55, 0x1C, 0x64, 0xCA}, {0xC3, 0x5F, 0x23, 0x13, 0x96, 0x82}},
    {0x15F, 12u, 1u, 5u, 20u, {0x3B, 0x40, 0x79, 0xBA, 0x37, 0x6B}, {0x64, 0x3E, 0x37, 0x67, 0xF3, 0x51}},
    {0x163, 1u, 0u, 0u, 41u, {0xBB, 0x15, 0xEC, 0x71, 0x6D, 0xDE}, {0x5C, 0x68, 0x03, 0x8B, 0x97, 0xBB}},
    {0x165, 25u, 0u, 0u, 200u, {0xDB, 0xB6, 0x44, 0xA4, 0xFF, 0xF6}, {0x83, 0xB6, 0x8B, 0x44, 0xA5, 0x51}},
    {0x169, 30u, 0u, 0u, 31u, {0x9D, 0xE0, 0xD9, 0x12, 0x3A, 0x2C}, {0xAC, 0x40, 0x42, 0x7E, 0xBD, 0x6D}},
    {0x171, 60u, 3u, 28u, 83u, {0xAD, 0x35, 0xE1, 0xB6, 0xEB, 0x61}, {0x67, 0x63, 0x1B, 0x3E, 0x51, 0xC2}},
    {0x177, 252u, 5u, 67u, 221u, {0xF9, 0x6B, 0x2C, 0x27, 0x12, 0x8A}, {0xB9, 0x8D, 0x9A, 0x7E, 0x9F, 0xAC}},
    {0x17B, 5u, 1u, 2u, 34u, {0x9F, 0x41, 0xCE, 0xB2, 0xE2, 0xD4}, {0x60, 0x51, 0x7C, 0xFF, 0x1E, 0xAC}},
    {0x187, 125u, 8u, 7u, 113u, {0x48, 0xB8, 0x6D, 0xAE, 0x22, 0xDC}, {0xCC, 0x2D, 0xA0, 0xDD, 0xDF, 0x6B}},
    {0x18B, 231u, 5u, 35u, 260u, {0xE9, 0x00, 0x22, 0x41, 0xE0, 0x40}, {0xF7, 0x60, 0x13, 0x5F, 0x49, 0x58}},
    {0x18D, 40u, 0u, 0u, 24u, {0x29, 0x48, 0x48, 0x18, 0x50, 0x5D}, {0x2E, 0x8A, 0xBE, 0x6B, 0xD5, 0xD9}},
    {0x19F, 36u, 1u, 31u, 644u, {0x7E, 0x7A, 0x7B, 0x9E, 0x98, 0x1E}, {0xBB, 0x08, 0x17, 0x99, 0x41, 0x7C}},
    {0x1A3, 145u, 0u, 0u, 39u, {0xB7, 0x81, 0x20, 0xB1, 0x73, 0xB5}, {0x85, 0x9C, 0x50, 0xC5, 0xA0, 0xB7}},
    {0x1A9, 16u, 0u, 0u, 90u, {0xB1, 0xFB, 0x06, 0xEB, 0x7F, 0x93}, {0x84, 0x91, 0xDD, 0x28, 0x65, 0xC3}},
    {0x1B1, 11u, 1u, 6u, 143u, {0x86, 0xF5, 0x09, 0x43, 0x4D, 0x75}, {0xAC, 0x87, 0x1B, 0xF0, 0x96, 0xB6}},
    {0x1BD, 291u, 7u, 18u, 69u, {0x30, 0x07, 0xFB, 0x9E, 0xAC, 0x94}, {0x67, 0x70, 0x74, 0x62, 0xED, 0xEC}},
    {0x1C3, 12u, 0u, 0u, 48u, {0xF4, 0x9C, 0x20, 0x1F, 0x9B, 0x37}, {0x27, 0xE0, 0xA2, 0x2E, 0xD4, 0x2D}},
    {0x1CF, 149u, 8u, 18u, 140u, {0xD1, 0x04, 0x69, 0x55, 0x9F, 0x49}, {0xFC, 0x7E, 0xD9, 0xCF, 0x4B, 0xDF}},
    {0x1D7, 118u, 2u, 68u, 47u, {0xD5, 0x02, 0xA8, 0xDE, 0x1C, 0xEC}, {0x51, 0xBD, 0x91, 0x87, 0xF9, 0x7F}},
    {0x1DD, 48u, 2u, 22u, 87u, {0xB8, 0x11, 0x32, 0xD6, 0x04, 0x1F}, {0x3F, 0xBE, 0x4C, 0x19, 0x15, 0xD3}},
    {0x1E7, 52u, 1u, 39u, 118u, {0xF4, 0x50, 0x19, 0x68, 0x1B, 0x96}, {0x22, 0x3D, 0xB8, 0x3A, 0xC1, 0xB0}},
    {0x1F3, 22u, 0u, 0u, 239u, {0xB7, 0x93, 0x9E, 0xFA, 0x3F, 0xC2}, {0x38, 0xE7, 0x8A, 0x26, 0x79, 0x4B}},
    {0x1F5, 53u, 3u, 29u, 54u, {0x41, 0x7F, 0x59, 0x6A, 0x3C, 0xBF}, {0x1F, 0x26, 0xA7, 0x7C, 0x09, 0xDE}},
    {0x1F9, 20u, 1u, 4u, 4u, {0xD4, 0x4F, 0x76, 0x4D, 0x08, 0xB2}, {0x89, 0x89, 0x5B, 0x29, 0x60, 0xCE}},
};
/* E8 B5 FC C2 DET stream: {mod, stream length, first values (up to 12)} (det_strings4_out.txt) */
static const fxdet FX_DET[30] = {
    {0x11B, 1380u, 12, {0x35, 0x52, 0x9A, 0x76, 0x8F, 0x22, 0x63, 0xB8, 0xCE, 0xC0, 0x71, 0x55}},
    {0x11D, 100470u, 12, {0x2A, 0xBF, 0x14, 0x27, 0x87, 0x91, 0x17, 0xC3, 0x46, 0x7C, 0x15, 0x56}},
    {0x12B, 4760u, 12, {0xB3, 0x70, 0x5C, 0x7C, 0x53, 0x5F, 0x89, 0x20, 0xFA, 0x2D, 0x4C, 0xF6}},
    {0x12D, 107u, 12, {0xDC, 0x40, 0x29, 0xB6, 0xD2, 0xB5, 0x4F, 0xD3, 0xA8, 0xFA, 0x48, 0x8D}},
    {0x139, 38u, 12, {0x99, 0x10, 0xC7, 0xC9, 0x14, 0xB9, 0x0B, 0xB3, 0xD9, 0xAB, 0x0E, 0xCE}},
    {0x13F, 102u, 12, {0xF1, 0xAE, 0xB5, 0x77, 0x1B, 0x1B, 0x93, 0xE9, 0x68, 0xB3, 0x83, 0x3D}},
    {0x14D, 68u, 12, {0xCB, 0x0E, 0xC5, 0x98, 0x14, 0xC9, 0x82, 0x01, 0x1A, 0x2F, 0xA9, 0xAC}},
    {0x15F, 5406u, 12, {0xE9, 0xBC, 0x80, 0xF6, 0x72, 0x27, 0x0D, 0x5F, 0x0A, 0x20, 0xD7, 0xA1}},
    {0x163, 7u, 7, {0xF4, 0xCE, 0x3F, 0x34, 0x27, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {0x165, 23460u, 12, {0xF9, 0xF3, 0x87, 0x55, 0x6B, 0x7F, 0x0F, 0x86, 0x25, 0xD6, 0xE6, 0xB4}},
    {0x169, 34u, 12, {0x9A, 0xE2, 0x89, 0x84, 0xCA, 0x65, 0x45, 0x2C, 0x7A, 0xE2, 0x13, 0x4A}},
    {0x171, 364u, 12, {0xCC, 0x1C, 0xFA, 0x99, 0x6D, 0x5C, 0x30, 0x97, 0x62, 0x47, 0xAF, 0xF1}},
    {0x177, 19210u, 12, {0xC6, 0x90, 0xF6, 0x89, 0x85, 0x55, 0xA1, 0x07, 0x72, 0x44, 0xD6, 0x3E}},
    {0x17B, 172u, 12, {0xAC, 0x17, 0xB9, 0x28, 0x4A, 0x0F, 0xDB, 0x6C, 0xB5, 0xE0, 0x24, 0xD3}},
    {0x187, 45u, 12, {0x8C, 0x4E, 0xB3, 0xD0, 0x14, 0x48, 0xFC, 0xD0, 0x3E, 0x86, 0xE4, 0xD2}},
    {0x18B, 68850u, 12, {0x56, 0x94, 0x22, 0xC0, 0xB6, 0x0A, 0x6F, 0x04, 0x1C, 0x5B, 0xAD, 0x56}},
    {0x18D, 32u, 12, {0x13, 0x6D, 0x54, 0x1C, 0x6C, 0x7B, 0x19, 0x12, 0x66, 0xB2, 0xB4, 0xD6}},
    {0x19F, 230u, 12, {0x2C, 0x31, 0x31, 0xE8, 0x55, 0x4A, 0x69, 0x69, 0xF3, 0x84, 0xD6, 0x90}},
    {0x1A3, 41u, 12, {0x2B, 0xAD, 0x9F, 0x65, 0xAF, 0xC3, 0x0C, 0x64, 0xEA, 0x72, 0x35, 0x51}},
    {0x1A9, 120u, 12, {0x53, 0xC7, 0x58, 0xC0, 0xAD, 0xB6, 0xBD, 0x4C, 0xAE, 0xFB, 0x43, 0x19}},
    {0x1B1, 6426u, 12, {0x08, 0x75, 0xD7, 0x8D, 0x91, 0x6A, 0x84, 0x2F, 0x65, 0x47, 0x2C, 0xB4}},
    {0x1BD, 116u, 12, {0x4C, 0x9D, 0xBB, 0xD3, 0x02, 0x79, 0x50, 0x5B, 0xC7, 0x5C, 0xFC, 0x7F}},
    {0x1C3, 22440u, 12, {0x94, 0x1E, 0xA3, 0x4B, 0x1B, 0x5E, 0xEF, 0x43, 0xF2, 0xB3, 0x0B, 0x77}},
    {0x1CF, 22950u, 12, {0xE0, 0x7D, 0x8B, 0x5B, 0x0F, 0xFB, 0x41, 0xE8, 0x78, 0x88, 0xD3, 0xF4}},
    {0x1D7, 197u, 12, {0x99, 0x64, 0xF2, 0x6C, 0x1F, 0x50, 0x68, 0xED, 0x37, 0x9B, 0x0A, 0x17}},
    {0x1DD, 106u, 12, {0xC3, 0xD2, 0xDC, 0xBB, 0xE5, 0xBC, 0xA9, 0x0A, 0x62, 0x81, 0x24, 0x85}},
    {0x1E7, 237u, 12, {0xCF, 0x04, 0x90, 0x5E, 0xD5, 0x3A, 0xB2, 0x67, 0x7C, 0x0A, 0x7A, 0x7D}},
    {0x1F3, 79050u, 12, {0xA0, 0x28, 0xBF, 0x22, 0x37, 0x8F, 0x14, 0x0C, 0x4C, 0xAF, 0x19, 0x3A}},
    {0x1F5, 68850u, 12, {0xF7, 0x70, 0xE5, 0x11, 0x5D, 0x7D, 0x43, 0x8C, 0x96, 0xAD, 0xB5, 0x28}},
    {0x1F9, 1955u, 12, {0x1D, 0x65, 0x2A, 0xA1, 0x75, 0x47, 0x71, 0xD5, 0xFD, 0x70, 0xA7, 0xE4}},
};
/* E8 B5 FC C2 loops: DET block structure {mod, loop, block, mu, period} (det_structure_out.txt) */
static const fxblk FX_BLOCKS[14] = {
    {0x11B, 1380u, 46u, 0x5C, 690u},       {0x11D, 100470u, 197u, 0x2B, 50235u}, {0x12B, 4760u, 28u, 0x7E, 2380u},
    {0x15F, 5406u, 159u, 0x76, 2703u},     {0x165, 23460u, 46u, 0xB9, 11730u},   {0x177, 19210u, 113u, 0x84, 9605u},
    {0x18B, 68850u, 135u, 0xF8, 34425u},   {0x1A9, 120u, 20u, 0xC7, 60u},        {0x1B1, 6426u, 189u, 0xA3, 3213u},
    {0x1C3, 22440u, 88u, 0x4D, 22440u},    {0x1CF, 22950u, 90u, 0x91, 22950u},   {0x1F3, 79050u, 155u, 0x24, 39525u},
    {0x1F5, 68850u, 135u, 0x8A, 34425u},   {0x1F9, 1955u, 23u, 0x55, 1955u},
};

/* the 30 monic irreducible polynomials of degree 8 over GF(2), increasing code (SPEC 1.4) */
static const uint32_t IRR8[30] = {0x11B, 0x11D, 0x12B, 0x12D, 0x139, 0x13F, 0x14D, 0x15F, 0x163, 0x165,
                                  0x169, 0x171, 0x177, 0x17B, 0x187, 0x18B, 0x18D, 0x19F, 0x1A3, 0x1A9,
                                  0x1B1, 0x1BD, 0x1C3, 0x1CF, 0x1D7, 0x1DD, 0x1E7, 0x1F3, 0x1F5, 0x1F9};

/* ================================================================================================
 * 1. Fields and polynomials
 * ================================================================================================ */

static void t_numtheory(tctx *T)
{
    static const struct {
        uint64_t n;
        bool prime;
    } PR[] = {{0, false}, {1, false}, {2, true}, {3, true}, {4, false}, {561, false}, {3301, true}, {65537, true},
              {3215031751ull, false}, {4294967291ull, true}, {4294967295ull, false},
              {18446744073709551557ull, true}, {18446744073709551615ull, false}, {18446743979220271189ull, false}};
    static const struct {
        uint64_t n;
        uint32_t cnt;
        uint64_t pr[8];
        uint32_t ex[8];
    } FA[] = {{255, 3, {3, 5, 17}, {1, 1, 1}},
              {18446744073709551615ull, 7, {3, 5, 17, 257, 641, 65537, 6700417}, {1, 1, 1, 1, 1, 1, 1}},
              {18446743979220271189ull, 2, {4294967279ull, 4294967291ull}, {1, 1}},
              {9223372036854775808ull, 1, {2}, {63}},
              {391947249978916501ull, 1, {3301}, {5}},
              {4294967290ull, 4, {2, 5, 19, 22605091}, {1, 1, 1, 1}}};
    tgroup g;
    uint64_t pr[64], v = 0, rng = 99;
    uint32_t ex[64], dv[64];
    char buf[128];

    tg_begin(&g, T, "64-bit number theory: is_prime, factor, moebius, divisors, gcd, mulmod, powmod, ipow, rand_below");
    for (size_t i = 0; i < sizeof PR / sizeof PR[0]; i++)
        tg_ok(&g, gfx_is_prime_u64(PR[i].n) == PR[i].prime, "gfx_is_prime_u64(%" PRIu64 ") != %d", PR[i].n, PR[i].prime);
    for (size_t i = 0; i < sizeof FA / sizeof FA[0]; i++) {
        uint32_t c = gfx_factor_u64(FA[i].n, pr, ex);
        bool ok = c == FA[i].cnt;
        /* order of the primes is not specified: match each expected prime */
        for (uint32_t a = 0; ok && a < FA[i].cnt; a++) {
            bool found = false;
            for (uint32_t b = 0; b < c; b++)
                if (pr[b] == FA[i].pr[a] && ex[b] == FA[i].ex[a]) found = true;
            ok = found;
        }
        tg_ok(&g, ok, "gfx_factor_u64(%" PRIu64 ") gave %u factors (want %u)", FA[i].n, c, FA[i].cnt);
    }
    tg_ok(&g, gfx_moebius_u32(1) == 1 && gfx_moebius_u32(2) == -1 && gfx_moebius_u32(6) == 1 &&
                  gfx_moebius_u32(12) == 0 && gfx_moebius_u32(30) == -1 && gfx_moebius_u32(3301) == -1,
          "gfx_moebius_u32 wrong on 1, 2, 6, 12, 30, 3301");
    {
        static const uint32_t D40[8] = {1, 2, 4, 5, 8, 10, 20, 40};
        uint32_t c = gfx_divisors_u32(40, dv, 64);
        tg_ok(&g, c == 8 && memcmp(dv, D40, sizeof D40) == 0, "gfx_divisors_u32(40) gave %u divisors", c);
        c = gfx_divisors_u32(1, dv, 64);
        tg_ok(&g, c == 1 && dv[0] == 1, "gfx_divisors_u32(1)");
    }
    tg_ok(&g, gfx_gcd_u64(12, 18) == 6 && gfx_gcd_u64(0, 5) == 5 && gfx_gcd_u64(17, 5) == 1, "gfx_gcd_u64");
    tg_ok(&g, gfx_mulmod_u64(18446744073709551615ull, 18446744073709551614ull, 18446744073709551557ull) == 3306,
          "gfx_mulmod_u64((2^64-1)(2^64-2) mod (2^64-59)) != 3306");
    tg_ok(&g, gfx_mulmod_u64(1ull << 63, 1ull << 63, 18446744073709551557ull) == 13835058055282164538ull,
          "gfx_mulmod_u64(2^63 * 2^63 mod (2^64-59))");
    tg_ok(&g, gfx_powmod_u64(2, 18446744073709551556ull, 18446744073709551557ull) == 1, "Fermat 2^(m-1) mod m, m = 2^64-59");
    tg_ok(&g, gfx_powmod_u64(3, 3300, 3301) == 1 && gfx_powmod_u64(5, 0, 7) == 1, "gfx_powmod_u64 small");
    tg_ok(&g, gfx_ipow_u64(3301, 5, &v) && v == 391947249978916501ull, "gfx_ipow_u64(3301, 5)");
    tg_ok(&g, gfx_ipow_u64(2, 63, &v) && v == (1ull << 63), "gfx_ipow_u64(2, 63)");
    tg_ok(&g, !gfx_ipow_u64(2, 64, &v) && !gfx_ipow_u64(3301, 40, &v), "gfx_ipow_u64 must report overflow for 2^64, 3301^40");
    {
        bool ok = true;
        for (int i = 0; i < 2000; i++)
            if (gfx_rand_below(&rng, 7) >= 7 || gfx_rand_below(&rng, 1) != 0) ok = false;
        tg_ok(&g, ok, "gfx_rand_below out of range");
    }
    buf[0] = 0;
    gfx_format_count(log10(4080.0), 4080, true, buf, sizeof buf);
    {   /* digit grouping ("4,080", "4 080", "4'080") is a presentation choice: compare the digits only */
        char dg[128];
        size_t nd = 0;
        for (size_t i = 0; buf[i] && nd + 1 < sizeof dg; i++)
            if (buf[i] >= '0' && buf[i] <= '9') dg[nd++] = buf[i];
        dg[nd] = 0;
        tg_ok(&g, strcmp(dg, "4080") == 0, "gfx_format_count(4080) = \"%s\"", buf);
    }
    buf[0] = 0;
    gfx_format_count(139.143761, 0, false, buf, sizeof buf);
    tg_ok(&g, strstr(buf, "139") != NULL, "gfx_format_count(10^139.14) = \"%s\" (should mention the exponent 139)", buf);
    tg_ok(&g, gfx_err_str(GFX_ERR_NOMEM) != NULL && gfx_err_str(GFX_OK) != NULL, "gfx_err_str returned NULL");
    tg_end(&g);
}

static void t_aes(tctx *T)
{
    gf_field F, Q;
    msgbuf mb;
    gf_limb a, b, r;
    mb_init(&mb);
    if (!t_check(T, field_code(&F, 2, 8, 0x11B) == GFX_OK, "gf_init GF(2^8) with the AES polynomial 0x11B")) {
        gf_free(&F);
        return;
    }
    if (F.kind != GF_TABLE || F.w != 1 || F.q != 256 || F.p != 2 || F.k != 8) mb_add(&mb, "kind %d w %u q %" PRIu64, F.kind, F.w, F.q);
    a = 0x53; b = 0xCA;
    gf_mul(&F, &r, &a, &b);
    if (r != 1) mb_add(&mb, "0x53*0xCA = %02X", r);
    a = 0x63;
    gf_sqr(&F, &r, &a);
    if (r != 0xC2) mb_add(&mb, "0x63^2 = %02X", r);
    a = 0xC2;
    gf_sqr(&F, &r, &a);
    if (r != 0x35) mb_add(&mb, "0xC2^2 = %02X", r);
    a = 0x57; b = 0x83;
    gf_mul(&F, &r, &a, &b);
    if (r != 0xC1) mb_add(&mb, "0x57*0x83 = %02X (FIPS-197)", r);
    a = 0x53;
    if (!gf_inv(&F, &r, &a) || r != 0xCA) mb_add(&mb, "inv(0x53) = %02X", r);
    if (gf1_mul(&F, 0x53, 0xCA) != 1 || gf1_inv(&F, 0x53) != 0xCA || gf1_mul(&F, 0x63, 0x63) != 0xC2) mb_add(&mb, "gf1_* fast paths");
    a = 3;
    if (gf_mult_order(&F, &a) != 255) mb_add(&mb, "ord(0x03) = %" PRIu64 " (want 255)", gf_mult_order(&F, &a));
    a = 2;
    if (gf_mult_order(&F, &a) != 51) mb_add(&mb, "ord(0x02) = %" PRIu64 " (want 51: AES is not primitive)", gf_mult_order(&F, &a));
    if (field_code(&Q, 2, 8, 0x11D) == GFX_OK) {
        if (gf_mult_order(&Q, &a) != 255) mb_add(&mb, "0x11D: ord(0x02) = %" PRIu64 " (want 255)", gf_mult_order(&Q, &a));
    } else mb_add(&mb, "gf_init 0x11D failed");
    gf_free(&Q);
    t_check(T, mb.bad == 0, "AES field: 0x53*0xCA = 01, 0x63^2 = C2, 0xC2^2 = 35, 0x57*0x83 = C1, ord(03) = 255, ord(02) = 51%s", mb.s);
    gf_free(&F);
}

static void t_irr_lists(tctx *T)
{
    poly_iter it;
    uint32_t f[GF_MAX_K + 1], cnt = 0, prim = 0;
    uint64_t code = 0;
    msgbuf mb;
    char lab[64], want[64];
    mb_init(&mb);
    poly_iter_init(&it, 2, 8);
    while (poly_iter_next(&it, f)) {
        bool known = false;
        if (!poly_code_u64(2, 8, f, &code)) {
            mb_add(&mb, "poly_code_u64 failed at #%u", cnt);
            break;
        }
        if (cnt < 30 && code != IRR8[cnt]) mb_add(&mb, "#%u is 0x%03" PRIX64 " (want 0x%03X)", cnt, code, IRR8[cnt]);
        if (!poly_is_irreducible(2, 8, f)) mb_add(&mb, "0x%03" PRIX64 " fails poly_is_irreducible", code);
        poly_label_fmt(2, 8, f, GFX_NUMFMT_HEX, lab, sizeof lab);      /* the hex number format (decimal is the default) */
        snprintf(want, sizeof want, "0x%03" PRIX64, code);
        if (!streq_ci(lab, want)) mb_add(&mb, "poly_label_fmt(HEX) = \"%s\" (want %s)", lab, want);
        if (poly_is_primitive(2, 8, f, &known) && known) prim++;
        if (!known) mb_add(&mb, "poly_is_primitive: unknown for GF(2^8)");
        if (++cnt > 40) break;
    }
    if (cnt != 30) mb_add(&mb, "iterator yielded %u polynomials (want 30)", cnt);
    if (prim != 16) mb_add(&mb, "%u primitive (want phi(255)/8 = 16)", prim);
    code_to_poly(2, 8, 0x101, f);
    if (poly_is_irreducible(2, 8, f)) mb_add(&mb, "x^8+1 reported irreducible");
    code_to_poly(2, 8, 0x11B, f);
    if (poly_weight(8, f) != 5) mb_add(&mb, "poly_weight(0x11B) = %u", poly_weight(8, f));
    {
        uint32_t rcp[GF_MAX_K + 1];
        uint64_t rc = 0;
        bool known = true;
        poly_reciprocal(2, 8, f, rcp);
        if (!poly_code_u64(2, 8, rcp, &rc) || rc != 0x1B1) mb_add(&mb, "reciprocal of 0x11B = 0x%03" PRIX64 " (want 0x1B1)", rc);
        if (poly_is_primitive(2, 8, f, &known)) mb_add(&mb, "0x11B reported primitive");
        code_to_poly(2, 8, 0x11D, f);
        if (!poly_is_primitive(2, 8, f, &known) || !known) mb_add(&mb, "0x11D not reported primitive");
    }
    t_check(T, mb.bad == 0, "the 30 degree-8 binary IRRs in code order 0x11B 0x11D 0x12B ... 0x1F9, labels, 16 primitive, "
            "reciprocal(0x11B) = 0x1B1%s", mb.s);

    /* k = 1: exactly one solar system, "x" (SPEC 1.2) */
    mb_init(&mb);
    poly_iter_init(&it, 5, 1);
    cnt = 0;
    while (poly_iter_next(&it, f) && cnt < 5) {
        if (f[0] != 0 || f[1] != 1) mb_add(&mb, "yielded {%u, %u}", f[0], f[1]);
        cnt++;
    }
    if (cnt != 1) mb_add(&mb, "%u polynomials", cnt);
    f[0] = 0; f[1] = 1;
    poly_format(5, 1, f, lab, sizeof lab);
    if (strcmp(lab, "x") != 0) mb_add(&mb, "poly_format = \"%s\"", lab);
    t_check(T, mb.bad == 0, "k = 1: the iterator yields exactly the one solar system x%s", mb.s);
}

static void t_counts(tctx *T)
{
    static const struct {
        uint32_t p, k;
        uint64_t n;
    } C[] = {{3, 3, 8}, {2, 4, 3}, {2, 16, 4080}, {2, 8, 30}, {3, 10, 5880}, {7, 2, 21}, {5, 3, 40}, {3, 4, 18},
             {2, 10, 99}, {3, 5, 48}};
    /* k = 1 is left out on purpose: Gauss gives p monic linear polynomials, while the iterator yields the single
     * conventional solar system "x" (SPEC 1.2); t_irr_lists checks the iterator side. */
    for (size_t i = 0; i < sizeof C / sizeof C[0]; i++) {
        uint64_t exact = 0, cnt = 0, prev = 0, code = 0;
        double lg = -1;
        bool fits = poly_count_irreducible(C[i].p, C[i].k, &exact, &lg);
        poly_iter it;
        uint32_t f[GF_MAX_K + 1];
        msgbuf mb;
        mb_init(&mb);
        if (!fits || exact != C[i].n) mb_add(&mb, "formula gave %" PRIu64 " (fits %d)", exact, fits);
        if (fabs(lg - log10((double)C[i].n)) > 1e-9) mb_add(&mb, "log10 %.9f", lg);
        poly_iter_init(&it, C[i].p, C[i].k);
        while (poly_iter_next(&it, f)) {
            cnt++;
            if (f[C[i].k] != 1) mb_add(&mb, "not monic");
            if (!poly_code_u64(C[i].p, C[i].k, f, &code) || (cnt > 1 && code <= prev)) {
                mb_add(&mb, "codes not increasing at #%" PRIu64, cnt);
                break;
            }
            prev = code;
            if (cnt <= 64 && !poly_is_irreducible(C[i].p, C[i].k, f)) mb_add(&mb, "#%" PRIu64 " not irreducible", cnt);
            if (cnt > C[i].n + 5) break;
        }
        if (cnt != C[i].n) mb_add(&mb, "enumeration gave %" PRIu64, cnt);
        t_check(T, mb.bad == 0, "N_%u(%u) = %" PRIu64 " (Gauss formula and enumeration)%s", C[i].p, C[i].k, C[i].n, mb.s);
    }
    {
        uint64_t exact = 0;
        double lg = 0;
        bool fits = poly_count_irreducible(3301, 40, &exact, &lg);
        t_check(T, !fits && fabs(lg - 139.143761) < 1e-4, "N_3301(40): log10 = %.6f (want 139.143761 = log10(1.39e139)), "
                "exact count does not fit in 64 bits (fits = %d)", lg, fits);
    }
}

/* Exhaustive check of a small field against the digit-level reference. */
static void exhaustive_field(tctx *T, uint32_t p, uint32_t k, const uint32_t *f)
{
    gf_field F;
    reff R;
    char pl[160], fs[64];
    uint32_t q, *dig, *mulR, *mulE, *addE, d3[GF_MAX_K];
    tgroup g;
    poly_format(p, k, f, pl, sizeof pl);
    snprintf(fs, sizeof fs, "GF(%u^%u)", p, k);
    if (!t_check(T, field_poly(&F, p, k, f) == GFX_OK, "%s %s: gf_init", fs, pl)) {
        gf_free(&F);
        return;
    }
    q = (uint32_t)F.q;
    if (!t_check(T, F.kind == GF_TABLE && F.w == 1 && q >= 4 && q <= 4096, "%s %s: GF_TABLE with one limb (kind %d, w %u)", fs, pl, F.kind, F.w)) {
        gf_free(&F);
        return;
    }
    reff_init(&R, &F);
    dig = (uint32_t *)xcalloc((size_t)q * k, sizeof(uint32_t));
    mulR = (uint32_t *)xcalloc((size_t)q * q, sizeof(uint32_t));
    mulE = (uint32_t *)xcalloc((size_t)q * q, sizeof(uint32_t));
    addE = (uint32_t *)xcalloc((size_t)q * q, sizeof(uint32_t));
    for (uint32_t v = 0; v < q; v++) {
        uint32_t x = v;
        for (uint32_t t = 0; t < k; t++) {
            dig[(size_t)v * k + t] = x % p;
            x /= p;
        }
    }
    tg_begin(&g, T, "%s %s: every product/sum/difference vs schoolbook reference and gf1_* paths; ring axioms on all "
             "triples; inverses, powers, Frobenius, subfield degrees, orders, conversions", fs, pl);
    for (uint32_t a = 0; a < q; a++)
        for (uint32_t b = 0; b < q; b++) {
            gf_limb A = a, B = b, r = 0, s = 0;
            uint32_t want = 0, pw = 1, sum = 0;
            ref_mul(&R, dig + (size_t)a * k, dig + (size_t)b * k, d3);
            for (uint32_t t = 0; t < k; t++) {
                want += d3[t] * pw;
                sum += ((dig[(size_t)a * k + t] + dig[(size_t)b * k + t]) % p) * pw;
                pw *= p;
            }
            mulR[(size_t)a * q + b] = want;
            gf_mul(&F, &r, &A, &B);
            mulE[(size_t)a * q + b] = r;
            tg_ok(&g, r == want && gf1_mul(&F, a, b) == want, "%u*%u = %u (gf1 %u), reference %u", a, b, r, gf1_mul(&F, a, b), want);
            gf_add(&F, &s, &A, &B);
            addE[(size_t)a * q + b] = s;
            tg_ok(&g, s == sum && gf1_add(&F, a, b) == sum, "%u+%u = %u, reference %u", a, b, s, sum);
        }
    for (uint32_t a = 0; a < q; a++)
        for (uint32_t b = 0; b < q; b++) {
            gf_limb A = a, B = b, d = 0;
            gf_sub(&F, &d, &A, &B);
            tg_ok(&g, addE[(size_t)d * q + b] == a && gf1_sub(&F, a, b) == d, "(%u-%u)+%u != %u", a, b, b, a);
        }
    /* ring axioms over all triples, on the core's own tables */
    for (uint32_t a = 0; a < q; a++)
        for (uint32_t b = 0; b < q; b++) {
            uint32_t ab = mulE[(size_t)a * q + b];
            bool ok = mulE[(size_t)b * q + a] == ab;
            for (uint32_t c = 0; c < q && ok; c++) {
                if (mulE[(size_t)ab * q + c] != mulE[(size_t)a * q + mulE[(size_t)b * q + c]]) ok = false;
                if (mulE[(size_t)a * q + addE[(size_t)b * q + c]] != addE[(size_t)ab * q + mulE[(size_t)a * q + c]]) ok = false;
                if (addE[(size_t)addE[(size_t)a * q + b] * q + c] != addE[(size_t)a * q + addE[(size_t)b * q + c]]) ok = false;
            }
            tg_ok(&g, ok, "commutativity/associativity/distributivity fails for a = %u, b = %u", a, b);
        }
    for (uint32_t a = 0; a < q; a++) {
        gf_limb A = a, r = 7, x = 0;
        uint32_t pw, e, deg = 0;
        uint64_t ord = 0;
        char buf[64];
        uint32_t dg[GF_MAX_K];
        gf_neg(&F, &r, &A);
        tg_ok(&g, addE[(size_t)a * q + r] == 0 && gf1_neg(&F, a) == r, "-%u = %u", a, r);
        tg_ok(&g, mulE[a] == 0 && mulE[(size_t)a * q + 1] == a && addE[a] == a, "identities for %u", a);
        if (a == 0) {
            r = 5;
            tg_ok(&g, !gf_inv(&F, &r, &A) && r == 0 && gf1_inv(&F, 0) == 0, "inv(0) must return false and 0");
        } else {
            bool ok = gf_inv(&F, &r, &A);
            tg_ok(&g, ok && mulR[(size_t)a * q + r] == 1 && gf1_inv(&F, a) == r, "inv(%u) = %u", a, r);
            if (F.inv_tab) tg_ok(&g, F.inv_tab[a] == r, "inv_tab[%u]", a);
            gf_pow_u64(&F, &x, &A, q - 1);
            tg_ok(&g, x == 1, "%u^(q-1) = %u", a, x);
        }
        gf_pow_u64(&F, &x, &A, 0);
        tg_ok(&g, x == 1, "%u^0 = %u (0^0 must be 1)", a, x);
        gf_pow_u64(&F, &x, &A, q);
        tg_ok(&g, x == a, "%u^q = %u", a, x);
        gf_sqr(&F, &x, &A);
        tg_ok(&g, x == mulR[(size_t)a * q + a], "%u^2", a);
        for (pw = 1, e = 0; e < p; e++) pw = mulR[(size_t)pw * q + a];
        if (a == 0) pw = 0;
        gf_frobenius(&F, &x, &A);
        tg_ok(&g, x == pw, "frobenius(%u) = %u, reference %u", a, x, pw);
        /* subfield degree: least d | k with a^(p^d) = a */
        {
            uint32_t y = a;
            for (uint32_t d = 1; d <= k; d++) {
                uint32_t z = 1;
                for (e = 0; e < p; e++) z = mulR[(size_t)z * q + y];
                y = (y == 0) ? 0 : z;
                if (k % d == 0 && y == a) {
                    deg = d;
                    break;
                }
            }
        }
        tg_ok(&g, gf_subfield_degree(&F, &A) == deg, "subfield degree of %u = %u, reference %u", a, gf_subfield_degree(&F, &A), deg);
        if (a) {
            uint32_t y = a;
            ord = 1;
            while (y != 1) {
                y = mulR[(size_t)y * q + a];
                ord++;
            }
            tg_ok(&g, gf_mult_order(&F, &A) == ord, "order of %u = %" PRIu64 ", reference %" PRIu64, a, gf_mult_order(&F, &A), ord);
        }
        /* conversions */
        gf_from_u64(&F, &x, a);
        tg_ok(&g, x == a && el_u64(&F, &x) == a, "gf_from_u64/gf_to_u64(%u)", a);
        gf_from_u64(&F, &x, (uint64_t)a + 5ull * q);
        tg_ok(&g, x == a, "gf_from_u64(%u + 5q) must fold to %u", a, a);
        gf_to_digits(&F, &A, dg);
        tg_ok(&g, memcmp(dg, dig + (size_t)a * k, k * sizeof(uint32_t)) == 0, "gf_to_digits(%u)", a);
        gf_from_digits(&F, &x, dig + (size_t)a * k);
        tg_ok(&g, x == a, "gf_from_digits(%u)", a);
        tg_ok(&g, gf_canon_mod(&F, &A, 1) == 0 && gf_canon_mod(&F, &A, 26) == a % 26 && gf_canon_mod(&F, &A, 29) == a % 29 &&
                      gf_canon_mod(&F, &A, 7) == a % 7, "gf_canon_mod(%u)", a);
        tg_ok(&g, gf_is_zero(&F, &A) == (a == 0) && gf_is_one(&F, &A) == (a == 1), "gf_is_zero/gf_is_one(%u)", a);
        gf_format(&F, &A, buf, sizeof buf, 0);
        tg_ok(&g, (uint32_t)strtoul(buf, NULL, 10) == a, "gf_format style 0 of %u = \"%s\"", a, buf);
        tg_ok(&g, gf_hash(&F, &A) == gf_hash(&F, &A), "gf_hash not deterministic");
    }
    {
        gf_limb z = 3, o = 9;
        gf_set_zero(&F, &z);
        gf_set_one(&F, &o);
        tg_ok(&g, z == 0 && o == 1, "gf_set_zero/gf_set_one");
    }
    tg_end(&g);
    free(dig);
    free(mulR);
    free(mulE);
    free(addE);
    gf_free(&F);
}

static void t_small_fields(tctx *T)
{
    static const uint32_t PK[3][2] = {{2, 4}, {3, 3}, {7, 2}};
    for (int i = 0; i < 3; i++) {
        poly_iter it;
        uint32_t f[GF_MAX_K + 1];
        poly_iter_init(&it, PK[i][0], PK[i][1]);
        while (poly_iter_next(&it, f)) {
            exhaustive_field(T, PK[i][0], PK[i][1], f);
            if (T->quick) break;
        }
        if (T->quick) t_skip(T, "GF(%u^%u): only the first IRR checked exhaustively (--quick)", PK[i][0], PK[i][1]);
    }
    /* text forms (SPEC 1.3, 1.4) */
    {
        gf_field F;
        msgbuf mb;
        char buf[128];
        gf_limb a;
        static const struct {
            uint32_t v;
            const char *s;
        } P27[] = {{9, "x^2"}, {6, "2x"}, {3, "x"}, {1, "1"}, {0, "0"}, {5, "x + 2"}, {26, "2x^2 + 2x + 2"}};
        mb_init(&mb);
        if (field_code(&F, 3, 3, 34) == GFX_OK) {
            for (size_t i = 0; i < sizeof P27 / sizeof P27[0]; i++) {
                a = P27[i].v;
                gf_format(&F, &a, buf, sizeof buf, 2);
                if (strcmp(buf, P27[i].s) != 0) mb_add(&mb, "GF(27) %u -> \"%s\" (want \"%s\")", P27[i].v, buf, P27[i].s);
            }
        } else mb_add(&mb, "gf_init GF(27)");
        gf_free(&F);
        if (field_code(&F, 2, 8, 0x11B) == GFX_OK) {
            a = 0x6D;
            gf_format(&F, &a, buf, sizeof buf, 2);
            if (strcmp(buf, "x^6 + x^5 + x^3 + x^2 + 1") != 0) mb_add(&mb, "0x6D style 2 -> \"%s\"", buf);
            gf_format(&F, &a, buf, sizeof buf, 1);
            if (!streq_ci(buf, "0x6D")) mb_add(&mb, "0x6D style 1 -> \"%s\"", buf);
            gf_format(&F, &a, buf, sizeof buf, 0);
            if (strcmp(buf, "109") != 0) mb_add(&mb, "0x6D style 0 -> \"%s\"", buf);
        } else mb_add(&mb, "gf_init AES");
        gf_free(&F);
        t_check(T, mb.bad == 0, "gf_format: GF(27) 9 = x^2, 6 = 2x, 3 = x; GF(256) 0x6D = x^6 + x^5 + x^3 + x^2 + 1, \"0x6D\", \"109\"%s", mb.s);
    }
}

/* Random checks for a large field against the digit-level reference. */
static void random_field(tctx *T, const char *name, gf_field *F, gf_kind kind, uint32_t w, uint32_t iters, uint32_t piters)
{
    reff R;
    tgroup g;
    uint64_t qm1[BIGW], qq[BIGW], qm2[BIGW], rng = 0x5EED0000ull ^ F->p ^ ((uint64_t)F->k << 40);
    uint32_t nq1, nq, nq2, da[GF_MAX_K], db[GF_MAX_K], dr[GF_MAX_K], dx[GF_MAX_K];
    gf_limb *a = el_new(F, 1), *b = el_new(F, 1), *c = el_new(F, 1), *r = el_new(F, 1), *s = el_new(F, 1), *t = el_new(F, 1),
            *u = el_new(F, 1);
    const uint32_t k = F->k, wl = F->w;
    reff_init(&R, F);
    nq1 = big_pow_minus(F->p, k, 1, qm1);
    nq = big_pow_minus(F->p, k, 0, qq);
    nq2 = big_pow_minus(F->p, k, 2, qm2);
    tg_begin(&g, T, "%s: kind %s, %u limb(s); %u random products/inverses/axioms vs schoolbook reference, %u power, "
             "Frobenius, subfield and order checks", name, kind == GF_PRIME ? "GF_PRIME" : kind == GF_TABLE ? "GF_TABLE" : "GF_POLY",
             w, iters, piters);
    if (!tg_ok(&g, F->kind == kind && F->w == w, "kind %d, w %u", F->kind, F->w)) goto out;
    for (uint32_t it = 0; it < iters; it++) {
        el_rand_nonzero(F, &rng, a);
        el_rand(F, &rng, b);
        el_rand(F, &rng, c);
        gf_to_digits(F, a, da);
        gf_to_digits(F, b, db);
        gf_mul(F, r, a, b);
        gf_to_digits(F, r, dr);
        ref_mul(&R, da, db, dx);
        tg_ok(&g, ref_equal(&R, dr, dx), "product differs from the schoolbook reference (iteration %u)", it);
        tg_ok(&g, gf_inv(F, s, a), "gf_inv returned false for a nonzero element");
        gf_to_digits(F, s, dr);
        ref_mul(&R, da, dr, dx);
        tg_ok(&g, ref_is_one(&R, dx), "a * inv(a) != 1 (reference product)");
        gf_mul(F, t, b, b);
        gf_sqr(F, u, b);
        tg_ok(&g, gf_equal(F, t, u), "gf_sqr(b) != b*b");
        /* (ab)c = a(bc), a(b+c) = ab + ac */
        gf_mul(F, t, r, c);
        gf_mul(F, u, b, c);
        gf_mul(F, u, a, u);
        tg_ok(&g, gf_equal(F, t, u), "associativity");
        gf_add(F, t, b, c);
        gf_mul(F, t, a, t);
        gf_mul(F, u, a, c);
        gf_add(F, u, r, u);
        tg_ok(&g, gf_equal(F, t, u), "distributivity");
        gf_add(F, t, a, b);
        gf_sub(F, t, t, b);
        tg_ok(&g, gf_equal(F, t, a), "(a+b)-b != a");
        gf_neg(F, t, a);
        gf_add(F, t, t, a);
        tg_ok(&g, gf_is_zero(F, t), "a + (-a) != 0");
        memcpy(t, a, wl * sizeof(gf_limb)); /* aliasing: output = first input */
        gf_mul(F, t, t, b);
        tg_ok(&g, gf_equal(F, t, r), "gf_mul with aliased output");
        if (wl == 1) {
            tg_ok(&g, gf1_mul(F, a[0], b[0]) == r[0] && gf1_inv(F, a[0]) == s[0], "gf1_mul/gf1_inv disagree with gf_mul/gf_inv");
            gf_add(F, t, a, b);
            gf_sub(F, u, a, b);
            tg_ok(&g, gf1_add(F, a[0], b[0]) == t[0] && gf1_sub(F, a[0], b[0]) == u[0], "gf1_add/gf1_sub disagree");
            gf_neg(F, t, a);
            tg_ok(&g, gf1_neg(F, a[0]) == t[0], "gf1_neg disagrees");
        }
    }
    for (uint32_t it = 0; it < piters; it++) {
        uint32_t deg = 0;
        el_rand_nonzero(F, &rng, a);
        gf_to_digits(F, a, da);
        gf_pow(F, r, a, qm1, nq1);
        tg_ok(&g, gf_is_one(F, r), "a^(q-1) != 1");
        gf_pow(F, r, a, qq, nq);
        tg_ok(&g, gf_equal(F, r, a), "a^q != a");
        gf_pow(F, r, a, qm2, nq2);
        gf_inv(F, s, a);
        tg_ok(&g, gf_equal(F, r, s), "a^(q-2) != inv(a)");
        {
            uint64_t pe = F->p;
            gf_frobenius(F, r, a);
            gf_to_digits(F, r, dr);
            ref_pow(&R, da, &pe, 1, dx);
            tg_ok(&g, ref_equal(&R, dr, dx), "gf_frobenius(a) != a^p (reference)");
            memcpy(dx, da, k * sizeof(uint32_t));
            for (uint32_t d = 1; d <= k; d++) {
                ref_pow(&R, dx, &pe, 1, db);
                memcpy(dx, db, k * sizeof(uint32_t));
                if (k % d == 0 && ref_equal(&R, dx, da)) {
                    deg = d;
                    break;
                }
            }
            tg_ok(&g, gf_subfield_degree(F, a) == deg, "subfield degree %u, reference %u", gf_subfield_degree(F, a), deg);
        }
        if (F->q != 0) {
            uint64_t o = gf_mult_order(F, a), pr[64];
            uint32_t np;
            if (tg_ok(&g, o != 0 && (F->q - 1) % o == 0, "gf_mult_order = %" PRIu64 " does not divide q-1", o)) {
                gf_pow_u64(F, r, a, o);
                tg_ok(&g, gf_is_one(F, r), "a^ord != 1");
                np = (o < (1ull << 44)) ? trial_primes(o, pr) : 0;
                if (o >= (1ull << 44)) {
                    uint32_t ex[64];
                    np = gfx_factor_u64(o, pr, ex);
                }
                for (uint32_t i = 0; i < np; i++) {
                    gf_pow_u64(F, r, a, o / pr[i]);
                    tg_ok(&g, !gf_is_one(F, r), "a^(ord/%" PRIu64 ") = 1: order not minimal", pr[i]);
                }
            }
        }
    }
    gf_from_u64(F, a, F->p > 5 ? 5 : 1);
    tg_ok(&g, gf_subfield_degree(F, a) == 1, "a constant of GF(p) must have subfield degree 1");
    gf_set_one(F, a);
    tg_ok(&g, gf_subfield_degree(F, a) == 1 && gf_is_one(F, a), "subfield degree of 1");
    gf_set_zero(F, a);
    tg_ok(&g, !gf_inv(F, b, a) && gf_is_zero(F, b), "inv(0) must return false and set 0");
out:
    tg_end(&g);
    free(a);
    free(b);
    free(c);
    free(r);
    free(s);
    free(t);
    free(u);
}

static void t_big_fields(tctx *T)
{
    static const struct {
        const char *name;
        uint32_t p, k;
        int how; /* 0 first IRR, 1 sampled (seed 1) */
        gf_kind kind;
        uint32_t w;
        bool slow;
    } BF[] = {{"GF(2^16)", 2, 16, 0, GF_TABLE, 1, false},
              {"GF(3^10)", 3, 10, 0, GF_TABLE, 1, false},
              {"GF(65537)", 65537, 1, 0, GF_PRIME, 1, false},
              {"GF(3301^40) (sampled IRR)", 3301, 40, 1, GF_POLY, 40, false},
              {"GF(2^20) (largest table field)", 2, 20, 0, GF_TABLE, 1, false},
              {"GF(2^21) (first GF_POLY binary field)", 2, 21, 0, GF_POLY, 21, false},
              {"GF(4294967291) (prime field without inverse table)", 4294967291u, 1, 0, GF_PRIME, 1, false},
              {"GF(4294967291^2) (q just below 2^64)", 4294967291u, 2, 0, GF_POLY, 2, false},
              {"GF(3301^4)", 3301, 4, 0, GF_POLY, 4, false},
              {"GF(2^128) (k = GF_MAX_K)", 2, 128, 0, GF_POLY, 128, true}};
    for (size_t i = 0; i < sizeof BF / sizeof BF[0]; i++) {
        gf_field F;
        int rc;
        bool table = BF[i].w == 1;
        if (BF[i].slow && T->quick) {
            t_skip(T, "%s (--quick)", BF[i].name);
            continue;
        }
        rc = BF[i].how ? field_sampled(&F, BF[i].p, BF[i].k, 1) : field_first(&F, BF[i].p, BF[i].k);
        if (t_check(T, rc == GFX_OK, "%s: gf_init (%s)", BF[i].name, gfx_err_str(rc)))
            random_field(T, BF[i].name, &F, BF[i].kind, BF[i].w, table ? (T->quick ? 500u : 4000u) : (T->quick ? 40u : 300u),
                         T->quick ? 2u : (BF[i].k >= 40 ? 4u : 8u));
        gf_free(&F);
    }
    {   /* GF_TABLE consistency: the doubled exp table and the log table invert each other */
        gf_field F;
        tgroup g;
        tg_begin(&g, T, "GF(2^16) and GF(3^10) log/exp/zech tables are consistent (g^log(a) = a)");
        for (int j = 0; j < 2; j++) {
            if (field_first(&F, j ? 3 : 2, j ? 10 : 16) == GFX_OK && F.kind == GF_TABLE && F.exp_tab && F.log_tab) {
                uint32_t q = (uint32_t)F.q;
                for (uint32_t a = 1; a < q; a += 7) tg_ok(&g, F.exp_tab[F.log_tab[a]] == a, "exp[log[%u]] != %u", a, a);
                tg_ok(&g, F.log_tab[0] == UINT32_MAX, "log_tab[0] != UINT32_MAX");
                if (F.p > 2) tg_ok(&g, F.zech_tab != NULL, "p > 2 table field without zech_tab");
            } else tg_ok(&g, false, "gf_init / tables missing");
            gf_free(&F);
        }
        tg_end(&g);
    }
}

static void t_poly_text(tctx *T)
{
    tgroup g;
    uint32_t f[GF_MAX_K + 1], h[GF_MAX_K + 1], k2 = 0;
    char buf[4096], lab[96];
    poly_iter it;
    tg_begin(&g, T, "poly_parse/poly_format/poly_label round trips (30 binary octics, 8 cubics, sampled degree-40 IRR, forms)");
    for (int i = 0; i < 30; i++) {
        code_to_poly(2, 8, IRR8[i], f);
        poly_format(2, 8, f, buf, sizeof buf);
        tg_ok(&g, poly_parse(2, buf, h, &k2) == GFX_OK && k2 == 8 && memcmp(f, h, 9 * sizeof(uint32_t)) == 0, "format->parse \"%s\"", buf);
        poly_label(2, 8, f, lab, sizeof lab);
        tg_ok(&g, poly_parse(2, lab, h, &k2) == GFX_OK && k2 == 8 && memcmp(f, h, 9 * sizeof(uint32_t)) == 0, "label->parse \"%s\"", lab);
        snprintf(lab, sizeof lab, "%u", IRR8[i]);
        tg_ok(&g, poly_parse(2, lab, h, &k2) == GFX_OK && k2 == 8 && memcmp(f, h, 9 * sizeof(uint32_t)) == 0, "decimal code \"%s\"", lab);
        snprintf(lab, sizeof lab, "%u,%u,%u,%u,%u,%u,%u,%u,%u", f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8]);
        tg_ok(&g, poly_parse(2, lab, h, &k2) == GFX_OK && k2 == 8 && memcmp(f, h, 9 * sizeof(uint32_t)) == 0, "coefficient list \"%s\"", lab);
    }
    code_to_poly(2, 8, 0x11B, f);
    poly_format(2, 8, f, buf, sizeof buf);
    tg_ok(&g, strcmp(buf, "x^8 + x^4 + x^3 + x + 1") == 0, "AES poly_format = \"%s\"", buf);
    tg_ok(&g, poly_parse(2, "x^8+x^4+x^3+x+1", h, &k2) == GFX_OK && k2 == 8 && memcmp(f, h, 9 * sizeof(uint32_t)) == 0, "compact \"x^8+x^4+x^3+x+1\"");
    tg_ok(&g, poly_parse(2, "0x11b", h, &k2) == GFX_OK && k2 == 8 && memcmp(f, h, 9 * sizeof(uint32_t)) == 0, "lower-case hex \"0x11b\"");
    poly_iter_init(&it, 3, 3);
    while (poly_iter_next(&it, f)) {
        poly_format(3, 3, f, buf, sizeof buf);
        tg_ok(&g, poly_parse(3, buf, h, &k2) == GFX_OK && k2 == 3 && memcmp(f, h, 4 * sizeof(uint32_t)) == 0, "cubic \"%s\"", buf);
        poly_label(3, 3, f, lab, sizeof lab);
        tg_ok(&g, poly_parse(3, lab, h, &k2) == GFX_OK && k2 == 3 && memcmp(f, h, 4 * sizeof(uint32_t)) == 0, "cubic label \"%s\"", lab);
    }
    f[0] = 1; f[1] = 2; f[2] = 0; f[3] = 1;
    poly_format(3, 3, f, buf, sizeof buf);
    tg_ok(&g, strcmp(buf, "x^3 + 2x + 1") == 0, "poly_format(x^3+2x+1) = \"%s\"", buf);
    poly_label(3, 3, f, lab, sizeof lab);
    tg_ok(&g, strcmp(lab, "34") == 0, "poly_label(x^3+2x+1) = \"%s\" (want the decimal code 34)", lab);
    tg_ok(&g, poly_parse(3, "34", h, &k2) == GFX_OK && k2 == 3 && memcmp(f, h, 4 * sizeof(uint32_t)) == 0, "parse \"34\" over GF(3)");
    tg_ok(&g, poly_parse(5, "x", h, &k2) == GFX_OK && k2 == 1 && h[0] == 0 && h[1] == 1, "parse \"x\" (k = 1)");
    tg_ok(&g, poly_parse(2, "x^8 + x^4 + banana", h, &k2) != GFX_OK, "garbage must not parse");
    tg_ok(&g, poly_parse(2, "", h, &k2) != GFX_OK, "empty text must not parse");
    {
        poly_sampler s;
        poly_sampler_init(&s, 3301, 40, 1);
        if (tg_ok(&g, poly_sampler_next(&s, f), "poly_sampler_next(3301, 40)")) {
            poly_format(3301, 40, f, buf, sizeof buf);
            tg_ok(&g, poly_parse(3301, buf, h, &k2) == GFX_OK && k2 == 40 && memcmp(f, h, 41 * sizeof(uint32_t)) == 0,
                  "degree-40 format->parse round trip");
            poly_label(3301, 40, f, lab, sizeof lab);
            tg_ok(&g, lab[0] != 0, "empty label for a degree-40 polynomial");
        }
    }
    tg_end(&g);
}

static void t_sampler(tctx *T)
{
    poly_sampler a, b, c;
    uint32_t fa[GF_MAX_K + 1], fb[GF_MAX_K + 1], fc[GF_MAX_K + 1];
    msgbuf mb;
    bool differ = false;
    mb_init(&mb);
    poly_sampler_init(&a, 3301, 40, 7);
    poly_sampler_init(&b, 3301, 40, 7);
    poly_sampler_init(&c, 3301, 40, 8);
    for (int i = 0; i < 3; i++) {
        if (!poly_sampler_next(&a, fa) || !poly_sampler_next(&b, fb) || !poly_sampler_next(&c, fc)) {
            mb_add(&mb, "poly_sampler_next failed");
            break;
        }
        if (memcmp(fa, fb, 41 * sizeof(uint32_t)) != 0) mb_add(&mb, "same seed, different polynomial #%d", i);
        if (memcmp(fa, fc, 41 * sizeof(uint32_t)) != 0) differ = true;
        if (fa[40] != 1 || !poly_is_irreducible(3301, 40, fa)) mb_add(&mb, "sample #%d not monic irreducible", i);
    }
    if (!differ) mb_add(&mb, "seeds 7 and 8 gave the same polynomials");
    t_check(T, mb.bad == 0, "poly_sampler: deterministic per seed, seeds differ, samples monic irreducible (GF(3301^40))%s", mb.s);
}

static void sec_fields(tctx *T)
{
    t_numtheory(T);
    t_aes(T);
    t_irr_lists(T);
    t_counts(T);
    t_small_fields(T);
    t_big_fields(T);
    t_poly_text(T);
    t_sampler(T);
}

/* ================================================================================================
 * 2. Chains: SPEC 11 fixtures, research oracles, rules, roots, symmetric copies, DET blocks
 * ================================================================================================ */

typedef struct {
    chain_status status;       /* CH_LOOP, CH_BLOCKED or CH_BLOCKED_ZERO */
    uint32_t len;              /* loop length or rounds */
    int64_t zeros;             /* expected zero_events, -1 = not checked */
    bool detect;               /* run with symmetry detection and check the first copy */
    uint32_t copy_round;       /* 0 = no copy expected */
    uint64_t copy_lambda;
    uint32_t copy_rot;
    const uint64_t *dead;      /* expected dead planet (blocked chains) */
    int64_t back;              /* expected backward rounds to the root, -1 = no backward test */
    const uint64_t *root;
    int64_t strict_first_zero; /* -1 = no strict-rule run; 0 = no zero inverse; r = first round with a zero inverse */
    const fxdet *det;          /* expected DET stream prefix */
    const fxblk *blk;          /* expected DET block structure (loops) */
} expect_t;

static const fxdet *find_det(uint32_t mod)
{
    for (int i = 0; i < 30; i++)
        if (FX_DET[i].mod == mod) return &FX_DET[i];
    return NULL;
}

static const fxblk *find_blk(uint32_t mod)
{
    for (int i = 0; i < 14; i++)
        if (FX_BLOCKS[i].mod == mod) return &FX_BLOCKS[i];
    return NULL;
}

static const char *status_word(chain_status s)
{
    return s == CH_LOOP ? "loop" : s == CH_BLOCKED ? "blocked" : s == CH_BLOCKED_ZERO ? "blocked-zero" : "?";
}

static void check_backward(chain_t *C, const expect_t *e, msgbuf *mb)
{
    const gf_field *F = C->F;
    const uint32_t n = C->n, fwd = C->count, rounds = C->rounds;
    const chain_status st = C->status;
    gf_limb *nx, *scr, *d;
    char b1[256];
    bool z = false;
    const int bad0 = mb->bad;
    int rc = chain_extend_backward(C, 100000u, NULL);
    if (rc != GFX_OK) {
        mb_add(mb, "chain_extend_backward -> %d (%s)", rc, gfx_err_str(rc));
        return;
    }
    if (!C->back_root_found) mb_add(mb, "backward walk found no root");
    if ((int64_t)C->back_rounds != e->back) mb_add(mb, "back_rounds %u", C->back_rounds);
    if (C->start_index != C->back_rounds) mb_add(mb, "start_index %u != back_rounds %u", C->start_index, C->back_rounds);
    if (C->count != fwd + C->back_rounds) mb_add(mb, "count %u after the backward walk (forward %u + back %u)", C->count, fwd, C->back_rounds);
    if (C->status != st || C->rounds != rounds) mb_add(mb, "the backward walk changed status/rounds");
    if (mb->bad > bad0) return; /* the bookkeeping is off: the planet checks below would only add noise */
    if (e->root && !row_is_u64(F, n, chain_row(C, 0), e->root)) mb_add(mb, "root [%s]", row_text(F, n, chain_row(C, 0), b1, sizeof b1));
    if (!(C->flags[0] & PL_ROOT)) mb_add(mb, "PL_ROOT missing on planet 0");
    if (!(C->flags[C->start_index] & PL_START)) mb_add(mb, "PL_START missing on planet %u", C->start_index);
    for (uint32_t i = 1; i < C->start_index; i++)
        if (!(C->flags[i] & PL_BACKWARD)) {
            mb_add(mb, "PL_BACKWARD missing on planet %u", i);
            break;
        }
    nx = el_new(F, n);
    scr = el_new(F, CIRC_SCRATCH_LIMBS(n, F->w));
    d = el_new(F, 1);
    /* SPEC 3.3: the root's entrywise inverse is singular */
    for (uint32_t j = 0; j < n; j++) gf_inv(F, EL(F, nx, j), EL(F, chain_row(C, 0), j));
    if (circ_det(F, n, nx, d, scr) && !gf_is_zero(F, d)) mb_add(mb, "the root's entrywise inverse is invertible (not a root)");
    for (uint32_t i = 0; i < C->start_index; i++)
        if (!my_round(F, n, C->rule == RULE_INV_STRICT ? RULE_INV : C->rule, chain_row(C, i), nx, &z, scr) ||
            !row_equal(F, n, nx, chain_row(C, i + 1))) {
            mb_add(mb, "backward planets: R(planet %u) != planet %u", i, i + 1);
            break;
        }
    free(nx);
    free(scr);
    free(d);
}

/* Runs one chain and checks everything known about it; one PASS/FAIL line. */
static void check_case(tctx *T, const char *title, const gf_field *F, uint32_t n, const uint64_t *start_vals, chain_rule rule,
                       const expect_t *e, uint32_t max_planets)
{
    gf_limb *start = el_new(F, n);
    char expd[400], why[400], b1[256];
    size_t el;
    msgbuf mb;
    chain_t C;
    int rc;

    mb_init(&mb);
    row_from_u64(F, n, start_vals, start);
    el = (size_t)snprintf(expd, sizeof expd, "%s %u", status_word(e->status), e->len);
#define EXP_ADD(...) do { if (el < sizeof expd) { int k_ = snprintf(expd + el, sizeof expd - el, __VA_ARGS__); if (k_ > 0) el += (size_t)k_; } } while (0)
    if (e->zeros >= 0) EXP_ADD(", zero events %" PRId64, e->zeros);
    if (e->detect && e->copy_round) EXP_ADD(", copy at %u = %" PRIX64 "*rot^%u", e->copy_round, e->copy_lambda, e->copy_rot);
    if (e->dead) EXP_ADD(", dead planet");
    if (e->det) EXP_ADD(", DET %u values", e->det->nvals);
    if (e->blk) EXP_ADD(", DET blocks %u x %02X period %u", e->blk->block, e->blk->mu, e->blk->period);
    if (e->back >= 0) EXP_ADD(", root after %" PRId64, e->back);
    if (e->strict_first_zero > 0) EXP_ADD(", strict blocked-zero %" PRId64, e->strict_first_zero - 1);
    else if (e->strict_first_zero == 0) EXP_ADD(", strict same");
#undef EXP_ADD

    chain_init(&C);
    rc = chain_run(&C, F, n, start, rule, max_planets, e->detect, NULL, NULL);
    if (rc != GFX_OK) {
        mb_add(&mb, "chain_run -> %d (%s)", rc, gfx_err_str(rc));
        goto done;
    }
    if (C.status != e->status) mb_add(&mb, "status %s, rounds %u, loop_len %u", chain_status_name(C.status), C.rounds, C.loop_len);
    else if (e->status == CH_LOOP) {
        if (C.loop_len != e->len || C.rounds != e->len || C.count != e->len)
            mb_add(&mb, "loop_len %u, rounds %u, count %u", C.loop_len, C.rounds, C.count);
    } else if (C.rounds != e->len || C.count != e->len + 1) mb_add(&mb, "rounds %u, count %u", C.rounds, C.count);
    if (e->zeros >= 0 && (int64_t)C.zero_events != e->zeros) mb_add(&mb, "zero_events %u", C.zero_events);
    if (C.count == 0 || mb.bad) goto done;
    if (e->detect) {
        if (e->copy_round) {
            gf_limb lam[GF_MAX_K];
            memset(lam, 0, sizeof lam);
            gf_from_u64(F, lam, e->copy_lambda);
            if (!C.sym.found) mb_add(&mb, "no symmetric copy found");
            else {
                char lt[64];
                el_text(F, C.sym.lambda, lt, sizeof lt);
                if (C.sym.round != e->copy_round || C.sym.rot != e->copy_rot || C.sym.frob != 0 || C.sym.mult != 1 ||
                    !gf_equal(F, C.sym.lambda, lam))
                    mb_add(&mb, "copy: round %u, lambda %s, rot %u, mult %u, frob %u", C.sym.round, lt, C.sym.rot, C.sym.mult, C.sym.frob);
                if (C.sym.round < C.count) {
                    if (!(C.flags[C.sym.round] & PL_SYMCOPY)) mb_add(&mb, "PL_SYMCOPY missing on planet %u", C.sym.round);
                    if (!sym_consistent(F, n, &C.sym, chain_row(&C, 0), chain_row(&C, C.sym.round)))
                        mb_add(&mb, "the reported g does not map P0 to P%u", C.sym.round);
                } else mb_add(&mb, "copy round %u beyond the stored planets", C.sym.round);
            }
        } else if (C.sym.found) mb_add(&mb, "unexpected symmetric copy at round %u", C.sym.round);
    }
    if (e->dead && C.status == CH_BLOCKED && !row_is_u64(F, n, chain_row(&C, C.count - 1), e->dead))
        mb_add(&mb, "dead planet [%s]", row_text(F, n, chain_row(&C, C.count - 1), b1, sizeof b1));
    if (e->det) {
        xstream S;
        memset(&S, 0, sizeof S);
        rc = xstream_build(&S, &C, XS_DET, LET_MOD26, 0, 0, true, NULL);
        if (rc != GFX_OK || !S.values) mb_add(&mb, "xstream_build(DET) -> %d", rc);
        else {
            if (S.length != e->det->length) mb_add(&mb, "DET stream length %" PRIu64, S.length);
            for (uint32_t i = 0; i < e->det->nvals && i < S.length; i++)
                if (el_u64(F, EL(F, S.values, i)) != e->det->v[i]) {
                    mb_add(&mb, "DET[%u] = %02" PRIX64 " (want %02X)", i, el_u64(F, EL(F, S.values, i)), e->det->v[i]);
                    break;
                }
            if (C.status == CH_BLOCKED && S.length > 0 && !gf_is_zero(F, EL(F, S.values, S.length - 1)))
                mb_add(&mb, "the dead planet's DET value is not 0");
        }
        xstream_free(&S);
    }
    if (e->blk) {
        uint32_t b = 0;
        uint64_t per = 0;
        gf_limb mu[GF_MAX_K];
        memset(mu, 0, sizeof mu);
        if (!insight_det_blocks(&C, &b, mu, &per)) mb_add(&mb, "insight_det_blocks returned false");
        else {
            if (b != e->blk->block || per != e->blk->period || el_u64(F, mu) != e->blk->mu)
                mb_add(&mb, "DET blocks %u x %02" PRIX64 " period %" PRIu64, b, el_u64(F, mu), per);
            /* SPEC 4.2: a copy lambda*rot^s(P0) at round k gives mu = lambda^n (-1)^(s(n-1)) */
            if (e->copy_round && b == e->copy_round) {
                gf_limb lam[GF_MAX_K], m2[GF_MAX_K];
                memset(lam, 0, sizeof lam);
                gf_from_u64(F, lam, e->copy_lambda);
                gf_pow_u64(F, m2, lam, n);
                if ((uint64_t)e->copy_rot * (n - 1) % 2 == 1) gf_neg(F, m2, m2);
                if (!gf_equal(F, m2, mu)) mb_add(&mb, "mu != lambda^n * (-1)^(s(n-1))");
            }
        }
    } else if (e->det && C.status != CH_LOOP) {
        uint32_t b = 0;
        uint64_t per = 0;
        gf_limb mu[GF_MAX_K];
        if (insight_det_blocks(&C, &b, mu, &per)) mb_add(&mb, "insight_det_blocks must return false for a blocked chain");
    }
    if (!verify_chain(&C, T->quick ? 2000u : 0u, why, sizeof why)) mb_add(&mb, "replay: %s", why);
    if (e->back >= 0 && C.status == CH_BLOCKED) check_backward(&C, e, &mb);
    if (e->strict_first_zero >= 0) {
        chain_t S;
        chain_init(&S);
        rc = chain_run(&S, F, n, start, RULE_INV_STRICT, max_planets, false, NULL, NULL);
        if (rc != GFX_OK) mb_add(&mb, "strict chain_run -> %d", rc);
        else if (e->strict_first_zero > 0) {
            if (S.status != CH_BLOCKED_ZERO || (int64_t)S.rounds != e->strict_first_zero - 1 || (int64_t)S.count != e->strict_first_zero)
                mb_add(&mb, "strict: %s rounds %u count %u", chain_status_name(S.status), S.rounds, S.count);
        } else if (S.status != e->status || S.rounds != e->len) mb_add(&mb, "strict: %s rounds %u", chain_status_name(S.status), S.rounds);
        if (rc == GFX_OK && !verify_chain(&S, T->quick ? 2000u : 0u, why, sizeof why)) mb_add(&mb, "strict replay: %s", why);
        chain_free(&S);
    }
done:
    t_check(T, mb.bad == 0, "%s: %s (%.2fs)%s", title, expd, C.seconds, mb.s);
    chain_free(&C);
    free(start);
}

static void run_fx4(tctx *T, const char *name, const uint8_t st[4], const fx4 *tab, bool with_det)
{
    uint32_t skipped = 0;
    for (int i = 0; i < 30; i++) {
        const fx4 *x = &tab[i];
        gf_field F;
        uint64_t sv[4], dead[4], root[4];
        expect_t e;
        char title[96];
        if (T->quick && x->len > LONG_CHAIN) {
            skipped++;
            continue;
        }
        if (field_code(&F, 2, 8, x->mod) != GFX_OK) {
            t_check(T, false, "%s 0x%03X: gf_init failed", name, x->mod);
            gf_free(&F);
            continue;
        }
        for (int j = 0; j < 4; j++) {
            sv[j] = st[j];
            dead[j] = x->dead[j];
            root[j] = x->root[j];
        }
        memset(&e, 0, sizeof e);
        e.status = x->loop ? CH_LOOP : CH_BLOCKED;
        e.len = x->len;
        e.zeros = x->zeros;
        e.detect = true;
        e.copy_round = x->copy_round;
        e.copy_lambda = x->copy_lambda;
        e.copy_rot = x->copy_rot;
        e.dead = x->loop ? NULL : dead;
        e.back = x->loop ? -1 : (int64_t)x->back;
        e.root = root;
        e.strict_first_zero = x->first_zero;
        if (with_det) {
            e.det = find_det(x->mod);
            e.blk = x->loop ? find_blk(x->mod) : NULL;
        }
        snprintf(title, sizeof title, "%s 4x4 0x%03X", name, x->mod);
        check_case(T, title, &F, 4, sv, RULE_INV, &e, BIG_PLANETS);
        gf_free(&F);
    }
    if (skipped) t_skip(T, "%s: %u chains longer than %u rounds (--quick)", name, skipped, LONG_CHAIN);
}

static void run_fx6(tctx *T)
{
    static const uint64_t SIX[6] = {0xE8, 0xB5, 0xFC, 0xC2, 0x30, 0xC5};
    for (int i = 0; i < 30; i++) {
        const fx6 *x = &FX6[i];
        gf_field F;
        uint64_t dead[6], root[6];
        expect_t e;
        char title[96];
        if (field_code(&F, 2, 8, x->mod) != GFX_OK) {
            t_check(T, false, "6x6 0x%03X: gf_init failed", x->mod);
            gf_free(&F);
            continue;
        }
        for (int j = 0; j < 6; j++) {
            dead[j] = x->dead[j];
            root[j] = x->root[j];
        }
        memset(&e, 0, sizeof e);
        e.status = CH_BLOCKED;
        e.len = x->rounds;
        e.zeros = x->zeros;
        e.detect = true;
        e.dead = dead;
        e.back = x->back;
        e.root = root;
        e.strict_first_zero = x->first_zero;
        snprintf(title, sizeof title, "E8 B5 FC C2 30 C5 6x6 0x%03X", x->mod);
        check_case(T, title, &F, 6, SIX, RULE_INV, &e, BIG_PLANETS);
        gf_free(&F);
    }
}

static void run_fx5(tctx *T)
{
    static const uint64_t S5[5] = {1, 6, 3, 9, 0};
    for (int i = 0; i < 11; i++) {
        const fx5 *x = &FX5[i];
        gf_field F;
        uint64_t root[5], dead[5];
        expect_t e;
        char title[128], pl[64];
        poly_format(x->p, x->k, x->f, pl, sizeof pl);
        if (field_poly(&F, x->p, x->k, x->f) != GFX_OK) {
            t_check(T, false, "GF(%u^%u) %s: gf_init failed", x->p, x->k, pl);
            gf_free(&F);
            continue;
        }
        for (int j = 0; j < 5; j++) {
            root[j] = x->root[j];
            dead[j] = S5[j];
        }
        memset(&e, 0, sizeof e);
        e.status = x->loop ? CH_LOOP : CH_BLOCKED;
        e.len = x->len;
        e.zeros = x->zeros;
        e.detect = true;
        e.copy_round = x->copy_round;
        e.copy_lambda = x->copy_lambda;
        e.copy_rot = x->copy_rot;
        e.dead = (!x->loop && x->len == 0) ? dead : NULL; /* singular start: the dead planet is the start */
        e.back = x->loop ? -1 : (int64_t)x->back;
        e.root = root;
        e.strict_first_zero = x->first_zero;
        snprintf(title, sizeof title, "{1,6,3,9,0} 5x5 GF(%u^%u) %s", x->p, x->k, pl);
        check_case(T, title, &F, 5, S5, RULE_INV, &e, BIG_PLANETS);
        gf_free(&F);
    }
}

static void run_rules(tctx *T)
{
    static const uint64_t E8[4] = {0xE8, 0xB5, 0xFC, 0xC2};
    tgroup g;
    uint32_t skipped = 0;
    tg_begin(&g, T, "RULE_FROB (x -> x^p): E8 B5 FC C2 loops in 8 rounds under all 30 polynomials (SPEC 9.1, 11)");
    for (int i = 0; i < 30; i++) {
        gf_field F;
        chain_t C;
        gf_limb row[4];
        char why[400];
        if (field_code(&F, 2, 8, IRR8[i]) != GFX_OK) {
            tg_ok(&g, false, "gf_init 0x%03X", IRR8[i]);
            continue;
        }
        row_from_u64(&F, 4, E8, row);
        chain_init(&C);
        if (chain_run(&C, &F, 4, row, RULE_FROB, 1000, false, NULL, NULL) == GFX_OK) {
            tg_ok(&g, C.status == CH_LOOP && C.loop_len == 8 && C.count == 8, "0x%03X: %s %u", IRR8[i], chain_status_name(C.status), C.rounds);
            tg_ok(&g, verify_chain(&C, 0, why, sizeof why), "0x%03X replay: %s", IRR8[i], why);
            /* SPEC 4.2: det(P_{r+1}) = det(P_r)^(-p) under the Frobenius rule */
            for (uint32_t r = 0; r + 1 < C.count; r++) {
                gf_limb d0, d1, x;
                extrap_det_of_row(&F, 4, chain_row(&C, r), &d0);
                extrap_det_of_row(&F, 4, chain_row(&C, r + 1), &d1);
                gf_inv(&F, &x, &d0);
                gf_frobenius(&F, &x, &x);
                tg_ok(&g, x == d1, "0x%03X: det(P_%u) != det(P_%u)^(-2)", IRR8[i], r + 1, r);
            }
        } else tg_ok(&g, false, "0x%03X: chain_run failed", IRR8[i]);
        chain_free(&C);
        gf_free(&F);
    }
    tg_end(&g);

    for (int i = 0; i < 30; i++) {
        const fxif *x = &FX_INVFROB[i];
        gf_field F;
        expect_t e;
        char title[96];
        if (T->quick && x->len > LONG_CHAIN) {
            skipped++;
            continue;
        }
        if (field_code(&F, 2, 8, x->mod) != GFX_OK) {
            t_check(T, false, "RULE_INV_FROB 0x%03X: gf_init failed", x->mod);
            gf_free(&F);
            continue;
        }
        memset(&e, 0, sizeof e);
        e.status = x->loop ? CH_LOOP : CH_BLOCKED;
        e.len = x->len;
        e.zeros = x->zeros;
        e.back = -1;
        e.strict_first_zero = -1;
        snprintf(title, sizeof title, "RULE_INV_FROB (x -> x^-2) E8 B5 FC C2 0x%03X", x->mod);
        check_case(T, title, &F, 4, E8, RULE_INV_FROB, &e, BIG_PLANETS);
        gf_free(&F);
    }
    if (skipped) t_skip(T, "RULE_INV_FROB: %u chains longer than %u rounds (--quick)", skipped, LONG_CHAIN);
}

/* The fixtures exactly as the SPEC and the task list them, as separate named checks. */
static void t_named(tctx *T)
{
    gf_field F;
    chain_t C;
    msgbuf mb;
    gf_limb row[8], inv[8];
    char b1[128];
    static const uint64_t FC[4] = {0xFC, 0xC2, 0x30, 0xC5}, E8[4] = {0xE8, 0xB5, 0xFC, 0xC2}, SIXD[6] = {0xE8, 0xB5, 0xFC, 0xC2, 0x30, 0xC5};
    static const uint64_t R1I[4] = {76, 182, 56, 198}, R1E[4] = {84, 120, 242, 228}, R30[4] = {48, 197, 252, 194};

    /* FC C2 30 C5 under AES */
    mb_init(&mb);
    field_code(&F, 2, 8, 0x11B);
    row_from_u64(&F, 4, FC, row);
    chain_init(&C);
    if (chain_run(&C, &F, 4, row, RULE_INV, 1000, false, NULL, NULL) != GFX_OK || C.status != CH_LOOP || C.loop_len != 60)
        mb_add(&mb, "status %s, loop_len %u", chain_status_name(C.status), C.loop_len);
    else {
        if (!chain_planet_inverse(&C, 0, inv) || !row_is_u64(&F, 4, inv, R1I)) mb_add(&mb, "round-1 inverse [%s]", row_text(&F, 4, inv, b1, sizeof b1));
        if (!row_is_u64(&F, 4, chain_row(&C, 1), R1E)) mb_add(&mb, "planet 1 [%s]", row_text(&F, 4, chain_row(&C, 1), b1, sizeof b1));
        if (!row_is_u64(&F, 4, chain_row(&C, 30), R30)) mb_add(&mb, "planet 30 [%s]", row_text(&F, 4, chain_row(&C, 30), b1, sizeof b1));
        if (!row_is_u64(&F, 4, chain_row(&C, 0), FC)) mb_add(&mb, "planet 0 is not the start");
    }
    t_check(T, mb.bad == 0, "SPEC 11: FC C2 30 C5 under AES: round-1 inverse [76,182,56,198] -> [84,120,242,228], planet 30 = "
            "[48,197,252,194], loop 60%s", mb.s);
    chain_free(&C);

    /* E8 B5 FC C2 under AES: DET prefix, symmetric copy, DET blocks */
    row_from_u64(&F, 4, E8, row);
    chain_init(&C);
    if (chain_run(&C, &F, 4, row, RULE_INV, 10000, true, NULL, NULL) == GFX_OK && C.status == CH_LOOP && C.loop_len == 1380) {
        static const uint8_t D8[8] = {0x35, 0x52, 0x9A, 0x76, 0x8F, 0x22, 0x63, 0xB8};
        xstream S;
        uint32_t b = 0;
        uint64_t per = 0;
        gf_limb mu = 0;
        mb_init(&mb);
        memset(&S, 0, sizeof S);
        if (xstream_build(&S, &C, XS_DET, LET_MOD26, 0, 0, true, NULL) != GFX_OK || !S.values || S.length != 1380) mb_add(&mb, "xstream_build");
        else
            for (int i = 0; i < 8; i++)
                if (S.values[i] != D8[i]) mb_add(&mb, "DET[%d] = %02X", i, S.values[i]);
        xstream_free(&S);
        t_check(T, mb.bad == 0, "SPEC 11: DET stream of E8 B5 FC C2 under AES begins 35 52 9A 76 8F 22 63 B8%s", mb.s);
        mb_init(&mb);
        if (!C.sym.found || C.sym.round != 46 || C.sym.rot != 2 || C.sym.lambda[0] != 0x5D || C.sym.mult != 1 || C.sym.frob != 0)
            mb_add(&mb, "found %d round %u rot %u lambda %02X mult %u frob %u", C.sym.found, C.sym.round, C.sym.rot, C.sym.lambda[0], C.sym.mult, C.sym.frob);
        t_check(T, mb.bad == 0, "SPEC 3.5: E8 B5 FC C2 under AES: first symmetric copy at round 46 = 5D * rot^2(P0)%s", mb.s);
        mb_init(&mb);
        if (!insight_det_blocks(&C, &b, &mu, &per) || b != 46 || mu != 0x5C || per != 690) mb_add(&mb, "block %u mu %02X period %" PRIu64, b, mu, per);
        t_check(T, mb.bad == 0, "SPEC 4.2: insight_det_blocks on the AES E8 B5 FC C2 loop: block 46, mu 0x5C, period 690%s", mb.s);
    } else t_check(T, false, "E8 B5 FC C2 under AES: loop 1380 (got %s %u)", chain_status_name(C.status), C.rounds);
    chain_free(&C);
    gf_free(&F);

    /* 0x163: DET exactly F4 CE 3F 34 27 90 00 */
    mb_init(&mb);
    field_code(&F, 2, 8, 0x163);
    row_from_u64(&F, 4, E8, row);
    chain_init(&C);
    if (chain_run(&C, &F, 4, row, RULE_INV, 1000, false, NULL, NULL) == GFX_OK && C.status == CH_BLOCKED && C.rounds == 6) {
        static const uint8_t D7[7] = {0xF4, 0xCE, 0x3F, 0x34, 0x27, 0x90, 0x00};
        xstream S;
        memset(&S, 0, sizeof S);
        if (xstream_build(&S, &C, XS_DET, LET_MOD26, 0, 0, true, NULL) != GFX_OK || !S.values || S.length != 7) mb_add(&mb, "length %" PRIu64, S.length);
        else
            for (int i = 0; i < 7; i++)
                if (S.values[i] != D7[i]) mb_add(&mb, "DET[%d] = %02X", i, S.values[i]);
        for (uint32_t i = 0; i < C.count && i < 7; i++) {
            gf_limb d = 0;
            extrap_det_of_row(&F, 4, chain_row(&C, i), &d);
            if (d != D7[i]) mb_add(&mb, "extrap_det_of_row(planet %u) = %02X", i, d);
        }
        xstream_free(&S);
    } else mb_add(&mb, "status %s rounds %u", chain_status_name(C.status), C.rounds);
    t_check(T, mb.bad == 0, "SPEC 11: E8 B5 FC C2 under 0x163: blocked 6, DET stream exactly F4 CE 3F 34 27 90 00%s", mb.s);
    chain_free(&C);
    gf_free(&F);

    /* GF(27) x^3+2x+1: copy at 38 = 2*rot^2, strict rule ends at round 8's zero */
    {
        static const uint64_t S5[5] = {1, 6, 3, 9, 0};
        mb_init(&mb);
        field_code(&F, 3, 3, 34);
        row_from_u64(&F, 5, S5, row);
        chain_init(&C);
        if (chain_run(&C, &F, 5, row, RULE_INV, 10000, true, NULL, NULL) == GFX_OK && C.status == CH_LOOP && C.loop_len == 380) {
            if (!C.sym.found || C.sym.round != 38 || C.sym.lambda[0] != 2 || C.sym.rot != 2 || C.sym.mult != 1 || C.sym.frob != 0)
                mb_add(&mb, "found %d round %u lambda %u rot %u mult %u frob %u", C.sym.found, C.sym.round, C.sym.lambda[0], C.sym.rot, C.sym.mult, C.sym.frob);
            if (C.zero_events != 100) mb_add(&mb, "zero_events %u (want 100: 100 of the 380 inverses contain a 0, the closing round 380 included)", C.zero_events);
        } else mb_add(&mb, "status %s rounds %u", chain_status_name(C.status), C.rounds);
        t_check(T, mb.bad == 0, "SPEC 3.5: GF(27) {1,6,3,9,0} under x^3+2x+1: loop 380, first copy at round 38 = 2*rot^2(P0), 100 zero events%s", mb.s);
        chain_free(&C);
        mb_init(&mb);
        chain_init(&C);
        if (chain_run(&C, &F, 5, row, RULE_INV_STRICT, 10000, false, NULL, NULL) != GFX_OK || C.status != CH_BLOCKED_ZERO || C.rounds != 7 || C.count != 8)
            mb_add(&mb, "%s rounds %u count %u", chain_status_name(C.status), C.rounds, C.count);
        t_check(T, mb.bad == 0, "RULE_INV_STRICT: GF(27) {1,6,3,9,0} under x^3+2x+1 ends BLOCKED_ZERO after 7 rounds (round 8's inverse has a 0)%s", mb.s);
        chain_free(&C);
        gf_free(&F);
    }

    /* GF(16): explicit round-1 rows (SPEC 11, research README section 2) */
    {
        static const uint64_t S5[5] = {1, 6, 3, 9, 0};
        static const struct {
            uint32_t code;
            uint64_t inv[5], ent[5];
        } G16[2] = {{0x13, {6, 6, 10, 0, 14}, {7, 7, 12, 0, 3}}, {0x19, {3, 14, 15, 0, 11}, {8, 7, 5, 0, 10}}};
        for (int i = 0; i < 2; i++) {
            mb_init(&mb);
            field_code(&F, 2, 4, G16[i].code);
            row_from_u64(&F, 5, S5, row);
            chain_init(&C);
            if (chain_run(&C, &F, 5, row, RULE_INV, 100, false, NULL, NULL) != GFX_OK || C.status != CH_BLOCKED || C.rounds != 1 || C.count != 2)
                mb_add(&mb, "%s rounds %u", chain_status_name(C.status), C.rounds);
            else {
                if (!chain_planet_inverse(&C, 0, inv) || !row_is_u64(&F, 5, inv, G16[i].inv)) mb_add(&mb, "round-1 inverse [%s]", row_text(&F, 5, inv, b1, sizeof b1));
                if (!row_is_u64(&F, 5, chain_row(&C, 1), G16[i].ent)) mb_add(&mb, "planet 1 [%s]", row_text(&F, 5, chain_row(&C, 1), b1, sizeof b1));
                if ((C.flags[1] & (PL_DEAD | PL_ZERO_INV)) != (PL_DEAD | PL_ZERO_INV)) mb_add(&mb, "planet 1 flags 0x%02X (want PL_DEAD | PL_ZERO_INV)", C.flags[1]);
                if (chain_planet_inverse(&C, 1, inv)) mb_add(&mb, "chain_planet_inverse of the dead planet returned true");
            }
            t_check(T, mb.bad == 0, "SPEC 11: GF(16) %s {1,6,3,9,0}: round-1 inverse [%s] -> entrywise [%s], blocked 1%s",
                    i == 0 ? "x^4+x+1" : "x^4+x^3+1", i == 0 ? "6,6,10,0,14" : "3,14,15,0,11", i == 0 ? "7,7,12,0,3" : "8,7,5,0,10", mb.s);
            chain_free(&C);
            gf_free(&F);
        }
    }

    /* backward roots (research README section 5) */
    {
        static const struct {
            uint32_t code, back;
            uint64_t root[4];
        } RT[2] = {{0x12D, 214, {0xA3, 0x4E, 0x18, 0xDB}}, {0x11B, 17, {0x2E, 0xBD, 0x21, 0x79}}};
        static const uint64_t S6D[4] = {0x6D, 0x84, 0x66, 0x67};
        for (int i = 0; i < 2; i++) {
            mb_init(&mb);
            field_code(&F, 2, 8, RT[i].code);
            row_from_u64(&F, 4, S6D, row);
            chain_init(&C);
            if (chain_run(&C, &F, 4, row, RULE_INV, 10000, false, NULL, NULL) != GFX_OK || C.status != CH_BLOCKED) mb_add(&mb, "forward %s", chain_status_name(C.status));
            else if (chain_extend_backward(&C, 100000, NULL) != GFX_OK) mb_add(&mb, "chain_extend_backward failed");
            else if (!C.back_root_found || C.back_rounds != RT[i].back || !row_is_u64(&F, 4, chain_row(&C, 0), RT[i].root))
                mb_add(&mb, "root [%s] after %u (found %d)", row_text(&F, 4, chain_row(&C, 0), b1, sizeof b1), C.back_rounds, C.back_root_found);
            t_check(T, mb.bad == 0, "SPEC 3.3: 6D 84 66 67 under 0x%03X: root %s after %u backward rounds%s", RT[i].code,
                    i == 0 ? "A3 4E 18 DB" : "2E BD 21 79", RT[i].back, mb.s);
            chain_free(&C);
            gf_free(&F);
        }
    }

    /* inverse-Frobenius rule */
    {
        static const struct {
            uint32_t code;
            chain_status st;
            uint32_t len;
        } IF[2] = {{0x11B, CH_LOOP, 2760}, {0x163, CH_BLOCKED, 6}};
        for (int i = 0; i < 2; i++) {
            mb_init(&mb);
            field_code(&F, 2, 8, IF[i].code);
            row_from_u64(&F, 4, E8, row);
            chain_init(&C);
            if (chain_run(&C, &F, 4, row, RULE_INV_FROB, 100000, false, NULL, NULL) != GFX_OK || C.status != IF[i].st || C.rounds != IF[i].len)
                mb_add(&mb, "%s %u", chain_status_name(C.status), C.rounds);
            t_check(T, mb.bad == 0, "SPEC 9.2: RULE_INV_FROB E8 B5 FC C2 under 0x%03X: %s %u%s", IF[i].code, status_word(IF[i].st), IF[i].len, mb.s);
            chain_free(&C);
            gf_free(&F);
        }
    }

    /* 6x6 named values */
    {
        static const struct {
            uint32_t code, rounds;
        } SX[4] = {{0x11B, 44}, {0x163, 1}, {0x1BD, 291}, {0x177, 252}};
        mb_init(&mb);
        for (int i = 0; i < 4; i++) {
            field_code(&F, 2, 8, SX[i].code);
            row_from_u64(&F, 6, SIXD, row);
            chain_init(&C);
            if (chain_run(&C, &F, 6, row, RULE_INV, 10000, false, NULL, NULL) != GFX_OK || C.status != CH_BLOCKED || C.rounds != SX[i].rounds)
                mb_add(&mb, "0x%03X: %s %u", SX[i].code, chain_status_name(C.status), C.rounds);
            chain_free(&C);
            gf_free(&F);
        }
        t_check(T, mb.bad == 0, "SPEC 11: 6x6 E8 B5 FC C2 30 C5: AES blocked 44, 0x163 blocked 1, 0x1BD blocked 291, 0x177 blocked 252%s", mb.s);
    }
}

static void t_jk_fixtures(tctx *T)
{
    static const struct {
        uint32_t mod;
        uint64_t row[4];
        int def;
        uint32_t J, K, R, u; /* R, u = 999: not checked */
    } JK[] = {{0x11B, {0xFC, 0xC2, 0x30, 0xC5}, 1, 69, 239, 18, 175},
              {0x12D, {0x6D, 0x84, 0x66, 0x67}, 1, 218, 144, 160, 174},
              {0x11B, {0x6D, 0x84, 0x66, 0x67}, 1, 4, 225, 34, 74},
              {0x11B, {0x2E, 0xBD, 0x21, 0x79}, 1, 4, 228, 999, 999},
              {0x139, {0xFC, 0xC2, 0x30, 0xC5}, 1, 62, 224, 999, 999},
              {0x139, {0xAB, 0xB1, 0x43, 0x68}, 1, 62, 161, 999, 999},
              {0x11B, {0x10, 0x20, 0x10, 0x33}, 0, 0, 0, 0, 0}};
    msgbuf mb;
    mb_init(&mb);
    for (size_t i = 0; i < sizeof JK / sizeof JK[0]; i++) {
        gf_field F;
        gf_limb row[4], J = 0, K = 0, R = 0, u = 0, J2 = 0, K2 = 0, R2 = 0, u2 = 0;
        bool d;
        if (field_code(&F, 2, 8, JK[i].mod) != GFX_OK) {
            mb_add(&mb, "gf_init");
            continue;
        }
        row_from_u64(&F, 4, JK[i].row, row);
        d = jk_compute(&F, 4, row, &J, &K, &R, &u);
        if (d != (JK[i].def != 0)) mb_add(&mb, "#%zu defined = %d", i, d);
        else if (d) {
            if (J != JK[i].J || K != JK[i].K || (JK[i].R != 999 && (R != JK[i].R || u != JK[i].u)))
                mb_add(&mb, "#%zu (0x%03X): J %u K %u R %u u %u", i, JK[i].mod, J, K, R, u);
            if (!my_jk(&F, row, &J2, &K2, &R2, &u2) || J2 != J || K2 != K || R2 != R || u2 != u) mb_add(&mb, "#%zu: SPEC 5.1 formulas disagree", i);
            if (!jk_compute(&F, 4, row, NULL, NULL, NULL, NULL)) mb_add(&mb, "jk_compute with NULL outputs");
        }
        gf_free(&F);
    }
    {
        gf_field F;
        gf_limb row[5] = {1, 6, 3, 9, 0}, J;
        if (field_code(&F, 3, 3, 34) == GFX_OK && jk_compute(&F, 4, row, &J, NULL, NULL, NULL)) mb_add(&mb, "defined in odd characteristic");
        gf_free(&F);
        if (field_code(&F, 2, 8, 0x11B) == GFX_OK && jk_compute(&F, 5, row, &J, NULL, NULL, NULL)) mb_add(&mb, "defined for n = 5");
        gf_free(&F);
    }
    t_check(T, mb.bad == 0, "J/K (SPEC 5.1, jk_reference.json): FC C2 30 C5 AES (69, 239), 6D 84 66 67 0x12D (218, 144) and AES "
            "(4, 225), roots (4, 228) and (62, 161); undefined cases%s", mb.s);
}

static void t_chain_api(tctx *T)
{
    gf_field F;
    chain_t C;
    msgbuf mb;
    gf_limb row[4];
    static const uint64_t E8[4] = {0xE8, 0xB5, 0xFC, 0xC2}, ONES[4] = {1, 1, 1, 1}, S6D[4] = {0x6D, 0x84, 0x66, 0x67};
    volatile int cancel = 1;
    volatile uint32_t progress = 0;
    int rc;

    mb_init(&mb);
    for (int r = 0; r <= RULE_INV_FROB; r++)
        if (!chain_rule_name((chain_rule)r) || !chain_rule_name((chain_rule)r)[0]) mb_add(&mb, "chain_rule_name(%d)", r);
    for (int s = 0; s <= CH_CANCELLED; s++)
        if (!chain_status_name((chain_status)s) || !chain_status_name((chain_status)s)[0]) mb_add(&mb, "chain_status_name(%d)", s);
    field_code(&F, 2, 8, 0x11B);
    /* singular start: blocked after 0 rounds, one planet that is both start and dead */
    row_from_u64(&F, 4, ONES, row);
    chain_init(&C);
    rc = chain_run(&C, &F, 4, row, RULE_INV, 100, false, NULL, NULL);
    if (rc != GFX_OK || C.status != CH_BLOCKED || C.rounds != 0 || C.count != 1 || (C.flags[0] & (PL_START | PL_DEAD)) != (PL_START | PL_DEAD))
        mb_add(&mb, "singular start: %s rounds %u count %u flags %02X", chain_status_name(C.status), C.rounds, C.count, C.count ? C.flags[0] : 0);
    chain_free(&C);
    /* planet limit */
    row_from_u64(&F, 4, E8, row);
    chain_init(&C);
    rc = chain_run(&C, &F, 4, row, RULE_INV, 100, false, NULL, NULL);
    if (rc != GFX_OK || C.status != CH_CAPPED || C.count != 100) mb_add(&mb, "cap 100: %s count %u", chain_status_name(C.status), C.count);
    else {
        char why[300];
        if (!verify_chain(&C, 0, why, sizeof why)) mb_add(&mb, "capped replay: %s", why);
        rc = chain_extend_backward(&C, 50, NULL); /* E8B5FCC2 under AES is a loop: walking back returns to the start */
        if (rc == GFX_OK && C.back_root_found) mb_add(&mb, "backward walk of a loop member found a root");
    }
    chain_free(&C);
    /* loops have no root */
    chain_init(&C);
    chain_run(&C, &F, 4, row, RULE_INV, 10000, false, NULL, NULL);
    rc = chain_extend_backward(&C, 100, NULL);
    if (rc != GFX_ERR_UNSUPPORTED) mb_add(&mb, "chain_extend_backward on a loop -> %d (want GFX_ERR_UNSUPPORTED)", rc);
    chain_free(&C);
    chain_init(&C);
    chain_run(&C, &F, 4, row, RULE_FROB, 100, false, NULL, NULL);
    rc = chain_extend_backward(&C, 100, NULL);
    if (rc != GFX_ERR_UNSUPPORTED) mb_add(&mb, "chain_extend_backward on a RULE_FROB chain -> %d (want GFX_ERR_UNSUPPORTED)", rc);
    chain_free(&C);
    gf_free(&F);
    /* cancel and progress on a 204,000-round loop */
    field_code(&F, 2, 8, 0x1E7);
    row_from_u64(&F, 4, S6D, row);
    chain_init(&C);
    rc = chain_run(&C, &F, 4, row, RULE_INV, BIG_PLANETS, false, &cancel, NULL);
    if (C.status != CH_CANCELLED || C.count >= 204000 || (rc != GFX_OK && rc != GFX_ERR_CANCELLED))
        mb_add(&mb, "pre-set cancel flag: %s count %u rc %d", chain_status_name(C.status), C.count, rc);
    chain_free(&C);
    if (!T->quick) {
        chain_init(&C);
        rc = chain_run(&C, &F, 4, row, RULE_INV, BIG_PLANETS, false, NULL, &progress);
        if (rc != GFX_OK || C.status != CH_LOOP || C.loop_len != 204000) mb_add(&mb, "0x1E7: %s %u", chain_status_name(C.status), C.rounds);
        if (progress == 0 || progress > C.count) mb_add(&mb, "progress %u after %u planets", progress, C.count);
        chain_free(&C);
    }
    gf_free(&F);
    t_check(T, mb.bad == 0, "chain API: names, singular start (blocked 0), CH_CAPPED, backward on loop/FROB unsupported, "
            "cancel flag, progress counter%s", mb.s);
}

/* Replays rounds with my_round until the start returns (independent loop detection for short loops).
 * Returns the loop length, 0 if a planet is singular or no return within max rounds; *zeros = zero rounds. */
static uint32_t replay_loop_len(const gf_field *F, uint32_t n, chain_rule rule, const gf_limb *start, uint32_t max, uint32_t *zeros)
{
    gf_limb *cur = el_new(F, n), *nx = el_new(F, n), *scr = el_new(F, CIRC_SCRATCH_LIMBS(n, F->w));
    uint32_t len = 0;
    bool z = false;
    *zeros = 0;
    row_copy(F, n, cur, start);
    for (uint32_t r = 1; r <= max; r++) {
        if (!my_round(F, n, rule, cur, nx, &z, scr)) break;
        if (z) (*zeros)++;
        if (row_equal(F, n, nx, start)) {
            len = r;
            break;
        }
        row_copy(F, n, cur, nx);
    }
    free(cur);
    free(nx);
    free(scr);
    return len;
}

/* Loops of length 1 and 2 and the Frobenius-rule periods 1, 2, 4 (SPEC 9.1): the loop detection must see the
 * start come back immediately; zero events of the closing round count (SPEC 3.4). */
static void t_short_loops(tctx *T)
{
    gf_field F;
    tgroup g;
    static const uint64_t ID[4] = {1, 0, 0, 0}, SH[4] = {0, 1, 0, 0}, SC[4] = {0x57, 0, 0, 0};
    const uint64_t *R4[3] = {ID, SH, SC};
    static const uint32_t L4[3] = {1, 2, 1};
    gf_limb row[4], w4 = 0, w16 = 0;
    tg_begin(&g, T, "short loops: identity (1), shift (2), scalar (1) under inverse/strict; Frobenius rule in GF(4), GF(16), GF(256) subfields");
    if (field_code(&F, 2, 8, 0x11B) != GFX_OK) {
        tg_ok(&g, false, "gf_init");
        tg_end(&g);
        gf_free(&F);
        return;
    }
    for (int i = 0; i < 3; i++) {
        chain_t C;
        mgfe_batch_result r;
        char why[300];
        row_from_u64(&F, 4, R4[i], row);
        chain_init(&C);
        if (tg_ok(&g, chain_run(&C, &F, 4, row, RULE_INV, 1000, true, NULL, NULL) == GFX_OK, "chain_run")) {
            /* the inverse of the identity, of a shift and of a scalar matrix all contain 0 entries: every round,
             * including the closing one, is a zero-inversion event */
            tg_ok(&g, C.status == CH_LOOP && C.loop_len == L4[i] && C.count == L4[i] && C.zero_events == L4[i], "start #%d: %s %u (count %u, zero events %u), want loop %u with %u zero events",
                  i, chain_status_name(C.status), C.rounds, C.count, C.zero_events, L4[i], L4[i]);
            tg_ok(&g, verify_chain(&C, 0, why, sizeof why), "start #%d replay: %s", i, why);
            memset(&r, 0, sizeof r);
            tg_ok(&g, batch_chain_summary(&F, 4, row, RULE_INV, 1000, &r, NULL) == GFX_OK && r.status == CH_LOOP && r.loop_len == L4[i] &&
                          r.zero_events == C.zero_events,
                  "start #%d: batch_chain_summary %s %u", i, chain_status_name((chain_status)r.status), r.loop_len);
        }
        chain_free(&C);
        chain_init(&C);
        if (chain_run(&C, &F, 4, row, RULE_INV_STRICT, 1000, false, NULL, NULL) == GFX_OK)
            tg_ok(&g, C.status == CH_BLOCKED_ZERO && C.rounds == 0 && C.count == 1, "start #%d strict: %s %u (want BLOCKED_ZERO after 0 rounds)", i,
                  chain_status_name(C.status), C.rounds);
        chain_free(&C);
    }
    /* GF(4) = {0, 1, w, w^2} and GF(16) inside the AES field: w of order 3, and an element of order 15 */
    for (uint32_t a = 2; a < 256 && (!w4 || !w16); a++) {
        gf_limb A = a;
        uint64_t o = gf_mult_order(&F, &A);
        if (o == 3 && !w4) w4 = a;
        if (o == 15 && !w16) w16 = a;
    }
    if (tg_ok(&g, w4 && w16, "no elements of order 3 and 15 found")) {
        gf_limb w4b, w16b, w16c;
        uint64_t starts[3][4];
        gf_mul(&F, &w4b, &w4, &w4);   /* w^2 */
        gf_mul(&F, &w16b, &w16, &w16); /* other GF(16) elements */
        gf_mul(&F, &w16c, &w16b, &w16);
        starts[0][0] = 1; starts[0][1] = w4; starts[0][2] = 0; starts[0][3] = 0;
        starts[1][0] = w4b; starts[1][1] = 1; starts[1][2] = w4; starts[1][3] = w4; /* row sum w^2+1 = w != 0: invertible */
        starts[2][0] = w16; starts[2][1] = 1; starts[2][2] = w16c; starts[2][3] = w16b;
        for (int i = 0; i < 3; i++) {
            chain_t C;
            uint32_t z = 0, want;
            row_from_u64(&F, 4, starts[i], row);
            want = replay_loop_len(&F, 4, RULE_FROB, row, 64, &z);
            chain_init(&C);
            if (want && chain_run(&C, &F, 4, row, RULE_FROB, 1000, false, NULL, NULL) == GFX_OK)
                tg_ok(&g, C.status == CH_LOOP && C.loop_len == want && want <= (i < 2 ? 2u : 4u), "Frobenius start #%d (entries in GF(%d)): %s %u, replay %u", i,
                      i < 2 ? 4 : 16, chain_status_name(C.status), C.loop_len, want);
            else tg_ok(&g, want == 0, "Frobenius start #%d: chain_run failed", i);
            chain_free(&C);
        }
    }
    gf_free(&F);
    tg_end(&g);
}

/* (leftovers review) after a walk back stopped by its limit the insights must not count "the whole chain from the
   root": GF(2^8) 0x163 from E8 B5 FC C2 blocks after 6 rounds, its root is planet -210 and its 6 zero-inversion events
   start at planet -195; a walk of 100 planets sees 3 of them, the first at planet -86 */
static void t_walk_limit_words(tctx *T)
{
    static const uint64_t E8[4] = {0xE8, 0xB5, 0xFC, 0xC2};
    gf_field F;
    msgbuf mb;
    char txt[2][520];
    mb_init(&mb);
    txt[0][0] = txt[1][0] = '\0';
    if (field_code(&F, 2, 8, 0x163) != GFX_OK) {
        t_check(T, false, "gf_init GF(2^8) 0x163");
        gf_free(&F);
        return;
    }
    for (int pass = 0; pass < 2; pass++) {
        const uint32_t lim = pass == 0 ? 100u : 100000u;
        chain_t C;
        gf_limb row[4];
        insights I;
        bool whole = false, part = false;
        row_from_u64(&F, 4, E8, row);
        chain_init(&C);
        memset(&I, 0, sizeof I);
        if (chain_run(&C, &F, 4, row, RULE_INV, 1000, true, NULL, NULL) != GFX_OK || C.status != CH_BLOCKED ||
            chain_extend_backward(&C, lim, NULL) != GFX_OK) {
            mb_add(&mb, "walk of %u: chain or walk failed (%s)", lim, chain_status_name(C.status));
            chain_free(&C);
            continue;
        }
        insight_solar(&C, NULL, NULL, NULL, NULL, NULL, &I);
        for (size_t i = 0; i < I.n; i++) {
            const bool w = strstr(I.v[i].text, "whole chain") != NULL, p = strstr(I.v[i].text, "from planet -100 on") != NULL;
            if ((w || p) && !txt[pass][0]) snprintf(txt[pass], sizeof txt[pass], "%s", I.v[i].text);
            whole = whole || w;
            part = part || p;
        }
        if (pass == 0 && (C.back_root_found || C.start_index != 100u || whole || !part))
            mb_add(&mb, "walk of 100: root %s, %u planets back; insight \"%s\"", C.back_root_found ? "found" : "not found",
                   C.start_index, txt[0]);
        if (pass == 1 && (!C.back_root_found || C.start_index != 210u || !whole || part))
            mb_add(&mb, "full walk: root %s at planet -%u; insight \"%s\"", C.back_root_found ? "found" : "not found", C.start_index,
                   txt[1]);
        insights_free(&I);
        chain_free(&C);
    }
    gf_free(&F);
    t_check(T, mb.bad == 0, "insights after a walk back say \"whole chain\" only when the root was reached (GF(2^8) 0x163, E8 B5 FC C2: "
            "walk of 100 -> \"from planet -100 on\", full walk -> root at -210)%s", mb.s);
}

static void sec_chains(tctx *T)
{
    static const uint8_t S_E8[4] = {0xE8, 0xB5, 0xFC, 0xC2}, S_6D[4] = {0x6D, 0x84, 0x66, 0x67}, S_FC[4] = {0xFC, 0xC2, 0x30, 0xC5};
    t_named(T);
    t_jk_fixtures(T);
    t_chain_api(T);
    t_short_loops(T);
    t_walk_limit_words(T);
    run_fx4(T, "E8 B5 FC C2", S_E8, FX4_E8B5FCC2, true);
    run_fx4(T, "6D 84 66 67", S_6D, FX4_6D846667, false);
    run_fx4(T, "FC C2 30 C5", S_FC, FX4_FCC230C5, false);
    run_fx6(T);
    run_fx5(T);
    run_rules(T);
}

/* ================================================================================================
 * 3. Random properties
 * ================================================================================================ */

typedef struct {
    tgroup inv_row, inv_mat, det, det4, detscale, minors, shift, cb, jacobi, compound, matinv, symrel, symapi, circflag;
} prop_groups;

static uint32_t pair_index(uint32_t n, uint32_t a, uint32_t b) /* a < b, lexicographic */
{
    uint32_t idx = 0;
    for (uint32_t i = 0; i < a; i++) idx += n - 1 - i;
    return idx + (b - a - 1);
}

static void minor_direct(const gf_field *F, const gf_mat *M, uint32_t r1, uint32_t r2, uint32_t c1, uint32_t c2, gf_limb *out, gf_limb *t)
{
    gf_mul(F, out, mat_at(M, r1, c1), mat_at(M, r2, c2));
    gf_mul(F, t, mat_at(M, r1, c2), mat_at(M, r2, c1));
    gf_sub(F, out, out, t);
}

static void rot_row(const gf_field *F, uint32_t n, const gf_limb *a, uint32_t s, gf_limb *out) /* rotate right by s */
{
    for (uint32_t j = 0; j < n; j++) gf_copy(F, EL(F, out, j), EL(F, a, (j + n - s % n) % n));
}

static void props_circ(const gf_field *F, const char *fn, uint32_t n, uint32_t iters, uint64_t *rng, prop_groups *G)
{
    const uint32_t w = F->w, m2 = mat_minor2_count(n), nc = n * (n - 1) / 2;
    gf_limb *c = el_new(F, n), *ci = el_new(F, n), *pr = el_new(F, n), *e0 = el_new(F, n), *x = el_new(F, n), *y = el_new(F, n),
            *z = el_new(F, n), *rc = el_new(F, n);
    gf_limb *scr = el_new(F, CIRC_SCRATCH_LIMBS(n, w));
    gf_limb *d = el_new(F, 1), *md = el_new(F, 1), *myd = el_new(F, 1), *t = el_new(F, 1), *lam = el_new(F, 1), *u = el_new(F, 1),
            *v = el_new(F, 1);
    gf_limb *cm = el_new(F, m2), *mm = el_new(F, m2), *xm = el_new(F, m2);
    gf_mat M, Mi, P, I;
    bool zz = false;
    mat_init(&M, F, n);
    mat_init(&Mi, F, n);
    mat_init(&P, F, n);
    mat_init(&I, F, n);
    mat_set_identity(&I);
    gf_set_one(F, e0);

    /* index order of the 2x2 minors (SPEC 4.3) */
    tg_ok(&G->minors, m2 == nc * nc, "%s n=%u: mat_minor2_count = %u (want C(n,2)^2 = %u)", fn, n, m2, nc * nc);
    for (uint32_t idx = 0; idx < m2 && idx < nc * nc; idx++) {
        uint32_t r1 = 9, r2 = 9, c1 = 9, c2 = 9;
        mat_minor2_index(n, idx, &r1, &r2, &c1, &c2);
        tg_ok(&G->minors, r1 < r2 && r2 < n && c1 < c2 && c2 < n && pair_index(n, r1, r2) * nc + pair_index(n, c1, c2) == idx,
              "%s n=%u: mat_minor2_index(%u) = (%u,%u; %u,%u) is not the lexicographic order", fn, n, idx, r1, r2, c1, c2);
    }

    for (uint32_t it = 0; it < iters; it++) {
        bool inv_ok, det_ok, mdet_ok;
        uint32_t s;
        for (uint32_t j = 0; j < n; j++) el_rand(F, rng, EL(F, c, j));
        if (it % 5 == 0) gf_set_zero(F, EL(F, c, it % n)); /* include zero entries */
        inv_ok = circ_inverse_row(F, n, c, ci, scr);
        det_ok = circ_det(F, n, c, d, scr);
        mat_set_circulant(&M, c);
        mdet_ok = mat_det(&M, md);
        my_det(F, n, M.e, myd);
        tg_ok(&G->det, (det_ok ? !gf_is_zero(F, d) : true) && gf_equal(F, d, md) && gf_equal(F, d, myd) && mdet_ok == !gf_is_zero(F, myd),
              "%s n=%u: circ_det, mat_det and elimination disagree", fn, n);
        extrap_det_of_row(F, n, c, t);
        tg_ok(&G->det, gf_equal(F, t, myd), "%s n=%u: extrap_det_of_row != det", fn, n);
        tg_ok(&G->inv_row, inv_ok == !gf_is_zero(F, myd), "%s n=%u: circ_inverse_row %d but det %s", fn, n, inv_ok, gf_is_zero(F, myd) ? "0" : "!= 0");
        tg_ok(&G->circflag, mat_is_circulant(&M), "%s n=%u: mat_is_circulant(circulant) false", fn, n);
        if (inv_ok) {
            circ_mul_row(F, n, c, ci, pr);
            tg_ok(&G->inv_row, row_equal(F, n, pr, e0), "%s n=%u: C * C^-1 != I (circ_mul_row)", fn, n);
            circ_mul_row(F, n, ci, c, pr);
            tg_ok(&G->inv_row, row_equal(F, n, pr, e0), "%s n=%u: C^-1 * C != I (circ_mul_row)", fn, n);
            tg_ok(&G->inv_mat, mat_inverse(&M, &Mi), "%s n=%u: mat_inverse failed on an invertible circulant", fn, n);
            tg_ok(&G->inv_mat, mat_is_circulant(&Mi) && row_equal(F, n, Mi.e, ci), "%s n=%u: mat_inverse != circulant of circ_inverse_row", fn, n);
            mat_set_circulant(&Mi, ci);
            mat_mul(&M, &Mi, &P);
            tg_ok(&G->inv_mat, mat_equal(&P, &I), "%s n=%u: C * C^-1 != I (mat_mul)", fn, n);
            mat_mul(&Mi, &M, &P);
            tg_ok(&G->inv_mat, mat_equal(&P, &I), "%s n=%u: C^-1 * C != I (mat_mul)", fn, n);
            circ_det(F, n, ci, t, scr);
            gf_mul(F, t, t, d);
            tg_ok(&G->det, gf_is_one(F, t), "%s n=%u: det(C^-1) det(C) != 1", fn, n);
            /* symmetry relations of one round (SPEC 3.5), rule inverse */
            if (my_round(F, n, RULE_INV, c, rc, &zz, scr)) {
                el_rand_nonzero(F, rng, lam);
                for (uint32_t j = 0; j < n; j++) gf_mul(F, EL(F, x, j), lam, EL(F, c, j));
                my_round(F, n, RULE_INV, x, y, &zz, scr);
                for (uint32_t j = 0; j < n; j++) gf_mul(F, EL(F, z, j), lam, EL(F, rc, j));
                tg_ok(&G->symrel, row_equal(F, n, y, z), "%s n=%u: R(lambda c) != lambda R(c)", fn, n);
                s = (uint32_t)gfx_rand_below(rng, n);
                rot_row(F, n, c, s, x);
                my_round(F, n, RULE_INV, x, y, &zz, scr);
                rot_row(F, n, rc, n - s, z);
                tg_ok(&G->symrel, row_equal(F, n, y, z), "%s n=%u: R(rot^%u c) != rot^-%u R(c)", fn, n, s, s);
                for (uint32_t a = 1; a < n; a++) {
                    if (gcd_u32(a, n) != 1) continue;
                    for (uint32_t j = 0; j < n; j++) gf_copy(F, EL(F, x, j), EL(F, c, (uint32_t)((uint64_t)a * j % n)));
                    my_round(F, n, RULE_INV, x, y, &zz, scr);
                    for (uint32_t j = 0; j < n; j++) gf_copy(F, EL(F, z, j), EL(F, rc, (uint32_t)((uint64_t)a * j % n)));
                    tg_ok(&G->symrel, row_equal(F, n, y, z), "%s n=%u: R(mult_%u c) != mult_%u R(c)", fn, n, a, a);
                }
                for (uint32_t j = 0; j < n; j++) gf_frobenius(F, EL(F, x, j), EL(F, c, j));
                my_round(F, n, RULE_INV, x, y, &zz, scr);
                for (uint32_t j = 0; j < n; j++) gf_frobenius(F, EL(F, z, j), EL(F, rc, j));
                tg_ok(&G->symrel, row_equal(F, n, y, z), "%s n=%u: R(Frob c) != Frob R(c)", fn, n);
            }
        }
        if (n == 4 && F->p == 2) { /* t^4 - 1 = (t - 1)^4 in characteristic 2: det = (c0+c1+c2+c3)^4 */
            gf_add(F, t, EL(F, c, 0), EL(F, c, 1));
            gf_add(F, t, t, EL(F, c, 2));
            gf_add(F, t, t, EL(F, c, 3));
            gf_sqr(F, t, t);
            gf_sqr(F, t, t);
            tg_ok(&G->det4, gf_equal(F, t, d), "%s: 4x4 det != (xor of the row)^4", fn);
        }
        /* det(lambda rot^s c) = lambda^n (-1)^(s(n-1)) det(c) (SPEC 4.2) */
        el_rand_nonzero(F, rng, lam);
        s = (uint32_t)gfx_rand_below(rng, n);
        rot_row(F, n, c, s, x);
        for (uint32_t j = 0; j < n; j++) gf_mul(F, EL(F, x, j), lam, EL(F, x, j));
        circ_det(F, n, x, u, scr);
        gf_pow_u64(F, v, lam, n);
        gf_mul(F, v, v, d);
        if (((uint64_t)s * (n - 1)) % 2 == 1) gf_neg(F, v, v);
        tg_ok(&G->detscale, gf_equal(F, u, v), "%s n=%u: det(lambda rot^%u c) != lambda^n (-1)^(s(n-1)) det c", fn, n, s);
        /* 2x2 minors: three implementations and the direct formula */
        circ_minors2(F, n, c, cm);
        mat_minors2(&M, mm);
        extrap_micro_of_row(F, n, c, xm);
        for (uint32_t idx = 0; idx < m2; idx++) {
            uint32_t r1, r2, c1, c2;
            mat_minor2_index(n, idx, &r1, &r2, &c1, &c2);
            minor_direct(F, &M, r1, r2, c1, c2, t, u);
            tg_ok(&G->minors, gf_equal(F, EL(F, cm, idx), t) && gf_equal(F, EL(F, mm, idx), t) && gf_equal(F, EL(F, xm, idx), t),
                  "%s n=%u: minor %u (%u,%u; %u,%u) differs between circ_minors2/mat_minors2/extrap_micro_of_row/formula", fn, n, idx,
                  r1, r2, c1, c2);
            /* circulant symmetry: shifting all four indices by 1 keeps the minor; sorting the shifted pairs
             * swaps rows and/or columns, each swap flips the sign (no sign in characteristic 2) */
            {
                uint32_t s1 = (r1 + 1) % n, s2 = (r2 + 1) % n, t1 = (c1 + 1) % n, t2 = (c2 + 1) % n;
                uint32_t a1 = s1 < s2 ? s1 : s2, a2 = s1 < s2 ? s2 : s1, b1 = t1 < t2 ? t1 : t2, b2 = t1 < t2 ? t2 : t1;
                uint32_t j2 = pair_index(n, a1, a2) * nc + pair_index(n, b1, b2);
                gf_copy(F, u, EL(F, cm, idx));
                if (((s1 > s2) + (t1 > t2)) % 2 == 1) gf_neg(F, u, u);
                tg_ok(&G->shift, gf_equal(F, EL(F, cm, j2), u), "%s n=%u: minor (%u,%u;%u,%u) not invariant under the index shift", fn, n, r1, r2, c1, c2);
            }
        }
        /* a non-circulant must be recognised */
        if (n >= 2) {
            gf_set_one(F, t);
            gf_add(F, mat_at(&M, 0, 1), mat_at(&M, 0, 1), t);
            tg_ok(&G->circflag, !mat_is_circulant(&M), "%s n=%u: mat_is_circulant(non-circulant) true", fn, n);
        }
        /* chain_sym_relation: b = g*c for a random g must be recognised */
        {
            chain_symcopy g, out;
            uint32_t units[MAT_MAX_N], nu = 0;
            double lq = log10(F->q ? (double)F->q : 1e300), orbit;
            memset(&g, 0, sizeof g);
            memset(&out, 0, sizeof out);
            for (uint32_t a = 1; a < n; a++)
                if (gcd_u32(a, n) == 1) units[nu++] = a;
            g.found = true;
            g.frob = (uint32_t)gfx_rand_below(rng, F->k);
            g.mult = nu ? units[gfx_rand_below(rng, nu)] : 1;
            g.rot = (uint32_t)gfx_rand_below(rng, n);
            el_rand_nonzero(F, rng, g.lambda);
            for (uint32_t j = 0; j < n; j++) el_rand_nonzero(F, rng, EL(F, x, j));
            sym_apply(F, n, &g, 0, x, y);
            tg_ok(&G->symapi, chain_sym_relation(F, n, x, y, &out) && out.found && sym_consistent(F, n, &out, x, y),
                  "%s n=%u: chain_sym_relation missed b = g a (frob %u, mult %u, rot %u)", fn, n, g.frob, g.mult, g.rot);
            /* an unrelated row: only where the orbit is a negligible part of the space */
            orbit = log10((double)(F->q ? F->q : 2) * F->k * n * n);
            if (lq * n - orbit > 7.0) {
                for (uint32_t j = 0; j < n; j++) el_rand_nonzero(F, rng, EL(F, y, j));
                tg_ok(&G->symapi, !chain_sym_relation(F, n, x, y, &out), "%s n=%u: chain_sym_relation found a relation between random rows", fn, n);
            }
        }
    }
    mat_free(&M);
    mat_free(&Mi);
    mat_free(&P);
    mat_free(&I);
    free(c); free(ci); free(pr); free(e0); free(x); free(y); free(z); free(rc); free(scr);
    free(d); free(md); free(myd); free(t); free(lam); free(u); free(v);
    free(cm); free(mm); free(xm);
}

static void props_general(const gf_field *F, const char *fn, uint32_t n, uint32_t iters, uint64_t *rng, prop_groups *G)
{
    const uint32_t nc = n * (n - 1) / 2;
    gf_mat A, B, AB, Ai, P, I, CA, CB, CAB, CAi, Q, Inc;
    gf_limb *dA = el_new(F, 1), *dB = el_new(F, 1), *dAB = el_new(F, 1), *t = el_new(F, 1), *u = el_new(F, 1), *idA = el_new(F, 1);
    gf_limb *sub = el_new(F, (size_t)n * n);
    mat_init(&A, F, n);
    mat_init(&B, F, n);
    mat_init(&AB, F, n);
    mat_init(&Ai, F, n);
    mat_init(&P, F, n);
    mat_init(&I, F, n);
    mat_init(&CA, F, nc);
    mat_init(&CB, F, nc);
    mat_init(&CAB, F, nc);
    mat_init(&CAi, F, nc);
    mat_init(&Q, F, nc);
    mat_init(&Inc, F, nc);
    mat_set_identity(&I);
    mat_set_identity(&Inc);
    for (uint32_t it = 0; it < iters; it++) {
        bool ia;
        for (uint32_t i = 0; i < n * n; i++) {
            el_rand(F, rng, EL(F, A.e, i));
            el_rand(F, rng, EL(F, B.e, i));
        }
        mat_mul(&A, &B, &AB);
        mat_det(&A, dA);
        mat_det(&B, dB);
        mat_det(&AB, dAB);
        gf_mul(F, t, dA, dB);
        tg_ok(&G->matinv, gf_equal(F, t, dAB), "%s n=%u: det(AB) != det(A) det(B)", fn, n);
        my_det(F, n, A.e, u);
        tg_ok(&G->matinv, gf_equal(F, u, dA), "%s n=%u: mat_det differs from elimination", fn, n);
        /* Cauchy-Binet for the second compound: C2(AB) = C2(A) C2(B). mat_minors2 writes the C(n,2) x C(n,2)
         * compound row by row, which is exactly the gf_mat storage layout. */
        mat_minors2(&A, CA.e);
        mat_minors2(&B, CB.e);
        mat_minors2(&AB, CAB.e);
        mat_mul(&CA, &CB, &Q);
        tg_ok(&G->cb, mat_equal(&Q, &CAB), "%s n=%u: C2(AB) != C2(A) C2(B)", fn, n);
        /* Sylvester-Franke: det C2(A) = det(A)^(n-1) */
        mat_det(&CA, t);
        gf_pow_u64(F, u, dA, n - 1);
        tg_ok(&G->compound, gf_equal(F, t, u), "%s n=%u: det C2(A) != det(A)^(n-1)", fn, n);
        ia = mat_inverse(&A, &Ai);
        tg_ok(&G->matinv, ia == !gf_is_zero(F, dA), "%s n=%u: mat_inverse %d but det %s", fn, n, ia, gf_is_zero(F, dA) ? "0" : "!= 0");
        if (!ia) continue;
        mat_mul(&A, &Ai, &P);
        tg_ok(&G->matinv, mat_equal(&P, &I), "%s n=%u: A A^-1 != I", fn, n);
        mat_mul(&Ai, &A, &P);
        tg_ok(&G->matinv, mat_equal(&P, &I), "%s n=%u: A^-1 A != I", fn, n);
        mat_minors2(&Ai, CAi.e);
        mat_mul(&CAi, &CA, &Q);
        tg_ok(&G->compound, mat_equal(&Q, &Inc), "%s n=%u: C2(A^-1) C2(A) != I", fn, n);
        /* Jacobi's complementary minor theorem: minor of A^-1 with rows {r1,r2}, columns {c1,c2} equals
         * (-1)^(r1+r2+c1+c2) det(A)^-1 times the minor of A with rows {c1,c2}^c and columns {r1,r2}^c
         * (note the transposition; 0-based indices give the same parity as 1-based ones). In characteristic 2
         * the sign is 1. Verified numerically with the research code (identities.py) before use. */
        gf_inv(F, idA, dA);
        for (uint32_t idx = 0; idx < nc * nc; idx++) {
            uint32_t r1, r2, c1, c2, m = n - 2, ri = 0;
            mat_minor2_index(n, idx, &r1, &r2, &c1, &c2);
            for (uint32_t i = 0; i < n; i++) {
                uint32_t ci2 = 0;
                if (i == c1 || i == c2) continue;
                for (uint32_t j = 0; j < n; j++) {
                    if (j == r1 || j == r2) continue;
                    gf_copy(F, EL(F, sub, (size_t)ri * m + ci2), mat_at(&A, i, j));
                    ci2++;
                }
                ri++;
            }
            my_det(F, m, sub, t);
            gf_mul(F, t, t, idA);
            if ((r1 + r2 + c1 + c2) % 2 == 1) gf_neg(F, t, t);
            tg_ok(&G->jacobi, gf_equal(F, t, EL(F, CAi.e, idx)), "%s n=%u: Jacobi fails for rows (%u,%u) cols (%u,%u)", fn, n, r1, r2, c1, c2);
        }
    }
    mat_free(&A); mat_free(&B); mat_free(&AB); mat_free(&Ai); mat_free(&P); mat_free(&I);
    mat_free(&CA); mat_free(&CB); mat_free(&CAB); mat_free(&CAi); mat_free(&Q); mat_free(&Inc);
    free(dA); free(dB); free(dAB); free(t); free(u); free(idA); free(sub);
}

/* J constant and K constant except at zero-inversion planets, along GF(256) chains (SPEC 5.2) */
static void props_jk(tctx *T)
{
    static const uint32_t MODS[] = {0x11B, 0x12D, 0x139, 0x163, 0x171, 0x1DD, 0x1A9, 0x14D};
    static const uint64_t STR[3][4] = {{0xE8, 0xB5, 0xFC, 0xC2}, {0x6D, 0x84, 0x66, 0x67}, {0xFC, 0xC2, 0x30, 0xC5}};
    tgroup g;
    uint64_t rng = 4242, kz = 0, kchg = 0, steps = 0;
    const uint32_t maxp = T->quick ? 5000u : 60000u;
    tg_begin(&g, T, "J constant, K constant except at PL_ZERO_INV planets, jk_compute = SPEC 5.1 formulas (GF(256) chains)");
    for (int s = 0; s < 3 + (T->quick ? 4 : 20); s++)
        for (size_t mi = 0; mi < sizeof MODS / sizeof MODS[0]; mi++) {
            gf_field F;
            chain_t C;
            gf_limb row[4];
            uint64_t sv[4];
            bool have0 = false;
            gf_limb J0 = 0;
            if (s >= 3 && mi > 0) break; /* random strings only under AES */
            if (field_code(&F, 2, 8, MODS[mi]) != GFX_OK) continue;
            for (int j = 0; j < 4; j++) sv[j] = s < 3 ? STR[s][j] : gfx_rand_below(&rng, 256);
            row_from_u64(&F, 4, sv, row);
            chain_init(&C);
            if (chain_run(&C, &F, 4, row, RULE_INV, maxp, false, NULL, NULL) == GFX_OK) {
                gf_limb Kp = 0;
                bool dp = false;
                for (uint32_t i = 0; i <= C.count; i++) {
                    uint32_t ii = i % C.count; /* i == count: the closing transition of a loop */
                    gf_limb J = 0, K = 0, R = 0, u = 0, J2 = 0, K2 = 0, R2 = 0, u2 = 0;
                    bool d, d2;
                    if (i == C.count && C.status != CH_LOOP) break;
                    d = jk_compute(&F, 4, chain_row(&C, ii), &J, &K, &R, &u);
                    if (i < C.count) {
                        d2 = my_jk(&F, chain_row(&C, ii), &J2, &K2, &R2, &u2);
                        tg_ok(&g, d == d2 && (!d || (J == J2 && K == K2 && R == R2 && u == u2)), "0x%03X planet %u: jk_compute != SPEC 5.1", MODS[mi], ii);
                    }
                    if (d) {
                        if (!have0) {
                            J0 = J;
                            have0 = true;
                        }
                        tg_ok(&g, J == J0, "0x%03X %02X%02X%02X%02X planet %u: J changed %02X -> %02X", MODS[mi], (unsigned)sv[0], (unsigned)sv[1],
                              (unsigned)sv[2], (unsigned)sv[3], ii, J0, J);
                        if (i > 0 && dp) {
                            steps++;
                            if (C.flags[ii] & PL_ZERO_INV) {
                                kz++;
                                if (K != Kp) kchg++;
                            } else
                                tg_ok(&g, K == Kp, "0x%03X planet %u: K changed %02X -> %02X without a zero inversion", MODS[mi], ii, Kp, K);
                        }
                    }
                    dp = d;
                    Kp = K;
                }
            }
            chain_free(&C);
            gf_free(&F);
        }
    tg_end(&g);
    t_info(T, "J/K: %" PRIu64 " transitions checked; K changed at %" PRIu64 " of %" PRIu64 " zero-inversion planets (research: 15,258 of 15,259)",
           steps, kchg, kz);
}

static void sec_props(tctx *T)
{
    static const struct {
        const char *name;
        uint32_t p, k;
        uint64_t code; /* 0 = first IRR */
    } PF[] = {{"GF(2^8) AES", 2, 8, 0x11B}, {"GF(2^8) 0x11D", 2, 8, 0x11D}, {"GF(3^4)", 3, 4, 0}, {"GF(5^3)", 5, 3, 0},
              {"GF(101)", 101, 1, 101}, {"GF(1000003)", 1000003, 1, 1000003}, {"GF(2^21)", 2, 21, 0}, {"GF(3301^4)", 3301, 4, 0}};
    prop_groups G;
    uint64_t rng = 20261204;
    tg_begin(&G.inv_row, T, "circ_inverse_row(C) * C = I via circ_mul_row (both orders), inverse exists iff det != 0");
    tg_begin(&G.inv_mat, T, "circ_inverse_row matches mat_inverse; C * C^-1 = I via mat_mul");
    tg_begin(&G.det, T, "circ_det = mat_det = elimination = extrap_det_of_row; det(C^-1) det(C) = 1");
    tg_begin(&G.det4, T, "4x4 characteristic 2: det(C) = (c0+c1+c2+c3)^4 (SPEC 4.2)");
    tg_begin(&G.detscale, T, "det(lambda rot^s c) = lambda^n (-1)^(s(n-1)) det(c) (SPEC 4.2)");
    tg_begin(&G.minors, T, "2x2 minors: lexicographic index order, circ_minors2 = mat_minors2 = extrap_micro_of_row = formula (SPEC 4.3)");
    tg_begin(&G.shift, T, "circulant minors invariant under shifting all four indices by 1 (with the sorting sign)");
    tg_begin(&G.cb, T, "Cauchy-Binet: C2(AB) = C2(A) C2(B) on random matrices");
    tg_begin(&G.jacobi, T, "Jacobi: minors of A^-1 = sign * det(A)^-1 * complementary minors of A (transposed)");
    tg_begin(&G.compound, T, "det C2(A) = det(A)^(n-1), C2(A^-1) C2(A) = I");
    tg_begin(&G.matinv, T, "mat_inverse, mat_mul, mat_det on random general matrices; det(AB) = det(A) det(B)");
    tg_begin(&G.symrel, T, "one round commutes with scaling, rotation (inverted), multipliers/reflection, Frobenius (SPEC 3.5)");
    tg_begin(&G.symapi, T, "chain_sym_relation recognises b = g a for random g, and rejects unrelated rows");
    tg_begin(&G.circflag, T, "mat_is_circulant");
    for (size_t i = 0; i < sizeof PF / sizeof PF[0]; i++) {
        gf_field F;
        int rc = PF[i].code ? field_code(&F, PF[i].p, PF[i].k, PF[i].code) : field_first(&F, PF[i].p, PF[i].k);
        if (!t_check(T, rc == GFX_OK, "%s: gf_init", PF[i].name)) {
            gf_free(&F);
            continue;
        }
        for (uint32_t n = 3; n <= 6; n++) {
            uint32_t it = F.w == 1 ? (T->quick ? 10u : 40u) : (T->quick ? 2u : 6u);
            props_circ(&F, PF[i].name, n, it, &rng, &G);
            props_general(&F, PF[i].name, n, F.w == 1 ? (T->quick ? 4u : 12u) : (T->quick ? 1u : 3u), &rng, &G);
        }
        gf_free(&F);
    }
    tg_end(&G.inv_row);
    tg_end(&G.inv_mat);
    tg_end(&G.det);
    tg_end(&G.det4);
    tg_end(&G.detscale);
    tg_end(&G.minors);
    tg_end(&G.shift);
    tg_end(&G.cb);
    tg_end(&G.jacobi);
    tg_end(&G.compound);
    tg_end(&G.matinv);
    tg_end(&G.symrel);
    tg_end(&G.symapi);
    tg_end(&G.circflag);
    props_jk(T);
}

/* ================================================================================================
 * 4. Encodings, starting rows, numerology, streams and letters
 * ================================================================================================ */

static bool syms_are(const symbols *s, const uint64_t *v, uint32_t m)
{
    if (s->m != m || (m && !s->v)) return false;
    for (uint32_t i = 0; i < m; i++)
        if (s->v[i] != v[i]) return false;
    return true;
}

static void t_parse(tctx *T)
{
    static const struct {
        const char *text;
        enc_kind kind;
        uint32_t m;
        uint64_t v[12];
        uint64_t base;
    } P[] = {{"HELLO", ENC_A1Z26, 5, {8, 5, 12, 12, 15}, 27},
             {"Hello, World", ENC_A1Z26, 10, {8, 5, 12, 12, 15, 23, 15, 18, 12, 4}, 27},
             {"HELLO", ENC_A0Z25, 5, {7, 4, 11, 11, 14}, 26},
             {"HELLO", ENC_PYTHAGOREAN, 5, {8, 5, 3, 3, 6}, 10},
             {"HELLO", ENC_CHALDEAN, 5, {5, 5, 3, 3, 7}, 9},
             {"E8 b5,FC-C2", ENC_HEX, 4, {232, 181, 252, 194}, 256},
             {"{1,6,3,9,0}", ENC_NUMBERS, 5, {1, 6, 3, 9, 0}, 10},
             {"12 345, 6", ENC_NUMBERS, 3, {12, 345, 6}, 346},
             {"THE", ENC_RUNES, 2, {2, 18}, 29},
             {"KING", ENC_RUNES, 2, {5, 21}, 29},
             {"EAEO", ENC_RUNES, 2, {28, 12}, 29},
             {"H\xC3\xA9", ENC_BYTES, 3, {72, 195, 169}, 256}};
    for (size_t i = 0; i < sizeof P / sizeof P[0]; i++) {
        symbols s;
        char got[256], want[256];
        int rc;
        memset(&s, 0, sizeof s);
        rc = enc_parse(P[i].text, P[i].kind, &s);
        u64_list(P[i].v, P[i].m, false, want, sizeof want);
        if (rc == GFX_OK) u64_list(s.v, s.m, false, got, sizeof got);
        else snprintf(got, sizeof got, "error %d (%s)", rc, s.note);
        t_check(T, rc == GFX_OK && syms_are(&s, P[i].v, P[i].m) && s.base == P[i].base && s.kind == P[i].kind,
                "enc_parse(\"%s\", %s) = %s, alphabet %" PRIu64 " (got %s, alphabet %" PRIu64 ")", P[i].text, enc_name(P[i].kind), want,
                P[i].base, got, s.base);
        enc_free(&s);
    }
    {   /* runic glyphs: thorn (U+16A6) and ehwaz (U+16D6) */
        symbols s;
        char text[32];
        static const uint64_t V[2] = {2, 18};
        memset(&s, 0, sizeof s);
        snprintf(text, sizeof text, "%s%s", rune_glyph_utf8(2), rune_glyph_utf8(18));
        t_check(T, enc_parse(text, ENC_RUNES, &s) == GFX_OK && syms_are(&s, V, 2), "enc_parse(runic glyphs of TH, E) = 2, 18");
        enc_free(&s);
    }
    {
        msgbuf mb;
        mb_init(&mb);
        if (strcmp(rune_latin(2), "TH") != 0 || strcmp(rune_latin(18), "E") != 0 || strcmp(rune_latin(0), "F") != 0) mb_add(&mb, "rune_latin");
        if (rune_prime(0) != 2 || rune_prime(2) != 5 || rune_prime(28) != 109) mb_add(&mb, "rune_prime");
        if (strcmp(rune_glyph_utf8(0), "\xE1\x9A\xA0") != 0) mb_add(&mb, "rune_glyph_utf8(0) is not U+16A0");
        for (int k = 0; k < ENC_COUNT; k++)
            if (!enc_name((enc_kind)k) || !enc_description((enc_kind)k)) mb_add(&mb, "enc_name/enc_description(%d)", k);
        for (int k = 0; k <= MAP_PACK; k++)
            if (!map_name((map_kind)k)) mb_add(&mb, "map_name(%d)", k);
        t_check(T, mb.bad == 0, "runes: F = 0, TH = 2 (prime 5), E = 18, EA = 28 (prime 109), glyph U+16A0; names%s", mb.s);
    }
    {
        symbols s;
        msgbuf mb;
        mb_init(&mb);
        memset(&s, 0, sizeof s);
        s.m = 4;
        if (enc_matrix_size(&s, SIZE_STRING_LENGTH, 4) != 4) mb_add(&mb, "m=4 -> %u", enc_matrix_size(&s, SIZE_STRING_LENGTH, 4));
        s.m = 1;
        if (enc_matrix_size(&s, SIZE_STRING_LENGTH, 4) != 2) mb_add(&mb, "m=1 -> %u", enc_matrix_size(&s, SIZE_STRING_LENGTH, 4));
        s.m = 40;
        if (enc_matrix_size(&s, SIZE_STRING_LENGTH, 4) != MAT_MAX_N) mb_add(&mb, "m=40 -> %u", enc_matrix_size(&s, SIZE_STRING_LENGTH, 4));
        if (enc_matrix_size(&s, SIZE_FIXED, 5) != 5) mb_add(&mb, "fixed 5");
        t_check(T, mb.bad == 0, "enc_matrix_size: string length clamps to 2..16, fixed n (SPEC 2.2)%s", mb.s);
    }
}

/* expected Spread digits (SPEC 2.3 revision 0.2): slot j = t*n + i (coefficient t of element i, coefficient-major)
 * gets v[(j + floor(j/m)) mod m] mod p; dig is element-major (element i digit t at [i*k + t]) */
static void spread_expect(const symbols *s, uint32_t n, uint32_t p, uint32_t k, uint32_t *dig)
{
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t t = 0; t < k; t++) {
            const uint32_t j = t * n + i;
            dig[i * k + t] = (uint32_t)(s->v[(j + j / s->m) % s->m] % p);
        }
}

static void t_start_rows(tctx *T)
{
    gf_field F;
    symbols s;
    start_info si;
    gf_limb *row;
    msgbuf mb;
    char b1[512];

    /* GF(256) Direct */
    memset(&s, 0, sizeof s);
    field_code(&F, 2, 8, 0x11B);
    row = el_new(&F, 16);
    {
        static const uint64_t B4[4] = {0xE8, 0xB5, 0xFC, 0xC2};
        mb_init(&mb);
        enc_parse("E8 B5 FC C2", ENC_HEX, &s);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 4, MAP_DIRECT, row, &si) != GFX_OK || !row_is_u64(&F, 4, row, B4)) mb_add(&mb, "row [%s]", row_text(&F, 4, row, b1, sizeof b1));
        if (si.used != MAP_DIRECT || si.folded || si.summed || si.padded || si.symbols_used != 4) mb_add(&mb, "info used %d folded %d summed %d padded %d used %u",
                                                                                                         si.used, si.folded, si.summed, si.padded, si.symbols_used);
        {   /* the row's subfield degree is the lcm of the entries' degrees (SPEC 1.8); here 8 (E8 B5 FC C2 is not
             * inside GF(16): the Frobenius rule loops in exactly 8 under all 30 polynomials) */
            uint32_t deg = 1;
            for (int i = 0; i < 4; i++) {
                uint32_t d = gf_subfield_degree(&F, EL(&F, row, i)), l = deg;
                while (l % d) l += deg;
                deg = l;
            }
            if (si.subfield_degree != 8 || deg != 8) mb_add(&mb, "subfield degree %u, lcm of the entries %u (want 8)", si.subfield_degree, deg);
        }
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 4, MAP_AUTO, row, &si) != GFX_OK || si.used != MAP_DIRECT || !row_is_u64(&F, 4, row, B4))
            mb_add(&mb, "auto in GF(256) used %d (B = 256 > p = 2 must give Direct)", si.used);
        t_check(T, mb.bad == 0, "enc_start_row Direct in GF(256), n = 4: E8 B5 FC C2 reproduces the bytes; Auto picks Direct (SPEC 2.3)%s", mb.s);
        enc_free(&s);
    }
    {
        static const uint64_t SUM[4] = {0xE8 ^ 0x30, 0xB5 ^ 0xC5, 0xFC, 0xC2}, PAD[4] = {0xE8, 0xB5, 0, 0};
        mb_init(&mb);
        enc_parse("E8 B5 FC C2 30 C5", ENC_HEX, &s);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 4, MAP_DIRECT, row, &si) != GFX_OK || !row_is_u64(&F, 4, row, SUM) || !si.summed || si.symbols_used != 6)
            mb_add(&mb, "m > n: [%s] summed %d used %u", row_text(&F, 4, row, b1, sizeof b1), si.summed, si.symbols_used);
        enc_free(&s);
        enc_parse("E8 B5", ENC_HEX, &s);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 4, MAP_DIRECT, row, &si) != GFX_OK || !row_is_u64(&F, 4, row, PAD) || !si.padded)
            mb_add(&mb, "m < n: [%s] padded %d", row_text(&F, 4, row, b1, sizeof b1), si.padded);
        enc_free(&s);
        t_check(T, mb.bad == 0, "Direct with m > n adds symbols (XOR in GF(256)): [E8^30, B5^C5, FC, C2]; m < n pads with 0%s", mb.s);
    }
    {   /* Pack in GF(256): one symbol per element, extra symbols ignored */
        static const uint64_t PK[4] = {8, 5, 12, 12};
        mb_init(&mb);
        enc_parse("HELLO", ENC_A1Z26, &s);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 4, MAP_PACK, row, &si) != GFX_OK || !row_is_u64(&F, 4, row, PK) || si.used != MAP_PACK)
            mb_add(&mb, "[%s]", row_text(&F, 4, row, b1, sizeof b1));
        enc_free(&s);
        t_check(T, mb.bad == 0, "Pack in GF(256), HELLO (A1Z26, B = 27): one symbol per element -> 8 5 12 12%s", mb.s);
    }
    free(row);
    gf_free(&F);

    /* GF(27): Direct folding and Spread */
    field_code(&F, 3, 3, 34);
    row = el_new(&F, 16);
    {
        static const uint64_t FO[3] = {1, 6, 3};
        uint32_t dig[64], got[GF_MAX_K];
        mb_init(&mb);
        enc_parse("{1,6,30}", ENC_NUMBERS, &s);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 3, MAP_DIRECT, row, &si) != GFX_OK || !row_is_u64(&F, 3, row, FO) || !si.folded)
            mb_add(&mb, "folding: [%s] folded %d", row_text(&F, 3, row, b1, sizeof b1), si.folded);
        enc_free(&s);
        enc_parse("{1,6,3,9,0}", ENC_NUMBERS, &s);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 5, MAP_DIRECT, row, &si) != GFX_OK || !row_is_u64(&F, 5, row, s.v)) mb_add(&mb, "research input {1,6,3,9,0}");
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 5, MAP_AUTO, row, &si) != GFX_OK || si.used != MAP_DIRECT) mb_add(&mb, "auto with B = 10 > p = 3 used %d", si.used);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 5, MAP_SPREAD, row, &si) != GFX_OK || si.used != MAP_SPREAD || !si.folded) mb_add(&mb, "spread used %d folded %d", si.used, si.folded);
        spread_expect(&s, 5, 3, 3, dig);
        for (uint32_t i = 0; i < 5; i++) {
            gf_to_digits(&F, EL(&F, row, i), got);
            if (memcmp(got, dig + i * 3, 3 * sizeof(uint32_t)) != 0) {
                mb_add(&mb, "spread element %u", i);
                break;
            }
        }
        enc_free(&s);
        t_check(T, mb.bad == 0, "GF(27): Direct folds 30 -> 3, reproduces {1,6,3,9,0}; Spread slot formula j = t*n + i -> v[(j + j/m) mod m] mod p%s", mb.s);
    }
    free(row);
    gf_free(&F);

    /* GF(2^16) Pack: 3 A1Z26 symbols per element */
    if (field_first(&F, 2, 16) == GFX_OK) {
        static const uint64_t PK[4] = {8891, 417, 0, 0};
        row = el_new(&F, 16);
        mb_init(&mb);
        enc_parse("HELLO", ENC_A1Z26, &s);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 4, MAP_PACK, row, &si) != GFX_OK || !row_is_u64(&F, 4, row, PK))
            mb_add(&mb, "[%s]", row_text(&F, 4, row, b1, sizeof b1));
        enc_free(&s);
        t_check(T, mb.bad == 0, "Pack in GF(2^16): c = floor(16 log 2 / log 27) = 3 symbols per element: 8+5*27+12*27^2 = 8891, 12+15*27 = 417%s", mb.s);
        free(row);
    } else t_check(T, false, "gf_init GF(2^16)");
    gf_free(&F);

    /* GF(3301^40): Spread vs Direct confinement (SPEC 1.8), Pack */
    if (field_sampled(&F, 3301, 40, 1) == GFX_OK) {
        uint32_t dig[4 * 40], got[GF_MAX_K];
        row = el_new(&F, 16);
        mb_init(&mb);
        enc_parse("E8 B5 FC C2", ENC_HEX, &s);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 4, MAP_AUTO, row, &si) != GFX_OK || si.used != MAP_SPREAD) mb_add(&mb, "auto used %d (want Spread: k > 1 and B <= p)", si.used);
        if (si.subfield_degree != 40) mb_add(&mb, "Spread subfield degree %u (want 40)", si.subfield_degree);
        spread_expect(&s, 4, 3301, 40, dig);
        for (uint32_t i = 0; i < 4; i++) {
            gf_to_digits(&F, EL(&F, row, i), got);
            if (memcmp(got, dig + i * 40, 40 * sizeof(uint32_t)) != 0) {
                mb_add(&mb, "spread digits of element %u", i);
                break;
            }
            if (gf_subfield_degree(&F, EL(&F, row, i)) != 40) mb_add(&mb, "element %u has subfield degree %u", i, gf_subfield_degree(&F, EL(&F, row, i)));
        }
        /* regression (SPEC 2.3 revision 0.2): the element-major order of revision 0.1 mapped this input to the periodic
         * row [a, b, a, b], singular in every solar system; coefficient-major order gives 4 distinct elements */
        for (uint32_t i = 0; i < 4; i++)
            for (uint32_t j = i + 1; j < 4; j++)
                if (row_equal(&F, 1, EL(&F, row, i), EL(&F, row, j))) mb_add(&mb, "spread elements %u and %u are equal", i, j);
        if (si.singular || si.repaired) mb_add(&mb, "spread start flagged singular %d / repaired %d", si.singular, si.repaired);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 4, MAP_DIRECT, row, &si) != GFX_OK || si.subfield_degree != 1 || si.used != MAP_DIRECT)
            mb_add(&mb, "Direct subfield degree %u (want 1: bytes are constants of GF(3301))", si.subfield_degree);
        memset(&si, 0, sizeof si);
        if (enc_start_row(&F, &s, 4, MAP_PACK, row, &si) != GFX_OK) mb_add(&mb, "pack failed");
        else {
            uint64_t v = 0xC2FCB5E8ull; /* 58 symbols per element: element 0 = E8 + B5*256 + FC*256^2 + C2*256^3 */
            uint32_t want[40];
            for (int t = 0; t < 40; t++) {
                want[t] = (uint32_t)(v % 3301);
                v /= 3301;
            }
            gf_to_digits(&F, EL(&F, row, 0), got);
            if (memcmp(got, want, sizeof want) != 0) mb_add(&mb, "pack element 0 is not 0xC2FCB5E8 in base 3301");
            for (uint32_t i = 1; i < 4; i++)
                if (!gf_is_zero(&F, EL(&F, row, i))) mb_add(&mb, "pack element %u not 0", i);
        }
        enc_free(&s);
        t_check(T, mb.bad == 0, "GF(3301^40): Auto = Spread, subfield degree 40 and 4 distinct elements for E8 B5 FC C2, Direct gives degree 1 "
                "(SPEC 1.8); Pack 58 bytes per element%s", mb.s);
        free(row);
    } else t_check(T, false, "gf_init GF(3301^40) sampled");
    gf_free(&F);
}

/* determinant of the circulant of `row` is zero (via circ_det) */
static bool circ_singular(const gf_field *F, uint32_t n, const gf_limb *row)
{
    gf_limb *scr = (gf_limb *)xcalloc(CIRC_SCRATCH_LIMBS(n, F->w), sizeof(gf_limb)), *det = el_new(F, 1);
    const bool sing = !circ_det(F, n, row, det, scr) || gf_is_zero(F, det);
    free(scr);
    free(det);
    return sing;
}

/* Is the start given by base-p digits (element-major) singular under EVERY irreducible polynomial of degree k? */
static bool singular_in_every_irr(uint32_t p, uint32_t k, uint32_t n, const uint32_t *dig, uint32_t *irr_count)
{
    poly_iter it;
    uint32_t f[GF_MAX_K + 1], cnt = 0;
    bool all = true;
    poly_iter_init(&it, p, k);
    while (all && poly_iter_next(&it, f)) {
        gf_field G;
        gf_limb *row;
        if (field_poly(&G, p, k, f) != GFX_OK) {
            gf_free(&G);
            continue;
        }
        row = el_new(&G, n);
        for (uint32_t i = 0; i < n; i++) gf_from_digits(&G, EL(&G, row, i), dig + (size_t)i * k);
        if (!circ_singular(&G, n, row)) all = false;
        cnt++;
        free(row);
        gf_free(&G);
    }
    if (irr_count) *irr_count = cnt;
    return all && cnt > 0;
}

/* SPEC 2.3 revision 0.2: coefficient-major Spread, the structural singularity test and the Spread repair. The
 * structural claim is checked by brute force over every IRR of small fields. */
static void t_spread_structure(tctx *T)
{
    static const struct { uint32_t p, k; } SMALL[] = {{2, 4}, {2, 6}, {3, 3}, {3, 4}, {5, 2}, {7, 2}, {13, 2}};
    uint64_t rng = 20261204;
    tgroup g;
    msgbuf mb;
    uint32_t repaired = 0, flagged = 0, rows = 0, plain_singular_all = 0;

    tg_begin(&g, T, "Spread (SPEC 2.3 rev. 0.2) in small fields, brute force over every IRR: digits = the coefficient-major formula unless "
                    "repaired; a repaired row differs in one digit and is regular under some IRR, its unrepaired form is singular under all; "
                    "`singular` (Direct, Pack) implies singular under every IRR");
    for (size_t c = 0; c < sizeof SMALL / sizeof SMALL[0]; c++) {
        const uint32_t p = SMALL[c].p, k = SMALL[c].k;
        gf_field F;
        if (field_first(&F, p, k) != GFX_OK) {
            tg_ok(&g, false, "gf_init GF(%u^%u)", p, k);
            gf_free(&F);
            continue;
        }
        for (int rep = 0; rep < 60; rep++) {
            const uint32_t n = 2 + (uint32_t)gfx_rand_below(&rng, 5);           /* 2..6 */
            const uint32_t m = 1 + (uint32_t)gfx_rand_below(&rng, 2 * n + 1);   /* 1..2n+1: short and repetitive inputs */
            symbols s;
            start_info si;
            gf_limb *row = el_new(&F, n);
            uint32_t *want = (uint32_t *)xcalloc((size_t)n * k, sizeof(uint32_t)), *got = (uint32_t *)xcalloc((size_t)n * k, sizeof(uint32_t));
            uint32_t diff = 0, nirr = 0;
            memset(&s, 0, sizeof s);
            s.m = m;
            s.base = p;
            s.kind = ENC_NUMBERS;
            s.v = (uint64_t *)xcalloc(m, sizeof(uint64_t));
            for (uint32_t i = 0; i < m; i++) s.v[i] = gfx_rand_below(&rng, rep % 3 == 0 ? 2u : p);   /* many repeated symbols */
            memset(&si, 0, sizeof si);
            if (!tg_ok(&g, enc_start_row(&F, &s, n, MAP_SPREAD, row, &si) == GFX_OK && si.used == MAP_SPREAD, "GF(%u^%u) n %u: enc_start_row", p, k, n))
                goto next;
            spread_expect(&s, n, p, k, want);
            for (uint32_t i = 0; i < n; i++) gf_to_digits(&F, EL(&F, row, i), got + (size_t)i * k);
            for (uint32_t i = 0; i < n * k; i++) diff += want[i] != got[i];
            rows++;
            if (si.repaired) {
                repaired++;
                tg_ok(&g, diff == 1, "GF(%u^%u) n %u m %u: repaired row differs in %u digits (want 1)", p, k, n, m, diff);
                tg_ok(&g, singular_in_every_irr(p, k, n, want, &nirr), "GF(%u^%u) n %u m %u: the unrepaired row is regular under some IRR, yet it was repaired",
                      p, k, n, m);
                tg_ok(&g, !singular_in_every_irr(p, k, n, got, &nirr), "GF(%u^%u) n %u m %u: the repaired row is still singular under all %u IRRs", p, k, n,
                      m, nirr);
                tg_ok(&g, !si.singular, "GF(%u^%u): repaired and singular both set", p, k);
            } else {
                tg_ok(&g, diff == 0, "GF(%u^%u) n %u m %u: %u digits differ from the SPEC formula without a repair", p, k, n, m, diff);
                if (si.singular) flagged++;
                if (singular_in_every_irr(p, k, n, got, &nirr)) plain_singular_all++;   /* coincidence in small fields */
            }
            /* Direct and Pack: `singular` must mean singular under every IRR (the structural direction is a theorem) */
            for (int mk = MAP_DIRECT; mk <= MAP_PACK; mk += MAP_PACK - MAP_DIRECT) {
                start_info s2;
                memset(&s2, 0, sizeof s2);
                if (enc_start_row(&F, &s, n, (map_kind)mk, row, &s2) != GFX_OK) continue;
                if (s2.repaired) tg_ok(&g, false, "%s repaired a row (only Spread may)", map_name((map_kind)mk));
                if (s2.singular) {
                    for (uint32_t i = 0; i < n; i++) gf_to_digits(&F, EL(&F, row, i), got + (size_t)i * k);
                    tg_ok(&g, singular_in_every_irr(p, k, n, got, &nirr), "GF(%u^%u) %s n %u: flagged singular but regular under some IRR", p, k,
                          map_name((map_kind)mk), n);
                }
            }
        next:
            free(s.v);
            free(want);
            free(got);
            free(row);
        }
        gf_free(&F);
    }
    tg_end(&g);
    t_info(T, "spread rows: %u, repaired %u, flagged singular %u, unrepaired but singular under every IRR by coincidence %u", rows, repaired, flagged,
           plain_singular_all);
    t_check(T, repaired > 0 && flagged == 0, "Spread repairs every structurally singular row (%u of %u random short/repetitive rows repaired, %u left singular)",
            repaired, rows, flagged);

    /* the flagship: E8 B5 FC C2 in GF(3301^40) is regular under every sampled IRR (rev. 0.1: [a, b, a, b], blocked 0 everywhere) */
    mb_init(&mb);
    {
        symbols s;
        uint32_t dig[4 * 40];
        memset(&s, 0, sizeof s);
        enc_parse("E8 B5 FC C2", ENC_HEX, &s);
        for (uint64_t seed = 1; seed <= 12; seed++) {
            gf_field F;
            gf_limb *row;
            start_info si;
            if (field_sampled(&F, 3301, 40, seed) != GFX_OK) {
                mb_add(&mb, "gf_init seed %" PRIu64, seed);
                gf_free(&F);
                continue;
            }
            row = el_new(&F, 4);
            memset(&si, 0, sizeof si);
            enc_start_row(&F, &s, 4, MAP_AUTO, row, &si);
            if (si.used != MAP_SPREAD || si.singular || si.repaired) mb_add(&mb, "seed %" PRIu64 ": used %d singular %d repaired %d", seed, si.used, si.singular, si.repaired);
            if (circ_singular(&F, 4, row)) mb_add(&mb, "seed %" PRIu64 ": singular start", seed);
            if (seed == 1) {
                for (uint32_t i = 0; i < 4; i++) gf_to_digits(&F, EL(&F, row, i), dig + i * 40);
                /* coefficient t of element i is symbol (t*4 + i + t) mod 4 = (i + t) mod 4 (m = n = 4: one pass per coefficient) */
                for (uint32_t i = 0; i < 4; i++)
                    for (uint32_t t = 0; t < 40; t++)
                        if (dig[i * 40 + t] != (uint32_t)s.v[(i + t) % 4]) {
                            mb_add(&mb, "digit %u of element %u", t, i);
                            t = 40;
                            i = 4;
                        }
            }
            free(row);
            gf_free(&F);
        }
        enc_free(&s);
    }
    t_check(T, mb.bad == 0, "regression: E8 B5 FC C2 in GF(3301^40), Auto = Spread: element i coefficient t = symbol (i + t) mod 4, regular under 12 sampled IRRs%s",
            mb.s);

    /* short and periodic inputs */
    mb_init(&mb);
    {
        static const char *const SHORT[] = {"A", "AB", "AAAA", "ABAB", "ABC"};
        gf_field F;
        if (field_sampled(&F, 3301, 40, 1) == GFX_OK) {
            gf_limb *row = el_new(&F, 4);
            for (size_t i = 0; i < sizeof SHORT / sizeof SHORT[0]; i++) {
                symbols s;
                start_info si;
                memset(&s, 0, sizeof s);
                memset(&si, 0, sizeof si);
                enc_parse(SHORT[i], ENC_A1Z26, &s);
                enc_start_row(&F, &s, 4, MAP_SPREAD, row, &si);
                if (si.singular || circ_singular(&F, 4, row)) mb_add(&mb, "%s: singular start (singular %d repaired %d)", SHORT[i], si.singular, si.repaired);
                if (row_equal(&F, 1, EL(&F, row, 0), EL(&F, row, 2)) && row_equal(&F, 1, EL(&F, row, 1), EL(&F, row, 3)))
                    mb_add(&mb, "%s: periodic row", SHORT[i]);
                enc_free(&s);
            }
            free(row);
        } else mb_add(&mb, "gf_init");
        gf_free(&F);
        /* Direct keeps the research mapping and only reports: E8 E8 E8 E8 (period 1) and E8 B5 E8 B5 (period 2) in GF(256) */
        if (field_code(&F, 2, 8, 0x11B) == GFX_OK) {
            static const char *const PER[2] = {"E8 E8 E8 E8", "E8 B5 E8 B5"};
            gf_limb *row = el_new(&F, 4);
            for (int i = 0; i < 2; i++) {
                symbols s;
                start_info si;
                char want[32];
                memset(&s, 0, sizeof s);
                memset(&si, 0, sizeof si);
                enc_parse(PER[i], ENC_HEX, &s);
                enc_start_row(&F, &s, 4, MAP_DIRECT, row, &si);
                snprintf(want, sizeof want, "period %d", i + 1);
                if (!si.singular || si.repaired || !strstr(si.note, want)) mb_add(&mb, "Direct %s: singular %d repaired %d note \"%s\"", PER[i], si.singular, si.repaired, si.note);
                enc_free(&s);
            }
            free(row);
        } else mb_add(&mb, "gf_init GF(256)");
        gf_free(&F);
    }
    t_check(T, mb.bad == 0, "Spread repairs the short inputs A, AB, AAAA, ABAB, ABC (regular, not periodic); Direct only reports periodic rows%s", mb.s);

    /* the galaxy of the issue: no solar system blocks at round 0 any more */
    {
        symbols s;
        start_info si;
        gf_field F;
        mgfe_batch_desc d;
        mgfe_batch_result *res;
        uint32_t *irrs, *digits, at0 = 0, cnt = 0;
        poly_sampler ps;
        memset(&s, 0, sizeof s);
        enc_parse("E8 B5 FC C2", ENC_HEX, &s);
        irrs = (uint32_t *)xcalloc(64u * 41u, sizeof(uint32_t));
        digits = (uint32_t *)xcalloc(4u * 40u, sizeof(uint32_t));
        res = (mgfe_batch_result *)xcalloc(64, sizeof *res);
        poly_sampler_init(&ps, 3301, 40, 1);
        while (cnt < 64 && poly_sampler_next(&ps, irrs + (size_t)cnt * 41u)) cnt++;
        if (cnt && field_poly(&F, 3301, 40, irrs) == GFX_OK) {
            gf_limb *row = el_new(&F, 4);
            memset(&si, 0, sizeof si);
            enc_start_row(&F, &s, 4, MAP_AUTO, row, &si);
            for (uint32_t i = 0; i < 4; i++) gf_to_digits(&F, EL(&F, row, i), digits + i * 40);
            memset(&d, 0, sizeof d);
            d.abi_version = MGFE_GPU_ABI_VERSION;
            d.p = 3301;
            d.k = 40;
            d.n = 4;
            d.rule = RULE_INV;
            d.max_planets = 300;
            d.count = cnt;
            d.irrs = irrs;
            d.start_digits = digits;
            if (batch_run_cpu(&d, res, 0, NULL, NULL) == GFX_OK)
                for (uint32_t i = 0; i < cnt; i++) at0 += res[i].status == (uint32_t)CH_BLOCKED && res[i].rounds == 0;
            else at0 = cnt + 1;
            free(row);
        }
        gf_free(&F);
        t_check(T, cnt == 64 && at0 == 0, "regression: galaxy GF(3301^40) \"E8 B5 FC C2\" --enc hex --sample 64 --max 300: %u of %u solar systems blocked "
                "after 0 rounds (rev. 0.1: all 64)", at0, cnt);
        free(irrs);
        free(digits);
        free(res);
        enc_free(&s);
    }
}

static void t_numerology(tctx *T)
{
    numerology_values nv;
    msgbuf mb;
    mb_init(&mb);
    memset(&nv, 0, sizeof nv);
    numerology_of_text("HELLO", &nv);
    if (nv.simple != 52 || nv.root_simple != 7) mb_add(&mb, "simple %" PRIu64 " root %u", nv.simple, nv.root_simple);
    if (nv.pythagorean != 25 || nv.root_pyth != 7) mb_add(&mb, "pythagorean %" PRIu64 " root %u", nv.pythagorean, nv.root_pyth);
    if (nv.chaldean != 23 || nv.root_chald != 5) mb_add(&mb, "chaldean %" PRIu64 " root %u", nv.chaldean, nv.root_chald);
    if (nv.letters != 5) mb_add(&mb, "letters %u", nv.letters);
    if (nv.vowels_pyth != 11 || nv.consonants_pyth != 14) mb_add(&mb, "vowels %" PRIu64 " consonants %" PRIu64 " (want E+O = 5+6 = 11, H+L+L = 14)",
                                                                  nv.vowels_pyth, nv.consonants_pyth);
    numerology_of_text("hello", &nv);
    if (nv.simple != 52) mb_add(&mb, "lower case: simple %" PRIu64, nv.simple);
    if (numerology_digital_root(0) != 0 || numerology_digital_root(9) != 9 || numerology_digital_root(18) != 9 || numerology_digital_root(29) != 2 ||
        numerology_digital_root(52) != 7)
        mb_add(&mb, "numerology_digital_root");
    if (numerology_reduce(11) != 11 || numerology_reduce(22) != 22 || numerology_reduce(33) != 33 || numerology_reduce(52) != 7 ||
        numerology_reduce(0) != 0 || numerology_reduce(29) != 11 || numerology_reduce(38) != 11)
        mb_add(&mb, "numerology_reduce (11, 22, 33 kept; 29 -> 11; 52 -> 7): 29 -> %u", numerology_reduce(29));
    if (!numerology_is_master(22) || numerology_is_master(44) || numerology_is_master(7)) mb_add(&mb, "numerology_is_master");
    if (!numerology_keyword(7) || !numerology_keyword(7)[0] || !numerology_keyword(11)[0] || numerology_keyword(10)[0]) mb_add(&mb, "numerology_keyword");
    t_check(T, mb.bad == 0, "numerology_of_text(HELLO): simple 52 (root 7), pythagorean 25 (root 7), chaldean 23 (root 5); reduce keeps 11/22/33%s", mb.s);
}

/* expected letters of one element (SPEC 7.1) */
static int expect_letters(const gf_field *F, const gf_limb *a, letter_mode lm, char *buf, size_t sz)
{
    uint32_t m26 = gf_canon_mod(F, a, 26);
    if (lm == LET_MOD26) return snprintf(buf, sz, "%c", 'A' + (int)m26);
    if (lm == LET_MOD26_A1) return snprintf(buf, sz, "%c", gf_is_zero(F, a) ? '.' : 'A' + (int)((m26 + 25) % 26));
    return snprintf(buf, sz, "%s", rune_latin(gf_canon_mod(F, a, 29)));
}

/* expected stream values of one planet (SPEC 4.1-4.3): top row, determinant, or all 2x2 minors */
static void planet_values(const chain_t *C, xs_kind kind, uint32_t planet, gf_limb *out)
{
    const gf_field *F = C->F;
    const gf_limb *row = chain_row(C, planet);
    if (kind == XS_ROW) row_copy(F, C->n, out, row);
    else if (kind == XS_DET) extrap_det_of_row(F, C->n, row, out);
    else circ_minors2(F, C->n, row, out);
}

static void xs_verify(tgroup *g, const char *title, const chain_t *C, xs_kind kind, letter_mode lm, uint32_t first, uint32_t count)
{
    const gf_field *F = C->F;
    const uint32_t n = C->n, per = kind == XS_ROW ? n : kind == XS_DET ? 1 : mat_minor2_count(n);
    const uint32_t planets = count ? count : C->count - first;
    xstream S;
    gf_limb *vals = el_new(F, mat_minor2_count(n) + n);
    char lt[16];
    uint64_t pos = 0;
    int rc;
    memset(&S, 0, sizeof S);
    rc = xstream_build(&S, C, kind, lm, first, count, true, NULL);
    if (!tg_ok(g, rc == GFX_OK && S.text, "%s %s/%s: xstream_build -> %d", title, xs_name(kind), letter_mode_name(lm), rc)) goto out;
    tg_ok(g, S.per_planet == per && S.planets == planets && S.first_planet == first && S.length == (uint64_t)planets * per && S.kind == kind && S.lmode == lm,
          "%s %s: per_planet %u planets %u first %u length %" PRIu64 " (want %u, %u, %u, %" PRIu64 ")", title, xs_name(kind), S.per_planet, S.planets,
          S.first_planet, S.length, per, planets, first, (uint64_t)planets * per);
    if (first == 0 && count == 0) tg_ok(g, S.cyclic == (C->status == CH_LOOP), "%s %s: cyclic %d for status %s", title, xs_name(kind), S.cyclic, chain_status_name(C->status));
    if (S.length != (uint64_t)planets * per) goto out;
    tg_ok(g, S.text[S.text_len] == 0, "%s %s: text not NUL-terminated", title, xs_name(kind));
    if (lm != LET_RUNES29) tg_ok(g, S.text_len == S.length && S.text_src == NULL, "%s %s/%s: text_len %" PRIu64 " for %" PRIu64 " values", title,
                                 xs_name(kind), letter_mode_name(lm), S.text_len, S.length);
    else tg_ok(g, S.text_src != NULL, "%s %s: runes29 without text_src", title, xs_name(kind));
    for (uint32_t pi = 0; pi < planets; pi++) {
        const uint32_t planet = first + pi;
        planet_values(C, kind, planet, vals);
        for (uint32_t slot = 0; slot < per; slot++) {
            const uint64_t i = (uint64_t)pi * per + slot;
            const gf_limb *val = EL(F, vals, slot);
            uint32_t pl = 0, sl = 0;
            int nl;
            if (S.values && !tg_ok(g, gf_equal(F, EL(F, S.values, i), val), "%s %s: value %" PRIu64 " (planet %u slot %u) wrong", title, xs_name(kind),
                                   i, planet, slot))
                goto out;
            nl = expect_letters(F, val, lm, lt, sizeof lt);
            if (!tg_ok(g, nl > 0 && pos + (uint64_t)nl <= S.text_len && memcmp(S.text + pos, lt, (size_t)nl) == 0,
                       "%s %s/%s: letters of value %" PRIu64 " should be \"%s\"", title, xs_name(kind), letter_mode_name(lm), i, lt))
                goto out;
            for (int j = 0; j < nl; j++) {
                const uint64_t tp = pos + (uint64_t)j;
                if (S.text_src && !tg_ok(g, S.text_src[tp] == i, "%s: text_src[%" PRIu64 "] = %" PRIu64 " (want %" PRIu64 ")", title, tp, S.text_src[tp], i))
                    goto out;
                if (tp % 97 == 0 || i + 1 == S.length) {
                    xstream_locate(&S, tp, &pl, &sl);
                    if (!tg_ok(g, pl == planet && sl == slot, "%s %s/%s: xstream_locate(%" PRIu64 ") = (%u, %u), want (%u, %u)", title, xs_name(kind),
                               letter_mode_name(lm), tp, pl, sl, planet, slot))
                        goto out;
                }
            }
            pos += (uint64_t)nl;
        }
    }
    tg_ok(g, pos == S.text_len, "%s %s/%s: text length %" PRIu64 ", letters expected %" PRIu64, title, xs_name(kind), letter_mode_name(lm), S.text_len, pos);
out:
    xstream_free(&S);
    free(vals);
}

static void t_streams(tctx *T)
{
    tgroup g;
    static const uint64_t E8[4] = {0xE8, 0xB5, 0xFC, 0xC2}, S5[5] = {1, 6, 3, 9, 0};
    tg_begin(&g, T, "xstream ROW/DET/MICRO x mod26/a1/runes29: lengths, values, letters, text_src, xstream_locate round trips");
    for (int c = 0; c < 4; c++) {
        gf_field F;
        chain_t C;
        gf_limb *row;
        uint32_t n = c == 2 ? 5 : 4;
        int rc;
        char title[64];
        if (c == 0) rc = field_code(&F, 2, 8, 0x11B);
        else if (c == 1) rc = field_code(&F, 2, 8, 0x163);
        else if (c == 2) rc = field_code(&F, 3, 3, 34);
        else rc = field_sampled(&F, 3301, 40, 1);
        if (!tg_ok(&g, rc == GFX_OK, "gf_init case %d", c)) {
            gf_free(&F);
            continue;
        }
        row = el_new(&F, n);
        if (c < 2) row_from_u64(&F, 4, E8, row);
        else if (c == 2) row_from_u64(&F, 5, S5, row);
        else {
            symbols s;
            start_info si;
            memset(&s, 0, sizeof s);
            enc_parse("E8 B5 FC C2", ENC_HEX, &s);
            enc_start_row(&F, &s, 4, MAP_SPREAD, row, &si);
            enc_free(&s);
        }
        snprintf(title, sizeof title, "%s", c == 0 ? "AES E8B5FCC2" : c == 1 ? "0x163 E8B5FCC2" : c == 2 ? "GF(27) 5x5" : "GF(3301^40) spread");
        chain_init(&C);
        if (tg_ok(&g, chain_run(&C, &F, n, row, RULE_INV, c == 3 ? 5u : 100000u, false, NULL, NULL) == GFX_OK, "%s: chain_run", title)) {
            for (int k = 0; k < XS_COUNT; k++)
                for (int l = 0; l < LET_COUNT; l++) xs_verify(&g, title, &C, (xs_kind)k, (letter_mode)l, 0, 0);
            if (C.count >= 5) xs_verify(&g, title, &C, XS_MICRO, LET_MOD26, 2, 3);
            if (C.count >= 5) xs_verify(&g, title, &C, XS_ROW, LET_RUNES29, 1, 4);
        }
        chain_free(&C);
        free(row);
        gf_free(&F);
    }
    tg_end(&g);
    {   /* SPEC 4.3: n = 4 minor index = 6*rowpair + colpair with pairs (0,1),(0,2),(0,3),(1,2),(1,3),(2,3) */
        static const uint32_t PA[6][2] = {{0, 1}, {0, 2}, {0, 3}, {1, 2}, {1, 3}, {2, 3}};
        msgbuf mb;
        mb_init(&mb);
        if (mat_minor2_count(4) != 36 || mat_minor2_count(3) != 9 || mat_minor2_count(5) != 100 || mat_minor2_count(6) != 225) mb_add(&mb, "counts");
        for (uint32_t i = 0; i < 36; i++) {
            uint32_t r1, r2, c1, c2;
            mat_minor2_index(4, i, &r1, &r2, &c1, &c2);
            if (r1 != PA[i / 6][0] || r2 != PA[i / 6][1] || c1 != PA[i % 6][0] || c2 != PA[i % 6][1]) mb_add(&mb, "index %u -> (%u,%u;%u,%u)", i, r1, r2, c1, c2);
        }
        t_check(T, mb.bad == 0, "MICRO order (SPEC 4.3): 36 minors for n = 4, index = 6*rowpair + colpair, pairs (0,1),(0,2),(0,3),(1,2),(1,3),(2,3)%s", mb.s);
    }
    {   /* letters of canonical integers (SPEC 7.1) */
        gf_field F;
        msgbuf mb;
        char buf[16];
        mb_init(&mb);
        if (field_code(&F, 2, 8, 0x11B) == GFX_OK) {
            for (uint32_t v = 0; v < 256; v++) {
                gf_limb a = v;
                extrap_letters(&F, &a, LET_MOD26, buf, sizeof buf);
                if (buf[0] != 'A' + (int)(v % 26) || buf[1]) mb_add(&mb, "mod26(%u) = \"%s\"", v, buf);
                extrap_letters(&F, &a, LET_MOD26_A1, buf, sizeof buf);
                if (buf[0] != (v == 0 ? '.' : 'A' + (int)((v - 1) % 26))) mb_add(&mb, "mod26-a1(%u) = \"%s\"", v, buf);
                extrap_letters(&F, &a, LET_RUNES29, buf, sizeof buf);
                if (strcmp(buf, rune_latin(v % 29)) != 0) mb_add(&mb, "runes29(%u) = \"%s\"", v, buf);
                if (mb.bad > 3) break;
            }
        }
        gf_free(&F);
        if (field_sampled(&F, 3301, 40, 1) == GFX_OK) { /* big canonical integers: Horner over the base-p digits */
            uint64_t rng = 77;
            gf_limb *a = el_new(&F, 1);
            for (int i = 0; i < 200; i++) {
                uint32_t d[GF_MAX_K], h26 = 0, h29 = 0;
                el_rand(&F, &rng, a);
                gf_to_digits(&F, a, d);
                for (int t = 39; t >= 0; t--) {
                    h26 = (uint32_t)(((uint64_t)h26 * 3301 + d[t]) % 26);
                    h29 = (uint32_t)(((uint64_t)h29 * 3301 + d[t]) % 29);
                }
                extrap_letters(&F, a, LET_MOD26, buf, sizeof buf);
                if (gf_canon_mod(&F, a, 26) != h26 || gf_canon_mod(&F, a, 29) != h29 || buf[0] != 'A' + (int)h26) {
                    mb_add(&mb, "GF(3301^40) canonical mod 26/29");
                    break;
                }
            }
            free(a);
        }
        gf_free(&F);
        t_check(T, mb.bad == 0, "letters (SPEC 7.1): mod26 = 'A' + v mod 26, mod26-a1 (0 -> '.'), runes29; big canonical integers by Horner%s", mb.s);
    }
}

static void sec_encode(tctx *T)
{
    t_parse(T);
    t_start_rows(T);
    t_spread_structure(T);
    t_numerology(T);
    t_streams(T);
}

/* ================================================================================================
 * 5. Dictionary, Aho-Corasick, statistics
 * ================================================================================================ */

typedef struct {
    uint64_t pos;
    uint32_t id, len;
    int wraps;
} bhit;

static int bhit_cmp(const void *a, const void *b)
{
    const bhit *x = (const bhit *)a, *y = (const bhit *)b;
    if (x->pos != y->pos) return x->pos < y->pos ? -1 : 1;
    if (x->id != y->id) return x->id < y->id ? -1 : 1;
    return 0;
}

/* brute force reference for dict_search */
static size_t brute_search(const dict *D, const char *text, uint64_t L, bool cyclic, uint32_t min_len, uint8_t mask, bhit *out, size_t cap)
{
    size_t n = 0;
    uint32_t nw = dict_size(D, -1);
    for (uint64_t pos = 0; pos < L; pos++)
        for (uint32_t id = 0; id < nw; id++) {
            const char *w = dict_word(D, id);
            uint32_t len = dict_word_len(D, id), i;
            if (!w || len < min_len || !(dict_word_langs(D, id) & mask) || len > L) continue;
            if (!cyclic && pos + len > L) continue;
            for (i = 0; i < len; i++)
                if (text[(pos + i) % L] != w[i]) break;
            if (i == len && n < cap) {
                out[n].pos = pos;
                out[n].id = id;
                out[n].len = len;
                out[n].wraps = pos + len > L;
                n++;
            }
        }
    return n;
}

static bool hits_match(const dict *D, const dict_hits *h, bhit *ref, size_t nref, char *why, size_t wsz)
{
    bhit *got;
    bool ok = true;
    if (h->n != nref) {
        snprintf(why, wsz, "%zu hits, brute force %zu", h->n, nref);
        return false;
    }
    got = (bhit *)xcalloc(nref + 1, sizeof(bhit));
    for (size_t i = 0; i < nref; i++) {
        got[i].pos = h->v[i].pos;
        got[i].id = h->v[i].id;
        got[i].len = h->v[i].len;
        got[i].wraps = h->v[i].wraps;
        if (h->v[i].len != dict_word_len(D, h->v[i].id) || h->v[i].langs != dict_word_langs(D, h->v[i].id)) {
            snprintf(why, wsz, "hit %zu: len/langs fields inconsistent with the word", i);
            ok = false;
        }
    }
    qsort(got, nref, sizeof(bhit), bhit_cmp);
    qsort(ref, nref, sizeof(bhit), bhit_cmp);
    for (size_t i = 0; ok && i < nref; i++)
        if (got[i].pos != ref[i].pos || got[i].id != ref[i].id || got[i].wraps != ref[i].wraps) {
            snprintf(why, wsz, "hit %zu: %s at %" PRIu64 " (wraps %d), brute force %s at %" PRIu64 " (wraps %d)", i, dict_word(D, got[i].id), got[i].pos,
                     got[i].wraps, dict_word(D, ref[i].id), ref[i].pos, ref[i].wraps);
            ok = false;
        }
    free(got);
    return ok;
}

static void t_dict_ac(tctx *T)
{
    static const struct {
        const char *w;
        dict_lang lang;
    } W[] = {{"abab", LANG_EN}, {"BABA", LANG_EN}, {"baba", LANG_DE}, {"ABA", LANG_EN}, {"AB", LANG_EN}, {"Ab", LANG_DE},
             {"BAB", LANG_DE}, {"AAA", LANG_EN}, {"AAAA", LANG_DE}, {"BAAB", LANG_USER}, {"THE", LANG_EN}, {"HERE", LANG_DE},
             {"HER", LANG_EN}, {"ERE", LANG_EN}, {"THERE", LANG_EN}, {"TEE", LANG_DE}, {"a", LANG_EN}};
    static const uint8_t MASKS[4] = {LANGMASK_ALL, 1u << LANG_EN, 1u << LANG_DE, (1u << LANG_EN) | (1u << LANG_USER)};
    dict *D = dict_new();
    tgroup g;
    char *text;
    bhit *ref;
    const uint64_t L = 6000;
    uint64_t rng = 31337;
    char why[300];
    if (!t_check(T, D != NULL, "dict_new")) return;
    for (size_t i = 0; i < sizeof W / sizeof W[0]; i++) dict_add_word(D, W[i].w, W[i].lang);
    t_check(T, dict_build(D) == GFX_OK, "dict_build on a small list");
    {
        msgbuf mb;
        uint32_t id;
        mb_init(&mb);
        if (dict_size(D, -1) != 14) mb_add(&mb, "size %u (want 14 distinct words; \"a\" is too short)", dict_size(D, -1));
        if (dict_size(D, LANG_EN) != 9 || dict_size(D, LANG_DE) != 6 || dict_size(D, LANG_USER) != 1)
            mb_add(&mb, "per language EN %u DE %u USER %u (want 9, 6, 1)", dict_size(D, LANG_EN), dict_size(D, LANG_DE), dict_size(D, LANG_USER));
        id = dict_lookup(D, "BABA");
        if (id == UINT32_MAX || dict_word_langs(D, id) != ((1u << LANG_EN) | (1u << LANG_DE))) mb_add(&mb, "BABA must carry EN and DE bits");
        id = dict_lookup(D, "AB");
        if (id == UINT32_MAX || dict_word_langs(D, id) != ((1u << LANG_EN) | (1u << LANG_DE)) || dict_word_len(D, id) != 2) mb_add(&mb, "AB");
        if (dict_lookup(D, "A") != UINT32_MAX) mb_add(&mb, "one-letter word stored");
        if (dict_lookup(D, "ZZZ") != UINT32_MAX) mb_add(&mb, "lookup of a missing word");
        t_check(T, mb.bad == 0, "dictionary bookkeeping: ids shared across languages, sizes per language, lookups%s", mb.s);
    }
    /* explicit cyclic example: ERETH read cyclically contains THE, THERE, HER, HERE across the end */
    {
        dict_hits h;
        msgbuf mb;
        mb_init(&mb);
        memset(&h, 0, sizeof h);
        dict_search(D, "ERETH", 5, false, 2, LANGMASK_ALL, &h);
        if (h.n != 1 || dict_lookup(D, "ERE") != h.v[0].id || h.v[0].pos != 0 || h.v[0].wraps) mb_add(&mb, "linear: %zu hits", h.n);
        dict_hits_free(&h);
        memset(&h, 0, sizeof h);
        dict_search(D, "ERETH", 5, true, 2, LANGMASK_ALL, &h);
        if (h.n != 5) mb_add(&mb, "cyclic: %zu hits (want ERE@0, THE@3, THERE@3, HER@4, HERE@4)", h.n);
        else {
            int wr = 0;
            for (size_t i = 0; i < h.n; i++) wr += h.v[i].wraps;
            if (wr != 4) mb_add(&mb, "%d wrapping hits (want 4)", wr);
        }
        dict_hits_free(&h);
        t_check(T, mb.bad == 0, "cyclic search: \"ERETH\" -> ERE, and wrapping THE, THERE, HER, HERE%s", mb.s);
    }
    text = (char *)xcalloc((size_t)L + 1, 1);
    ref = (bhit *)xcalloc(200000, sizeof(bhit));
    tg_begin(&g, T, "Aho-Corasick dict_search = brute force (random text over A B E H R T and '.', overlaps, cyclic, min_len, language masks)");
    for (int rep = 0; rep < (T->quick ? 2 : 6); rep++) {
        static const char AL[] = "ABABABEHRT.";
        for (uint64_t i = 0; i < L; i++) text[i] = AL[gfx_rand_below(&rng, sizeof AL - 1)];
        if (rep == 1) text[0] = 'E', text[1] = 'R', text[2] = 'E', text[L - 2] = 'T', text[L - 1] = 'H'; /* force a wrap */
        for (int cyc = 0; cyc < 2; cyc++)
            for (uint32_t ml = 2; ml <= 4; ml++)
                for (int mi = 0; mi < 4; mi++) {
                    dict_hits h;
                    size_t nref;
                    memset(&h, 0, sizeof h);
                    if (!tg_ok(&g, dict_search(D, text, L, cyc != 0, ml, MASKS[mi], &h) == GFX_OK, "dict_search failed")) continue;
                    nref = brute_search(D, text, L, cyc != 0, ml, MASKS[mi], ref, 200000);
                    tg_ok(&g, hits_match(D, &h, ref, nref, why, sizeof why), "rep %d cyclic %d min %u mask %u: %s", rep, cyc, ml, MASKS[mi], why);
                    dict_hits_free(&h);
                }
    }
    tg_end(&g);
    free(text);
    free(ref);
    dict_free(D);
}

static void t_dict_norm(tctx *T)
{
    static const struct {
        const char *in, *out;
    } N[] = {{"Gr\xC3\xBC\xC3\x9F" "e", "GRUESSE"}, {"\xC3\x84rger", "AERGER"}, {"\xC3\x96l", "OEL"}, {"\xC3\xBC" "ber", "UEBER"},
             {"Stra\xC3\x9F" "e", "STRASSE"}, {"don't", "DONT"}, {"x1y", "XY"}, {"\xC3\x84\xC3\x96\xC3\x9C", "AEOEUE"}};
    dict *D = dict_new();
    msgbuf mb;
    mb_init(&mb);
    if (!D) {
        t_check(T, false, "dict_new");
        return;
    }
    for (size_t i = 0; i < sizeof N / sizeof N[0]; i++) dict_add_word(D, N[i].in, LANG_DE);
    dict_build(D);
    for (size_t i = 0; i < sizeof N / sizeof N[0]; i++) {
        uint32_t id = dict_lookup(D, N[i].out);
        if (id == UINT32_MAX || strcmp(dict_word(D, id), N[i].out) != 0) mb_add(&mb, "\"%s\" is not stored as %s", N[i].in, N[i].out);
    }
    {
        dict_hits h;
        memset(&h, 0, sizeof h);
        dict_search(D, "XXGRUESSEXX", 11, false, 4, LANGMASK_ALL, &h);
        if (h.n != 1 || h.v[0].pos != 2) mb_add(&mb, "search for GRUESSE: %zu hits", h.n);
        dict_hits_free(&h);
    }
    dict_free(D);
    t_check(T, mb.bad == 0, "normalisation (SPEC 7.3): Gr\xC3\xBC\xC3\x9F" "e -> GRUESSE, \xC3\x84rger -> AERGER, \xC3\x96l -> OEL, "
            "\xC3\xBC" "ber -> UEBER, don't -> DONT%s", mb.s);

    /* regression (SPEC 7.3 rev. 0.2): decomposed umlauts, more Latin letters, and words with letters of other scripts */
    {
        static const struct {
            const char *in, *out;
        } M[] = {{"Mu\xCC\x88ller", "MUELLER"},          /* u + U+0308 (NFD) */
                 {"A\xCC\x88rger", "AERGER"},            /* A + U+0308 */
                 {"Cafe\xCC\x81", "CAFE"},               /* e + U+0301: other marks are removed */
                 {"\xC8\x9B" "ar\xC4\x83", "TARA"},      /* Romanian t-comma (U+021B), a-breve */
                 {"Vi\xE1\xBB\x87t", "VIET"},            /* U+1EC7 (Latin Extended Additional) */
                 {"\xC7\x85" "emal", "DZEMAL"},          /* U+01C5 titlecase digraph */
                 {"\xEF\xAC\x81sh", "FISH"},             /* U+FB01 ligature fi */
                 {"\xEF\xBC\xA1\xEF\xBC\xA2\xEF\xBC\xA3", "ABC"},  /* fullwidth */
                 {"\xC7\x98" "ber", "UEBER"},            /* U+01D8 u with diaeresis and acute: like NFD u + U+0308 */
                 {"I\xEF\xBF\xBD" "nfo", "INFO"}};       /* U+FFFD (a symbol): removed */
        static const char *const SKIP[] = {"M\xCE\xB1th",          /* Greek alpha inside a Latin word */
                                           "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82"};   /* Cyrillic */
        dict *E = dict_new();
        mb_init(&mb);
        if (E) {
            for (size_t i = 0; i < sizeof M / sizeof M[0]; i++)
                if (dict_add_word(E, M[i].in, LANG_USER) < 0) mb_add(&mb, "add %s", M[i].out);
            for (size_t i = 0; i < sizeof SKIP / sizeof SKIP[0]; i++)
                if (dict_add_word(E, SKIP[i], LANG_USER) != 0) mb_add(&mb, "word %zu with a foreign letter was added", i);
            for (size_t i = 0; i < sizeof M / sizeof M[0]; i++)
                if (dict_lookup(E, M[i].out) == UINT32_MAX) mb_add(&mb, "%s missing", M[i].out);
            if (dict_lookup(E, "MTH") != UINT32_MAX) mb_add(&mb, "M(alpha)th stored as MTH");
            if (dict_size(E, -1) != sizeof M / sizeof M[0]) mb_add(&mb, "%u words (want %zu)", dict_size(E, -1), sizeof M / sizeof M[0]);
            dict_free(E);
        } else mb_add(&mb, "dict_new");
        t_check(T, mb.bad == 0, "normalisation of decomposed umlauts (MUELLER), Latin Extended-B / Additional, ligatures, fullwidth; a word with a Greek or "
                "Cyrillic letter is skipped, not shortened%s", mb.s);
    }
}

static double my_expected(const dict *D, const double *f, uint64_t L, bool cyclic, uint32_t min_len, uint8_t mask)
{
    double E = 0;
    for (uint32_t id = 0; id < dict_size(D, -1); id++) {
        const char *w = dict_word(D, id);
        uint32_t len = dict_word_len(D, id);
        double pr = 1, places;
        if (!w || len < min_len || !(dict_word_langs(D, id) & mask)) continue;
        for (uint32_t i = 0; i < len; i++) pr *= f[w[i] - 'A'];
        places = cyclic ? (double)L : (double)L - len + 1;
        if (places > 0) E += places * pr;
    }
    return E;
}

static void t_dict_stats(tctx *T)
{
    static const char EN[] =
        "Every morning the old fisherman walked down to the harbour before the sun was up. He checked the ropes, cleaned the "
        "deck and listened to the radio for news about the weather. When the wind was calm he sailed out past the lighthouse "
        "and stayed on the water until late in the afternoon. His daughter often joined him during the summer, and together "
        "they counted the birds that followed the boat, talked about the town and the people who lived there, and wondered "
        "how many more years the little harbour would still be busy. In the evening they sold the fish at the market, shared "
        "a simple dinner with their neighbours and went to bed early, because the next day would begin long before dawn.";
    static const char DE[] =
        "Am Morgen ging die alte Frau mit ihrem Hund durch den Wald zum kleinen See hinunter. Dort sass sie gern auf einer Bank "
        "am Ufer und schaute den Enten zu, die zwischen den Steinen nach Futter suchten. Manchmal kamen Kinder aus dem Dorf "
        "vorbei und erzaehlten ihr von der Schule, von ihren Freunden und von den Ferien, auf die sie sich schon lange freuten. "
        "Wenn es regnete, blieb sie zu Hause, las die Zeitung, trank einen heissen Tee und schrieb Briefe an ihre Enkel, die "
        "weit weg in der Stadt wohnten. Am Abend kochte sie eine einfache Suppe und hoerte Musik im Radio, bis es draussen dunkel wurde.";
    dict *D = dict_new();
    char *text, *en, *de;
    const uint64_t L = 200000;
    uint64_t rng = 2718, len_en = 0, len_de = 0;
    dict_hits h;
    dict_stats st;
    msgbuf mb;
    double sum = 0, E;
    if (!D) {
        t_check(T, false, "dict_new");
        return;
    }
    dict_add_word(D, "THE", LANG_EN);
    dict_add_word(D, "AND", LANG_EN);
    dict_add_word(D, "WATER", LANG_EN);
    dict_add_word(D, "UND", LANG_DE);
    dict_add_word(D, "DER", LANG_DE);
    dict_add_word(D, "ZEITUNG", LANG_DE);
    dict_add_word(D, "QI", LANG_USER);
    dict_build(D);
    text = (char *)xcalloc((size_t)L + 1, 1);
    for (uint64_t i = 0; i < L; i++) text[i] = (char)('A' + gfx_rand_below(&rng, 26));
    /* uniform random letters */
    mb_init(&mb);
    memset(&h, 0, sizeof h);
    memset(&st, 0, sizeof st);
    dict_search(D, text, L, false, 2, LANGMASK_ALL, &h);
    dict_stats_compute(D, text, L, false, 2, LANGMASK_ALL, &h, 4, 1, &st);
    if (fabs(st.ioc - 1.0 / 26.0) > 0.05 / 26.0) mb_add(&mb, "IoC %.5f (want 1/26 = %.5f within 5%%)", st.ioc, 1.0 / 26.0);
    if (st.letters != L || st.text_len != L) mb_add(&mb, "letters %" PRIu64 " text_len %" PRIu64, st.letters, st.text_len);
    for (int i = 0; i < 26; i++) sum += st.letter_freq[i];
    if (fabs(sum - 1.0) > 1e-9) mb_add(&mb, "letter frequencies sum to %.12f", sum);
    if (st.observed_total != (double)h.n) mb_add(&mb, "observed_total %.0f but %zu hits", st.observed_total, h.n);
    {
        double so = 0, se = 0;
        for (int i = 0; i <= DICT_MAXLEN_STATS; i++) {
            so += st.observed_by_len[i];
            se += st.expected_by_len[i];
        }
        if (so != st.observed_total || fabs(se - st.expected_total) > 1e-6 * (1 + se)) mb_add(&mb, "by-length sums %.3f / %.3f", so, se);
    }
    E = my_expected(D, st.letter_freq, L, false, 2, LANGMASK_ALL);
    if (fabs(E - st.expected_total) > 1e-6 * (1 + E)) mb_add(&mb, "expected_total %.6f, SPEC 7.4 formula %.6f", st.expected_total, E);
    if (st.poisson_p < 0 || st.poisson_p > 1) mb_add(&mb, "poisson_p %.3f", st.poisson_p);
    if (st.shuffles != 4 || st.shuffle_mean < 0 || st.shuffle_sd < 0) mb_add(&mb, "shuffles %u mean %.3f sd %.3f", st.shuffles, st.shuffle_mean, st.shuffle_sd);
    dict_hits_free(&h);
    memset(&h, 0, sizeof h);
    memset(&st, 0, sizeof st);
    dict_search(D, text, L, true, 2, (uint8_t)(1u << LANG_DE), &h);
    dict_stats_compute(D, text, L, true, 2, (uint8_t)(1u << LANG_DE), &h, 0, 1, &st);
    E = my_expected(D, st.letter_freq, L, true, 2, (uint8_t)(1u << LANG_DE));
    if (fabs(E - st.expected_total) > 1e-6 * (1 + E)) mb_add(&mb, "cyclic DE: expected_total %.6f, formula %.6f", st.expected_total, E);
    dict_hits_free(&h);
    {
        double f[26];
        for (int i = 0; i < 26; i++) f[i] = 1.0 / 26.0;
        if (fabs(dict_word_expected(f, "ABC", 3, 100, false) - 98.0 / 17576.0) > 1e-12) mb_add(&mb, "dict_word_expected linear");
        if (fabs(dict_word_expected(f, "ABC", 3, 100, true) - 100.0 / 17576.0) > 1e-12) mb_add(&mb, "dict_word_expected cyclic");
    }
    for (int l = 0; l < 2; l++) {
        const double *rf = dict_ref_freq(l ? LANG_DE : LANG_EN);
        double s2 = 0;
        int best = 0;
        for (int i = 0; i < 26; i++) {
            s2 += rf[i];
            if (rf[i] > rf[best]) best = i;
        }
        if (fabs(s2 - 1) > 2e-3 || best != 'E' - 'A') mb_add(&mb, "dict_ref_freq(%s): sum %.4f, most common %c", l ? "DE" : "EN", s2, 'A' + best);
    }
    t_check(T, mb.bad == 0, "statistics on 200,000 uniform letters: IoC ~ 1/26, expected hits = SPEC 7.4 formula (linear and cyclic), "
            "observed = hits, shuffle baseline%s", mb.s);
    /* English and German prose: Caesar shift 0, IoC well above random */
    en = (char *)xcalloc(sizeof EN, 1);
    de = (char *)xcalloc(sizeof DE, 1);
    for (size_t i = 0; EN[i]; i++)
        if ((EN[i] | 32) >= 'a' && (EN[i] | 32) <= 'z') en[len_en++] = (char)(EN[i] & ~32);
    for (size_t i = 0; DE[i]; i++)
        if ((DE[i] | 32) >= 'a' && (DE[i] | 32) <= 'z') de[len_de++] = (char)(DE[i] & ~32);
    mb_init(&mb);
    {
        dict_stats sr, se, sd;
        dict_hits h0;
        memset(&h0, 0, sizeof h0);
        memset(&sr, 0, sizeof sr);
        memset(&se, 0, sizeof se);
        memset(&sd, 0, sizeof sd);
        dict_stats_compute(D, text, L, false, 2, LANGMASK_ALL, &h0, 0, 1, &sr);
        dict_stats_compute(D, en, len_en, false, 2, LANGMASK_ALL, &h0, 0, 1, &se);
        dict_stats_compute(D, de, len_de, false, 2, LANGMASK_ALL, &h0, 0, 1, &sd);
        if (se.caesar_en != 0) mb_add(&mb, "English text: best Caesar shift %d", se.caesar_en);
        if (sd.caesar_de != 0) mb_add(&mb, "German text: best Caesar shift %d", sd.caesar_de);
        if (se.ioc < 0.055 || sd.ioc < 0.055) mb_add(&mb, "IoC English %.4f German %.4f (want > 0.055)", se.ioc, sd.ioc);
        if (!(se.chi2_en < sr.chi2_en) || !(sd.chi2_de < sr.chi2_de)) mb_add(&mb, "chi2 of prose not below random");
    }
    t_check(T, mb.bad == 0, "statistics on English and German prose: best Caesar shift 0, IoC > 0.055, chi2 below random text%s", mb.s);
    free(en);
    free(de);
    free(text);
    dict_free(D);
}

static bool file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static void t_dict_default(tctx *T)
{
    char en[1200], de[1200];
    static const char SENT[] = "THEREWASWATERINTHEHOUSEWHICHTHEYHAVEFROMTHEFIELD";
    static const struct {
        const char *w;
        uint64_t pos;
    } EXP[] = {{"THERE", 0}, {"WATER", 8}, {"HOUSE", 18}, {"WHICH", 23}, {"THEY", 28}, {"HAVE", 32}, {"FROM", 36}, {"FIELD", 43}};
    dict *D;
    dict_hits h;
    msgbuf mb;
    int rc, present = 0;
    snprintf(en, sizeof en, "%s%swords_en.txt", T->data_dir, "/");
    snprintf(de, sizeof de, "%s%swords_de.txt", T->data_dir, "/");
    if (!file_exists(en)) {
        t_skip(T, "default word lists: %s not found (use --data DIR)", en);
        return;
    }
    D = dict_new();
    if (!D) return;
    mb_init(&mb);
    if (file_exists(de)) {
        rc = dict_load_default(D, T->data_dir);
        if (rc <= 0) mb_add(&mb, "dict_load_default -> %d", rc);
    } else {
        t_info(T, "%s not found: loading the English list alone with dict_load_file", de);
        rc = dict_load_file(D, en, LANG_EN);
        if (rc <= 0) mb_add(&mb, "dict_load_file -> %d", rc);
    }
    if (dict_build(D) != GFX_OK) mb_add(&mb, "dict_build");
    if (dict_size(D, LANG_EN) == 0) mb_add(&mb, "no English words");
    memset(&h, 0, sizeof h);
    dict_search(D, SENT, sizeof SENT - 1, false, 4, LANGMASK_ALL, &h);
    for (size_t i = 0; i < sizeof EXP / sizeof EXP[0]; i++) {
        uint32_t id = dict_lookup(D, EXP[i].w);
        bool found = false;
        if (id == UINT32_MAX) continue;
        present++;
        for (size_t j = 0; j < h.n; j++)
            if (h.v[j].id == id && h.v[j].pos == EXP[i].pos) found = true;
        if (!found) mb_add(&mb, "%s at %" PRIu64 " not reported", EXP[i].w, EXP[i].pos);
    }
    if (present < 6) mb_add(&mb, "only %d of 8 very common words are in the list", present);
    dict_hits_free(&h);
    t_check(T, mb.bad == 0, "default lists from %s (%u English, %u German words): \"%s\" yields THERE, WATER, HOUSE, WHICH, THEY, HAVE, FROM, FIELD%s",
            T->data_dir, dict_size(D, LANG_EN), dict_size(D, LANG_DE), SENT, mb.s);
    dict_free(D);
}

/* one chain with its three streams, searched with the default lists, statistics by insight_stream_stats */
typedef struct {
    gf_field F;
    chain_t C;
    xstream X[XS_COUNT];
    dict_hits H[XS_COUNT];
    dict_stats S[XS_COUNT];
    bool ok;
} sstream_case;

static bool sstream_run(sstream_case *c, const dict *D, uint32_t p, uint32_t k, uint64_t code, uint32_t n, const uint64_t *start, letter_mode lm,
                        uint32_t shuffles)
{
    gf_limb *row;
    memset(c, 0, sizeof *c);
    if (field_code(&c->F, p, k, code) != GFX_OK) return false;
    row = el_new(&c->F, n);
    row_from_u64(&c->F, n, start, row);
    chain_init(&c->C);
    c->ok = chain_run(&c->C, &c->F, n, row, RULE_INV, BIG_PLANETS, true, NULL, NULL) == GFX_OK;
    free(row);
    for (int s = 0; c->ok && s < XS_COUNT; s++) {
        c->ok = xstream_build(&c->X[s], &c->C, (xs_kind)s, lm, 0, 0, false, NULL) == GFX_OK &&
                dict_search(D, c->X[s].text, c->X[s].text_len, c->X[s].cyclic, 4, LANGMASK_ALL, &c->H[s]) == GFX_OK;
        if (c->ok) insight_stream_stats(&c->X[s], D, 4, LANGMASK_ALL, &c->H[s], shuffles, 1 + (uint64_t)s, &c->S[s]);
    }
    return c->ok;
}

static void sstream_free(sstream_case *c)
{
    for (int s = 0; s < XS_COUNT; s++) {
        xstream_free(&c->X[s]);
        dict_hits_free(&c->H[s]);
    }
    chain_free(&c->C);
    gf_free(&c->F);
}

/* the stats insight of stream s contains `want` (and the text is returned in buf) */
static bool stats_insight_has(const sstream_case *c, const dict *D, const char *stream_name, const char *want, char *buf, size_t sz)
{
    insights I;
    bool found = false;
    memset(&I, 0, sizeof I);
    insight_solar(&c->C, NULL, c->X, D, c->H, c->S, &I);
    buf[0] = 0;
    for (size_t i = 0; i < I.n; i++)
        if (I.v[i].kind == INSK_STATS && strncmp(I.v[i].text, stream_name, strlen(stream_name)) == 0) {
            snprintf(buf, sz, "%s", I.v[i].text);
            found = strstr(I.v[i].text, want) != NULL;
            break;
        }
    insights_free(&I);
    return found;
}

/* SPEC 7.4 rev. 0.2: structure-aware baselines (MICRO classes, runes, periods), the IoC baseline, the notable rule,
 * small-count verdicts and letter-only windows. Uses the default word lists. */
static void t_stream_stats(tctx *T)
{
    static const uint64_t E8[4] = {0xE8, 0xB5, 0xFC, 0xC2}, S5[5] = {1, 6, 3, 9, 0};
    char path[1200], buf[400];
    dict *D;
    msgbuf mb;
    snprintf(path, sizeof path, "%s/words_en.txt", T->data_dir);
    if (!file_exists(path)) {
        t_skip(T, "stream statistics: %s not found (use --data DIR)", path);
        return;
    }
    D = dict_new();
    if (!D) return;
    dict_load_default(D, T->data_dir);
    dict_build(D);

    /* MICRO under 0x11D (loop 100,470; rev. 0.1 verdict: "z = -12.3, fewer hits than chance") */
    mb_init(&mb);
    {
        sstream_case c;
        if (sstream_run(&c, D, 2, 8, 0x11D, 4, E8, LET_MOD26, 20)) {
            const dict_stats *M = &c.S[XS_MICRO];
            dict_stats plain;
            if (M->null_kind != DICT_NULL_MINOR_CLASSES) mb_add(&mb, "MICRO null kind %u", M->null_kind);
            if (!(fabs(M->z_shuffle) < 3.0)) mb_add(&mb, "MICRO z %.2f against the class shuffle", M->z_shuffle);
            if (!(M->expected_total > M->shuffle_mean * 1.04)) mb_add(&mb, "i.i.d. E %.0f not above the class baseline %.0f", M->expected_total, M->shuffle_mean);
            memset(&plain, 0, sizeof plain);
            dict_stats_compute(D, c.X[XS_MICRO].text, c.X[XS_MICRO].text_len, true, 4, LANGMASK_ALL, &c.H[XS_MICRO], 20, 3, &plain);
            if (!(plain.z_shuffle < -6.0)) mb_add(&mb, "the letter shuffle no longer shows the bias (z %.2f)", plain.z_shuffle);
            if (stats_insight_has(&c, D, "Micro stream", "fewer hits than chance", buf, sizeof buf)) mb_add(&mb, "verdict: %s", buf);
            if (!stats_insight_has(&c, D, "Micro caveat", "8 distinct values per planet", buf, sizeof buf)) mb_add(&mb, "class caveat: %s", buf);
            if (c.S[XS_DET].period_reps != 2) mb_add(&mb, "DET period reps %u (want 2: blocks of 197, mu = 0x2B)", c.S[XS_DET].period_reps);
            t_info(T, "0x11D MICRO: %.0f hits, i.i.d. E %.0f, class shuffle %.1f +- %.1f (z %+.2f), letter shuffle z %+.2f", M->observed_total,
                   M->expected_total, M->shuffle_mean, M->shuffle_sd, M->z_shuffle, plain.z_shuffle);
        } else mb_add(&mb, "chain / streams");
        sstream_free(&c);
    }
    t_check(T, mb.bad == 0, "MICRO statistics keep the equal minors (SPEC 4.3, 7.4): E8 B5 FC C2 under 0x11D is consistent with chance against the "
            "class-preserving shuffle (the letter shuffle gives z < -6)%s", mb.s);

    /* runes29 under AES (rev. 0.1: ROW z = -3.25, MICRO z = -8.61, "fewer hits than chance") */
    mb_init(&mb);
    {
        sstream_case c;
        if (sstream_run(&c, D, 2, 8, 0x11B, 4, E8, LET_RUNES29, 20)) {
            if (c.S[XS_ROW].null_kind != DICT_NULL_RUNES || c.S[XS_MICRO].null_kind != DICT_NULL_MINOR_CLASSES)
                mb_add(&mb, "null kinds %u %u", c.S[XS_ROW].null_kind, c.S[XS_MICRO].null_kind);
            for (int s = 0; s < XS_COUNT; s++)
                if (!(fabs(c.S[s].z_shuffle) < 3.0)) mb_add(&mb, "%s z %.2f", xs_name((xs_kind)s), c.S[s].z_shuffle);
            if (stats_insight_has(&c, D, "Row stream", "fewer hits than chance", buf, sizeof buf)) mb_add(&mb, "verdict: %s", buf);
            if (!stats_insight_has(&c, D, "Row stream", "language values do not apply", buf, sizeof buf)) mb_add(&mb, "IoC wording: %s", buf);
        } else mb_add(&mb, "chain / streams");
        sstream_free(&c);
    }
    t_check(T, mb.bad == 0, "runes29 statistics keep the digraphs: AES E8 B5 FC C2 ROW / DET / MICRO consistent with the rune / class shuffles%s", mb.s);

    /* exact periodicity (GF(27) {1,6,3,9,0}: round 38 = 2 rot^2(start), lambda^2 = 1) */
    mb_init(&mb);
    {
        sstream_case c;
        if (sstream_run(&c, D, 3, 3, 34, 5, S5, LET_MOD26, 8)) {
            if (c.S[XS_MICRO].period_reps != 2 || c.S[XS_DET].period_reps != 5 || c.S[XS_ROW].period_reps != 1)
                mb_add(&mb, "period reps ROW %u DET %u MICRO %u (want 1, 5, 2)", c.S[XS_ROW].period_reps, c.S[XS_DET].period_reps, c.S[XS_MICRO].period_reps);
            if (!stats_insight_has(&c, D, "Micro stream", "per period", buf, sizeof buf)) mb_add(&mb, "verdict not per period: %s", buf);
        } else mb_add(&mb, "chain / streams");
        sstream_free(&c);
    }
    t_check(T, mb.bad == 0, "periodic streams (GF(27) 5x5 loop 380: MICRO repeats every 190 planets, DET every 76) are judged per period%s", mb.s);

    /* IoC baselines, notable rule, letter windows, small-count verdicts */
    mb_init(&mb);
    {
        static const struct { uint32_t p, k; uint64_t code; letter_mode lm; double want, tol; } B[] = {
            {13, 1, 0, LET_MOD26, 1.0 / 13.0, 1e-12}, {2, 4, 19, LET_MOD26, 1.0 / 16.0, 1e-12},
            {2, 8, 0x11B, LET_MOD26, (22.0 * 100.0 + 4.0 * 81.0) / 65536.0, 1e-12}, {2, 8, 0x11B, LET_RUNES29, 0.0634, 0.002}};
        for (size_t i = 0; i < sizeof B / sizeof B[0]; i++) {
            gf_field F;
            xstream X;
            int rc = B[i].k == 1 ? field_first(&F, B[i].p, 1) : field_code(&F, B[i].p, B[i].k, B[i].code);
            memset(&X, 0, sizeof X);
            X.F = &F;
            X.kind = XS_ROW;
            X.lmode = B[i].lm;
            if (rc == GFX_OK) {
                const double r = insight_random_ioc(&X);
                if (fabs(r - B[i].want) > B[i].tol) mb_add(&mb, "IoC baseline GF(%u^%u) %s: %.5f (want %.5f)", B[i].p, B[i].k, letter_mode_name(B[i].lm), r, B[i].want);
            } else mb_add(&mb, "gf_init");
            gf_free(&F);
        }
        {
            dict_stats st;
            double W[8];
            memset(&st, 0, sizeof st);
            st.expected_by_len[5] = 1.28;
            st.expected_by_len[7] = 0.002;
            if (insight_word_notable(&st, 5) || !insight_word_notable(&st, 7)) mb_add(&mb, "notable rule (class total 1.28 -> not notable, 0.002 -> notable)");
            dict_letter_windows("AB.CDEF.G", 9, false, 7, W);
            if (W[1] != 7 || W[2] != 4 || W[3] != 2 || W[4] != 1 || W[5] != 0) mb_add(&mb, "letter windows %g %g %g %g %g", W[1], W[2], W[3], W[4], W[5]);
            dict_letter_windows("AB.CDEF.G", 9, true, 7, W);   /* cyclic: G and AB join to a run of 3 */
            if (W[2] != 5 || W[3] != 3) mb_add(&mb, "cyclic letter windows %g %g", W[2], W[3]);
            if (fabs(dict_poisson_tail(0.14, 1) - (1.0 - exp(-0.14))) > 1e-12) mb_add(&mb, "dict_poisson_tail(0.14, 1)");
        }
        {   /* verdicts from crafted statistics on a real chain (AES loop 1380): 1 hit vs 0.14 expected with z = +4.2 is not
             * "more hits than chance" (Poisson p = 0.13); 40 vs 10 is */
            sstream_case c;
            if (sstream_run(&c, D, 2, 8, 0x11B, 4, E8, LET_MOD26, 0)) {
                dict_stats st[XS_COUNT];
                insights I;
                const char *row = NULL;
                for (int pass = 0; pass < 2; pass++) {
                    memset(st, 0, sizeof st);
                    st[XS_ROW].text_len = 5520;
                    st[XS_ROW].letters = 5520;
                    st[XS_ROW].ioc = 0.0385;
                    st[XS_ROW].period_reps = 1;
                    st[XS_ROW].shuffles = 20;
                    st[XS_ROW].observed_total = pass ? 40 : 1;
                    st[XS_ROW].expected_total = pass ? 10 : 0.14;
                    st[XS_ROW].shuffle_mean = pass ? 10 : 0.05;
                    st[XS_ROW].shuffle_sd = pass ? 3 : 0.22;
                    st[XS_ROW].z_shuffle = pass ? 10 : 4.2;
                    st[XS_ROW].poisson_p = dict_poisson_tail(st[XS_ROW].expected_total, (uint64_t)st[XS_ROW].observed_total);
                    memset(&I, 0, sizeof I);
                    insight_solar(&c.C, NULL, c.X, D, c.H, st, &I);
                    row = NULL;
                    for (size_t i = 0; i < I.n; i++)
                        if (I.v[i].kind == INSK_STATS && strncmp(I.v[i].text, "Row stream", 10) == 0) row = I.v[i].text;
                    if (!row) mb_add(&mb, "no Row stream insight");
                    else if (pass == 0 && !strstr(row, "consistent with chance")) mb_add(&mb, "1 hit vs 0.14: %s", row);
                    else if (pass == 1 && !strstr(row, "more hits than chance")) mb_add(&mb, "40 hits vs 10: %s", row);
                    insights_free(&I);
                }
            } else mb_add(&mb, "chain");
            sstream_free(&c);
        }
    }
    t_check(T, mb.bad == 0, "IoC baselines (GF(13): 1/13, GF(16): 1/16, runes ~0.063), notable = class total < 0.01, letter-only windows, small counts "
            "judged by the Poisson tail (1 hit vs 0.14 with z = +4.2 is chance)%s", mb.s);
    dict_free(D);
}

/* runes29 (polish-c, SPEC 7.4): a word must start and end on rune boundaries. xstream_window_aligned on F B OE D EA N,
 * insight_stream_windows against a brute force (cyclic and not, random rune texts across 64-bit words), the hit filter,
 * and the AES E8 B5 FC C2 MICRO stream: no hit of the app pipeline cuts a rune and the statistics count only those. */
static void t_rune_aligned(tctx *T)
{
    msgbuf mb;
    mb_init(&mb);
    {
        static const char txt[] = "FBOEDEAN";
        uint64_t src[8] = {0, 1, 2, 2, 3, 4, 4, 5};
        xstream X;
        dict_hit hv[3];
        dict_hits h;
        memset(&X, 0, sizeof X);
        X.lmode = LET_RUNES29;
        X.text = (char *)txt;
        X.text_len = 8;
        X.text_src = src;
        X.length = 6;
        if (xstream_window_aligned(&X, 2, 4)) mb_add(&mb, "OEDE (ends inside EA) accepted");
        if (!xstream_window_aligned(&X, 2, 5)) mb_add(&mb, "OEDEA rejected");
        if (xstream_window_aligned(&X, 3, 2)) mb_add(&mb, "ED (starts inside OE) accepted");
        if (!xstream_window_aligned(&X, 0, 8)) mb_add(&mb, "the whole text rejected");
        if (xstream_window_aligned(&X, 7, 2)) mb_add(&mb, "a non-cyclic wrap accepted");
        X.cyclic = true;
        if (!xstream_window_aligned(&X, 7, 3)) mb_add(&mb, "N F B (cyclic wrap) rejected");
        if (xstream_window_aligned(&X, 6, 3)) mb_add(&mb, "A N F (starts inside EA) accepted");
        X.cyclic = false;
        memset(hv, 0, sizeof hv);
        hv[0].pos = 2; hv[0].len = 4;
        hv[1].pos = 2; hv[1].len = 5;
        hv[2].pos = 0; hv[2].len = 2;
        h.v = hv; h.n = 3; h.cap = 3;
        if (insight_keep_rune_aligned(&X, &h) != 1 || h.n != 2 || hv[0].len != 5 || hv[1].pos != 0)
            mb_add(&mb, "keep_rune_aligned: %zu hits left", h.n);
    }
    {
        /* random rune texts: windows by popcount = brute force over every start, for lengths around 64-bit words */
        static const uint64_t lens[4] = {37, 64, 129, 1000};
        uint64_t rng = 0x52554E4553ull;
        for (int li = 0; li < 4; li++)
            for (int cyc = 0; cyc < 2; cyc++) {
                const uint64_t nr = lens[li];
                char *t = (char *)malloc((size_t)nr * 3u + 1u);
                uint64_t *sr = (uint64_t *)malloc(sizeof(uint64_t) * ((size_t)nr * 3u + 1u)), L = 0;
                double W[41], B[41];
                xstream X;
                if (!t || !sr) { free(t); free(sr); mb_add(&mb, "out of memory"); continue; }
                for (uint64_t r = 0; r < nr; r++) {
                    const char *lt = rune_latin((uint32_t)(gfx_splitmix64(&rng) % 29u));
                    for (; *lt; lt++) { t[L] = *lt; sr[L++] = r; }
                }
                t[L] = '\0';
                memset(&X, 0, sizeof X);
                X.lmode = LET_RUNES29;
                X.text = t;
                X.text_len = L;
                X.text_src = sr;
                X.length = nr;
                X.cyclic = cyc != 0;
                insight_stream_windows(&X, 40, W);
                for (uint32_t m = 1; m <= 40; m++) {
                    B[m] = 0.0;
                    for (uint64_t p = 0; p < L; p++) B[m] += xstream_window_aligned(&X, p, m) ? 1.0 : 0.0;
                    if (W[m] != B[m]) { mb_add(&mb, "%llu runes%s: W[%u] = %.0f, brute force %.0f", (unsigned long long)nr, cyc ? " cyclic" : "", m, W[m], B[m]); break; }
                }
                free(t);
                free(sr);
            }
    }
    {
        char path[1200];
        snprintf(path, sizeof path, "%s/words_en.txt", T->data_dir);
        if (file_exists(path)) {
            dict *D = dict_new();
            sstream_case c;
            if (D) {
                dict_load_default(D, T->data_dir);
                dict_build(D);
                static const uint64_t E8[4] = {0xE8, 0xB5, 0xFC, 0xC2};
                if (sstream_run(&c, D, 2, 8, 0x11B, 4, E8, LET_RUNES29, 4)) {
                    const xstream *X = &c.X[XS_MICRO];
                    dict_hits *H = &c.H[XS_MICRO];
                    const size_t before = H->n;
                    size_t oede = 0;
                    const dict_stats *S = &c.S[XS_MICRO];
                    const uint32_t id = dict_lookup(D, "OEDE");
                    for (size_t i = 0; i < H->n; i++) if (H->v[i].id == id && H->v[i].pos == 2) oede++;
                    if (id != UINT32_MAX && !oede) mb_add(&mb, "OEDE at P0 not found before the filter");
                    if (insight_keep_rune_aligned(X, H) == 0) mb_add(&mb, "no MICRO hit cut a rune (expected some)");
                    for (size_t i = 0; i < H->n; i++)
                        if (!xstream_window_aligned(X, H->v[i].pos, H->v[i].len)) { mb_add(&mb, "a kept hit cuts a rune"); break; }
                    if (S->observed_total != (double)H->n) mb_add(&mb, "observed %.0f != %zu aligned hits (of %zu)", S->observed_total, H->n, before);
                    t_info(T, "AES runes MICRO: %zu hits, %zu on rune boundaries; E %.1f, rune shuffle %.1f +- %.1f", before, H->n,
                           S->expected_total, S->shuffle_mean, S->shuffle_sd);
                } else mb_add(&mb, "chain / streams");
                sstream_free(&c);
                dict_free(D);
            }
        }
    }
    t_check(T, mb.bad == 0, "runes29 words start and end on rune boundaries (OE D EA never reads OEDE): window test, aligned "
            "window counts = brute force, hit filter, AES MICRO statistics count only aligned hits%s", mb.s);
}

static void sec_dict(tctx *T)
{
    t_dict_ac(T);
    t_dict_norm(T);
    t_dict_stats(T);
    t_dict_default(T);
    t_stream_stats(T);
    t_rune_aligned(T);
}

/* ================================================================================================
 * 6. Batch: summaries, CPU threads, GPU
 * ================================================================================================ */

static bool result_matches_chain(const mgfe_batch_result *r, const chain_t *C, char *why, size_t wsz)
{
    uint64_t h = batch_hash_row(C->F, C->n, chain_row(C, C->count - 1));
    if (r->status != (uint32_t)C->status || r->rounds != C->rounds || r->loop_len != C->loop_len || r->zero_events != C->zero_events || r->final_hash != h) {
        snprintf(why, wsz, "batch %s r%u L%u z%u h%016" PRIX64 " vs chain_run %s r%u L%u z%u h%016" PRIX64,
                 chain_status_name((chain_status)r->status), r->rounds, r->loop_len, r->zero_events, r->final_hash, chain_status_name(C->status),
                 C->rounds, C->loop_len, C->zero_events, h);
        return false;
    }
    return true;
}

static bool results_equal(const mgfe_batch_result *a, const mgfe_batch_result *b)
{
    return a->status == b->status && a->rounds == b->rounds && a->loop_len == b->loop_len && a->zero_events == b->zero_events &&
           a->final_hash == b->final_hash;
}

static void t_batch_hash(tctx *T)
{
    tgroup g;
    uint64_t rng = 555;
    static const uint32_t PK[4][2] = {{2, 8}, {3, 3}, {3301, 40}, {65537, 1}};
    tg_begin(&g, T, "batch_hash_row = the gpu_abi.h definition (digits element-major)");
    for (int i = 0; i < 4; i++) {
        gf_field F;
        gf_limb *row;
        if ((PK[i][1] == 40 ? field_sampled(&F, PK[i][0], PK[i][1], 1) : field_first(&F, PK[i][0], PK[i][1])) != GFX_OK) {
            tg_ok(&g, false, "gf_init");
            gf_free(&F);
            continue;
        }
        row = el_new(&F, 6);
        for (int it = 0; it < 20; it++) {
            for (int j = 0; j < 6; j++) el_rand(&F, &rng, EL(&F, row, j));
            tg_ok(&g, batch_hash_row(&F, 6, row) == my_hash_row(&F, 6, row), "GF(%u^%u)", PK[i][0], PK[i][1]);
        }
        free(row);
        gf_free(&F);
    }
    tg_end(&g);
}

static void t_batch_summary(tctx *T, mgfe_batch_result *aes_ref /* 30 entries out */)
{
    tgroup g;
    uint64_t rng = 8086;
    char why[400];
    static const uint64_t E8[4] = {0xE8, 0xB5, 0xFC, 0xC2};
    uint32_t nr = T->quick ? 40u : 200u, maxp = T->quick ? 3000u : 20000u;
    tg_begin(&g, T, "batch_chain_summary = chain_run (status, rounds, loop_len, zero_events, hash of the last planet): E8 B5 FC C2 x 30 IRRs");
    for (int i = 0; i < 30; i++) {
        gf_field F;
        chain_t C;
        gf_limb row[4];
        mgfe_batch_result r;
        memset(&aes_ref[i], 0, sizeof aes_ref[i]);
        if (field_code(&F, 2, 8, IRR8[i]) != GFX_OK) continue;
        row_from_u64(&F, 4, E8, row);
        chain_init(&C);
        memset(&r, 0, sizeof r);
        if (chain_run(&C, &F, 4, row, RULE_INV, BIG_PLANETS, false, NULL, NULL) == GFX_OK &&
            tg_ok(&g, batch_chain_summary(&F, 4, row, RULE_INV, BIG_PLANETS, &r, NULL) == GFX_OK, "0x%03X: batch_chain_summary failed", IRR8[i])) {
            tg_ok(&g, result_matches_chain(&r, &C, why, sizeof why), "0x%03X: %s", IRR8[i], why);
            aes_ref[i] = r;
        }
        chain_free(&C);
        gf_free(&F);
    }
    tg_end(&g);

    tg_begin(&g, T, "batch_chain_summary = chain_run on %u random 4x4/5x5/6x6 starts in GF(256), GF(27), GF(3^5), GF(2^10), all rules, cap %u", nr, maxp);
    for (uint32_t i = 0; i < nr; i++) {
        gf_field F;
        chain_t C;
        gf_limb *row;
        mgfe_batch_result r;
        uint32_t n = 4 + (i / 4) % 3;
        chain_rule rule = (i % 8 < 5) ? RULE_INV : (chain_rule)(i % 8 - 4);
        int rc;
        switch (i % 4) {
        case 0: rc = field_code(&F, 2, 8, 0x11B); break;
        case 1: rc = field_code(&F, 3, 3, 34); break;
        case 2: rc = field_first(&F, 3, 5); break;
        default: rc = field_first(&F, 2, 10); break;
        }
        if (rc != GFX_OK) {
            tg_ok(&g, false, "gf_init");
            gf_free(&F);
            continue;
        }
        row = el_new(&F, n);
        for (uint32_t j = 0; j < n; j++) el_rand(&F, &rng, EL(&F, row, j));
        chain_init(&C);
        memset(&r, 0, sizeof r);
        if (chain_run(&C, &F, n, row, rule, maxp, false, NULL, NULL) == GFX_OK && C.count > 0) {
            if (tg_ok(&g, batch_chain_summary(&F, n, row, rule, maxp, &r, NULL) == GFX_OK, "#%u batch_chain_summary failed", i))
                tg_ok(&g, result_matches_chain(&r, &C, why, sizeof why), "#%u GF(%u^%u) n=%u %s: %s", i, F.p, F.k, n, chain_rule_name(rule), why);
        } else tg_ok(&g, false, "#%u chain_run failed", i);
        chain_free(&C);
        free(row);
        gf_free(&F);
    }
    tg_end(&g);
}

/* descriptor builder: count IRRs (from the iterator or the sampler) and the start digits from a row */
typedef struct {
    mgfe_batch_desc d;
    uint32_t *irrs, *digits;
} desc_buf;

static bool make_desc(desc_buf *b, uint32_t p, uint32_t k, uint32_t n, chain_rule rule, uint32_t maxp, uint32_t count, bool sampled,
                      const uint64_t *start_vals, const char *start_text_hex)
{
    poly_iter it;
    poly_sampler sp;
    gf_field F;
    gf_limb *row;
    uint32_t got = 0;
    memset(b, 0, sizeof *b);
    b->irrs = (uint32_t *)xcalloc((size_t)count * (k + 1), sizeof(uint32_t));
    b->digits = (uint32_t *)xcalloc((size_t)n * k, sizeof(uint32_t));
    if (sampled) poly_sampler_init(&sp, p, k, 1);
    else poly_iter_init(&it, p, k);
    while (got < count && (sampled ? poly_sampler_next(&sp, b->irrs + (size_t)got * (k + 1)) : poly_iter_next(&it, b->irrs + (size_t)got * (k + 1)))) got++;
    if (got == 0) return false;
    if (field_poly(&F, p, k, b->irrs) != GFX_OK) {
        gf_free(&F);
        return false;
    }
    row = el_new(&F, n);
    if (start_vals) row_from_u64(&F, n, start_vals, row);
    else {
        symbols s;
        start_info si;
        memset(&s, 0, sizeof s);
        enc_parse(start_text_hex, ENC_HEX, &s);
        enc_start_row(&F, &s, n, MAP_AUTO, row, &si);
        enc_free(&s);
    }
    for (uint32_t i = 0; i < n; i++) gf_to_digits(&F, EL(&F, row, i), b->digits + (size_t)i * k);
    free(row);
    gf_free(&F);
    b->d.abi_version = MGFE_GPU_ABI_VERSION;
    b->d.p = p;
    b->d.k = k;
    b->d.n = n;
    b->d.rule = (uint32_t)rule;
    b->d.max_planets = maxp;
    b->d.count = got;
    b->d.irrs = b->irrs;
    b->d.start_digits = b->digits;
    return true;
}

static void free_desc(desc_buf *b)
{
    free(b->irrs);
    free(b->digits);
}

static void t_batch_cpu(tctx *T, const mgfe_batch_result *aes_ref)
{
    static const uint64_t E8[4] = {0xE8, 0xB5, 0xFC, 0xC2}, S5[5] = {1, 6, 3, 9, 0};
    desc_buf b;
    mgfe_batch_result r1[30], r0[30];
    volatile uint32_t progress = 0;
    msgbuf mb;
    batch_device used = BATCH_GPU;
    double t0;
    int rc;
    mb_init(&mb);
    if (!make_desc(&b, 2, 8, 4, RULE_INV, BIG_PLANETS, 30, false, E8, NULL) || b.d.count != 30) {
        t_check(T, false, "batch descriptor for GF(256)");
        free_desc(&b);
        return;
    }
    t0 = gfx_now();
    rc = batch_run_cpu(&b.d, r0, 0, NULL, &progress);
    if (rc != GFX_OK) mb_add(&mb, "batch_run_cpu(threads 0) -> %d", rc);
    if (progress != 30) mb_add(&mb, "progress %u (want 30)", progress);
    for (int i = 0; i < 30 && rc == GFX_OK; i++)
        if (!results_equal(&r0[i], &aes_ref[i])) mb_add(&mb, "0x%03X: %s %u differs from chain_run", IRR8[i], chain_status_name((chain_status)r0[i].status), r0[i].rounds);
    rc = batch_run_cpu(&b.d, r1, 1, NULL, NULL);
    for (int i = 0; i < 30 && rc == GFX_OK; i++)
        if (!results_equal(&r1[i], &r0[i])) mb_add(&mb, "0x%03X: 1 thread and all threads differ", IRR8[i]);
    rc = batch_run(&b.d, r1, BATCH_CPU, NULL, NULL, &used);
    if (rc != GFX_OK || used != BATCH_CPU) mb_add(&mb, "batch_run(BATCH_CPU) -> %d, used %d", rc, used);
    for (int i = 0; i < 30 && rc == GFX_OK; i++)
        if (!results_equal(&r1[i], &r0[i])) mb_add(&mb, "batch_run(CPU) 0x%03X differs", IRR8[i]);
    rc = batch_run(&b.d, r1, BATCH_AUTO, NULL, NULL, &used);
    if (rc != GFX_OK) mb_add(&mb, "batch_run(BATCH_AUTO) -> %d", rc);
    for (int i = 0; i < 30 && rc == GFX_OK; i++)
        if (!results_equal(&r1[i], &r0[i])) mb_add(&mb, "batch_run(AUTO, used %d) 0x%03X differs", used, IRR8[i]);
    t_check(T, mb.bad == 0, "batch_run_cpu over all 30 IRRs (E8 B5 FC C2) = chain_run; 1 thread = all threads; batch_run CPU/AUTO (%.2fs)%s",
            gfx_now() - t0, mb.s);
    free_desc(&b);

    /* the batch path against the research table directly: GF(27) cubics and GF(16) quartics, 5x5 */
    mb_init(&mb);
    for (int f = 0; f < 2; f++) {
        mgfe_batch_result r[8];
        uint32_t p = f ? 2 : 3, k = f ? 4 : 3, cnt = f ? 3 : 8, base = f ? 8 : 0;
        if (!make_desc(&b, p, k, 5, RULE_INV, 100000, cnt, false, S5, NULL) || b.d.count != cnt) {
            mb_add(&mb, "descriptor GF(%u^%u)", p, k);
            free_desc(&b);
            continue;
        }
        rc = batch_run_cpu(&b.d, r, 0, NULL, NULL);
        for (uint32_t i = 0; i < cnt && rc == GFX_OK; i++) {
            const fx5 *x = &FX5[base + i];
            if (r[i].status != (uint32_t)(x->loop ? CH_LOOP : CH_BLOCKED) || r[i].rounds != x->len || r[i].zero_events != x->zeros ||
                (x->loop && r[i].loop_len != x->len))
                mb_add(&mb, "GF(%u^%u) #%u: %s %u zeros %u", p, k, i, chain_status_name((chain_status)r[i].status), r[i].rounds, r[i].zero_events);
        }
        if (rc != GFX_OK) mb_add(&mb, "batch_run_cpu -> %d", rc);
        free_desc(&b);
    }
    t_check(T, mb.bad == 0, "batch_run_cpu on the 5x5 research fixtures: GF(27) 8 cubics, GF(16) 3 quartics (status, rounds, zero events)%s", mb.s);

    if (!T->quick) {
        double cpu = batch_benchmark(2, 8, 4, BATCH_CPU, 0.25);
        t_check(T, cpu > 0, "batch_benchmark(GF(256), 4x4, CPU) = %.3g rounds/s", cpu);
    }
}

static void t_batch_gpu_edges(tctx *T);

static void t_batch_gpu(tctx *T)
{
    static const uint64_t E8[4] = {0xE8, 0xB5, 0xFC, 0xC2}, S5[5] = {1, 6, 3, 9, 0}, R16[4] = {0xE8B5, 0xFCC2, 0x30C5, 0x6D84};
    mgfe_gpu_info info;
    struct {
        const char *name;
        uint32_t p, k, n, maxp, count;
        bool sampled, slow;
        const uint64_t *start;
    } G[4] = {{"GF(256) 30 IRRs, E8 B5 FC C2", 2, 8, 4, BIG_PLANETS, 30, false, false, E8},
              {"GF(2^16) first 512 IRRs, cap 20000", 2, 16, 4, 20000, 512, false, true, R16},
              {"GF(27) cubics 5x5 {1,6,3,9,0}", 3, 3, 5, 100000, 8, false, false, S5},
              {"GF(3301^40) 64 sampled IRRs, cap 300, Spread start of E8 B5 FC C2 30", 3301, 40, 4, 300, 64, true, true, NULL}};
    /* (any start serves here, the GPU is compared with the CPU; under SPEC 2.3 rev. 0.1 the 4-byte E8 B5 FC C2 gave the
     * singular Spread start [a, b, a, b] in GF(3301^40), see t_spread_structure) */
    memset(&info, 0, sizeof info);
    if (gpu_load(NULL, &info) != GFX_OK || !gpu_is_loaded()) {
        t_skip(T, "GPU comparisons: no CUDA backend (%s)", info.error[0] ? info.error : "mgfe_cuda.dll not loaded");
        return;
    }
    t_info(T, "GPU: %s, cc %d.%d, %d SMs, %.1f GB", info.name, info.cc_major, info.cc_minor, info.sm_count, (double)info.mem_bytes / 1e9);
    if (T->quick) t_skip(T, "GPU rule and planet-limit edge cases (--quick)");
    else t_batch_gpu_edges(T);
    for (int i = 0; i < 4; i++) {
        desc_buf b;
        mgfe_batch_result *rc_ = NULL, *rg = NULL;
        msgbuf mb;
        double t0, t1, t2;
        int r1, r2;
        if (G[i].slow && T->quick) {
            t_skip(T, "GPU %s (--quick)", G[i].name);
            continue;
        }
        mb_init(&mb);
        if (!make_desc(&b, G[i].p, G[i].k, G[i].n, RULE_INV, G[i].maxp, G[i].count, G[i].sampled, G[i].start, "E8 B5 FC C2 30")) {
            t_check(T, false, "GPU %s: descriptor", G[i].name);
            free_desc(&b);
            continue;
        }
        rc_ = (mgfe_batch_result *)xcalloc(b.d.count, sizeof *rc_);
        rg = (mgfe_batch_result *)xcalloc(b.d.count, sizeof *rg);
        t0 = gfx_now();
        r1 = batch_run_cpu(&b.d, rc_, 0, NULL, NULL);
        t1 = gfx_now();
        r2 = batch_run_gpu(&b.d, rg, NULL, NULL);
        t2 = gfx_now();
        if (r1 != GFX_OK || r2 != GFX_OK) mb_add(&mb, "cpu -> %d, gpu -> %d", r1, r2);
        else {
            uint32_t bad = 0;
            for (uint32_t j = 0; j < b.d.count; j++)
                if (!results_equal(&rc_[j], &rg[j]) && ++bad <= 3)
                    mb_add(&mb, "#%u: cpu %s %u z%u vs gpu %s %u z%u", j, chain_status_name((chain_status)rc_[j].status), rc_[j].rounds, rc_[j].zero_events,
                           chain_status_name((chain_status)rg[j].status), rg[j].rounds, rg[j].zero_events);
            if (bad) mb_add(&mb, "%u of %u chains differ", bad, b.d.count);
        }
        t_check(T, mb.bad == 0, "batch_run_gpu = batch_run_cpu: %s (%u chains; cpu %.2fs, gpu %.2fs)%s", G[i].name, b.d.count, t1 - t0, t2 - t1, mb.s);
        free(rc_);
        free(rg);
        free_desc(&b);
    }
}

/* CPU and GPU batches of one descriptor; returns the number of differing chains (mismatches go to mb) */
static uint32_t gpu_cpu_diff(const mgfe_batch_desc *d, mgfe_batch_result *rc_, mgfe_batch_result *rg, const char *what, msgbuf *mb)
{
    uint32_t bad = 0;
    const int r1 = batch_run_cpu(d, rc_, 0, NULL, NULL), r2 = batch_run_gpu(d, rg, NULL, NULL);
    if (r1 != GFX_OK || r2 != GFX_OK) {
        mb_add(mb, "%s cap %u: cpu -> %d, gpu -> %d", what, d->max_planets, r1, r2);
        return d->count;
    }
    for (uint32_t j = 0; j < d->count; j++)
        if (!results_equal(&rc_[j], &rg[j]) && ++bad <= 2)
            mb_add(mb, "%s cap %u #%u: cpu %s r%u L%u z%u vs gpu %s r%u L%u z%u%s", what, d->max_planets, j,
                   chain_status_name((chain_status)rc_[j].status), rc_[j].rounds, rc_[j].loop_len, rc_[j].zero_events,
                   chain_status_name((chain_status)rg[j].status), rg[j].rounds, rg[j].loop_len, rg[j].zero_events,
                   rc_[j].final_hash != rg[j].final_hash ? " (hash differs)" : "");
    return bad;
}

/* GPU = CPU for all four rules on every kernel family of mgfe_cuda.dll (binary n = 4 / general n, log tables n = 4 /
 * general n, digit arrays n = 4 / general n), including the termination edge cases of chain.h: planet limits equal to
 * a loop length (a loop, not CAPPED), to the slot of a dead planet (a block), to the slot after a strict block, and
 * max_planets = 1. The confined starts (entries in GF(p), SPEC 1.8) give short blocks and loops in the big fields. */
static void t_batch_gpu_edges(tctx *T)
{
    static const uint64_t S5[5] = {1, 6, 3, 9, 0}, B4[4] = {3, 1, 4, 1}, Z4[4] = {1, 2, 3, 4}, E5[5] = {1, 2, 3, 4, 5},
                          G2[5] = {1, 0, 1, 1, 0};
    static const struct {
        const char *name, *hex;
        uint32_t p, k, n, maxp, count;
        bool sampled;
        const uint64_t *start;
    } C[] = {{"GF(2^8) 4x4", "E8 B5 FC C2", 2, 8, 4, 30000, 30, false, NULL},
             {"GF(2^10) 5x5", "E8 B5 FC C2 30", 2, 10, 5, 20000, 99, false, NULL},
             {"GF(3^3) 5x5", NULL, 3, 3, 5, 20000, 8, false, S5},
             {"GF(3^5) 4x4", "E8 B5 FC C2", 3, 5, 4, 20000, 48, false, NULL},
             {"GF(3301^40) 4x4 [3,1,4,1]", NULL, 3301, 40, 4, 200, 4, true, B4},
             {"GF(3301^40) 4x4 [1,2,3,4]", NULL, 3301, 40, 4, 100, 4, true, Z4},
             {"GF(11^6) 5x5 [1,2,3,4,5]", NULL, 11, 6, 5, 50, 4, false, E5},
             {"GF(2^40) 5x5 [1,0,1,1,0]", NULL, 2, 40, 5, 50, 4, true, G2}};
    msgbuf mb;
    uint32_t batches = 0, chains = 0, edges = 0;
    const double t0 = gfx_now();
    mb_init(&mb);
    for (size_t c = 0; c < sizeof C / sizeof C[0]; c++) {
        for (uint32_t rule = RULE_INV; rule <= RULE_INV_FROB; rule++) {
            desc_buf b;
            mgfe_batch_result *rc_, *rg;
            uint32_t caps[4], nc = 0;
            char what[96];
            snprintf(what, sizeof what, "%s %s", C[c].name, chain_rule_name((chain_rule)rule));
            if (!make_desc(&b, C[c].p, C[c].k, C[c].n, (chain_rule)rule, C[c].maxp, C[c].count, C[c].sampled, C[c].start, C[c].hex)) {
                mb_add(&mb, "%s: descriptor", what);
                free_desc(&b);
                continue;
            }
            rc_ = (mgfe_batch_result *)xcalloc(b.d.count, sizeof *rc_);
            rg = (mgfe_batch_result *)xcalloc(b.d.count, sizeof *rg);
            gpu_cpu_diff(&b.d, rc_, rg, what, &mb);
            batches++;
            chains += b.d.count;
            /* edge caps from the CPU results: the first loop's length, the first dead planet's slot, the first strict
             * block's last slot; and a limit of a single planet */
            for (int want = 0; want < 3; want++) {
                const uint32_t st = want == 0 ? (uint32_t)CH_LOOP : (want == 1 ? (uint32_t)CH_BLOCKED : (uint32_t)CH_BLOCKED_ZERO);
                for (uint32_t j = 0; j < b.d.count; j++) {
                    if (rc_[j].status != st) continue;
                    caps[nc++] = st == (uint32_t)CH_LOOP ? rc_[j].loop_len : rc_[j].rounds + 1u;
                    break;
                }
            }
            if (rule == RULE_INV) caps[nc++] = 1;
            for (uint32_t e = 0; e < nc; e++) {
                bool dup = caps[e] == C[c].maxp;
                for (uint32_t f = 0; f < e; f++) dup = dup || caps[f] == caps[e];
                if (dup) continue;
                b.d.max_planets = caps[e];
                gpu_cpu_diff(&b.d, rc_, rg, what, &mb);
                batches++;
                edges++;
                chains += b.d.count;
            }
            free(rc_);
            free(rg);
            free_desc(&b);
        }
    }
    t_check(T, mb.bad == 0, "batch_run_gpu = batch_run_cpu for all 4 rules on every GPU kernel family, with planet limits at loop lengths, dead-planet slots, strict-block slots and 1 (%u batches, %u of them at edge limits, %u chains, %.2fs)%s",
            batches, edges, chains, gfx_now() - t0, mb.s);
}

/* batch_run_cpu with one shared table field and an isomorphism per chain = every chain on its own field */
static void t_batch_iso(tctx *T)
{
    static const struct { uint32_t p, k, n; } FS[] = {{2, 14, 4}, {2, 13, 5}, {3, 9, 4}, {101, 2, 6}, {5, 6, 3}};
    tgroup g;
    tg_begin(&g, T, "batch_run_cpu on table fields with q >= 4096 (one shared log-table field, chain i mapped by x -> a root of its IRR) = "
                    "batch_chain_summary on each chain's own field, all 4 rules");
    for (size_t f = 0; f < sizeof FS / sizeof FS[0]; f++)
        for (int rule = 0; rule < 4; rule++) {
            const uint32_t p = FS[f].p, k = FS[f].k, n = FS[f].n, cnt = 24;
            uint32_t *irrs = (uint32_t *)xcalloc((size_t)cnt * (k + 1), sizeof(uint32_t)), *dig = (uint32_t *)xcalloc((size_t)n * k, sizeof(uint32_t)), got = 0;
            mgfe_batch_result *r = (mgfe_batch_result *)xcalloc(cnt, sizeof *r), one;
            mgfe_batch_desc d;
            poly_sampler S;
            uint64_t rng = 900 + f * 10 + (uint64_t)rule;
            poly_sampler_init(&S, p, k, 31 + f);
            while (got < cnt && poly_sampler_next(&S, irrs + (size_t)got * (k + 1))) got++;
            for (uint32_t i = 0; i < n * k; i++) dig[i] = (uint32_t)gfx_rand_below(&rng, p);
            memset(&d, 0, sizeof d);
            d.abi_version = MGFE_GPU_ABI_VERSION;
            d.p = p;
            d.k = k;
            d.n = n;
            d.rule = (uint32_t)rule;
            d.max_planets = rule == RULE_FROB ? 64 : 4000;
            d.count = got;
            d.irrs = irrs;
            d.start_digits = dig;
            if (tg_ok(&g, got == cnt && batch_run_cpu(&d, r, 0, NULL, NULL) == GFX_OK, "GF(%u^%u) rule %d: batch", p, k, rule))
                for (uint32_t i = 0; i < got; i++) {
                    gf_field F;
                    gf_limb *row;
                    if (field_poly(&F, p, k, irrs + (size_t)i * (k + 1)) != GFX_OK) {
                        tg_ok(&g, false, "gf_init");
                        gf_free(&F);
                        continue;
                    }
                    row = el_new(&F, n);
                    for (uint32_t e = 0; e < n; e++) gf_from_digits(&F, EL(&F, row, e), dig + (size_t)e * k);
                    batch_chain_summary(&F, n, row, (chain_rule)rule, d.max_planets, &one, NULL);
                    tg_ok(&g, results_equal(&one, &r[i]), "GF(%u^%u) rule %d chain %u: batch %s r%u z%u h%016" PRIX64 " vs own field %s r%u z%u h%016" PRIX64,
                          p, k, rule, i, chain_status_name((chain_status)r[i].status), r[i].rounds, r[i].zero_events, r[i].final_hash,
                          chain_status_name((chain_status)one.status), one.rounds, one.zero_events, one.final_hash);
                    free(row);
                    gf_free(&F);
                }
            free(irrs);
            free(dig);
            free(r);
        }
    tg_end(&g);
}

/* worker-id uniqueness when several threads outside a pool call gfx_parallel_for on it at once */
typedef struct {
    gfx_pool *P;
    volatile uint32_t *busy;   /* per worker id */
    volatile uint32_t *collisions;
} outside_job;

static void outside_fn(void *arg, uint32_t index, uint32_t worker)
{
    outside_job *J = (outside_job *)arg;
    volatile uint32_t sink = index;
    if (gfx_atomic_add_u32(&J->busy[worker], 1u) != 1u) gfx_atomic_inc_u32(J->collisions);
    for (int i = 0; i < 2000; i++) sink = sink * 1664525u + 1013904223u;   /* a little work while the id is held */
    gfx_atomic_add_u32(&J->busy[worker], 0xFFFFFFFFu);
}

static void outside_caller(void *arg)
{
    outside_job *J = (outside_job *)arg;
    for (int rep = 0; rep < 40; rep++) gfx_parallel_for(J->P, 64, outside_fn, J);
}

static void t_threads_outside(tctx *T)
{
    gfx_pool *P = gfx_pool_create(6), *Q = gfx_pool_create(4);
    volatile uint32_t busy[16], collisions = 0;
    outside_job J;
    gfx_task *t[4];
    memset((void *)busy, 0, sizeof busy);
    if (!P || !Q) {
        t_check(T, false, "gfx_pool_create");
        gfx_pool_destroy(P);
        gfx_pool_destroy(Q);
        return;
    }
    J.P = P;
    J.busy = busy;
    J.collisions = &collisions;
    for (int i = 0; i < 4; i++) t[i] = gfx_task_submit(Q, outside_caller, &J);   /* Q's workers are outside P */
    for (int i = 0; i < 4; i++)
        if (t[i]) {
            gfx_task_wait(t[i]);
            gfx_task_release(t[i]);
        }
    gfx_pool_destroy(Q);
    gfx_pool_destroy(P);
    t_check(T, collisions == 0, "4 threads calling gfx_parallel_for on one pool at once: no worker id is used by two threads at a time (%u collisions)",
            collisions);
}

/* (leftovers review) one GPU batch of `count` chains over GF(p^k), n x n, RULE_INV, at most `cap` planets each, with up
   to 16 sampled IRRs repeated and one start: its time in seconds (< 0 on failure) and its work (rounds + the last
   round of every chain that is not a ring, as batch_benchmark counts it) */
static double gpu_ref_batch(uint32_t p, uint32_t k, uint32_t n, uint32_t count, uint32_t cap, double *work)
{
    uint32_t i, distinct = 0, *irrs = (uint32_t *)malloc((size_t)count * (k + 1u) * sizeof(uint32_t));
    uint32_t *dg = (uint32_t *)malloc((size_t)n * k * sizeof(uint32_t));
    mgfe_batch_result *res = (mgfe_batch_result *)malloc((size_t)count * sizeof *res);
    double t = -1.0, w = 0.0, t0;
    poly_sampler S;
    *work = 0.0;
    if (irrs && dg && res) {
        poly_sampler_init(&S, p, k, 11u);
        for (i = 0; i < 16u && i < count; i++)
            if (poly_sampler_next(&S, irrs + (size_t)i * (k + 1u))) distinct++;
            else break;
    }
    if (distinct) {
        mgfe_batch_desc d;
        for (i = distinct; i < count; i++) memcpy(irrs + (size_t)i * (k + 1u), irrs + (size_t)(i % distinct) * (k + 1u), (k + 1u) * sizeof(uint32_t));
        for (i = 0; i < n * k; i++) dg[i] = (uint32_t)(((uint64_t)i * 2654435761u + 977u) % p);
        memset(&d, 0, sizeof d);
        d.abi_version = MGFE_GPU_ABI_VERSION;
        d.p = p;
        d.k = k;
        d.n = n;
        d.rule = (uint32_t)RULE_INV;
        d.max_planets = cap;
        d.count = count;
        d.irrs = irrs;
        d.start_digits = dg;
        t0 = gfx_now();
        if (gpu_batch(&d, res, NULL, NULL) == GFX_OK) {
            t = gfx_now() - t0;
            for (i = 0; i < count; i++) w += (double)res[i].rounds + (res[i].status != (uint32_t)CH_LOOP ? 1.0 : 0.0);
            *work = w;
        }
    }
    free(irrs);
    free(dg);
    free(res);
    return t;
}

/* BATCH_AUTO device choice, benchmark budget, GPU return codes and progress like the CPU */
static void t_batch_auto_bench(tctx *T)
{
    mgfe_gpu_info info;
    msgbuf mb;
    const bool gpu = gpu_load(NULL, &info) == GFX_OK;
    const uint32_t thr = gfx_cpu_count();
    mb_init(&mb);
    {
        static const struct { uint32_t p, k, n, count; int want; } A[] = {
            {2, 64, 4, 256, 0},     /* binary k > 32: GPU 17-23x slower (verify report) */
            {3301, 40, 4, 256, 0},  /* odd p, general kernel: GPU 1.5x slower */
            {65537, 2, 4, 256, 0},  /* 4-8x slower */
            {2, 9, 4, 48, 0},       /* tiny galaxies stay on the CPU */
            {2, 100, 4, 100000, 0}, /* beyond the backend's limit */
            {2, 32, 4, 256, 1},     /* binary, CPU polynomials: GPU ~10x faster */
            {2, 16, 4, 4080, 1}};   /* GF(2^16) all IRRs: GPU 3x faster */
        for (size_t i = 0; i < sizeof A / sizeof A[0]; i++) {
            mgfe_batch_desc d;
            batch_device got;
            int want = A[i].want && gpu;
            memset(&d, 0, sizeof d);
            d.abi_version = MGFE_GPU_ABI_VERSION;
            d.p = A[i].p;
            d.k = A[i].k;
            d.n = A[i].n;
            d.count = A[i].count;
            d.max_planets = 200000;
            got = batch_auto_device(&d);
            if (A[i].want && thr > 48) continue;   /* the GPU thresholds scale with the CPU thread count */
            if ((got == BATCH_GPU) != (want != 0))
                mb_add(&mb, "GF(%u^%u) %u chains: auto chose %s", A[i].p, A[i].k, A[i].count, got == BATCH_GPU ? "GPU" : "CPU");
        }
    }
    t_check(T, mb.bad == 0, "BATCH_AUTO picks the device by the measured break-even of the field family (GF(2^64), GF(3301^40), GF(65537^2) 256 chains: "
            "CPU; GF(2^32) 256, GF(2^16) 4080: GPU%s)%s", gpu ? "" : ", no GPU here: always CPU", mb.s);

    mb_init(&mb);
    if (!T->quick) {
        double t0 = gfx_now(), r = batch_benchmark(17, 64, 16, BATCH_CPU, 0.1), t = gfx_now() - t0;
        if (!(r > 0) || t > 0.6) mb_add(&mb, "GF(17^64) 16x16 CPU, budget 0.1 s: %.2f s, %.3g rounds/s (rev. 0.1: 7 s)", t, r);
        if (gpu) {
            t0 = gfx_now();
            r = batch_benchmark(2, 128, 16, BATCH_GPU, 0.1);
            t = gfx_now() - t0;
            if (r != 0 || t > 0.05) mb_add(&mb, "GF(2^128) GPU: %.3g rounds/s after %.2f s (want 0 at once: beyond the backend)", r, t);
        }
    }
    t_check(T, mb.bad == 0, "batch_benchmark keeps its budget on slow fields (first run = one round per chain); unsupported GPU fields return 0 at once%s",
            mb.s);

    /* (leftovers) the GPU benchmark separates a batch call's fixed cost (allocation, the Rabin test of every modulus)
       from its rounds: GF(3301^40) with 1,024 chains measured 2-4 x 10^4 rounds/s, the timing of one-round calls, while
       the batch ran at 1.3 x 10^6. Ratio checks only (no GPU-specific numbers): the rate must be well above the plain
       rate of a one-round call, and a fixed cost must be reported */
    if (gpu && !T->quick) {
        double fixed = -1.0, t0, t1, r, plain = 0.0;
        batch_bench_info bi;
        uint32_t i, cnt = 1024, *irrs = (uint32_t *)malloc((size_t)cnt * 41u * sizeof(uint32_t)), dg[4 * 40];
        mgfe_batch_result *res = (mgfe_batch_result *)malloc((size_t)cnt * sizeof *res);
        poly_sampler S;
        bool ok = irrs && res;
        mb_init(&mb);
        if (ok) {
            poly_sampler_init(&S, 3301, 40, 7u);
            for (i = 0; i < 8u && ok; i++) ok = poly_sampler_next(&S, irrs + (size_t)i * 41u);
            for (i = 8; i < cnt; i++) memcpy(irrs + (size_t)i * 41u, irrs + (size_t)(i % 8u) * 41u, 41u * sizeof(uint32_t));
            for (i = 0; i < 160u; i++) dg[i] = (i * 2654435761u) % 3301u;
        }
        if (ok) {
            mgfe_batch_desc d;
            memset(&d, 0, sizeof d);
            d.abi_version = MGFE_GPU_ABI_VERSION;
            d.p = 3301;
            d.k = 40;
            d.n = 4;
            d.rule = (uint32_t)RULE_INV;
            d.max_planets = 1;                                 /* one round per chain: the call is mostly its fixed cost */
            d.count = cnt;
            d.irrs = irrs;
            d.start_digits = dg;
            (void)gpu_batch(&d, res, NULL, NULL);               /* warm-up */
            t0 = gfx_now();
            ok = gpu_batch(&d, res, NULL, NULL) == GFX_OK;
            t1 = gfx_now();
            if (ok && t1 > t0) plain = (double)cnt / (t1 - t0);
        }
        r = batch_benchmark_ex(3301, 40, 4, BATCH_GPU, 0.25, cnt, 0.0, &bi);
        fixed = bi.fixed_seconds;
        if (!ok) mb_add(&mb, "the one-round reference batch failed");
        else if (!(r > 4.0 * plain)) mb_add(&mb, "rate %.3g rounds/s, not above 4x the one-round call's %.3g", r, plain);
        if (!(fixed > 0.0)) mb_add(&mb, "no fixed cost reported (%.3g s)", fixed);
        t_check(T, mb.bad == 0, "batch_benchmark_ex(GF(3301^40), GPU, 1,024 chains) measures the per-round rate, not the fixed cost of a call: "
                "%.3g rounds/s, fixed %.1f ms, one-round call %.3g rounds/s%s", r, fixed * 1e3, plain, mb.s);
        free(irrs);
        free(res);
    }
    /* (leftovers review) calls whose fixed cost alone fills most of the 0.25 s budget: GF(3301^40) with 16,384 chains
       (~70 ms a call) was estimated 11-13x too long and GF(3301^64) x 64 (~35 ms a call) 3-6x, from the plain rate of
       one or two short calls. The benchmark (from a fit that counts) must predict a longer batch within 2x */
    if (gpu && !T->quick) {
        /* The prediction must land within 2x of the batch. "a bound" (the benchmark could not tell the per-round time from
           the fixed cost of a call) is no failure by itself: it happens when another process keeps the GPU busy, and a
           bound inside the window met the goal (review: 2.355 s predicted for 2.296 s, failed only for the flag). A miss
           is measured once more. Two misses on a GPU that another process shares - a bound in either try, or the batch
           or the rate changing by more than 1.5x between the tries - are reported as SKIP with the numbers; two misses
           with steady measurements fail */
        static const struct { uint32_t p, k, count, cap; } G2[2] = { { 3301, 40, 16384, 160 }, { 3301, 64, 64, 400 } };
        char res_txt[2][200];
        bool shared = false;
        mb_init(&mb);
        for (uint32_t i = 0; i < 2u; i++) {
            batch_bench_info bi;
            double w = 0.0, pred = -1.0, t = 0.0, r = 0.0, t_prev = 0.0, r_prev = 0.0;
            bool bound_any = false, varied = false;
            for (int attempt = 0; attempt < 2; attempt++) {
                r = batch_benchmark_ex(G2[i].p, G2[i].k, 4, BATCH_GPU, 0.25, G2[i].count, 0.0, &bi);
                t = gpu_ref_batch(G2[i].p, G2[i].k, 4, G2[i].count, G2[i].cap, &w);
                pred = r > 0.0 ? bi.fixed_seconds + w / r : -1.0;
                bound_any = bound_any || bi.bound;
                if (attempt && t > 0.0 && t_prev > 0.0 && (t > 1.5 * t_prev || t_prev > 1.5 * t || r > 1.5 * r_prev || r_prev > 1.5 * r))
                    varied = true;
                snprintf(res_txt[i], sizeof res_txt[i], "GF(%u^%u) x %u: predicted %.3f s for %.0f rounds, took %.3f s (benchmark %.2f s, "
                         "%u runs%s%s)", G2[i].p, G2[i].k, G2[i].count, pred, w, t, bi.seconds, bi.runs, bi.bound ? ", a bound" : "",
                         attempt ? ", second try" : "");
                if (!(t > 0.0) || (pred > 0.5 * t && pred < 2.0 * t)) break;
                t_prev = t;
                r_prev = r;
            }
            if (!(t > 0.0)) mb_add(&mb, "GF(%u^%u) x %u: the reference batch failed", G2[i].p, G2[i].k, G2[i].count);
            else if (!(pred > 0.5 * t && pred < 2.0 * t)) {
                if (bound_any || varied) shared = true;
                else mb_add(&mb, "%s", res_txt[i]);
            }
        }
        if (shared && mb.bad == 0)
            t_skip(T, "batch_benchmark_ex separates a slow call's fixed cost: two tries outside 2x on a shared GPU (a bound, or batches and "
                   "rates that changed by more than 1.5x between the tries) - %s; %s", res_txt[0], res_txt[1]);
        else
            t_check(T, mb.bad == 0, "batch_benchmark_ex separates a slow call's fixed cost: %s; %s%s", res_txt[0], res_txt[1], mb.s);

        /* and stops early for a short batch (GF(2^21) x 64 at 5,000 planets: 0.16 s of benchmark for a 0.04 s batch). The
           wall-clock limit and the rate window depend on the GPU being free, the number of runs does not: a miss is
           measured once more, and two misses are reported as SKIP when the early stop still ran fewer runs than the plain
           benchmark and the measurements show a shared GPU (a bound, or a time or rate that changed by more than 1.5x /
           1.25x between the tries); otherwise they fail */
        {
            batch_bench_info b1, b0;
            double r1 = 0.0, r0 = 0.0, s1_prev = 0.0, r1_prev = 0.0, r0_prev = 0.0;
            bool ok = false, shared2 = false;
            char tries[160] = "";
            memset(&b1, 0, sizeof b1);
            memset(&b0, 0, sizeof b0);
            for (int attempt = 0; attempt < 2 && !ok; attempt++) {
                r1 = batch_benchmark_ex(2, 21, 4, BATCH_GPU, 0.25, 64, 64.0 * 5000.0, &b1);
                r0 = batch_benchmark_ex(2, 21, 4, BATCH_GPU, 0.25, 64, 0.0, &b0);
                ok = r1 > 0.0 && !b1.bound && r1 > 0.5 * r0 && r1 < 2.0 * r0 && b1.seconds < 0.125 && b1.seconds < b0.seconds;
                if (b1.bound || b0.bound) shared2 = true;
                if (attempt && s1_prev > 0.0 && r1_prev > 0.0 && r0_prev > 0.0 &&
                    (b1.seconds > 1.5 * s1_prev || s1_prev > 1.5 * b1.seconds || r1 > 1.25 * r1_prev || r1_prev > 1.25 * r1 ||
                     r0 > 1.25 * r0_prev || r0_prev > 1.25 * r0))
                    shared2 = true;
                if (attempt) snprintf(tries, sizeof tries, "; first try %.3f s, %.3g against %.3g rounds/s", s1_prev, r1_prev, r0_prev);
                s1_prev = b1.seconds;
                r1_prev = r1;
                r0_prev = r0;
            }
            mb_init(&mb);
            if (!(r1 > 0.0)) mb_add(&mb, "no usable rate with a job (%.3g, bound %d)", r1, (int)b1.bound);
            else if (b1.bound) mb_add(&mb, "a bound with a job (%.3g rounds/s)", r1);
            else if (!(r1 > 0.5 * r0 && r1 < 2.0 * r0)) mb_add(&mb, "rate %.3g against %.3g without the early stop", r1, r0);
            if (!(b1.seconds < 0.125) || !(b1.seconds < b0.seconds)) mb_add(&mb, "took %.3f s (%.3f s without a job)", b1.seconds, b0.seconds);
            if (!ok && shared2 && r1 > 0.0 && b1.runs < b0.runs)
                t_skip(T, "the GPU benchmark for a short batch: two tries outside its limits on a shared GPU, the early stop still ran %u runs "
                       "against %u (%.3f s against %.3f s without a job, %.3g against %.3g rounds/s%s)%s", b1.runs, b0.runs, b1.seconds, b0.seconds,
                       r1, r0, tries, mb.s);
            else
                t_check(T, ok, "the GPU benchmark for a short batch runs no longer than the batch is predicted to: %.3f s (%u runs) against "
                        "%.3f s (%u runs) without a job, %.3g against %.3g rounds/s%s%s", b1.seconds, b1.runs, b0.seconds, b0.runs, r1, r0,
                        tries, mb.s);
        }
    }
    {
        const uint32_t cores = gfx_core_count(), cpus = gfx_cpu_count();
        t_check(T, cores >= 1 && cores <= cpus, "gfx_core_count: %u physical cores of %u logical processors", cores, cpus);
    }

    if (!gpu) {
        t_skip(T, "GPU return codes and progress: no CUDA backend");
        return;
    }
    mb_init(&mb);
    {
        desc_buf b;
        mgfe_batch_result r[30];
        volatile uint32_t progress = 777;
        volatile int cancel = 1;
        uint32_t *bad;
        int rc;
        if (make_desc(&b, 2, 8, 4, RULE_INV, 1000, 30, false, NULL, "E8 B5 FC C2")) {
            bad = (uint32_t *)xcalloc((size_t)30 * 9, sizeof(uint32_t));
            memcpy(bad, b.irrs, (size_t)30 * 9 * sizeof(uint32_t));
            bad[7 * 9 + 3] = 2;                                  /* a coefficient >= p */
            b.d.irrs = bad;
            rc = batch_run_gpu(&b.d, r, NULL, &progress);
            if (rc != GFX_ERR_RANGE || progress != 30) mb_add(&mb, "IRR coefficient >= p: rc %d progress %u (CPU: -5, 30)", rc, progress);
            b.d.irrs = b.irrs;
            b.d.n = 17;
            progress = 777;
            rc = batch_run_gpu(&b.d, r, NULL, &progress);
            if (rc != GFX_ERR_ARG || progress != 0) mb_add(&mb, "n = 17: rc %d progress %u (CPU: -1, 0)", rc, progress);
            b.d.n = 4;
            progress = 777;
            rc = batch_run_gpu(&b.d, r, &cancel, &progress);
            if (rc != GFX_ERR_CANCELLED || progress != 30) mb_add(&mb, "cancelled: rc %d progress %u (CPU: -7, 30)", rc, progress);
            free(bad);
        } else mb_add(&mb, "descriptor");
        free_desc(&b);
    }
    t_check(T, mb.bad == 0, "GPU batches report like the CPU: a coefficient >= p is GFX_ERR_RANGE, progress is reset first and ends at count after a "
            "cancel or a bad IRR%s", mb.s);
}

static void sec_batch(tctx *T)
{
    mgfe_batch_result aes_ref[30];
    t_batch_hash(T);
    t_batch_summary(T, aes_ref);
    t_batch_cpu(T, aes_ref);
    t_batch_iso(T);
    t_threads_outside(T);
    t_batch_auto_bench(T);
    t_batch_gpu(T);
}

/* ================================================================================================
 * 7. Literal rows (SPEC 2.1, 2.2, 2.5, 2.6, 3.2): the new encodings, the row shape and its cap, the fit rule, the row
 *    structure, fixed points, identical chains, the stateless number format, the fit helpers, the cancellable word
 *    search (DESIGN_FINAL U1-U11, U19, U20)
 * ================================================================================================ */

static void t_lit_encodings(tctx *T)
{
    symbols s;
    msgbuf mb;
    /* U1 ASCII */
    {
        static const uint64_t HLLO[4] = {104, 108, 108, 111};
        mb_init(&mb);
        memset(&s, 0, sizeof s);
        if (enc_parse("h\xC3\xA9llo", ENC_ASCII, &s) != GFX_OK || !syms_are(&s, HLLO, 4) || s.base != 128 || s.n_skipped != 1 ||
            s.skipped_cp[0] != 0xE9 || s.kind != ENC_ASCII || s.requested != ENC_ASCII || !strstr(s.note, "skipped 1 non-ASCII character (\xC3\xA9)"))
            mb_add(&mb, "\"h\xC3\xA9llo\": m %u, base %" PRIu64 ", skipped %u (cp %X), note \"%s\"", s.m, s.base, s.n_skipped, s.skipped_cp[0], s.note);
        enc_free(&s);
        if (enc_parse("\xC3\xA9", ENC_ASCII, &s) != GFX_ERR_PARSE || s.m != 0) mb_add(&mb, "\"\xC3\xA9\" alone must be GFX_ERR_PARSE");
        enc_free(&s);
        if (enc_parse("a\xFF", ENC_ASCII, &s) != GFX_OK || s.m != 1 || s.v[0] != 97 || s.n_skipped != 1 || s.n_invalid != 1 || s.skipped_cp[0] != 0xFFFD)
            mb_add(&mb, "\"a\\xFF\": m %u skipped %u invalid %u", s.m, s.n_skipped, s.n_invalid);
        enc_free(&s);
        t_check(T, mb.bad == 0, "U1 enc_parse ASCII: h\xC3\xA9llo -> 104 108 108 111 (1 skipped, U+00E9 named), base 128; \xC3\xA9 alone is an error; "
                "an invalid byte is skipped and counted%s", mb.s);
    }
    /* U2 UTF-16 */
    {
        static const uint64_t U16[4] = {65, 8364, 55357, 56832}, HE[7] = {104, 233, 108, 108, 111, 32, 8364},
                              HE8[10] = {104, 195, 169, 108, 108, 111, 32, 226, 130, 172}, EURO[4] = {8364, 117, 114, 111};
        mb_init(&mb);
        if (enc_parse("A\xE2\x82\xAC\xF0\x9F\x98\x80", ENC_UTF16, &s) != GFX_OK || !syms_are(&s, U16, 4) || s.n_pairs != 1 || s.base != 65536)
            mb_add(&mb, "A + euro + U+1F600: m %u pairs %u", s.m, s.n_pairs);
        enc_free(&s);
        if (enc_parse("\xFF", ENC_UTF16, &s) != GFX_OK || s.m != 1 || s.v[0] != 65533 || s.n_invalid != 1) mb_add(&mb, "lone 0xFF");
        enc_free(&s);
        if (enc_parse("h\xC3\xA9llo \xE2\x82\xAC", ENC_UTF16, &s) != GFX_OK || !syms_are(&s, HE, 7)) mb_add(&mb, "h\xC3\xA9llo \xE2\x82\xAC UTF-16");
        enc_free(&s);
        if (enc_parse("h\xC3\xA9llo \xE2\x82\xAC", ENC_BYTES, &s) != GFX_OK || !syms_are(&s, HE8, 10)) mb_add(&mb, "h\xC3\xA9llo \xE2\x82\xAC UTF-8");
        enc_free(&s);
        if (enc_parse("\xE2\x82\xACuro", ENC_UTF16, &s) != GFX_OK || !syms_are(&s, EURO, 4)) mb_add(&mb, "\xE2\x82\xACuro UTF-16");
        enc_free(&s);
        t_check(T, mb.bad == 0, "U2 enc_parse UTF-16: A\xE2\x82\xAC + U+1F600 -> 65 8364 55357 56832 (1 pair), base 65536; 0xFF -> 65533; "
                "h\xC3\xA9llo \xE2\x82\xAC and \xE2\x82\xACuro as in DESIGN 0.4%s", mb.s);
    }
    /* U3 auto */
    {
        static const char *const NUM[] = {"1,0", "{1,6,3,9,0}", "3 1 4", "[300, 1]", "1/2", " 7\t;\r\n|(8)"};
        static const char *const TXT[] = {"-1", "1.5", "0x10", "E8 B5", "abc", " ", "", "2026-12-04"};
        mb_init(&mb);
        for (size_t i = 0; i < sizeof NUM / sizeof NUM[0]; i++)
            if (enc_resolve_auto(NUM[i]) != ENC_NUMBERS) mb_add(&mb, "\"%s\" not numbers", NUM[i]);
        for (size_t i = 0; i < sizeof TXT / sizeof TXT[0]; i++)
            if (enc_resolve_auto(TXT[i]) != ENC_BYTES) mb_add(&mb, "\"%s\" not UTF-8", TXT[i]);
        if (enc_parse("300,1", ENC_AUTO, &s) != GFX_OK || s.requested != ENC_AUTO || s.kind != ENC_NUMBERS || s.m != 2 || s.v[0] != 300)
            mb_add(&mb, "enc_parse(\"300,1\", auto): requested %d kind %d m %u", s.requested, s.kind, s.m);
        enc_free(&s);
        if (enc_parse("abc", ENC_AUTO, &s) != GFX_OK || s.requested != ENC_AUTO || s.kind != ENC_BYTES || s.m != 3) mb_add(&mb, "enc_parse(\"abc\", auto)");
        enc_free(&s);
        t_check(T, mb.bad == 0, "U3 enc_resolve_auto: digits and , ; ( ) [ ] { } | / and white space -> numbers; a sign, a point, 0x, letters, "
                "only white space -> UTF-8; enc_parse(auto) sets requested = auto and the resolved kind%s", mb.s);
    }
    /* U4 names */
    {
        static const struct { const char *t; enc_kind k; } NAMES[] = {
            {"utf8", ENC_BYTES}, {"UTF8", ENC_BYTES}, {"bytes", ENC_BYTES}, {"Utf-8", ENC_BYTES}, {"hex", ENC_HEX}, {"numbers", ENC_NUMBERS},
            {"NUM", ENC_NUMBERS}, {"a1z26", ENC_A1Z26}, {"A0Z25", ENC_A0Z25}, {"pythagorean", ENC_PYTHAGOREAN}, {"Chaldean", ENC_CHALDEAN},
            {"runes", ENC_RUNES}, {"ascii", ENC_ASCII}, {"utf16", ENC_UTF16}, {"UTF-16", ENC_UTF16}, {"auto", ENC_AUTO}, {"AUTO", ENC_AUTO}};
        bool seen[ENC_COUNT];
        enc_kind k = ENC_HEX;
        mb_init(&mb);
        for (int i = 0; i < ENC_COUNT; i++) {
            enc_kind back = ENC_COUNT;
            if (!enc_name((enc_kind)i) || !enc_label((enc_kind)i) || !enc_description((enc_kind)i) || !strcmp(enc_name((enc_kind)i), "?") ||
                !strcmp(enc_label((enc_kind)i), "?"))
                mb_add(&mb, "names of kind %d", i);
            if (!enc_from_name(enc_name((enc_kind)i), &back) || back != (enc_kind)i) mb_add(&mb, "enc_from_name(enc_name(%d))", i);
        }
        for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++) {
            enc_kind got = ENC_COUNT;
            if (!enc_from_name(NAMES[i].t, &got) || got != NAMES[i].k) mb_add(&mb, "enc_from_name(\"%s\") = %d", NAMES[i].t, got);
        }
        if (enc_from_name("latin1", &k) || k != ENC_HEX) mb_add(&mb, "unknown name accepted or *out changed");
        memset(seen, 0, sizeof seen);
        for (int i = 0; i < ENC_COUNT; i++) {
            if ((unsigned)ENC_UI_ORDER[i] >= (unsigned)ENC_COUNT || seen[ENC_UI_ORDER[i]]) mb_add(&mb, "ENC_UI_ORDER[%d]", i);
            else seen[ENC_UI_ORDER[i]] = true;
        }
        if (ENC_UI_ORDER[0] != ENC_AUTO || ENC_UI_ORDER[1] != ENC_ASCII || ENC_UI_ORDER[2] != ENC_BYTES || ENC_UI_ORDER[3] != ENC_UTF16)
            mb_add(&mb, "ENC_UI_ORDER does not start auto, ASCII, UTF-8, UTF-16");
        if (strcmp(enc_unit(ENC_NUMBERS, true), "numbers") || strcmp(enc_unit(ENC_NUMBERS, false), "number") ||
            strcmp(enc_unit(ENC_UTF16, false), "code unit") || strcmp(enc_unit(ENC_ASCII, true), "characters") ||
            strcmp(enc_unit(ENC_HEX, true), "bytes") || strcmp(enc_unit(ENC_A1Z26, true), "letters") || strcmp(enc_unit(ENC_RUNES, false), "rune") ||
            strcmp(enc_unit(ENC_AUTO, true), "symbols"))
            mb_add(&mb, "enc_unit");
        _Static_assert(ENC_ASCII == 8 && ENC_UTF16 == 9 && ENC_AUTO == 10 && ENC_COUNT == 11, "stable enc_kind values");
        t_check(T, mb.bad == 0, "U4 enc_name/enc_label/enc_description for every kind, enc_from_name for every token and alias in any case, "
                "ENC_UI_ORDER a permutation, enc_unit%s", mb.s);
    }
}

static void t_lit_shape_fit(tctx *T)
{
    symbols s;
    enc_row r;
    msgbuf mb;
    /* U5 */
    mb_init(&mb);
    memset(&s, 0, sizeof s);
    enc_parse("7", ENC_NUMBERS, &s);
    enc_row_shape(&s, SIZE_STRING_LENGTH, 4, MAP_DIRECT, &r);
    if (r.n != 2 || r.m != 1 || !r.padded || r.capped || r.max_sym != 7) mb_add(&mb, "m = 1: n %u m %u padded %d", r.n, r.m, r.padded);
    enc_free(&s);
    enc_parse("1,0", ENC_NUMBERS, &s);
    enc_row_shape(&s, SIZE_STRING_LENGTH, 4, MAP_DIRECT, &r);
    if (r.n != 2 || r.m != 2 || r.padded || r.capped || r.max_sym != 1 || r.max_at != 0) mb_add(&mb, "m = 2: n %u m %u max %" PRIu64, r.n, r.m, r.max_sym);
    enc_row_shape(&s, SIZE_FIXED, 4, MAP_DIRECT, &r);
    if (r.n != 4 || r.m != 2 || !r.padded) mb_add(&mb, "fixed 4, m = 2: n %u m %u padded %d", r.n, r.m, r.padded);
    enc_free(&s);
    enc_parse("1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23", ENC_NUMBERS, &s);
    enc_row_shape(&s, SIZE_STRING_LENGTH, 4, MAP_DIRECT, &r);
    if (r.n != 16 || r.m != 16 || r.m_in != 23 || !r.capped || r.padded || r.max_sym != 16 || r.max_at != 15)
        mb_add(&mb, "m = 23: n %u m %u capped %d max %" PRIu64 " at %u", r.n, r.m, r.capped, r.max_sym, r.max_at);
    enc_row_shape(&s, SIZE_STRING_LENGTH, 4, MAP_SPREAD, &r);
    if (r.n != 16 || r.m != 23 || r.capped || r.max_sym != 23) mb_add(&mb, "spread m = 23: m %u capped %d max %" PRIu64, r.m, r.capped, r.max_sym);
    enc_free(&s);
    enc_parse("5,9,2,9,1,0", ENC_NUMBERS, &s);
    enc_row_shape(&s, SIZE_FIXED, 4, MAP_DIRECT, &r);
    if (r.n != 4 || r.m != 4 || !r.capped || r.max_sym != 9 || r.max_at != 1) mb_add(&mb, "fixed 4, m = 6: m %u capped %d max at %u", r.m, r.capped, r.max_at);
    enc_free(&s);
    memset(&s, 0, sizeof s);                                  /* an empty list (API only): the zero row of the default size */
    enc_row_shape(&s, SIZE_STRING_LENGTH, 4, MAP_DIRECT, &r);
    if (r.n != 2 || r.m != 0 || !r.padded || r.max_sym != 0) mb_add(&mb, "m = 0 (len): n %u m %u", r.n, r.m);
    if (enc_row_structure(s.v, r.m, r.n, NULL, NULL) != ROW_ZERO) mb_add(&mb, "m = 0: structure not zero");
    enc_row_shape(&s, SIZE_FIXED, 4, MAP_DIRECT, &r);
    if (r.n != 4 || r.m != 0) mb_add(&mb, "m = 0 (fixed 4): n %u", r.n);
    t_check(T, mb.bad == 0, "U5 enc_row_shape: one symbol -> 2x2 padded; 23 symbols -> the first 16 (capped, never summed); fixed n caps "
            "and pads; Spread keeps every symbol; max_sym / max_at; no symbols -> n >= 2, the zero row%s", mb.s);

    /* U6 */
    mb_init(&mb);
    if (!enc_row_fits(255, 2, 8, 256, MAP_DIRECT)) mb_add(&mb, "255 in GF(2^8)");
    if (enc_row_fits(256, 2, 8, 256, MAP_DIRECT)) mb_add(&mb, "256 in GF(2^8)");
    if (!enc_row_fits(300, 17, 3, 4913, MAP_DIRECT)) mb_add(&mb, "300 in GF(17^3)");
    if (!enc_row_fits(UINT64_MAX - 1u, 3301, 40, 0, MAP_DIRECT)) mb_add(&mb, "q = 0 (>= 2^64)");
    if (!enc_row_fits(96, 97, 2, 9409, MAP_SPREAD)) mb_add(&mb, "spread 96 in GF(97^2)");
    if (enc_row_fits(97, 97, 2, 9409, MAP_SPREAD)) mb_add(&mb, "spread 97 in GF(97^2)");
    if (!enc_row_fits(300, 307, 1, 307, MAP_SPREAD)) mb_add(&mb, "spread in a prime field = direct");
    if (enc_row_fits(256, 2, 8, 256, MAP_PACK) || !enc_row_fits(255, 2, 8, 256, MAP_PACK) || !enc_row_fits(255, 2, 8, 256, MAP_AUTO))
        mb_add(&mb, "pack / auto as direct");
    t_check(T, mb.bad == 0, "U6 enc_row_fits: q > max (Direct, Pack, Auto; q = 0 holds everything), Spread with k >= 2: p > max%s", mb.s);

    /* U7 */
    {
        static const struct { uint64_t v[4]; uint32_t m, n; row_structure st; uint64_t lam; uint32_t per; } RS[] = {
            {{1, 0}, 2, 2, ROW_IDENTITY, 0, 0}, {{1, 0, 0}, 3, 3, ROW_IDENTITY, 0, 0}, {{1}, 1, 2, ROW_IDENTITY, 0, 0},
            {{5}, 1, 2, ROW_SCALAR, 5, 0},      {{0, 0}, 2, 2, ROW_ZERO, 0, 0},       {{1, 1}, 2, 2, ROW_PERIODIC, 0, 1},
            {{1, 2, 1, 2}, 4, 4, ROW_PERIODIC, 0, 2}, {{2, 2, 2}, 3, 3, ROW_PERIODIC, 0, 1}, {{1, 2}, 2, 2, ROW_PLAIN, 0, 0},
            {{70000}, 1, 2, ROW_SCALAR, 70000, 0}, {{1, 2, 0, 1}, 4, 4, ROW_PLAIN, 0, 0}};
        mb_init(&mb);
        for (size_t i = 0; i < sizeof RS / sizeof RS[0]; i++) {
            uint64_t lam = 99;
            uint32_t per = 99;
            const row_structure st = enc_row_structure(RS[i].v, RS[i].m, RS[i].n, &lam, &per);
            if (st != RS[i].st || lam != RS[i].lam || per != RS[i].per)
                mb_add(&mb, "#%zu: %s (lambda %" PRIu64 ", period %u)", i, row_structure_name(st), lam, per);
        }
        t_check(T, mb.bad == 0, "U7 enc_row_structure: [1,0] / [1,0,0] / [1] identity, [5] scalar 5, [0,0] zero, [1,1] period 1, [1,2,1,2] "
                "period 2, [2,2,2] period 1, [1,2] plain%s", mb.s);
    }
}

/* the literal row of `text` (auto encoding, n = row length, Direct: the first n symbols) in GF(p^k) under the IRR with
 * this integer code (k = 1: x), and its chain under the inverse rule (C: the caller frees it, and F) */
static int lit_chain(uint32_t p, uint32_t k, uint64_t code, const char *text, gf_field *F, chain_t *C, uint64_t *start, uint32_t *n_out)
{
    symbols s;
    enc_row r;
    start_info si;
    gf_limb *row;
    int rc;
    chain_init(C);
    if (k == 1) {
        const uint32_t f[2] = {0, 1};
        rc = field_poly(F, p, 1, f);
    } else rc = field_code(F, p, k, code);
    if (rc != GFX_OK) return rc;
    memset(&s, 0, sizeof s);
    if ((rc = enc_parse(text, ENC_AUTO, &s)) != GFX_OK) return rc;
    enc_row_shape(&s, SIZE_STRING_LENGTH, 4, MAP_DIRECT, &r);
    s.m = r.m;
    row = el_new(F, r.n);
    rc = enc_start_row(F, &s, r.n, MAP_DIRECT, row, &si);
    for (uint32_t i = 0; i < r.n && start; i++) start[i] = el_u64(F, EL(F, row, i));
    if (rc == GFX_OK) rc = chain_run(C, F, r.n, row, RULE_INV, 1000000u, true, NULL, NULL);
    if (n_out) *n_out = r.n;
    free(row);
    enc_free(&s);
    return rc;
}

static void t_lit_fixed_points(tctx *T)
{
    static const struct { uint32_t p, k; uint64_t code; const char *name; } FL[] = {
        {2, 1, 0, "GF(2)"}, {97, 1, 0, "GF(97)"}, {97, 2, 10208, "GF(97^2) x^2+8x+23"}, {97, 2, 9963, "GF(97^2) x^2+5x+69"},
        {2, 8, 0x11B, "GF(2^8) 283"}};
    tgroup g;
    tg_begin(&g, T, "U8 the user's row 1,0 (auto -> numbers, n = 2, Direct) is the identity in GF(2), GF(97), GF(97^2) under x^2+8x+23 and "
                    "x^2+5x+69, GF(2^8) under 283: a fixed point (loop 1, one planet); 1,1 is blocked after 0 rounds; in GF(97^2) "
                    "x^2+5x+69 the row 1,2 rings in 8 and 300,1 in 1,176");
    for (size_t i = 0; i < sizeof FL / sizeof FL[0]; i++) {
        gf_field F;
        chain_t C;
        uint64_t st[16];
        uint32_t n = 0;
        int rc = lit_chain(FL[i].p, FL[i].k, FL[i].code, "1,0", &F, &C, st, &n);
        tg_ok(&g, rc == GFX_OK && n == 2 && st[0] == 1 && st[1] == 0, "%s: start [%" PRIu64 " %" PRIu64 "] n %u rc %d", FL[i].name, st[0], st[1], n, rc);
        tg_ok(&g, rc == GFX_OK && C.status == CH_LOOP && C.loop_len == 1 && C.count == 1, "%s 1,0: %s, loop %u, %u planets", FL[i].name,
              chain_status_name(C.status), C.loop_len, C.count);
        chain_free(&C);
        gf_free(&F);
        rc = lit_chain(FL[i].p, FL[i].k, FL[i].code, "1,1", &F, &C, st, &n);
        tg_ok(&g, rc == GFX_OK && C.status == CH_BLOCKED && C.rounds == 0, "%s 1,1: %s after %u", FL[i].name, chain_status_name(C.status), C.rounds);
        chain_free(&C);
        gf_free(&F);
    }
    {
        gf_field F;
        chain_t C;
        uint64_t st[16];
        int rc = lit_chain(97, 2, 9963, "1,2", &F, &C, st, NULL);
        tg_ok(&g, rc == GFX_OK && C.status == CH_LOOP && C.loop_len == 8, "GF(97^2) x^2+5x+69 1,2: %s %u", chain_status_name(C.status), C.loop_len);
        chain_free(&C);
        gf_free(&F);
        rc = lit_chain(97, 2, 9963, "300,1", &F, &C, st, NULL);
        tg_ok(&g, rc == GFX_OK && st[0] == 300 && st[1] == 1 && C.status == CH_LOOP && C.loop_len == 1176, "GF(97^2) x^2+5x+69 300,1: start %" PRIu64
              ", %s %u", st[0], chain_status_name(C.status), C.loop_len);
        chain_free(&C);
        gf_free(&F);
        /* a scalar row is a fixed point too (SPEC 3.2): 5 0 in GF(97^2) */
        rc = lit_chain(97, 2, 10208, "5", &F, &C, st, NULL);
        tg_ok(&g, rc == GFX_OK && st[0] == 5 && st[1] == 0 && C.status == CH_LOOP && C.loop_len == 1, "GF(97^2) 5 (scalar): %s %u",
              chain_status_name(C.status), C.loop_len);
        chain_free(&C);
        gf_free(&F);
    }
    tg_end(&g);
}

static void t_lit_identical(tctx *T)
{
    static const uint64_t V10[2] = {1, 0}, V1201[4] = {1, 2, 0, 1}, V12[2] = {1, 2};
    static const struct { uint32_t p, k, n, count; bool sampled; const uint64_t *v; const char *name; } G[] = {
        {2, 8, 2, 30, false, V10, "GF(2^8), 1 0, all 30 IRRs"}, {3, 4, 4, 18, false, V1201, "GF(3^4), 1 2 0 1, all 18 IRRs"},
        {97, 2, 2, 64, true, V12, "GF(97^2), 1 2, 64 sampled IRRs"}};
    tgroup g;
    tg_begin(&g, T, "U9 identical chains (SPEC 2.6): every row symbol < p makes every solar system run the same chain - batch_run over the IRRs "
                    "of a galaxy gives one result (status, rounds, loop length, zero events, final hash)");
    for (size_t i = 0; i < sizeof G / sizeof G[0]; i++) {
        desc_buf b;
        mgfe_batch_result *res;
        batch_device used = BATCH_GPU;
        uint32_t bad = 0;
        if (!tg_ok(&g, make_desc(&b, G[i].p, G[i].k, G[i].n, RULE_INV, 200000u, G[i].count, G[i].sampled, G[i].v, NULL) && b.d.count == G[i].count,
                   "%s: descriptor", G[i].name)) {
            free_desc(&b);
            continue;
        }
        res = (mgfe_batch_result *)xcalloc(b.d.count, sizeof *res);
        if (tg_ok(&g, batch_run(&b.d, res, BATCH_CPU, NULL, NULL, &used) == GFX_OK, "%s: batch_run", G[i].name)) {
            for (uint32_t j = 1; j < b.d.count; j++)
                if (!results_equal(&res[j], &res[0])) bad++;
            tg_ok(&g, bad == 0, "%s: %u of %u results differ from result 0 (%s %u)", G[i].name, bad, b.d.count,
                  chain_status_name((chain_status)res[0].status), res[0].status == CH_LOOP ? res[0].loop_len : res[0].rounds);
        }
        free(res);
        free_desc(&b);
    }
    tg_end(&g);
}

static void t_lit_numfmt(tctx *T)
{
    uint32_t aes[9], c3[4] = {1, 2, 0, 1};
    char a[64];
    msgbuf mb;
    mb_init(&mb);
    code_to_poly(2, 8, 0x11B, aes);
    for (int pass = 0; pass < 2; pass++) {                    /* the same calls in reverse order: nothing to restore */
        for (int i = 0; i < 3; i++) {
            const int f = pass ? 2 - i : i;
            poly_label_fmt(2, 8, aes, f, a, sizeof a);
            if (strcmp(a, f == GFX_NUMFMT_HEX ? "0x11B" : "283")) mb_add(&mb, "AES in format %d = \"%s\"", f, a);
            poly_label_fmt(3, 3, c3, f, a, sizeof a);
            if (strcmp(a, "34")) mb_add(&mb, "x^3+2x+1 in format %d = \"%s\"", f, a);
        }
        poly_label(2, 8, aes, a, sizeof a);
        if (strcmp(a, "283")) mb_add(&mb, "poly_label(AES) = \"%s\" (want the decimal default 283)", a);
    }
    _Static_assert(GFX_NUMFMT_DEC == 0 && GFX_NUMFMT_HEX == 1 && GFX_NUMFMT_POLY == 2, "the gf_format styles");
    t_check(T, mb.bad == 0, "U10 number format, stateless: poly_label(AES) = 283; poly_label_fmt 283 / 0x11B / 283 (dec / hex / poly); "
            "x^3+2x+1 over GF(3) is 34 in all three; reverse order gives the same%s", mb.s);
}

static void t_lit_insights(tctx *T)
{
    gf_field F;
    chain_t C;
    symbols s;
    start_info si;
    gf_limb *row;
    insights I;
    msgbuf mb;
    bool fixed = false, constants = false, spread = false;
    mb_init(&mb);
    memset(&I, 0, sizeof I);
    memset(&s, 0, sizeof s);
    field_code(&F, 97, 2, 9963);
    enc_parse("1,0", ENC_AUTO, &s);
    row = el_new(&F, 2);
    chain_init(&C);
    if (enc_start_row(&F, &s, 2, MAP_DIRECT, row, &si) == GFX_OK && chain_run(&C, &F, 2, row, RULE_INV, 1000u, true, NULL, NULL) == GFX_OK) {
        insight_solar(&C, &si, NULL, NULL, NULL, NULL, &I);
        for (size_t i = 0; i < I.n; i++) {
            if (!strncmp(I.v[i].text, "Fixed point", 11)) fixed = true;
            if (strstr(I.v[i].text, "constants of GF(97)")) constants = true;
            if (strstr(I.v[i].text, "Spread") || strstr(I.v[i].text, "spread")) spread = true;
        }
    } else mb_add(&mb, "chain of 1,0 in GF(97^2)");
    if (!fixed) mb_add(&mb, "no insight starts with \"Fixed point\"");
    if (!constants) mb_add(&mb, "no constants insight");
    if (spread) mb_add(&mb, "an insight mentions Spread");
    insights_free(&I);
    chain_free(&C);
    free(row);
    enc_free(&s);
    gf_free(&F);
    t_check(T, mb.bad == 0, "U11 insight wording: a ring of 1 starts with \"Fixed point\"; the constants insight (1,0 in GF(97^2)) names "
            "GF(97) and has no Spread tip%s", mb.s);
}

static void t_lit_fit_helpers(tctx *T)
{
    uint32_t total = 0, fp[5], fk[5], c;
    enc_fit_help h;
    msgbuf mb;
    mb_init(&mb);
    c = enc_fit_count(65536, 300, MAP_DIRECT, &total, fp, fk, 5);
    if (c != 6556 || total != 6635) mb_add(&mb, "65536 / 300: %u of %u (want 6,556 of 6,635)", c, total);
    if (fp[0] != 307 || fp[1] != 311 || fp[2] != 313 || fp[3] != 317 || fp[4] != 331 || fk[0] != 1 || fk[4] != 1)
        mb_add(&mb, "first fields %u %u %u %u %u", fp[0], fp[1], fp[2], fp[3], fp[4]);
    if ((c = enc_fit_count(65536, 70000, MAP_DIRECT, &total, NULL, NULL, 0)) != 0 || total != 6635) mb_add(&mb, "65536 / 70000: %u", c);
    if ((c = enc_fit_count(512, 300, MAP_DIRECT, &total, NULL, NULL, 0)) != 38 || total != 117) mb_add(&mb, "512 / 300: %u of %u", c, total);
    if ((c = enc_fit_count(65536, 255, MAP_SPREAD, &total, NULL, NULL, 0)) != 6488) mb_add(&mb, "spread 255: %u (want 6,488)", c);
    if ((c = enc_fit_count(65536, 1, MAP_DIRECT, NULL, NULL, NULL, 0)) != 6635) mb_add(&mb, "65536 / 1: %u", c);
    if ((c = enc_fit_count(65536, 8364, MAP_DIRECT, NULL, NULL, NULL, 0)) != 5538) mb_add(&mb, "65536 / 8364: %u (want 5,538)", c);
    if ((c = enc_fit_count(65536, 60000, MAP_DIRECT, NULL, NULL, NULL, 0)) != 487) mb_add(&mb, "65536 / 60000: %u (want 487)", c);
    if ((c = enc_fit_count(131072, 70000, MAP_DIRECT, &total, NULL, NULL, 0)) != 5339 || total != 12370) mb_add(&mb, "131072 / 70000: %u of %u", c, total);
    c = enc_fit_count(16, 0, MAP_DIRECT, &total, fp, fk, 5);
    if (c != 10 || fp[0] != 2 || fp[1] != 3 || fp[2] != 2 || fk[2] != 2 || fp[3] != 5 || fp[4] != 7)
        mb_add(&mb, "q <= 16: %u, first %u^%u %u^%u %u^%u", c, fp[0], fk[0], fp[1], fk[1], fp[2], fk[2]);
    if (enc_fit_count((uint64_t)ENC_FIT_MAX_Q + 1u, 0, MAP_DIRECT, &total, NULL, NULL, 0) != 0 || total != 0) mb_add(&mb, "max_q above 2^24 accepted");
    if (!enc_fit_any(65536, 65535, MAP_DIRECT)) mb_add(&mb, "fit_any 65535");
    if (enc_fit_any(65536, 65536, MAP_DIRECT)) mb_add(&mb, "fit_any 65536");
    if (enc_fit_any(36, 32, MAP_DIRECT)) mb_add(&mb, "fit_any (36, 32): no prime power in 33..36");
    if (!enc_fit_any(37, 32, MAP_DIRECT)) mb_add(&mb, "fit_any (37, 32)");
    if (!enc_fit_any(64, 61, MAP_DIRECT)) mb_add(&mb, "fit_any (64, 61): 64 = 2^6");
    if (enc_fit_any(64, 61, MAP_SPREAD)) mb_add(&mb, "fit_any spread (64, 61): no prime in 62..64");
    enc_fit_suggest(70000, 65536, &h);
    if (h.raise_max_q != 131072 || h.prime_p != 70001 || h.pow2_k != 17) mb_add(&mb, "suggest 70000: %" PRIu64 " %u %u", h.raise_max_q, h.prime_p, h.pow2_k);
    enc_fit_suggest(600, 512, &h);
    if (h.raise_max_q != 1024 || h.prime_p != 601 || h.pow2_k != 10) mb_add(&mb, "suggest 600: %" PRIu64 " %u %u", h.raise_max_q, h.prime_p, h.pow2_k);
    enc_fit_suggest(UINT64_MAX - 1u, 65536, &h);
    if (h.raise_max_q != 0 || h.prime_p != 0 || h.pow2_k != 64) mb_add(&mb, "suggest 2^64 - 2: %" PRIu64 " %u %u", h.raise_max_q, h.prime_p, h.pow2_k);
    enc_fit_suggest(1000, 65536, &h);
    if (h.raise_max_q != 0) mb_add(&mb, "suggest 1000 in 65536 raises to %" PRIu64, h.raise_max_q);
    if (!T->quick) {
        /* the seed panel's warning for an Extend beyond 2^20 names these galaxy counts without a sieve
           (app_panels_seed.c prime_powers_pow2): they must stay what enc_fit_count counts */
        static const uint32_t PP[4] = { 155921u, 296347u, 564688u, 1078555u };
        for (uint32_t k = 21; k <= 24; k++)
            if (enc_fit_count((uint64_t)1 << k, 0, MAP_DIRECT, &total, NULL, NULL, 0) != PP[k - 21] || total != PP[k - 21])
                mb_add(&mb, "2^%u: %u prime powers (the seed panel says %u)", k, total, PP[k - 21]);
    }
    t_check(T, mb.bad == 0, "U19 fit helpers: enc_fit_count 6,556 of 6,635 for 300 (first GF(307) GF(311) GF(313) GF(317) GF(331)), 0 for "
            "70000, 38 of 117 at 512, 6,488 for spread 255, 5,339 of 12,370 at 131,072; 155,921 / 296,347 / 564,688 / 1,078,555 prime "
            "powers up to 2^21 .. 2^24; enc_fit_any; enc_fit_suggest {131072, 70001, 17}, {1024, 601, 10}, {0, 0, 64}%s", mb.s);
}

static void t_lit_cancel(tctx *T)
{
    static const char *const W[] = {"THE", "THERE", "HERE", "CANCEL", "WORD", "SEARCH", "STREAM"};
    dict *D = dict_new();
    dict_hits h0, h1, h2;
    uint64_t rng = 3301, L = 200000, i;
    char *text = (char *)xcalloc((size_t)L + 1, 1);
    volatile int flag = 1, clear = 0;
    msgbuf mb;
    mb_init(&mb);
    memset(&h0, 0, sizeof h0);
    memset(&h1, 0, sizeof h1);
    memset(&h2, 0, sizeof h2);
    for (size_t w = 0; w < sizeof W / sizeof W[0]; w++) dict_add_word(D, W[w], LANG_EN);
    dict_build(D);
    for (i = 0; i < L; i++) text[i] = (char)('A' + gfx_rand_below(&rng, 8));   /* 8 letters: many short words */
    memcpy(text + 1000, "THERE", 5);
    if (dict_search_ex(D, text, L, false, 3, LANGMASK_ALL, &h1, &flag) != GFX_ERR_CANCELLED || h1.n != 0)
        mb_add(&mb, "flag set: rc not cancelled or %zu hits kept", h1.n);
    if (dict_search(D, text, L, true, 3, LANGMASK_ALL, &h0) != GFX_OK || h0.n == 0) mb_add(&mb, "dict_search found nothing");
    dict_hits_free(&h1);
    if (dict_search_ex(D, text, L, true, 3, LANGMASK_ALL, &h1, NULL) != GFX_OK || h1.n != h0.n ||
        (h0.n && memcmp(h0.v, h1.v, h0.n * sizeof *h0.v) != 0))
        mb_add(&mb, "dict_search_ex(NULL) differs: %zu / %zu hits", h1.n, h0.n);
    if (dict_search_ex(D, text, L, true, 3, LANGMASK_ALL, &h2, &clear) != GFX_OK || h2.n != h0.n ||
        (h0.n && memcmp(h0.v, h2.v, h0.n * sizeof *h0.v) != 0))
        mb_add(&mb, "dict_search_ex(flag clear) differs: %zu / %zu hits", h2.n, h0.n);
    {
        /* hits appended to a list are kept when a later search is cancelled */
        const size_t before = h2.n;
        if (dict_search_ex(D, text, L, false, 3, LANGMASK_ALL, &h2, &flag) != GFX_ERR_CANCELLED || h2.n != before)
            mb_add(&mb, "cancelled append changed the list (%zu -> %zu)", before, h2.n);
    }
    {
        xstream X;
        dict_stats st;
        memset(&X, 0, sizeof X);
        X.text = text;
        X.text_len = L;
        X.cyclic = false;
        insight_stream_stats_ex(&X, D, 3, LANGMASK_ALL, &h0, 4, 1, &st, &flag);
        if (!st.cancelled) mb_add(&mb, "insight_stream_stats_ex with the flag set: not marked cancelled");
        dict_stats_compute_ex(D, text, L, false, 3, LANGMASK_ALL, &h0, 4, 1, &st, &flag);
        if (!st.cancelled) mb_add(&mb, "dict_stats_compute_ex with the flag set: not marked cancelled");
        {
            dict_stats a, b;
            dict_stats_compute(D, text, L, true, 3, LANGMASK_ALL, &h0, 3, 7, &a);
            dict_stats_compute_ex(D, text, L, true, 3, LANGMASK_ALL, &h0, 3, 7, &b, &clear);
            if (a.cancelled || b.cancelled || a.observed_total != b.observed_total || a.shuffles != b.shuffles || a.shuffle_mean != b.shuffle_mean ||
                a.shuffle_sd != b.shuffle_sd)
                mb_add(&mb, "dict_stats_compute_ex(flag clear) differs from dict_stats_compute");
        }
    }
    dict_hits_free(&h0);
    dict_hits_free(&h1);
    dict_hits_free(&h2);
    dict_free(D);
    free(text);
    t_check(T, mb.bad == 0, "U20 cancellable word search: dict_search_ex with the flag set returns GFX_ERR_CANCELLED and keeps no hits; with "
            "NULL or a clear flag it equals dict_search (200,000 letters, parallel path); insight_stream_stats_ex / dict_stats_compute_ex "
            "with the flag set mark their stats cancelled%s", mb.s);
}

static void sec_literal(tctx *T)
{
    t_lit_encodings(T);
    t_lit_shape_fit(T);
    t_lit_fixed_points(T);
    t_lit_identical(T);
    t_lit_numfmt(T);
    t_lit_insights(T);
    t_lit_fit_helpers(T);
    t_lit_cancel(T);
}

/* ================================================================================================
 * main
 * ================================================================================================ */

typedef void (*sec_fn)(tctx *T);

static void usage(void)
{
    printf("usage: mgfe_tests [--quick] [--data DIR] [--only LIST] [--verbose]\n"
           "  --quick      skip slow checks (long chains, big sweeps, GPU batches)\n"
           "  --data DIR   word lists for the dictionary tests (default: <exe dir>data)\n"
           "  --only LIST  comma-separated sections: fields, chains, props, encode, dict, batch, literal\n"
           "exit code = number of failed checks\n");
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        sec_fn fn;
        const char *title;
    } SEC[] = {{"fields", sec_fields, "1. fields and polynomials"},
               {"chains", sec_chains, "2. chains: SPEC 11 fixtures and research oracles"},
               {"props", sec_props, "3. random properties"},
               {"encode", sec_encode, "4. encodings, starting rows, numerology, streams"},
               {"dict", sec_dict, "5. dictionary, Aho-Corasick, statistics"},
               {"batch", sec_batch, "6. batch: summaries, CPU threads, GPU"},
               {"literal", sec_literal, "7. literal rows: encodings, row shape, fit rule, fixed points, identical chains, number format"}};
    tctx T;
    double t_all;
    memset(&T, 0, sizeof T);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--quick")) T.quick = true;
        else if (!strcmp(argv[i], "--verbose") || !strcmp(argv[i], "-v")) T.verbose = true;
        else if (!strcmp(argv[i], "--data") && i + 1 < argc) snprintf(T.data_dir, sizeof T.data_dir, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--only") && i + 1 < argc) T.only = argv[++i];
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage();
            return 0;
        } else {
            fprintf(stderr, "mgfe_tests: unknown argument \"%s\"\n", argv[i]);
            usage();
            return 1;
        }
    }
    if (!T.data_dir[0]) snprintf(T.data_dir, sizeof T.data_dir, "%sdata", gfx_exe_dir());
    {   /* drop a trailing separator so "<dir>/words_en.txt" is well formed */
        size_t l = strlen(T.data_dir);
        while (l > 1 && (T.data_dir[l - 1] == '/' || T.data_dir[l - 1] == '\\')) T.data_dir[--l] = 0;
    }
    printf("MGFE core tests, version %s%s, data %s, %u logical processors\n", MGFE_VERSION_STR, T.quick ? " (--quick)" : "", T.data_dir, gfx_cpu_count());
    t_all = gfx_now();
    for (size_t i = 0; i < sizeof SEC / sizeof SEC[0]; i++) {
        double t0;
        int f0 = T.fail;
        if (T.only && !strstr(T.only, SEC[i].name)) continue;
        T.section = SEC[i].name;
        printf("\n== %s ==\n", SEC[i].title);
        fflush(stdout);
        t0 = gfx_now();
        SEC[i].fn(&T);
        printf("== %s: %d failed, %.1f s ==\n", SEC[i].name, T.fail - f0, gfx_now() - t0);
    }
    T.section = "main";
    printf("\nSUMMARY: %d passed, %d failed, %d skipped (%.1f s)\n", T.pass, T.fail, T.skip, gfx_now() - t_all);
    return T.fail;
}
