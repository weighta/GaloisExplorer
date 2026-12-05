/* dict.h - dictionary (English, German, user lists), Aho-Corasick search, noise statistics. SPEC 7. */
#ifndef DICT_H
#define DICT_H

#include "gfx_common.h"

typedef enum { LANG_EN = 0, LANG_DE = 1, LANG_USER = 2, LANG_COUNT = 3 } dict_lang;
#define LANGMASK_ALL 0x07u

typedef struct dict dict;   /* opaque */

dict *dict_new(void);
void  dict_free(dict *D);
/* Normalise (uppercase, Ä->AE Ö->OE Ü->UE ß->SS also in decomposed form, other Latin letters -> base letters, drop
 * non-letters) and add. Words shorter than 2 letters after normalisation, and words containing a letter without an
 * A..Z reading (Greek, Cyrillic, ...), are ignored. A word present in several languages keeps one id with several
 * language bits. */
int   dict_add_word(dict *D, const char *utf8_word, dict_lang lang);
/* Load a word list: one word per line (UTF-8, '#' comment lines skipped) or hunspell .dic
 * (first line = count, "/FLAGS" suffixes stripped). Returns the number of words added or an error. */
int   dict_load_file(dict *D, const char *path, dict_lang lang);
/* data_dir/words_en.txt (LANG_EN) and data_dir/words_de.txt (LANG_DE). Returns total words or an error. */
int   dict_load_default(dict *D, const char *data_dir);
/* Build the automaton. Must be called after adding words and before searching. */
int   dict_build(dict *D);

uint32_t    dict_size(const dict *D, int lang /* -1 = all */);
const char *dict_word(const dict *D, uint32_t id);
uint32_t    dict_word_len(const dict *D, uint32_t id);
uint8_t     dict_word_langs(const dict *D, uint32_t id);        /* bitmask of 1u << dict_lang */
/* word frequency rank within its list (0 = most common, i.e. line order of the source file) */
uint32_t    dict_word_rank(const dict *D, uint32_t id);
/* exact lookup of a normalised word; returns id or UINT32_MAX */
uint32_t    dict_lookup(const dict *D, const char *upper_word);

typedef struct {
    uint64_t pos;       /* start position in the searched text */
    uint32_t id;        /* word id */
    uint16_t len;
    uint8_t  langs;     /* language bits of the word */
    uint8_t  wraps;     /* 1 if the occurrence wraps around the end of a cyclic text */
} dict_hit;
typedef struct { dict_hit *v; size_t n, cap; } dict_hits;

/* All occurrences (overlapping) of dictionary words with len >= min_len whose language bits intersect lang_mask.
 * Characters other than 'A'..'Z' break words. cyclic: also report words that wrap from the end to the start.
 * Appends to *out (initialise with {0}). Returns GFX_OK or GFX_ERR_NOMEM. */
int  dict_search(const dict *D, const char *text, uint64_t len, bool cyclic, uint32_t min_len, uint8_t lang_mask,
                 dict_hits *out);
/* dict_search with a cancel flag (may be NULL: then exactly dict_search), read before the search and every 64 KB of
 * text: a set flag ends it with GFX_ERR_CANCELLED and *out as it was on entry (no hits of this search are kept) */
int  dict_search_ex(const dict *D, const char *text, uint64_t len, bool cyclic, uint32_t min_len, uint8_t lang_mask,
                    dict_hits *out, volatile const int *cancel);
void dict_hits_free(dict_hits *h);

#define DICT_MAXLEN_STATS 32
typedef struct {
    uint64_t text_len;
    uint64_t letters;                      /* A..Z characters counted */
    double letter_freq[26];
    double ioc;                            /* index of coincidence */
    double chi2_en, chi2_de;               /* vs reference letter frequencies */
    int    caesar_en, caesar_de;           /* best shift (0..25) under chi2 */
    double caesar_chi2_en, caesar_chi2_de;
    uint32_t observed_by_len[DICT_MAXLEN_STATS + 1];   /* index = min(len, 32) */
    double   expected_by_len[DICT_MAXLEN_STATS + 1];
    double expected_total, observed_total;
    double poisson_p;                      /* P(X >= observed_total), X ~ Poisson(expected_total) */
    uint32_t shuffles;
    double shuffle_mean, shuffle_sd, z_shuffle;
    /* What the shuffle baseline permuted: DICT_NULL_LETTERS (dict_stats_compute), or one of the structure-aware
     * baselines of insight_stream_stats (insight.h). period_reps > 1: the stream is exactly periodic and repeats that
     * often (set by insight_stream_stats; 0 = not examined). */
    uint32_t null_kind;
    uint32_t period_reps;
    /* stopped by a cancel flag (dict_stats_compute_ex, insight_stream_stats_ex): the numbers are not valid */
    bool cancelled;
} dict_stats;
#define DICT_NULL_LETTERS        0u   /* letters permuted, non-letters in place (dict_stats_compute) */
#define DICT_NULL_LETTERS_PERIOD 1u   /* letters permuted inside one period, which is then repeated */
#define DICT_NULL_RUNES          2u   /* runes29: whole runes permuted (each keeps its 1-2 letters) */
#define DICT_NULL_MINOR_CLASSES  3u   /* MICRO: classes of equal minors permuted across planets (SPEC 4.3) */

/* Statistics for one search (SPEC 7.4). shuffles = number of random permutations for the empirical
 * baseline (0 = skip). Deterministic for a given seed. */
void dict_stats_compute(const dict *D, const char *text, uint64_t len, bool cyclic, uint32_t min_len,
                        uint8_t lang_mask, const dict_hits *hits, uint32_t shuffles, uint64_t seed, dict_stats *out);
/* dict_stats_compute with a cancel flag (may be NULL), read before the work, in its own word search (every 64 KB) and
 * between shuffles: a set flag returns at once with out->cancelled = true (the numbers are then not valid) */
void dict_stats_compute_ex(const dict *D, const char *text, uint64_t len, bool cyclic, uint32_t min_len,
                           uint8_t lang_mask, const dict_hits *hits, uint32_t shuffles, uint64_t seed, dict_stats *out,
                           volatile const int *cancel);
/* expected accidental count of one word in a text with the given letter frequencies. text_len counts the
 * placements as L - len + 1 (cyclic: L); for a text with non-letters use dict_letter_windows instead. */
double dict_word_expected(const double letter_freq[26], const char *word, uint32_t len, uint64_t text_len, bool cyclic);
/* W[m] for 1 <= m <= maxw (maxw <= 255): the number of windows of m letters that consist of letters 'A'..'Z' only
 * (the placements of an m-letter word, as used by dict_stats_compute; cyclic texts also count wrapping windows).
 * W[0] = 0. */
void dict_letter_windows(const char *text, uint64_t len, bool cyclic, uint32_t maxw, double *W);
/* P(X >= k) for X ~ Poisson(lambda) (the poisson_p of dict_stats) */
double dict_poisson_tail(double lambda, uint64_t k);
/* reference letter frequencies (fractions summing to 1) */
const double *dict_ref_freq(dict_lang lang);

#endif
