/* mgfe_cli.c - command-line research tool of the Multi-Galois Field Explorer (MGFE). See docs/SPEC.md.
 *
 *   mgfe_cli help [command]
 *   mgfe_cli irr <p> <k> [--limit N] [--sample N] [--seed N] [--fmt dec|hex|poly]
 *   mgfe_cli chain <p> <k> <irr|first> <text> [--enc E] [--n N|len] [--map M] [--rule R] [--max N] [--rows N] [--back]
 *                  [--fmt dec|hex|poly] [--fold]
 *   mgfe_cli streams ... [--stream row|det|micro|all] [--letters mod26|a1|runes] [--count N] [--back] [--max-values N]
 *   mgfe_cli words ... [--min N] [--shuffles N] [--lang en|de|all] [--data DIR] [--dict FILE]
 *   mgfe_cli galaxy <p> <k> <text> [--limit N] [--sample N] [--max N] [--device cpu|gpu|auto] [--validate] [--threads N]
 *   mgfe_cli fit <text> [--enc E] [--n N|len] [--map M] [--max-q N]
 *   mgfe_cli bench <p> <k> [--n N] [--seconds S]
 *   mgfe_cli numerology <text>
 *
 * Defaults follow the app (SPEC 2.1, 2.2, 2.5): --enc auto, --n len, --map direct (literal rows: the first n symbols are
 * the row, never summed), --fmt dec. A field that cannot hold the row (its largest symbol >= q; Spread with k >= 2:
 * >= p) is refused with exit code 2 unless --fold (the earlier folding mod q).
 *
 * Options may appear in any order, before or after the positional arguments; "--name=value" also works and "--"
 * ends option parsing. Exit codes: 0 ok, 1 runtime error, 2 usage error or a field that cannot hold the row,
 * 3 interrupted (Ctrl+C), 4 CPU/GPU validation mismatch.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <inttypes.h>
#include <signal.h>
#ifdef _WIN32
#include <io.h>
#define CLI_ISATTY(f) _isatty(_fileno(f))
#else
#include <unistd.h>
#define CLI_ISATTY(f) isatty(fileno(f))
#endif

#include "gfx_common.h"
#include "gf.h"
#include "poly.h"
#include "mat.h"
#include "chain.h"
#include "encode.h"
#include "extrap.h"
#include "dict.h"
#include "numerology.h"
#include "insight.h"
#include "threads.h"
#include "batch.h"
#include "gpu.h"

#define EXIT_RUNTIME 1
#define EXIT_USAGE 2
#define EXIT_INTERRUPTED 3
#define EXIT_MISMATCH 4

#define DEFAULT_MAX_PLANETS 200000u /* SPEC 8.3 */
#define DEFAULT_ENUM_LIMIT 4096u    /* SPEC 8.2 */
#define DEFAULT_SAMPLE 256u

/* ================================================================================================
 * Interruption. The only mutable global of this tool: a signal handler receives no context pointer, so Ctrl+C can
 * reach the running computation only through a static flag, which is handed to the core as its cancel flag.
 * ================================================================================================ */
static volatile sig_atomic_t g_interrupted = 0;
_Static_assert(sizeof(sig_atomic_t) == sizeof(int), "sig_atomic_t must be an int to serve as the core's cancel flag");

static void on_sigint(int sig)
{
    (void)sig;
    g_interrupted = 1;
    signal(SIGINT, SIG_DFL); /* a second Ctrl+C ends the process at once */
}

static volatile const int *cancel_flag(void)
{
    return (volatile const int *)&g_interrupted;
}

/* ================================================================================================
 * Small utilities: growable strings, case-insensitive matching, number parsing
 * ================================================================================================ */

typedef struct {
    char *s;
    size_t len, cap;
    bool failed;
} sbuf;

static void sb_init(sbuf *b)
{
    b->s = NULL;
    b->len = b->cap = 0;
    b->failed = false;
}

static void sb_free(sbuf *b)
{
    free(b->s);
    sb_init(b);
}

static const char *sb_str(const sbuf *b)
{
    return b->s ? b->s : "";
}

static void sb_addf(sbuf *b, const char *fmt, ...)
{
    va_list ap;
    int need;
    if (b->failed) return;
    va_start(ap, fmt);
    need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) return;
    if (b->len + (size_t)need + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 128;
        char *ns;
        while (nc < b->len + (size_t)need + 1) nc *= 2;
        ns = (char *)realloc(b->s, nc);
        if (!ns) {
            b->failed = true;
            return;
        }
        b->s = ns;
        b->cap = nc;
    }
    va_start(ap, fmt);
    vsnprintf(b->s + b->len, b->cap - b->len, fmt, ap);
    va_end(ap);
    b->len += (size_t)need;
}

static int lower_c(int ch)
{
    return (ch >= 'A' && ch <= 'Z') ? ch + 32 : ch;
}

static bool streq_ci(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = lower_c((unsigned char)*a), y = lower_c((unsigned char)*b);
        if (x != y) return false;
        if (!x) return true;
    }
}

static bool startswith_ci(const char *s, const char *prefix)
{
    for (; *prefix; s++, prefix++)
        if (lower_c((unsigned char)*s) != lower_c((unsigned char)*prefix)) return false;
    return true;
}

/* index of s in a NULL-terminated list of names (case-insensitive), or -1 */
static int name_index(const char *s, const char *const *names)
{
    for (int i = 0; names[i]; i++)
        if (streq_ci(s, names[i])) return i;
    return -1;
}

/* unsigned decimal (or 0x hexadecimal) integer, the whole string, no sign */
static bool parse_u64(const char *s, uint64_t *out)
{
    uint64_t v = 0;
    int base = 10, digits = 0;
    if (!s || !*s) return false;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    for (; *s; s++) {
        int d;
        if (*s == '_' || *s == ',') continue; /* digit grouping: 200_000 or 200,000 */
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (base == 16 && lower_c((unsigned char)*s) >= 'a' && lower_c((unsigned char)*s) <= 'f') d = lower_c((unsigned char)*s) - 'a' + 10;
        else return false;
        if (v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) return false;
        v = v * (uint64_t)base + (uint64_t)d;
        digits++;
    }
    if (!digits) return false;
    *out = v;
    return true;
}

static bool parse_double(const char *s, double *out)
{
    char *end = NULL;
    double v;
    if (!s || !*s) return false;
    v = strtod(s, &end);
    if (!end || *end || v != v) return false;
    *out = v;
    return true;
}

static void *xmalloc_or_null(size_t n, size_t sz)
{
    if (n && sz > SIZE_MAX / n) return NULL;
    return calloc(n ? n : 1, sz ? sz : 1);
}

static void print_rule_line(int width)
{
    for (int i = 0; i < width; i++) putchar('-');
    putchar('\n');
}

/* ================================================================================================
 * Command and option tables
 * ================================================================================================ */

enum {
    O_ENC = 1u << 0, O_N = 1u << 1, O_MAP = 1u << 2, O_RULE = 1u << 3, O_MAX = 1u << 4, O_ROWS = 1u << 5,
    O_BACK = 1u << 6, O_FMT = 1u << 7, O_STREAM = 1u << 8, O_LETTERS = 1u << 9, O_COUNT = 1u << 10,
    O_MIN = 1u << 11, O_SHUFFLES = 1u << 12, O_LANG = 1u << 13, O_DATA = 1u << 14, O_DICT = 1u << 15,
    O_LIMIT = 1u << 16, O_SAMPLE = 1u << 17, O_DEVICE = 1u << 18, O_VALIDATE = 1u << 19, O_THREADS = 1u << 20,
    O_QUIET = 1u << 21, O_SECONDS = 1u << 22, O_SEED = 1u << 23, O_NOSYM = 1u << 24, O_MAXVAL = 1u << 25,
    O_FOLD = 1u << 26, O_MAXQ = 1u << 27
};

typedef struct {
    const char *name;
    uint32_t bit;
    const char *arg; /* NULL for flags */
    const char *help;
} optdef;

static const optdef OPTS[] = {
    {"--enc", O_ENC, "auto|ascii|utf8|utf16|numbers|hex|a1z26|a0z25|pythagorean|chaldean|runes",
     "how the text becomes symbols (SPEC 2.1); default auto: numbers for digits and separators, else UTF-8 bytes "
     "(bytes = utf8)"},
    {"--n", O_N, "N|len", "matrix size n = 2..16; default len = the number of symbols clamped to 2..16 (SPEC 2.2); with "
                          "--map direct only the first n symbols are used"},
    {"--map", O_MAP, "direct|spread|pack|auto", "symbols -> field elements (SPEC 2.3); default direct: each symbol is the "
                                                "element with that canonical integer (literal rows, SPEC 2.5); the others "
                                                "are research mappings"},
    {"--fold", O_FOLD, NULL, "allow a field that cannot hold the row (its largest symbol >= q, SPEC 2.5): Direct reduces "
                             "the symbols mod q, as before the fit rule"},
    {"--max-q", O_MAXQ, "N", "fit: the universe of every prime power q <= N (default 65536, at most 16777216)"},
    {"--rule", O_RULE, "inv|strict|frob|invfrob", "entrywise step of a round (SPEC 3.1); default inv"},
    {"--max", O_MAX, "N", "planet limit per chain (default 200000, SPEC 8.3)"},
    {"--rows", O_ROWS, "N", "planets to print (default 12 for chain, 0 otherwise)"},
    {"--back", O_BACK, NULL, "walk backwards to the root (blocked or capped chains, inverse rules; SPEC 3.3)"},
    {"--fmt", O_FMT, "dec|hex|poly", "number format of elements and IRR codes (default dec: 283, 232 181 252 194; hex: "
                                     "0x11B, E8 B5 FC C2; poly: polynomials)"},
    {"--nosym", O_NOSYM, NULL, "skip the symmetric-copy detection (a little faster)"},
    {"--stream", O_STREAM, "row|det|micro|all", "which extrapolation stream to show (SPEC 4); default all"},
    {"--letters", O_LETTERS, "mod26|a1|runes", "letter mapping of the values (SPEC 7.1); default mod26"},
    {"--count", O_COUNT, "N", "letters to print per stream (streams, default 240) / words to list (words, default 25)"},
    {"--min", O_MIN, "N", "minimum word length, 2..32 (default 4, SPEC 7.3)"},
    {"--shuffles", O_SHUFFLES, "N", "random permutations for the chance baseline (default 20, SPEC 7.4)"},
    {"--lang", O_LANG, "en|de|user|all", "word lists to search (default all)"},
    {"--data", O_DATA, "DIR", "directory with words_en.txt and words_de.txt (default <exe dir>data)"},
    {"--dict", O_DICT, "FILE", "an extra word list (one word per line or hunspell .dic), searched as 'user'"},
    {"--limit", O_LIMIT, "N", "galaxy: enumerate all IRRs when there are at most N (default 4096); irr: list at most N (default 100)"},
    {"--sample", O_SAMPLE, "N", "use a deterministic sample of N IRRs (default 256 when the galaxy exceeds --limit)"},
    {"--seed", O_SEED, "N", "seed of the IRR sampler and the shuffle baseline (default 1)"},
    {"--device", O_DEVICE, "cpu|gpu|auto", "where galaxy chains run (default auto: GPU when mgfe_cuda.dll loads)"},
    {"--validate", O_VALIDATE, NULL, "run both CPU and GPU and report every mismatch (SPEC 8.5)"},
    {"--threads", O_THREADS, "N", "CPU worker threads (default 0 = all logical processors)"},
    {"--quiet", O_QUIET, NULL, "galaxy: print totals only, not one line per solar system"},
    {"--seconds", O_SECONDS, "S", "bench: measuring time per device (default 1)"},
    {"--max-values", O_MAXVAL, "N", "each stream stops after N values (whole planets), as the app does to keep memory bounded "
                                    "(it stops at 16777216 values, runes letters at 4194304); default: the whole chain"},
};
#define NOPTS (sizeof OPTS / sizeof OPTS[0])

typedef struct cli cli;
typedef int (*cmd_fn)(const cli *c);

typedef struct {
    const char *name;
    const char *args;
    uint32_t opts;
    int min_pos, max_pos;
    cmd_fn fn;
    const char *summary;
} cmddef;

struct cli {
    const cmddef *cmd;
    const char *pos[16];
    int npos;
    enc_kind enc;
    size_mode nmode;
    uint32_t n;
    map_kind map;
    chain_rule rule;
    uint32_t max_planets;
    uint32_t rows;
    bool rows_set, back, nosym, validate, quiet, fold;
    int fmt;    /* GFX_NUMFMT_DEC (default), _HEX, _POLY: passed to poly_label_fmt and gf_format */
    uint64_t max_q;   /* fit: --max-q (default 65536) */
    int stream; /* -1 all, else xs_kind */
    letter_mode letters;
    uint64_t count;
    bool count_set;
    uint32_t min_len, shuffles;
    uint8_t lang_mask;
    const char *data_dir, *dict_file;
    uint64_t limit;
    bool limit_set;
    uint32_t sample;
    bool sample_set;
    batch_device device;
    uint32_t threads;
    bool threads_set;
    double seconds;
    uint64_t seed;
    uint64_t max_values;   /* --max-values: 0 = whole streams */
};

static int cmd_help(const cli *c);
static int cmd_irr(const cli *c);
static int cmd_chain(const cli *c);
static int cmd_streams(const cli *c);
static int cmd_words(const cli *c);
static int cmd_galaxy(const cli *c);
static int cmd_bench(const cli *c);
static int cmd_numerology(const cli *c);
static int cmd_fit(const cli *c);

#define CHAIN_OPTS (O_ENC | O_N | O_MAP | O_RULE | O_MAX | O_ROWS | O_BACK | O_FMT | O_NOSYM | O_FOLD)
#define STREAM_OPTS (O_ENC | O_N | O_MAP | O_RULE | O_MAX | O_ROWS | O_FMT | O_NOSYM | O_STREAM | O_LETTERS | O_COUNT | O_BACK | \
                     O_MAXVAL | O_FOLD)
static const cmddef CMDS[] = {
    {"irr", "<p> <k>", O_LIMIT | O_SAMPLE | O_SEED | O_FMT, 2, 2, cmd_irr, "list the solar systems (monic irreducible polynomials) of GF(p^k)"},
    {"chain", "<p> <k> <irr|first> <text>", CHAIN_OPTS, 4, 4, cmd_chain, "run one chain: status, symmetries, invariants, planets, root"},
    {"streams", "<p> <k> <irr|first> <text>", STREAM_OPTS, 4, 4, cmd_streams, "the ROW, DET and MICRO extrapolation streams of a chain, as values and letters"},
    {"words", "<p> <k> <irr|first> <text>", STREAM_OPTS | O_MIN | O_SHUFFLES | O_LANG | O_DATA | O_DICT | O_SEED, 4, 4, cmd_words,
     "dictionary search in the three streams, with the statistics that separate chance from signal"},
    {"galaxy", "<p> <k> <text>", O_ENC | O_N | O_MAP | O_RULE | O_MAX | O_LIMIT | O_SAMPLE | O_SEED | O_DEVICE | O_VALIDATE | O_THREADS | O_QUIET |
     O_FMT | O_FOLD, 3, 3, cmd_galaxy, "run the chain of every solar system of GF(p^k) (or a sample) on the CPU threads or the GPU"},
    {"batch", "<p> <k> <text>", O_ENC | O_N | O_MAP | O_RULE | O_MAX | O_LIMIT | O_SAMPLE | O_SEED | O_DEVICE | O_VALIDATE | O_THREADS | O_QUIET |
     O_FMT | O_FOLD, 3, 3, cmd_galaxy, "same as galaxy"},
    {"fit", "<text>", O_ENC | O_N | O_MAP | O_MAXQ, 1, 1, cmd_fit,
     "which fields can hold the row (q > its largest symbol, SPEC 2.5): counts over the universe, the smallest fields"},
    {"bench", "<p> <k>", O_N | O_SECONDS | O_RULE, 2, 2, cmd_bench, "measure chain throughput (single chain, CPU batch, GPU batch)"},
    {"numerology", "<text>", 0, 1, 16, cmd_numerology, "traditional numerology values of a text (interpretive, SPEC 7.5)"},
    {"help", "[command]", 0, 0, 1, cmd_help, "this overview, or the options of one command"},
};
#define NCMDS (sizeof CMDS / sizeof CMDS[0])

static const char *const MAP_NAMES[] = {"auto", "direct", "spread", "pack", NULL};
static const char *const RULE_NAMES[] = {"inv", "strict", "frob", "invfrob", NULL};
static const char *const RULE_ALIASES[] = {"inverse", "inverse-strict", "frobenius", "inverse-frobenius", NULL};
static const char *const FMT_NAMES[] = {"dec", "hex", "poly", NULL};
static const char *const STREAM_NAMES[] = {"row", "det", "micro", "all", NULL};
static const char *const LETTER_NAMES[] = {"mod26", "a1", "runes", NULL};
static const char *const LETTER_ALIASES[] = {"mod26", "mod26-a1", "runes29", NULL};
static const char *const DEVICE_NAMES[] = {"cpu", "gpu", "auto", NULL};

static const cmddef *find_cmd(const char *name)
{
    for (size_t i = 0; i < NCMDS; i++)
        if (streq_ci(name, CMDS[i].name)) return &CMDS[i];
    return NULL;
}

static void print_cmd_usage(FILE *f, const cmddef *d)
{
    fprintf(f, "usage: mgfe_cli %s %s%s\n", d->name, d->args, d->opts ? " [options]" : "");
}

static void print_cmd_options(FILE *f, const cmddef *d)
{
    if (!d->opts) return;
    fprintf(f, "options:\n");
    for (size_t i = 0; i < NOPTS; i++) {
        char head[96];
        if (!(d->opts & OPTS[i].bit)) continue;
        snprintf(head, sizeof head, "%s%s%s", OPTS[i].name, OPTS[i].arg ? " " : "", OPTS[i].arg ? OPTS[i].arg : "");
        if (strlen(head) > 30) fprintf(f, "  %s\n  %-30s  %s\n", head, "", OPTS[i].help);
        else fprintf(f, "  %-30s  %s\n", head, OPTS[i].help);
    }
}

static int usage_error(const cli *c, const char *fmt, ...)
{
    va_list ap;
    fflush(stdout); /* keep the order of stdout and stderr when both go to the same place */
    fprintf(stderr, "mgfe_cli%s%s: error: ", c && c->cmd ? " " : "", c && c->cmd ? c->cmd->name : "");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    if (c && c->cmd) {
        print_cmd_usage(stderr, c->cmd);
        fprintf(stderr, "(mgfe_cli help %s lists the options)\n", c->cmd->name);
    } else fprintf(stderr, "(mgfe_cli help lists the commands)\n");
    return EXIT_USAGE;
}

static int runtime_error(const char *fmt, ...)
{
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "mgfe_cli: error: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return EXIT_RUNTIME;
}

static void cli_defaults(cli *c)
{
    /* the app's defaults (SPEC 2.1, 2.2, 2.5): auto encoding, n = the row length, literal Direct, decimal numbers */
    memset(c, 0, sizeof *c);
    c->enc = ENC_AUTO;
    c->nmode = SIZE_STRING_LENGTH;
    c->n = 4;
    c->map = MAP_DIRECT;
    c->rule = RULE_INV;
    c->max_planets = DEFAULT_MAX_PLANETS;
    c->rows = 12;
    c->fmt = GFX_NUMFMT_DEC;
    c->max_q = 65536;
    c->stream = -1;
    c->letters = LET_MOD26;
    c->min_len = 4;
    c->shuffles = 20;
    c->lang_mask = LANGMASK_ALL;
    c->device = BATCH_AUTO;
    c->seconds = 1.0;
    c->seed = 1;
}

static bool want_value(const char *v, const char *const *names, int *out)
{
    int i = name_index(v, names);
    if (i < 0) return false;
    *out = i;
    return true;
}

/* Applies one option; returns 0 or an exit code after printing the problem. */
static int apply_option(cli *c, const optdef *o, const char *v)
{
    uint64_t u = 0;
    int idx = 0;
    switch (o->bit) {
    case O_ENC: {
        enc_kind k;
        if (!enc_from_name(v, &k)) return usage_error(c, "--enc %s: expected one of %s", v, o->arg);
        c->enc = k;
        return 0;
    }
    case O_FOLD: c->fold = true; return 0;
    case O_MAXQ:
        if (!parse_u64(v, &u) || u < 2 || u > ENC_FIT_MAX_Q)
            return usage_error(c, "--max-q %s: expected 2..16777216 (the app's largest universe)", v);
        c->max_q = u;
        return 0;
    case O_N:
        if (streq_ci(v, "len") || streq_ci(v, "length")) {
            c->nmode = SIZE_STRING_LENGTH;
            return 0;
        }
        if (!parse_u64(v, &u) || u < 2 || u > MAT_MAX_N) return usage_error(c, "--n %s: expected a size 2..%u or \"len\"", v, MAT_MAX_N);
        c->nmode = SIZE_FIXED;
        c->n = (uint32_t)u;
        return 0;
    case O_MAP:
        if (!want_value(v, MAP_NAMES, &idx)) return usage_error(c, "--map %s: expected one of %s", v, o->arg);
        c->map = (map_kind)idx;
        return 0;
    case O_RULE:
        if (!want_value(v, RULE_NAMES, &idx) && !want_value(v, RULE_ALIASES, &idx))
            return usage_error(c, "--rule %s: expected inv, strict, frob or invfrob", v);
        c->rule = (chain_rule)idx;
        return 0;
    case O_MAX:
        if (!parse_u64(v, &u) || u < 1 || u > UINT32_MAX) return usage_error(c, "--max %s: expected a planet limit 1..4294967295", v);
        c->max_planets = (uint32_t)u;
        return 0;
    case O_ROWS:
        if (!parse_u64(v, &u) || u > 100000000u) return usage_error(c, "--rows %s: expected a number of planets", v);
        c->rows = (uint32_t)u;
        c->rows_set = true;
        return 0;
    case O_BACK: c->back = true; return 0;
    case O_NOSYM: c->nosym = true; return 0;
    case O_VALIDATE: c->validate = true; return 0;
    case O_QUIET: c->quiet = true; return 0;
    case O_FMT:
        if (!want_value(v, FMT_NAMES, &idx)) return usage_error(c, "--fmt %s: expected dec, hex or poly", v);
        c->fmt = idx;
        return 0;
    case O_STREAM:
        if (!want_value(v, STREAM_NAMES, &idx)) return usage_error(c, "--stream %s: expected row, det, micro or all", v);
        c->stream = idx == 3 ? -1 : idx;
        return 0;
    case O_LETTERS:
        if (!want_value(v, LETTER_NAMES, &idx) && !want_value(v, LETTER_ALIASES, &idx)) return usage_error(c, "--letters %s: expected mod26, a1 or runes", v);
        c->letters = (letter_mode)idx;
        return 0;
    case O_COUNT:
        if (!parse_u64(v, &u)) return usage_error(c, "--count %s: expected a number", v);
        c->count = u;
        c->count_set = true;
        return 0;
    case O_MIN:
        if (!parse_u64(v, &u) || u < 2 || u > DICT_MAXLEN_STATS) return usage_error(c, "--min %s: expected 2..%d", v, DICT_MAXLEN_STATS);
        c->min_len = (uint32_t)u;
        return 0;
    case O_SHUFFLES:
        if (!parse_u64(v, &u) || u > 100000) return usage_error(c, "--shuffles %s: expected 0..100000", v);
        c->shuffles = (uint32_t)u;
        return 0;
    case O_LANG:
        if (streq_ci(v, "en")) c->lang_mask = 1u << LANG_EN;
        else if (streq_ci(v, "de")) c->lang_mask = 1u << LANG_DE;
        else if (streq_ci(v, "user")) c->lang_mask = 1u << LANG_USER;
        else if (streq_ci(v, "all")) c->lang_mask = LANGMASK_ALL;
        else return usage_error(c, "--lang %s: expected en, de, user or all", v);
        return 0;
    case O_DATA: c->data_dir = v; return 0;
    case O_DICT: c->dict_file = v; return 0;
    case O_LIMIT:
        if (!parse_u64(v, &u) || u < 1) return usage_error(c, "--limit %s: expected a positive number", v);
        c->limit = u;
        c->limit_set = true;
        return 0;
    case O_SAMPLE:
        if (!parse_u64(v, &u) || u < 1 || u > 10000000u) return usage_error(c, "--sample %s: expected 1..10000000", v);
        c->sample = (uint32_t)u;
        c->sample_set = true;
        return 0;
    case O_SEED:
        if (!parse_u64(v, &u)) return usage_error(c, "--seed %s: expected a number", v);
        c->seed = u;
        return 0;
    case O_MAXVAL:
        if (!parse_u64(v, &u) || u < 1) return usage_error(c, "--max-values %s: expected a positive number of values", v);
        c->max_values = u;
        return 0;
    case O_DEVICE:
        if (!want_value(v, DEVICE_NAMES, &idx)) return usage_error(c, "--device %s: expected cpu, gpu or auto", v);
        c->device = idx == 0 ? BATCH_CPU : idx == 1 ? BATCH_GPU : BATCH_AUTO;
        return 0;
    case O_THREADS:
        if (!parse_u64(v, &u) || u > 4096) return usage_error(c, "--threads %s: expected 0..4096 (0 = all)", v);
        c->threads = (uint32_t)u;
        c->threads_set = true;
        return 0;
    case O_SECONDS: {
        double d = 0;
        if (!parse_double(v, &d) || d < 0.05 || d > 3600) return usage_error(c, "--seconds %s: expected 0.05..3600", v);
        c->seconds = d;
        return 0;
    }
    default: return usage_error(c, "internal: unhandled option %s", o->name);
    }
}

static int cli_parse(cli *c, int argc, char **argv)
{
    bool opts_done = false;
    cli_defaults(c);
    if (argc < 2) {
        c->cmd = find_cmd("help");
        return 0;
    }
    c->cmd = find_cmd(argv[1]);
    if (!c->cmd) {
        if (streq_ci(argv[1], "--help") || streq_ci(argv[1], "-h") || streq_ci(argv[1], "/?")) {
            c->cmd = find_cmd("help");
            return 0;
        }
        fprintf(stderr, "mgfe_cli: error: unknown command \"%s\". Commands:", argv[1]);
        for (size_t i = 0; i < NCMDS; i++) fprintf(stderr, " %s", CMDS[i].name);
        fprintf(stderr, "\n(mgfe_cli help shows how to use them)\n");
        return EXIT_USAGE;
    }
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (!opts_done && strcmp(a, "--") == 0) {
            opts_done = true;
            continue;
        }
        if (!opts_done && a[0] == '-' && a[1] == '-' && a[2]) {
            const char *eq = strchr(a, '=');
            size_t nl = eq ? (size_t)(eq - a) : strlen(a);
            const optdef *o = NULL;
            const char *v = NULL;
            int rc;
            for (size_t j = 0; j < NOPTS; j++)
                if (strlen(OPTS[j].name) == nl && startswith_ci(a, OPTS[j].name)) o = &OPTS[j];
            if (!o) {
                if (streq_ci(a, "--help")) {
                    print_cmd_usage(stdout, c->cmd);
                    print_cmd_options(stdout, c->cmd);
                    exit(0);
                }
                return usage_error(c, "unknown option \"%.*s\"", (int)nl, a);
            }
            if (!(c->cmd->opts & o->bit)) return usage_error(c, "option %s does not apply to \"%s\"", o->name, c->cmd->name);
            if (o->arg) {
                if (eq) v = eq + 1;
                else if (i + 1 < argc) v = argv[++i];
                else return usage_error(c, "option %s needs a value (%s)", o->name, o->arg);
            } else if (eq) return usage_error(c, "option %s takes no value", o->name);
            rc = apply_option(c, o, v);
            if (rc) return rc;
            continue;
        }
        if (c->npos >= (int)(sizeof c->pos / sizeof c->pos[0])) return usage_error(c, "too many arguments");
        c->pos[c->npos++] = a;
    }
    if (c->npos < c->cmd->min_pos || c->npos > c->cmd->max_pos)
        return usage_error(c, "expected %s, got %d argument%s (quote texts that contain spaces)", c->cmd->args, c->npos, c->npos == 1 ? "" : "s");
    return 0;
}

/* ================================================================================================
 * Progress monitor (stderr, only on a console): a helper thread reads the core's progress counter.
 * ================================================================================================ */

typedef struct {
    volatile uint32_t *progress;
    uint32_t total;
    volatile int stop;
    const char *what;
    double t0;
} monitor_arg;

typedef struct {
    gfx_pool *pool;
    gfx_task *task;
    monitor_arg arg;
    bool on;
} monitor;

static void monitor_fn(void *p)
{
    monitor_arg *m = (monitor_arg *)p;
    int ticks = 0;
    bool shown = false;
    while (!gfx_atomic_load_int(&m->stop)) {
        uint32_t d;
        gfx_sleep_ms(100);
        if (++ticks % 5) continue;
        d = gfx_atomic_load_u32(m->progress);
        fprintf(stderr, "\r  %s: %u / %u (%.0f%%), %.1f s   ", m->what, d, m->total, m->total ? 100.0 * d / m->total : 0.0, gfx_now() - m->t0);
        fflush(stderr);
        shown = true;
    }
    if (shown) {
        fprintf(stderr, "\r%78s\r", "");
        fflush(stderr);
    }
}

static void monitor_start(monitor *M, volatile uint32_t *progress, uint32_t total, const char *what)
{
    memset(M, 0, sizeof *M);
    if (!CLI_ISATTY(stderr)) return;
    M->arg.progress = progress;
    M->arg.total = total;
    M->arg.what = what;
    M->arg.t0 = gfx_now();
    M->pool = gfx_pool_create(1);
    if (!M->pool) return;
    M->task = gfx_task_submit(M->pool, monitor_fn, &M->arg);
    if (!M->task) {
        gfx_pool_destroy(M->pool);
        M->pool = NULL;
        return;
    }
    M->on = true;
}

static void monitor_stop(monitor *M)
{
    if (!M->on) return;
    gfx_atomic_store_int(&M->arg.stop, 1);
    gfx_task_wait(M->task);
    gfx_task_release(M->task);
    gfx_pool_destroy(M->pool);
    M->on = false;
}

/* ================================================================================================
 * Fields, solar systems and starting rows
 * ================================================================================================ */

typedef struct {
    gf_field F;
    bool field_ok;
    uint32_t p, k;
    uint32_t irr[GF_MAX_K + 1];
    char label[96];
    char poly[4400];
    symbols sym;
    bool sym_ok;
    const char *text;
    uint32_t n;
    enc_row shape;      /* the literal row (SPEC 2.2, 2.5): n, the symbols used (Direct: the first n), the largest symbol */
    gf_limb *row;
    start_info si;
} setup;

static void setup_free(setup *S)
{
    if (S->field_ok) gf_free(&S->F);
    if (S->sym_ok) enc_free(&S->sym);
    free(S->row);
    S->row = NULL;
    S->field_ok = S->sym_ok = false;
}

/* p must be a prime below 2^32; a prime power gets a suggestion */
static int parse_p(const cli *c, const char *s, uint32_t *p)
{
    uint64_t v = 0;
    if (!parse_u64(s, &v)) return usage_error(c, "\"%s\" is not a number (expected the characteristic p, a prime)", s);
    if (v < 2 || v > UINT32_MAX) return usage_error(c, "p = %s: the characteristic must be a prime with 2 <= p < 2^32", s);
    if (!gfx_is_prime_u64(v)) {
        for (uint32_t e = 2; e < 64; e++) {
            double r = floor(pow((double)v, 1.0 / e) + 0.5);
            for (int d = -1; d <= 1; d++) {
                uint64_t b = (uint64_t)(r + d), x = 1;
                uint32_t t;
                if (b < 2) continue;
                for (t = 0; t < e && x <= v / b; t++) x *= b;
                if (t == e && x == v && gfx_is_prime_u64(b))
                    return usage_error(c, "p = %" PRIu64 " is not prime; it is %" PRIu64 "^%u, so give p = %" PRIu64 " and k = %u", v, b, e, b, e);
            }
        }
        return usage_error(c, "p = %" PRIu64 " is not prime", v);
    }
    *p = (uint32_t)v;
    return 0;
}

static int parse_k(const cli *c, const char *s, uint32_t *k)
{
    uint64_t v = 0;
    if (!parse_u64(s, &v) || v < 1 || v > GF_MAX_K) return usage_error(c, "k = %s: the extension degree must be 1..%u", s, GF_MAX_K);
    *k = (uint32_t)v;
    return 0;
}

static void field_title(uint32_t p, uint32_t k, char *buf, size_t sz)
{
    uint64_t q = 0;
    if (k == 1) snprintf(buf, sz, "GF(%u)", p);
    else if (gfx_ipow_u64(p, k, &q)) snprintf(buf, sz, "GF(%u^%u) = GF(%" PRIu64 ")", p, k, q);
    else snprintf(buf, sz, "GF(%u^%u) (q = 10^%.2f)", p, k, k * log10((double)p));
}

static void count_text(uint32_t p, uint32_t k, char *buf, size_t sz, uint64_t *exact_out, bool *fits_out)
{
    uint64_t exact = 0;
    double lg = 0;
    bool fits;
    if (k == 1) {
        snprintf(buf, sz, "1");
        if (exact_out) *exact_out = 1;
        if (fits_out) *fits_out = true;
        return;
    }
    fits = poly_count_irreducible(p, k, &exact, &lg);
    gfx_format_count(lg, exact, fits, buf, sz);
    if (exact_out) *exact_out = fits ? exact : 0;
    if (fits_out) *fits_out = fits;
}

/* "first", "sample[:SEED]", or any poly_parse form; checks degree and irreducibility */
static int choose_irr(const cli *c, uint32_t p, uint32_t k, const char *spec, uint32_t *f)
{
    uint32_t kk = 0;
    int rc;
    if (streq_ci(spec, "first")) {
        poly_iter it;
        poly_iter_init(&it, p, k);
        if (!poly_iter_next(&it, f)) return runtime_error("no irreducible polynomial of degree %u over GF(%u) was found", k, p);
        return 0;
    }
    if (startswith_ci(spec, "sample")) {
        poly_sampler s;
        uint64_t seed = c->seed;
        if (spec[6] == ':' && !parse_u64(spec + 7, &seed)) return usage_error(c, "\"%s\": expected sample or sample:SEED", spec);
        if (spec[6] && spec[6] != ':') return usage_error(c, "\"%s\": expected sample or sample:SEED", spec);
        poly_sampler_init(&s, p, k, seed);
        if (!poly_sampler_next(&s, f)) return runtime_error("the IRR sampler failed for GF(%u^%u)", p, k);
        return 0;
    }
    rc = poly_parse(p, spec, f, &kk);
    if (rc != GFX_OK)
        return usage_error(c, "cannot read the polynomial \"%s\" (%s). Accepted: first, sample[:SEED], a code such as 0x11B or 283, "
                              "x^8 + x^4 + x^3 + x + 1, or coefficients 1,1,0,1,1,0,0,0,1 (constant first)", spec, gfx_err_str(rc));
    if (kk != k) return usage_error(c, "\"%s\" has degree %u, but GF(%u^%u) needs a polynomial of degree %u", spec, kk, p, k, k);
    if (k == 1) { /* SPEC 1.2: one solar system, x */
        f[0] = 0;
        f[1] = 1;
        return 0;
    }
    if (f[k] != 1) return usage_error(c, "\"%s\" is not monic", spec);
    if (!poly_is_irreducible(p, k, f))
        return usage_error(c, "\"%s\" is reducible over GF(%u), so it does not define GF(%u^%u) (mgfe_cli irr %u %u lists the irreducible ones)", spec, p,
                           p, k, p, k);
    return 0;
}

static int setup_field(const cli *c, setup *S, uint32_t p, uint32_t k, const uint32_t *f)
{
    int rc;
    S->p = p;
    S->k = k;
    memcpy(S->irr, f, (k + 1) * sizeof(uint32_t));
    memset(&S->F, 0, sizeof S->F);
    rc = gf_init(&S->F, p, k, f);
    if (rc != GFX_OK) {
        gf_free(&S->F);
        return runtime_error("cannot build GF(%u^%u): %s", p, k, gfx_err_str(rc));
    }
    S->field_ok = true;
    poly_label_fmt(p, k, f, c->fmt, S->label, sizeof S->label);   /* "283" (dec), "0x11B" (hex, p = 2) */
    poly_format(p, k, f, S->poly, sizeof S->poly);
    return 0;
}

static void field_name(uint32_t p, uint32_t k, char *buf, size_t sz)
{
    if (k == 1) snprintf(buf, sz, "GF(%u)", p);
    else snprintf(buf, sz, "GF(%u^%u)", p, k);
}

/* SPEC 2.5: the field cannot hold the row (exit 2, the reason and the ways out on stderr) */
static int fit_refusal(const cli *c, const setup *S)
{
    char fn[48], alt[96] = "";
    enc_fit_help h;
    const unsigned long long mx = (unsigned long long)S->shape.max_sym;
    field_name(S->p, S->k, fn, sizeof fn);
    enc_fit_suggest(S->shape.max_sym, 0, &h);
    fflush(stdout);
    if (c->map == MAP_SPREAD && S->k >= 2) {
        if (h.prime_p) snprintf(alt, sizeof alt, " (e.g. GF(%u^%u))", h.prime_p, S->k);
        fprintf(stderr, "mgfe_cli %s: error: %s cannot hold the row under --map spread: each symbol becomes a coefficient mod p = %u, "
                        "and the largest symbol is %llu, so it needs p > %llu (SPEC 2.5). Choose a field with a larger p%s, or "
                        "add --fold to reduce the symbols mod p (the earlier behaviour).\n",
                c->cmd->name, fn, S->p, mx, mx, alt);
    } else {
        if (h.prime_p) snprintf(alt, sizeof alt, " (e.g. GF(%u) or GF(2^%u))", h.prime_p, h.pow2_k);
        else snprintf(alt, sizeof alt, " (e.g. GF(2^%u))", h.pow2_k);
        fprintf(stderr, "mgfe_cli %s: error: %s cannot hold the row: its largest symbol is %llu, so it needs a field with q > %llu "
                        "(SPEC 2.5). Choose a larger field%s, or add --fold to reduce the symbols mod q (the earlier behaviour).\n",
                c->cmd->name, fn, mx, mx, alt);
    }
    return EXIT_USAGE;
}

static int setup_start(const cli *c, setup *S, const char *text)
{
    int rc;
    uint64_t q = 0;
    symbols lit;
    S->text = text;
    memset(&S->sym, 0, sizeof S->sym);
    rc = enc_parse(text, c->enc, &S->sym);
    if (rc != GFX_OK) {
        if (rc == GFX_ERR_PARSE) return usage_error(c, "cannot read \"%s\" as %s: %s", text, enc_name(S->sym.kind), S->sym.note[0] ? S->sym.note : gfx_err_str(rc));
        return runtime_error("enc_parse: %s", gfx_err_str(rc));
    }
    S->sym_ok = true;
    if (S->sym.m == 0) return usage_error(c, "\"%s\" gives no symbols with --enc %s%s%s", text, enc_name(S->sym.kind), S->sym.note[0] ? ": " : "", S->sym.note);
    /* the literal row (SPEC 2.2, 2.5): Direct uses the first n symbols, never summed; the field must hold its largest */
    enc_row_shape(&S->sym, c->nmode, c->n, c->map, &S->shape);
    S->n = S->shape.n;
    if (!c->fold && !enc_row_fits(S->shape.max_sym, S->p, S->k, gfx_ipow_u64(S->p, S->k, &q) ? q : 0u, c->map))
        return fit_refusal(c, S);
    S->row = (gf_limb *)xmalloc_or_null((size_t)S->n * S->F.w, sizeof(gf_limb));
    if (!S->row) return runtime_error("out of memory");
    memset(&S->si, 0, sizeof S->si);
    lit = S->sym;                 /* the same symbols, the first shape.m of them (all of them for the research mappings) */
    lit.m = S->shape.m;
    rc = enc_start_row(&S->F, &lit, S->n, c->map, S->row, &S->si);
    if (rc != GFX_OK) {
        if (rc == GFX_ERR_ARG || rc == GFX_ERR_UNSUPPORTED)
            return usage_error(c, "map %s is not possible here (%s)%s%s", map_name(c->map), gfx_err_str(rc), S->si.note[0] ? ": " : "", S->si.note);
        return runtime_error("enc_start_row: %s", gfx_err_str(rc));
    }
    return 0;
}

static int setup_build(const cli *c, setup *S, const char *ps, const char *ks, const char *irrspec, const char *text)
{
    uint32_t f[GF_MAX_K + 1];
    int rc;
    memset(S, 0, sizeof *S);
    if ((rc = parse_p(c, ps, &S->p)) != 0) return rc;
    if ((rc = parse_k(c, ks, &S->k)) != 0) return rc;
    if ((rc = choose_irr(c, S->p, S->k, irrspec, f)) != 0) return rc;
    if ((rc = setup_field(c, S, S->p, S->k, f)) != 0) return rc;
    return setup_start(c, S, text);
}

/* ---------- element and row text ---------- */

static int elem_style(const cli *c, const gf_field *F)
{
    (void)F;
    return c->fmt;              /* --fmt: dec (default), hex, poly - the same for every field */
}

static void elem_text(const cli *c, const gf_field *F, const gf_limb *a, char *buf, size_t sz)
{
    int style = elem_style(c, F);
    if (style == 1 && F->p == 2 && F->q != 0 && F->q <= 256) {
        uint64_t v = 0;
        gf_to_u64(F, a, &v);
        snprintf(buf, sz, "%02" PRIX64, v); /* bytes: two hex digits, as in the research tables */
        return;
    }
    gf_format(F, a, buf, sz, style);
}

static void row_text(const cli *c, const gf_field *F, uint32_t n, const gf_limb *row, sbuf *out)
{
    char e[2048];
    const char *sep = elem_style(c, F) == 2 ? ", " : " "; /* polynomial forms contain spaces */
    for (uint32_t i = 0; i < n; i++) {
        elem_text(c, F, row + (size_t)i * F->w, e, sizeof e);
        sb_addf(out, "%s%s", i ? sep : "", e);
    }
}

/* a row for a one-line header: shortened when the elements are long (GF_POLY fields) */
static const char *row_head(const sbuf *b, char *buf, size_t sz)
{
    if (b->len < sz) return sb_str(b);
    snprintf(buf, sz, "%.*s ... (%zu characters; the planet table shows all)", (int)(sz > 80 ? sz - 80 : sz / 2), sb_str(b), b->len);
    return buf;
}

static const char *kind_text(const gf_field *F, char *buf, size_t sz)
{
    if (F->kind == GF_PRIME) snprintf(buf, sz, "integers mod p (GF_PRIME)%s", F->inv_tab ? ", inverse table" : ", inverses by extended Euclid");
    else if (F->kind == GF_TABLE) snprintf(buf, sz, "log/antilog tables (GF_TABLE), generator %u, 1 limb per element", F->gen);
    else snprintf(buf, sz, "polynomial arithmetic mod the IRR (GF_POLY), %u limbs per element", F->w);
    return buf;
}

static const char *rule_text(chain_rule r)
{
    switch (r) {
    case RULE_INV: return "inverse: matrix inverse, then x -> x^-1 entrywise (0 stays 0)";
    case RULE_INV_STRICT: return "inverse-strict: as inverse, but a round whose inverse contains a 0 ends the chain";
    case RULE_FROB: return "frobenius: matrix inverse, then x -> x^p entrywise (period divides 2k, SPEC 9.1)";
    case RULE_INV_FROB: return "inverse-frobenius: matrix inverse, then x -> x^-p entrywise (SPEC 9.2)";
    default: return "?";
    }
}

/* "numbers (auto)" for the auto encoding (the resolved kind), else the encoding's token */
static const char *enc_text(const symbols *s, char *buf, size_t sz)
{
    snprintf(buf, sz, "%s%s", enc_name(s->kind), s->requested == ENC_AUTO ? " (auto)" : "");
    return buf;
}

/* "; capped: the first 16 of 23 symbols used" (Direct with more symbols than the row has entries, SPEC 2.2) */
static const char *cap_text(const setup *S, char *buf, size_t sz)
{
    buf[0] = '\0';
    if (S->shape.capped) snprintf(buf, sz, "; capped: the first %u of %u symbols used", S->shape.m, S->shape.m_in);
    return buf;
}

static void print_setup(const cli *c, const setup *S)
{
    char ft[96], kt[160], cnt[64], et[48], ct[96];
    sbuf rb;
    field_title(S->p, S->k, ft, sizeof ft);
    count_text(S->p, S->k, cnt, sizeof cnt, NULL, NULL);
    printf("Galaxy        %s, %s\n", ft, kind_text(&S->F, kt, sizeof kt));
    if (S->k == 1) printf("Solar system  x  (the only solar system of a prime field, SPEC 1.2)\n");
    else printf("Solar system  %s  %s  (one of %s)\n", S->label, S->poly, cnt);
    printf("Input         \"%s\" -> %u symbols (%s, alphabet %" PRIu64 ")%s%s%s\n", S->text, S->sym.m, enc_text(&S->sym, et, sizeof et),
           S->sym.base, cap_text(S, ct, sizeof ct), S->sym.note[0] ? "; " : "", S->sym.note);
    sb_init(&rb);
    row_text(c, &S->F, S->n, S->row, &rb);
    {
        char hb[320];
        printf("Start         %ux%u circulant, map %s: %s\n", S->n, S->n, map_name(S->si.used), row_head(&rb, hb, sizeof hb));
    }
    sb_free(&rb);
    if (S->si.folded || S->si.summed || S->si.padded || S->si.note[0])
        printf("              %s%s%s%u symbols used%s%s\n", S->si.folded ? "folded, " : "", S->si.summed ? "summed, " : "", S->si.padded ? "zero-padded, " : "",
               S->si.symbols_used, S->si.note[0] ? "; " : "", S->si.note);
    if (S->k == 1) printf("Confinement   prime field: every element lies in GF(%u) (subfield degree 1)\n", S->p);
    else printf("Confinement   the chain stays inside GF(%u^%u): subfield degree %u of %u (SPEC 1.8)\n", S->p, S->si.subfield_degree, S->si.subfield_degree, S->k);
    if (S->k > 1 && S->si.subfield_degree == 1)
        printf("              the entries are constants of GF(%u): every solar system of this galaxy runs the identical chain (SPEC 2.6)\n",
               S->p);
    if (S->si.singular) printf("              the start is singular in every solar system: every chain is blocked after 0 rounds (SPEC 2.3)\n");
    printf("Rule          %s\n", rule_text(c->rule));
}

/* ================================================================================================
 * Chains
 * ================================================================================================ */

static int run_chain(const cli *c, setup *S, chain_t *C)
{
    volatile uint32_t progress = 0;
    monitor M;
    int rc;
    chain_init(C);
    monitor_start(&M, &progress, c->max_planets, "planets");
    rc = chain_run(C, &S->F, S->n, S->row, c->rule, c->max_planets, !c->nosym, cancel_flag(), &progress);
    monitor_stop(&M);
    if (rc != GFX_OK && rc != GFX_ERR_CANCELLED) {
        chain_free(C);
        return runtime_error("chain_run failed: %s", gfx_err_str(rc));
    }
    return 0;
}

static uint32_t first_zero_round(const chain_t *C)
{
    const uint32_t s = C->start_index;
    for (uint32_t i = s + 1; i < C->count; i++)
        if (C->flags[i] & PL_ZERO_INV) return i - s;
    if (C->status == CH_LOOP && C->count > s && (C->flags[s] & PL_ZERO_INV)) return C->loop_len; /* the closing round */
    return 0;
}

static void print_status(const chain_t *C)
{
    printf("Status        ");
    switch (C->status) {
    case CH_LOOP:
        printf("LOOP (a ring): P_%u = P_0, loop length %u rounds", C->loop_len, C->loop_len);
        if (C->loop_len == 1) printf(" - a fixed point (SPEC 3.2)");
        break;
    case CH_BLOCKED:
        if (C->rounds == 0) printf("BLOCKED after 0 rounds: the start itself is singular");
        else printf("BLOCKED after %u rounds: planet %u is singular (the dead planet)", C->rounds, C->rounds);
        break;
    case CH_BLOCKED_ZERO: printf("BLOCKED_ZERO after %u rounds: the inverse in round %u contains a 0 (strict rule)", C->rounds, C->rounds + 1); break;
    case CH_CAPPED: printf("CAPPED: unterminated within the limit of %u planets", C->count - C->start_index); break;
    case CH_CANCELLED: printf("CANCELLED after %u planets (interrupted)", C->count - C->start_index); break;
    default: printf("%s", chain_status_name(C->status)); break;
    }
    printf("   [%.3f s]\n", C->seconds);
}

static void print_chain_summary(const cli *c, const setup *S, const chain_t *C)
{
    const gf_field *F = &S->F;
    char e1[2048];
    print_status(C);
    if (c->rule == RULE_FROB) printf("Zero events   not applicable (the Frobenius rule inverts no entries)\n");
    else if (C->start_index > 0) {
        /* --back walked to the root first, so the stored chain starts before P_0: the rounds after P_0 (what the galaxy
           list and a chain without --back count), those before it and the whole chain - as the app's Overview and the
           insights below say (leftovers: this line was printed before the walk and gave only the first number) */
        uint32_t fwd = 0, back = 0, first = 0, fz = first_zero_round(C);
        bool any = false;
        for (uint32_t i = 1; i < C->count; i++)
            if (C->flags[i] & PL_ZERO_INV) {
                if (i > C->start_index) fwd++;
                else back++;
                if (!any) first = i;
                any = true;
            }
        printf("Zero events   %u after P_0 (as the galaxy list counts)", fwd);
        if (fz) printf(", first in round %u", fz);
        /* a walk stopped by its limit (--max) did not reach the root: the count covers the planets walked, not the
           whole chain (leftovers review) */
        if (C->back_root_found)
            printf(" | %u before P_0 | %u in the whole chain root -> %s", back, fwd + back, C->status == CH_BLOCKED ? "dead planet" : "last planet");
        else
            printf(" | %u in the %u planets walked back (root not reached) | %u from planet -%u on", back, C->start_index, fwd + back,
                   C->start_index);
        if (any) printf(", the first at planet %" PRId64, (int64_t)first - (int64_t)C->start_index);
        printf(" (0 stays 0, SPEC 3.4)\n");
    } else {
        uint32_t fz = first_zero_round(C);
        printf("Zero events   %u round%s inverted a 0 (0 stays 0, SPEC 3.4)", C->zero_events, C->zero_events == 1 ? "" : "s");
        if (fz) printf(", first in round %u", fz);
        printf("\n");
    }
    if (c->nosym) printf("Sym. copy     detection off (--nosym)\n");
    else if (C->sym.found) {
        /* g = lambda * Frob^frob * mult_a * rot^rot, applied Frobenius first (chain.h); trivial parts are omitted */
        sbuf g;
        sb_init(&g);
        elem_text(c, F, C->sym.lambda, e1, sizeof e1);
        sb_addf(&g, "%s * ", e1);
        if (C->sym.rot) sb_addf(&g, "rot^%u(", C->sym.rot);
        if (C->sym.mult != 1) sb_addf(&g, "mult_%u(", C->sym.mult);
        if (C->sym.frob) sb_addf(&g, "Frob^%u(", C->sym.frob);
        sb_addf(&g, "P_0%s%s%s", C->sym.frob ? ")" : "", C->sym.mult != 1 ? ")" : "", C->sym.rot ? ")" : "");
        printf("Sym. copy     round %u: P_%u = %s\n", C->sym.round, C->sym.round, sb_str(&g));
        printf("              lambda %s, rotation %u right, multiplier %u%s, Frobenius power %u; a symmetric copy of the start forces a loop (SPEC 3.5)\n",
               e1, C->sym.rot, C->sym.mult, C->sym.mult == S->n - 1 && S->n > 2 ? " (reflection)" : "", C->sym.frob);
        sb_free(&g);
    } else if (C->status == CH_LOOP) printf("Sym. copy     none before the ring closes\n");
    else printf("Sym. copy     none (a copy would force a loop)\n");
    if (C->status == CH_LOOP) {
        uint32_t b = 0;
        uint64_t per = 0;
        gf_limb mu[GF_MAX_K];
        memset(mu, 0, sizeof mu);
        if (insight_det_blocks(C, &b, mu, &per)) {
            elem_text(c, F, mu, e1, sizeof e1);
            printf("DET blocks    %u values per block, each block = previous * %s; the DET stream repeats every %" PRIu64 " values (SPEC 4.2)\n", b, e1, per);
        } else printf("DET blocks    no block structure shorter than the loop\n");
    }
    if (F->p == 2 && S->n == 4) {
        gf_limb J[GF_MAX_K], K[GF_MAX_K], R[GF_MAX_K], u[GF_MAX_K];
        const gf_limb *row0 = chain_row(C, C->start_index);
        if (jk_compute(F, 4, row0, J, K, R, u)) {
            char e2[2048], e3[2048], e4[2048];
            uint32_t distinct = 0;
            gf_limb *seen = NULL;
            elem_text(c, F, J, e1, sizeof e1);
            elem_text(c, F, K, e2, sizeof e2);
            elem_text(c, F, R, e3, sizeof e3);
            elem_text(c, F, u, e4, sizeof e4);
            printf("J, K          J = %s, K = %s at P_0 (R = %s, u = %s; SPEC 5)\n", e1, e2, e3, e4);
            /* distinct K values along the chain (counted up to 64): K changes only at zero-inversion events. After --back
               the stored chain starts at the root: the whole chain and the part from P_0 on are counted (leftovers: only
               the part from P_0 on was, which read "K takes 1 value along the chain" next to insights reporting K
               changing at 6 zero-inversion events of the whole chain) */
            seen = (gf_limb *)xmalloc_or_null(65, (size_t)F->w * sizeof(gf_limb));
            if (seen) {
                uint32_t from_p0 = 0;
                for (uint32_t pass = 0; pass < (C->start_index > 0 ? 2u : 1u); pass++) {
                    distinct = 0;
                    for (uint32_t i = pass == 0 ? C->start_index : 0u; i < C->count; i++) {
                        gf_limb Ki[GF_MAX_K];
                        bool dup = false;
                        if (!jk_compute(F, 4, chain_row(C, i), NULL, Ki, NULL, NULL)) continue;
                        for (uint32_t j = 0; j < distinct && !dup; j++) dup = gf_equal(F, seen + (size_t)j * F->w, Ki);
                        if (!dup) memcpy(seen + (size_t)distinct++ * F->w, Ki, F->w * sizeof(gf_limb));
                        if (distinct > 64) break;
                    }
                    if (pass == 0) from_p0 = distinct;
                }
                if (C->start_index > 0 && C->back_root_found)
                    printf("              J is conserved; K takes %s%u value%s along the whole chain from the root, %s%u from P_0 on (it changes only at "
                           "zero-inversion events)\n", distinct > 64 ? "more than " : "", distinct > 64 ? 64 : distinct, distinct == 1 ? "" : "s",
                           from_p0 > 64 ? "more than " : "", from_p0 > 64 ? 64 : from_p0);
                else if (C->start_index > 0)          /* the walk stopped before the root (--max): the part walked */
                    printf("              J is conserved; K takes %s%u value%s from planet -%u on (the root was not reached), %s%u from P_0 on (it "
                           "changes only at zero-inversion events)\n", distinct > 64 ? "more than " : "", distinct > 64 ? 64 : distinct,
                           distinct == 1 ? "" : "s", C->start_index, from_p0 > 64 ? "more than " : "", from_p0 > 64 ? 64 : from_p0);
                else
                    printf("              J is conserved; K takes %s%u value%s along the chain (it changes only at zero-inversion events)\n", distinct > 64 ? "more than " : "",
                           distinct > 64 ? 64 : distinct, distinct == 1 ? "" : "s");
                free(seen);
            }
        } else printf("J, K          undefined for this start (c0+c2 = 0 or c1+c3 = 0)\n");
    } else printf("J, K          defined only for 4x4 circulants in characteristic 2\n");
}

static void flags_text(uint8_t f, char *buf, size_t sz)
{
    buf[0] = 0;
    snprintf(buf, sz, "%s%s%s%s%s%s", (f & PL_START) ? "start " : "", (f & PL_ZERO_INV) ? "zero-inv " : "", (f & PL_DEAD) ? "dead " : "",
             (f & PL_SYMCOPY) ? "sym-copy " : "", (f & PL_ROOT) ? "root " : "", (f & PL_BACKWARD) ? "backward " : "");
}

typedef struct {
    sbuf top, det, inv;
    char idx[24], fl[80];
} planet_line;

static void planet_line_fill(const cli *c, const setup *S, const chain_t *C, uint32_t i, planet_line *L)
{
    const gf_field *F = &S->F;
    gf_limb *tmp = (gf_limb *)xmalloc_or_null((size_t)S->n + 1, (size_t)F->w * sizeof(gf_limb));
    sb_init(&L->top);
    sb_init(&L->det);
    sb_init(&L->inv);
    snprintf(L->idx, sizeof L->idx, "%" PRId64, (int64_t)i - (int64_t)C->start_index);
    row_text(c, F, S->n, chain_row(C, i), &L->top);
    if (tmp) {
        extrap_det_of_row(F, S->n, chain_row(C, i), tmp);
        row_text(c, F, 1, tmp, &L->det);
        if (chain_planet_inverse(C, i, tmp)) row_text(c, F, S->n, tmp, &L->inv);
        else sb_addf(&L->inv, "singular");
        free(tmp);
    } else {
        sb_addf(&L->det, "?");
        sb_addf(&L->inv, "(out of memory)");
    }
    flags_text(C->flags[i], L->fl, sizeof L->fl);
}

#define PLANET_BLOCK 256u

/* planets P_0 .. P_{rows-1} (and the dead planet of a blocked chain), printed in blocks so that memory stays
 * bounded for large --rows; the column widths come from the first block */
static void print_planets(const cli *c, const setup *S, const chain_t *C, uint32_t rows)
{
    const uint32_t s = C->start_index, avail = C->count - s;
    const uint32_t shown = rows < avail ? rows : avail;
    const bool extra = shown < avail && C->status == CH_BLOCKED;
    const uint32_t total = shown + (extra ? 1u : 0u);
    planet_line *L;
    size_t wt = 7, wd = 3, wi = 24;
    if (shown == 0) return;
    L = (planet_line *)xmalloc_or_null(PLANET_BLOCK, sizeof *L);
    if (!L) {
        runtime_error("out of memory");
        return;
    }
    for (uint32_t base = 0; base < total; base += PLANET_BLOCK) {
        const uint32_t nb = total - base < PLANET_BLOCK ? total - base : PLANET_BLOCK;
        for (uint32_t j = 0; j < nb; j++) {
            const uint32_t idx = base + j;
            planet_line_fill(c, S, C, idx < shown ? s + idx : C->count - 1, &L[j]);
            if (base == 0) {
                if (L[j].top.len > wt) wt = L[j].top.len;
                if (L[j].det.len > wd) wd = L[j].det.len;
                if (L[j].inv.len > wi) wi = L[j].inv.len;
            }
        }
        if (base == 0) {
            if (wt > 96) wt = 96;
            if (wd > 48) wd = 48;
            if (wi > 96) wi = 96;
            printf("\n%8s  %-*s  %-*s  %-*s  %s\n", "planet", (int)wt, "top row", (int)wd, "det", (int)wi, "inverse I(P) (first row)", "flags");
        }
        for (uint32_t j = 0; j < nb; j++) {
            if (extra && base + j == shown) printf("%8s\n", "...");
            printf("%8s  %-*s  %-*s  %-*s  %s\n", L[j].idx, (int)wt, sb_str(&L[j].top), (int)wd, sb_str(&L[j].det), (int)wi, sb_str(&L[j].inv), L[j].fl);
            sb_free(&L[j].top);
            sb_free(&L[j].det);
            sb_free(&L[j].inv);
        }
        if (g_interrupted) break;
    }
    if (C->status == CH_LOOP && shown == avail) printf("%8u  = P_0: the ring closes\n", C->loop_len);
    else if (shown < avail) printf("          (%u of %u planets shown; --rows N shows more)\n", total, avail);
    free(L);
}

/* --back: the walk to the root (SPEC 3.3), done before anything about the chain is printed (leftovers: the chain command
 * printed its summary first, so its zero-event and K lines described P_0 on while the insights described the whole
 * chain). Returns 0 = walked (root found or not), 1 = a loop (no root), 2 = not an inverse rule, 3 = status without a
 * backward walk, 4 = unsupported, -1 = failed (reported). */
static int walk_backward(const cli *c, chain_t *C)
{
    int rc;
    if (C->status == CH_LOOP) return 1;
    if (c->rule != RULE_INV && c->rule != RULE_INV_STRICT) return 2;
    if (C->status != CH_BLOCKED && C->status != CH_CAPPED && C->status != CH_BLOCKED_ZERO) return 3;
    rc = chain_extend_backward(C, c->max_planets, cancel_flag());
    if (rc == GFX_ERR_UNSUPPORTED) return 4;
    if (rc != GFX_OK && rc != GFX_ERR_CANCELLED) {
        runtime_error("chain_extend_backward: %s", gfx_err_str(rc));
        return -1;
    }
    return 0;
}

/* the Root / Whole chain lines of a walk_backward result */
static void print_backward_result(const setup *S, const cli *c, chain_t *C, int walked)
{
    sbuf rb;
    printf("\n");
    if (walked == 1) {
        printf("Root          none: a loop has no root (walking back returns to the start, SPEC 3.3)\n");
        return;
    }
    if (walked == 2) {
        printf("Root          backward walks are defined for the inverse rules only\n");
        return;
    }
    if (walked == 3) {
        printf("Root          not computed (chain status %s)\n", chain_status_name(C->status));
        return;
    }
    if (walked == 4) {
        printf("Root          not available for this chain (%s)\n", gfx_err_str(GFX_ERR_UNSUPPORTED));
        return;
    }
    if (walked < 0) return;
    if (!C->back_root_found) {
        printf("Root          not reached within %u backward rounds%s\n", C->back_rounds, g_interrupted ? " (interrupted)" : "");
        return;
    }
    sb_init(&rb);
    row_text(c, &S->F, S->n, chain_row(C, 0), &rb);
    printf("Root          %s  after %u backward rounds (planet -%u); its entrywise inverse is singular (SPEC 3.3)\n", sb_str(&rb), C->back_rounds, C->back_rounds);
    sb_free(&rb);
    if (C->status == CH_BLOCKED)
        printf("Whole chain   root -> dead planet: %u rounds, %u planets; (polynomial, root) identifies this chain\n", C->back_rounds + C->rounds, C->count);
    else printf("Whole chain   root -> P_0: %u rounds; the forward part is %s\n", C->back_rounds, chain_status_name(C->status));
}

static void print_backward(const cli *c, const setup *S, chain_t *C)
{
    print_backward_result(S, c, C, walk_backward(c, C));
}

static void print_insights(const chain_t *C, const start_info *si, const xstream *xs, const dict *D, const dict_hits *hits, const dict_stats *st)
{
    insights I;
    memset(&I, 0, sizeof I);
    insight_solar(C, si, xs, D, hits, st, &I);
    if (I.n) {
        printf("\nInsights\n");
        for (size_t i = 0; i < I.n; i++) {
            const insight *x = &I.v[i];
            const char *lv = x->level == INS_STRIKING ? "STRIKING" : x->level == INS_NOTABLE ? "notable " : "info    ";
            if (x->planet != UINT32_MAX) printf("  %s  %s  (planet %" PRId64 ")\n", lv, x->text, (int64_t)x->planet - (int64_t)C->start_index);
            else printf("  %s  %s\n", lv, x->text);
        }
    }
    insights_free(&I);
}

static int cmd_chain(const cli *c)
{
    setup S;
    chain_t C;
    int rc = setup_build(c, &S, c->pos[0], c->pos[1], c->pos[2], c->pos[3]);
    if (rc) {
        setup_free(&S);
        return rc;
    }
    printf("MGFE %s - chain\n", MGFE_VERSION_STR);
    print_setup(c, &S);
    if ((rc = run_chain(c, &S, &C)) != 0) {
        setup_free(&S);
        return rc;
    }
    {
        /* the walk to the root comes first, so the summary, the planets and the insights describe the same chain */
        const int walked = c->back ? walk_backward(c, &C) : 0;
        print_chain_summary(c, &S, &C);
        print_planets(c, &S, &C, c->rows_set ? c->rows : 12u);
        if (c->back) print_backward_result(&S, c, &C, walked);
    }
    print_insights(&C, &S.si, NULL, NULL, NULL, NULL);
    chain_free(&C);
    setup_free(&S);
    return g_interrupted ? EXIT_INTERRUPTED : 0;
}

/* ================================================================================================
 * Streams
 * ================================================================================================ */

static uint32_t per_planet_of(xs_kind k, uint32_t n)
{
    return k == XS_ROW ? n : k == XS_DET ? 1u : mat_minor2_count(n);
}

/* the planet count for xstream_build (0 = the whole chain): --max-values stops a stream after whole planets exactly as
 * the app does (universe_jobs.c build_streams), so 'mgfe_cli words ... --max-values N' reproduces its numbers */
static uint32_t stream_planets(const cli *c, const chain_t *C, xs_kind k)
{
    const uint64_t per = per_planet_of(k, C->n);
    uint64_t planets = C->count;
    if (!c->max_values || planets * per <= c->max_values) return 0;
    planets = c->max_values / per;
    return planets ? (uint32_t)planets : 1u;
}

/* --back for streams / words: walk to the root first, so the streams start there (as in the app after a root walk) */
static void streams_back(const cli *c, const setup *S, chain_t *C)
{
    if (!c->back) return;
    print_backward(c, S, C);
    if (C->start_index) printf("Streams       start at the root (chain index 0 = planet -%u), as in the app after a root walk\n", C->start_index);
}

static void streams_limit_note(const cli *c, const chain_t *C, xs_kind k)
{
    const uint32_t p = stream_planets(c, C, k);
    if (p) printf("  limited by --max-values to planets 0..%u of %u (chain indices)\n", p - 1u, C->count);
}

/* the first values of a stream, computed directly from the planets (no stored values needed) */
static void print_stream_values(const cli *c, const setup *S, const chain_t *C, xs_kind kind, uint32_t max_values)
{
    const gf_field *F = &S->F;
    const uint32_t per = per_planet_of(kind, S->n);
    gf_limb *v = (gf_limb *)xmalloc_or_null((size_t)per + S->n, (size_t)F->w * sizeof(gf_limb));
    uint32_t done = 0;
    sbuf b;
    char e[2048];
    if (!v) return;
    sb_init(&b);
    for (uint32_t pl = C->start_index; pl < C->count && done < max_values; pl++) {
        const gf_limb *row = chain_row(C, pl);
        if (kind == XS_ROW) memcpy(v, row, (size_t)S->n * F->w * sizeof(gf_limb));
        else if (kind == XS_DET) extrap_det_of_row(F, S->n, row, v);
        else extrap_micro_of_row(F, S->n, row, v);
        for (uint32_t s = 0; s < per && done < max_values; s++, done++) {
            elem_text(c, F, v + (size_t)s * F->w, e, sizeof e);
            sb_addf(&b, "%s%s", (s == 0 && done) ? " | " : (done ? " " : ""), e);
        }
    }
    printf("  values: %s%s\n", sb_str(&b), done == max_values ? " ..." : "");
    sb_free(&b);
    free(v);
}

/* letters grouped by planet (ROW, MICRO) or in tens (DET), wrapped at about 76 columns */
static void print_stream_letters(const xstream *X, uint64_t count)
{
    const uint64_t L = count < X->text_len ? count : X->text_len;
    uint32_t prev = UINT32_MAX;
    uint64_t col = 0, values = 0;
    bool per_line = X->per_planet >= 25;
    printf("  letters:");
    for (uint64_t pos = 0; pos < L; pos++) {
        uint32_t pl = 0, sl = 0;
        xstream_locate(X, pos, &pl, &sl);
        if (per_line) {
            if (pl != prev) {
                printf("\n    P%-6u ", pl);
                col = 12;
            } else if (col >= 76) {
                printf("\n            ");
                col = 12;
            }
        } else {
            bool sep = false;
            if (X->per_planet > 1) sep = pl != prev;
            else if (pl != prev) sep = (values++ % 10) == 0;
            if (pos == 0 || col >= 72) {
                printf("\n    ");
                col = 4;
            } else if (sep) {
                putchar(' ');
                col++;
            }
        }
        putchar(X->text[pos]);
        col++;
        prev = pl;
    }
    if (L < X->text_len) printf(" ...");
    printf("\n");
}

static const char *stream_short(xs_kind k)
{
    return k == XS_ROW ? "ROW" : k == XS_DET ? "DET" : "MICRO";
}

static int cmd_streams(const cli *c)
{
    setup S;
    chain_t C;
    int rc = setup_build(c, &S, c->pos[0], c->pos[1], c->pos[2], c->pos[3]);
    uint64_t count = c->count_set ? c->count : 240;
    if (rc) {
        setup_free(&S);
        return rc;
    }
    printf("MGFE %s - streams\n", MGFE_VERSION_STR);
    print_setup(c, &S);
    if ((rc = run_chain(c, &S, &C)) != 0) {
        setup_free(&S);
        return rc;
    }
    print_status(&C);
    if (c->rows_set) print_planets(c, &S, &C, c->rows);
    streams_back(c, &S, &C);
    for (int k = 0; k < XS_COUNT; k++) {
        xstream X;
        if (c->stream >= 0 && c->stream != k) continue;
        memset(&X, 0, sizeof X);
        rc = xstream_build(&X, &C, (xs_kind)k, c->letters, 0, stream_planets(c, &C, (xs_kind)k), false, cancel_flag());
        if (rc != GFX_OK) {
            runtime_error("xstream_build(%s): %s", xs_name((xs_kind)k), gfx_err_str(rc));
            xstream_free(&X);
            break;
        }
        printf("\n%s stream - %s: %u value%s per planet x %u planets = %" PRIu64 " values, %" PRIu64 " letters (%s)%s\n", stream_short((xs_kind)k),
               xs_name((xs_kind)k), X.per_planet, X.per_planet == 1 ? "" : "s", X.planets, X.length, X.text_len, letter_mode_name(c->letters),
               X.cyclic ? ", cyclic (a loop: words may wrap around)" : "");
        print_stream_values(c, &S, &C, (xs_kind)k, k == XS_MICRO ? 36u : 24u);
        print_stream_letters(&X, count);
        xstream_free(&X);
    }
    chain_free(&C);
    setup_free(&S);
    return g_interrupted ? EXIT_INTERRUPTED : (rc == GFX_OK ? 0 : EXIT_RUNTIME);
}

/* ================================================================================================
 * Words
 * ================================================================================================ */

typedef struct {
    uint32_t id, count;
    uint64_t first_pos;
    bool wraps;
    double expected;
    bool notable;
} word_row;

static int word_row_cmp(const void *a, const void *b)
{
    const word_row *x = (const word_row *)a, *y = (const word_row *)b;
    if (x->notable != y->notable) return x->notable ? -1 : 1;
    if (x->expected != y->expected) return x->expected < y->expected ? -1 : 1;
    if (x->first_pos != y->first_pos) return x->first_pos < y->first_pos ? -1 : 1;
    return 0;
}

static int hit_id_cmp(const void *a, const void *b)
{
    const dict_hit *x = (const dict_hit *)a, *y = (const dict_hit *)b;
    if (x->id != y->id) return x->id < y->id ? -1 : 1;
    if (x->pos != y->pos) return x->pos < y->pos ? -1 : 1;
    return 0;
}

static const char *langs_text(uint8_t m, char *buf, size_t sz)
{
    snprintf(buf, sz, "%s%s%s", (m & (1u << LANG_EN)) ? "EN " : "", (m & (1u << LANG_DE)) ? "DE " : "", (m & (1u << LANG_USER)) ? "user" : "");
    return buf;
}

static int load_dictionaries(const cli *c, dict *D)
{
    static const char *const FILES[2] = {"words_en.txt", "words_de.txt"};
    char dir[1100], path[1200];
    int rc;
    if (c->data_dir) snprintf(dir, sizeof dir, "%s", c->data_dir);
    else snprintf(dir, sizeof dir, "%sdata", gfx_exe_dir());
    /* Each default list on its own: dict_load_default returns the first error even when the other list loaded, and
     * the return value of a load counts only the words it newly added. Whether any words are available is decided by
     * dict_size below, never by summing return values. */
    for (int l = 0; l < 2; l++) {
        size_t dl = strlen(dir);
        const bool sep = dl > 0 && dir[dl - 1] != '/' && dir[dl - 1] != '\\';
        snprintf(path, sizeof path, "%s%s%s", dir, sep ? "/" : "", FILES[l]);
        rc = dict_load_file(D, path, l ? LANG_DE : LANG_EN);
        if (rc < 0) fprintf(stderr, "mgfe_cli: warning: cannot load %s (%s)\n", path, gfx_err_str(rc));
    }
    if (c->dict_file) {
        rc = dict_load_file(D, c->dict_file, LANG_USER);
        if (rc < 0) return runtime_error("cannot load the word list %s: %s", c->dict_file, gfx_err_str(rc));
    }
    if (dict_size(D, -1) == 0)
        return runtime_error("no words loaded from %s (expected words_en.txt / words_de.txt; use --data DIR or --dict FILE)", dir);
    rc = dict_build(D);
    if (rc != GFX_OK) return runtime_error("dict_build: %s", gfx_err_str(rc));
    return 0;
}

static void print_word_stats(const xstream *X, const dict_stats *st, int kind, uint32_t n)
{
    static const char *const NULL_UNITS[4] = {"letters", "letters within one period", "whole runes", "whole classes of equal minors"};
    insight_judgement J;
    double r;
    /* the IoC and chi2 of ONE period (a stream repeated R times per lap has every letter count R times: the lap's IoC
     * is inflated and its chi2 is R times one period's), compared with the language values only where they apply
     * (insight_stream_judgement: mod26 over a large field, never MICRO, whose minors are tied within a planet) */
    insight_stream_judgement(X, kind, n, st, &J);
    r = J.reps > 1.0 ? J.reps : 1.0;
    printf("  %" PRIu64 " letters%s; index of coincidence %.4f%s (random values in this alphabet %.4f", st->letters, X->cyclic ? " (cyclic)" : "",
           J.ioc, r > 1.0 ? " per period" : "", J.random_ioc);
    if (J.language_ioc) printf(", English 0.066, German 0.076)\n");
    else if (kind == XS_MICRO) printf("; the minors of a circulant are tied, SPEC 4.3: structure, not language)\n");
    else printf("; the language values 0.066 / 0.076 do not apply)\n");
    printf("  chi2%s vs English %.1f (best Caesar shift %d: %.1f), vs German %.1f (best shift %d: %.1f)\n", r > 1.0 ? " per period" : "",
           st->chi2_en / r, st->caesar_en, st->caesar_chi2_en / r, st->chi2_de / r, st->caesar_de, st->caesar_chi2_de / r);
    printf("  hits: %.0f observed, %.2f expected by chance (i.i.d. letters, Poisson P(X >= observed) = %.3g)", st->observed_total, st->expected_total,
           st->poisson_p);
    if (st->shuffles)
        printf("; %u shuffles of %s: %.2f +- %.2f (z = %+.2f)", st->shuffles, NULL_UNITS[st->null_kind < 4 ? st->null_kind : 0], st->shuffle_mean,
               st->shuffle_sd, st->z_shuffle);
    if (st->period_reps > 1) printf("\n  the stream repeats exactly %u times per lap: every word occurs %u times", st->period_reps, st->period_reps);
    if (st->null_kind == DICT_NULL_MINOR_CLASSES || st->null_kind == DICT_NULL_RUNES)
        printf("\n  the i.i.d. expectation ignores this stream's structure (%s); the shuffle baseline keeps it",
               st->null_kind == DICT_NULL_RUNES ? "rune digraphs" : "equal minors within a planet");
    printf("\n  by length:");
    for (int l = 2; l <= DICT_MAXLEN_STATS; l++)
        if (st->observed_by_len[l] || st->expected_by_len[l] >= 0.005)
            printf("  %d%s: %u / %.2f", l, l == DICT_MAXLEN_STATS ? "+" : "", st->observed_by_len[l], st->expected_by_len[l]);
    printf("   (observed / expected)\n");
    if (J.judged && J.verdict >= INSV_CHANCE && J.verdict <= INSV_MORE) {
        /* the verdict the app shows, with its look-elsewhere context (SPEC 7.4: about 5 % of random starts get a verdict
           other than chance even with the chain spread) */
        static const char *const VW[5] = {"not judged", "consistent with chance", "fewer hits than chance",
                                          "somewhat more hits than chance", "more hits than chance"};
        printf("  verdict: %s%s\n", VW[J.verdict], J.verdict == INSV_CHANCE ? ""
               : " (about 1 stream in 20 gets a verdict other than chance by luck alone, SPEC 7.4; never evidence of a message)");
    }
}

static void print_word_table(const dict *D, const xstream *X, const dict_hits *H, const dict_stats *st, uint64_t max_rows)
{
    dict_hit *h;
    word_row *rows;
    size_t nrows = 0;
    char lb[32];
    double W[256];
    if (H->n == 0) {
        printf("  no words found\n");
        return;
    }
    h = (dict_hit *)xmalloc_or_null(H->n, sizeof *h);
    rows = (word_row *)xmalloc_or_null(H->n, sizeof *rows);
    if (!h || !rows) {
        free(h);
        free(rows);
        runtime_error("out of memory");
        return;
    }
    /* placements of a word = windows of its length that hold letters only ('.' of mod26-a1 breaks words) and, for
     * runes29, start and end on rune boundaries, exactly as in the stream's expected counts (SPEC 7.4) */
    insight_stream_windows(X, 255u, W);
    memcpy(h, H->v, H->n * sizeof *h);
    qsort(h, H->n, sizeof *h, hit_id_cmp);
    for (size_t i = 0; i < H->n; i++) {
        const uint32_t len = dict_word_len(D, h[i].id);
        if (nrows && rows[nrows - 1].id == h[i].id) {
            rows[nrows - 1].count++;
            continue;
        }
        rows[nrows].id = h[i].id;
        rows[nrows].count = 1;
        rows[nrows].first_pos = h[i].pos;
        rows[nrows].wraps = h[i].wraps != 0;
        /* (windows) x prod f: dict_word_expected with one placement gives prod f */
        rows[nrows].expected = len <= 255u ? W[len] * dict_word_expected(st->letter_freq, dict_word(D, h[i].id), len, len, false)
                                           : dict_word_expected(st->letter_freq, dict_word(D, h[i].id), len, X->text_len, X->cyclic);
        /* SPEC 7.4 (notable only if 6+ letters or expected below 0.01), with the look-elsewhere effect: a word of this
         * length at all must be expected less than 0.01 times (insight.h) */
        rows[nrows].notable = insight_word_notable(st, len);
        nrows++;
    }
    qsort(rows, nrows, sizeof *rows, word_row_cmp);
    printf("  %-20s %4s  %-8s %6s  %-14s %10s  %s\n", "word", "len", "lists", "count", "first at", "expected", "note");
    for (size_t i = 0; i < nrows && i < max_rows; i++) {
        uint32_t pl = 0, sl = 0;
        char at[32];
        xstream_locate(X, rows[i].first_pos, &pl, &sl);
        snprintf(at, sizeof at, "P%u:%u%s", pl, sl, rows[i].wraps ? " (wraps)" : "");
        printf("  %-20s %4u  %-8s %6u  %-14s %10.4f  %s\n", dict_word(D, rows[i].id), dict_word_len(D, rows[i].id),
               langs_text(dict_word_langs(D, rows[i].id), lb, sizeof lb), rows[i].count, at, rows[i].expected, rows[i].notable ? "notable" : "");
    }
    if (nrows > max_rows) printf("  ... %zu more distinct words (--count N lists more)\n", nrows - (size_t)max_rows);
    free(h);
    free(rows);
}

static int cmd_words(const cli *c)
{
    setup S;
    chain_t C;
    dict *D = NULL;
    xstream X[XS_COUNT];
    dict_hits H[XS_COUNT];
    dict_stats ST[XS_COUNT];
    int rc = setup_build(c, &S, c->pos[0], c->pos[1], c->pos[2], c->pos[3]);
    int built = 0;
    memset(X, 0, sizeof X);
    memset(H, 0, sizeof H);
    memset(ST, 0, sizeof ST);
    if (rc) {
        setup_free(&S);
        return rc;
    }
    D = dict_new();
    if (!D) {
        setup_free(&S);
        return runtime_error("out of memory");
    }
    if ((rc = load_dictionaries(c, D)) != 0) {
        dict_free(D);
        setup_free(&S);
        return rc;
    }
    printf("MGFE %s - words\n", MGFE_VERSION_STR);
    print_setup(c, &S);
    printf("Dictionary    %u English, %u German, %u user words; minimum length %u; searching %s\n", dict_size(D, LANG_EN), dict_size(D, LANG_DE),
           dict_size(D, LANG_USER), c->min_len, c->lang_mask == LANGMASK_ALL ? "all lists" : c->lang_mask == (1u << LANG_EN) ? "English" :
                                                                                             c->lang_mask == (1u << LANG_DE) ? "German" : "the user list");
    if ((rc = run_chain(c, &S, &C)) != 0) {
        dict_free(D);
        setup_free(&S);
        return rc;
    }
    print_status(&C);
    streams_back(c, &S, &C);
    for (int k = 0; k < XS_COUNT && !g_interrupted; k++) {
        rc = xstream_build(&X[k], &C, (xs_kind)k, c->letters, 0, stream_planets(c, &C, (xs_kind)k), false, cancel_flag());
        if (rc != GFX_OK) break;
        built = k + 1;
        rc = dict_search(D, X[k].text, X[k].text_len, X[k].cyclic, c->min_len, c->lang_mask, &H[k]);
        if (rc != GFX_OK) break;
        insight_keep_rune_aligned(&X[k], &H[k]);        /* runes29: a word may not cut a rune (SPEC 7.4), as the app */
        /* SPEC 7.4 statistics with the baseline that keeps the stream's structure (MICRO classes, runes, periods) */
        insight_stream_stats(&X[k], D, c->min_len, c->lang_mask, &H[k], c->shuffles, c->seed + (uint64_t)k, &ST[k]);
    }
    if (rc != GFX_OK) runtime_error("stream search failed: %s", gfx_err_str(rc));
    for (int k = 0; k < built; k++) {
        if (c->stream >= 0 && c->stream != k) continue;
        printf("\n%s stream - %s (%s letters)\n", stream_short((xs_kind)k), xs_name((xs_kind)k), letter_mode_name(c->letters));
        streams_limit_note(c, &C, (xs_kind)k);
        print_word_stats(&X[k], &ST[k], k, C.n);
        print_word_table(D, &X[k], &H[k], &ST[k], c->count_set ? c->count : 25u);
    }
    if (built == XS_COUNT) print_insights(&C, &S.si, X, D, H, ST);
    printf("\nWord hits are experimental search results: a long stream contains many short words by chance (SPEC 7.4).\n"
           "Compare observed with expected counts; a hit is never evidence of an intended message by itself.\n");
    for (int k = 0; k < XS_COUNT; k++) {
        dict_hits_free(&H[k]);
        xstream_free(&X[k]);
    }
    dict_free(D);
    chain_free(&C);
    setup_free(&S);
    return g_interrupted ? EXIT_INTERRUPTED : (rc == GFX_OK ? 0 : EXIT_RUNTIME);
}

/* ================================================================================================
 * Galaxy (batch)
 * ================================================================================================ */

static int u32_cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static void print_spread(const char *what, uint32_t *v, uint32_t n)
{
    if (!n) return;
    qsort(v, n, sizeof *v, u32_cmp);
    printf("  %-14s %7u   min %u, median %u, max %u\n", what, n, v[0], v[n / 2], v[n - 1]);
}

static bool same_result(const mgfe_batch_result *a, const mgfe_batch_result *b)
{
    return a->status == b->status && a->rounds == b->rounds && a->loop_len == b->loop_len && a->zero_events == b->zero_events && a->final_hash == b->final_hash;
}

static void result_text(const mgfe_batch_result *r, char *buf, size_t sz)
{
    switch ((chain_status)r->status) {
    case CH_LOOP: snprintf(buf, sz, "loop %u", r->loop_len); break;
    case CH_BLOCKED: snprintf(buf, sz, "blocked %u", r->rounds); break;
    case CH_BLOCKED_ZERO: snprintf(buf, sz, "blocked-zero %u", r->rounds); break;
    case CH_CAPPED: snprintf(buf, sz, "capped %u", r->rounds); break;
    case CH_CANCELLED: snprintf(buf, sz, "cancelled"); break;
    default: snprintf(buf, sz, "%s", chain_status_name((chain_status)r->status)); break;
    }
}

static int run_batch_device(const cli *c, const mgfe_batch_desc *d, mgfe_batch_result *out, batch_device dev, batch_device *used, double *secs)
{
    volatile uint32_t progress = 0;
    monitor M;
    double t0 = gfx_now();
    int rc;
    monitor_start(&M, &progress, d->count, "solar systems");
    if (dev == BATCH_CPU) {
        rc = batch_run_cpu(d, out, c->threads, cancel_flag(), &progress);
        *used = BATCH_CPU;
    } else if (dev == BATCH_GPU) {
        rc = batch_run_gpu(d, out, cancel_flag(), &progress);
        *used = BATCH_GPU;
    } else if (c->threads_set && batch_auto_device(d) == BATCH_CPU) {
        rc = batch_run_cpu(d, out, c->threads, cancel_flag(), &progress); /* auto chose the CPU: honour --threads */
        *used = BATCH_CPU;
    } else rc = batch_run(d, out, BATCH_AUTO, cancel_flag(), &progress, used);
    monitor_stop(&M);
    *secs = gfx_now() - t0;
    return rc;
}

static int cmd_galaxy(const cli *c)
{
    uint32_t p = 0, k = 0, count = 0, *irrs = NULL, *digits = NULL;
    uint64_t exact = 0, limit = c->limit_set ? c->limit : DEFAULT_ENUM_LIMIT;
    bool fits = false, sampled = false;
    char cnt[64], ft[96];
    setup S;
    mgfe_batch_desc d;
    mgfe_batch_result *res = NULL, *res2 = NULL;
    mgfe_gpu_info info;
    batch_device used = BATCH_CPU, used2 = BATCH_GPU;
    double secs = 0, secs2 = 0;
    int rc;

    memset(&S, 0, sizeof S);
    memset(&info, 0, sizeof info);
    if ((rc = parse_p(c, c->pos[0], &p)) != 0) return rc;
    if ((rc = parse_k(c, c->pos[1], &k)) != 0) return rc;
    count_text(p, k, cnt, sizeof cnt, &exact, &fits);
    if (k == 1) count = 1;
    else if (!c->sample_set && fits && exact <= limit) count = (uint32_t)exact;
    else {
        sampled = true;
        count = c->sample_set ? c->sample : DEFAULT_SAMPLE;
        if (fits && exact < count) count = (uint32_t)exact;
    }
    irrs = (uint32_t *)xmalloc_or_null((size_t)count, (k + 1) * sizeof(uint32_t));
    if (!irrs) return runtime_error("out of memory for %u polynomials", count);
    {
        uint32_t got = 0;
        if (sampled) {
            poly_sampler sp;
            poly_sampler_init(&sp, p, k, c->seed);
            while (got < count && poly_sampler_next(&sp, irrs + (size_t)got * (k + 1))) got++;
        } else {
            poly_iter it;
            poly_iter_init(&it, p, k);
            while (got < count && poly_iter_next(&it, irrs + (size_t)got * (k + 1))) got++;
        }
        if (got == 0) {
            free(irrs);
            return runtime_error("no irreducible polynomial of degree %u over GF(%u) was found", k, p);
        }
        count = got;
    }
    /* the starting digits do not depend on the IRR (SPEC 2.3): build them once in the first solar system */
    if ((rc = setup_field(c, &S, p, k, irrs)) != 0 || (rc = setup_start(c, &S, c->pos[2])) != 0) {
        setup_free(&S);
        free(irrs);
        return rc;
    }
    digits = (uint32_t *)xmalloc_or_null((size_t)S.n * k, sizeof(uint32_t));
    res = (mgfe_batch_result *)xmalloc_or_null(count, sizeof *res);
    if (!digits || !res) {
        free(digits);
        free(res);
        free(irrs);
        setup_free(&S);
        return runtime_error("out of memory");
    }
    for (uint32_t i = 0; i < S.n; i++) gf_to_digits(&S.F, S.row + (size_t)i * S.F.w, digits + (size_t)i * k);
    memset(&d, 0, sizeof d);
    d.abi_version = MGFE_GPU_ABI_VERSION;
    d.p = p;
    d.k = k;
    d.n = S.n;
    d.rule = (uint32_t)c->rule;
    d.max_planets = c->max_planets;
    d.count = count;
    d.irrs = irrs;
    d.start_digits = digits;

    field_title(p, k, ft, sizeof ft);
    printf("MGFE %s - galaxy %s\n", MGFE_VERSION_STR, ft);
    if (k == 1) printf("Solar systems 1 (x, SPEC 1.2)\n");
    else if (sampled) printf("Solar systems %s monic irreducible polynomials; sampled %u of %s (deterministic, seed %" PRIu64 ", SPEC 8.2)\n", cnt, count, cnt, c->seed);
    else printf("Solar systems %s monic irreducible polynomials; computing all %u in code order\n", cnt, count);
    {
        sbuf rb;
        char hb[320], et[48], ct[96];
        sb_init(&rb);
        row_text(c, &S.F, S.n, S.row, &rb);
        printf("Input         \"%s\" -> %u symbols (%s)%s, %ux%u start, map %s: %s\n", S.text, S.sym.m, enc_text(&S.sym, et, sizeof et),
               cap_text(&S, ct, sizeof ct), S.n, S.n, map_name(S.si.used), row_head(&rb, hb, sizeof hb));
        sb_free(&rb);
    }
    if (S.si.note[0]) printf("Start note    %s\n", S.si.note);
    if (S.si.singular) printf("Start         singular in every solar system (SPEC 2.3): every chain is blocked after 0 rounds\n");
    printf("Confinement   subfield degree %u of %u in the first solar system%s\n", S.si.subfield_degree, k,
           (k > 1 && S.si.subfield_degree == 1) ? ": constants of GF(p), every solar system runs the identical chain (SPEC 2.6)" : "");
    printf("Rule          %s; planet limit %u\n", rule_text(c->rule), c->max_planets);

    if (c->device != BATCH_CPU || c->validate) {
        int g = gpu_load(NULL, &info);
        if ((c->device == BATCH_GPU || c->validate) && g != GFX_OK) {
            free(digits);
            free(res);
            free(irrs);
            setup_free(&S);
            return runtime_error("the GPU is not available: %s", info.error[0] ? info.error : "mgfe_cuda.dll could not be loaded");
        }
        if (g == GFX_OK) printf("GPU           %s (compute %d.%d, %d SMs, %.1f GB)\n", info.name, info.cc_major, info.cc_minor, info.sm_count, (double)info.mem_bytes / 1e9);
        else printf("GPU           not available (%s); using the CPU\n", info.error[0] ? info.error : "no backend");
    }
    rc = run_batch_device(c, &d, res, c->validate ? BATCH_CPU : c->device, &used, &secs);
    if (rc != GFX_OK && rc != GFX_ERR_CANCELLED) {
        free(digits);
        free(res);
        free(irrs);
        setup_free(&S);
        return runtime_error("batch failed: %s", gfx_err_str(rc));
    }
    if (c->validate && rc == GFX_OK) {
        res2 = (mgfe_batch_result *)xmalloc_or_null(count, sizeof *res2);
        if (!res2) rc = GFX_ERR_NOMEM;
        else rc = run_batch_device(c, &d, res2, BATCH_GPU, &used2, &secs2);
    }

    if (!c->quiet) {
        printf("\n%7s  %-18s %-18s %10s  %s\n", "#", "solar system", "result", "zero ev.", "polynomial");
        print_rule_line(78);
        for (uint32_t i = 0; i < count; i++) {
            char lab[96], rt[48], pt[200];
            const uint32_t *f = irrs + (size_t)i * (k + 1);
            poly_label_fmt(p, k, f, c->fmt, lab, sizeof lab);
            poly_format(p, k, f, pt, sizeof pt);
            if (strlen(pt) > 44) pt[0] = 0;
            result_text(&res[i], rt, sizeof rt);
            printf("%7u  %-18s %-18s %10u  %s\n", i + 1, k == 1 ? "x" : lab, rt, res[i].zero_events, pt);
        }
    }
    {
        uint32_t *loops = (uint32_t *)xmalloc_or_null(count, sizeof(uint32_t)), *blocked = (uint32_t *)xmalloc_or_null(count, sizeof(uint32_t));
        uint32_t nl = 0, nb = 0, nz = 0, nc = 0, nx = 0;
        uint64_t total_rounds = 0;
        for (uint32_t i = 0; i < count; i++) {
            total_rounds += res[i].status == CH_LOOP ? res[i].loop_len : res[i].rounds;
            if (res[i].status == CH_LOOP) {
                if (loops) loops[nl] = res[i].loop_len;
                nl++;
            } else if (res[i].status == CH_BLOCKED) {
                if (blocked) blocked[nb] = res[i].rounds;
                nb++;
            } else if (res[i].status == CH_BLOCKED_ZERO) nz++;
            else if (res[i].status == CH_CAPPED) nc++;
            else nx++;
        }
        printf("\nTotals for %u solar systems (%s, %.2f s, %.3g rounds/s)\n", count, used == BATCH_GPU ? "GPU" : "CPU threads", secs,
               secs > 0 ? (double)total_rounds / secs : 0.0);
        if (loops) print_spread("loops", loops, nl);
        if (blocked) print_spread("blocked", blocked, nb);
        if (nz) printf("  %-14s %7u\n", "blocked-zero", nz);
        if (nc) printf("  %-14s %7u   unterminated within %u planets\n", "capped", nc, c->max_planets);
        if (nx) printf("  %-14s %7u\n", "not finished", nx);
        printf("  %-14s %7" PRIu64 "\n", "rounds", total_rounds);
        free(loops);
        free(blocked);
    }
    if (c->validate) {
        uint32_t bad = 0;
        if (rc != GFX_OK) printf("\nValidation    the GPU run failed: %s\n", gfx_err_str(rc));
        else {
            for (uint32_t i = 0; i < count; i++)
                if (!same_result(&res[i], &res2[i])) {
                    char lab[96], a[48], b[48];
                    poly_label_fmt(p, k, irrs + (size_t)i * (k + 1), c->fmt, lab, sizeof lab);
                    result_text(&res[i], a, sizeof a);
                    result_text(&res2[i], b, sizeof b);
                    if (++bad <= 20)
                        printf("MISMATCH      #%u %s: CPU %s z%u h%016" PRIX64 " | GPU %s z%u h%016" PRIX64 "\n", i + 1, lab, a, res[i].zero_events, res[i].final_hash,
                               b, res2[i].zero_events, res2[i].final_hash);
                }
            printf("\nValidation    %u of %u solar systems agree between CPU (%.2f s) and GPU (%.2f s)%s\n", count - bad, count, secs, secs2,
                   bad ? "" : ": identical results");
        }
        free(res2);
        free(digits);
        free(res);
        free(irrs);
        setup_free(&S);
        if (g_interrupted) return EXIT_INTERRUPTED;
        return rc != GFX_OK ? EXIT_RUNTIME : (bad ? EXIT_MISMATCH : 0);
    }
    free(digits);
    free(res);
    free(irrs);
    setup_free(&S);
    return g_interrupted ? EXIT_INTERRUPTED : 0;
}

/* ================================================================================================
 * Bench
 * ================================================================================================ */

static int cmd_bench(const cli *c)
{
    uint32_t p = 0, k = 0, f[GF_MAX_K + 1], n = c->nmode == SIZE_FIXED ? c->n : 4u;
    uint64_t exact = 0, rng = c->seed * 0x9E3779B97F4A7C15ull + 12345, rounds = 0;
    bool fits = false;
    char cnt[64], ft[96];
    setup S;
    gf_limb *row;
    double t_single = 0, cpu, gpu = 0, budget = c->seconds;
    uint32_t maxp;
    mgfe_gpu_info info;
    int rc;
    memset(&S, 0, sizeof S);
    if ((rc = parse_p(c, c->pos[0], &p)) != 0) return rc;
    if ((rc = parse_k(c, c->pos[1], &k)) != 0) return rc;
    {
        poly_iter it;
        poly_iter_init(&it, p, k);
        if (!poly_iter_next(&it, f)) return runtime_error("no irreducible polynomial found");
    }
    if ((rc = setup_field(c, &S, p, k, f)) != 0) return rc;
    field_title(p, k, ft, sizeof ft);
    count_text(p, k, cnt, sizeof cnt, &exact, &fits);
    printf("MGFE %s - benchmark %s, %ux%u circulants, rule %s, about %.1f s per measurement\n", MGFE_VERSION_STR, ft, n, n, chain_rule_name(c->rule), budget);
    printf("Solar system  %s (first in code order); %s per element\n", S.label, S.F.kind == GF_POLY ? "several limbs" : "one limb");
    row = (gf_limb *)xmalloc_or_null(n, (size_t)S.F.w * sizeof(gf_limb));
    if (!row) {
        setup_free(&S);
        return runtime_error("out of memory");
    }
    /* single chain with stored planets; random starts until the time budget is used (memory capped at 256 MB) */
    maxp = (uint32_t)(256.0 * 1024 * 1024 / ((double)n * S.F.w * sizeof(gf_limb)));
    if (maxp < 64) maxp = 64;
    {
        double t0 = gfx_now();
        uint32_t cap = 256;
        while (gfx_now() - t0 < budget * 0.5 && !g_interrupted) {
            chain_t C;
            uint32_t d[GF_MAX_K];
            for (uint32_t i = 0; i < n; i++) {
                for (uint32_t t = 0; t < k; t++) d[t] = (uint32_t)gfx_rand_below(&rng, p);
                gf_from_digits(&S.F, row + (size_t)i * S.F.w, d);
            }
            chain_init(&C);
            if (chain_run(&C, &S.F, n, row, c->rule, cap, false, cancel_flag(), NULL) == GFX_OK) {
                rounds += C.count;
                t_single += C.seconds;
                if (C.status == CH_CAPPED && C.seconds < budget * 0.1 && cap < maxp) cap = cap * 4 < maxp ? cap * 4 : maxp;
            }
            chain_free(&C);
        }
    }
    printf("\n  single chain, 1 thread, planets stored : %s%.3g rounds/s (%" PRIu64 " rounds)\n", t_single > 0 ? "" : "~", t_single > 0 ? rounds / t_single : 0.0,
           rounds);
    cpu = batch_benchmark(p, k, n, BATCH_CPU, budget);
    printf("  batch on the CPU, %u logical processors : %.3g rounds/s\n", gfx_cpu_count(), cpu);
    memset(&info, 0, sizeof info);
    if (gpu_load(NULL, &info) == GFX_OK) {
        gpu = batch_benchmark(p, k, n, BATCH_GPU, budget);
        if (gpu > 0) printf("  batch on the GPU (%s), galaxy-sized : %.3g rounds/s\n", info.name, gpu);
        else printf("  batch on the GPU (%s) : not supported for this field and size (the CPU computes it)\n", info.name);
    } else printf("  batch on the GPU                       : not available (%s)\n", info.error[0] ? info.error : "mgfe_cuda.dll not loaded");
    {
        /* the galaxy a default run computes (SPEC 8.2) and the device --device auto would pick for it */
        const uint32_t N = k == 1 ? 1u : (fits && exact <= DEFAULT_ENUM_LIMIT) ? (uint32_t)exact : DEFAULT_SAMPLE;
        mgfe_batch_desc d;
        batch_device dev;
        double rate;
        memset(&d, 0, sizeof d);
        d.abi_version = MGFE_GPU_ABI_VERSION;
        d.p = p;
        d.k = k;
        d.n = n;
        d.rule = (uint32_t)c->rule;
        d.max_planets = DEFAULT_MAX_PLANETS;
        d.count = N;
        dev = batch_auto_device(&d);
        if (dev == BATCH_GPU && !(gpu > 0)) dev = BATCH_CPU;
        rate = dev == BATCH_GPU ? gpu : cpu;
        if (rate > 0)
            printf("\nEstimate      %u solar systems (%s IRRs in all) on the %s (--device auto): about %.3g s if every chain runs to %u planets, "
                   "about %.3g s at 10,000 rounds per chain (measured throughput; an estimate, SPEC 8.4)\n", N, cnt,
                   dev == BATCH_GPU ? "GPU" : "CPU", (double)N * DEFAULT_MAX_PLANETS / rate, DEFAULT_MAX_PLANETS, (double)N * 1e4 / rate);
    }
    free(row);
    setup_free(&S);
    return g_interrupted ? EXIT_INTERRUPTED : 0;
}

/* ================================================================================================
 * Numerology, irr, help
 * ================================================================================================ */

static void numerology_line(const char *what, uint64_t v)
{
    uint32_t r = numerology_reduce(v);
    const char *kw = numerology_keyword(r);
    printf("  %-34s %8" PRIu64 "  -> %2u%s%s%s\n", what, v, r, numerology_is_master(r) ? " (master number)" : "", kw && kw[0] ? "  " : "", kw ? kw : "");
}

static int cmd_numerology(const cli *c)
{
    sbuf t;
    numerology_values nv;
    sb_init(&t);
    for (int i = 0; i < c->npos; i++) sb_addf(&t, i ? " %s" : "%s", c->pos[i]);
    if (t.failed) return runtime_error("out of memory");
    memset(&nv, 0, sizeof nv);
    numerology_of_text(sb_str(&t), &nv);
    printf("Numerology of \"%s\" - traditional and interpretive (SPEC 7.5), not mathematics\n", sb_str(&t));
    printf("  %-34s %8u\n", "letters counted", nv.letters);
    numerology_line("simple (A1Z26)", nv.simple);
    numerology_line("Pythagorean", nv.pythagorean);
    numerology_line("Chaldean", nv.chaldean);
    numerology_line("soul urge (vowels, Pythagorean)", nv.vowels_pyth);
    numerology_line("personality (consonants, Pythag.)", nv.consonants_pyth);
    numerology_line("Gematria Primus (runic reading)", nv.gematria_primus);
    printf("  digital roots: simple %u, Pythagorean %u, Chaldean %u, vowels %u, consonants %u, Gematria Primus %u\n", nv.root_simple, nv.root_pyth,
           nv.root_chald, nv.root_vowels, nv.root_consonants, nv.root_primus);
    sb_free(&t);
    return 0;
}

static int cmd_irr(const cli *c)
{
    uint32_t p = 0, k = 0, f[GF_MAX_K + 1], shown = 0;
    uint64_t exact = 0, limit = c->limit_set ? c->limit : 100;
    bool fits = false;
    char cnt[64], ft[96], lab[96], pl[4400];
    int rc;
    if ((rc = parse_p(c, c->pos[0], &p)) != 0) return rc;
    if ((rc = parse_k(c, c->pos[1], &k)) != 0) return rc;
    field_title(p, k, ft, sizeof ft);
    if (k == 1) {
        printf("%s: one solar system, x: every monic linear polynomial gives the same arithmetic, the integers mod %u (SPEC 1.2)\n", ft, p);
        return 0;
    }
    count_text(p, k, cnt, sizeof cnt, &exact, &fits);
    printf("%s: %s monic irreducible polynomials of degree %u over GF(%u) (Gauss, SPEC 1.5)\n", ft, cnt, k, p);
    if (c->sample_set) printf("showing a deterministic sample of %u (seed %" PRIu64 ")\n", c->sample, c->seed);
    else if (!fits || exact > limit) printf("showing the first %" PRIu64 " in increasing code order (--limit N shows more)\n", limit);
    printf("\n%6s  %-20s %6s  %-9s  %s\n", "#", "label", "weight", "primitive", "polynomial");
    {
        poly_iter it;
        poly_sampler sp;
        uint64_t want = c->sample_set ? c->sample : limit;
        if (c->sample_set) poly_sampler_init(&sp, p, k, c->seed);
        else poly_iter_init(&it, p, k);
        while (shown < want && !g_interrupted && (c->sample_set ? poly_sampler_next(&sp, f) : poly_iter_next(&it, f))) {
            bool known = false, prim = poly_is_primitive(p, k, f, &known);
            poly_label_fmt(p, k, f, c->fmt, lab, sizeof lab);
            poly_format(p, k, f, pl, sizeof pl);
            printf("%6u  %-20s %6u  %-9s  %s\n", shown + 1, lab, poly_weight(k, f), known ? (prim ? "yes" : "no") : "?", pl);
            shown++;
        }
    }
    if (fits && !c->sample_set && shown < exact) printf("... %" PRIu64 " more\n", exact - shown);
    return g_interrupted ? EXIT_INTERRUPTED : 0;
}

/* fit <text>: SPEC 2.5 over the universe of every prime power q <= --max-q (the core's enc_fit_count / enc_fit_suggest,
 * the same code as the app) */
static int cmd_fit(const cli *c)
{
    symbols s;
    enc_row row;
    uint32_t total = 0, fp[5], fk[5], cnt, i;
    char a[48], b[48], d[48], qm[48], et[48], vals[512];
    size_t o = 0;
    int rc;
    memset(&s, 0, sizeof s);
    rc = enc_parse(c->pos[0], c->enc, &s);
    if (rc != GFX_OK) {
        int r;
        if (rc == GFX_ERR_PARSE) r = usage_error(c, "cannot read \"%s\" as %s: %s", c->pos[0], enc_name(s.kind), s.note[0] ? s.note : gfx_err_str(rc));
        else r = runtime_error("enc_parse: %s", gfx_err_str(rc));
        enc_free(&s);
        return r;
    }
    enc_row_shape(&s, c->nmode, c->n, c->map, &row);
    vals[0] = '\0';
    for (i = 0; i < row.m && i < 20u && o + 24 < sizeof vals; i++)
        o += (size_t)snprintf(vals + o, sizeof vals - o, "%s%" PRIu64, i ? " " : "", s.v[i]);
    if (row.m > 20u) snprintf(vals + o, sizeof vals - o, " ...");
    printf("Input   \"%s\" -> %u symbol%s (%s): %s; n = %u (%s)", c->pos[0], s.m, s.m == 1 ? "" : "s", enc_text(&s, et, sizeof et), vals,
           row.n, c->nmode == SIZE_STRING_LENGTH ? "row length" : "fixed");
    if (row.capped) printf("; capped: the first %u of %u symbols used", row.m, row.m_in);
    else if (row.padded && c->map == MAP_DIRECT) printf("; padded with %u zero%s", row.n - row.m, row.n - row.m == 1 ? "" : "s");
    printf("; map %s\n", map_name(c->map));
    if (s.note[0]) printf("        note: %s\n", s.note);
    if (c->map == MAP_SPREAD)
        printf("Fit     a field holds the row when p > %" PRIu64 " (k >= 2: each symbol becomes a coefficient mod p) or q > %" PRIu64 " (k = 1)\n",
               row.max_sym, row.max_sym);
    else
        printf("Fit     a field holds the row when q > %" PRIu64 "\n", row.max_sym);
    cnt = enc_fit_count(c->max_q, row.max_sym, c->map, &total, fp, fk, 5);
    gfx_format_count(0.0, cnt, true, a, sizeof a);
    gfx_format_count(0.0, total, true, b, sizeof b);
    gfx_format_count(0.0, total - cnt, true, d, sizeof d);
    gfx_format_count(0.0, c->max_q, true, qm, sizeof qm);
    printf("        %s of the %s prime powers q <= %s hold it; %s do not\n", a, b, qm, d);
    if (cnt) {
        printf("        the smallest that hold it:");
        for (i = 0; i < 5u && fp[i]; i++) {
            char fn[48];
            field_name(fp[i], fk[i], fn, sizeof fn);
            printf("%s %s", i ? "," : "", fn);
        }
        printf("\n");
    } else {
        enc_fit_help h;
        bool any = false;
        enc_fit_suggest(row.max_sym, c->max_q, &h);
        printf("        none holds it:");
        if (h.raise_max_q) {
            char r[48];
            gfx_format_count(0.0, h.raise_max_q, true, r, sizeof r);
            printf(" raise the universe to q <= %s", r);
            any = true;
        }
        if (h.prime_p) {
            printf("%s add GF(%u)", any ? " |" : "", h.prime_p);
            any = true;
        }
        printf("%s add GF(2^%u)\n", any ? " |" : "", h.pow2_k);
    }
    if (c->map == MAP_DIRECT) {
        uint64_t lam = 0;
        uint32_t per = 0;
        const row_structure st = enc_row_structure(s.v, row.m, row.n, &lam, &per);
        switch (st) {
        case ROW_IDENTITY:
            printf("Row     structure: identity (P_1 = P_0 under the rule inverse: a fixed point in every field)\n");
            break;
        case ROW_SCALAR:
            printf("Row     structure: scalar %" PRIu64 " (P_1 = P_0 under the rule inverse: a fixed point in every field)\n", lam);
            break;
        case ROW_ZERO: printf("Row     structure: zero (singular in every field: blocked after 0 rounds)\n"); break;
        case ROW_PERIODIC: printf("Row     structure: period %u (singular in every field: blocked after 0 rounds)\n", per); break;
        default: break;
        }
    }
    enc_free(&s);
    return 0;
}

static int cmd_help(const cli *c)
{
    if (c->npos == 1) {
        const cmddef *d = find_cmd(c->pos[0]);
        if (!d) return usage_error(NULL, "no such command \"%s\"", c->pos[0]);
        printf("mgfe_cli %s - %s\n", d->name, d->summary);
        print_cmd_usage(stdout, d);
        print_cmd_options(stdout, d);
        return 0;
    }
    printf("mgfe_cli %s - command-line research tool of the Multi-Galois Field Explorer (docs/SPEC.md)\n\n", MGFE_VERSION_STR);
    printf("A text becomes a universe: galaxies are finite fields GF(p^k), solar systems their irreducible polynomials,\n"
           "planets the matrices of the inverse chain (circulant -> matrix inverse -> entrywise inverse -> ...).\n\n");
    printf("usage: mgfe_cli <command> [arguments] [options]\n\ncommands:\n");
    for (size_t i = 0; i < NCMDS; i++) {
        char head[64];
        snprintf(head, sizeof head, "%s %s", CMDS[i].name, CMDS[i].args);
        printf("  %-38s %s\n", head, CMDS[i].summary);
    }
    printf("\nThe <irr> argument: first (the first IRR in code order), sample[:SEED], a code (0x11B, 283), a polynomial\n"
           "(\"x^8 + x^4 + x^3 + x + 1\"), or coefficients constant first (1,1,0,1,1,0,0,0,1).\n");
    printf("\noptions (any order, before or after the arguments; --name=value works too; -- ends the options):\n");
    for (size_t i = 0; i < NOPTS; i++) {
        char head[96];
        snprintf(head, sizeof head, "%s%s%s", OPTS[i].name, OPTS[i].arg ? " " : "", OPTS[i].arg ? OPTS[i].arg : "");
        if (strlen(head) > 30) printf("  %s\n  %-30s  %s\n", head, "", OPTS[i].help);
        else printf("  %-30s  %s\n", head, OPTS[i].help);
    }
    printf("\nThe row (SPEC 2.2, 2.5): by default the numbers (or codes) of the text are the first row of the circulant as typed:\n"
           "n = their count (2..16; only the first 16 are used), and a field GF(q) must hold every one of them (q > the largest);\n"
           "a field that cannot is refused with exit code 2 unless --fold reduces the symbols mod q.\n");
    printf("\nexamples:\n"
           "  mgfe_cli irr 2 8\n"
           "  mgfe_cli chain 97 2 x^2+8x+23 1,0\n"
           "  mgfe_cli chain 2 8 0x11B \"E8 B5 FC C2\" --enc hex --rows 8\n"
           "  mgfe_cli chain 2 8 0x11B \"E8 B5 FC C2\" --enc hex --fmt hex\n"
           "  mgfe_cli chain 2 8 0x12D \"6D 84 66 67\" --enc hex --back\n"
           "  mgfe_cli chain 3 3 \"x^3 + 2x + 1\" \"{1,6,3,9,0}\"\n"
           "  mgfe_cli streams 2 8 0x163 \"E8 B5 FC C2\" --enc hex --stream det\n"
           "  mgfe_cli words 2 8 first \"HELLO WORLD\" --lang en --min 5\n"
           "  mgfe_cli galaxy 2 8 \"E8 B5 FC C2\" --enc hex --validate\n"
           "  mgfe_cli galaxy 3301 40 \"E8 B5 FC C2\" --enc hex --n 4 --map spread --sample 64 --max 300\n"
           "  mgfe_cli fit 300,1\n"
           "  mgfe_cli fit \"\xE2\x82\xACuro\" --enc utf16\n"
           "  mgfe_cli bench 2 16 --n 4\n"
           "  mgfe_cli numerology \"HELLO WORLD\"\n");
    printf("\nexit codes: 0 ok, 1 runtime error, 2 usage error or a field that cannot hold the row, 3 interrupted (Ctrl+C), "
           "4 CPU/GPU mismatch (--validate)\n");
    return 0;
}

/* argv: UTF-8 strings (SPEC 2.1: every text argument is read as UTF-8) */
static int cli_main(int argc, char **argv)
{
    cli c;
    int rc = cli_parse(&c, argc, argv);
    if (rc) return rc;
    signal(SIGINT, on_sigint);
    rc = c.cmd->fn(&c);
    fflush(stdout);
    if (g_interrupted) fprintf(stderr, "mgfe_cli: interrupted\n");
    return rc;
}

#ifdef _WIN32
/* Windows entry point. The narrow argv of main() is converted by the C runtime to the ANSI code page (Windows-1252 on
 * a western system): rune glyphs become '?', and an umlaut arrives as one Windows-1252 byte, which the core's UTF-8
 * decoder rejects, so the text silently loses letters. wmain receives the command line as UTF-16 and every argument
 * is converted to UTF-8 here. File paths given as arguments (--dict, --data) are then UTF-8 too, which dict.c opens
 * through the wide file API. windows.h is included this late so that its macros cannot affect the code above. */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

static UINT g_console_out_cp; /* console output code page to restore at exit (0 = unchanged); main thread only */

static void restore_console_cp(void)
{
    if (g_console_out_cp) SetConsoleOutputCP(g_console_out_cp);
}

int wmain(int argc, wchar_t **wargv)
{
    char **argv = (char **)calloc((size_t)argc + 1, sizeof *argv);
    int rc;
    if (!argv) {
        fputs("mgfe_cli: error: out of memory\n", stderr);
        return EXIT_RUNTIME;
    }
    for (int i = 0; i < argc; i++) {
        /* unpaired surrogates (not valid UTF-16) become U+FFFD */
        const int need = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
        if (need <= 0 || !(argv[i] = (char *)malloc((size_t)need)) ||
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, argv[i], need, NULL, NULL) != need) {
            fprintf(stderr, "mgfe_cli: error: cannot convert argument %d to UTF-8\n", i);
            return EXIT_RUNTIME;
        }
    }
    /* the output echoes the UTF-8 input: let a console show it, and give the console its code page back at exit */
    if (CLI_ISATTY(stdout) || CLI_ISATTY(stderr)) {
        const UINT old = GetConsoleOutputCP();
        if (old && old != CP_UTF8 && SetConsoleOutputCP(CP_UTF8)) {
            g_console_out_cp = old;
            atexit(restore_console_cp);
        }
    }
    rc = cli_main(argc, argv);
    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return rc;
}
#else
int main(int argc, char **argv)
{
    return cli_main(argc, argv);
}
#endif
