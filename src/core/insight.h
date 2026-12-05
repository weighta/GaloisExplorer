/* insight.h - suggestions and analysis for one solar system (the "decode assistant"). SPEC 3.5, 4.2, 5, 7.4. */
#ifndef INSIGHT_H
#define INSIGHT_H

#include "chain.h"
#include "extrap.h"
#include "dict.h"
#include "encode.h"

typedef enum { INS_INFO = 0, INS_NOTABLE = 1, INS_STRIKING = 2 } insight_level;
typedef enum {
    INSK_CHAIN = 0, INSK_SYMMETRY, INSK_DET_BLOCKS, INSK_JK, INSK_SUBFIELD, INSK_WORDS, INSK_STATS,
    INSK_NUMEROLOGY, INSK_TIP
} insight_kind;

typedef struct {
    insight_level level;
    insight_kind kind;
    uint32_t planet;          /* chain planet index to fly to, UINT32_MAX = none */
    char text[512];           /* at most 500 bytes of UTF-8 (longer texts end in "...") */
} insight;
typedef struct { insight *v; size_t n, cap; } insights;

void insights_add(insights *I, insight_level lv, insight_kind kd, uint32_t planet, const char *fmt, ...);
void insights_free(insights *I);

/* DET-stream block structure of a loop (SPEC 4.2): least b >= 1 with det[j+b] = mu * det[j] for all j
 * (indices mod loop length). Returns false if the chain is not a loop or no such b < loop length exists. */
bool insight_det_blocks(const chain_t *C, uint32_t *block_len, gf_limb *mu /* w limbs */, uint64_t *period);

/* Build suggestions for one solar system. Any of si, xs, D, hits, st may be NULL (that part is skipped).
 * xs, hits and st, when given, are arrays of XS_COUNT entries indexed by xs_kind.
 * Facts are stated with their status (proven / observed); word hits are described relative to the
 * expected accidental count (SPEC 7.4) and never presented as evidence of a message. st should come from
 * insight_stream_stats: with plain dict_stats_compute results the MICRO and runes29 verdicts are withheld. */
void insight_solar(const chain_t *C, const start_info *si, const xstream *xs, const dict *D,
                   const dict_hits *hits, const dict_stats *st, insights *out);

/* ---- statistics of a stream (SPEC 7.4) ---- */

/* dict_stats_compute for one stream (X->text, X->text_len, X->cyclic) with a shuffle baseline that keeps what the
 * i.i.d. letter model ignores (SPEC 7.4):
 *   MICRO (n >= 3)  classes of minors that are equal (or equal up to sign) within a planet are permuted across the
 *                   planets as whole units (DICT_NULL_MINOR_CLASSES);
 *   runes29         runes are permuted (each keeps its 1-2 letters, so digraphs stay intact; DICT_NULL_RUNES); the
 *                   observed hits, the expected counts and the baseline count only words that start and end on rune
 *                   boundaries (hits that cut a rune are ignored even if the caller kept them);
 *   periodic loops  (the stream repeats exactly, period_reps times per lap) the permutation acts on one period,
 *                   which is then repeated (DICT_NULL_LETTERS_PERIOD for plain letters);
 *   otherwise       exactly dict_stats_compute (letters permuted, DICT_NULL_LETTERS).
 * The other fields (expected counts by the SPEC formula, IoC, chi2, Poisson tail) are dict_stats_compute's. */
void insight_stream_stats(const xstream *X, const dict *D, uint32_t min_len, uint8_t lang_mask,
                          const dict_hits *hits, uint32_t shuffles, uint64_t seed, dict_stats *out);
/* insight_stream_stats with a cancel flag (may be NULL: then exactly insight_stream_stats), read before the work, every
 * 64 KB of each word search and between shuffles: a set flag returns at once with out->cancelled = true (the numbers
 * are then not valid). The app's solar jobs pass their cancel flag, so a detached job stops in its statistics. */
void insight_stream_stats_ex(const xstream *X, const dict *D, uint32_t min_len, uint8_t lang_mask,
                             const dict_hits *hits, uint32_t shuffles, uint64_t seed, dict_stats *out,
                             volatile const int *cancel);
/* Index of coincidence of uniformly random field values under this stream's letter mapping: 1/26 only when the
 * values cover many multiples of 26 (mod26 over GF(13) gives 1/13; runes29 letters are far from uniform). */
double insight_random_ioc(const xstream *X);
/* runes29: remove the hits that start or end inside a rune's transliteration (xstream_window_aligned), keeping the
 * order; other streams are unchanged. Returns the number removed. Call it after dict_search (the app, mgfe_cli). */
size_t insight_keep_rune_aligned(const xstream *X, dict_hits *h);
/* W[m] for 1 <= m <= maxw (maxw <= 255): the placements of an m-letter word in the stream, as dict_letter_windows,
 * except that a runes29 stream counts only windows that start and end on rune boundaries (SPEC 7.4). W[0] = 0. */
void insight_stream_windows(const xstream *X, uint32_t maxw, double *W);
/* SPEC 7.4 "notable" with the look-elsewhere effect: true when the expected number of accidental hits of any word of
 * this length (st->expected_by_len) is below 0.01. This implies the SPEC condition (per-word expected below 0.01)
 * and keeps every 5-letter hit of a stream of 100,000 letters from being "notable". */
bool insight_word_notable(const dict_stats *st, uint32_t len);

/* ---- the numbers behind a stream's verdict (added for the app's Words tab; insight_solar uses the same code) ----
 * A stream that repeats exactly R times per lap is judged per period (counts / R); MICRO and runes29 are judged
 * against the mean of their structure-aware baseline; the variance includes the chain-to-chain spread (SPEC 7.4). */
enum { INSV_NOT_JUDGED = 0, INSV_CHANCE, INSV_FEWER, INSV_SOMEWHAT_MORE, INSV_MORE };
typedef struct {
    bool   judged;           /* false: MICRO / runes29 without their structure-aware baseline */
    int    verdict;          /* INSV_* */
    double reps;             /* exact repetitions of the stream per lap (1 = none) */
    double observed;         /* hits per period */
    double expected;         /* per period: the SPEC 7.4 expectation, or the structure-aware baseline mean */
    bool   baseline_mean;    /* expected is the baseline mean (MICRO, runes29) */
    double p_more, p_less;   /* the tails the verdict used */
    bool   normal_tails;     /* expected >= 25: normal tails with the chain spread; else Poisson tails */
    double chain_spread;     /* fraction of the mean added to the variance */
    bool   have_z, z_ok;     /* z_ok: at least 5 hits per period observed and in the baseline */
    double z;                /* per period, with the chain spread (the plain shuffle z is dict_stats.z_shuffle) */
    double ioc;              /* index of coincidence of one period (the lap's when the stream does not repeat) */
    double random_ioc;       /* insight_random_ioc */
    bool   language_ioc;     /* the English / German values apply (mod26 over a large field, not MICRO) */
    bool   profile_en, profile_de;   /* the letter profile itself is close to the language (chi2 per letter <= 0.5;
                                        English-like letters give 0.002-0.13, a stream confined to 16 letters or with
                                        30 % 'A' 2.7-13): an IoC near a language's value counts as language-like only
                                        then, otherwise it is a skew from the algebraic structure */
} insight_judgement;
/* kind = xs_kind of the stream, n = matrix size; X may be NULL (then a periodic stream is not detected unless
 * S->period_reps says so). */
void insight_stream_judgement(const xstream *X, int kind, uint32_t n, const dict_stats *S, insight_judgement *out);
/* Classes of equal (or opposite) 2x2 minors of an n x n circulant in SPEC 4.3 slot order: cls[s] = class of slot s,
 * neg[s] = 1 if minor s is minus its class representative, rep[2c + neg] = first slot of class c with that sign
 * (UINT32_MAX if none). Arrays: C(n,2)^2 entries (rep: twice that). Returns the number of classes (0 on failure). */
uint32_t insight_micro_classes(uint32_t n, uint16_t *cls, uint8_t *neg, uint32_t *rep);

#endif
