/* poly.h - polynomials over GF(p): irreducibility, counting, enumeration, sampling, naming. SPEC 1.4-1.6.
 * Coefficient arrays are indexed by power (f[0] = constant term). A monic polynomial of degree k has k+1
 * coefficients with f[k] == 1. p is prime, 2 <= p < 2^32. Degrees up to GF_MAX_K. */
#ifndef POLY_H
#define POLY_H

#include "gfx_common.h"

/* Rabin's test (SPEC 1.6). f must be monic of degree k >= 1. Degree-1 polynomials are irreducible. */
bool poly_is_irreducible(uint32_t p, uint32_t k, const uint32_t *f);

/* Number of monic irreducibles of degree k over GF(p) (SPEC 1.5).
 * Always sets *log10_count (if non-NULL). Returns true and sets *exact (if non-NULL) when it fits in 64 bits. */
bool poly_count_irreducible(uint32_t p, uint32_t k, uint64_t *exact, double *log10_count);

/* Exhaustive enumeration of monic irreducibles of degree k in increasing integer-code order
 * (code = sum f_i p^i including the leading term; for p = 2 the familiar 0x11B < 0x11D < ...).
 * For k == 1 the iterator yields exactly one polynomial, f = x ({0, 1}) (SPEC 1.2 convention). */
typedef struct {
    uint32_t p, k;
    uint32_t cur[GF_MAX_K + 1];
    bool started, done;
} poly_iter;
void poly_iter_init(poly_iter *it, uint32_t p, uint32_t k);
bool poly_iter_next(poly_iter *it, uint32_t *f_out /* k+1 */);  /* false when exhausted */

/* Deterministic sampling for huge spaces: successive distinct-with-high-probability monic irreducibles,
 * from random monic candidates seeded by (p, k, seed). Same seed -> same sequence on every machine. */
typedef struct { uint32_t p, k; uint64_t state; uint64_t tries; } poly_sampler;
void poly_sampler_init(poly_sampler *s, uint32_t p, uint32_t k, uint64_t seed);
bool poly_sampler_next(poly_sampler *s, uint32_t *f_out /* k+1 */);  /* false only on internal failure */
/* The next candidate of the same sequence WITHOUT the irreducibility test (added for the app's parallel, cancellable
 * listing): poly_sampler_next returns exactly the candidates of this sequence that pass poly_is_irreducible, in order.
 * False when the candidate space is exhausted. */
bool poly_sampler_candidate(poly_sampler *s, uint32_t *cand /* k+1 */);

/* "x^8 + x^4 + x^3 + x + 1", "x^3 + 2x + 1", "x" (k == 1 convention). Always NUL-terminates. */
void poly_format(uint32_t p, uint32_t k, const uint32_t *f, char *buf, size_t n);
/* integer code including the leading term, if it fits in 64 bits */
bool poly_code_u64(uint32_t p, uint32_t k, const uint32_t *f, uint64_t *code);
/* Short label in the number format fmt (GFX_NUMFMT_*, gfx_common.h): DEC the decimal integer code ("283"); HEX "0x11B"
 * for p == 2 and decimal for odd p (a base-p code written in hex means nothing); POLY the decimal code (labels are
 * codes; the polynomial is the form text, poly_format). A code that does not fit 64 bits gets the hash label
 * "f#1A2B3C4D" in every format. Pure (no state). Always NUL-terminates. */
void poly_label_fmt(uint32_t p, uint32_t k, const uint32_t *f, int fmt, char *buf, size_t n);
/* poly_label_fmt(..., GFX_NUMFMT_DEC, ...): decimal codes are the default (AES = 283; poly_parse reads 283 and 0x11B) */
void poly_label(uint32_t p, uint32_t k, const uint32_t *f, char *buf, size_t n);
/* parse "0x11B", "283", "x^8+x^4+x^3+x+1", "x^3 + 2x + 1", "1,2,0,1" (constant first) into f (k+1 coeffs).
 * Returns GFX_OK and sets *k_out, or an error. */
int  poly_parse(uint32_t p, const char *text, uint32_t *f, uint32_t *k_out);

/* Primitive test (x generates the multiplicative group). *known = false when p^k - 1 cannot be factored
 * within 64 bits; then the return value is meaningless. */
bool poly_is_primitive(uint32_t p, uint32_t k, const uint32_t *f, bool *known);
/* number of nonzero coefficients (weight) */
uint32_t poly_weight(uint32_t k, const uint32_t *f);
/* reciprocal polynomial made monic (x^k f(1/x) / f(0)); f(0) must be nonzero */
void poly_reciprocal(uint32_t p, uint32_t k, const uint32_t *f, uint32_t *out);

/* ---- low-level arithmetic mod a monic polynomial (used by gf.c for GF_POLY and by the tests) ----
 * All arrays have length k (residues of degree < k) unless stated. Scratch must hold 2k limbs. */
void polymod_mul(uint32_t p, uint32_t k, const uint32_t *f, const uint32_t *a, const uint32_t *b,
                 uint32_t *out, uint64_t *scratch /* 2k */);
/* inverse of a nonzero residue a mod irreducible f by extended Euclid; returns false if a == 0 */
bool polymod_inv(uint32_t p, uint32_t k, const uint32_t *f, const uint32_t *a, uint32_t *out);
/* u32 helpers modulo a 32-bit prime */
static inline uint32_t gfp_add(uint32_t a, uint32_t b, uint32_t p) { uint64_t s = (uint64_t)a + b; return (uint32_t)(s >= p ? s - p : s); }
static inline uint32_t gfp_sub(uint32_t a, uint32_t b, uint32_t p) { return a >= b ? a - b : (uint32_t)((uint64_t)a + p - b); }
static inline uint32_t gfp_mul(uint32_t a, uint32_t b, uint32_t p) { return (uint32_t)(((uint64_t)a * b) % p); }
uint32_t gfp_inv(uint32_t a, uint32_t p);   /* a != 0 */

#endif
