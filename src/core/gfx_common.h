/* gfx_common.h - shared limits, error codes and small number-theory utilities.
 * Part of the Multi-Galois Field Explorer (MGFE). See docs/SPEC.md. Pure C11, no platform dependencies. */
#ifndef GFX_COMMON_H
#define GFX_COMMON_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define MGFE_VERSION_STR "0.1.0"

#define GF_MAX_K        128u          /* maximum extension degree k */
#define MAT_MAX_N       16u           /* maximum matrix size n */
#define GF_TABLE_MAX_Q  (1u << 20)    /* k >= 2 fields with q <= this use log/antilog tables (SPEC 1.7) */
#define GF_PRIME_TABLE_MAX (1u << 20) /* prime fields with p <= this get an inverse table */

typedef uint32_t gf_limb;             /* one 32-bit limb of a field element */

typedef enum {
    GFX_OK = 0,
    GFX_ERR_ARG = -1,          /* invalid argument */
    GFX_ERR_NOMEM = -2,
    GFX_ERR_NOT_PRIME = -3,    /* p is not prime */
    GFX_ERR_REDUCIBLE = -4,    /* modulus is not irreducible / not monic / wrong degree */
    GFX_ERR_RANGE = -5,        /* value outside the supported range */
    GFX_ERR_SINGULAR = -6,
    GFX_ERR_CANCELLED = -7,
    GFX_ERR_IO = -8,
    GFX_ERR_UNSUPPORTED = -9,  /* e.g. no GPU backend */
    GFX_ERR_PARSE = -10
} gfx_err;

const char *gfx_err_str(int err);

/* ---------- 64-bit number theory (implemented in gfx_common.c) ---------- */
uint64_t gfx_mulmod_u64(uint64_t a, uint64_t b, uint64_t m);   /* exact (128-bit intermediate) */
uint64_t gfx_powmod_u64(uint64_t a, uint64_t e, uint64_t m);
bool     gfx_is_prime_u64(uint64_t n);                         /* deterministic Miller-Rabin */
/* p^k if it fits in 64 bits: returns true and sets *out; else false */
bool     gfx_ipow_u64(uint64_t p, uint32_t k, uint64_t *out);
/* Factor n (n >= 2) into primes using trial division + Pollard rho (Brent).
 * Writes distinct primes to primes[] and exponents to exps[], returns the count (<= 64). */
uint32_t gfx_factor_u64(uint64_t n, uint64_t *primes, uint32_t *exps);
/* Moebius function and divisors for small n (n <= 2^32) */
int      gfx_moebius_u32(uint32_t n);
uint32_t gfx_divisors_u32(uint32_t n, uint32_t *out, uint32_t max_out); /* ascending */
uint64_t gfx_gcd_u64(uint64_t a, uint64_t b);

/* ---------- deterministic PRNG ---------- */
static inline uint64_t gfx_splitmix64(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
/* uniform integer in [0, bound) without modulo bias (bound >= 1) */
uint64_t gfx_rand_below(uint64_t *state, uint64_t bound);

/* FNV-1a style 64-bit hash helpers */
static inline uint64_t gfx_hash_mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0x100000001B3ull;
}

/* ---------- small formatting helpers ---------- */
/* format a double count like 1.52e139 or 4,080 into buf (always NUL-terminated) */
void gfx_format_count(double log10_value, uint64_t exact, bool exact_valid, char *buf, size_t n);

/* Number format of math values (field elements, matrix entries, polynomial codes): the gf_format styles 0, 1, 2.
 * Constants only - the core keeps no format state; every caller passes the format it wants (poly_label_fmt,
 * gf_format, universe_settings.numfmt, mgfe_cli --fmt). Decimal is the default everywhere. Counts (galaxies, planets,
 * solar systems, q in captions) are printed with thousands separators (gfx_format_count); math values are plain
 * digits, so they can be copied back into an input. */
enum { GFX_NUMFMT_DEC = 0, GFX_NUMFMT_HEX = 1, GFX_NUMFMT_POLY = 2 };

#endif
