/* extrap.h - the three extrapolation streams and their letter forms. SPEC 4 and 7.1. */
#ifndef EXTRAP_H
#define EXTRAP_H

#include "chain.h"

typedef enum { XS_ROW = 0, XS_DET = 1, XS_MICRO = 2, XS_COUNT = 3 } xs_kind;
const char *xs_name(xs_kind k);        /* "Matrix Inverse (rows)", "Macro Determinant", "Micro Determinant" */

typedef enum { LET_MOD26 = 0, LET_MOD26_A1 = 1, LET_RUNES29 = 2, LET_COUNT = 3 } letter_mode;
const char *letter_mode_name(letter_mode m);

typedef struct {
    xs_kind kind;
    letter_mode lmode;
    const gf_field *F;
    uint32_t n;
    uint32_t per_planet;     /* n, 1, or C(n,2)^2 */
    uint32_t first_planet;   /* chain planet index of the first planet covered (normally 0) */
    uint32_t planets;        /* planets covered */
    uint64_t length;         /* planets * per_planet values */
    gf_limb *values;         /* length * w limbs, or NULL if not kept */
    char    *text;           /* letters, text_len chars, NUL-terminated ('A'..'Z', '.' for mod26-a1 zero) */
    uint64_t text_len;
    uint64_t *text_src;      /* runes29 only: value index of each letter (NULL when letters map 1:1) */
    bool cyclic;             /* chain is a loop: searches may wrap around */
} xstream;

/* Build a stream for chain planets [first, first+count) (count = 0 means all planets).
 * keep_values: store field elements (memory: length * w * 4 bytes); letters are always stored.
 * Returns GFX_OK, GFX_ERR_NOMEM or GFX_ERR_CANCELLED. */
int  xstream_build(xstream *S, const chain_t *C, xs_kind kind, letter_mode lm, uint32_t first, uint32_t count,
                   bool keep_values, volatile const int *cancel);
void xstream_free(xstream *S);
/* text position -> (planet index in the chain, slot within the planet's values) */
void xstream_locate(const xstream *S, uint64_t text_pos, uint32_t *planet, uint32_t *slot);
/* runes29 (text_src set): does the letter window [pos, pos + len) start and end on rune boundaries, i.e. cut no rune's
 * transliteration (OE D EA: "OEDE" ends inside EA)? Cyclic streams wrap. Always true when letters map 1:1 to values.
 * A runic reader takes whole runes, so word hits and their expected counts use only such windows (SPEC 7.4). */
bool xstream_window_aligned(const xstream *S, uint64_t pos, uint64_t len);

/* one-planet helpers (inspector) */
void extrap_det_of_row(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *det);
void extrap_micro_of_row(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *out /* C(n,2)^2 * w */);
/* letters of one element (mod26: 1 char; runes29: 1-3 chars). Returns chars written (buf NUL-terminated). */
int  extrap_letters(const gf_field *F, const gf_limb *a, letter_mode lm, char *buf, size_t n);

#endif
