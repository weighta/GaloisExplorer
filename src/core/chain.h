/* chain.h - the inverse-matrix chain (planets), termination, symmetry copies, roots, J/K. SPEC 3 and 5. */
#ifndef CHAIN_H
#define CHAIN_H

#include "gf.h"

typedef enum {
    RULE_INV = 0,          /* entrywise multiplicative inverse, 0 stays 0 (default; all research) */
    RULE_INV_STRICT = 1,   /* same, but a round whose matrix inverse contains a 0 entry ends the chain */
    RULE_FROB = 2,         /* entrywise x -> x^p */
    RULE_INV_FROB = 3      /* entrywise x -> x^(-p), 0 stays 0 */
} chain_rule;
const char *chain_rule_name(chain_rule r);

typedef enum {
    CH_EMPTY = 0,
    CH_RUNNING,
    CH_BLOCKED,            /* a planet had no inverse; it is the last planet (PL_DEAD) */
    CH_BLOCKED_ZERO,       /* strict rule: the round's inverse contained a 0 entry */
    CH_LOOP,               /* the start came back: a ring */
    CH_CAPPED,             /* planet limit reached */
    CH_CANCELLED
} chain_status;
const char *chain_status_name(chain_status s);

/* planet flags */
#define PL_START     0x01u  /* the input matrix P0 */
#define PL_ZERO_INV  0x02u  /* the round that produced this planet inverted a 0 entry */
#define PL_DEAD      0x04u  /* singular planet that blocks the chain (last planet) */
#define PL_SYMCOPY   0x08u  /* a symmetric copy of the start (scaling x rotation x reflection x multiplier x Frobenius) */
#define PL_ROOT      0x10u  /* first planet of a backward-extended blocked chain */
#define PL_BACKWARD  0x20u  /* planet obtained by walking backwards from the start */

/* g = lambda * Frob^frob * mult_a * rot^rot (applied to the start in that order: Frobenius first,
 * then position multiplier j -> a*j (a = n-1 is the reflection), then rotation right by `rot`, then scaling). */
typedef struct {
    bool     found;
    uint32_t round;        /* first round at which P_round = g * P_0 (0 if !found) */
    uint32_t frob;         /* Frobenius power, 0 <= frob < k */
    uint32_t mult;         /* position multiplier a, gcd(a, n) = 1 (1 = none, n-1 = reflection) */
    uint32_t rot;          /* rotation right by rot places */
    gf_limb  lambda[GF_MAX_K];  /* scaling factor (w limbs used) */
} chain_symcopy;

typedef struct chain_t {
    const gf_field *F;
    uint32_t n;
    chain_rule rule;
    chain_status status;
    uint32_t count;          /* planets stored */
    uint32_t capacity;       /* planets allocated */
    gf_limb *rows;           /* count * n * w limbs: planet i's first row at rows + i*n*w */
    uint8_t *flags;          /* count entries (PL_*) */
    uint32_t start_index;    /* index of P0 within rows (> 0 only after chain_extend_backward) */
    uint32_t rounds;         /* forward rounds completed: BLOCKED -> index of the dead planet relative to P0 */
    uint32_t loop_len;       /* CH_LOOP: L with P_L == P_0 */
    uint32_t back_rounds;    /* planets prepended by chain_extend_backward */
    bool     back_root_found;/* backward walk reached a root (true) or hit its cap (false) */
    uint32_t zero_events;    /* number of PL_ZERO_INV planets */
    chain_symcopy sym;       /* first symmetric copy of the start (forward direction) */
    double   seconds;        /* wall time of chain_run */
} chain_t;

void chain_init(chain_t *C);   /* zero the struct (status CH_EMPTY) */

/* Run forward from start_row (n elements). Planet semantics (SPEC 3.2):
 *   planet 0 = P0 (PL_START); after round r planet r = P_r.
 *   CH_BLOCKED: P_r singular -> stored with PL_DEAD as the last planet; rounds = r; count = r + 1.
 *               A singular start gives count = 1, rounds = 0.
 *   CH_BLOCKED_ZERO (strict rule): the round r inverse contained a 0: P_{r-1} is the last planet; rounds = r - 1.
 *   CH_LOOP: P_L == P0; planets 0..L-1 stored; loop_len = L; rounds = L.
 *   CH_CAPPED: count == max_planets.
 * detect_symmetry: record the first round at which a planet is a symmetric copy of P0 (sets PL_SYMCOPY).
 * cancel: if non-NULL and becomes nonzero, stops with CH_CANCELLED (planets so far are kept).
 * progress: if non-NULL, updated with the current planet count (relaxed writes).
 * Non-injective rules (RULE_FROB in odd characteristic is still injective; all four rules are injective)
 * -> loop detection compares with P0 only (SPEC 3.2 theorem). Returns GFX_OK or an error code. */
int chain_run(chain_t *C, const gf_field *F, uint32_t n, const gf_limb *start_row, chain_rule rule,
              uint32_t max_planets, bool detect_symmetry, volatile const int *cancel, volatile uint32_t *progress);

/* Walk backwards from P0 (R^-1 = I o E for RULE_INV) and prepend planets until the root is found
 * (its entrywise inverse is singular; flag PL_ROOT) or max_back planets were added. Only for
 * CH_BLOCKED / CH_CAPPED chains of RULE_INV or RULE_INV_STRICT (loops have no root): otherwise
 * returns GFX_ERR_UNSUPPORTED. Updates start_index, back_rounds, back_root_found. */
int chain_extend_backward(chain_t *C, uint32_t max_back, volatile const int *cancel);

static inline const gf_limb *chain_row(const chain_t *C, uint32_t i) {
    return C->rows + (size_t)i * C->n * C->F->w;
}
/* the intermediate inverse A = I(planet i) as a first row (the "inverse" shown in the inspector).
 * false if planet i is singular. */
bool chain_planet_inverse(const chain_t *C, uint32_t i, gf_limb *inv_row);
void chain_free(chain_t *C);

/* is b = g * a for some g in the symmetry group (SPEC 3.5)? Fills *out (found=false if not). */
bool chain_sym_relation(const gf_field *F, uint32_t n, const gf_limb *a, const gf_limb *b, chain_symcopy *out);

/* J, K invariants for 4x4 over GF(2^k) (SPEC 5.1). Returns false when undefined
 * (p != 2, n != 4, c0^c2 == 0 or c1^c3 == 0). Any output pointer may be NULL. */
bool jk_compute(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *J, gf_limb *K, gf_limb *R, gf_limb *u);

#endif
