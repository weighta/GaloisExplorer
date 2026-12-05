/* mat.h - dense n x n matrices over a field, circulant fast paths, 2x2 minors. SPEC 2.4 and 4.3.
 * Entries are stored row-major; each entry is F->w limbs. n <= MAT_MAX_N. */
#ifndef MAT_H
#define MAT_H

#include "gf.h"

typedef struct { const gf_field *F; uint32_t n; gf_limb *e; } gf_mat;

int  mat_init(gf_mat *M, const gf_field *F, uint32_t n);     /* allocates zeroed storage */
void mat_free(gf_mat *M);
static inline gf_limb *mat_at(const gf_mat *M, uint32_t i, uint32_t j) {
    return M->e + ((size_t)i * M->n + j) * M->F->w;
}
void mat_copy(gf_mat *dst, const gf_mat *src);                /* same F and n */
void mat_set_identity(gf_mat *M);
/* circulant: M[i][j] = row[(j - i) mod n] (row = n elements, n*w limbs) */
void mat_set_circulant(gf_mat *M, const gf_limb *row);
bool mat_is_circulant(const gf_mat *M);
void mat_mul(const gf_mat *A, const gf_mat *B, gf_mat *C);    /* C = A*B, C must not alias A or B */
bool mat_equal(const gf_mat *A, const gf_mat *B);
/* determinant by Gaussian elimination; returns false (and det = 0) when singular */
bool mat_det(const gf_mat *M, gf_limb *det);
/* inverse by Gauss-Jordan; returns false when singular (inv contents then unspecified) */
bool mat_inverse(const gf_mat *M, gf_mat *inv);

/* --- 2x2 minors (MICRO extrapolation, SPEC 4.3) --- */
uint32_t mat_minor2_count(uint32_t n);                         /* C(n,2)^2 */
/* all 2x2 minors in the documented order: row pairs (r1<r2) lexicographic outer, column pairs inner */
void mat_minors2(const gf_mat *M, gf_limb *out /* count * w limbs */);
/* index -> (r1, r2, c1, c2) */
void mat_minor2_index(uint32_t n, uint32_t idx, uint32_t *r1, uint32_t *r2, uint32_t *c1, uint32_t *c2);

/* --- circulant fast paths on first rows (no gf_mat needed). Scratch sizes in limbs. --- */
/* scratch for circ_inverse_row / circ_det: CIRC_SCRATCH_LIMBS(n, w) */
#define CIRC_SCRATCH_LIMBS(n, w) ((size_t)(n) * (2u * (n) + 4u) * (w))
/* inverse of the circulant with first row `row`, written as its first row. false if singular. */
bool circ_inverse_row(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *inv_row, gf_limb *scratch);
bool circ_det(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *det, gf_limb *scratch);
/* first row of C(a)C(b): out_j = sum_k a_k b_{(j-k) mod n} (SPEC 2.4); out must not alias a or b */
void circ_mul_row(const gf_field *F, uint32_t n, const gf_limb *a, const gf_limb *b, gf_limb *out);
/* all 2x2 minors of the circulant with first row `row` (same order as mat_minors2) */
void circ_minors2(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *out);

#endif
