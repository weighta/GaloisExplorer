/* encode.c - input text -> symbols -> starting row in a field (SPEC 2.1 - 2.3). Part of the Multi-Galois Field
 * Explorer (MGFE).
 *
 * Symbols (SPEC 2.1)
 *   The text is UTF-8. Letter encodings (A1Z26, A0Z25, Pythagorean, Chaldean, runes) read the letters A..Z in
 *   either case; the German letters Ä Ö Ü ß (and ẞ, and A/O/U followed by a combining diaeresis U+0308) count as
 *   their transliterations AE OE UE SS, exactly like the dictionary normalisation of SPEC 7.3. Every other code
 *   point is skipped and counted ("skipped N characters" in the note). Invalid UTF-8 bytes count as one skipped
 *   character each.
 *   hex     : hex digits are read in pairs, everything else is a separator; "0x"/"0X" is dropped when it starts a
 *             group. An odd total digit count is an error. Pairs are formed over the whole digit stream (SPEC:
 *             separators ignored); a group with an odd number of digits is reported in the note.
 *   numbers : maximal runs of ASCII digits; anything else separates. B = max + 1 (so numbers must be below
 *             2^64 - 1). No number at all is an error.
 *   runes   : Gematria Primus. A rune glyph (the 29 GP runes of the Runic block U+16A0..U+16F8) gives its index
 *             directly; other Runic code points (variants, punctuation) are skipped. Latin letters are read with
 *             greedy longest match inside runs of letters (any non-letter or a rune glyph ends a run):
 *             ING, then TH EO NG OE AE IA IO EA, then single letters; K -> C, Z -> S (GP pairs C/K, S/Z),
 *             V -> U (the rune is U/V), and Q, which has no rune, -> C. Q and V are reported in the note.
 *   ascii   : the 7-bit code of each character; a character >= U+0080 or an invalid UTF-8 byte is skipped and counted
 *             (n_skipped, the first three in skipped_cp and the note). B = 128.
 *   utf16   : UTF-16 code units: U+0000..U+FFFF is one unit (the code point), U+10000..U+10FFFF a surrogate pair, an
 *             invalid UTF-8 byte 65533 (U+FFFD). Byte order does not matter: the symbols are unit values. B = 65536.
 *   auto    : enc_resolve_auto picks numbers (digits, white space and , ; ( ) [ ] { } | / only) or UTF-8 bytes; the
 *             resolved kind is s->kind, s->requested stays ENC_AUTO.
 *   Empty results are errors for every encoding (GFX_ERR_PARSE with a note), so a symbols list is never empty.
 *
 * Literal rows (SPEC 2.5, enc_row_shape / enc_row_fits / enc_row_structure): with the Direct mapping the row is the
 * first n symbols (never summed), and a galaxy GF(q) holds it iff q > the largest symbol, so every entry of P_0 is
 * literally an input integer. enc_start_row itself keeps SPEC 2.3 (summing and folding) for the API and the research
 * mappings; the cap and the fit rule live above it (universe, mgfe_cli).
 *
 * Starting row (SPEC 2.3, revision 0.2): Direct, Spread, Pack, Auto exactly as specified.
 *   Spread needs k > 1; asked for in a prime field it falls back to Direct (info->used says so, with a note).
 *   Spread fills the n*k coefficient slots coefficient by coefficient (slot j = t*n + i is coefficient t of element
 *   i) with v[(j + floor(j/m)) mod m] mod p. (Revision 0.1 numbered the slots element by element, s = i*k + t; that
 *   index pattern repeats every m^2 slots, so whenever d*k = 0 mod m^2 for a proper divisor d of n, element i+d
 *   equalled element i: E8 B5 FC C2 in GF(3301^40) became the periodic row (a, b, a, b), singular under every IRR.)
 *   Coefficient-major order puts consecutive symbols into different elements; for m >= n every coefficient
 *   position holds n different symbols (n consecutive slots inside one pass get consecutive indices; across a pass
 *   boundary the two runs cannot meet because n <= m), so distinct symbols give distinct elements.
 *   Pack: c = max(1, floor(log q / log B)) is computed exactly in integers (the largest c with B^c <= q), not with
 *   floating point logarithms, so B^c == q gives the intended c. The packed integer sum v_t B^t is built in a small
 *   fixed-size multi-precision number (32-bit limbs) and converted to base p by repeated division; its k lowest
 *   base-p digits are the element. A packed integer >= q (possible only when B > q forces c = 1) therefore wraps
 *   to its value mod q, and `folded` is set.
 *   Structural singularity (every mapping): with a_{i,t} = digit t of element i, the column polynomials
 *   C_t(T) = sum_i a_{i,t} T^i do not depend on the IRR, and the row polynomial is c(T) = sum_t x^t C_t(T). If
 *   G = gcd(T^n - 1, C_0, ..., C_{k-1}) over GF(p) has degree >= 1, G divides c(T) and T^n - 1 under every IRR, so
 *   det C(c) = prod over the n-th roots of unity w of c(w) = 0 in every solar system (`singular`). A row with a
 *   proper period d is the classic case: (T^n - 1)/(T^d - 1) divides every C_t. G is found with at most k gcds of
 *   polynomials of degree <= n over GF(p) (64-bit products, exact for p < 2^32).
 *   Spread repairs such a row (SPEC 2.3): it adds delta to digit t of element e for the first (e, t, delta) in the
 *   order e = 0..n-1, t = 0..k-1, delta = 1..min(p-1, n+1) after which G = 1. Changing column t by delta T^e removes
 *   every factor of the old G (none divides the monomial delta T^e, as T is prime to T^n - 1); a new common factor
 *   g must divide all other columns, and for each such g at most one delta per (e, t) is bad. With prefix and
 *   suffix gcds of the columns each candidate costs one gcd. (Exhaustive model, 8,820 short and repetitive rows
 *   over p in {2, 3, 5, 7, 13, 257, 3301}: the first coefficient with delta <= 2 always sufficed.)
 *   start_info.subfield_degree is the degree of the subfield generated by all entries (after a repair): the lcm of
 *   the entries' degrees (each divides k, so the lcm divides k).
 *
 * Thread safety: no mutable global state; all tables are static const.
 */
#include "encode.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------------------------------
 * names
 * ---------------------------------------------------------------------------------------------- */
static const char *const ENC_NAMES[ENC_COUNT] = {"utf8",  "hex",   "numbers", "a1z26", "a0z25", "pythagorean",
                                                 "chaldean", "runes", "ascii", "utf16", "auto"};

static const char *const ENC_LABELS[ENC_COUNT] = {"UTF-8 bytes", "hex bytes", "numbers", "A1Z26 letters", "A0Z25 letters",
                                                  "Pythagorean", "Chaldean",  "runes",   "ASCII",         "UTF-16 units",
                                                  "auto"};

static const char *const ENC_DESCS[ENC_COUNT] = {
    "UTF-8 bytes of the text (alphabet 256)",
    "hex byte pairs; separators and 0x prefixes are ignored (alphabet 256)",
    "integers separated by any non-digit characters (alphabet = largest + 1)",
    "letters A..Z -> 1..26, umlauts as AE OE UE SS, other characters skipped (alphabet 27)",
    "letters A..Z -> 0..25, umlauts as AE OE UE SS, other characters skipped (alphabet 26)",
    "Pythagorean numerology: A..I = 1..9, J..R = 1..9, S..Z = 1..8 (alphabet 10)",
    "Chaldean numerology: A1 B2 C3 D4 E5 F8 G3 H5 I1 J1 K2 L3 M4 N5 O7 P8 Q1 R2 S3 T4 U6 V6 W6 X5 Y1 Z7 (alphabet 9)",
    "Gematria Primus rune index 0..28 of runes or Latin transliterations, greedy longest match (alphabet 29)",
    "7-bit ASCII codes 0..127; other characters are skipped and counted (alphabet 128)",
    "UTF-16 code units 0..65535; a character above U+FFFF is a surrogate pair (2 symbols); byte order does not matter "
    "(alphabet 65536)",
    "numbers when the text holds only digits, white space and , ; ( ) [ ] { } | /; otherwise UTF-8 bytes"};

const enc_kind ENC_UI_ORDER[ENC_COUNT] = {ENC_AUTO,  ENC_ASCII, ENC_BYTES,       ENC_UTF16,    ENC_NUMBERS, ENC_HEX,
                                          ENC_A1Z26, ENC_A0Z25, ENC_PYTHAGOREAN, ENC_CHALDEAN, ENC_RUNES};

static const char *const MAP_NAMES[4] = {"auto", "direct", "spread", "pack"};

const char *enc_name(enc_kind k) { return (unsigned)k < (unsigned)ENC_COUNT ? ENC_NAMES[k] : "?"; }
const char *enc_label(enc_kind k) { return (unsigned)k < (unsigned)ENC_COUNT ? ENC_LABELS[k] : "?"; }
const char *enc_description(enc_kind k) { return (unsigned)k < (unsigned)ENC_COUNT ? ENC_DESCS[k] : "?"; }
const char *map_name(map_kind m) { return (unsigned)m <= (unsigned)MAP_PACK ? MAP_NAMES[m] : "?"; }

static bool ieq_ascii(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return false;
        if (!x) return true;
    }
}

bool enc_from_name(const char *s, enc_kind *out)
{
    static const struct { const char *alias; enc_kind k; } ALIASES[] = {
        {"bytes", ENC_BYTES}, {"utf-8", ENC_BYTES}, {"utf-16", ENC_UTF16}, {"num", ENC_NUMBERS}};
    uint32_t i;
    if (!s || !out) return false;
    for (i = 0; i < (uint32_t)ENC_COUNT; i++)
        if (ieq_ascii(s, ENC_NAMES[i])) {
            *out = (enc_kind)i;
            return true;
        }
    for (i = 0; i < sizeof ALIASES / sizeof ALIASES[0]; i++)
        if (ieq_ascii(s, ALIASES[i].alias)) {
            *out = ALIASES[i].k;
            return true;
        }
    return false;
}

enc_kind enc_resolve_auto(const char *utf8)
{
    const unsigned char *p = (const unsigned char *)(utf8 ? utf8 : "");
    bool digit = false;
    for (; *p; p++) {
        const unsigned char c = *p;
        if (c >= '0' && c <= '9') {
            digit = true;
            continue;
        }
        switch (c) {
        case ' ': case '\t': case '\r': case '\n':
        case ',': case ';': case '(': case ')': case '[': case ']': case '{': case '}': case '|': case '/':
            continue;
        default:
            return ENC_BYTES;
        }
    }
    return digit ? ENC_NUMBERS : ENC_BYTES;
}

const char *enc_unit(enc_kind k, bool plural)
{
    switch (k) {
    case ENC_NUMBERS: return plural ? "numbers" : "number";
    case ENC_BYTES: case ENC_HEX: return plural ? "bytes" : "byte";
    case ENC_UTF16: return plural ? "code units" : "code unit";
    case ENC_ASCII: return plural ? "characters" : "character";
    case ENC_A1Z26: case ENC_A0Z25: case ENC_PYTHAGOREAN: case ENC_CHALDEAN: return plural ? "letters" : "letter";
    case ENC_RUNES: return plural ? "runes" : "rune";
    default: return plural ? "symbols" : "symbol";
    }
}

/* ------------------------------------------------------------------------------------------------
 * Gematria Primus: the 29 runes in GP order F U TH O R C G W H N I J EO P X S T B E M L NG OE D A AE Y IA EA
 * ---------------------------------------------------------------------------------------------- */
#define RUNE_COUNT 29u

static const char *const RUNE_LATIN[RUNE_COUNT] = {"F", "U",  "TH", "O", "R", "C", "G",  "W",  "H", "N",
                                                   "I", "J",  "EO", "P", "X", "S", "T",  "B",  "E", "M",
                                                   "L", "NG", "OE", "D", "A", "AE", "Y", "IA", "EA"};

/* UTF-8 of the glyphs (fehu, ur, thorn, os, rad, cen, gyfu, wynn, haegl, nyd, is, ger, eoh, peorth, eolhx,
 * sigel, tir, beorc, eh, mann, lagu, ing, ethel, daeg, ac, aesc, yr, ior, ear) */
static const char *const RUNE_GLYPH[RUNE_COUNT] = {
    "\xE1\x9A\xA0", "\xE1\x9A\xA2", "\xE1\x9A\xA6", "\xE1\x9A\xA9", "\xE1\x9A\xB1", "\xE1\x9A\xB3", "\xE1\x9A\xB7",
    "\xE1\x9A\xB9", "\xE1\x9A\xBB", "\xE1\x9A\xBE", "\xE1\x9B\x81", "\xE1\x9B\x84", "\xE1\x9B\x87", "\xE1\x9B\x88",
    "\xE1\x9B\x89", "\xE1\x9B\x8B", "\xE1\x9B\x8F", "\xE1\x9B\x92", "\xE1\x9B\x96", "\xE1\x9B\x97", "\xE1\x9B\x9A",
    "\xE1\x9B\x9D", "\xE1\x9B\x9F", "\xE1\x9B\x9E", "\xE1\x9A\xAA", "\xE1\x9A\xAB", "\xE1\x9A\xA3", "\xE1\x9B\xA1",
    "\xE1\x9B\xA0"};

/* the same glyphs as code points (for decoding) */
static const uint16_t RUNE_CP[RUNE_COUNT] = {0x16A0, 0x16A2, 0x16A6, 0x16A9, 0x16B1, 0x16B3, 0x16B7, 0x16B9, 0x16BB, 0x16BE,
                                             0x16C1, 0x16C4, 0x16C7, 0x16C8, 0x16C9, 0x16CB, 0x16CF, 0x16D2, 0x16D6, 0x16D7,
                                             0x16DA, 0x16DD, 0x16DF, 0x16DE, 0x16AA, 0x16AB, 0x16A3, 0x16E1, 0x16E0};

static const uint32_t RUNE_PRIME[RUNE_COUNT] = {2,  3,  5,  7,  11, 13, 17, 19, 23, 29, 31, 37, 41,  43,  47,
                                                53, 59, 61, 67, 71, 73, 79, 83, 89, 97, 101, 103, 107, 109};

const char *rune_latin(uint32_t idx) { return idx < RUNE_COUNT ? RUNE_LATIN[idx] : "?"; }
const char *rune_glyph_utf8(uint32_t idx) { return idx < RUNE_COUNT ? RUNE_GLYPH[idx] : "?"; }
uint32_t rune_prime(uint32_t idx) { return idx < RUNE_COUNT ? RUNE_PRIME[idx] : 0u; }

/* single Latin letter (A = 0 .. Z = 25) -> rune index. K -> C and Z -> S are the GP pairs C/K and S/Z,
 * V -> U (the rune is U/V); Q has no rune and is read as C (convention of this project, reported in the note). */
static const uint8_t LATIN_RUNE[26] = {24, 17, 5, 23, 18, 0, 6, 8, 10, 11, 5, 20, 19, 9, 3, 13, 5, 4, 15, 16, 1, 1, 7, 14, 26, 15};

/* two-letter transliterations (letters as 0..25) */
static const struct { uint8_t a, b, rune; } RUNE_DIGRAPH[] = {
    {19, 7, 2},   /* TH */
    {4, 14, 12},  /* EO */
    {13, 6, 21},  /* NG */
    {14, 4, 22},  /* OE */
    {0, 4, 25},   /* AE */
    {8, 0, 27},   /* IA */
    {8, 14, 27},  /* IO */
    {4, 0, 28}};  /* EA */

/* Greedy longest match at t[0..avail) (avail >= 1 Latin letters): returns letters consumed, *rune set. */
static uint32_t latin_rune_match(const uint8_t *t, size_t avail, uint32_t *rune)
{
    size_t j;
    if (avail >= 3 && t[0] == 8 && t[1] == 13 && t[2] == 6) { /* ING */
        *rune = 21;
        return 3;
    }
    if (avail >= 2) {
        for (j = 0; j < sizeof RUNE_DIGRAPH / sizeof RUNE_DIGRAPH[0]; j++)
            if (t[0] == RUNE_DIGRAPH[j].a && t[1] == RUNE_DIGRAPH[j].b) {
                *rune = RUNE_DIGRAPH[j].rune;
                return 2;
            }
    }
    *rune = LATIN_RUNE[t[0]];
    return 1;
}

static int rune_of_codepoint(uint32_t cp)
{
    uint32_t r;
    if (cp < 0x16A0 || cp > 0x16F8) return -1;
    for (r = 0; r < RUNE_COUNT; r++)
        if (RUNE_CP[r] == cp) return (int)r;
    return -1;
}

/* ------------------------------------------------------------------------------------------------
 * small helpers
 * ---------------------------------------------------------------------------------------------- */
/* append "; " + formatted text to a fixed note buffer (always NUL-terminated, silently truncated) */
static void note_add(char *note, size_t cap, const char *fmt, ...)
{
    size_t len = strlen(note);
    va_list ap;
    if (len + 3 >= cap) return;
    if (len) {
        note[len++] = ';';
        note[len++] = ' ';
        note[len] = '\0';
    }
    va_start(ap, fmt);
    vsnprintf(note + len, cap - len, fmt, ap);
    va_end(ap);
}

/* Decode one UTF-8 code point at s (s[0] != 0). *nb = bytes consumed (>= 1). Invalid or overlong sequences and
 * surrogates give U+FFFD with *nb = 1. Never reads past a NUL terminator (the continuation tests fail on it). */
static uint32_t utf8_decode(const unsigned char *s, uint32_t *nb)
{
    const uint32_t c = s[0];
    if (c < 0x80) {
        *nb = 1;
        return c;
    }
    if (c >= 0xC2 && c <= 0xDF) {
        if ((s[1] & 0xC0) == 0x80) {
            *nb = 2;
            return ((c & 0x1Fu) << 6) | (s[1] & 0x3Fu);
        }
    } else if (c >= 0xE0 && c <= 0xEF) {
        if ((s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
            const uint32_t cp = ((c & 0x0Fu) << 12) | ((s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
            if (cp >= 0x800 && (cp < 0xD800 || cp > 0xDFFF)) {
                *nb = 3;
                return cp;
            }
        }
    } else if (c >= 0xF0 && c <= 0xF4) {
        if ((s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
            const uint32_t cp = ((c & 0x07u) << 18) | ((s[1] & 0x3Fu) << 12) | ((s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu);
            if (cp >= 0x10000 && cp <= 0x10FFFF) {
                *nb = 4;
                return cp;
            }
        }
    }
    *nb = 1;
    return 0xFFFD;
}

/* ------------------------------------------------------------------------------------------------
 * tokenizer for the letter encodings and runes
 *   token 0..25        Latin letter A..Z
 *   token 64 + r       rune glyph r (runes only)
 *   token TOK_BREAK    a skipped character between letters (runes only: it ends a Latin run)
 * Every code point gives at most as many tokens as it has bytes (an ASCII letter 1, a two-byte umlaut 2, the
 * three-byte capital sharp s 2, a rune glyph 1), so len + 1 tokens always suffice.
 * ---------------------------------------------------------------------------------------------- */
#define TOK_RUNE 64u
#define TOK_BREAK 255u

typedef struct {
    uint8_t *t;
    size_t n;
    uint32_t skipped;   /* code points that are not letters (nor GP rune glyphs when runes are accepted) */
    uint32_t translit;  /* umlauts / sharp s / combining diaeresis read as two letters */
} tokbuf;

static int tokenize(const char *utf8, size_t len, bool runes, tokbuf *T)
{
    const unsigned char *s = (const unsigned char *)utf8;
    uint32_t prev = 0;   /* previous code point (upper case for ASCII letters) */
    memset(T, 0, sizeof *T);
    T->t = (uint8_t *)malloc(len + 1);
    if (!T->t) return GFX_ERR_NOMEM;
    while (*s) {
        uint32_t nb, cp = utf8_decode(s, &nb);
        int r;
        s += nb;
        if (cp >= 'a' && cp <= 'z') cp -= 32u;
        if (cp >= 'A' && cp <= 'Z') {
            T->t[T->n++] = (uint8_t)(cp - 'A');
            prev = cp;
            continue;
        }
        switch (cp) {
        case 0xC4: case 0xE4:      /* Ä ä -> AE */
            T->t[T->n++] = 0;
            T->t[T->n++] = 4;
            T->translit++;
            prev = cp;
            continue;
        case 0xD6: case 0xF6:      /* Ö ö -> OE */
            T->t[T->n++] = 14;
            T->t[T->n++] = 4;
            T->translit++;
            prev = cp;
            continue;
        case 0xDC: case 0xFC:      /* Ü ü -> UE */
            T->t[T->n++] = 20;
            T->t[T->n++] = 4;
            T->translit++;
            prev = cp;
            continue;
        case 0xDF: case 0x1E9E:    /* ß ẞ -> SS */
            T->t[T->n++] = 18;
            T->t[T->n++] = 18;
            T->translit++;
            prev = cp;
            continue;
        default:
            break;
        }
        if (cp == 0x0308 && (prev == 'A' || prev == 'O' || prev == 'U')) {
            /* decomposed umlaut (A + combining diaeresis): the E of the transliteration */
            T->t[T->n++] = 4;
            T->translit++;
            prev = cp;
            continue;
        }
        prev = cp;
        r = runes ? rune_of_codepoint(cp) : -1;
        if (r >= 0) {
            T->t[T->n++] = (uint8_t)(TOK_RUNE + (uint32_t)r);
            continue;
        }
        T->skipped++;
        if (runes && T->n && T->t[T->n - 1] != TOK_BREAK) T->t[T->n++] = TOK_BREAK;
    }
    return GFX_OK;
}

/* ------------------------------------------------------------------------------------------------
 * enc_parse
 * ---------------------------------------------------------------------------------------------- */
static const uint8_t CHALDEAN[26] = {1, 2, 3, 4, 5, 8, 3, 5, 1, 1, 2, 3, 4, 5, 7, 8, 1, 2, 3, 4, 6, 6, 6, 5, 1, 7};

static int parse_fail(symbols *s, int rc, const char *fmt, ...)
{
    va_list ap;
    free(s->v);
    s->v = NULL;
    s->m = 0;
    va_start(ap, fmt);
    vsnprintf(s->note, sizeof s->note, fmt, ap);
    va_end(ap);
    return rc;
}

static int hexval(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static const char *plural(uint32_t v) { return v == 1 ? "" : "s"; }

/* the UTF-8 bytes of code point cp into buf (at least 5 bytes; U+FFFD for an invalid one), NUL-terminated */
static void utf8_put(uint32_t cp, char *buf)
{
    unsigned char *b = (unsigned char *)buf;
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) {
        b[0] = (unsigned char)cp;
        b[1] = 0;
    } else if (cp < 0x800) {
        b[0] = (unsigned char)(0xC0 | (cp >> 6));
        b[1] = (unsigned char)(0x80 | (cp & 0x3F));
        b[2] = 0;
    } else if (cp < 0x10000) {
        b[0] = (unsigned char)(0xE0 | (cp >> 12));
        b[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        b[2] = (unsigned char)(0x80 | (cp & 0x3F));
        b[3] = 0;
    } else {
        b[0] = (unsigned char)(0xF0 | (cp >> 18));
        b[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        b[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        b[3] = (unsigned char)(0x80 | (cp & 0x3F));
        b[4] = 0;
    }
}

int enc_parse(const char *utf8, enc_kind kind, symbols *s)
{
    size_t len, cap;
    if (!s) return GFX_ERR_ARG;
    memset(s, 0, sizeof *s);
    s->kind = kind;
    s->requested = kind;
    if ((unsigned)kind >= (unsigned)ENC_COUNT) return parse_fail(s, GFX_ERR_ARG, "unknown encoding %d", (int)kind);
    if (kind == ENC_AUTO) {
        /* SPEC 2.1: digits and separators only -> numbers, anything else -> UTF-8 bytes; the result says which */
        const int rc = enc_parse(utf8, enc_resolve_auto(utf8), s);
        s->requested = ENC_AUTO;
        return rc;
    }
    switch (kind) {
    case ENC_BYTES: case ENC_HEX: s->base = 256; break;
    case ENC_A1Z26: s->base = 27; break;
    case ENC_A0Z25: s->base = 26; break;
    case ENC_PYTHAGOREAN: s->base = 10; break;
    case ENC_CHALDEAN: s->base = 9; break;
    case ENC_RUNES: s->base = RUNE_COUNT; break;
    case ENC_ASCII: s->base = 128; break;
    case ENC_UTF16: s->base = 65536; break;
    default: s->base = 0; break;   /* numbers: max + 1, set below */
    }
    if (!utf8) utf8 = "";
    len = strlen(utf8);
    if (len == 0) return parse_fail(s, GFX_ERR_PARSE, "empty input");
    if (len >= (size_t)UINT32_MAX) return parse_fail(s, GFX_ERR_RANGE, "input too long (%zu bytes)", len);
    /* every encoding yields at most one symbol per input byte */
    cap = len;
    s->v = (uint64_t *)malloc(cap * sizeof(uint64_t));
    if (!s->v) return parse_fail(s, GFX_ERR_NOMEM, "out of memory");

    switch (kind) {
    case ENC_BYTES: {
        uint32_t chars = 0;
        size_t i;
        for (i = 0; i < len; i++) {
            const unsigned char b = (unsigned char)utf8[i];
            s->v[s->m++] = b;
            if ((b & 0xC0) != 0x80) chars++;   /* count code points by their lead bytes */
        }
        if (chars != s->m) note_add(s->note, sizeof s->note, "UTF-8: %u characters -> %u bytes", chars, s->m);
        break;
    }
    case ENC_ASCII: {
        /* the 7-bit code of each character; a character >= U+0080 or an invalid UTF-8 byte is skipped and counted (the
         * first three are named in the note); nothing left is an error */
        const unsigned char *p = (const unsigned char *)utf8;
        while (*p) {
            uint32_t nb, cp = utf8_decode(p, &nb);
            const bool invalid = cp == 0xFFFD && nb == 1;   /* a real U+FFFD in the text takes 3 bytes */
            p += nb;
            if (cp < 0x80) {
                s->v[s->m++] = cp;
                continue;
            }
            if (s->n_skipped < 3u) s->skipped_cp[s->n_skipped] = cp;
            s->n_skipped++;
            if (invalid) s->n_invalid++;
        }
        if (s->n_skipped) {
            char names[40] = "";
            uint32_t i;
            size_t o = 0;
            for (i = 0; i < s->n_skipped && i < 3u; i++) {
                char ch[8];
                utf8_put(s->skipped_cp[i], ch);
                o += (size_t)snprintf(names + o, sizeof names - o, "%s%s", i ? " " : "", ch);
                if (o >= sizeof names) break;
            }
            note_add(s->note, sizeof s->note, "skipped %u non-ASCII character%s (%s%s)", s->n_skipped, plural(s->n_skipped), names,
                     s->n_skipped > 3u ? " ..." : "");
        }
        if (s->m == 0) {
            char why[sizeof s->note];
            snprintf(why, sizeof why, "no ASCII characters in the text (choose UTF-8 or UTF-16 to keep them)%s%s",
                     s->note[0] ? "; " : "", s->note);
            return parse_fail(s, GFX_ERR_PARSE, "%s", why);
        }
        break;
    }
    case ENC_UTF16: {
        /* UTF-16 code units: U+0000..U+FFFF is one unit (the decoder never yields a surrogate), U+10000..U+10FFFF a
         * surrogate pair, an invalid UTF-8 byte U+FFFD; at most one unit per input byte (a pair needs 4 bytes) */
        const unsigned char *p = (const unsigned char *)utf8;
        while (*p) {
            uint32_t nb, cp = utf8_decode(p, &nb);
            if (cp == 0xFFFD && nb == 1) s->n_invalid++;
            p += nb;
            if (cp < 0x10000) {
                s->v[s->m++] = cp;
            } else {
                s->v[s->m++] = 0xD800u + ((cp - 0x10000u) >> 10);
                s->v[s->m++] = 0xDC00u + ((cp - 0x10000u) & 0x3FFu);
                s->n_pairs++;
            }
        }
        if (s->n_pairs)
            note_add(s->note, sizeof s->note, "%u character%s above U+FFFF became surrogate pairs", s->n_pairs, plural(s->n_pairs));
        if (s->n_invalid)
            note_add(s->note, sizeof s->note, "%u invalid UTF-8 byte%s became 65533", s->n_invalid, plural(s->n_invalid));
        break;
    }
    case ENC_HEX: {
        const unsigned char *p = (const unsigned char *)utf8;
        uint32_t ndig = 0, group = 0, odd_groups = 0;
        unsigned hi = 0;
        bool in_group = false;
        while (*p) {
            const int d = hexval(*p);
            if (d < 0) {
                if (in_group && (group & 1u)) odd_groups++;
                in_group = false;
                group = 0;
                p++;
                continue;
            }
            if (!in_group && *p == '0' && (p[1] == 'x' || p[1] == 'X')) { /* 0x prefix at the start of a group */
                p += 2;
                continue;
            }
            if (ndig & 1u) s->v[s->m++] = (uint64_t)(hi * 16u + (unsigned)d);
            else hi = (unsigned)d;
            ndig++;
            group++;
            in_group = true;
            p++;
        }
        if (in_group && (group & 1u)) odd_groups++;
        if (ndig == 0) return parse_fail(s, GFX_ERR_PARSE, "no hex digits");
        if (ndig & 1u) return parse_fail(s, GFX_ERR_PARSE, "odd number of hex digits (%u): hex needs pairs", ndig);
        if (odd_groups)
            note_add(s->note, sizeof s->note, "%u group%s with an odd number of digits: pairs were formed across separators",
                     odd_groups, plural(odd_groups));
        break;
    }
    case ENC_NUMBERS: {
        const unsigned char *p = (const unsigned char *)utf8;
        uint64_t mx = 0;
        while (*p) {
            uint64_t v = 0;
            bool over = false;
            if (*p < '0' || *p > '9') {
                p++;
                continue;
            }
            while (*p >= '0' && *p <= '9') {
                const uint64_t d = (uint64_t)(*p - '0');
                if (v > (UINT64_MAX - d) / 10u) over = true;
                else v = v * 10u + d;
                p++;
            }
            /* B = max + 1 must fit in 64 bits */
            if (over || v == UINT64_MAX) return parse_fail(s, GFX_ERR_PARSE, "number too large (at most 18446744073709551614)");
            s->v[s->m++] = v;
            if (v > mx) mx = v;
        }
        if (s->m == 0) return parse_fail(s, GFX_ERR_PARSE, "no numbers found");
        s->base = mx + 1u;
        break;
    }
    case ENC_RUNES: {
        tokbuf T;
        size_t i = 0;
        uint32_t nq = 0, nv = 0;
        int rc = tokenize(utf8, len, true, &T);
        if (rc != GFX_OK) {
            free(T.t);
            return parse_fail(s, rc, "out of memory");
        }
        while (i < T.n) {
            const uint8_t t = T.t[i];
            size_t avail = 0;
            uint32_t rune, used;
            if (t == TOK_BREAK) {
                i++;
                continue;
            }
            if (t >= TOK_RUNE) {
                s->v[s->m++] = (uint64_t)(t - TOK_RUNE);
                i++;
                continue;
            }
            while (avail < 3 && i + avail < T.n && T.t[i + avail] < 26u) avail++;
            used = latin_rune_match(T.t + i, avail, &rune);
            if (used == 1 && t == 16) nq++;   /* Q */
            if (used == 1 && t == 21) nv++;   /* V */
            s->v[s->m++] = rune;
            i += used;
        }
        if (T.skipped) note_add(s->note, sizeof s->note, "skipped %u character%s", T.skipped, plural(T.skipped));
        if (T.translit) note_add(s->note, sizeof s->note, "%u umlaut%s/sharp s read as AE OE UE SS", T.translit, plural(T.translit));
        if (nq) note_add(s->note, sizeof s->note, "Q read as C (no Q rune)");
        if (nv) note_add(s->note, sizeof s->note, "V read as U");
        free(T.t);
        if (s->m == 0) {
            char why[sizeof s->note];
            snprintf(why, sizeof why, "no runes or Latin letters found%s%s", s->note[0] ? "; " : "", s->note);
            return parse_fail(s, GFX_ERR_PARSE, "%s", why);
        }
        break;
    }
    default: { /* A1Z26, A0Z25, Pythagorean, Chaldean */
        tokbuf T;
        size_t i;
        int rc = tokenize(utf8, len, false, &T);
        if (rc != GFX_OK) {
            free(T.t);
            return parse_fail(s, rc, "out of memory");
        }
        for (i = 0; i < T.n; i++) {
            const uint32_t c = T.t[i];   /* 0..25 */
            uint64_t v;
            if (kind == ENC_A1Z26) v = c + 1u;
            else if (kind == ENC_A0Z25) v = c;
            else if (kind == ENC_PYTHAGOREAN) v = c % 9u + 1u;
            else v = CHALDEAN[c];
            s->v[s->m++] = v;
        }
        if (T.skipped) note_add(s->note, sizeof s->note, "skipped %u character%s", T.skipped, plural(T.skipped));
        if (T.translit) note_add(s->note, sizeof s->note, "%u umlaut%s/sharp s read as AE OE UE SS", T.translit, plural(T.translit));
        free(T.t);
        if (s->m == 0) {
            char why[sizeof s->note];
            snprintf(why, sizeof why, "no letters A-Z found%s%s", s->note[0] ? "; " : "", s->note);
            return parse_fail(s, GFX_ERR_PARSE, "%s", why);
        }
        break;
    }
    }
    /* give back unused space when the symbols are much fewer than the input bytes */
    if ((size_t)s->m < cap / 2) {
        uint64_t *nv = (uint64_t *)realloc(s->v, (size_t)s->m * sizeof(uint64_t));
        if (nv) s->v = nv;
    }
    return GFX_OK;
}

void enc_free(symbols *s)
{
    if (!s) return;
    free(s->v);
    memset(s, 0, sizeof *s);
}

/* ------------------------------------------------------------------------------------------------
 * matrix size (SPEC 2.2)
 * ---------------------------------------------------------------------------------------------- */
static uint32_t clamp_n(uint64_t n)
{
    if (n < 2) return 2;
    if (n > MAT_MAX_N) return MAT_MAX_N;
    return (uint32_t)n;
}

uint32_t enc_matrix_size(const symbols *s, size_mode mode, uint32_t fixed_n)
{
    if (mode == SIZE_STRING_LENGTH && s) return clamp_n(s->m);
    return clamp_n(fixed_n ? fixed_n : 4u);   /* fixed n: 0 means the default 4; kept inside 2..MAT_MAX_N */
}

/* ------------------------------------------------------------------------------------------------
 * tiny fixed-size multi-precision unsigned integers for Pack (little-endian 32-bit limbs)
 * Bounds: q = p^k < 2^(32*128) = 2^4096. A packed integer sum_{t<c} v_t B^t with v_t < 2^64 is below
 * 2^64 * B^c <= 2^64 * q < 2^4160 (130 limbs), and B^c * B < 2^4160 as well, so 136 limbs never overflow.
 * ---------------------------------------------------------------------------------------------- */
#define BIG_LIMBS 136u

typedef struct {
    uint32_t len;               /* significant limbs (0 = zero) */
    uint32_t d[BIG_LIMBS];
} bignum;

/* X = X * b + a, b and a < 2^64. false if the result would exceed BIG_LIMBS limbs (cannot happen within the
 * bounds above; checked anyway). */
static bool big_muladd(bignum *X, uint64_t b, uint64_t a)
{
    uint32_t out[BIG_LIMBS + 4];
    const uint32_t bw[2] = {(uint32_t)b, (uint32_t)(b >> 32)};
    const uint32_t n = X->len + 4u;
    uint32_t i, j, len;
    memset(out, 0, sizeof(uint32_t) * n);
    out[0] = (uint32_t)a;
    out[1] = (uint32_t)(a >> 32);
    for (j = 0; j < 2; j++) {
        uint64_t carry = 0;
        if (!bw[j]) continue;
        for (i = 0; i < X->len; i++) {
            /* (2^32-1)^2 + 2(2^32-1) = 2^64 - 1: no overflow */
            const uint64_t t = (uint64_t)X->d[i] * bw[j] + out[i + j] + carry;
            out[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
        for (i = X->len + j; carry; i++) {
            const uint64_t t = (uint64_t)out[i] + carry;
            out[i] = (uint32_t)t;
            carry = t >> 32;
        }
    }
    len = n;
    while (len && !out[len - 1]) len--;
    if (len > BIG_LIMBS) return false;
    memcpy(X->d, out, sizeof(uint32_t) * len);
    X->len = len;
    return true;
}

/* X = floor(X / d), returns X mod d (d >= 1) */
static uint32_t big_divmod(bignum *X, uint32_t d)
{
    uint64_t r = 0;
    uint32_t i;
    for (i = X->len; i-- > 0;) {
        const uint64_t cur = (r << 32) | X->d[i];
        X->d[i] = (uint32_t)(cur / d);
        r = cur % d;
    }
    while (X->len && !X->d[X->len - 1]) X->len--;
    return (uint32_t)r;
}

static int big_cmp(const bignum *A, const bignum *B)
{
    uint32_t i;
    if (A->len != B->len) return A->len < B->len ? -1 : 1;
    for (i = A->len; i-- > 0;)
        if (A->d[i] != B->d[i]) return A->d[i] < B->d[i] ? -1 : 1;
    return 0;
}

/* c = max(1, floor(log q / log B)) exactly: the largest c >= 1 with B^c <= q (1 when B > q). B >= 2. */
static uint32_t pack_symbols_per_element(const gf_field *F, uint64_t B)
{
    uint32_t c = 0;
    if (F->q) {
        uint64_t pw = 1;
        while (pw <= F->q / B) { /* pw * B <= q without overflow */
            pw *= B;
            c++;
        }
    } else {
        /* q >= 2^64: compare powers of B with p^k in multi-precision */
        bignum Q, X, Y;
        uint32_t i;
        Q.len = 1;
        Q.d[0] = 1;
        for (i = 0; i < F->k; i++)
            if (!big_muladd(&Q, F->p, 0)) return 1;
        X.len = 1;
        X.d[0] = 1;
        for (;;) {
            Y = X;
            if (!big_muladd(&Y, B, 0) || big_cmp(&Y, &Q) > 0) break;
            X = Y;
            c++;
        }
    }
    return c ? c : 1u;
}

/* ------------------------------------------------------------------------------------------------
 * starting row (SPEC 2.3)
 * ---------------------------------------------------------------------------------------------- */
static uint32_t gcd_u32(uint32_t a, uint32_t b)
{
    while (b) {
        const uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* ---- polynomials over GF(p) of degree <= MAT_MAX_N (the structural singularity test) ---- */
typedef struct {
    uint32_t c[MAT_MAX_N + 1];
    int d;                      /* degree, -1 for the zero polynomial */
} spoly;

static void sp_norm(spoly *a)
{
    while (a->d >= 0 && a->c[a->d] == 0) a->d--;
}

/* a^-1 mod p for 0 < a < p (extended Euclid on signed 64-bit values) */
static uint32_t inv_mod(uint32_t a, uint32_t p)
{
    int64_t r0 = p, r1 = a, s0 = 0, s1 = 1;
    while (r1) {
        const int64_t q = r0 / r1, r2 = r0 - q * r1, s2 = s0 - q * s1;
        r0 = r1;
        r1 = r2;
        s0 = s1;
        s1 = s2;
    }
    return (uint32_t)(s0 < 0 ? s0 + (int64_t)p : s0);
}

/* a = a mod b (b != 0) */
static void sp_mod(spoly *a, const spoly *b, uint32_t p)
{
    const uint32_t ib = inv_mod(b->c[b->d], p);
    while (a->d >= b->d) {
        const uint32_t f = (uint32_t)((uint64_t)a->c[a->d] * ib % p);
        const int sh = a->d - b->d;
        int i;
        for (i = 0; i <= b->d; i++) {
            const uint32_t t = (uint32_t)((uint64_t)f * b->c[i] % p), x = a->c[i + sh];
            a->c[i + sh] = x >= t ? x - t : x + (p - t);
        }
        sp_norm(a);                         /* the leading coefficient is now 0 */
    }
}

/* gcd up to a unit factor (only its degree is used) */
static spoly sp_gcd(spoly a, spoly b, uint32_t p)
{
    while (b.d >= 0) {
        spoly t;
        sp_mod(&a, &b, p);
        t = a;
        a = b;
        b = t;
    }
    return a;
}

/* column t of an n x k digit matrix (element-major) as a polynomial in T */
static spoly sp_column(const uint32_t *dig, uint32_t n, uint32_t k, uint32_t t)
{
    spoly c;
    uint32_t i;
    memset(&c, 0, sizeof c);
    for (i = 0; i < n; i++) c.c[i] = dig[(size_t)i * k + t];
    c.d = (int)n - 1;
    sp_norm(&c);
    return c;
}

/* pre[t] = gcd(T^n - 1, C_0, ..., C_{t-1}) for t = 0..k; suf[t] = gcd(C_t, ..., C_{k-1}) for t = 0..k (suf[k] = 0) */
static void sp_prefix_suffix(const uint32_t *dig, uint32_t n, uint32_t k, uint32_t p, spoly *pre, spoly *suf)
{
    uint32_t t;
    memset(&pre[0], 0, sizeof pre[0]);
    pre[0].c[0] = p - 1u;                   /* T^n - 1 */
    pre[0].c[n] = 1u;
    pre[0].d = (int)n;
    for (t = 0; t < k; t++) pre[t + 1] = sp_gcd(pre[t], sp_column(dig, n, k, t), p);
    memset(&suf[k], 0, sizeof suf[k]);
    suf[k].d = -1;
    for (t = k; t-- > 0;) suf[t] = sp_gcd(sp_column(dig, n, k, t), suf[t + 1], p);
}

int enc_start_row(const gf_field *F, const symbols *s, uint32_t n, map_kind mk, gf_limb *row, start_info *info)
{
    start_info local;
    uint32_t w, k, p, m, i;
    uint64_t B;
    if (!info) info = &local;
    memset(info, 0, sizeof *info);
    info->used = MAP_DIRECT;
    info->subfield_degree = 1;
    if (!F || !s || !row || F->w == 0 || n == 0 || n > MAT_MAX_N || (s->m && !s->v) || (unsigned)mk > (unsigned)MAP_PACK) {
        snprintf(info->note, sizeof info->note, "invalid arguments");
        return GFX_ERR_ARG;
    }
    w = F->w;
    k = F->k;
    p = F->p;
    m = s->m;
    memset(row, 0, sizeof(gf_limb) * (size_t)n * w);

    /* alphabet size; a hand-built list without one uses max + 1 */
    B = s->base;
    if (B == 0) {
        uint64_t mx = 0;
        for (i = 0; i < m; i++)
            if (s->v[i] > mx) mx = s->v[i];
        B = mx == UINT64_MAX ? UINT64_MAX : mx + 1u;
    }

    if (mk == MAP_AUTO) {
        if (k > 1 && B <= p) {
            mk = MAP_SPREAD;
            note_add(info->note, sizeof info->note, "auto: spread (k > 1, alphabet %llu <= p = %u)", (unsigned long long)B, p);
        } else {
            mk = MAP_DIRECT;
            if (k == 1) note_add(info->note, sizeof info->note, "auto: direct (prime field)");
            else note_add(info->note, sizeof info->note, "auto: direct (alphabet %llu > p = %u)", (unsigned long long)B, p);
        }
    } else if (mk == MAP_SPREAD && k == 1) {
        mk = MAP_DIRECT;
        note_add(info->note, sizeof info->note, "spread needs k > 1: direct used");
    }
    info->used = mk;

    if (mk == MAP_DIRECT) {
        /* phi(v) = element with canonical integer v mod q (v itself when q >= 2^64); m > n: add by position mod n */
        gf_limb tmp[GF_MAX_K];
        for (i = 0; i < m; i++) {
            const uint64_t v = s->v[i];
            gf_limb *dst = row + (size_t)(i % n) * w;
            if (F->q && v >= F->q) info->folded = true;
            if (i < n) {
                gf_from_u64(F, dst, v);
            } else {
                gf_from_u64(F, tmp, v);
                gf_add(F, dst, dst, tmp);
            }
        }
        info->summed = m > n;
        info->padded = m < n;
        info->symbols_used = m;
        if (info->folded) note_add(info->note, sizeof info->note, "symbols >= q reduced mod q");
    } else if (mk == MAP_SPREAD) {
        /* slot j = t*n + i (coefficient t of element i, coefficient-major) receives v[(j + floor(j/m)) mod m] mod p:
         * the string repeats over the n*k coefficient slots and each repetition starts one symbol later (SPEC 2.3) */
        uint32_t dig[GF_MAX_K];
        const uint32_t slots = n * k;   /* <= 16 * 128 */
        if (m > 0) {
            for (i = 0; i < n; i++) {
                uint32_t t;
                for (t = 0; t < k; t++) {
                    const uint32_t sl = t * n + i;
                    const uint64_t v = s->v[(sl + sl / m) % m];
                    if (v >= p) info->folded = true;
                    dig[t] = (uint32_t)(v % p);
                }
                gf_from_digits(F, row + (size_t)i * w, dig);
            }
        }
        info->symbols_used = m < slots ? m : slots;
        if (m == 0) note_add(info->note, sizeof info->note, "no symbols: zero row");
        else if (m < slots)
            note_add(info->note, sizeof info->note, "%u symbols repeat over %u slots (coefficient-major, shifted per pass)", m, slots);
        else if (m > slots) note_add(info->note, sizeof info->note, "first %u of %u symbols used", slots, m);
        if (info->folded) note_add(info->note, sizeof info->note, "symbols >= p reduced mod p");
    } else { /* MAP_PACK */
        uint32_t dig[GF_MAX_K];
        const uint64_t Bp = B < 2 ? 2u : B;   /* B = 1 (all symbols 0): any c gives 0; use 2 */
        const uint32_t c = pack_symbols_per_element(F, Bp);
        const uint64_t cover = (uint64_t)n * c;
        for (i = 0; i < n; i++) {
            bignum N;
            const uint64_t first = (uint64_t)i * c;
            uint32_t t;
            N.len = 0;
            if (first < m) {
                /* Horner from the most significant symbol: N = sum_{t<c} v[i*c + t] B^t (missing symbols = 0) */
                for (t = c; t-- > 0;) {
                    const uint64_t idx = first + t;
                    if (!big_muladd(&N, Bp, idx < m ? s->v[idx] : 0)) {
                        snprintf(info->note, sizeof info->note, "pack: integer too large");
                        return GFX_ERR_RANGE;
                    }
                }
            }
            /* the k lowest base-p digits = N mod q */
            for (t = 0; t < k; t++) dig[t] = N.len ? big_divmod(&N, p) : 0u;
            if (N.len) info->folded = true;
            gf_from_digits(F, row + (size_t)i * w, dig);
        }
        info->symbols_used = (uint64_t)m < cover ? m : (uint32_t)cover;
        note_add(info->note, sizeof info->note, "pack: %u symbol%s per element", c, plural(c));
        if ((uint64_t)m > cover)
            note_add(info->note, sizeof info->note, "%u symbol%s ignored", (uint32_t)(m - cover), plural((uint32_t)(m - cover)));
        if (info->folded) note_add(info->note, sizeof info->note, "packed values >= q reduced mod q");
    }

    /* structural singularity (SPEC 2.3, see the file comment): G = gcd(T^n - 1, C_0, ..., C_{k-1}) over GF(p) */
    {
        uint32_t *dig = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)n * k);
        spoly *pre = (spoly *)malloc(sizeof(spoly) * ((size_t)k + 1u));
        spoly *suf = (spoly *)malloc(sizeof(spoly) * ((size_t)k + 1u));
        uint32_t period = 0, d;
        if (!dig || !pre || !suf) {
            free(dig);
            free(pre);
            free(suf);
            snprintf(info->note, sizeof info->note, "out of memory");
            return GFX_ERR_NOMEM;
        }
        for (i = 0; i < n; i++) gf_to_digits(F, row + (size_t)i * w, dig + (size_t)i * k);
        for (d = 1; d < n && !period; d++) {   /* a proper period: the most common reason, named in the note */
            uint32_t j;
            bool periodic = (n % d) == 0;
            for (j = 0; j + d < n && periodic; j++)
                if (memcmp(row + (size_t)j * w, row + (size_t)(j + d) * w, sizeof(gf_limb) * w) != 0) periodic = false;
            if (periodic) period = d;
        }
        sp_prefix_suffix(dig, n, k, p, pre, suf);
        if (pre[k].d >= 1) {
            bool fixed = false;
            if (mk == MAP_SPREAD) {
                /* repair: the first (e, t, delta) after which no common factor is left */
                const uint32_t dmax = p - 1u < n + 1u ? p - 1u : n + 1u;
                uint32_t e, t, dl;
                for (e = 0; e < n && !fixed; e++)
                    for (t = 0; t < k && !fixed; t++) {
                        const spoly excl = sp_gcd(pre[t], suf[t + 1], p);   /* every column but t, and T^n - 1 */
                        if (excl.d < 1) continue;                            /* cannot happen: G = gcd(excl, C_t) */
                        for (dl = 1; dl <= dmax && !fixed; dl++) {
                            spoly c = sp_column(dig, n, k, t);
                            c.c[e] = (uint32_t)(((uint64_t)c.c[e] + dl) % p);
                            if (c.d < (int)e) c.d = (int)e;
                            sp_norm(&c);
                            if (sp_gcd(excl, c, p).d < 1) {
                                uint32_t *el = dig + (size_t)e * k;
                                el[t] = (uint32_t)(((uint64_t)el[t] + dl) % p);
                                gf_from_digits(F, row + (size_t)e * w, el);
                                fixed = true;
                                info->repaired = true;
                                if (period)
                                    note_add(info->note, sizeof info->note, "repaired (period %u, singular in every solar "
                                             "system): digit %u of element %u +%u", period, t, e, dl);
                                else
                                    note_add(info->note, sizeof info->note, "repaired (singular in every solar system): digit "
                                             "%u of element %u +%u", t, e, dl);
                            }
                        }
                    }
            }
            if (!fixed) {
                info->singular = true;
                if (period)
                    note_add(info->note, sizeof info->note, "row has period %u: singular in every solar system", period);
                else
                    note_add(info->note, sizeof info->note, "singular in every solar system (common factor with t^%u - 1)", n);
            }
        }
        free(dig);
        free(pre);
        free(suf);
    }

    /* confinement (SPEC 1.8): the subfield generated by the entries has degree lcm(deg(entry)) */
    if (k > 1) {
        uint32_t deg = 1;
        for (i = 0; i < n && deg < k; i++) {
            const uint32_t d = gf_subfield_degree(F, row + (size_t)i * w);
            deg = deg / gcd_u32(deg, d) * d;
        }
        info->subfield_degree = deg;
    }
    return GFX_OK;
}

/* ------------------------------------------------------------------------------------------------
 * literal rows, the fit rule and the row structure (SPEC 2.2, 2.5, 3.2)
 * ---------------------------------------------------------------------------------------------- */
void enc_row_shape(const symbols *s, size_mode mode, uint32_t fixed_n, map_kind mk, enc_row *out)
{
    uint32_t i;
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->n = enc_matrix_size(s, mode, fixed_n);
    out->m_in = (s && s->v) ? s->m : 0;
    if (mk == MAP_DIRECT) {
        /* the literal row: the first n symbols; the rest is ignored (never summed into the row) */
        out->m = out->m_in < out->n ? out->m_in : out->n;
        out->capped = out->m_in > out->n;
    } else {
        out->m = out->m_in;   /* research mappings use every symbol (SPEC 2.3) */
    }
    out->padded = out->m < out->n;
    for (i = 0; i < out->m; i++)
        if (s->v[i] > out->max_sym) {
            out->max_sym = s->v[i];
            out->max_at = i;
        }
}

bool enc_row_fits(uint64_t max_sym, uint32_t p, uint32_t k, uint64_t q, map_kind mk)
{
    if (mk == MAP_SPREAD && k >= 2) return (uint64_t)p > max_sym;   /* each symbol is a base-p coefficient */
    return q == 0 || q > max_sym;                                   /* q = 0: q >= 2^64 holds every 64-bit symbol */
}

row_structure enc_row_structure(const uint64_t *v, uint32_t m, uint32_t n, uint64_t *lambda, uint32_t *period)
{
    uint64_t r[MAT_MAX_N];
    uint32_t i, d;
    bool zero = true, tail0 = true;
    if (lambda) *lambda = 0;
    if (period) *period = 0;
    if (n == 0 || n > MAT_MAX_N) return ROW_PLAIN;
    if (m > n) m = n;
    for (i = 0; i < n; i++) r[i] = (v && i < m) ? v[i] : 0u;
    for (i = 0; i < n; i++)
        if (r[i]) zero = false;
    if (zero) return ROW_ZERO;
    for (i = 1; i < n; i++)
        if (r[i]) tail0 = false;
    if (tail0) {
        if (r[0] == 1u) return ROW_IDENTITY;
        if (lambda) *lambda = r[0];
        return ROW_SCALAR;
    }
    /* the least period of the cyclic row divides n; a proper one makes the circulant singular (SPEC 2.3) */
    for (d = 1; d < n; d++) {
        bool per = n % d == 0;
        for (i = 0; i < n && per; i++)
            if (r[(i + d) % n] != r[i]) per = false;
        if (per) {
            if (period) *period = d;
            return ROW_PERIODIC;
        }
    }
    return ROW_PLAIN;
}

const char *row_structure_name(row_structure s)
{
    switch (s) {
    case ROW_IDENTITY: return "identity";
    case ROW_SCALAR: return "scalar";
    case ROW_ZERO: return "zero";
    case ROW_PERIODIC: return "period";
    default: return "none";
    }
}

/* c (>= 2) is a prime power p^k */
static bool is_prime_power_u64(uint64_t c)
{
    uint32_t k;
    if (c < 2) return false;
    if (gfx_is_prime_u64(c)) return true;
    for (k = 2; k < 64; k++) {
        const double rt = pow((double)c, 1.0 / (double)k);
        int d;
        if (rt < 1.5) break;                          /* 2^k > c */
        for (d = -1; d <= 1; d++) {
            const double bd = floor(rt + 0.5) + (double)d;
            uint64_t b, x = 1;
            uint32_t t;
            if (bd < 2.0) continue;
            b = (uint64_t)bd;
            for (t = 0; t < k && x <= c / b; t++) x *= b;
            if (t == k && x == c && gfx_is_prime_u64(b)) return true;
        }
    }
    return false;
}

uint32_t enc_fit_count(uint64_t max_q, uint64_t max_sym, map_kind mk, uint32_t *total, uint32_t *first_p,
                       uint32_t *first_k, uint32_t nfirst)
{
    enum { FIRST_MAX = 64 };
    uint64_t fq[FIRST_MAX];
    uint32_t fp[FIRST_MAX], fk[FIRST_MAX];
    uint8_t *comp;                                    /* bit i: the odd number 2i + 3 is composite */
    uint32_t lim, nbits, count = 0, tot = 0, nf = 0, want, i;
    uint64_t p;
    if (total) *total = 0;
    for (i = 0; i < nfirst; i++) {
        if (first_p) first_p[i] = 0;
        if (first_k) first_k[i] = 0;
    }
    if (max_q < 2 || max_q > ENC_FIT_MAX_Q) return 0;
    want = nfirst < FIRST_MAX ? nfirst : FIRST_MAX;
    lim = (uint32_t)max_q;
    nbits = lim >= 3u ? (lim - 3u) / 2u + 1u : 0u;
    comp = (uint8_t *)calloc((size_t)nbits / 8u + 1u, 1);
    if (!comp) return 0;
    for (p = 3; p * p <= lim; p += 2) {
        const uint32_t bi = (uint32_t)((p - 3u) / 2u);
        uint64_t j;
        if (comp[bi >> 3] & (1u << (bi & 7u))) continue;
        for (j = p * p; j <= lim; j += 2u * p) {
            const uint32_t bj = (uint32_t)((j - 3u) / 2u);
            comp[bj >> 3] |= (uint8_t)(1u << (bj & 7u));
        }
    }
    for (p = 2; p <= lim; p = p == 2 ? 3 : p + 2) {
        uint64_t q = p;
        uint32_t k = 1;
        if (p > 2) {
            const uint32_t bi = (uint32_t)((p - 3u) / 2u);
            if (comp[bi >> 3] & (1u << (bi & 7u))) continue;
        }
        while (q <= lim) {
            tot++;
            if (enc_row_fits(max_sym, (uint32_t)p, k, q, mk)) {
                count++;
                /* the smallest holding fields by q (insertion into a short sorted list) */
                if (want && (nf < want || q < fq[nf - 1])) {
                    uint32_t at = nf < want ? nf++ : want - 1u;
                    while (at > 0 && fq[at - 1] > q) {
                        fq[at] = fq[at - 1];
                        fp[at] = fp[at - 1];
                        fk[at] = fk[at - 1];
                        at--;
                    }
                    fq[at] = q;
                    fp[at] = (uint32_t)p;
                    fk[at] = k;
                }
            }
            q *= p;
            k++;
        }
    }
    free(comp);
    for (i = 0; i < nf; i++) {
        if (first_p) first_p[i] = fp[i];
        if (first_k) first_k[i] = fk[i];
    }
    if (total) *total = tot;
    return count;
}

bool enc_fit_any(uint64_t max_q, uint64_t max_sym, map_kind mk)
{
    uint64_t c;
    if (max_sym >= max_q) return false;               /* a holding field needs max_sym < q <= max_q */
    /* the walk ends at the first prime above max_sym (a prime is a prime power, and GF(p) holds under every mapping
     * when p > max_sym): prime gaps below 2^32 are < 400 */
    for (c = max_sym + 1u; c <= max_q && c != 0; c++) {
        if (mk == MAP_SPREAD) {
            if (gfx_is_prime_u64(c)) return true;      /* Spread needs p > max_sym, and GF(p) itself then holds */
        } else if (is_prime_power_u64(c)) {
            return true;
        }
        if (c == UINT64_MAX) break;
    }
    return false;
}

void enc_fit_suggest(uint64_t max_sym, uint64_t max_q, enc_fit_help *out)
{
    uint32_t k = 0;
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (max_sym < ((uint64_t)1 << 62)) {
        uint64_t r = 1;
        while (r <= max_sym) r <<= 1;                 /* the smallest power of two > max_sym */
        if (r <= ENC_FIT_MAX_Q && r > max_q) out->raise_max_q = r;
    }
    if (max_sym < 0xFFFFFFFFull) {
        uint64_t c;
        for (c = max_sym + 1u; c <= 0xFFFFFFFFull; c++)
            if (gfx_is_prime_u64(c)) {
                out->prime_p = (uint32_t)c;
                break;
            }
    }
    while (k < 64u && (max_sym >> k) != 0) k++;       /* the bit length: 2^k > max_sym */
    out->pow2_k = k ? k : 1u;
}
