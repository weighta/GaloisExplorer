/* numerology.c - traditional numerology values of a text (interpretive, SPEC 7.5). Part of the Multi-Galois Field
 * Explorer (MGFE).
 *
 * Letters are read exactly as the letter encodings read them (enc_parse with A0Z25): A..Z in either case, umlauts
 * and sharp s as AE OE UE SS (each counts as two letters), everything else ignored.
 *   simple       A1Z26 sum (A = 1 .. Z = 26)
 *   pythagorean  A..I = 1..9, J..R = 1..9, S..Z = 1..8, i.e. (letter index mod 9) + 1
 *   chaldean     A1 B2 C3 D4 E5 F8 G3 H5 I1 J1 K2 L3 M4 N5 O7 P8 Q1 R2 S3 T4 U6 V6 W6 X5 Y1 Z7 (SPEC 2.1)
 *   vowels_pyth / consonants_pyth   Pythagorean sums of the vowels A E I O U ("soul urge") and of all other letters
 *                ("personality"); Y counts as a consonant.
 *   gematria_primus   sum of the rune primes of the runic reading of the text (enc_parse with ENC_RUNES: rune glyphs
 *                and the same greedy Latin transliteration as the runes encoding).
 * Roots use numerology_reduce, which keeps the master numbers 11, 22 and 33.
 *
 * Thread safety: no global state.
 */
#include "numerology.h"
#include "encode.h"

#include <string.h>

static const uint8_t CHALDEAN[26] = {1, 2, 3, 4, 5, 8, 3, 5, 1, 1, 2, 3, 4, 5, 7, 8, 1, 2, 3, 4, 6, 6, 6, 5, 1, 7};

static uint64_t digit_sum(uint64_t v)
{
    uint64_t s = 0;
    while (v) {
        s += v % 10u;
        v /= 10u;
    }
    return s;
}

bool numerology_is_master(uint64_t v) { return v == 11u || v == 22u || v == 33u; }

uint32_t numerology_digital_root(uint64_t v) { return v == 0 ? 0u : (uint32_t)(1u + (v - 1u) % 9u); }

uint32_t numerology_reduce(uint64_t v)
{
    /* add the digits until one digit or a master number remains (29 -> 11 stops at 11) */
    while (v > 9u && !numerology_is_master(v)) v = digit_sum(v);
    return (uint32_t)v;
}

const char *numerology_keyword(uint32_t n)
{
    switch (n) {
    case 1: return "independence, beginnings";
    case 2: return "partnership, balance";
    case 3: return "expression, creativity";
    case 4: return "structure, foundation";
    case 5: return "change, freedom";
    case 6: return "harmony, responsibility";
    case 7: return "introspection, mystery";
    case 8: return "power, abundance";
    case 9: return "completion, compassion";
    case 11: return "intuition, illumination";
    case 22: return "master builder";
    case 33: return "master teacher";
    default: return "";
    }
}

void numerology_of_text(const char *utf8, numerology_values *out)
{
    symbols s;
    uint32_t i;
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!utf8) utf8 = "";

    if (enc_parse(utf8, ENC_A0Z25, &s) == GFX_OK) {
        for (i = 0; i < s.m; i++) {
            const uint32_t c = (uint32_t)s.v[i];   /* 0..25 */
            const uint32_t py = c % 9u + 1u;
            out->letters++;
            out->simple += c + 1u;
            out->pythagorean += py;
            out->chaldean += CHALDEAN[c];
            if (c == 0 || c == 4 || c == 8 || c == 14 || c == 20) out->vowels_pyth += py;   /* A E I O U */
            else out->consonants_pyth += py;
        }
    }
    enc_free(&s);

    if (enc_parse(utf8, ENC_RUNES, &s) == GFX_OK)
        for (i = 0; i < s.m; i++) out->gematria_primus += rune_prime((uint32_t)s.v[i]);
    enc_free(&s);

    out->root_simple = numerology_reduce(out->simple);
    out->root_pyth = numerology_reduce(out->pythagorean);
    out->root_chald = numerology_reduce(out->chaldean);
    out->root_vowels = numerology_reduce(out->vowels_pyth);
    out->root_consonants = numerology_reduce(out->consonants_pyth);
    out->root_primus = numerology_reduce(out->gematria_primus);
}
