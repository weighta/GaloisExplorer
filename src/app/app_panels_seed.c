/* app_panels_seed.c - the seed panel: the row editor and the seed disclosure at the top left of the free view, at every
 * level after the explosion (design B4; the user's red drawing of the circulant [a b c / c a b / b c a] next to the
 * Universe button), and the title screen's seed preview. Owner: app-panels.
 *
 * LAYOUT (pn_seed_panel): x = the free view's left edge (12 px right of the left panel), y = under the top bar; width
 * 630 px (more for a wide grid, at most the free view). One header row: [chevron] row> [the row field] [encoding]
 * [matrix size] (two lines below 530 px); a status line when there is something to say (the draft's notice with
 * [Apply] [Revert], or the cap / skip chips); then the body (folded by the chevron): a caption (which matrix this is:
 * your row, the galaxy's, the solar system's P_0, or the draft), the row line (universe and galaxy levels), the n x n
 * circulant C[i][j] = row[(j - i) mod n] between thin brackets, and the facts (structure or outcome, fit, shape, field,
 * planet, size). Values are the integers of the row (the same in every galaxy that holds it: literal Direct rows), or in
 * a computed solar system the field elements of P_0 in the number format (decimal by default).
 *
 * LETTER MODE (F12): when the values are too wide, one letter per distinct nonzero value in order of first appearance
 * (a = the first value of row 0, b = the next new one, ...; zero stays a dim 0), with a legend: for distinct values this
 * is exactly the user's drawing; the [123] / [abc] chip switches (letters can always be forced).
 *
 * HEIGHT (B4.8, F13, F14): at most L.bottom - y - 140 px at the universe and galaxy levels, and at most 35 % of the free
 * view in a solar system or at a planet, where the facts are folded to one "notes" line by default (remembered per
 * level). When the content is taller: (1) facts cut to their first 2 lines + "k more notes", (2) compact grid rows,
 * (3) facts folded to the notes line, (4) an elided grid (rows 0 .. r-3, a dim (vertical dots), row n-1; a click shows every row),
 * (5) the body scrolls. The draft notice and the empty-state block are never cut.
 *
 * Nothing allocates per frame: the cells are cached by their key (the draft preview's key, or the solar system and its
 * versions, and the number format); the galaxy-level start of a research mapping (universe_galaxy_start) per (galaxy,
 * row_version, format). */
#include "app_panels_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#define SEED_PREF_W         630.0f   /* px at 96 dpi */
#define SEED_NARROW_W       530.0f   /* below this width the header takes two lines */
#define SEED_BOTTOM_RESERVE 140.0f   /* px kept free under the panel (progress bar, toasts) at the universe / galaxy level */
#define SEED_SOLAR_SHARE    0.35f    /* the height cap in a solar system / at a planet: share of the free view's height */

static float g_s = 1.0f;
static float maxf_(float a, float b) { return a > b ? a : b; }
static float minf_(float a, float b) { return a < b ? a : b; }

/* ================================================================================================ cells === */
typedef struct {
    uint64_t key;
    bool     valid;
    uint32_t n;
    bool     elements;                 /* field elements of a computed P_0 (else the row's integers) */
    char     cell[MAT_MAX_N][48];      /* entry j of row 0, as shown in value mode */
    bool     zero[MAT_MAX_N];
    int      letter[MAT_MAX_N];        /* letter index of entry j (-1: zero) */
    int      nletters;
    char     legend[700];              /* "a = 97 - b = 98 - c = 99" */
    char     det[96];                  /* det P_0 (elements only) */
    bool     det_zero;
} seed_cells;

static struct {
    seed_cells cells;
    bool     force_letters;            /* the [abc] chip */
    bool     all_rows;                 /* the (vertical dots) line was clicked: every row, the body scrolls */
    bool     all_facts;                /* "k more notes" was clicked */
    /* the galaxy-level P_0 of a research mapping (universe_galaxy_start, F15) */
    bool     gs_valid;
    uint32_t gs_gi, gs_rowver, gs_gen;
    int      gs_map, gs_rc;
    gf_field gs_F;
    gf_limb *gs_row;
    /* the [Compute] estimate of the open galaxy (universe_estimate_row: never measures) */
    bool     ce_valid;
    uint32_t ce_gi, ce_rowver, ce_bench, ce_lver, ce_gen;
    double   ce_s;
} SP;

static uint64_t mix(uint64_t h, uint64_t v) { return gfx_hash_mix(h, v); }

static const char *const LETTERS = "abcdefghijklmnop";

static void legend_build(seed_cells *C)
{
    size_t used = 0;
    int L;
    C->legend[0] = '\0';
    for (L = 0; L < C->nletters; L++) {
        uint32_t j;
        for (j = 0; j < C->n; j++)
            if (C->letter[j] == L) {
                const int w = snprintf(C->legend + used, sizeof C->legend - used, "%s%c = %s", L ? " \xC2\xB7 " : "", LETTERS[L],
                                       C->cell[j]);
                if (w > 0 && (size_t)w < sizeof C->legend - used) used += (size_t)w;
                break;
            }
    }
}

/* the row's integers v[0 .. n): decimal, or hex in the hex format (two digits when all < 256, no "0x") */
static void cells_from_ints(seed_cells *C, const uint64_t *v, uint32_t n, int fmt)
{
    uint64_t mx = 0;
    uint32_t i, j;
    C->n = n;
    C->elements = false;
    C->nletters = 0;
    C->det[0] = '\0';
    C->det_zero = false;
    for (i = 0; i < n; i++) if (v[i] > mx) mx = v[i];
    for (i = 0; i < n; i++) {
        if (fmt == GFX_NUMFMT_HEX) snprintf(C->cell[i], sizeof C->cell[i], mx < 256u ? "%02llX" : "%llX", (unsigned long long)v[i]);
        else snprintf(C->cell[i], sizeof C->cell[i], "%llu", (unsigned long long)v[i]);
        C->zero[i] = v[i] == 0u;
        C->letter[i] = -1;
        if (C->zero[i]) continue;
        for (j = 0; j < i; j++)
            if (!C->zero[j] && v[j] == v[i]) { C->letter[i] = C->letter[j]; break; }
        if (C->letter[i] < 0 && C->nletters < 16) C->letter[i] = C->nletters++;
    }
    legend_build(C);
}

/* the field elements of a row (n entries of F->w limbs) in the number format; equal entries compared as elements */
static void cells_from_elems(seed_cells *C, const gf_field *F, const gf_limb *row, uint32_t n, int fmt)
{
    uint32_t i, j;
    C->n = n;
    C->elements = true;
    C->nletters = 0;
    for (i = 0; i < n; i++) {
        const gf_limb *a = row + (size_t)i * F->w;
        pn_elem(F, a, fmt, true, C->cell[i], sizeof C->cell[i]);
        C->zero[i] = gf_is_zero(F, a);
        C->letter[i] = -1;
        if (C->zero[i]) continue;
        for (j = 0; j < i; j++)
            if (!C->zero[j] && memcmp(row + (size_t)j * F->w, a, sizeof(gf_limb) * F->w) == 0) { C->letter[i] = C->letter[j]; break; }
        if (C->letter[i] < 0 && C->nletters < 16) C->letter[i] = C->nletters++;
    }
    legend_build(C);
    {
        gf_limb d[GF_MAX_K];
        extrap_det_of_row(F, n, row, d);
        pn_elem(F, d, fmt, false, C->det, sizeof C->det);
        C->det_zero = gf_is_zero(F, d);
    }
}

/* the APPLIED row (U->input with U->set's encoding, size and mapping) in the preview's terms: the body shows it while
   the draft cannot be applied (no symbols, a number too large, no ASCII character), instead of the draft's zero row */
static const app_row_info *applied_row_info(const app *A)
{
    static app_row_info I;
    static uint64_t key;
    static bool valid;
    const universe *U = &A->U;
    const uint64_t k = mix(mix(U->row_version, U->explode_gen), mix(U->vis_version, ((uint64_t)U->ng << 8) ^ (uint64_t)U->set.map));
    uint32_t i, m;
    if (valid && key == k) return &I;
    memset(&I, 0, sizeof I);
    I.key = mix(k, 0x6170706C69656421ull);
    I.rc = GFX_OK;
    I.requested = U->sym.requested;
    I.kind = U->sym.kind;
    I.map = U->set.map;
    I.row = U->row;
    m = U->row.m < U->row.n ? U->row.m : U->row.n;
    for (i = 0; i < U->row.n && i < MAT_MAX_N; i++) I.v[i] = (i < m && i < U->sym.m && U->sym.v) ? U->sym.v[i] : 0u;
    if (U->row.capped && U->sym.v)
        for (i = U->row.m; i < U->sym.m && I.n_tail < 4u; i++) I.tail[I.n_tail++] = U->sym.v[i];
    I.n_skipped = U->sym.n_skipped;
    memcpy(I.skipped_cp, U->sym.skipped_cp, sizeof I.skipped_cp);
    I.n_pairs = U->sym.n_pairs;
    I.n_invalid = U->sym.n_invalid;
    snprintf(I.note, sizeof I.note, "%s", U->sym.note);
    I.fits = U->n_visible;
    I.hidden = U->ng - U->n_visible;
    I.galaxy_s = I.solar_s = -1.0;
    I.structure = ROW_PLAIN;
    if (U->set.map == MAP_DIRECT) I.structure = enc_row_structure(I.v, m, U->row.n, &I.lambda, &I.period);
    I.cls = ROWD_NONE;
    key = k;
    valid = true;
    return &I;
}

/* the number of galaxies a universe with every prime power q <= 2^k has, for the field ranges an Extend beyond 2^20
   offers (2^21 .. 2^24, the largest range, ENC_FIT_MAX_Q); as enc_fit_count counts them (mgfe_cli fit 1 --max-q 2^k),
   without its sieve of up to 35 ms in a frame. 0 for any other q */
static uint32_t prime_powers_pow2(uint64_t q)
{
    switch (q) {
    case 1ull << 21: return 155921u;
    case 1ull << 22: return 296347u;
    case 1ull << 23: return 564688u;
    case 1ull << 24: return 1078555u;
    default: return 0u;
    }
}

/* the seed panel's rectangle in the last frame it was drawn, and the level it was drawn at (UX-3: app_core frames a
   solar system in the part of the free view the panel leaves uncovered) */
static struct { float r[4]; int level; bool valid; } SEEDR;

bool pn_seed_rect(float out[4], int *level)
{
    if (!SEEDR.valid) return false;
    memcpy(out, SEEDR.r, sizeof SEEDR.r);
    if (level) *level = SEEDR.level;
    return true;
}

/* the galaxy's own P_0 under a research mapping (F15), cached per (galaxy, row_version, mapping) */
static bool galaxy_start(app *A, uint32_t gi)
{
    if (SP.gs_valid && SP.gs_gi == gi && SP.gs_rowver == A->U.row_version && SP.gs_map == (int)A->U.set.map &&
        SP.gs_gen == A->U.explode_gen)
        return SP.gs_rc == GFX_OK;
    if (SP.gs_valid && SP.gs_rc == GFX_OK) { gf_free(&SP.gs_F); free(SP.gs_row); }
    SP.gs_row = NULL;
    memset(&SP.gs_F, 0, sizeof SP.gs_F);
    SP.gs_rc = universe_galaxy_start(&A->U, gi, &SP.gs_F, &SP.gs_row, NULL);
    SP.gs_valid = true;
    SP.gs_gi = gi;
    SP.gs_rowver = A->U.row_version;
    SP.gs_map = (int)A->U.set.map;
    SP.gs_gen = A->U.explode_gen;
    return SP.gs_rc == GFX_OK;
}

/* ================================================================================================ facts === */
typedef struct { char text[420]; char tag[64]; uint32_t col; } seed_fact;
static seed_fact FACT[14];
static int NFACT;

static void fact(const char *tag, uint32_t col, const char *fmt, ...)
{
    va_list ap;
    if (NFACT >= (int)(sizeof FACT / sizeof FACT[0])) return;
    va_start(ap, fmt);
    vsnprintf(FACT[NFACT].text, sizeof FACT[NFACT].text, fmt, ap);
    va_end(ap);
    snprintf(FACT[NFACT].tag, sizeof FACT[NFACT].tag, "%s", tag);
    FACT[NFACT].col = col;
    NFACT++;
}

/* M10-M13: the field-independent structure of a literal row (Direct). The fixed-point facts M10 / M11 hold under the
   rule inverse only: under the strict rule the inverse of the identity (or of a scalar) has 0 entries, so every chain
   stops at P_0 (CH_BLOCKED_ZERO after 0 rounds); under the Frobenius rules the identity is a fixed point too (1 and 0
   map to themselves), a scalar in general not */
static void structure_fact(const app *A, const app_row_info *P)
{
    const chain_rule rule = A->U.set.rule;
    char lam[32];
    switch (P->structure) {
    case ROW_IDENTITY:
        if (rule == RULE_INV)
            fact("identity", UI_COL_TEXT, "This is the identity matrix. It is invertible (it is its own inverse), and the entrywise "
                 "inverse keeps 1 and 0, so one round gives it back: P_1 = P_0, a fixed point in every field.");
        else if (rule == RULE_INV_STRICT)
            fact("identity: blocked (strict)", UI_COL_BLOCKED, "This is the identity matrix. It is its own inverse, but that inverse "
                 "has 0 entries, so under the strict rule every chain stops at P_0 (blocked after 0 rounds).");
        else
            fact("identity", UI_COL_TEXT, "This is the identity matrix: it is its own inverse, and the rule %s keeps 1 and 0, so "
                 "P_1 = P_0, a fixed point in every field.", chain_rule_name(rule));
        break;
    case ROW_SCALAR:
        snprintf(lam, sizeof lam, "%llu", (unsigned long long)P->lambda);
        if (rule == RULE_INV)
            fact("scalar", UI_COL_TEXT, "This is %s \xC3\x97 the identity: its inverse is %s\xE2\x81\xBB\xC2\xB9 \xC3\x97 the identity, and "
                 "the entrywise inverse turns it back, so P_1 = P_0 (a fixed point) in every field.", lam, lam);
        else if (rule == RULE_INV_STRICT)
            fact("scalar: blocked (strict)", UI_COL_BLOCKED, "This is %s \xC3\x97 the identity: its inverse %s\xE2\x81\xBB\xC2\xB9 \xC3\x97 the "
                 "identity has 0 entries, so under the strict rule every chain stops at P_0 (blocked after 0 rounds).", lam, lam);
        else fact("scalar", UI_COL_TEXT, "This is %s \xC3\x97 the identity (invertible in every field that holds it).", lam);
        break;
    case ROW_ZERO:
        fact("zero", UI_COL_BAD, "The zero matrix has no inverse: every chain stops at P_0 (blocked after 0 rounds).");
        break;
    case ROW_PERIODIC:
        if (P->period <= 1u)
            fact("singular", UI_COL_BAD, "All entries are equal, so the matrix has no inverse in any field: every chain stops at P_0 "
                 "(blocked after 0 rounds).");
        else
            fact("singular", UI_COL_BAD, "The row repeats every %u entries, so the matrix has no inverse in any field: every chain "
                 "stops at P_0 (blocked after 0 rounds).", P->period);
        break;
    default:
        break;
    }
}

/* M14 / M15: how many galaxies hold the row (always: draft preview counts; universe_count_fitting) */
static void fit_fact(const app *A, const app_row_info *P, bool only_when_hidden)
{
    const bool num = P->kind == ENC_NUMBERS;
    char mx[32], a[32], b[32], c[32];
    snprintf(mx, sizeof mx, "%llu", (unsigned long long)P->row.max_sym);
    if (P->hidden == 0) {
        if (!only_when_hidden) fact("every galaxy holds it", UI_COL_TEXT, "Largest %s %s: every galaxy holds it.", num ? "number" : "value", mx);
        return;
    }
    if (P->fits == 0) return;                                 /* the empty state says it */
    pn_u64(P->fits, a, sizeof a);
    pn_u64(A->U.ng, b, sizeof b);
    pn_u64(P->hidden, c, sizeof c);
    {
        char tag[64];
        snprintf(tag, sizeof tag, "%s hidden", c);
        if (P->map == MAP_SPREAD)
            fact(tag, UI_COL_TEXT, "Largest %s %s: %s of %s galaxies hold it (p > %s for k \xE2\x89\xA5 2, q > %s for prime fields); "
                 "%s are hidden.", num ? "number" : "value", mx, a, b, mx, mx, c);
        else
            fact(tag, UI_COL_TEXT, "Largest %s %s: %s of %s galaxies hold it (q > %s); %s smaller one%s %s hidden.",
                 num ? "number" : "value", mx, a, b, mx, c, P->hidden == 1 ? "" : "s", P->hidden == 1 ? "is" : "are");
    }
}

/* M7 - M9, M27: the row's shape */
static void shape_facts(const app *A, const app_row_info *P, bool universe_level)
{
    const char *u1 = enc_unit(P->kind, false), *un = enc_unit(P->kind, true);
    if (P->row.capped) {
        const uint32_t more = P->row.m_in - P->row.m;
        char tag[48];
        snprintf(tag, sizeof tag, "capped %u of %u", P->row.m, P->row.m_in);
        if (A->set.nmode == SIZE_FIXED)
            fact(tag, UI_COL_WARN, "Only the first %u %s are used (matrix size %u\xC3\x97%u): %u more %s ignored.", P->row.m, un,
                 P->row.n, P->row.n, more, more == 1 ? "is" : "are");
        else
            fact(tag, UI_COL_WARN, "Only the first 16 %s are used (the largest matrix is 16\xC3\x97" "16): %u more %s ignored.", un, more,
                 more == 1 ? "is" : "are");
    }
    if (P->row.padded && P->row.m > 0) {
        const uint32_t k = P->row.n - P->row.m;
        if (P->row.m == 1 && P->row.n == 2)
            fact("padded", UI_COL_DIM, "One %s: padded with a zero to make the smallest matrix, 2\xC3\x97" "2.", u1);
        else
            fact("padded", UI_COL_DIM, "%u %s: padded with %u zero%s to fill the %u\xC3\x97%u matrix.", P->row.m, P->row.m == 1 ? u1 : un,
                 k, k == 1 ? "" : "s", P->row.n, P->row.n);
    }
    if (P->n_skipped) {
        char names[64] = "";
        size_t used = 0;
        uint32_t i;
        for (i = 0; i < 3 && i < P->n_skipped; i++) {
            char u8[8];
            uint32_t cp = P->skipped_cp[i];
            int l;
            if (cp < 0x80) { u8[0] = (char)cp; l = 1; }
            else if (cp < 0x800) { u8[0] = (char)(0xC0 | (cp >> 6)); u8[1] = (char)(0x80 | (cp & 0x3F)); l = 2; }
            else if (cp < 0x10000) { u8[0] = (char)(0xE0 | (cp >> 12)); u8[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); u8[2] = (char)(0x80 | (cp & 0x3F)); l = 3; }
            else { u8[0] = (char)(0xF0 | (cp >> 18)); u8[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); u8[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); u8[3] = (char)(0x80 | (cp & 0x3F)); l = 4; }
            u8[l] = '\0';
            used += (size_t)snprintf(names + used, sizeof names - used, "%s%s", i ? " " : "", u8);
            if (used >= sizeof names) break;
        }
        {
            char tag[48];
            snprintf(tag, sizeof tag, "%u skipped", P->n_skipped);
            fact(tag, UI_COL_WARN, "%u character%s %s not ASCII and %s skipped: %s%s. UTF-8 or UTF-16 keeps them.", P->n_skipped,
                 P->n_skipped == 1 ? "" : "s", P->n_skipped == 1 ? "is" : "are", P->n_skipped == 1 ? "was" : "were", names,
                 P->n_skipped > 3 ? " \xE2\x80\xA6" : "");
        }
    }
    if (universe_level && P->map != MAP_DIRECT)
        fact("research mapping", UI_COL_WARN, "Mapping %s (Settings > Advanced): the field elements are built from these symbols, so P_0 "
             "differs per galaxy; open a galaxy to see its P_0.", map_name(P->map));
}

/* M24: literal numbers all below p are constants of GF(p) inside GF(p^k): every solar system runs one chain (SPEC 2.6) */
static void constants_fact(const app *A, const galaxy *g, const app_row_info *P)
{
    char cnt[64];
    if (P->map != MAP_DIRECT || g->k < 2 || P->row.max_sym >= (uint64_t)g->p) return;
    pn_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);
    {
        char tag[64];
        snprintf(tag, sizeof tag, "constants of GF(%u)", g->p);
        fact(tag, UI_COL_TEXT, "In %s these numbers are constants of GF(%u): all %s solar systems run the same chain (one chain is "
             "computed).", g->name, g->p, cnt);
    }
    (void)A;
}

/* M25: the galaxy's summaries for the applied row; *compute = a Compute button is due (about *secs) */
static void galaxy_summary_fact(app *A, const galaxy *g, uint32_t gi, bool *compute, double *secs)
{
    char a[32], b[32], r[96], c[32];
    *compute = false;
    *secs = -1.0;
    pn_u64(g->solars ? g->n_solar : g->n_released, a, sizeof a);
    switch (g->state) {
    case GS_COMPLETE: case GS_PARTIAL:
        if (!g->summaries_done) break;
        pn_rings_text(g, r, sizeof r);
        pn_u64(g->n_blocked, b, sizeof b);
        if (g->n_loops && g->n_fixed == g->n_loops && !g->n_blocked && !g->n_capped)
            fact("summary", UI_COL_RING, "%s solar system%s: %s.", a, (g->solars ? g->n_solar : g->n_released) == 1 ? "" : "s", r);
        else {
            char cp[48] = "";
            if (g->n_capped) { pn_u64(g->n_capped, c, sizeof c); snprintf(cp, sizeof cp, ", %s capped", c); }
            fact("summary", UI_COL_TEXT, "%s solar system%s: %s, %s blocked%s%s.", a, (g->solars ? g->n_solar : g->n_released) == 1 ? "" : "s",
                 r, b, cp, g->state == GS_PARTIAL ? " (partial)" : "");
        }
        return;
    case GS_LISTING:
        fact("listing", UI_COL_ACCENT, "Listing the solar systems\xE2\x80\xA6");
        return;
    case GS_LISTED: case GS_COMPUTING:
        pn_u64(g->summaries_done, b, sizeof b);
        fact("computing", UI_COL_ACCENT, "Computing %s of %s solar systems\xE2\x80\xA6", b, a);
        return;
    case GS_ERROR:
        fact("error", UI_COL_BAD, "Error: %s", g->error[0] ? g->error : "the listing failed");
        return;
    default:
        break;
    }
    /* not computed for this row: the estimate a recompute would take (never measures), cached */
    {
        const uint32_t bench = universe_bench_generation();
        if (!SP.ce_valid || SP.ce_gi != gi || SP.ce_rowver != A->U.row_version || SP.ce_bench != bench || SP.ce_lver != g->list_version ||
            SP.ce_gen != A->U.explode_gen) {
            galaxy_estimate E;
            universe_estimate_row(&A->U, gi, A->U.row.n, A->U.row.max_sym, &E);
            SP.ce_s = E.est_seconds;
            SP.ce_valid = true;
            SP.ce_gi = gi;
            SP.ce_rowver = A->U.row_version;
            SP.ce_bench = bench;
            SP.ce_lver = g->list_version;
            SP.ce_gen = A->U.explode_gen;
        }
        {
            char t[48];
            pn_duration(SP.ce_s, t, sizeof t);
            fact("not computed", UI_COL_WARN, "Not computed for this row (about %s).", t);
        }
        *compute = true;
        *secs = SP.ce_s;
    }
}

/* M34: the computed outcome of the open solar system's chain */
static void outcome_fact(const solar *s)
{
    const chain_t *C = &s->chain;
    char a[32];
    switch (C->status) {
    case CH_LOOP:
        pn_u64(C->loop_len, a, sizeof a);
        if (C->loop_len == 1) fact("fixed point", UI_COL_RING, "Fixed point: P_1 = P_0 (a ring of 1 planet).");
        else fact("ring", UI_COL_RING, "Ring of %s planets: P_%u = P_0.", a, C->loop_len);
        break;
    case CH_BLOCKED:
        pn_u64(C->rounds, a, sizeof a);
        fact("blocked", UI_COL_BLOCKED, "Blocked after %s round%s: P_%u has no inverse.", a, C->rounds == 1 ? "" : "s", C->rounds);
        break;
    case CH_BLOCKED_ZERO:
        /* the strict rule: P_rounds is invertible, but its inverse contains a 0 entry (chain.h) */
        pn_u64(C->rounds, a, sizeof a);
        fact("blocked (strict)", UI_COL_BLOCKED, "Blocked (strict rule) after %s round%s: the inverse of P_%u contains a 0 entry.", a,
             C->rounds == 1 ? "" : "s", C->rounds);
        break;
    case CH_CAPPED:
        pn_u64(C->count - C->start_index, a, sizeof a);
        fact("capped", UI_COL_CAPPED, "Capped: no ring or block within %s planets.", a);
        break;
    default:
        break;
    }
}

/* ================================================================================================= grid === */
typedef struct {
    bool  letters;                     /* letter mode */
    float cell;                        /* column width (px) */
    float gap;                         /* gap between columns (px) */
    float row_h;                       /* row pitch (px) */
    int   rows_shown;                  /* rows drawn (the elided grid: rows 0 .. r-3, (vertical dots), n-1 = r rows incl. the (vertical dots) line) */
    bool  elided;
} grid_spec;

/* the widest cell (value mode) */
static float cells_maxw(ui_ctx *ui, const seed_cells *C)
{
    float m = 0.0f;
    uint32_t j;
    for (j = 0; j < C->n; j++) m = maxf_(m, pn_tw(ui, UI_FONT_MONO, C->cell[j]));
    return m;
}

/* value mode (gap 2 or 1 character) when it fits max_w, else letter mode (B4.3 width rule) */
static void grid_choose(ui_ctx *ui, const seed_cells *C, float max_w, bool force_letters, grid_spec *G)
{
    const float cw = maxf_(1.0f, pn_tw(ui, UI_FONT_MONO, "0")), mw = cells_maxw(ui, C), br = roundf(12.0f * g_s);
    const float n = (float)C->n;
    G->letters = false;
    G->cell = mw;
    G->gap = 2.0f * cw;
    if (!force_letters && br + n * mw + (n - 1.0f) * 2.0f * cw + roundf(20.0f * g_s) <= max_w) return;
    G->gap = cw;
    if (!force_letters && br + n * mw + (n - 1.0f) * cw + roundf(20.0f * g_s) <= max_w) return;
    G->letters = true;
    G->cell = cw;
    G->gap = br + n * cw + (n - 1.0f) * 2.0f * cw <= max_w ? 2.0f * cw : cw;
}

static float grid_width(const seed_cells *C, const grid_spec *G)
{
    return roundf(12.0f * g_s) + (float)C->n * G->cell + (float)(C->n ? C->n - 1u : 0u) * G->gap;
}

static float grid_height(const grid_spec *G) { return (float)G->rows_shown * G->row_h + roundf(6.0f * g_s); }

/* the circulant between brackets at (x, y); mark_row: "< row" after row 0 when it fits in avail_w. Returns true when the
   (vertical dots) line was clicked. */
static bool grid_draw(ui_ctx *ui, const seed_cells *C, const grid_spec *G, float x, float y, float avail_w, bool mark_row,
                      bool clicked, float my)
{
    const uint32_t n = C->n;
    const float gw = grid_width(C, G), gh = grid_height(G), tick = roundf(6.0f * g_s), lh = ui_font_height(ui, UI_FONT_MONO);
    const float t = maxf_(1.0f, roundf(g_s));
    const float x0 = x + roundf(6.0f * g_s);
    bool hit = false;
    uint32_t k;
    /* brackets: 1 px white strokes the grid's height, with 6 px ticks at the top and the bottom */
    ui_draw_rect(ui, x, y, t, gh, UI_COL_LINE);
    ui_draw_rect(ui, x, y, tick, t, UI_COL_LINE);
    ui_draw_rect(ui, x, y + gh - t, tick, t, UI_COL_LINE);
    ui_draw_rect(ui, x + gw - t, y, t, gh, UI_COL_LINE);
    ui_draw_rect(ui, x + gw - tick, y, tick, t, UI_COL_LINE);
    ui_draw_rect(ui, x + gw - tick, y + gh - t, tick, t, UI_COL_LINE);
    for (k = 0; k < (uint32_t)G->rows_shown; k++) {
        const float ry = y + roundf(3.0f * g_s) + (float)k * G->row_h + roundf((G->row_h - lh) * 0.5f);
        uint32_t i = k, j;
        if (G->elided) {
            /* rows 0 .. r-3, the (vertical dots) line, row n-1 */
            if (k == (uint32_t)G->rows_shown - 2u) {
                const char *dots = "\xE2\x8B\xAE";
                ui_draw_text(ui, UI_FONT_MONO, x0 + roundf(gw * 0.5f) - roundf(6.0f * g_s), ry, UI_COL_DIM, dots);
                if (clicked && my >= ry && my < ry + G->row_h) hit = true;
                continue;
            }
            if (k == (uint32_t)G->rows_shown - 1u) i = n - 1u;
        }
        for (j = 0; j < n; j++) {
            const uint32_t e = (j + n - i) % n;                    /* C[i][j] = row[(j - i) mod n] (SPEC 2.4) */
            const float cx = x0 + (float)j * (G->cell + G->gap);
            char lt[4];
            const char *txt;
            if (G->letters) {
                if (C->letter[e] < 0) txt = "0";
                else { lt[0] = LETTERS[C->letter[e]]; lt[1] = '\0'; txt = lt; }
            } else {
                txt = C->cell[e];
            }
            {
                const float tw = pn_tw(ui, UI_FONT_MONO, txt);
                ui_draw_text(ui, UI_FONT_MONO, cx + G->cell - tw, ry, C->zero[e] ? UI_COL_DIM : UI_COL_TEXT, txt);   /* right-aligned */
            }
        }
        if (i == 0 && mark_row) {
            const char *mk = "\xE2\x97\x80 row";
            if (x + gw + roundf(10.0f * g_s) + pn_tw(ui, UI_FONT_SMALL, mk) <= x + avail_w)
                ui_draw_text(ui, UI_FONT_SMALL, x + gw + roundf(10.0f * g_s), ry + roundf((lh - ui_font_height(ui, UI_FONT_SMALL)) * 0.5f),
                             UI_COL_DIM, mk);
        }
    }
    return hit;
}

/* =========================================================================================== free view === */
void pn_free_view(const app *A, const pn_layout *L, float *x0, float *x1)
{
    *x0 = (A->show_left_panel ? L->left_x + L->left_w : 0.0f) + L->m;
    *x1 = (pn_inspector_shown(A) ? L->insp_x : L->W) - L->m;
}

/* ============================================================================================== preview === */
float pn_seed_preview(app *A, float x, float y, float w, int max_rows, bool draw)
{
    ui_ctx *ui = A->ui;
    const app_row_info *P = app_row_preview(A);
    seed_cells *C = &SP.cells;
    grid_spec G;
    float h;
    if (!ui || P->rc != GFX_OK) return 0.0f;
    g_s = A->dpi > 0.25f ? A->dpi : 1.0f;
    {
        const uint64_t key = mix(mix(P->key, 0x7072657669657721ull), (uint64_t)A->set.numfmt);
        if (!C->valid || C->key != key) {
            cells_from_ints(C, P->v, P->row.n, A->set.numfmt);
            C->key = key;
            C->valid = true;
        }
    }
    memset(&G, 0, sizeof G);
    grid_choose(ui, C, w, false, &G);
    G.row_h = ui_font_height(ui, UI_FONT_MONO) + roundf(2.0f * g_s);
    if (max_rows < 3) max_rows = 3;
    G.rows_shown = (int)C->n;
    if ((int)C->n > max_rows) { G.rows_shown = max_rows; G.elided = true; }
    if (draw) grid_draw(ui, C, &G, x, y, w, true, false, 0.0f);
    h = grid_height(&G);
    if (G.letters && C->legend[0]) {
        const int lines = pn_wrap(ui, UI_FONT_SMALL, C->legend, w, draw, x, y + h + roundf(4.0f * g_s), UI_COL_DIM);
        h += roundf(4.0f * g_s) + (float)lines * ui_font_height(ui, UI_FONT_SMALL);
    }
    return h;
}

/* ================================================================================================ panel === */
/* the level slot of A->seed_notes: 0 universe, 1 galaxy, 2 solar system or planet */
static int notes_slot(const app *A) { return A->level == VIEW_SOLAR ? 2 : A->level == VIEW_GALAXY ? 1 : 0; }

/* the heights of the panel's rows (0 = the row is not there); every row after the first adds the layout's row gap */
typedef struct { float head, status, caption, rowline, legend, grid, notes, facts, empty, compute; } seed_heights;

static float seed_total(const seed_heights *h, bool open, float pad, float sy)
{
    float t = 2.0f * pad + h->head;
    if (h->status > 0.0f) t += sy + h->status;
    if (!open) return t;
    t += sy + h->caption;
    if (h->rowline > 0.0f) t += sy + h->rowline;
    if (h->legend > 0.0f) t += sy + h->legend;
    if (h->grid > 0.0f) t += sy + h->grid;
    if (h->notes > 0.0f) t += sy + h->notes;
    if (h->facts > 0.0f) t += sy + h->facts;
    if (h->empty > 0.0f) t += sy + h->empty;
    if (h->compute > 0.0f) t += sy + h->compute;
    return t;
}

/* wrapped height of the facts list (bullet indent 2 characters); lines_cap > 0: whole facts within that many lines
   (*shown = how many facts) */
static float facts_measure(ui_ctx *ui, float w, int lines_cap, int *shown, int *lines_out)
{
    const float ind = roundf(2.0f * pn_tw(ui, UI_FONT_SMALL, "0")) + roundf(4.0f * g_s), lh = ui_font_height(ui, UI_FONT_SMALL);
    int i, total = 0, n = 0;
    for (i = 0; i < NFACT; i++) {
        const int l = pn_wrap(ui, UI_FONT_SMALL, FACT[i].text, w - ind, false, 0, 0, 0);
        if (lines_cap > 0 && n > 0 && total + l > lines_cap) break;
        total += l;
        n++;
        if (lines_cap > 0 && total >= lines_cap) break;
    }
    if (lines_cap > 0 && total > lines_cap) total = lines_cap;   /* one long first fact: cut to the cap */
    if (shown) *shown = n;
    if (lines_out) *lines_out = total;
    return (float)total * lh;
}

static void facts_draw(ui_ctx *ui, float x, float y, float w, int nshow, int lines_cap)
{
    const float ind = roundf(2.0f * pn_tw(ui, UI_FONT_SMALL, "0")) + roundf(4.0f * g_s), lh = ui_font_height(ui, UI_FONT_SMALL);
    const float d = roundf(5.0f * g_s);
    int i, used = 0;
    for (i = 0; i < nshow && i < NFACT; i++) {
        int l = pn_wrap(ui, UI_FONT_SMALL, FACT[i].text, w - ind, false, 0, 0, 0);
        if (lines_cap > 0 && used + l > lines_cap) l = lines_cap - used;
        if (l <= 0) break;
        ui_draw_rect(ui, x + roundf(1.0f * g_s), y + roundf((lh - d) * 0.5f), d, d, FACT[i].col == UI_COL_TEXT ? UI_COL_DIM : FACT[i].col);
        if (lines_cap > 0 && l < pn_wrap(ui, UI_FONT_SMALL, FACT[i].text, w - ind, false, 0, 0, 0)) {
            /* cut to the cap: draw clipped by drawing only the lines that fit (the rest goes behind "more notes") */
            char buf[420];
            size_t k = strlen(FACT[i].text);
            snprintf(buf, sizeof buf, "%s", FACT[i].text);
            while (k > 0 && pn_wrap(ui, UI_FONT_SMALL, buf, w - ind, false, 0, 0, 0) > l) {
                while (k > 0 && buf[k - 1] != ' ') k--;
                if (k == 0) break;
                buf[--k] = '\0';
                if (k + 4 < sizeof buf) memcpy(buf + k, " \xE2\x80\xA6", 5);
            }
            pn_wrap(ui, UI_FONT_SMALL, buf, w - ind, true, x + ind, y, FACT[i].col);
        } else {
            pn_wrap(ui, UI_FONT_SMALL, FACT[i].text, w - ind, true, x + ind, y, FACT[i].col);
        }
        y += (float)l * lh;
        used += l;
    }
}


void pn_seed_panel(app *A, const pn_layout *L, float out[4])
{
    ui_ctx *ui = A->ui;
    universe *U = &A->U;
    const app_row_info *P, *Pb;
    seed_cells *C = &SP.cells;
    const int slot = notes_slot(A);
    const bool solar_level = A->level == VIEW_SOLAR;
    const galaxy *g = (A->level >= VIEW_GALAXY && A->gi < U->ng) ? &U->g[A->gi] : NULL;
    const solar *so = (solar_level && g && g->solars && A->si < g->n_solar) ? &g->solars[A->si] : NULL;
    bool draft, invalid, bdraft, empty, open, narrow, scroll = false, compute_btn = false, research_universe = false, show_grid = true;
    bool computing_caption = false;
    double compute_s = -1.0;
    float fx0, fx1, x, y, w, inner, H_max, sy, lh_ui, lh_s, lh_l, total;
    grid_spec G;
    seed_heights H;
    char caption[200], info[96], rowline[700], rowdim[260], status_text[420];
    char empty_text[400], empty_warn[300];
    int empty_lines = 0, empty_warn_lines = 0;
    enc_fit_help help;
    int facts_mode = 0;                /* 0 every fact, 1 cut to 2 lines + "k more notes", 2 folded to the notes line */
    int facts_shown = 0, facts_lines = 0;
    if (out) out[0] = out[1] = out[2] = out[3] = 0.0f;
    SEEDR.valid = false;
    empty_text[0] = empty_warn[0] = '\0';
    memset(&help, 0, sizeof help);
    if (!ui || A->mode != APP_EXPLORE || !A->have_universe || !U->g) return;
    g_s = L->s;
    P = app_row_preview(A);                                    /* the draft: the header, its status line */
    draft = app_row_pending(A);
    /* a draft that cannot be applied has no matrix: the body keeps showing the applied row (its grid and facts), and
       only the status line speaks of the draft (M28-M30) - never a zero grid with "every galaxy holds it" */
    invalid = draft && P->cls == ROWD_INVALID;
    Pb = invalid ? applied_row_info(A) : P;                    /* the row the body describes */
    bdraft = draft && !invalid;                                /* the body shows the draft */
    empty = U->n_visible == 0 && !bdraft;
    {
        /* the place of the revealed layout: during the explosion reveal the side panels slide in from outside the
           window, and a panel placed beside the sliding galaxy list sat at the window's left edge, cut off, for the
           first second (the panel slides down from above with the top bar instead, see the geometry below) */
        pn_layout LR;
        pn_layout_revealed(A, &LR);
        pn_free_view(A, &LR, &fx0, &fx1);
    }
    sy = roundf(6.0f * g_s);
    lh_ui = ui_font_height(ui, UI_FONT_UI);
    lh_s = ui_font_height(ui, UI_FONT_SMALL);
    lh_l = ui_font_height(ui, UI_FONT_LABEL);
    memset(&H, 0, sizeof H);
    memset(&G, 0, sizeof G);

    /* ---- which matrix: the draft (integers), the open solar system's computed P_0 (field elements), the galaxy's own
       P_0 of a research mapping (field elements, F15), or the row's integers (the same in every galaxy that holds it) ---- */
    {
        const int fmt = pn_numfmt;
        uint64_t key;
        if (bdraft) {
            key = mix(mix(P->key, 1u), (uint64_t)fmt);
            if (!C->valid || C->key != key) { cells_from_ints(C, P->v, P->row.n, fmt); C->key = key; C->valid = true; }
        } else if (so && so->state == SS_READY && so->field_ready && so->chain.count && so->chain.rows) {
            key = mix(mix(mix((uint64_t)(uintptr_t)so, so->vis_version), ((uint64_t)so->chain.count << 32) | so->chain.start_index),
                      mix(((uint64_t)fmt << 40) ^ U->row_version ^ 2u, U->explode_gen));
            if (!C->valid || C->key != key) {
                cells_from_elems(C, &so->F, chain_row(&so->chain, so->chain.start_index), so->chain.n, fmt);
                C->key = key;
                C->valid = true;
            }
        } else if (U->set.map != MAP_DIRECT && g && !g->hidden) {
            if (galaxy_start(A, A->gi)) {
                key = mix(mix((uint64_t)A->gi, U->row_version), mix(((uint64_t)fmt << 8) ^ ((uint64_t)U->set.map << 16) ^ 3u, U->explode_gen));
                if (!C->valid || C->key != key) {
                    cells_from_elems(C, &SP.gs_F, SP.gs_row, U->row.n, fmt);
                    C->key = key;
                    C->valid = true;
                }
            } else show_grid = false;
        } else if (U->set.map != MAP_DIRECT) {
            research_universe = true;                          /* M27: P_0 differs per galaxy */
            show_grid = false;
        } else {
            key = mix(mix(Pb->key, 4u), (uint64_t)fmt);
            if (!C->valid || C->key != key) { cells_from_ints(C, Pb->v, Pb->row.n, fmt); C->key = key; C->valid = true; }
            if (so && so->state == SS_COMPUTING) computing_caption = true;
        }
    }

    /* ---- caption (which matrix this is) and the info at its right ---- */
    {
        char et[64];
        if (Pb->requested == ENC_AUTO) snprintf(et, sizeof et, "auto: %s", enc_label(Pb->kind));
        else snprintf(et, sizeof et, "%s", enc_label(Pb->kind));
        snprintf(info, sizeof info, "%s \xC2\xB7 %u\xC3\x97%u", et, Pb->row.n, Pb->row.n);
        if (bdraft) snprintf(caption, sizeof caption, "seed P_0 \xC2\xB7 draft (not applied)");
        else if (so) {
            char nm[96];
            pn_solar_name(g, so, nm, sizeof nm);
            snprintf(caption, sizeof caption, "seed P_0 in %s \xC2\xB7 %s%s", g->name, nm, computing_caption ? " \xC2\xB7 computing\xE2\x80\xA6" : "");
        } else if (g) snprintf(caption, sizeof caption, "seed P_0 in %s", g->name);
        else if (invalid) snprintf(caption, sizeof caption, "seed P_0 \xC2\xB7 your row (the draft cannot be applied)");
        else snprintf(caption, sizeof caption, "seed P_0 \xC2\xB7 your row");
        if (!bdraft && U->set.map != MAP_DIRECT) {
            const size_t l = strlen(caption);
            snprintf(caption + l, sizeof caption - l, " \xC2\xB7 %s (research)", map_name(U->set.map));
        }
    }

    /* ---- the facts of this level, in priority order (catalogue B12): structure or outcome, fit, shape, field, planet,
       size. A draft that can be applied is described as such (its structure, fit and shape); one that cannot leaves the
       applied row's facts (Pb) ---- */
    NFACT = 0;
    if (bdraft || A->level == VIEW_UNIVERSE) {
        structure_fact(A, Pb);
        if (!empty) fit_fact(A, Pb, false);
        shape_facts(A, Pb, true);
    } else if (A->level == VIEW_GALAXY && g) {
        if (U->set.map == MAP_DIRECT) structure_fact(A, Pb);
        if (!empty) fit_fact(A, Pb, false);
        shape_facts(A, Pb, false);
        constants_fact(A, g, Pb);
        if (U->set.map != MAP_DIRECT)
            fact("same P_0 in every solar system", UI_COL_TEXT, "With %s, P_0 is the same in every solar system of %s: the IRR changes the "
                 "arithmetic, not the numbers of P_0.", map_name(U->set.map), g->name);
        galaxy_summary_fact(A, g, A->gi, &compute_btn, &compute_s);
    } else if (g) {
        if (so && so->state == SS_READY && so->chain.count) outcome_fact(so);
        else if (U->set.map == MAP_DIRECT) structure_fact(A, Pb);
        fit_fact(A, Pb, true);                                 /* in a solar system: only when galaxies are hidden */
        shape_facts(A, Pb, false);
        constants_fact(A, g, Pb);
        if (U->set.map != MAP_DIRECT)
            fact("same P_0 in every solar system", UI_COL_TEXT, "With %s, P_0 is the same in every solar system of %s: the IRR changes the "
                 "arithmetic, not the numbers of P_0.", map_name(U->set.map), g->name);
        if (C->valid && C->elements && C->det_zero) fact("det 0", UI_COL_BAD, "det P_0 = 0: no inverse, the chain stops here.");
        if (so && A->sel_kind == PICK_PLANET && A->sel_gi == A->gi && A->sel_si == A->si && so->state == SS_READY)
            fact("planet", UI_COL_TEXT, "This is the seed P_0. You are at planet %lld: its matrix is in the Planet tab.",
                 pn_round(so, A->sel_planet));
    }
    if (Pb->row.n >= 12u) {
        char tag[32];
        snprintf(tag, sizeof tag, "%u\xC3\x97%u", Pb->row.n, Pb->row.n);
        fact(tag, UI_COL_DIM, "%u\xC3\x97%u: every round inverts a %u\xC3\x97%u matrix; large galaxies take long and ask first.", Pb->row.n,
             Pb->row.n, Pb->row.n, Pb->row.n);
    }

    /* ---- geometry: the width (a wide grid widens the panel, never beyond the free view) ---- */
    x = fx0;
    y = L->top;                                                 /* the revealed place: the height rules use it */
    {
        float body_w = 0.0f;
        if (show_grid && C->valid) {
            grid_spec V;
            memset(&V, 0, sizeof V);
            grid_choose(ui, C, 1e9f, false, &V);                /* the value grid with a 2-character gap */
            body_w = grid_width(C, &V) + roundf(70.0f * g_s) + 2.0f * L->pad;   /* + "< row" */
        }
        w = minf_(fx1 - fx0, maxf_(roundf(SEED_PREF_W * g_s), body_w));
        if (w < roundf(200.0f * g_s)) return;                   /* no room (a very narrow window) */
    }
    inner = w - 2.0f * L->pad;
    narrow = w < roundf(SEED_NARROW_W * g_s);
    if (show_grid && C->valid) grid_choose(ui, C, inner, SP.force_letters, &G);
    H_max = L->bottom - y - roundf(SEED_BOTTOM_RESERVE * g_s);
    if (solar_level) H_max = minf_(H_max, SEED_SOLAR_SHARE * (L->bottom - L->top));
    open = A->seed_open || empty;

    /* ---- the heights of the rows ---- */
    H.head = narrow ? 2.0f * L->row_h + sy : L->row_h;
    status_text[0] = '\0';
    if (draft && P->cls != ROWD_NONE) {
        snprintf(status_text, sizeof status_text, "%s", P->cls == ROWD_PENDING ? (A->row_edit_time > 0.0 ? "Draft: applies by itself in 0.7 s."
                                                                                                    : "Draft (not applied).")
                                                                              : P->why);
        if (ui_text_focused(ui)) {
            const size_t l = strlen(status_text);
            snprintf(status_text + l, sizeof status_text - l, " \xC2\xB7 Enter applies \xC2\xB7 Esc reverts");
        }
        H.status = maxf_(L->row_h, (float)pn_wrap(ui, UI_FONT_SMALL, status_text, inner - roundf(160.0f * g_s), false, 0, 0, 0) * lh_s);
    } else if (P->row.capped || P->n_skipped) {
        H.status = lh_s + roundf(4.0f * g_s);                  /* the chips */
    }
    H.caption = lh_l + roundf(4.0f * g_s);
    rowline[0] = rowdim[0] = '\0';
    if (show_grid && C->valid && !solar_level && !G.letters && C->elements) {
        /* a research mapping at the galaxy level (design B4.3 item 2): the grid shows the galaxy's P_0 (field elements),
           the row line YOUR row - the numbers typed or encoded - and a dim line what the mapping builds of it here
           ("-> spread in GF(97^2): 1, 97"), so the two are never mixed up (the user's image 4) */
        size_t used = (size_t)snprintf(rowline, sizeof rowline, "row  ");
        const bool hex = pn_numfmt == GFX_NUMFMT_HEX;
        uint64_t mx = 0;
        uint32_t j;
        for (j = 0; j < U->sym.m && U->sym.v; j++) if (U->sym.v[j] > mx) mx = U->sym.v[j];
        for (j = 0; j < U->sym.m && U->sym.v && j < 32u && used < sizeof rowline; j++) {
            const unsigned long long v = (unsigned long long)U->sym.v[j];
            if (hex && mx < 256u) used += (size_t)snprintf(rowline + used, sizeof rowline - used, "%s%02llX", j ? ", " : "", v);
            else if (hex) used += (size_t)snprintf(rowline + used, sizeof rowline - used, "%s%llX", j ? ", " : "", v);
            else used += (size_t)snprintf(rowline + used, sizeof rowline - used, "%s%llu", j ? ", " : "", v);
        }
        if (U->sym.m > 32u && used + 5 < sizeof rowline) used += (size_t)snprintf(rowline + used, sizeof rowline - used, " \xE2\x80\xA6");
        if (U->sym.kind != ENC_NUMBERS && used < sizeof rowline) {
            const char *src = U->input ? U->input : "";
            snprintf(rowline + used, sizeof rowline - used, "  \"%.60s%s\" as %s", src, strlen(src) > 60 ? "\xE2\x80\xA6" : "",
                     enc_label(U->sym.kind));
        }
        {
            size_t u = (size_t)snprintf(rowdim, sizeof rowdim, "\xE2\x86\x92 %s in %s: ", map_name(U->set.map), g ? g->name : "this galaxy");
            for (j = 0; j < C->n && u < sizeof rowdim; j++)
                u += (size_t)snprintf(rowdim + u, sizeof rowdim - u, "%s%s", j ? ", " : "", C->cell[j]);
        }
        H.rowline = (float)pn_wrap(ui, UI_FONT_UI, rowline, inner, false, 0, 0, 0) * lh_ui;
        H.rowline += (float)pn_wrap(ui, UI_FONT_SMALL, rowdim, inner, false, 0, 0, 0) * lh_s;
    } else if (show_grid && C->valid && !solar_level && !G.letters) {
        /* the row line (universe and galaxy levels): the values (+ the text's source), the dim tail on its own line */
        size_t used = (size_t)snprintf(rowline, sizeof rowline, "row  ");
        uint32_t j, m = Pb->row.m < Pb->row.n ? Pb->row.m : Pb->row.n;
        for (j = 0; j < m && used < sizeof rowline; j++)
            used += (size_t)snprintf(rowline + used, sizeof rowline - used, "%s%s", j ? ", " : "", C->cell[j]);
        if (Pb->kind != ENC_NUMBERS && used < sizeof rowline) {
            const char *src = bdraft ? A->input : (U->input ? U->input : "");
            snprintf(rowline + used, sizeof rowline - used, "  \"%.60s%s\" as %s", src, strlen(src) > 60 ? "\xE2\x80\xA6" : "",
                     enc_label(Pb->kind));
        }
        if (Pb->row.padded && Pb->row.m < Pb->row.n) {
            const uint32_t k = Pb->row.n - Pb->row.m;
            snprintf(rowdim, sizeof rowdim, "+ %u zero%s (padding)", k, k == 1 ? "" : "s");
        }
        if (Pb->row.capped) {
            size_t u = strlen(rowdim);
            uint32_t i;
            u += (size_t)snprintf(rowdim + u, sizeof rowdim - u, "%s+%u ignored: ", u ? "  " : "", Pb->row.m_in - Pb->row.m);
            for (i = 0; i < Pb->n_tail && u < sizeof rowdim; i++)
                u += (size_t)snprintf(rowdim + u, sizeof rowdim - u, "%s%llu", i ? ", " : "", (unsigned long long)Pb->tail[i]);
            if (Pb->row.m_in - Pb->row.m > Pb->n_tail && u + 5 < sizeof rowdim) snprintf(rowdim + u, sizeof rowdim - u, " \xE2\x80\xA6");
        }
        H.rowline = (float)pn_wrap(ui, UI_FONT_UI, rowline, inner, false, 0, 0, 0) * lh_ui;
        if (rowdim[0]) H.rowline += (float)pn_wrap(ui, UI_FONT_SMALL, rowdim, inner, false, 0, 0, 0) * lh_s;
    } else if (research_universe) {
        size_t used = (size_t)snprintf(rowline, sizeof rowline, "row  ");
        uint32_t j;
        for (j = 0; j < Pb->row.m && j < 16u && used < sizeof rowline; j++)
            used += (size_t)snprintf(rowline + used, sizeof rowline - used, "%s%llu", j ? ", " : "", (unsigned long long)Pb->v[j]);
        H.rowline = (float)pn_wrap(ui, UI_FONT_UI, rowline, inner, false, 0, 0, 0) * lh_ui;
    }
    if (show_grid && C->valid && G.letters && C->legend[0])
        H.legend = (float)pn_wrap(ui, UI_FONT_SMALL, C->legend, inner, false, 0, 0, 0) * lh_s;
    if (show_grid && C->valid) {
        G.row_h = ui_font_height(ui, UI_FONT_MONO) + roundf(2.0f * g_s);
        G.rows_shown = (int)C->n;
        G.elided = false;
        if (SP.all_rows) G.rows_shown = (int)C->n;
        H.grid = grid_height(&G);
    }
    if (empty) {
        /* the empty state (never cut): M16, and for an Extend beyond 2^20 what it costs (UX: a row of 10^7 offered a
           rebuild with 1,078,555 galaxies - about 1 s of explosion, and 30-40 ms frames after it - without a word) */
        char qa[32];
        enc_fit_suggest(U->row.max_sym, U->set.max_q, &help);
        pn_u64(U->set.max_q, qa, sizeof qa);
        snprintf(empty_text, sizeof empty_text, "No galaxy in this universe can hold this row: its largest %s %llu needs a field with "
                 "%s > %llu, and this universe has every q up to %s.", Pb->kind == ENC_NUMBERS ? "number" : "value",
                 (unsigned long long)U->row.max_sym, U->set.map == MAP_SPREAD ? "p" : "q", (unsigned long long)U->row.max_sym, qa);
        if (help.raise_max_q > U->set.max_q && help.raise_max_q > (1u << 20)) {
            const uint32_t ngn = prime_powers_pow2(help.raise_max_q);
            if (ngn) {
                char a[32], b[32];
                const double secs = (double)ngn * 1e-6;          /* the explosion builds about a million galaxies a second */
                pn_u64(ngn, a, sizeof a);
                pn_u64(U->ng, b, sizeof b);
                if (secs < 0.95)
                    snprintf(empty_warn, sizeof empty_warn, "Extending builds %s galaxies (now %s): a fraction of a second, and every "
                             "frame draws them all, so the view gets slower. Adding one field is light.", a, b);
                else
                    snprintf(empty_warn, sizeof empty_warn, "Extending builds %s galaxies (now %s): about %.0f s, and every frame draws "
                             "them all, so the view gets slower. Adding one field is light.", a, b, secs);
            }
        }
        empty_lines = pn_wrap(ui, UI_FONT_SMALL, empty_text, inner, false, 0, 0, 0);
        empty_warn_lines = empty_warn[0] ? pn_wrap(ui, UI_FONT_SMALL, empty_warn, inner, false, 0, 0, 0) : 0;
        H.empty = (float)(empty_lines + empty_warn_lines) * lh_s + sy + L->row_h;
    }
    if (compute_btn) H.compute = L->row_h;
    /* the facts: folded by default in a solar system / at a planet (F14); a "v notes" line folds them again there */
    if (NFACT > 0 && !A->seed_notes[slot]) {
        facts_mode = 2;
        H.notes = lh_s;
    } else if (NFACT > 0) {
        facts_mode = 0;
        H.facts = facts_measure(ui, inner, 0, &facts_shown, &facts_lines);
        if (solar_level) H.notes = lh_s;
    }

    /* ---- the height rule (B4.8): fit H_max in this order ---- */
    total = seed_total(&H, open, L->pad, sy);
    if (open && total > H_max && !SP.all_facts && !solar_level && facts_mode == 0 && facts_lines > 2) {
        facts_mode = 1;                                        /* (1) facts cut to 2 lines + "k more notes" */
        H.facts = facts_measure(ui, inner, 2, &facts_shown, &facts_lines);
        H.notes = facts_shown < NFACT ? lh_s : 0.0f;
        total = seed_total(&H, open, L->pad, sy);
    }
    if (open && total > H_max && H.grid > 0.0f) {
        G.row_h = ui_font_height(ui, UI_FONT_MONO);            /* (2) compact grid rows */
        H.grid = grid_height(&G);
        total = seed_total(&H, open, L->pad, sy);
    }
    if (open && total > H_max && !SP.all_facts && !solar_level && facts_mode != 2 && NFACT > 0) {
        facts_mode = 2;                                        /* (3) facts folded to the notes line */
        H.facts = 0.0f;
        H.notes = lh_s;
        total = seed_total(&H, open, L->pad, sy);
    }
    if (open && total > H_max && H.grid > 0.0f && !SP.all_rows && C->n > 3u) {
        /* (4) the elided grid: rows 0 .. r-3, (vertical dots), row n-1, r = the compact rows that fit (at least 3) */
        const float room = H_max - (total - H.grid) - roundf(6.0f * g_s);
        int r = (int)floorf(room / G.row_h);
        if (r < 3) r = 3;
        if (r < (int)C->n) {
            G.rows_shown = r;
            G.elided = true;
            H.grid = grid_height(&G);
            total = seed_total(&H, open, L->pad, sy);
        }
    }
    if (open && total > H_max) scroll = true;                  /* (5) the body scrolls */
    {
        const float h = scroll ? maxf_(H_max, 2.0f * L->pad + H.head) : total;
        const float y_rest = y;     /* the resting place: what the layout consumers get (solar framing, toast area) */
        {
            /* explosion reveal (APP.md 1.2): above the window until the top bar is on screen, then down into place
               behind the bar (panels_hud draws the bar after this panel). Its slide starts at reveal 0.2: it travels
               y + h + m (300-450 px) where the bar travels about 70 px, so on the bar's timing it showed 5 frames early */
            float rs = (pn_reveal(A) - 0.2f) / 0.8f;
            rs = rs < 0.0f ? 0.0f : rs > 1.0f ? 1.0f : rs;
            rs = rs * rs * (3.0f - 2.0f * rs);
            if (rs < 1.0f) y -= (1.0f - rs) * (y + h + L->m);
        }
        if (!ui_panel_begin(ui, "##seed", &x, &y, w, h, NULL, UI_PANEL_NO_TITLE | (scroll ? UI_PANEL_SCROLL : 0u), NULL)) return;
        if (out) { out[0] = x; out[1] = y_rest; out[2] = w; out[3] = h; }
        SEEDR.r[0] = x;
        SEEDR.r[1] = y_rest;
        SEEDR.r[2] = w;
        SEEDR.r[3] = h;
        SEEDR.level = (int)A->level;
        SEEDR.valid = true;
    }

    /* ---- header: [chevron] row> [the row field] [encoding] [matrix size] ---- */
    {
        static const char *enc_items[ENC_COUNT];
        static char enc_auto[48], size0[32], sizes_buf[15][16];
        static const char *size_items[16];
        float wd[5];
        uint32_t ev = 0, flags = UI_INPUT_MONO;
        int i, cur;
        bool combo_changed = false;
        for (i = 0; i < ENC_COUNT; i++) enc_items[i] = enc_label(ENC_UI_ORDER[i]);
        snprintf(enc_auto, sizeof enc_auto, "auto: %s", enc_resolve_auto(A->input) == ENC_NUMBERS ? "numbers" : "UTF-8");
        for (i = 0; i < ENC_COUNT; i++) if (ENC_UI_ORDER[i] == ENC_AUTO) enc_items[i] = enc_auto;
        snprintf(size0, sizeof size0, "%u\xC3\x97%u len", P->row.n, P->row.n);
        size_items[0] = size0;
        for (i = 0; i < 15; i++) {
            snprintf(sizes_buf[i], sizeof sizes_buf[i], "%d\xC3\x97%d", i + 2, i + 2);
            size_items[i + 1] = sizes_buf[i];
        }
        if (draft && P->cls == ROWD_INVALID) flags |= UI_INPUT_BAD;
        else if (draft && P->cls != ROWD_NONE) flags |= UI_INPUT_WARN;
        wd[0] = L->row_h;
        wd[1] = roundf(34.0f * g_s);
        wd[2] = 0.0f;
        wd[3] = roundf(150.0f * g_s);
        wd[4] = roundf(108.0f * g_s);
        ui_layout_row(ui, narrow ? 3 : 5, wd, 0);
        /* open: U+25BC, closed: U+25BA - both in Consolas at the cell width (U+25B6 is not: its wider fallback glyph was
           cut to an ellipsis in the 26 px button) */
        if (ui_button_ex(ui, A->seed_open ? "\xE2\x96\xBC##seedchev" : "\xE2\x96\xBA##seedchev", UI_COL_TEXT, true))
            A->seed_open = !A->seed_open;
        pn_tooltip_last(ui, A->seed_open ? "Hide the seed (the row field stays)" : "Show the seed P_0 of your row");
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "row>");
        ui_input_text_ev(ui, "Type a row\xE2\x80\xA6##row", A->input, sizeof A->input, flags, &ev);
        pn_tooltip_last(ui, "Your row. Click, R or F2 to edit; Enter applies, Esc reverts. Typing never flies the camera.");
        if (ev & UI_EV_CHANGED) app_row_edited(A);
        if (ev & UI_EV_ESCAPE) app_revert_row(A);
        if (ev & UI_EV_ENTER) {
            const app_row_info *Q = app_row_preview(A);
            if (Q->cls == ROWD_PENDING || Q->cls == ROWD_WAITING) {
                char why[200];
                if (!app_apply_row(A, why, sizeof why) && why[0]) snprintf(A->status_line, sizeof A->status_line, "%s", why);
            }
            ui_focus_clear(ui);                                /* flying resumes */
        } else if (ev & UI_EV_BLUR) {
            if (app_row_preview(A)->cls == ROWD_PENDING) (void)app_apply_row_auto(A);   /* a click elsewhere */
        }
        if (narrow) {
            wd[0] = roundf(150.0f * g_s);
            wd[1] = roundf(108.0f * g_s);
            wd[2] = 0.0f;
            ui_layout_row(ui, 3, wd, 0);
        }
        cur = 0;
        for (i = 0; i < ENC_COUNT; i++) if (ENC_UI_ORDER[i] == A->set.enc) cur = i;
        if (ui_combo(ui, "##seedenc", &cur, enc_items, ENC_COUNT) && cur >= 0 && cur < ENC_COUNT) {
            A->set.enc = ENC_UI_ORDER[cur];
            combo_changed = true;
        }
        pn_tooltip_last(ui, "%s", enc_description(A->set.enc));
        cur = A->set.nmode == SIZE_STRING_LENGTH ? 0 : (int)A->set.fixed_n - 1;
        if (cur < 0 || cur > 15) cur = 0;
        if (ui_combo(ui, "##seedsize", &cur, size_items, 16)) {
            if (cur <= 0) A->set.nmode = SIZE_STRING_LENGTH;
            else { A->set.nmode = SIZE_FIXED; A->set.fixed_n = (uint32_t)cur + 1u; }
            combo_changed = true;
        }
        pn_tooltip_last(ui, "len: n follows the number of symbols (2 to 16; the first 16 are used). A fixed size uses the first n "
                            "symbols, zero padded.");
        if (narrow) {
            float sx2, sy2, sw2;
            ui_reserve(ui, 0.0f, &sx2, &sy2, &sw2);
        }
        pn_row1(ui);
        if (combo_changed) {
            /* a harmless draft applies at once; one that waits or cannot be used gives the field the focus (F8) */
            const app_row_info *Q = app_row_preview(A);
            if (Q->cls == ROWD_PENDING) (void)app_apply_row_auto(A);
            else if (Q->cls != ROWD_NONE) app_focus_row(A);
        }
    }
    P = app_row_preview(A);                                    /* an apply above changes it */

    /* ---- status line: the draft's notice + [Apply] [Revert], or the cap / skip chips ---- */
    if (H.status > 0.0f) {
        if (app_row_pending(A) && P->cls != ROWD_NONE) {
            float wd[3], tx, ty, tw;
            wd[0] = 0.0f;
            wd[1] = roundf(68.0f * g_s);
            wd[2] = roundf(76.0f * g_s);
            ui_layout_row(ui, 3, wd, 0);
            ui_reserve(ui, H.status, &tx, &ty, &tw);
            {
                const int lines = pn_wrap(ui, UI_FONT_SMALL, status_text, tw, false, 0, 0, 0);
                pn_wrap(ui, UI_FONT_SMALL, status_text, tw, true, tx, ty + roundf(maxf_(0.0f, H.status - (float)lines * lh_s) * 0.5f),
                        P->cls == ROWD_INVALID ? UI_COL_BAD : UI_COL_WARN);
            }
            if (ui_button_ex(ui, "Apply##seedapply", UI_COL_TEXT, P->cls == ROWD_PENDING || P->cls == ROWD_WAITING)) {
                char why[200];
                if (!app_apply_row(A, why, sizeof why) && why[0]) snprintf(A->status_line, sizeof A->status_line, "%s", why);
            }
            pn_tooltip_last(ui, "Apply the row now (as Enter)");
            if (ui_button_ex(ui, "Revert##seedrevert", UI_COL_DIM, true)) app_revert_row(A);
            pn_tooltip_last(ui, "Back to the row in use (as Esc)");
            pn_row1(ui);
            P = app_row_preview(A);
        } else if (P->row.capped || P->n_skipped) {
            const char *labels[2];
            uint32_t cols[2];
            char l0[48], l1[48];
            int nc = 0;
            if (P->row.capped) { snprintf(l0, sizeof l0, "capped %u of %u", P->row.m, P->row.m_in); labels[nc] = l0; cols[nc++] = UI_COL_WARN; }
            if (P->n_skipped) { snprintf(l1, sizeof l1, "%u skipped", P->n_skipped); labels[nc] = l1; cols[nc++] = UI_COL_WARN; }
            pn_row1(ui);
            pn_chips(ui, labels, cols, nc);
            pn_tooltip_last(ui, "%s", P->row.capped ? "Only the first symbols are used (the largest matrix is 16\xC3\x97" "16); the rest is "
                                                      "ignored, never added in."
                                                    : "Characters that are not ASCII were skipped: UTF-8 or UTF-16 keeps them.");
        } else {
            float tx, ty, tw;
            pn_row1(ui);
            ui_reserve(ui, H.status, &tx, &ty, &tw);           /* the draft was applied or reverted this frame */
        }
    }
    if (!open) {
        pn_row1(ui);
        ui_panel_end(ui);
        return;
    }

    /* ---- caption + the [123] / [abc] chip + "encoding - nxn" ---- */
    {
        float cx, cyy, cww;
        const char *chip = G.letters ? "[abc]" : "[123]";
        const float chip_w = pn_tw(ui, UI_FONT_SMALL, chip), info_w = pn_tw(ui, UI_FONT_SMALL, info);
        pn_row1(ui);
        ui_reserve(ui, H.caption, &cx, &cyy, &cww);
        {
            const bool clk = ui_last_clicked(ui), hov = ui_last_hovered(ui);
            const float rx = cx + cww - info_w, chip_x = rx - roundf(10.0f * g_s) - chip_w;
            const bool on_chip = (float)A->in.mx >= chip_x - 3.0f && (float)A->in.mx < chip_x + chip_w + 3.0f;
            pn_text_fit(ui, UI_FONT_LABEL, cx, cyy, maxf_(40.0f, chip_x - cx - roundf(10.0f * g_s)), bdraft ? UI_COL_WARN : UI_COL_TEXT, caption);
            if (show_grid && C->valid) {
                ui_draw_text(ui, UI_FONT_SMALL, chip_x, cyy + roundf((lh_l - lh_s) * 0.5f), UI_COL_TEXT, chip);
                if (clk && on_chip) SP.force_letters = !SP.force_letters;
                if (hov && on_chip)
                    ui_tooltip(ui, "%s", G.letters ? "Letters: one per distinct value (legend below). Click for the numbers when they fit."
                                                   : "Numbers. Click for letters: one per distinct value, as a pattern.");
            }
            ui_draw_text(ui, UI_FONT_SMALL, rx, cyy + roundf((lh_l - lh_s) * 0.5f), UI_COL_DIM, info);
        }
    }
    /* ---- the row line ---- */
    if (H.rowline > 0.0f) {
        float rx, ry, rw;
        pn_row1(ui);
        ui_reserve(ui, H.rowline, &rx, &ry, &rw);
        {
            const int l1 = pn_wrap(ui, UI_FONT_UI, rowline, rw, true, rx, ry, UI_COL_TEXT);
            if (rowdim[0]) pn_wrap(ui, UI_FONT_SMALL, rowdim, rw, true, rx, ry + (float)l1 * lh_ui, UI_COL_DIM);
        }
    }
    /* ---- the legend of letter mode ---- */
    if (H.legend > 0.0f) {
        float rx, ry, rw;
        pn_row1(ui);
        ui_reserve(ui, H.legend, &rx, &ry, &rw);
        pn_wrap(ui, UI_FONT_SMALL, C->legend, rw, true, rx, ry, UI_COL_DIM);
    }
    /* ---- the grid ---- */
    if (H.grid > 0.0f) {
        float gx, gy, gw;
        bool clk;
        pn_row1(ui);
        ui_reserve(ui, H.grid, &gx, &gy, &gw);
        clk = ui_last_clicked(ui);
        if (grid_draw(ui, C, &G, gx, gy, gw, true, clk, (float)A->in.my)) SP.all_rows = true;
        if (G.elided && ui_last_hovered(ui)) ui_tooltip(ui, "Click \xE2\x8B\xAE to show every row");
    }
    /* ---- the notes line: "notes (k): a, b" with a right triangle (folded) and "notes" with a down triangle
       (unfolded, solar level) above the facts; "k more notes" (cut) below the facts it continues ---- */
    {
        const int notes_pass = facts_mode == 1 ? 1 : 0;
        int pass;
        for (pass = 0; pass < 2; pass++) {
            if (pass == notes_pass && H.notes > 0.0f) {
                float nx, ny, nw;
                char line[420];
                pn_row1(ui);
                ui_reserve(ui, H.notes, &nx, &ny, &nw);
                if (facts_mode == 2) {
                    size_t used = (size_t)snprintf(line, sizeof line, "\xE2\x96\xBA notes (%d):", NFACT);
                    int i;
                    for (i = 0; i < NFACT && used < sizeof line; i++)
                        used += (size_t)snprintf(line + used, sizeof line - used, "%s %s", i ? " \xC2\xB7" : "", FACT[i].tag);
                } else if (facts_mode == 1) {
                    snprintf(line, sizeof line, "\xE2\x96\xBA %d more note%s", NFACT - facts_shown, NFACT - facts_shown == 1 ? "" : "s");
                } else {
                    snprintf(line, sizeof line, "\xE2\x96\xBC notes");
                }
                pn_text_fit(ui, UI_FONT_SMALL, nx, ny, nw, UI_COL_DIM, line);
                if (ui_last_clicked(ui)) {
                    if (facts_mode == 1) SP.all_facts = true;
                    else A->seed_notes[slot] = facts_mode == 2;  /* unfold when folded, fold when unfolded (per level) */
                }
                if (ui_last_hovered(ui))
                    ui_tooltip(ui, "%s", facts_mode == 0 ? "Fold the notes (remembered for this level)"
                                                         : "Show the notes (remembered for this level)");
            }
            /* ---- the facts ---- */
            if (pass == 0 && facts_mode != 2 && H.facts > 0.0f) {
                float fx, fy, fw;
                pn_row1(ui);
                ui_reserve(ui, H.facts, &fx, &fy, &fw);
                facts_draw(ui, fx, fy, fw, facts_mode == 1 ? facts_shown : NFACT, facts_mode == 1 ? 2 : 0);
            }
        }
    }
    /* ---- the empty state (B3.3, M16): no galaxy can hold the row - the ways out (the text and the cost of a heavy
       Extend were measured with the heights above) ---- */
    if (H.empty > 0.0f) {
        char ra[32], b1[96], b2[64], b3[64];
        float ex, ey, ew, bw[4];
        int nb = 0, order[3], i;
        const bool heavy_extend = empty_warn[0] != '\0';
        pn_row1(ui);
        ui_reserve(ui, (float)(empty_lines + empty_warn_lines) * lh_s, &ex, &ey, &ew);
        pn_wrap(ui, UI_FONT_SMALL, empty_text, ew, true, ex, ey, UI_COL_WARN);
        if (heavy_extend) pn_wrap(ui, UI_FONT_SMALL, empty_warn, ew, true, ex, ey + (float)empty_lines * lh_s, UI_COL_WARN);
        b1[0] = b2[0] = b3[0] = '\0';
        if (help.raise_max_q > U->set.max_q) {
            pn_u64(help.raise_max_q, ra, sizeof ra);
            if (heavy_extend) snprintf(b1, sizeof b1, "Extend to q \xE2\x89\xA4 %s (slow)", ra);
            else snprintf(b1, sizeof b1, "Extend the universe to q \xE2\x89\xA4 %s", ra);
        }
        if (help.prime_p) snprintf(b2, sizeof b2, "Add GF(%u)", help.prime_p);
        if (help.pow2_k && help.pow2_k <= GF_MAX_K) snprintf(b3, sizeof b3, "Add GF(2^%u)", help.pow2_k);
        /* a heavy Extend (more than 2^20: hundreds of thousands of galaxies) comes last: adding one field is offered first */
        if (heavy_extend) { order[0] = 1; order[1] = 2; order[2] = 0; }
        else { order[0] = 0; order[1] = 1; order[2] = 2; }
        for (i = 0; i < 3; i++) {
            const char *b = order[i] == 0 ? b1 : order[i] == 1 ? b2 : b3;
            if (b[0]) bw[nb++] = roundf(pn_tw(ui, UI_FONT_UI, b) + 24.0f * g_s);
        }
        bw[nb] = 0.0f;
        ui_layout_row(ui, nb + 1, bw, 0);
        for (i = 0; i < 3; i++) {
            if (order[i] == 0 && b1[0]) {
                if (ui_button_ex(ui, b1, UI_COL_WARN, true)) { A->set.max_q = help.raise_max_q; app_rebuild(A); }
                if (heavy_extend) pn_tooltip_last(ui, "Rebuild the universe with every prime power q up to this (the fields you added are kept). %s",
                                                  empty_warn);
                else pn_tooltip_last(ui, "Rebuild the universe with every prime power q up to this (the fields you added are kept)");
            } else if (order[i] == 1 && b2[0]) {
                if (ui_button_ex(ui, b2, UI_COL_TEXT, true)) app_add_field(A, help.prime_p, 1);
                pn_tooltip_last(ui, "Add the smallest prime field that holds the row");
            } else if (order[i] == 2 && b3[0]) {
                if (ui_button_ex(ui, b3, UI_COL_TEXT, true)) app_add_field(A, 2, help.pow2_k);
                pn_tooltip_last(ui, "Add the smallest field of characteristic 2 that holds the row");
            }
        }
        {
            float sx2, sy2, sw2;
            ui_reserve(ui, 0.0f, &sx2, &sy2, &sw2);
        }
        pn_row1(ui);
    }
    /* ---- the galaxy's [Compute (about 41 s)] (M25) ---- */
    if (H.compute > 0.0f && g) {
        char lbl[96], t[48];
        float bw[2];
        pn_duration(compute_s, t, sizeof t);
        snprintf(lbl, sizeof lbl, "Compute (about %s)##seedcompute", t);
        bw[0] = roundf(pn_tw(ui, UI_FONT_UI, lbl) + 24.0f * g_s);
        bw[1] = 0.0f;
        ui_layout_row(ui, 2, bw, 0);
        if (ui_button_ex(ui, lbl, UI_COL_TEXT, !g->hidden)) app_recompute_galaxy(A, A->gi, AC_RECOMPUTE_ASK);
        pn_tooltip_last(ui, "Recompute every listed solar system for this row (asks first when the estimate is long)");
        {
            float sx2, sy2, sw2;
            ui_reserve(ui, 0.0f, &sx2, &sy2, &sw2);
        }
        pn_row1(ui);
    }
    pn_row1(ui);
    ui_panel_end(ui);
}
