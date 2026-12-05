/* dict.c - dictionary (English, German, user lists), Aho-Corasick search and noise statistics. SPEC 7.
 *
 * Storage
 *   Every distinct normalised word (letters 'A'..'Z' only, 2..DICT_WORD_MAX letters) gets an id in insertion
 *   order. The strings live in a chunked arena, so a pointer returned by dict_word() stays valid until
 *   dict_free() even if more words are added. An open-addressing hash table (linear probing, ids + 1, 0 = empty)
 *   serves dict_lookup() and de-duplication. A word that occurs in several lists keeps one id and collects one
 *   language bit per list.
 *   Rank: each language keeps a running entry counter. Every non-blank, non-comment entry of a loaded list (and
 *   every dict_add_word call) consumes the next index of its language, whether or not it was accepted, so for
 *   the default lists the rank is exactly the entry's line order in its file (0 = first = most common). A word
 *   seen several times (duplicates, several languages) keeps the smallest index.
 *
 * Automaton
 *   dict_build sorts the words, builds the trie level by level so that node ids are in breadth-first order
 *   (parents, failure targets and output targets always have smaller ids than the node itself), computes the
 *   Aho-Corasick failure links and completes the goto function into a full DFA over 26 letters:
 *       next[u*26 + c] = (target * 26) | AC_FLAG if the target has an output.
 *   Targets are stored pre-multiplied by 26 so the scan loop needs no multiplication on its critical path.
 *   node[v].wid is the id of the word that ends exactly at v (UINT32_MAX if none); node[v].out is the output
 *   (dictionary suffix) link: the deepest proper suffix of v that ends a word. Walking wid / out from a node
 *   lists every word that ends at the current text position, longest first.
 *
 * Statistics (SPEC 7.4)
 *   Expected accidental hits use the i.i.d. letter model with the text's own letter frequencies. The number of
 *   placements of a word of length m is the number of length-m windows that consist of letters only (a
 *   non-letter breaks words, exactly as in the search). For a text without non-letters this is L - m + 1, or L
 *   for a cyclic text, i.e. exactly the SPEC formula.
 */
#include "dict.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <math.h>
#ifdef _WIN32
#include <wchar.h>
#endif
/* Software prefetch for the Fisher-Yates shuffle (x86 only; elsewhere a no-op, same results). */
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE__)
#include <xmmintrin.h>
#define DICT_PREFETCH(p) _mm_prefetch((const char *)(p), _MM_HINT_T0)
#else
#define DICT_PREFETCH(p) ((void)(p))
#endif

#define DICT_WORD_MAX   255u            /* longest accepted word (letters after normalisation) */
#define DICT_MAX_WORDS  (1u << 30)
#define DICT_NONE       UINT32_MAX
#define AC_FLAG         0x80000000u     /* next[] entry: the target node has at least one output */
#define AC_MASK         0x7FFFFFFFu
#define AC_MAX_NODES    (AC_MASK / 26u) /* pre-multiplied targets must stay below AC_FLAG */
#define ARENA_CHUNK     ((size_t)1 << 18)
#define QUAL_RATIO      4u              /* per-search filter table when text length >= QUAL_RATIO * nodes */

typedef struct {
    const char *s;      /* NUL-terminated, 'A'..'Z' only */
    uint32_t hash;
    uint32_t rank;
    uint16_t len;
    uint8_t  langs;
    uint8_t  pad_;
} dword;

typedef struct { uint32_t wid, out; } acnode;

struct dict {
    dword    *w;
    uint32_t  nw, capw;
    char    **chunks;
    size_t    nchunks, capchunks, chunk_used;
    uint32_t *ht;                       /* id + 1, 0 = empty; capacity is a power of two */
    uint32_t  htcap;
    uint32_t  count[LANG_COUNT];        /* words carrying each language bit */
    uint32_t  next_rank[LANG_COUNT];    /* running entry index per language */
    uint32_t  maxlen;                   /* longest word */
    /* automaton (valid iff ac_built && ac_words == nw) */
    uint32_t *next;                     /* nodes * 26 entries */
    acnode   *node;
    uint32_t  nodes;
    uint32_t  ac_words;
    uint32_t  ac_maxlen;
    bool      ac_built;
};

/* ------------------------------------------------------------------------------------------------------------
 * Reference letter frequencies. Standard published tables (percent), as reproduced in the Wikipedia article
 * "Letter frequency": English after Lewand, German including the separate figures for the umlauts and sharp s,
 * which are NOT folded in here (they add 2.3 % in German text). Each table is divided by the sum of its 26
 * entries, so the fractions sum to 1 exactly (up to rounding).
 * ------------------------------------------------------------------------------------------------------------ */
#define EN_SUM (8.167 + 1.492 + 2.782 + 4.253 + 12.702 + 2.228 + 2.015 + 6.094 + 6.966 + 0.153 + 0.772 + 4.025 + \
                2.406 + 6.749 + 7.507 + 1.929 + 0.095 + 5.987 + 6.327 + 9.056 + 2.758 + 0.978 + 2.360 + 0.150 + \
                1.974 + 0.074)
#define DE_SUM (6.516 + 1.886 + 2.732 + 5.076 + 16.396 + 1.656 + 3.009 + 4.577 + 6.550 + 0.268 + 1.417 + 3.437 + \
                2.534 + 9.776 + 2.594 + 0.670 + 0.018 + 7.003 + 7.270 + 6.154 + 4.166 + 0.846 + 1.921 + 0.034 + \
                0.039 + 1.134)
static const double k_ref_en[26] = {
    8.167 / EN_SUM, 1.492 / EN_SUM, 2.782 / EN_SUM, 4.253 / EN_SUM, 12.702 / EN_SUM, 2.228 / EN_SUM,
    2.015 / EN_SUM, 6.094 / EN_SUM, 6.966 / EN_SUM, 0.153 / EN_SUM, 0.772 / EN_SUM, 4.025 / EN_SUM,
    2.406 / EN_SUM, 6.749 / EN_SUM, 7.507 / EN_SUM, 1.929 / EN_SUM, 0.095 / EN_SUM, 5.987 / EN_SUM,
    6.327 / EN_SUM, 9.056 / EN_SUM, 2.758 / EN_SUM, 0.978 / EN_SUM, 2.360 / EN_SUM, 0.150 / EN_SUM,
    1.974 / EN_SUM, 0.074 / EN_SUM
};
static const double k_ref_de[26] = {
    6.516 / DE_SUM, 1.886 / DE_SUM, 2.732 / DE_SUM, 5.076 / DE_SUM, 16.396 / DE_SUM, 1.656 / DE_SUM,
    3.009 / DE_SUM, 4.577 / DE_SUM, 6.550 / DE_SUM, 0.268 / DE_SUM, 1.417 / DE_SUM, 3.437 / DE_SUM,
    2.534 / DE_SUM, 9.776 / DE_SUM, 2.594 / DE_SUM, 0.670 / DE_SUM, 0.018 / DE_SUM, 7.003 / DE_SUM,
    7.270 / DE_SUM, 6.154 / DE_SUM, 4.166 / DE_SUM, 0.846 / DE_SUM, 1.921 / DE_SUM, 0.034 / DE_SUM,
    0.039 / DE_SUM, 1.134 / DE_SUM
};

const double *dict_ref_freq(dict_lang lang)
{
    return lang == LANG_DE ? k_ref_de : k_ref_en;
}

/* ------------------------------------------------------------------------------------------------------------
 * Normalisation: UTF-8 (or, if the bytes are not valid UTF-8, Windows-1252/Latin-1) -> 'A'..'Z'.
 *   a..z -> A..Z; Ä Ö Ü -> AE OE UE; ß, ẞ -> SS; Æ -> AE, Œ -> OE, Ĳ -> IJ, Þ -> TH; other Latin letters with
 *   diacritics (Latin-1 Supplement, Latin Extended-A and -B, Latin Extended Additional) -> base letter, the Latin
 *   digraph letters (Ǆ ǅ ǆ, Ǉ, Ǌ, Ȣ, ...) -> their two letters, the ligatures U+FB00..U+FB06 (ﬁ -> FI, ...) and the
 *   fullwidth letters U+FF21..U+FF5A -> A..Z.
 *   Decomposed (NFD) text reads like precomposed text: combining marks U+0300..U+036F are removed, except that a
 *   combining diaeresis U+0308 directly after A, O or U gives the E of AE OE UE (so "Mu" + U+0308 + "ller" is
 *   MUELLER, as "Müller"). The tables below follow the same rule (Ǖ, Ǟ, Ȫ: a diaeresis as the first mark).
 *   A letter without an A..Z reading (Greek, Cyrillic, CJK, Latin tone and click letters, ...) is not deleted
 *   (that would turn "Mαth" into the unrelated word MTH): the whole word is skipped. Everything that is not a letter
 *   (digits, punctuation, symbols, spaces, emoji, private use) is removed.
 * ------------------------------------------------------------------------------------------------------------ */
static const char k_latin1[64][3] = {           /* U+00C0 .. U+00FF */
    "A", "A", "A", "A", "AE", "A", "AE", "C",   /* À Á Â Ã Ä Å Æ Ç */
    "E", "E", "E", "E", "I", "I", "I", "I",     /* È É Ê Ë Ì Í Î Ï */
    "D", "N", "O", "O", "O", "O", "OE", "",     /* Ð Ñ Ò Ó Ô Õ Ö × */
    "O", "U", "U", "U", "UE", "Y", "TH", "SS",  /* Ø Ù Ú Û Ü Ý Þ ß */
    "A", "A", "A", "A", "AE", "A", "AE", "C",   /* à á â ã ä å æ ç */
    "E", "E", "E", "E", "I", "I", "I", "I",     /* è é ê ë ì í î ï */
    "D", "N", "O", "O", "O", "O", "OE", "",     /* ð ñ ò ó ô õ ö ÷ */
    "O", "U", "U", "U", "UE", "Y", "TH", "Y"    /* ø ù ú û ü ý þ ÿ */
};
/* U+0100 .. U+017F, base letter of each code point; '1' = IJ ligature, '2' = OE ligature */
static const char k_ext_a[] =
    "AAAAAA" "CCCCCCCC" "DDDD" "EEEEEEEEEE" "GGGGGGGG" "HHHH" "IIIIIIIIII" "11" "JJ" "KKK" "LLLLLLLLLL"
    "NNNNNNNNN" "OOOOOO" "22" "RRRRRR" "SSSSSSSS" "TTTTTT" "UUUUUUUUUUUU" "WW" "YYY" "ZZZZZZ" "S";
_Static_assert(sizeof(k_ext_a) == 129, "Latin Extended-A table must have 128 entries");
/* Generated from the Unicode 15.1 character data (decomposition, else the character name: LATIN CAPITAL/SMALL
 * LETTER [TURNED|REVERSED|...] X [WITH ...] -> X; SCHWA -> E, EZH -> Z, ESH -> S, GAMMA -> G, WYNN -> W, ...).
 * "" = a letter without an A..Z reading (tone letters, click letters, glottal stops, lambda/delta): skip the word. */
static const char k_ext_b[208][4] = {          /* U+0180 .. U+024F (Latin Extended-B) */
    "B", "B", "B", "B", "", "", "O", "C", "C", "D", "D", "D", "D", "", "E", "E",                  /* U+0180 */
    "E", "F", "F", "G", "G", "HV", "I", "I", "K", "K", "L", "", "M", "N", "N", "O",               /* U+0190 */
    "O", "O", "OI", "OI", "P", "P", "R", "", "", "S", "", "T", "T", "T", "T", "U",                /* U+01A0 */
    "U", "U", "V", "Y", "Y", "Z", "Z", "Z", "Z", "Z", "Z", "", "", "", "", "W",                   /* U+01B0 */
    "", "", "", "", "DZ", "DZ", "DZ", "LJ", "LJ", "LJ", "NJ", "NJ", "NJ", "A", "A", "I",          /* U+01C0 */
    "I", "O", "O", "U", "U", "UE", "UE", "UE", "UE", "UE", "UE", "UE", "UE", "E", "AE", "AE",     /* U+01D0 */
    "A", "A", "AE", "AE", "G", "G", "G", "G", "K", "K", "O", "O", "O", "O", "Z", "Z",             /* U+01E0 */
    "J", "DZ", "DZ", "DZ", "G", "G", "HW", "W", "N", "N", "A", "A", "AE", "AE", "O", "O",         /* U+01F0 */
    "A", "A", "A", "A", "E", "E", "E", "E", "I", "I", "I", "I", "O", "O", "O", "O",               /* U+0200 */
    "R", "R", "R", "R", "U", "U", "U", "U", "S", "S", "T", "T", "G", "G", "H", "H",               /* U+0210 */
    "N", "D", "OU", "OU", "Z", "Z", "A", "A", "E", "E", "OE", "OE", "O", "O", "O", "O",           /* U+0220 */
    "O", "O", "Y", "Y", "L", "N", "T", "J", "DB", "QP", "A", "C", "C", "L", "T", "S",             /* U+0230 */
    "Z", "", "", "B", "U", "V", "E", "E", "J", "J", "Q", "Q", "R", "R", "Y", "Y",                 /* U+0240 */
};
static const char k_ext_add[256][4] = {        /* U+1E00 .. U+1EFF (Latin Extended Additional) */
    "A", "A", "B", "B", "B", "B", "B", "B", "C", "C", "D", "D", "D", "D", "D", "D",               /* U+1E00 */
    "D", "D", "D", "D", "E", "E", "E", "E", "E", "E", "E", "E", "E", "E", "F", "F",               /* U+1E10 */
    "G", "G", "H", "H", "H", "H", "H", "H", "H", "H", "H", "H", "I", "I", "I", "I",               /* U+1E20 */
    "K", "K", "K", "K", "K", "K", "L", "L", "L", "L", "L", "L", "L", "L", "M", "M",               /* U+1E30 */
    "M", "M", "M", "M", "N", "N", "N", "N", "N", "N", "N", "N", "O", "O", "O", "O",               /* U+1E40 */
    "O", "O", "O", "O", "P", "P", "P", "P", "R", "R", "R", "R", "R", "R", "R", "R",               /* U+1E50 */
    "S", "S", "S", "S", "S", "S", "S", "S", "S", "S", "T", "T", "T", "T", "T", "T",               /* U+1E60 */
    "T", "T", "U", "U", "U", "U", "U", "U", "U", "U", "U", "U", "V", "V", "V", "V",               /* U+1E70 */
    "W", "W", "W", "W", "W", "W", "W", "W", "W", "W", "X", "X", "X", "X", "Y", "Y",               /* U+1E80 */
    "Z", "Z", "Z", "Z", "Z", "Z", "H", "T", "W", "Y", "A", "S", "S", "S", "SS", "",               /* U+1E90 */
    "A", "A", "A", "A", "A", "A", "A", "A", "A", "A", "A", "A", "A", "A", "A", "A",               /* U+1EA0 */
    "A", "A", "A", "A", "A", "A", "A", "A", "E", "E", "E", "E", "E", "E", "E", "E",               /* U+1EB0 */
    "E", "E", "E", "E", "E", "E", "E", "E", "I", "I", "I", "I", "O", "O", "O", "O",               /* U+1EC0 */
    "O", "O", "O", "O", "O", "O", "O", "O", "O", "O", "O", "O", "O", "O", "O", "O",               /* U+1ED0 */
    "O", "O", "O", "O", "U", "U", "U", "U", "U", "U", "U", "U", "U", "U", "U", "U",               /* U+1EE0 */
    "U", "U", "Y", "Y", "Y", "Y", "Y", "Y", "Y", "Y", "LL", "LL", "V", "V", "Y", "Y",             /* U+1EF0 */
};
static const char k_lig[7][4] = { "FF", "FI", "FL", "FFI", "FFL", "ST", "ST" };   /* U+FB00 .. U+FB06 */

#define PUT_FOREIGN (SIZE_MAX - 1u)   /* put_cp: a letter without an A..Z reading */
#define NORM_SKIP   (SIZE_MAX - 1u)   /* normalise: the word contains such a letter and is skipped */

/* Code points outside the mapped Latin blocks: true if cp is (taken as) a letter of another script, false for
 * everything known not to be a letter (combining marks, punctuation, symbols, spaces, private use, emoji). Without
 * the Unicode tables this is a range list; an unknown code point counts as a letter, so a word is rather skipped
 * than silently changed. */
static bool foreign_letter(uint32_t cp)
{
    static const uint32_t NONLETTER[][2] = {
        {0x02B0u, 0x036Fu},   /* spacing modifier letters (modifier apostrophes, okina), combining diacritics */
        {0x0374u, 0x0375u}, {0x037Eu, 0x037Eu}, {0x0384u, 0x0385u}, {0x0387u, 0x0387u},   /* Greek signs */
        {0x0483u, 0x0489u},   /* Cyrillic combining marks */
        {0x055Au, 0x055Fu}, {0x0589u, 0x058Au},   /* Armenian punctuation */
        {0x0591u, 0x05C7u}, {0x05F3u, 0x05F4u},   /* Hebrew points and punctuation */
        {0x0600u, 0x061Fu}, {0x064Bu, 0x066Du}, {0x0670u, 0x0670u}, {0x06D4u, 0x06D4u}, {0x06D6u, 0x06EDu},
        {0x06F0u, 0x06F9u},   /* Arabic signs, marks, digits, punctuation */
        {0x0964u, 0x096Fu},   /* Devanagari danda and digits */
        {0x1AB0u, 0x1AFFu}, {0x1DC0u, 0x1DFFu},   /* combining marks */
        {0x2000u, 0x2BFFu},   /* general punctuation, sub/superscripts, currency, letterlike and other symbols */
        {0x2E00u, 0x2E7Fu}, {0x3000u, 0x303Fu},   /* supplemental and CJK punctuation */
        {0xD800u, 0xF8FFu},   /* surrogates (never decoded), private use */
        {0xFE00u, 0xFE6Fu}, {0xFEFFu, 0xFEFFu},   /* variation selectors, compatibility forms, BOM */
        {0xFF00u, 0xFF20u}, {0xFF3Bu, 0xFF40u}, {0xFF5Bu, 0xFF65u},   /* fullwidth punctuation */
        {0xFFF0u, 0xFFFFu},   /* specials */
        {0x1F000u, 0x1FAFFu}, /* symbols, emoji */
        {0xE0000u, 0x10FFFFu} /* tags, variation selectors, private use planes */
    };
    size_t i;
    if (cp < 0x250u) return false;            /* everything below is mapped or removed by put_cp */
    for (i = 0; i < sizeof NONLETTER / sizeof NONLETTER[0]; i++)
        if (cp >= NONLETTER[i][0] && cp <= NONLETTER[i][1]) return false;
    return true;
}

/* Strict UTF-8 decoder: returns the sequence length (1..4) and the code point, or 0 for an invalid sequence
 * (stray continuation byte, overlong form, surrogate, > U+10FFFF, truncated). */
static int utf8_decode(const unsigned char *s, size_t n, uint32_t *cp)
{
    unsigned b = s[0];
    if (b < 0x80u) { *cp = b; return 1; }
    if (b < 0xC2u) return 0;
    if (b < 0xE0u) {
        if (n < 2 || (s[1] & 0xC0u) != 0x80u) return 0;
        *cp = ((b & 0x1Fu) << 6) | (s[1] & 0x3Fu);
        return 2;
    }
    if (b < 0xF0u) {
        uint32_t c;
        if (n < 3 || (s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u) return 0;
        c = ((b & 0x0Fu) << 12) | ((uint32_t)(s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
        if (c < 0x800u || (c >= 0xD800u && c <= 0xDFFFu)) return 0;
        *cp = c;
        return 3;
    }
    if (b < 0xF5u) {
        uint32_t c;
        if (n < 4 || (s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u || (s[3] & 0xC0u) != 0x80u) return 0;
        c = ((b & 0x07u) << 18) | ((uint32_t)(s[1] & 0x3Fu) << 12) | ((uint32_t)(s[2] & 0x3Fu) << 6) |
            (s[3] & 0x3Fu);
        if (c < 0x10000u || c > 0x10FFFFu) return 0;
        *cp = c;
        return 4;
    }
    return 0;
}

/* Windows-1252 byte -> code point (0 for bytes without a letter meaning) */
static uint32_t cp1252(unsigned b)
{
    if (b < 0x80u || b >= 0xA0u) return b;
    switch (b) {
    case 0x8Au: return 0x160u;  /* Š */
    case 0x8Cu: return 0x152u;  /* Œ */
    case 0x8Eu: return 0x17Du;  /* Ž */
    case 0x9Au: return 0x161u;  /* š */
    case 0x9Cu: return 0x153u;  /* œ */
    case 0x9Eu: return 0x17Eu;  /* ž */
    case 0x9Fu: return 0x178u;  /* Ÿ */
    default:    return 0;
    }
}

/* Append the A..Z form of code point cp at out[k]; returns the new length (unchanged for a non-letter), SIZE_MAX if
 * it exceeds cap, or PUT_FOREIGN for a letter without an A..Z reading. */
static size_t put_cp(uint32_t cp, char *out, size_t k, size_t cap)
{
    const char *s;
    char one[2] = { 0, 0 };
    if (cp < 0x80u) {
        if (cp >= 'a' && cp <= 'z') cp -= 32u;
        if (cp < 'A' || cp > 'Z') return k;
        one[0] = (char)cp;
        s = one;
    } else if (cp >= 0xC0u && cp <= 0xFFu) {
        s = k_latin1[cp - 0xC0u];                   /* "" here: the signs x and / (not letters) */
    } else if (cp >= 0x100u && cp <= 0x17Fu) {
        char b = k_ext_a[cp - 0x100u];
        if (b == '1') s = "IJ";
        else if (b == '2') s = "OE";
        else { one[0] = b; s = one; }
    } else if (cp >= 0x180u && cp <= 0x24Fu) {
        s = k_ext_b[cp - 0x180u];
        if (!*s) return PUT_FOREIGN;
    } else if (cp >= 0x1E00u && cp <= 0x1EFFu) {
        s = k_ext_add[cp - 0x1E00u];                /* includes U+1E9E capital sharp s -> SS */
        if (!*s) return PUT_FOREIGN;
    } else if (cp >= 0xFB00u && cp <= 0xFB06u) {
        s = k_lig[cp - 0xFB00u];
    } else if ((cp >= 0xFF21u && cp <= 0xFF3Au) || (cp >= 0xFF41u && cp <= 0xFF5Au)) {
        one[0] = (char)('A' + (cp >= 0xFF41u ? cp - 0xFF41u : cp - 0xFF21u));   /* fullwidth A..Z, a..z */
        s = one;
    } else {
        return foreign_letter(cp) ? PUT_FOREIGN : k;
    }
    for (; *s; s++) {
        if (k >= cap) return SIZE_MAX;
        out[k++] = *s;
    }
    return k;
}

/* Normalise src[0..n) into out (at most cap letters, not NUL-terminated). Returns the number of letters, SIZE_MAX if
 * the result would be longer than cap, or NORM_SKIP if the word contains a letter without an A..Z reading. */
static size_t normalise(const char *src, size_t n, char *out, size_t cap)
{
    const unsigned char *s = (const unsigned char *)src;
    size_t i = 0, k = 0, r;
    uint32_t prev = 0;                              /* previous code point (NFD umlauts) */
    bool foreign = false;
    while (i < n) {
        uint32_t cp = 0;
        int l = utf8_decode(s + i, n - i, &cp);
        if (!l) break;
        i += (size_t)l;
        if (cp == 0x0308u && (prev == 'A' || prev == 'O' || prev == 'U' || prev == 'a' || prev == 'o' || prev == 'u'))
            r = put_cp('E', out, k, cap);           /* decomposed umlaut: A/O/U + combining diaeresis -> AE OE UE */
        else
            r = put_cp(cp, out, k, cap);
        if (r == SIZE_MAX) return SIZE_MAX;
        if (r == PUT_FOREIGN) foreign = true;       /* decided after the loop: the bytes may still not be UTF-8 */
        else k = r;
        prev = cp;
    }
    if (i < n) {                                    /* not UTF-8: read the bytes as Windows-1252 */
        k = 0;
        for (i = 0; i < n; i++) {
            k = put_cp(cp1252(s[i]), out, k, cap);  /* code points <= U+017F: never PUT_FOREIGN */
            if (k == SIZE_MAX) return SIZE_MAX;
        }
        return k;
    }
    return foreign ? NORM_SKIP : k;
}

/* ------------------------------------------------------------------------------------------------------------
 * Word storage
 * ------------------------------------------------------------------------------------------------------------ */
static uint32_t word_hash(const char *s, size_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;             /* FNV-1a, then a final avalanche */
    size_t i;
    for (i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 0x100000001B3ull; }
    h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 32;
    return (uint32_t)h;
}

static uint32_t find_word(const dict *D, const char *s, uint32_t n, uint32_t h)
{
    uint32_t m, i;
    if (!D->htcap) return DICT_NONE;
    m = D->htcap - 1u;
    for (i = h & m;; i = (i + 1u) & m) {
        uint32_t slot = D->ht[i];
        const dword *w;
        if (!slot) return DICT_NONE;
        w = &D->w[slot - 1u];
        if (w->hash == h && w->len == n && memcmp(w->s, s, n) == 0) return slot - 1u;
    }
}

static int ht_grow(dict *D)
{
    uint32_t ncap = D->htcap ? D->htcap * 2u : 1024u, m, id;
    uint32_t *t;
    if (ncap == 0 || ncap > (1u << 31)) return GFX_ERR_NOMEM;
    t = (uint32_t *)calloc(ncap, sizeof *t);
    if (!t) return GFX_ERR_NOMEM;
    m = ncap - 1u;
    for (id = 0; id < D->nw; id++) {
        uint32_t i = D->w[id].hash & m;
        while (t[i]) i = (i + 1u) & m;
        t[i] = id + 1u;
    }
    free(D->ht);
    D->ht = t;
    D->htcap = ncap;
    return GFX_OK;
}

static char *arena_alloc(dict *D, size_t n)
{
    char *p;
    if (!D->nchunks || D->chunk_used + n > ARENA_CHUNK) {
        char *c;
        if (D->nchunks == D->capchunks) {
            size_t nc = D->capchunks ? D->capchunks * 2u : 16u;
            char **pp = (char **)realloc(D->chunks, nc * sizeof *pp);
            if (!pp) return NULL;
            D->chunks = pp;
            D->capchunks = nc;
        }
        c = (char *)malloc(ARENA_CHUNK);
        if (!c) return NULL;
        D->chunks[D->nchunks++] = c;
        D->chunk_used = 0;
    }
    p = D->chunks[D->nchunks - 1u] + D->chunk_used;
    D->chunk_used += n;
    return p;
}

static int insert_new(dict *D, const char *s, uint32_t n, uint32_t h, dict_lang lang, uint32_t rank)
{
    char *p;
    dword *w;
    uint32_t m, i;
    if (D->nw >= DICT_MAX_WORDS) return GFX_ERR_RANGE;
    if ((uint64_t)(D->nw + 1u) * 2u > D->htcap) {
        int rc = ht_grow(D);
        if (rc != GFX_OK) return rc;
    }
    if (D->nw == D->capw) {
        uint32_t nc = D->capw ? D->capw * 2u : 1024u;
        dword *nwp = (dword *)realloc(D->w, (size_t)nc * sizeof *nwp);
        if (!nwp) return GFX_ERR_NOMEM;
        D->w = nwp;
        D->capw = nc;
    }
    p = arena_alloc(D, (size_t)n + 1u);
    if (!p) return GFX_ERR_NOMEM;
    memcpy(p, s, n);
    p[n] = '\0';
    w = &D->w[D->nw];
    w->s = p;
    w->hash = h;
    w->rank = rank;
    w->len = (uint16_t)n;
    w->langs = (uint8_t)(1u << lang);
    w->pad_ = 0;
    m = D->htcap - 1u;
    for (i = h & m; D->ht[i]; i = (i + 1u) & m) {}
    D->ht[i] = D->nw + 1u;
    D->nw++;
    D->count[lang]++;
    if (n > D->maxlen) D->maxlen = n;
    return GFX_OK;
}

/* Add one raw entry. Returns 1 if the word became newly present in `lang`, 0 if it was already there, is shorter
 * than 2 letters or contains a letter without an A..Z reading, GFX_ERR_RANGE if it is longer than DICT_WORD_MAX
 * letters, GFX_ERR_NOMEM. */
static int add_entry(dict *D, const char *s, size_t n, dict_lang lang, uint32_t rank)
{
    char buf[DICT_WORD_MAX + 1];
    size_t k = normalise(s, n, buf, DICT_WORD_MAX);
    uint32_t h, id;
    uint8_t bit = (uint8_t)(1u << lang);
    if (k == SIZE_MAX) return GFX_ERR_RANGE;
    if (k == NORM_SKIP || k < 2) return 0;
    h = word_hash(buf, k);
    id = find_word(D, buf, (uint32_t)k, h);
    if (id != DICT_NONE) {
        dword *w = &D->w[id];
        if (rank < w->rank) w->rank = rank;
        if (w->langs & bit) return 0;
        w->langs = (uint8_t)(w->langs | bit);
        D->count[lang]++;
        return 1;
    }
    {
        int rc = insert_new(D, buf, (uint32_t)k, h, lang, rank);
        return rc < 0 ? rc : 1;
    }
}

static bool lang_ok(dict_lang lang) { return (int)lang >= 0 && (int)lang < (int)LANG_COUNT; }

dict *dict_new(void)
{
    return (dict *)calloc(1, sizeof(dict));
}

static void ac_free(dict *D)
{
    free(D->next);
    free(D->node);
    D->next = NULL;
    D->node = NULL;
    D->nodes = 0;
    D->ac_words = 0;
    D->ac_maxlen = 0;
    D->ac_built = false;
}

void dict_free(dict *D)
{
    size_t i;
    if (!D) return;
    ac_free(D);
    for (i = 0; i < D->nchunks; i++) free(D->chunks[i]);
    free(D->chunks);
    free(D->ht);
    free(D->w);
    free(D);
}

int dict_add_word(dict *D, const char *utf8_word, dict_lang lang)
{
    uint32_t rank;
    if (!D || !utf8_word || !lang_ok(lang)) return GFX_ERR_ARG;
    rank = D->next_rank[lang];
    if (D->next_rank[lang] != UINT32_MAX) D->next_rank[lang]++;
    return add_entry(D, utf8_word, strlen(utf8_word), lang, rank);
}

uint32_t dict_size(const dict *D, int lang)
{
    if (!D) return 0;
    if (lang == -1) return D->nw;
    if (lang < 0 || lang >= (int)LANG_COUNT) return 0;
    return D->count[lang];
}

const char *dict_word(const dict *D, uint32_t id)
{
    return (D && id < D->nw) ? D->w[id].s : NULL;
}

uint32_t dict_word_len(const dict *D, uint32_t id)
{
    return (D && id < D->nw) ? D->w[id].len : 0;
}

uint8_t dict_word_langs(const dict *D, uint32_t id)
{
    return (D && id < D->nw) ? D->w[id].langs : 0;
}

uint32_t dict_word_rank(const dict *D, uint32_t id)
{
    return (D && id < D->nw) ? D->w[id].rank : UINT32_MAX;
}

uint32_t dict_lookup(const dict *D, const char *upper_word)
{
    char buf[DICT_WORD_MAX + 1];
    const char *s = upper_word;
    size_t n, k, i;
    bool plain;
    if (!D || !upper_word) return DICT_NONE;
    n = strlen(upper_word);
    plain = n <= DICT_WORD_MAX;
    for (i = 0; plain && i < n; i++) plain = upper_word[i] >= 'A' && upper_word[i] <= 'Z';
    if (plain) {
        k = n;
    } else {                                        /* be lenient: normalise (identity for normalised input) */
        k = normalise(upper_word, n, buf, DICT_WORD_MAX);
        if (k == SIZE_MAX || k == NORM_SKIP) return DICT_NONE;
        s = buf;
    }
    if (k < 2) return DICT_NONE;
    return find_word(D, s, (uint32_t)k, word_hash(s, k));
}

/* ------------------------------------------------------------------------------------------------------------
 * Word list files
 * ------------------------------------------------------------------------------------------------------------ */
#ifdef _WIN32
/* UTF-8 -> UTF-16 for _wfopen; NULL if the path is not valid UTF-8 or on allocation failure. */
static wchar_t *utf8_to_wide(const char *path)
{
    const unsigned char *s = (const unsigned char *)path;
    size_t n = strlen(path), i = 0, k = 0;
    wchar_t *w = (wchar_t *)malloc((n + 1u) * sizeof *w);    /* UTF-16 units never exceed UTF-8 bytes */
    if (!w) return NULL;
    while (i < n) {
        uint32_t cp = 0;
        int l = utf8_decode(s + i, n - i, &cp);
        if (!l) { free(w); return NULL; }
        i += (size_t)l;
        if (cp >= 0x10000u) {
            cp -= 0x10000u;
            w[k++] = (wchar_t)(0xD800u + (cp >> 10));
            w[k++] = (wchar_t)(0xDC00u + (cp & 0x3FFu));
        } else {
            w[k++] = (wchar_t)cp;
        }
    }
    w[k] = 0;
    return w;
}
#endif

/* Paths are taken as UTF-8 first (the wide API on Windows), then as the native narrow encoding. */
static FILE *open_read(const char *path)
{
#ifdef _WIN32
    const unsigned char *p;
    for (p = (const unsigned char *)path; *p; p++) {
        if (*p >= 0x80u) {
            wchar_t *w = utf8_to_wide(path);
            if (w) {
                FILE *f = _wfopen(w, L"rb");
                free(w);
                if (f) return f;
            }
            break;
        }
    }
#endif
    return fopen(path, "rb");
}

static int read_all(const char *path, unsigned char **data, size_t *size)
{
    FILE *f = open_read(path);
    unsigned char *buf;
    size_t cap = (size_t)1 << 16, n = 0;
    *data = NULL;
    *size = 0;
    if (!f) return GFX_ERR_IO;
    buf = (unsigned char *)malloc(cap);
    if (!buf) { fclose(f); return GFX_ERR_NOMEM; }
    for (;;) {
        size_t got;
        if (n == cap) {
            unsigned char *nb;
            if (cap > SIZE_MAX / 2u) { free(buf); fclose(f); return GFX_ERR_NOMEM; }
            nb = (unsigned char *)realloc(buf, cap * 2u);
            if (!nb) { free(buf); fclose(f); return GFX_ERR_NOMEM; }
            buf = nb;
            cap *= 2u;
        }
        got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (got == 0) {
            if (ferror(f)) { free(buf); fclose(f); return GFX_ERR_IO; }
            break;
        }
    }
    fclose(f);
    *data = buf;
    *size = n;
    return GFX_OK;
}

/* UTF-16 (after its BOM) -> UTF-8. Unpaired surrogates become U+FFFD. */
static int utf16_to_utf8(const unsigned char *in, size_t n, bool big_endian, unsigned char **out, size_t *outn)
{
    size_t units = n / 2u, i, k = 0;
    unsigned char *o;
    if (units > (SIZE_MAX - 1u) / 3u) return GFX_ERR_NOMEM;
    o = (unsigned char *)malloc(units * 3u + 1u);   /* 1 unit -> <= 3 bytes, 2 units -> 4 bytes */
    if (!o) return GFX_ERR_NOMEM;
    for (i = 0; i < units; i++) {
        uint32_t u = big_endian ? ((uint32_t)in[2 * i] << 8) | in[2 * i + 1]
                                : ((uint32_t)in[2 * i + 1] << 8) | in[2 * i];
        uint32_t cp = u;
        if (u >= 0xD800u && u <= 0xDBFFu && i + 1u < units) {
            uint32_t u2 = big_endian ? ((uint32_t)in[2 * i + 2] << 8) | in[2 * i + 3]
                                     : ((uint32_t)in[2 * i + 3] << 8) | in[2 * i + 2];
            if (u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                cp = 0x10000u + ((u - 0xD800u) << 10) + (u2 - 0xDC00u);
                i++;
            } else {
                cp = 0xFFFDu;
            }
        } else if (u >= 0xD800u && u <= 0xDFFFu) {
            cp = 0xFFFDu;
        }
        if (cp < 0x80u) {
            o[k++] = (unsigned char)cp;
        } else if (cp < 0x800u) {
            o[k++] = (unsigned char)(0xC0u | (cp >> 6));
            o[k++] = (unsigned char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            o[k++] = (unsigned char)(0xE0u | (cp >> 12));
            o[k++] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
            o[k++] = (unsigned char)(0x80u | (cp & 0x3Fu));
        } else {
            o[k++] = (unsigned char)(0xF0u | (cp >> 18));
            o[k++] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu));
            o[k++] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
            o[k++] = (unsigned char)(0x80u | (cp & 0x3Fu));
        }
    }
    *out = o;
    *outn = k;
    return GFX_OK;
}

static bool is_blank(unsigned char c) { return c == ' ' || c == '\t' || c == '\f' || c == '\v'; }

/* One word per line, or hunspell .dic (first line = entry count). See dict.h. */
static int parse_list(dict *D, const unsigned char *p, size_t n, dict_lang lang)
{
    size_t i = 0;
    bool hun = false;
    uint32_t base = D->next_rank[lang], entries = 0;
    int added = 0;

    {   /* hunspell detection: the first line consists of digits only (surrounding blanks allowed) */
        size_t e = 0, a = 0, b;
        while (e < n && p[e] != '\n' && p[e] != '\r') e++;
        b = e;
        while (a < b && is_blank(p[a])) a++;
        while (b > a && is_blank(p[b - 1u])) b--;
        if (b > a) {
            size_t k;
            hun = true;
            for (k = a; k < b; k++) if (p[k] < '0' || p[k] > '9') { hun = false; break; }
            if (hun) i = e;
        }
    }

    while (i < n) {
        size_t e = i, a, b, k;
        int r;
        uint32_t rank;
        while (e < n && p[e] != '\n' && p[e] != '\r') e++;
        a = i;
        b = e;
        i = e + 1u;
        if (hun && a < b && p[a] == '\t') continue;           /* hunspell: tab-indented lines are comments */
        while (a < b && is_blank(p[a])) a++;
        while (b > a && is_blank(p[b - 1u])) b--;
        if (a == b || p[a] == '#') continue;
        if (hun) {
            /* word[/FLAGS][<blank>morphology], as hunspell reads it: "\/" and a '/' in the first column are
             * word characters. Morphological fields look like " po:noun", so cut at a blank that is followed
             * by two characters and a colon, or at a tab. */
            for (k = a; k < b; k++) {
                if (p[k] == '/' && k != a && p[k - 1u] != '\\') break;
                if (p[k] == '\t') break;
                if (p[k] == ' ' && k + 3u < b && p[k + 3u] == ':') break;
            }
            b = k;
        } else {
            for (k = a; k < b; k++) if (p[k] == '\t') break;  /* "word<TAB>frequency" lists */
            b = k;
        }
        rank = base + entries;
        if (rank < base) rank = UINT32_MAX;                   /* saturate */
        if (entries != UINT32_MAX) entries++;
        r = add_entry(D, (const char *)p + a, b - a, lang, rank);
        if (r == GFX_ERR_NOMEM) return r;
        if (r > 0 && added < INT_MAX) added += r;
    }
    {
        uint32_t nr = base + entries;
        D->next_rank[lang] = nr < base ? UINT32_MAX : nr;
    }
    return added;
}

int dict_load_file(dict *D, const char *path, dict_lang lang)
{
    unsigned char *data = NULL, *conv = NULL;
    size_t size = 0, off = 0;
    int rc;
    if (!D || !path || !lang_ok(lang)) return GFX_ERR_ARG;
    rc = read_all(path, &data, &size);
    if (rc != GFX_OK) return rc;
    if (size >= 2 && ((data[0] == 0xFFu && data[1] == 0xFEu) || (data[0] == 0xFEu && data[1] == 0xFFu))) {
        size_t cn = 0;
        rc = utf16_to_utf8(data + 2, size - 2u, data[0] == 0xFEu, &conv, &cn);
        free(data);
        if (rc != GFX_OK) return rc;
        data = conv;
        size = cn;
    } else if (size >= 3 && data[0] == 0xEFu && data[1] == 0xBBu && data[2] == 0xBFu) {
        off = 3;                                              /* UTF-8 byte order mark */
    }
    rc = parse_list(D, data + off, size - off, lang);
    free(data);
    return rc;
}

int dict_load_default(dict *D, const char *data_dir)
{
    static const char *const names[2] = { "words_en.txt", "words_de.txt" };
    static const dict_lang langs[2] = { LANG_EN, LANG_DE };
    const char *dir = data_dir ? data_dir : "";
    size_t dl = strlen(dir);
    char sep = strchr(dir, '\\') ? '\\' : '/';
    bool need_sep = dl > 0 && dir[dl - 1u] != '/' && dir[dl - 1u] != '\\';
    int total = 0, err = GFX_OK, f;
    if (!D) return GFX_ERR_ARG;
    for (f = 0; f < 2; f++) {
        size_t nl = strlen(names[f]);
        char *path = (char *)malloc(dl + nl + 2u);
        int r;
        if (!path) { if (err == GFX_OK) err = GFX_ERR_NOMEM; continue; }
        memcpy(path, dir, dl);
        if (need_sep) path[dl] = sep;
        memcpy(path + dl + (need_sep ? 1u : 0u), names[f], nl + 1u);
        r = dict_load_file(D, path, langs[f]);
        free(path);
        if (r < 0) { if (err == GFX_OK) err = r; }
        else total = (total > INT_MAX - r) ? INT_MAX : total + r;
    }
    return err != GFX_OK ? err : total;
}

/* ------------------------------------------------------------------------------------------------------------
 * Aho-Corasick automaton
 * ------------------------------------------------------------------------------------------------------------ */
typedef struct { const char *s; uint32_t id; uint32_t len; } sortent;

static int cmp_sortent(const void *a, const void *b)
{
    return strcmp(((const sortent *)a)->s, ((const sortent *)b)->s);
}

static bool ac_ready(const dict *D)
{
    return D->ac_built && D->ac_words == D->nw && D->next != NULL;
}

int dict_build(dict *D)
{
    sortent *S = NULL;
    uint32_t *cur = NULL, *act = NULL, *fail = NULL, *next = NULL;
    acnode *node = NULL;
    uint8_t *hasout = NULL;
    uint32_t n, nodes, nid, nact, u, v;
    uint64_t nodes64 = 1;
    size_t e, ne;
    int rc = GFX_ERR_NOMEM;

    if (!D) return GFX_ERR_ARG;
    ac_free(D);
    n = D->nw;

    if (n) {
        S = (sortent *)malloc((size_t)n * sizeof *S);
        if (!S) goto done;
        for (u = 0; u < n; u++) { S[u].s = D->w[u].s; S[u].id = u; S[u].len = D->w[u].len; }
        qsort(S, n, sizeof *S, cmp_sortent);
        /* nodes = 1 (root) + number of distinct non-empty prefixes = 1 + sum(len_i - lcp(w_{i-1}, w_i)) */
        for (u = 0; u < n; u++) {
            uint32_t l = 0;
            if (u) while (l < S[u].len && l < S[u - 1u].len && S[u].s[l] == S[u - 1u].s[l]) l++;
            nodes64 += S[u].len - l;
        }
    }
    if (nodes64 > AC_MAX_NODES) { rc = GFX_ERR_RANGE; goto done; }
    nodes = (uint32_t)nodes64;
    ne = (size_t)nodes * 26u;

    next = (uint32_t *)calloc(ne, sizeof *next);
    node = (acnode *)malloc((size_t)nodes * sizeof *node);
    fail = (uint32_t *)malloc((size_t)nodes * sizeof *fail);
    hasout = (uint8_t *)malloc(nodes);
    if (!next || !node || !fail || !hasout) goto done;
    for (u = 0; u < nodes; u++) { node[u].wid = DICT_NONE; node[u].out = DICT_NONE; }

    /* Trie, level by level over the sorted words. At depth d the words that are still active (len > d) are in
     * sorted order, so the words sharing a prefix of length d+1 are adjacent: a new node starts whenever the
     * (parent, letter) pair changes. Node ids are therefore assigned in breadth-first order. */
    if (n) {
        cur = (uint32_t *)calloc(n, sizeof *cur);
        act = (uint32_t *)malloc((size_t)n * sizeof *act);
        if (!cur || !act) goto done;
        for (u = 0; u < n; u++) act[u] = u;
    }
    nact = n;
    nid = 1;
    for (e = 0; nact; e++) {
        uint32_t pp = DICT_NONE, pc = 26u, last = 0, k, k2 = 0;
        for (k = 0; k < nact; k++) {
            uint32_t i = act[k], p = cur[i], c = (uint32_t)(S[i].s[e] - 'A');
            if (p != pp || c != pc) {
                if (nid >= nodes) { rc = GFX_ERR_RANGE; goto done; }   /* cannot happen */
                last = nid++;
                next[(size_t)p * 26u + c] = last;
                pp = p;
                pc = c;
            }
            cur[i] = last;
            if (S[i].len == e + 1u) node[last].wid = S[i].id;
            else act[k2++] = i;
        }
        nact = k2;
    }
    if (nid != nodes) { rc = GFX_ERR_RANGE; goto done; }

    /* Failure links and DFA completion in id (= BFS) order. When node u is processed, the row of fail[u]
     * (a shallower node, smaller id) is already a complete DFA row, so
     *   child v of u by letter c:  fail[v]   = delta(fail[u], c)
     *   missing letter c:          delta(u,c) = delta(fail[u], c)
     * The root's missing letters stay 0 (= root). Before u is processed, its non-zero entries are children. */
    fail[0] = 0;
    for (u = 0; u < nodes; u++) {
        uint32_t *row = next + (size_t)u * 26u;
        const uint32_t *frow = next + (size_t)fail[u] * 26u;
        uint32_t c;
        if (u == 0) {
            for (c = 0; c < 26u; c++) if (row[c]) fail[row[c]] = 0;
        } else {
            for (c = 0; c < 26u; c++) {
                if (row[c]) fail[row[c]] = frow[c];
                else row[c] = frow[c];
            }
        }
    }
    /* Output links: the nearest proper suffix that ends a word. fail[v] < v, so one forward pass suffices. */
    node[0].out = DICT_NONE;
    for (v = 1; v < nodes; v++) {
        uint32_t f = fail[v];
        node[v].out = (node[f].wid != DICT_NONE) ? f : node[f].out;
    }
    for (v = 0; v < nodes; v++) hasout[v] = (uint8_t)(node[v].wid != DICT_NONE || node[v].out != DICT_NONE);
    for (e = 0; e < ne; e++) {
        uint32_t t = next[e];
        next[e] = t * 26u | (hasout[t] ? AC_FLAG : 0u);
    }

    D->next = next;
    D->node = node;
    D->nodes = nodes;
    D->ac_words = n;
    D->ac_maxlen = D->maxlen;
    D->ac_built = true;
    next = NULL;
    node = NULL;
    rc = GFX_OK;
done:
    free(S);
    free(cur);
    free(act);
    free(fail);
    free(hasout);
    free(next);
    free(node);
    return rc;
}

/* ------------------------------------------------------------------------------------------------------------
 * Search
 * ------------------------------------------------------------------------------------------------------------ */
static int hits_grow(dict_hits *h)
{
    size_t nc = h->cap ? h->cap : 512u;
    dict_hit *nv;
    if (h->cap) {
        if (nc > SIZE_MAX / 2u / sizeof(dict_hit)) return GFX_ERR_NOMEM;
        nc *= 2u;
    }
    nv = (dict_hit *)realloc(h->v, nc * sizeof *nv);
    if (!nv) return GFX_ERR_NOMEM;
    h->v = nv;
    h->cap = nc;
    return GFX_OK;
}

/* Walk the outputs of node v for an occurrence ending at text index `end` (cyclic extension: end >= len).
 * Reports (out != NULL) or counts (*cnt) the words with len >= min_len, langs & mask and start < limit.
 * The output chain lists strictly shorter words, i.e. later starts, so both cut-offs end the walk. */
static int emit_node(const dict *D, uint32_t v, uint64_t end, uint64_t limit, uint32_t min_len, uint8_t mask,
                     uint8_t wraps, dict_hits *out, uint64_t *cnt)
{
    const acnode *nd = D->node;
    uint32_t x = (nd[v].wid != DICT_NONE) ? v : nd[v].out;
    while (x != DICT_NONE) {
        const dword *w = &D->w[nd[x].wid];
        uint64_t start;
        if (w->len < min_len) break;
        start = end + 1u - w->len;
        if (start >= limit) break;
        if (w->langs & mask) {
            if (out) {
                dict_hit *h;
                if (out->n == out->cap && hits_grow(out) != GFX_OK) return GFX_ERR_NOMEM;
                h = &out->v[out->n++];
                h->pos = start;
                h->id = nd[x].wid;
                h->len = w->len;
                h->langs = w->langs;
                h->wraps = wraps;
            } else {
                (*cnt)++;
            }
        }
        x = nd[x].out;
    }
    return GFX_OK;
}

/* Continue a scan past the end of a cyclic text: read text[0..maxlen-2] again (repeating the text if it is
 * shorter) and report the occurrences that started inside the text (start < len), i.e. those that wrap. */
static int scan_wrap(const dict *D, const unsigned char *t, uint64_t len, uint32_t s, uint32_t min_len,
                     uint8_t mask, dict_hits *out, uint64_t *cnt)
{
    const uint32_t *nx = D->next;
    uint32_t ext = D->ac_maxlen ? D->ac_maxlen - 1u : 0u, j;
    uint64_t k = 0;
    for (j = 0; j < ext; j++) {
        uint32_t c = (uint32_t)t[k] - 65u, en;
        if (++k == len) k = 0;
        if (c > 25u) break;                 /* a separator: anything found later starts after the end */
        en = nx[s + c];
        s = en & AC_MASK;
        if (en & AC_FLAG) {
            int rc = emit_node(D, s / 26u, len + j, len, min_len, mask, 1, out, cnt);
            if (rc != GFX_OK) return rc;
        }
    }
    return GFX_OK;
}

/* qual[v] = 1 iff some output of node v passes the (min_len, mask) filter. BFS order: out[v] < v. */
static uint8_t *make_qual(const dict *D, uint32_t min_len, uint8_t mask)
{
    uint8_t *q = (uint8_t *)malloc(D->nodes);
    uint32_t v;
    if (!q) return NULL;
    q[0] = 0;
    for (v = 1; v < D->nodes; v++) {
        const acnode *a = &D->node[v];
        uint8_t x = 0;
        if (a->wid != DICT_NONE) {
            const dword *w = &D->w[a->wid];
            x = (uint8_t)(w->len >= min_len && (w->langs & mask));
        }
        if (!x && a->out != DICT_NONE) x = q[a->out];
        q[v] = x;
    }
    return q;
}

/* qc[v] = number of outputs of node v that pass the filter */
static uint32_t *make_qc(const dict *D, uint32_t min_len, uint8_t mask)
{
    uint32_t *q = (uint32_t *)malloc((size_t)D->nodes * sizeof *q);
    uint32_t v;
    if (!q) return NULL;
    q[0] = 0;
    for (v = 1; v < D->nodes; v++) {
        const acnode *a = &D->node[v];
        uint32_t x = 0;
        if (a->wid != DICT_NONE) {
            const dword *w = &D->w[a->wid];
            x = (w->len >= min_len && (w->langs & mask)) ? 1u : 0u;
        }
        if (a->out != DICT_NONE) x += q[a->out];
        q[v] = x;
    }
    return q;
}

/* ---- interleaved scans for long texts ----
 * One DFA scan is a chain of dependent table loads, so it runs at the cache latency. Long texts are cut into
 * PAR_STREAMS segments by END position and the segments are scanned in lockstep, which overlaps the latencies.
 * Segment k reports the occurrences that end in [k*seg, (k+1)*seg). It starts from the root maxlen-1
 * characters before its range ("warm-up", nothing reported): the true automaton state at any position is the
 * longest suffix of the text read so far that is a trie node, at most maxlen letters long, so after maxlen-1
 * warm-up letters plus one letter of its own range a segment is in exactly the state of a single scan.
 * Concatenating the segments' hits in segment order therefore reproduces the single scan exactly, order
 * included. */
#define PAR_STREAMS 4u
#define PAR_MIN_LEN ((uint64_t)1 << 16)

static uint32_t warm_state(const uint32_t *nx, const unsigned char *t, uint64_t a, uint64_t b)
{
    uint32_t s = 0;
    for (; a < b; a++) {
        uint32_t c = (uint32_t)t[a] - 65u;
        if (c > 25u) s = 0;
        else s = nx[s + c] & AC_MASK;
    }
    return s;
}

static int hits_append(dict_hits *dst, const dict_hits *src)
{
    if (!src->n) return GFX_OK;
    while (dst->cap - dst->n < src->n) {
        if (hits_grow(dst) != GFX_OK) return GFX_ERR_NOMEM;
    }
    memcpy(dst->v + dst->n, src->v, src->n * sizeof *src->v);
    dst->n += src->n;
    return GFX_OK;
}

/* one lockstep step of one stream: letter at local index i, global end position base + i. HIT(s, e) decides
 * whether the reached node is worth walking: the per-search table qual[] (rarely set) or the output flag. */
#define PAR_HIT_QUAL(s, e) qual[(s) / 26u]
#define PAR_HIT_FLAG(s, e) ((e) & AC_FLAG)
#define PAR_STEP_COLLECT(p, s, base, H, HIT)                                                                 \
    do {                                                                                                     \
        uint32_t c_ = (uint32_t)(p)[i] - 65u;                                                                \
        if (c_ > 25u) { (s) = 0; }                                                                           \
        else {                                                                                               \
            uint32_t e_ = nx[(s) + c_];                                                                      \
            (s) = e_ & AC_MASK;                                                                              \
            if (HIT(s, e_)) {                                                                                \
                rc = emit_node(D, (s) / 26u, (base) + i, len, min_len, mask, 0, (H), NULL);                  \
                if (rc != GFX_OK) goto done;                                                                 \
            }                                                                                                \
        }                                                                                                    \
    } while (0)

/* lockstep steps between two reads of the cancel flag: PAR_STREAMS x 16 K = 64 KB of text (a nested loop, so the
 * per-letter path is unchanged) */
#define PAR_CANCEL_STEPS ((uint64_t)1 << 14)

static bool cancel_set(volatile const int *cancel) { return cancel && *cancel; }

/* qual may be NULL (then the output flags decide); cancel may be NULL */
static int scan_collect_par(const dict *D, const unsigned char *t, uint64_t len, uint32_t min_len, uint8_t mask,
                            const uint8_t *qual, dict_hits *out, uint32_t *final_state, volatile const int *cancel)
{
    const uint32_t *nx = D->next;
    uint64_t seg = len / PAR_STREAMS, w = D->ac_maxlen ? D->ac_maxlen - 1u : 0u, i, i0, i1;
    const unsigned char *p0 = t, *p1 = t + seg, *p2 = t + 2u * seg, *p3 = t + 3u * seg;
    uint32_t s0 = 0, s1, s2, s3;
    dict_hits h1 = { 0 }, h2 = { 0 }, h3 = { 0 };
    int rc = GFX_OK;
    if (w > seg) w = seg;
    s1 = warm_state(nx, t, seg - w, seg);
    s2 = warm_state(nx, t, 2u * seg - w, 2u * seg);
    s3 = warm_state(nx, t, 3u * seg - w, 3u * seg);
    if (qual) {
        for (i0 = 0; i0 < seg; i0 = i1) {
            i1 = seg - i0 > PAR_CANCEL_STEPS ? i0 + PAR_CANCEL_STEPS : seg;
            if (cancel_set(cancel)) {
                rc = GFX_ERR_CANCELLED;
                goto done;
            }
            for (i = i0; i < i1; i++) {
                PAR_STEP_COLLECT(p0, s0, 0u, out, PAR_HIT_QUAL);
                PAR_STEP_COLLECT(p1, s1, seg, &h1, PAR_HIT_QUAL);
                PAR_STEP_COLLECT(p2, s2, 2u * seg, &h2, PAR_HIT_QUAL);
                PAR_STEP_COLLECT(p3, s3, 3u * seg, &h3, PAR_HIT_QUAL);
            }
        }
        for (i = seg; i < len - 3u * seg; i++) PAR_STEP_COLLECT(p3, s3, 3u * seg, &h3, PAR_HIT_QUAL);
    } else {
        for (i0 = 0; i0 < seg; i0 = i1) {
            i1 = seg - i0 > PAR_CANCEL_STEPS ? i0 + PAR_CANCEL_STEPS : seg;
            if (cancel_set(cancel)) {
                rc = GFX_ERR_CANCELLED;
                goto done;
            }
            for (i = i0; i < i1; i++) {
                PAR_STEP_COLLECT(p0, s0, 0u, out, PAR_HIT_FLAG);
                PAR_STEP_COLLECT(p1, s1, seg, &h1, PAR_HIT_FLAG);
                PAR_STEP_COLLECT(p2, s2, 2u * seg, &h2, PAR_HIT_FLAG);
                PAR_STEP_COLLECT(p3, s3, 3u * seg, &h3, PAR_HIT_FLAG);
            }
        }
        for (i = seg; i < len - 3u * seg; i++) PAR_STEP_COLLECT(p3, s3, 3u * seg, &h3, PAR_HIT_FLAG);
    }
    *final_state = s3;
    if ((rc = hits_append(out, &h1)) == GFX_OK && (rc = hits_append(out, &h2)) == GFX_OK) rc = hits_append(out, &h3);
done:
    dict_hits_free(&h1);
    dict_hits_free(&h2);
    dict_hits_free(&h3);
    return rc;
}

#define PAR_STEP_COUNT(p, s, tot)                                                                            \
    do {                                                                                                     \
        uint32_t c_ = (uint32_t)(p)[i] - 65u;                                                                \
        if (c_ > 25u) { (s) = 0; }                                                                           \
        else { (s) = nx[(s) + c_] & AC_MASK; (tot) += qc[(s) / 26u]; }                                       \
    } while (0)

static uint64_t scan_count_par(const dict *D, const uint32_t *qc, const unsigned char *t, uint64_t len,
                               uint32_t *final_state)
{
    const uint32_t *nx = D->next;
    uint64_t seg = len / PAR_STREAMS, w = D->ac_maxlen ? D->ac_maxlen - 1u : 0u, i;
    uint64_t c0 = 0, c1 = 0, c2 = 0, c3 = 0;
    const unsigned char *p0 = t, *p1 = t + seg, *p2 = t + 2u * seg, *p3 = t + 3u * seg;
    uint32_t s0 = 0, s1, s2, s3;
    if (w > seg) w = seg;
    s1 = warm_state(nx, t, seg - w, seg);
    s2 = warm_state(nx, t, 2u * seg - w, 2u * seg);
    s3 = warm_state(nx, t, 3u * seg - w, 3u * seg);
    for (i = 0; i < seg; i++) {
        PAR_STEP_COUNT(p0, s0, c0);
        PAR_STEP_COUNT(p1, s1, c1);
        PAR_STEP_COUNT(p2, s2, c2);
        PAR_STEP_COUNT(p3, s3, c3);
    }
    for (i = seg; i < len - 3u * seg; i++) PAR_STEP_COUNT(p3, s3, c3);
    *final_state = s3;
    return c0 + c1 + c2 + c3;
}

static int scan_collect(const dict *D, const unsigned char *t, uint64_t len, bool cyclic, uint32_t min_len,
                        uint8_t mask, const uint8_t *qual, dict_hits *out, volatile const int *cancel)
{
    const uint32_t *nx = D->next;
    uint32_t s = 0;
    uint64_t i;
    int rc;
    if (len >= PAR_MIN_LEN) {
        rc = scan_collect_par(D, t, len, min_len, mask, qual, out, &s, cancel);
        if (rc != GFX_OK) return rc;
    } else if (qual) {
        /* test the per-search table, which is rarely set, instead of the output flag */
        for (i = 0; i < len; i++) {
            uint32_t c = (uint32_t)t[i] - 65u, v;
            if (c > 25u) { s = 0; continue; }
            s = nx[s + c] & AC_MASK;
            v = s / 26u;
            if (qual[v]) {
                rc = emit_node(D, v, i, len, min_len, mask, 0, out, NULL);
                if (rc != GFX_OK) return rc;
            }
        }
    } else {
        for (i = 0; i < len; i++) {
            uint32_t c = (uint32_t)t[i] - 65u, en;
            if (c > 25u) { s = 0; continue; }
            en = nx[s + c];
            s = en & AC_MASK;
            if (en & AC_FLAG) {
                rc = emit_node(D, s / 26u, i, len, min_len, mask, 0, out, NULL);
                if (rc != GFX_OK) return rc;
            }
        }
    }
    if (cyclic && len) return scan_wrap(D, t, len, s, min_len, mask, out, NULL);
    return GFX_OK;
}

static uint64_t scan_count(const dict *D, const uint32_t *qc, const unsigned char *t, uint64_t len, bool cyclic,
                           uint32_t min_len, uint8_t mask)
{
    const uint32_t *nx = D->next;
    uint32_t s = 0;
    uint64_t i, total = 0;
    if (len >= PAR_MIN_LEN) {
        total = scan_count_par(D, qc, t, len, &s);
    } else {
        for (i = 0; i < len; i++) {
            uint32_t c = (uint32_t)t[i] - 65u;
            if (c > 25u) { s = 0; continue; }
            s = nx[s + c] & AC_MASK;
            total += qc[s / 26u];
        }
    }
    if (cyclic && len) scan_wrap(D, t, len, s, min_len, mask, NULL, &total);
    return total;
}

int dict_search(const dict *D, const char *text, uint64_t len, bool cyclic, uint32_t min_len, uint8_t lang_mask,
                dict_hits *out)
{
    return dict_search_ex(D, text, len, cyclic, min_len, lang_mask, out, NULL);
}

int dict_search_ex(const dict *D, const char *text, uint64_t len, bool cyclic, uint32_t min_len, uint8_t lang_mask,
                   dict_hits *out, volatile const int *cancel)
{
    uint8_t mask = (uint8_t)(lang_mask & LANGMASK_ALL), *qual = NULL;
    size_t n0;
    int rc;
    if (!D || !out || (!text && len)) return GFX_ERR_ARG;
    if (!ac_ready(D)) return GFX_ERR_ARG;          /* dict_build missing, or words added since */
    if (cancel_set(cancel)) return GFX_ERR_CANCELLED;
    if (min_len < 1u) min_len = 1u;
    if (!len || !mask || min_len > D->ac_maxlen) return GFX_OK;
    n0 = out->n;
    if (len / QUAL_RATIO >= D->nodes) qual = make_qual(D, min_len, mask);   /* NULL: flag path, same result */
    /* texts below PAR_MIN_LEN (64 KB) are one sequential scan: the flag read above covers them */
    rc = scan_collect(D, (const unsigned char *)text, len, cyclic, min_len, mask, qual, out, cancel);
    free(qual);
    if (rc == GFX_ERR_CANCELLED) out->n = n0;     /* none of this search's hits are kept */
    return rc;
}

void dict_hits_free(dict_hits *h)
{
    if (!h) return;
    free(h->v);
    h->v = NULL;
    h->n = 0;
    h->cap = 0;
}

/* ------------------------------------------------------------------------------------------------------------
 * Statistics
 * ------------------------------------------------------------------------------------------------------------ */
double dict_word_expected(const double letter_freq[26], const char *word, uint32_t len, uint64_t text_len,
                          bool cyclic)
{
    double p = 1.0, places;
    uint32_t i;
    if (!letter_freq || !word || len == 0) return 0.0;
    for (i = 0; i < len; i++) {
        uint32_t c = (unsigned char)word[i];
        if (c >= 'a' && c <= 'z') c -= 32u;
        c -= 65u;
        if (c > 25u) return 0.0;
        p *= letter_freq[c];
    }
    places = cyclic ? (double)text_len : (text_len >= len ? (double)(text_len - len + 1u) : 0.0);
    return places * p;
}

/* log Gamma(x) for x > 0: Stirling series for x >= 15, upward recurrence below. Absolute error ~1e-14. */
static double log_gamma(double x)
{
    double shift = 0.0, r, x2;
    while (x < 15.0) { shift += log(x); x += 1.0; }
    x2 = 1.0 / (x * x);
    r = (x - 0.5) * log(x) - x + 0.91893853320467274178 /* log sqrt(2 pi) */ +
        (1.0 / 12.0 - x2 * (1.0 / 360.0 - x2 * (1.0 / 1260.0 - x2 * (1.0 / 1680.0)))) / x;
    return r - shift;
}

/* Stirling's error term log(n!) - log(sqrt(2 pi n) (n/e)^n), n > 0 */
static double stirlerr(double n)
{
    if (n > 15.0) {
        double nn = n * n;
        return (1.0 / 12.0 - (1.0 / 360.0 - (1.0 / 1260.0 - 1.0 / (1680.0 * nn)) / nn) / nn) / n;
    }
    return log_gamma(n + 1.0) - (n + 0.5) * log(n) + n - 0.91893853320467274178;
}

/* bd0(x, m) = x log(x/m) + m - x >= 0 without cancellation (Loader 2000): for x close to m use the series
 * in v = (x - m)/(x + m), x log(x/m) + m - x = (x - m) v + 2x sum_{j>=1} v^(2j+1) / (2j+1). */
static double bd0(double x, double m)
{
    if (fabs(x - m) < 0.1 * (x + m)) {
        double v = (x - m) / (x + m), s = (x - m) * v, ej = 2.0 * x * v, s1;
        int j;
        v *= v;
        for (j = 1; j < 1000; j++) {
            ej *= v;
            s1 = s + ej / (double)(2 * j + 1);
            if (s1 == s) return s1;
            s = s1;
        }
        return s;
    }
    return x * log(x / m) + m - x;
}

/* Regularised lower incomplete gamma P(a, x), a >= 1, x > 0: power series for x < a + 1, Lentz continued
 * fraction for Q = 1 - P otherwise (Numerical Recipes 6.2). The common factor x^a e^-x / Gamma(a+1) (the
 * Poisson probability of exactly a events) is evaluated in Loader's saddle-point form
 *   exp(-stirlerr(a) - bd0(a, x)) / sqrt(2 pi a),
 * which keeps full relative precision even for counts in the millions; tails below ~1e-308 underflow to 0. */
static double reg_gamma_p(double a, double x)
{
    double pre, big = a > x ? a : x;
    long it, maxit = (long)(30.0 * sqrt(big)) + 1000;
    if (x <= 0.0) return 0.0;
    pre = exp(-stirlerr(a) - bd0(a, x)) / sqrt(6.283185307179586477 * a);
    if (x < a + 1.0) {
        /* P = pre * sum_{n>=0} x^n / ((a+1)...(a+n)) */
        double ap = a, del = 1.0, sum = 1.0, r;
        for (it = 0; it < maxit; it++) {
            ap += 1.0;
            del *= x / ap;
            sum += del;
            if (del < sum * 1e-17) break;
        }
        r = sum * pre;
        return r > 1.0 ? 1.0 : r;
    } else {
        /* Q = a * pre * CF, CF = 1/(x+1-a-) 1*(1-a)/(x+3-a-) 2*(2-a)/(x+5-a-) ... */
        const double tiny = 1e-300;
        double b = x + 1.0 - a, c = 1.0 / tiny, d = 1.0 / b, h = d, q;
        for (it = 1; it < maxit; it++) {
            double an = -(double)it * ((double)it - a), del;
            b += 2.0;
            d = an * d + b;
            if (fabs(d) < tiny) d = tiny;
            c = b + an / c;
            if (fabs(c) < tiny) c = tiny;
            d = 1.0 / d;
            del = d * c;
            h *= del;
            if (fabs(del - 1.0) < 1e-16) break;
        }
        q = a * pre * h;
        return q >= 1.0 ? 0.0 : 1.0 - q;
    }
}

/* P(X >= k) for X ~ Poisson(lambda) = P(k, lambda) (regularised lower incomplete gamma), k integer */
static double poisson_tail(double lambda, double k)
{
    if (k <= 0.0) return 1.0;
    if (!(lambda > 0.0)) return 0.0;
    return reg_gamma_p(k, lambda);
}

double dict_poisson_tail(double lambda, uint64_t k)
{
    return poisson_tail(lambda, (double)k);
}

/* Pearson chi2 of the counts against N * ref, unshifted and for the best Caesar shift s: the text shifted back
 * by s (letter c -> c - s), i.e. plain letter d is observed cnt[(d + s) mod 26] times. */
static void chi2_caesar(const uint64_t cnt[26], uint64_t N, const double ref[26], double *chi0, int *best,
                        double *bestchi)
{
    double nd = (double)N, bc = 0.0;
    int s, d, bs = 0;
    *chi0 = 0.0;
    *best = 0;
    *bestchi = 0.0;
    if (!N) return;
    for (s = 0; s < 26; s++) {
        double x = 0.0;
        for (d = 0; d < 26; d++) {
            double ex = nd * ref[d], o = (double)cnt[(d + s) % 26];
            x += (o - ex) * (o - ex) / ex;
        }
        if (s == 0) *chi0 = x;
        if (s == 0 || x < bc) { bc = x; bs = s; }
    }
    *best = bs;
    *bestchi = bc;
}

static void add_run(uint64_t r, uint32_t maxw, uint64_t *hist, uint64_t *big_cnt, uint64_t *big_sum)
{
    if (!r) return;
    if (r < maxw) hist[r]++;
    else { (*big_cnt)++; *big_sum += r; }
}

/* W[m] (1 <= m <= maxw) = number of length-m windows of the text that consist of letters only; cyclic texts
 * also count the windows that wrap around the end. Without non-letters: L - m + 1 (0 if negative), or L for a
 * cyclic text. A run of r letters contributes max(0, r - m + 1). */
static void letter_windows(const unsigned char *t, uint64_t len, bool cyclic, uint32_t maxw, double *W)
{
    uint64_t hist[DICT_WORD_MAX + 1];
    uint64_t big_cnt = 0, big_sum = 0, run = 0, first_run = 0, i;
    bool seen_sep = false;
    uint32_t m, r;
    memset(hist, 0, sizeof hist);
    for (m = 0; m <= maxw; m++) W[m] = 0.0;
    if (!len || !maxw) return;
    for (i = 0; i < len; i++) {
        if ((uint32_t)t[i] - 65u <= 25u) { run++; continue; }
        if (!seen_sep) { first_run = run; seen_sep = true; }
        else add_run(run, maxw, hist, &big_cnt, &big_sum);
        run = 0;
    }
    if (!seen_sep) {
        if (cyclic) { for (m = 1; m <= maxw; m++) W[m] = (double)len; return; }
        add_run(len, maxw, hist, &big_cnt, &big_sum);
    } else if (cyclic) {
        add_run(first_run + run, maxw, hist, &big_cnt, &big_sum);   /* the head and the tail join */
    } else {
        add_run(first_run, maxw, hist, &big_cnt, &big_sum);
        add_run(run, maxw, hist, &big_cnt, &big_sum);
    }
    for (m = 1; m <= maxw; m++) {
        double s = (double)big_sum - (double)(m - 1u) * (double)big_cnt;   /* all big runs have r >= maxw >= m */
        for (r = m; r < maxw; r++) s += (double)hist[r] * (double)(r - m + 1u);
        W[m] = s;
    }
}

void dict_letter_windows(const char *text, uint64_t len, bool cyclic, uint32_t maxw, double *W)
{
    if (!W) return;
    if (maxw > DICT_WORD_MAX) maxw = DICT_WORD_MAX;
    letter_windows((const unsigned char *)(text ? text : ""), text ? len : 0, cyclic, maxw, W);
}

/* Uniform integer in [0, bound), bound >= 1, from gfx_splitmix64 without modulo bias: Lemire's multiply-shift
 * with rejection on the high 32 bits for bound <= 2^32, plain rejection sampling above. */
static uint64_t rand_below(uint64_t *st, uint64_t bound)
{
    if (bound <= 0xFFFFFFFFull) {
        uint32_t b = (uint32_t)bound, l;
        uint64_t m = (gfx_splitmix64(st) >> 32) * (uint64_t)b;
        l = (uint32_t)m;
        if (l < b) {
            uint32_t thr = (0u - b) % b;            /* 2^32 mod b */
            while (l < thr) {
                m = (gfx_splitmix64(st) >> 32) * (uint64_t)b;
                l = (uint32_t)m;
            }
        }
        return m >> 32;
    } else {
        uint64_t thr = (0ull - bound) % bound, r;   /* 2^64 mod bound */
        do { r = gfx_splitmix64(st); } while (r < thr);
        return r % bound;
    }
}

/* Fisher-Yates over a[0..n): for i = n-1 down to 1 swap a[i] with a[rand_below(i + 1)]. The random indices of
 * a block are drawn first and their cache lines prefetched, so the cache misses of a long text overlap (about
 * 3x faster on 50 MB); the swaps then run in exactly the Fisher-Yates order, so the result is unchanged. */
static void shuffle_bytes(unsigned char *a, uint64_t n, uint64_t *rng)
{
    enum { BLK = 128 };
    uint64_t j[BLK], i;
    if (n < 2) return;
    i = n - 1u;
    while (i > 0) {
        uint32_t b = i < (uint64_t)BLK ? (uint32_t)i : (uint32_t)BLK, k;
        for (k = 0; k < b; k++) {
            j[k] = rand_below(rng, i - k + 1u);     /* the draw for index i - k */
            DICT_PREFETCH(a + j[k]);
        }
        for (k = 0; k < b; k++) {
            uint64_t x = i - k;
            unsigned char tmp = a[x];
            a[x] = a[j[k]];
            a[j[k]] = tmp;
        }
        i -= b;
    }
}

void dict_stats_compute(const dict *D, const char *text, uint64_t len, bool cyclic, uint32_t min_len,
                        uint8_t lang_mask, const dict_hits *hits, uint32_t shuffles, uint64_t seed, dict_stats *out)
{
    dict_stats_compute_ex(D, text, len, cyclic, min_len, lang_mask, hits, shuffles, seed, out, NULL);
}

void dict_stats_compute_ex(const dict *D, const char *text, uint64_t len, bool cyclic, uint32_t min_len,
                           uint8_t lang_mask, const dict_hits *hits, uint32_t shuffles, uint64_t seed, dict_stats *out,
                           volatile const int *cancel)
{
    const unsigned char *t = (const unsigned char *)text;
    uint8_t mask = (uint8_t)(lang_mask & LANGMASK_ALL);
    uint64_t cnt[26], N = 0, i;
    double f[26], W[DICT_WORD_MAX + 1];
    uint32_t b;
    int c;

    if (!out) return;
    memset(out, 0, sizeof *out);
    if (cancel_set(cancel)) {
        out->cancelled = true;
        return;
    }
    if (!t) len = 0;
    out->text_len = len;
    memset(cnt, 0, sizeof cnt);
    for (i = 0; i < len; i++) {
        uint32_t x = (uint32_t)t[i] - 65u;
        if (x <= 25u) cnt[x]++;
    }
    for (c = 0; c < 26; c++) N += cnt[c];
    out->letters = N;
    for (c = 0; c < 26; c++) f[c] = N ? (double)cnt[c] / (double)N : 0.0;
    for (c = 0; c < 26; c++) out->letter_freq[c] = f[c];
    if (N >= 2) {
        double s = 0.0;
        for (c = 0; c < 26; c++) s += (double)cnt[c] * ((double)cnt[c] - 1.0);
        out->ioc = s / ((double)N * ((double)N - 1.0));
    }
    chi2_caesar(cnt, N, k_ref_en, &out->chi2_en, &out->caesar_en, &out->caesar_chi2_en);
    chi2_caesar(cnt, N, k_ref_de, &out->chi2_de, &out->caesar_de, &out->caesar_chi2_de);
    out->poisson_p = 1.0;
    if (!D) return;
    if (min_len < 1u) min_len = 1u;

    /* expected accidental hits (SPEC 7.4): sum over the words of (letter-only windows of its length) *
     * prod f(letter); without non-letters that is (L - |w| + 1) * prod f, or L * prod f for cyclic texts */
    if (mask && N) {
        uint32_t id;
        letter_windows(t, len, cyclic, D->maxlen, W);
        for (id = 0; id < D->nw; id++) {
            const dword *w = &D->w[id];
            double p;
            uint32_t k;
            if (w->len < min_len || !(w->langs & mask)) continue;
            p = W[w->len];
            for (k = 0; k < w->len && p > 0.0; k++) p *= f[w->s[k] - 'A'];
            b = w->len < DICT_MAXLEN_STATS ? w->len : DICT_MAXLEN_STATS;
            out->expected_by_len[b] += p;
        }
    }

    /* observed hits by length (the given hits under the same filter, or a search of our own) */
    {
        dict_hits own = { 0 };
        const dict_hits *H = hits;
        size_t k;
        if (!H && ac_ready(D)) {
            const int rs = dict_search_ex(D, text, len, cyclic, min_len, mask, &own, cancel);
            if (rs == GFX_OK) H = &own;
            else if (rs == GFX_ERR_CANCELLED) {
                dict_hits_free(&own);
                out->cancelled = true;
                return;
            }
        }
        if (H) {
            for (k = 0; k < H->n; k++) {
                const dict_hit *h = &H->v[k];
                if (h->len < min_len || !(h->langs & mask) || (h->wraps && !cyclic)) continue;
                b = h->len < DICT_MAXLEN_STATS ? h->len : DICT_MAXLEN_STATS;
                if (out->observed_by_len[b] != UINT32_MAX) out->observed_by_len[b]++;
            }
        }
        dict_hits_free(&own);
    }
    for (b = 0; b <= DICT_MAXLEN_STATS; b++) {
        out->expected_total += out->expected_by_len[b];
        out->observed_total += (double)out->observed_by_len[b];
    }
    out->poisson_p = poisson_tail(out->expected_total, out->observed_total);

    /* shuffle baseline: Fisher-Yates permutations of the letters (non-letters stay in place), counted with the
     * automaton; mean and sample standard deviation over the permutations (Welford) */
    if (shuffles && ac_ready(D)) {
        double mean = 0.0, m2 = 0.0;
        uint32_t k;
        if (!N || !mask || min_len > D->ac_maxlen) {
            out->shuffles = shuffles;              /* nothing can match: every permutation counts 0 */
        } else {
            uint32_t *qc = make_qc(D, min_len, mask);
            unsigned char *buf = (unsigned char *)malloc((size_t)len);
            unsigned char *lett = (N < len) ? (unsigned char *)malloc((size_t)N) : NULL;
            if (qc && buf && (N == len || lett)) {
                uint64_t rng = seed, q;
                memcpy(buf, t, (size_t)len);
                if (lett) for (i = 0, q = 0; i < len; i++) if ((uint32_t)t[i] - 65u <= 25u) lett[q++] = t[i];
                for (k = 0; k < shuffles; k++) {
                    double x, dlt;
                    if (cancel_set(cancel)) {
                        out->cancelled = true;
                        break;
                    }
                    /* each permutation continues from the previous one: Fisher-Yates yields a uniformly random
                     * arrangement whatever the starting order, and no copy is needed */
                    if (lett) {
                        shuffle_bytes(lett, N, &rng);
                        for (i = 0, q = 0; i < len; i++) if ((uint32_t)t[i] - 65u <= 25u) buf[i] = lett[q++];
                    } else {
                        shuffle_bytes(buf, len, &rng);
                    }
                    x = (double)scan_count(D, qc, buf, len, cyclic, min_len, mask);
                    dlt = x - mean;
                    mean += dlt / (double)(k + 1u);
                    m2 += dlt * (x - mean);
                }
                out->shuffles = k;                 /* = shuffles unless the cancel flag stopped the loop */
                out->shuffle_mean = mean;
                out->shuffle_sd = k > 1u ? sqrt(m2 / (double)(k - 1u)) : 0.0;
                if (out->shuffle_sd > 0.0) out->z_shuffle = (out->observed_total - mean) / out->shuffle_sd;
            }
            free(qc);
            free(buf);
            free(lett);
        }
    }
}
