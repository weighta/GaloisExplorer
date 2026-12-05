/* numerology.h - traditional numerology values (interpretive, SPEC 7.5). */
#ifndef NUMEROLOGY_H
#define NUMEROLOGY_H

#include "gfx_common.h"

typedef struct {
    uint64_t simple;        /* A1Z26 sum */
    uint64_t pythagorean;   /* Pythagorean letter values sum */
    uint64_t chaldean;      /* Chaldean letter values sum */
    uint64_t vowels_pyth;   /* "soul urge": Pythagorean sum of vowels A E I O U */
    uint64_t consonants_pyth; /* "personality": consonants */
    uint64_t gematria_primus; /* sum of rune prime values (runic reading of the text) */
    uint32_t root_simple, root_pyth, root_chald, root_vowels, root_consonants, root_primus;
    uint32_t letters;       /* letters counted */
} numerology_values;

void numerology_of_text(const char *utf8, numerology_values *out);
/* digital root with master numbers kept: 11, 22, 33 are not reduced. 0 -> 0. */
uint32_t numerology_reduce(uint64_t v);
uint32_t numerology_digital_root(uint64_t v);          /* plain digital root (1..9, 0 for 0) */
bool     numerology_is_master(uint64_t v);             /* 11, 22, 33 */
/* traditional one-line keyword for 1..9, 11, 22, 33 ("" otherwise) */
const char *numerology_keyword(uint32_t n);

#endif
