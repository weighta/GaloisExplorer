/* mat.c - dense n x n matrices over GF(p^k), circulant fast paths and 2x2 minors (SPEC 2.4, 4.3).
 * Part of the Multi-Galois Field Explorer (MGFE).
 *
 * Every routine has two implementations:
 *   - single-limb fields (F->w == 1, GF_PRIME and GF_TABLE): plain uint32 arrays and inline arithmetic
 *     (log/antilog tables, Zech logarithms for odd q, Barrett reduction for prime fields);
 *   - multi-limb fields (GF_POLY): the generic gf_* element functions.
 *
 * Circulants.  C(c)[i][j] = c[(j - i) mod n].  The map c -> C(c) is a ring isomorphism from F[t]/(t^n - 1)
 * (c(t) = sum c_j t^j, product = cyclic convolution) onto the circulant matrices, so C(c) is invertible iff c(t)
 * is a unit, the inverse is again a circulant, and det C(c) = prod_{w^n = 1} c(w) = Res(t^n - 1, c(t)).
 * circ_inverse_row therefore only needs the first row d of the inverse.  d is the unique solution of
 * d^T C(c) = e_0^T, i.e. A d = e_0 with A = C(c)^T, A[j][m] = c[(j - m) mod n]: one n x (n+1) Gauss elimination
 * (about n^3/3 products) instead of Gauss-Jordan on the n x 2n augmented matrix (about n^3).
 * For n <= 4 closed forms are used (identical results, far fewer operations):
 *   n = 2:  c^-1 = (c0 - c1 t) / (c0^2 - c1^2)
 *   n = 3:  c^-1 = e / det,  e = (c0^2 - c1 c2, c2^2 - c0 c1, c1^2 - c0 c2),  det = c0 e0 + c1 e2 + c2 e1
 *   n = 4:  with s'(t) = c(-t):  c(t) c(-t) = A + B t^2,  A = c0^2 + c2^2 - 2 c1 c3,  B = 2 c0 c2 - c1^2 - c3^2,
 *           (A + B t^2)(A - B t^2) = A^2 - B^2 = D = det C(c)   (t^4 = 1),  so  c^-1 = c(-t) (A - B t^2) / D.
 *           In characteristic 2 this is c^3 / sigma^4 with sigma = c0 + c1 + c2 + c3 (D = (A + B)^2 = sigma^4).
 *
 * No function here allocates on the hot paths: circ_inverse_row / circ_det work in the caller's scratch
 * (CIRC_SCRATCH_LIMBS).  mat_det / mat_inverse / circ_minors2 use the stack for small sizes and malloc otherwise.
 * Nothing is global; all functions are thread-safe on distinct outputs (the field is only read).
 */
#include "mat.h"

#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64) || defined(_M_ARM64)) && !defined(_M_ARM64EC)
#include <intrin.h>
#define MAT_HAVE_UMULH 1
#else
#define MAT_HAVE_UMULH 0
#endif

#define EL(base, i, w) ((base) + (size_t)(i) * (w))
#define STACK_LIMBS 4096u   /* working copies up to 16 KB live on the stack, larger ones are malloc'ed */

/* ================================================================================================
 * single-limb arithmetic
 * ============================================================================================== */

enum { FK_BIN = 0, FK_ODD = 1, FK_PRIME = 2 };

typedef struct {
    int kind;                  /* FK_BIN: GF_TABLE, p = 2;  FK_ODD: GF_TABLE, p > 2;  FK_PRIME: GF_PRIME */
    uint32_t p;
    uint32_t qm1;              /* tables: q - 1 */
    uint32_t half;             /* FK_ODD: (q - 1) / 2 = log(-1) */
    const uint32_t *ex, *lg, *zh, *iv;
    uint64_t bm;               /* FK_PRIME: Barrett constant floor((2^64 - 1) / p) */
    const gf_field *F;
} ff1;

static void ff1_setup(ff1 *f, const gf_field *F)
{
    f->F = F;
    f->p = F->p;
    f->iv = F->inv_tab;
    if (F->kind == GF_TABLE) {
        f->kind = (F->p == 2) ? FK_BIN : FK_ODD;
        f->qm1 = (uint32_t)F->q - 1u;
        f->half = f->qm1 / 2u;
        f->ex = F->exp_tab;
        f->lg = F->log_tab;
        f->zh = F->zech_tab;
        f->bm = 0;
    } else {
        f->kind = FK_PRIME;
        f->qm1 = F->p - 1u;
        f->half = 0;
        f->ex = f->lg = f->zh = NULL;
        f->bm = UINT64_MAX / F->p;
    }
}

static inline uint64_t ff_umulh(uint64_t a, uint64_t b)
{
#if MAT_HAVE_UMULH
    return __umulh(a, b);
#else
    const uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    const uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    const uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
#endif
}

/* a*b mod p for a, b < p < 2^32.  x = a*b < 2^64; with m = floor((2^64-1)/p) the Barrett quotient
 * floor(x*m / 2^64) is at most floor(x/p) and at least floor(x/p) - 2 (x < p^2 < 2^64), so the remainder
 * needs at most two corrections. */
static inline uint32_t ff_mulmod(const ff1 *f, uint32_t a, uint32_t b)
{
    const uint64_t x = (uint64_t)a * b;
    uint64_t r = x - ff_umulh(x, f->bm) * f->p;
    if (r >= f->p) r -= f->p;
    if (r >= f->p) r -= f->p;
    return (uint32_t)r;
}

/* odd q: a + g^lb (lb < q-1) via the Zech logarithm  g^la + g^lb = g^la (1 + g^(lb - la)) */
static inline uint32_t ff_zadd_log(const ff1 *f, uint32_t a, uint32_t lb)
{
    uint32_t la, d, z;
    if (a == 0) return f->ex[lb];
    la = f->lg[a];
    d = (lb >= la) ? lb - la : lb + f->qm1 - la;
    z = f->zh[d];
    if (z == UINT32_MAX) return 0;          /* g^lb = -a */
    return f->ex[la + z];                   /* la + z < 2(q-1): the exp table is doubled */
}

static inline uint32_t ff_mul(const ff1 *f, uint32_t a, uint32_t b)
{
    if (f->kind == FK_PRIME) return ff_mulmod(f, a, b);
    if (a == 0 || b == 0) return 0;
    return f->ex[f->lg[a] + f->lg[b]];
}

static inline uint32_t ff_add(const ff1 *f, uint32_t a, uint32_t b)
{
    if (f->kind == FK_BIN) return a ^ b;
    if (f->kind == FK_ODD) return b ? ff_zadd_log(f, a, f->lg[b]) : a;
    {
        const uint64_t s = (uint64_t)a + b;
        return (uint32_t)(s >= f->p ? s - f->p : s);
    }
}

/* log(-g^l) = l + (q-1)/2 mod (q-1) for odd q */
static inline uint32_t ff_neglog(const ff1 *f, uint32_t l)
{
    l += f->half;
    return l >= f->qm1 ? l - f->qm1 : l;
}

static inline uint32_t ff_neg(const ff1 *f, uint32_t a)
{
    if (f->kind == FK_BIN || a == 0) return a;
    if (f->kind == FK_ODD) return f->ex[f->lg[a] + f->half];
    return f->p - a;
}

static inline uint32_t ff_sub(const ff1 *f, uint32_t a, uint32_t b)
{
    if (f->kind == FK_BIN) return a ^ b;
    if (f->kind == FK_ODD) return b ? ff_zadd_log(f, a, ff_neglog(f, f->lg[b])) : a;
    return a >= b ? a - b : (uint32_t)((uint64_t)a + f->p - b);
}

/* a + x*y */
static inline uint32_t ff_addmul(const ff1 *f, uint32_t a, uint32_t x, uint32_t y)
{
    if (f->kind == FK_PRIME) {
        const uint64_t s = (uint64_t)a + ff_mulmod(f, x, y);
        return (uint32_t)(s >= f->p ? s - f->p : s);
    }
    if (x == 0 || y == 0) return a;
    if (f->kind == FK_BIN) return a ^ f->ex[f->lg[x] + f->lg[y]];
    {
        uint32_t l = f->lg[x] + f->lg[y];
        if (l >= f->qm1) l -= f->qm1;
        return ff_zadd_log(f, a, l);
    }
}

/* a - x*y */
static inline uint32_t ff_submul(const ff1 *f, uint32_t a, uint32_t x, uint32_t y)
{
    if (f->kind == FK_PRIME) {
        const uint32_t m = ff_mulmod(f, x, y);
        return a >= m ? a - m : (uint32_t)((uint64_t)a + f->p - m);
    }
    if (x == 0 || y == 0) return a;
    if (f->kind == FK_BIN) return a ^ f->ex[f->lg[x] + f->lg[y]];
    {
        uint32_t l = f->lg[x] + f->lg[y] + f->half;   /* < 2.5 (q-1) */
        if (l >= f->qm1) l -= f->qm1;
        if (l >= f->qm1) l -= f->qm1;
        return ff_zadd_log(f, a, l);
    }
}

static inline uint32_t ff_inv(const ff1 *f, uint32_t a)
{
    if (f->iv) return f->iv[a];               /* inv_tab[0] = 0 */
    return gf1_inv_slow(f->F, a);             /* prime fields above GF_PRIME_TABLE_MAX: extended Euclid, 0 -> 0 */
}

/* ================================================================================================
 * small helpers
 * ============================================================================================== */

static inline uint32_t pair_count(uint32_t n) { return n * (n - 1u) / 2u; }

/* x mod n for 0 <= x < 2n (circulant index differences j + n - i): no division */
static inline uint32_t dmod(uint32_t x, uint32_t n) { return x >= n ? x - n : x; }

/* k-th pair (i < j) in lexicographic order (0,1),(0,2),...,(0,n-1),(1,2),... */
static void pair_of_index(uint32_t n, uint32_t k, uint32_t *i, uint32_t *j)
{
    uint32_t a = 0;
    while (a + 1u < n && k >= n - 1u - a) {
        k -= n - 1u - a;
        a++;
    }
    *i = a;
    *j = a + 1u + k;
}

static bool gen_is_zero(const gf_limb *a, uint32_t w)
{
    uint32_t i;
    for (i = 0; i < w; i++)
        if (a[i]) return false;
    return true;
}

/* working buffer: the stack array when it is large enough, else malloc (NULL on failure) */
static gf_limb *work_get(gf_limb *stackbuf, size_t stack_limbs, size_t limbs)
{
    if (limbs <= stack_limbs) return stackbuf;
    return (gf_limb *)malloc(limbs * sizeof(gf_limb));
}

static void work_put(gf_limb *stackbuf, gf_limb *p)
{
    if (p && p != stackbuf) free(p);
}

/* ================================================================================================
 * dense matrices
 * ============================================================================================== */

int mat_init(gf_mat *M, const gf_field *F, uint32_t n)
{
    if (!M) return GFX_ERR_ARG;
    M->F = F;
    M->n = n;
    M->e = NULL;
    if (!F || F->w == 0) return GFX_ERR_ARG;
    if (n == 0 || n > MAT_MAX_N) return GFX_ERR_RANGE;
    M->e = (gf_limb *)calloc((size_t)n * n * F->w, sizeof(gf_limb));
    return M->e ? GFX_OK : GFX_ERR_NOMEM;
}

void mat_free(gf_mat *M)
{
    if (!M) return;
    free(M->e);
    M->e = NULL;
}

void mat_copy(gf_mat *dst, const gf_mat *src)
{
    if (!dst || !src || dst->e == src->e) return;
    memcpy(dst->e, src->e, (size_t)src->n * src->n * src->F->w * sizeof(gf_limb));
}

void mat_set_identity(gf_mat *M)
{
    const uint32_t n = M->n, w = M->F->w;
    uint32_t i;
    memset(M->e, 0, (size_t)n * n * w * sizeof(gf_limb));
    for (i = 0; i < n; i++) mat_at(M, i, i)[0] = 1;
}

void mat_set_circulant(gf_mat *M, const gf_limb *row)
{
    const uint32_t n = M->n, w = M->F->w;
    uint32_t i, j;
    for (i = 0; i < n; i++)
        for (j = 0; j < n; j++) memcpy(mat_at(M, i, j), EL(row, dmod(j + n - i, n), w), w * sizeof(gf_limb));
}

bool mat_is_circulant(const gf_mat *M)
{
    const uint32_t n = M->n, w = M->F->w;
    uint32_t i, j;
    for (i = 1; i < n; i++)
        for (j = 0; j < n; j++)
            if (memcmp(mat_at(M, i, j), mat_at(M, 0, dmod(j + n - i, n)), w * sizeof(gf_limb)) != 0) return false;
    return true;
}

void mat_mul(const gf_mat *A, const gf_mat *B, gf_mat *C)
{
    const gf_field *F = A->F;
    const uint32_t n = A->n, w = F->w;
    uint32_t i, j, k;
    if (w == 1) {
        ff1 f;
        ff1_setup(&f, F);
        for (i = 0; i < n; i++)
            for (j = 0; j < n; j++) {
                uint32_t s = 0;
                for (k = 0; k < n; k++) s = ff_addmul(&f, s, A->e[i * n + k], B->e[k * n + j]);
                C->e[i * n + j] = s;
            }
        return;
    }
    {
        gf_limb t[GF_MAX_K];
        for (i = 0; i < n; i++)
            for (j = 0; j < n; j++) {
                gf_limb *s = mat_at(C, i, j);
                gf_set_zero(F, s);
                for (k = 0; k < n; k++) {
                    gf_mul(F, t, mat_at(A, i, k), mat_at(B, k, j));
                    gf_add(F, s, s, t);
                }
            }
    }
}

bool mat_equal(const gf_mat *A, const gf_mat *B)
{
    if (!A || !B || A->n != B->n || !A->F || !B->F || A->F->w != B->F->w) return false;
    if (A->F != B->F && (A->F->p != B->F->p || A->F->k != B->F->k ||
                         memcmp(A->F->irr, B->F->irr, sizeof(uint32_t) * (A->F->k + 1u)) != 0))
        return false;
    return memcmp(A->e, B->e, (size_t)A->n * A->n * A->F->w * sizeof(gf_limb)) == 0;   /* canonical storage */
}

/* determinant of the n x n matrix in S (destroyed), single-limb fields: Gaussian elimination with the
 * first nonzero pivot; every row swap flips the sign (irrelevant in characteristic 2). */
static uint32_t det1_inplace(const ff1 *f, uint32_t n, uint32_t *S)
{
    uint32_t det = 1, col, r, j;
    bool neg = false;
    for (col = 0; col < n; col++) {
        uint32_t *pr, pinv;
        for (r = col; r < n && S[r * n + col] == 0; r++) {}
        if (r == n) return 0;
        if (r != col) {
            for (j = col; j < n; j++) {
                const uint32_t t = S[r * n + j];
                S[r * n + j] = S[col * n + j];
                S[col * n + j] = t;
            }
            neg = !neg;
        }
        pr = S + col * n;
        det = ff_mul(f, det, pr[col]);
        pinv = ff_inv(f, pr[col]);
        for (r = col + 1; r < n; r++) {
            uint32_t *rr = S + r * n, fct;
            if (rr[col] == 0) continue;
            fct = ff_mul(f, rr[col], pinv);
            for (j = col + 1; j < n; j++) rr[j] = ff_submul(f, rr[j], fct, pr[j]);
        }
    }
    return neg ? ff_neg(f, det) : det;
}

/* generic version: S holds n*n elements followed by 3 temporaries; result in det */
static void detg_inplace(const gf_field *F, uint32_t n, gf_limb *S, gf_limb *det)
{
    const uint32_t w = F->w;
    gf_limb *pinv = EL(S, (size_t)n * n, w), *fct = pinv + w, *t = fct + w;
    uint32_t col, r, j;
    bool neg = false;
    gf_set_one(F, det);
    for (col = 0; col < n; col++) {
        gf_limb *pp;
        for (r = col; r < n && gen_is_zero(EL(S, r * n + col, w), w); r++) {}
        if (r == n) {
            gf_set_zero(F, det);
            return;
        }
        if (r != col) {
            for (j = col; j < n; j++) {
                gf_limb *a = EL(S, r * n + j, w), *b = EL(S, col * n + j, w);
                memcpy(t, a, w * sizeof(gf_limb));
                memcpy(a, b, w * sizeof(gf_limb));
                memcpy(b, t, w * sizeof(gf_limb));
            }
            neg = !neg;
        }
        pp = EL(S, col * n + col, w);
        gf_mul(F, det, det, pp);
        gf_inv(F, pinv, pp);
        for (r = col + 1; r < n; r++) {
            gf_limb *x = EL(S, r * n + col, w);
            if (gen_is_zero(x, w)) continue;
            gf_mul(F, fct, x, pinv);
            for (j = col + 1; j < n; j++) {
                gf_mul(F, t, fct, EL(S, col * n + j, w));
                gf_sub(F, EL(S, r * n + j, w), EL(S, r * n + j, w), t);
            }
        }
    }
    if (neg) gf_neg(F, det, det);
}

bool mat_det(const gf_mat *M, gf_limb *det)
{
    const gf_field *F = M->F;
    const uint32_t n = M->n, w = F->w;
    gf_limb sbuf[STACK_LIMBS];
    gf_limb *S;
    if (w == 1) {
        ff1 f;
        S = work_get(sbuf, STACK_LIMBS, (size_t)n * n);
        if (!S) {
            det[0] = 0;
            return false;       /* out of memory (n*n limbs): reported as singular */
        }
        ff1_setup(&f, F);
        memcpy(S, M->e, (size_t)n * n * sizeof(gf_limb));
        det[0] = det1_inplace(&f, n, S);
        work_put(sbuf, S);
        return det[0] != 0;
    }
    S = work_get(sbuf, STACK_LIMBS, ((size_t)n * n + 3u) * w);
    if (!S) {
        gf_set_zero(F, det);
        return false;
    }
    memcpy(S, M->e, (size_t)n * n * w * sizeof(gf_limb));
    detg_inplace(F, n, S, det);
    work_put(sbuf, S);
    return !gen_is_zero(det, w);
}

/* Gauss-Jordan on [L | R], L = copy of M, R = inv (starts as the identity) */
bool mat_inverse(const gf_mat *M, gf_mat *inv)
{
    const gf_field *F = M->F;
    const uint32_t n = M->n, w = F->w;
    gf_limb sbuf[STACK_LIMBS];
    gf_limb *L;
    uint32_t col, r, j;
    bool ok = true;

    L = work_get(sbuf, STACK_LIMBS, ((size_t)n * n + 3u) * w);
    if (!L) return false;
    memcpy(L, M->e, (size_t)n * n * w * sizeof(gf_limb));    /* before touching inv: inv may alias M */
    mat_set_identity(inv);
    if (w == 1) {
        ff1 f;
        uint32_t *R = inv->e;
        ff1_setup(&f, F);
        for (col = 0; col < n && ok; col++) {
            uint32_t pinv, *lp, *rp;
            for (r = col; r < n && L[r * n + col] == 0; r++) {}
            if (r == n) {
                ok = false;
                break;
            }
            if (r != col) {
                for (j = 0; j < n; j++) {
                    uint32_t t = L[r * n + j];
                    L[r * n + j] = L[col * n + j];
                    L[col * n + j] = t;
                    t = R[r * n + j];
                    R[r * n + j] = R[col * n + j];
                    R[col * n + j] = t;
                }
            }
            lp = L + col * n;
            rp = R + col * n;
            pinv = ff_inv(&f, lp[col]);
            for (j = 0; j < n; j++) {
                lp[j] = ff_mul(&f, lp[j], pinv);
                rp[j] = ff_mul(&f, rp[j], pinv);
            }
            for (r = 0; r < n; r++) {
                const uint32_t x = L[r * n + col];
                if (r == col || x == 0) continue;
                for (j = 0; j < n; j++) {
                    L[r * n + j] = ff_submul(&f, L[r * n + j], x, lp[j]);
                    R[r * n + j] = ff_submul(&f, R[r * n + j], x, rp[j]);
                }
            }
        }
    } else {
        gf_limb *pinv = EL(L, (size_t)n * n, w), *x = pinv + w, *t = x + w;
        for (col = 0; col < n && ok; col++) {
            for (r = col; r < n && gen_is_zero(EL(L, r * n + col, w), w); r++) {}
            if (r == n) {
                ok = false;
                break;
            }
            if (r != col) {
                for (j = 0; j < n; j++) {
                    gf_limb *a = EL(L, r * n + j, w), *b = EL(L, col * n + j, w);
                    memcpy(t, a, w * sizeof(gf_limb));
                    memcpy(a, b, w * sizeof(gf_limb));
                    memcpy(b, t, w * sizeof(gf_limb));
                    a = mat_at(inv, r, j);
                    b = mat_at(inv, col, j);
                    memcpy(t, a, w * sizeof(gf_limb));
                    memcpy(a, b, w * sizeof(gf_limb));
                    memcpy(b, t, w * sizeof(gf_limb));
                }
            }
            gf_inv(F, pinv, EL(L, col * n + col, w));
            for (j = 0; j < n; j++) {
                gf_mul(F, EL(L, col * n + j, w), EL(L, col * n + j, w), pinv);
                gf_mul(F, mat_at(inv, col, j), mat_at(inv, col, j), pinv);
            }
            for (r = 0; r < n; r++) {
                if (r == col || gen_is_zero(EL(L, r * n + col, w), w)) continue;
                memcpy(x, EL(L, r * n + col, w), w * sizeof(gf_limb));
                for (j = 0; j < n; j++) {
                    gf_mul(F, t, x, EL(L, col * n + j, w));
                    gf_sub(F, EL(L, r * n + j, w), EL(L, r * n + j, w), t);
                    gf_mul(F, t, x, mat_at(inv, col, j));
                    gf_sub(F, mat_at(inv, r, j), mat_at(inv, r, j), t);
                }
            }
        }
    }
    work_put(sbuf, L);
    return ok;
}

/* ================================================================================================
 * 2x2 minors (SPEC 4.3): row pairs (r1 < r2) outer, column pairs (c1 < c2) inner, both lexicographic;
 * m = a[r1][c1] a[r2][c2] - a[r1][c2] a[r2][c1].  Count C(n,2)^2 (36 for n = 4).
 * ============================================================================================== */

uint32_t mat_minor2_count(uint32_t n)
{
    const uint32_t c = n >= 2 ? pair_count(n) : 0u;
    return c * c;
}

void mat_minor2_index(uint32_t n, uint32_t idx, uint32_t *r1, uint32_t *r2, uint32_t *c1, uint32_t *c2)
{
    const uint32_t c = n >= 2 ? pair_count(n) : 1u;
    uint32_t a = 0, b = 0, x = 0, y = 0;
    if (n >= 2) {
        pair_of_index(n, (idx / c) % c, &a, &b);
        pair_of_index(n, idx % c, &x, &y);
    }
    if (r1) *r1 = a;
    if (r2) *r2 = b;
    if (c1) *c1 = x;
    if (c2) *c2 = y;
}

void mat_minors2(const gf_mat *M, gf_limb *out)
{
    const gf_field *F = M->F;
    const uint32_t n = M->n, w = F->w;
    uint32_t r1, r2, c1, c2;
    size_t o = 0;
    if (n < 2) return;
    if (w == 1) {
        ff1 f;
        const uint32_t *a = M->e;
        ff1_setup(&f, F);
        for (r1 = 0; r1 < n; r1++)
            for (r2 = r1 + 1; r2 < n; r2++)
                for (c1 = 0; c1 < n; c1++)
                    for (c2 = c1 + 1; c2 < n; c2++)
                        out[o++] = ff_submul(&f, ff_mul(&f, a[r1 * n + c1], a[r2 * n + c2]), a[r1 * n + c2], a[r2 * n + c1]);
        return;
    }
    {
        gf_limb t[GF_MAX_K];
        for (r1 = 0; r1 < n; r1++)
            for (r2 = r1 + 1; r2 < n; r2++)
                for (c1 = 0; c1 < n; c1++)
                    for (c2 = c1 + 1; c2 < n; c2++) {
                        gf_limb *m = EL(out, o++, w);
                        gf_mul(F, m, mat_at(M, r1, c1), mat_at(M, r2, c2));
                        gf_mul(F, t, mat_at(M, r1, c2), mat_at(M, r2, c1));
                        gf_sub(F, m, m, t);
                    }
    }
}

/* ================================================================================================
 * circulant inverse, single-limb fields
 * ============================================================================================== */

/* n >= 5: Gauss elimination on [A | e_0], A[j][m] = c[(j - m) mod n] (A = C(c)^T), then back substitution.
 * Scratch: n(n+1) matrix entries + n pivot inverses. */
static bool cinv1_gauss(const ff1 *f, uint32_t n, const uint32_t *c, uint32_t *d, uint32_t *S)
{
    const uint32_t m = n + 1u;
    uint32_t *piv = S + (size_t)n * m;
    uint32_t i, j, r, col;
    for (j = 0; j < n; j++) {
        uint32_t *row = S + (size_t)j * m;
        for (i = 0; i < n; i++) row[i] = c[dmod(j + n - i, n)];
        row[n] = (j == 0) ? 1u : 0u;
    }
    for (col = 0; col < n; col++) {
        uint32_t *pr, pv;
        for (r = col; r < n && S[(size_t)r * m + col] == 0; r++) {}
        if (r == n) return false;
        if (r != col) {
            uint32_t *a = S + (size_t)r * m, *b = S + (size_t)col * m;
            for (j = col; j <= n; j++) {
                const uint32_t t = a[j];
                a[j] = b[j];
                b[j] = t;
            }
        }
        pr = S + (size_t)col * m;
        pv = ff_inv(f, pr[col]);
        piv[col] = pv;
        for (r = col + 1; r < n; r++) {
            uint32_t *rr = S + (size_t)r * m, fct;
            if (rr[col] == 0) continue;
            fct = ff_mul(f, rr[col], pv);
            for (j = col + 1; j <= n; j++) rr[j] = ff_submul(f, rr[j], fct, pr[j]);
        }
    }
    for (i = n; i-- > 0;) {
        const uint32_t *row = S + (size_t)i * m;
        uint32_t s = row[n];
        for (j = i + 1; j < n; j++) s = ff_submul(f, s, row[j], d[j]);
        d[i] = ff_mul(f, s, piv[i]);
    }
    return true;
}

static bool cinv1(const ff1 *f, uint32_t n, const uint32_t *c, uint32_t *d, uint32_t *S)
{
    switch (n) {
    case 1:
        if (c[0] == 0) return false;
        d[0] = ff_inv(f, c[0]);
        return true;
    case 2: {
        const uint32_t c0 = c[0], c1 = c[1];
        uint32_t D = ff_submul(f, ff_mul(f, c0, c0), c1, c1);        /* c0^2 - c1^2 */
        if (D == 0) return false;
        D = ff_inv(f, D);
        d[0] = ff_mul(f, c0, D);
        d[1] = ff_neg(f, ff_mul(f, c1, D));
        return true;
    }
    case 3: {
        const uint32_t a = c[0], b = c[1], cc = c[2];
        const uint32_t e0 = ff_submul(f, ff_mul(f, a, a), b, cc);     /* a^2 - bc */
        const uint32_t e1 = ff_submul(f, ff_mul(f, cc, cc), a, b);    /* c^2 - ab */
        const uint32_t e2 = ff_submul(f, ff_mul(f, b, b), a, cc);     /* b^2 - ac */
        uint32_t D = ff_addmul(f, ff_addmul(f, ff_mul(f, a, e0), b, e2), cc, e1);
        if (D == 0) return false;
        D = ff_inv(f, D);
        d[0] = ff_mul(f, e0, D);
        d[1] = ff_mul(f, e1, D);
        d[2] = ff_mul(f, e2, D);
        return true;
    }
    case 4: {
        const uint32_t c0 = c[0], c1 = c[1], c2 = c[2], c3 = c[3];
        uint32_t A, B, D;
        if (f->p == 2) {
            /* A = (c0 + c2)^2, B = (c1 + c3)^2, D = (A + B)^2 = sigma^4 */
            const uint32_t e = c0 ^ c2, o = c1 ^ c3;
            if ((e ^ o) == 0) return false;
            A = ff_mul(f, e, e);
            B = ff_mul(f, o, o);
            D = A ^ B;
            D = ff_mul(f, D, D);
        } else {
            uint32_t t;
            A = ff_addmul(f, ff_mul(f, c0, c0), c2, c2);
            t = ff_mul(f, c1, c3);
            A = ff_sub(f, A, ff_add(f, t, t));                      /* c0^2 + c2^2 - 2 c1 c3 */
            t = ff_mul(f, c0, c2);
            B = ff_submul(f, ff_submul(f, ff_add(f, t, t), c1, c1), c3, c3);   /* 2 c0 c2 - c1^2 - c3^2 */
            D = ff_mul(f, ff_sub(f, A, B), ff_add(f, A, B));        /* A^2 - B^2 */
            if (D == 0) return false;
        }
        D = ff_inv(f, D);
        A = ff_mul(f, A, D);
        B = ff_mul(f, B, D);
        d[0] = ff_submul(f, ff_mul(f, c0, A), c2, B);                /* (c0 A - c2 B) / D */
        d[1] = ff_submul(f, ff_mul(f, c3, B), c1, A);                /* (c3 B - c1 A) / D */
        d[2] = ff_submul(f, ff_mul(f, c2, A), c0, B);                /* (c2 A - c0 B) / D */
        d[3] = ff_submul(f, ff_mul(f, c1, B), c3, A);                /* (c1 B - c3 A) / D */
        return true;
    }
    default:
        return cinv1_gauss(f, n, c, d, S);
    }
}

static uint32_t cdet1(const ff1 *f, uint32_t n, const uint32_t *c, uint32_t *S)
{
    uint32_t i, j;
    switch (n) {
    case 1:
        return c[0];
    case 2:
        return ff_submul(f, ff_mul(f, c[0], c[0]), c[1], c[1]);
    case 3: {
        const uint32_t a = c[0], b = c[1], cc = c[2];
        const uint32_t e0 = ff_submul(f, ff_mul(f, a, a), b, cc);
        const uint32_t e1 = ff_submul(f, ff_mul(f, cc, cc), a, b);
        const uint32_t e2 = ff_submul(f, ff_mul(f, b, b), a, cc);
        return ff_addmul(f, ff_addmul(f, ff_mul(f, a, e0), b, e2), cc, e1);   /* a^3 + b^3 + c^3 - 3abc */
    }
    case 4: {
        uint32_t A, B, t;
        if (f->p == 2) {
            const uint32_t s = c[0] ^ c[1] ^ c[2] ^ c[3];
            t = ff_mul(f, s, s);
            return ff_mul(f, t, t);                                 /* sigma^4 (SPEC 4.2) */
        }
        A = ff_addmul(f, ff_mul(f, c[0], c[0]), c[2], c[2]);
        t = ff_mul(f, c[1], c[3]);
        A = ff_sub(f, A, ff_add(f, t, t));
        t = ff_mul(f, c[0], c[2]);
        B = ff_submul(f, ff_submul(f, ff_add(f, t, t), c[1], c[1]), c[3], c[3]);
        return ff_mul(f, ff_sub(f, A, B), ff_add(f, A, B));
    }
    default:
        for (i = 0; i < n; i++)
            for (j = 0; j < n; j++) S[i * n + j] = c[dmod(j + n - i, n)];
        return det1_inplace(f, n, S);
    }
}

/* ================================================================================================
 * circulant inverse, generic (multi-limb) fields
 * ============================================================================================== */

/* Gauss elimination on [A | e_0] (see cinv1_gauss).  Scratch: n(n+1) + n + 2 elements. */
static bool cinvg_gauss(const gf_field *F, uint32_t n, const gf_limb *c, gf_limb *d, gf_limb *S)
{
    const uint32_t w = F->w, m = n + 1u;
    gf_limb *piv = EL(S, (size_t)n * m, w), *fct = EL(piv, n, w), *t = fct + w;
    uint32_t i, j, r, col;
    for (j = 0; j < n; j++) {
        for (i = 0; i < n; i++) memcpy(EL(S, (size_t)j * m + i, w), EL(c, dmod(j + n - i, n), w), w * sizeof(gf_limb));
        if (j == 0) gf_set_one(F, EL(S, n, w));
        else gf_set_zero(F, EL(S, (size_t)j * m + n, w));
    }
    for (col = 0; col < n; col++) {
        for (r = col; r < n && gen_is_zero(EL(S, (size_t)r * m + col, w), w); r++) {}
        if (r == n) return false;
        if (r != col) {
            gf_limb *a = EL(S, (size_t)r * m + col, w), *b = EL(S, (size_t)col * m + col, w);
            const size_t len = (size_t)(m - col) * w;
            for (j = 0; j < len; j++) {
                const gf_limb x = a[j];
                a[j] = b[j];
                b[j] = x;
            }
        }
        gf_inv(F, EL(piv, col, w), EL(S, (size_t)col * m + col, w));
        for (r = col + 1; r < n; r++) {
            gf_limb *x = EL(S, (size_t)r * m + col, w);
            if (gen_is_zero(x, w)) continue;
            gf_mul(F, fct, x, EL(piv, col, w));
            for (j = col + 1; j <= n; j++) {
                gf_mul(F, t, fct, EL(S, (size_t)col * m + j, w));
                gf_sub(F, EL(S, (size_t)r * m + j, w), EL(S, (size_t)r * m + j, w), t);
            }
        }
    }
    for (i = n; i-- > 0;) {
        gf_limb *s = fct;
        memcpy(s, EL(S, (size_t)i * m + n, w), w * sizeof(gf_limb));
        for (j = i + 1; j < n; j++) {
            gf_mul(F, t, EL(S, (size_t)i * m + j, w), EL(d, j, w));
            gf_sub(F, s, s, t);
        }
        gf_mul(F, EL(d, i, w), s, EL(piv, i, w));
    }
    return true;
}

/* n = 4 intermediates (generic): A, B and D = A^2 - B^2 = det.  T needs 2 temporaries. */
static void c4_abd(const gf_field *F, const gf_limb *c, gf_limb *A, gf_limb *B, gf_limb *D, gf_limb *T)
{
    const uint32_t w = F->w;
    const gf_limb *c0 = c, *c1 = c + w, *c2 = c + 2u * w, *c3 = c + 3u * w;
    gf_limb *t1 = T, *t2 = T + w;
    if (F->p == 2) {
        gf_add(F, t1, c0, c2);
        gf_sqr(F, A, t1);                       /* (c0 + c2)^2 */
        gf_add(F, t2, c1, c3);
        gf_sqr(F, B, t2);                       /* (c1 + c3)^2 */
        gf_add(F, t1, A, B);
        gf_sqr(F, D, t1);                       /* sigma^4 */
        return;
    }
    gf_sqr(F, A, c0);
    gf_sqr(F, t1, c2);
    gf_add(F, A, A, t1);
    gf_mul(F, t1, c1, c3);
    gf_add(F, t1, t1, t1);
    gf_sub(F, A, A, t1);                        /* c0^2 + c2^2 - 2 c1 c3 */
    gf_mul(F, B, c0, c2);
    gf_add(F, B, B, B);
    gf_sqr(F, t1, c1);
    gf_sub(F, B, B, t1);
    gf_sqr(F, t1, c3);
    gf_sub(F, B, B, t1);                        /* 2 c0 c2 - c1^2 - c3^2 */
    gf_sub(F, t1, A, B);
    gf_add(F, t2, A, B);
    gf_mul(F, D, t1, t2);                       /* A^2 - B^2 */
}

/* n = 3 intermediates (generic): e0, e1, e2 and det = c0 e0 + c1 e2 + c2 e1.  T needs 1 temporary. */
static void c3_e(const gf_field *F, const gf_limb *c, gf_limb *e, gf_limb *D, gf_limb *T)
{
    const uint32_t w = F->w;
    const gf_limb *a = c, *b = c + w, *cc = c + 2u * w;
    gf_limb *e0 = e, *e1 = e + w, *e2 = e + 2u * w;
    gf_sqr(F, e0, a);
    gf_mul(F, T, b, cc);
    gf_sub(F, e0, e0, T);                       /* a^2 - bc */
    gf_sqr(F, e1, cc);
    gf_mul(F, T, a, b);
    gf_sub(F, e1, e1, T);                       /* c^2 - ab */
    gf_sqr(F, e2, b);
    gf_mul(F, T, a, cc);
    gf_sub(F, e2, e2, T);                       /* b^2 - ac */
    gf_mul(F, D, a, e0);
    gf_mul(F, T, b, e2);
    gf_add(F, D, D, T);
    gf_mul(F, T, cc, e1);
    gf_add(F, D, D, T);
}

static bool cinvg(const gf_field *F, uint32_t n, const gf_limb *c, gf_limb *d, gf_limb *S)
{
    const uint32_t w = F->w;
    switch (n) {
    case 1:
        if (gen_is_zero(c, w)) return false;
        gf_inv(F, d, c);
        return true;
    case 2: {
        gf_limb *D = S, *t = S + w, *o = S + 2u * w;      /* o: 2 outputs (d may alias c) */
        gf_sqr(F, D, c);
        gf_sqr(F, t, c + w);
        gf_sub(F, D, D, t);
        if (gen_is_zero(D, w)) return false;
        gf_inv(F, D, D);
        gf_mul(F, o, c, D);
        gf_mul(F, o + w, c + w, D);
        gf_neg(F, o + w, o + w);
        memcpy(d, o, 2u * w * sizeof(gf_limb));
        return true;
    }
    case 3: {
        gf_limb *e = S, *D = S + 3u * w, *T = S + 4u * w;
        uint32_t j;
        c3_e(F, c, e, D, T);
        if (gen_is_zero(D, w)) return false;
        gf_inv(F, D, D);
        for (j = 0; j < 3; j++) gf_mul(F, EL(d, j, w), EL(e, j, w), D);   /* e is in scratch: aliasing-safe */
        return true;
    }
    case 4: {
        gf_limb *A = S, *B = S + w, *D = S + 2u * w, *T = S + 3u * w, *o = S + 5u * w, *t = S + 9u * w;
        const gf_limb *c0 = c, *c1 = c + w, *c2 = c + 2u * w, *c3 = c + 3u * w;
        c4_abd(F, c, A, B, D, T);
        if (gen_is_zero(D, w)) return false;
        gf_inv(F, D, D);
        gf_mul(F, A, A, D);
        gf_mul(F, B, B, D);
        gf_mul(F, o, c0, A);                    /* d0 = c0 A - c2 B */
        gf_mul(F, t, c2, B);
        gf_sub(F, o, o, t);
        gf_mul(F, o + w, c3, B);                /* d1 = c3 B - c1 A */
        gf_mul(F, t, c1, A);
        gf_sub(F, o + w, o + w, t);
        gf_mul(F, o + 2u * w, c2, A);           /* d2 = c2 A - c0 B */
        gf_mul(F, t, c0, B);
        gf_sub(F, o + 2u * w, o + 2u * w, t);
        gf_mul(F, o + 3u * w, c1, B);           /* d3 = c1 B - c3 A */
        gf_mul(F, t, c3, A);
        gf_sub(F, o + 3u * w, o + 3u * w, t);
        memcpy(d, o, 4u * w * sizeof(gf_limb));
        return true;
    }
    default:
        return cinvg_gauss(F, n, c, d, S);
    }
}

/* ================================================================================================
 * public circulant API
 * ============================================================================================== */

#if defined(_MSC_VER)
#define MAT_NOINLINE __declspec(noinline)
#else
#define MAT_NOINLINE
#endif

/* A caller without scratch (NULL) gets a temporary one: on the stack up to 16 KB, else from the heap (on
 * allocation failure the result is "singular").  Kept out of line so the hot path has no large frame. */
static MAT_NOINLINE bool circ_inverse_row_tmp(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *inv_row)
{
    gf_limb sbuf[STACK_LIMBS];
    gf_limb *S = work_get(sbuf, STACK_LIMBS, CIRC_SCRATCH_LIMBS(n, F->w));
    bool ok;
    if (!S) return false;
    ok = circ_inverse_row(F, n, row, inv_row, S);
    work_put(sbuf, S);
    return ok;
}

static MAT_NOINLINE bool circ_det_tmp(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *det)
{
    gf_limb sbuf[STACK_LIMBS];
    gf_limb *S = work_get(sbuf, STACK_LIMBS, CIRC_SCRATCH_LIMBS(n, F->w));
    bool ok;
    if (!S) {
        gf_set_zero(F, det);
        return false;
    }
    ok = circ_det(F, n, row, det, S);
    work_put(sbuf, S);
    return ok;
}

bool circ_inverse_row(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *inv_row, gf_limb *scratch)
{
    if (!F || !row || !inv_row || n == 0 || n > MAT_MAX_N) return false;
    if (!scratch && (F->w != 1 || n > 4)) return circ_inverse_row_tmp(F, n, row, inv_row);
    if (F->w == 1) {
        ff1 f;
        ff1_setup(&f, F);
        if (n <= 4) {
            uint32_t c[4], d[4];   /* local copies: inv_row may alias row */
            memcpy(c, row, n * sizeof(uint32_t));
            if (!cinv1(&f, n, c, d, scratch)) return false;
            memcpy(inv_row, d, n * sizeof(uint32_t));
            return true;
        }
        return cinv1(&f, n, row, inv_row, scratch);   /* Gauss copies row into the scratch first */
    }
    return cinvg(F, n, row, inv_row, scratch);
}

bool circ_det(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *det, gf_limb *scratch)
{
    if (!F || !row || !det || n == 0 || n > MAT_MAX_N) {
        if (det && F) gf_set_zero(F, det);
        return false;
    }
    if (!scratch && (F->w != 1 || n > 4)) return circ_det_tmp(F, n, row, det);
    if (F->w == 1) {
        ff1 f;
        ff1_setup(&f, F);
        det[0] = cdet1(&f, n, row, scratch);
        return det[0] != 0;
    }
    {
        const uint32_t w = F->w;
        uint32_t i, j;
        switch (n) {
        case 1:
            gf_copy(F, det, row);
            break;
        case 2:
            gf_sqr(F, scratch, row);
            gf_sqr(F, scratch + w, row + w);
            gf_sub(F, det, scratch, scratch + w);
            break;
        case 3:
            c3_e(F, row, scratch, scratch + 3u * w, scratch + 4u * w);
            gf_copy(F, det, scratch + 3u * w);
            break;
        case 4:
            c4_abd(F, row, scratch, scratch + w, scratch + 2u * w, scratch + 3u * w);
            gf_copy(F, det, scratch + 2u * w);
            break;
        default:
            for (i = 0; i < n; i++)
                for (j = 0; j < n; j++) memcpy(EL(scratch, i * n + j, w), EL(row, dmod(j + n - i, n), w), w * sizeof(gf_limb));
            detg_inplace(F, n, scratch, EL(scratch, (size_t)n * n + 3u, w));
            gf_copy(F, det, EL(scratch, (size_t)n * n + 3u, w));
            break;
        }
        return !gen_is_zero(det, w);
    }
}

void circ_mul_row(const gf_field *F, uint32_t n, const gf_limb *a, const gf_limb *b, gf_limb *out)
{
    uint32_t j, k;
    if (!F || n == 0 || n > MAT_MAX_N) return;
    if (F->w == 1) {
        ff1 f;
        ff1_setup(&f, F);
        for (j = 0; j < n; j++) {
            uint32_t s = 0;
            for (k = 0; k <= j; k++) s = ff_addmul(&f, s, a[k], b[j - k]);
            for (; k < n; k++) s = ff_addmul(&f, s, a[k], b[j + n - k]);
            out[j] = s;
        }
        return;
    }
    {
        const uint32_t w = F->w;
        gf_limb t[GF_MAX_K];
        for (j = 0; j < n; j++) {
            gf_limb *s = EL(out, j, w);
            gf_set_zero(F, s);
            for (k = 0; k < n; k++) {
                gf_mul(F, t, EL(a, k, w), EL(b, dmod(j + n - k, n), w));
                gf_add(F, s, s, t);
            }
        }
    }
}

/* Minor (r1, r2; c1, c2) of C(c) is c[c1-r1] c[c2-r2] - c[c2-r1] c[c1-r2] (indices mod n): every minor is a
 * difference of two entries of the symmetric product table P[i][j] = c_i c_j, so n(n+1)/2 products suffice. */
void circ_minors2(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *out)
{
    uint32_t r1, r2, c1, c2, i, j;
    size_t o = 0;
    if (!F || n < 2 || n > MAT_MAX_N) return;
    if (F->w == 1) {
        ff1 f;
        uint32_t P[MAT_MAX_N * MAT_MAX_N];
        ff1_setup(&f, F);
        for (i = 0; i < n; i++)
            for (j = i; j < n; j++) P[i * n + j] = P[j * n + i] = ff_mul(&f, row[i], row[j]);
        for (r1 = 0; r1 < n; r1++)
            for (r2 = r1 + 1; r2 < n; r2++)
                for (c1 = 0; c1 < n; c1++)
                    for (c2 = c1 + 1; c2 < n; c2++) {
                        const uint32_t x = P[(dmod(c1 + n - r1, n)) * n + dmod(c2 + n - r2, n)];
                        const uint32_t y = P[(dmod(c2 + n - r1, n)) * n + dmod(c1 + n - r2, n)];
                        out[o++] = ff_sub(&f, x, y);
                    }
        return;
    }
    {
        const uint32_t w = F->w;
        gf_limb sbuf[STACK_LIMBS];
        gf_limb *P = work_get(sbuf, STACK_LIMBS, (size_t)n * n * w);
        if (P) {
            for (i = 0; i < n; i++)
                for (j = i; j < n; j++) {
                    gf_mul(F, EL(P, i * n + j, w), EL(row, i, w), EL(row, j, w));
                    if (j != i) memcpy(EL(P, j * n + i, w), EL(P, i * n + j, w), w * sizeof(gf_limb));
                }
            for (r1 = 0; r1 < n; r1++)
                for (r2 = r1 + 1; r2 < n; r2++)
                    for (c1 = 0; c1 < n; c1++)
                        for (c2 = c1 + 1; c2 < n; c2++) {
                            const gf_limb *x = EL(P, (dmod(c1 + n - r1, n)) * n + dmod(c2 + n - r2, n), w);
                            const gf_limb *y = EL(P, (dmod(c2 + n - r1, n)) * n + dmod(c1 + n - r2, n), w);
                            gf_sub(F, EL(out, o++, w), x, y);
                        }
            work_put(sbuf, P);
            return;
        }
        {
            /* out of memory for the product table: two products per minor */
            gf_limb t[GF_MAX_K];
            for (r1 = 0; r1 < n; r1++)
                for (r2 = r1 + 1; r2 < n; r2++)
                    for (c1 = 0; c1 < n; c1++)
                        for (c2 = c1 + 1; c2 < n; c2++) {
                            gf_limb *m = EL(out, o++, w);
                            gf_mul(F, m, EL(row, dmod(c1 + n - r1, n), w), EL(row, dmod(c2 + n - r2, n), w));
                            gf_mul(F, t, EL(row, dmod(c2 + n - r1, n), w), EL(row, dmod(c1 + n - r2, n), w));
                            gf_sub(F, m, m, t);
                        }
        }
    }
}
