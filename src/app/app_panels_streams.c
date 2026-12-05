/* app_panels_streams.c - inspector tabs Streams, Words and Export (APP.md 1.8, SPEC 4 and 7). Owner: app-panels.
 *
 * Streams: the letter text of ROW / DET / MICRO in the mono font in a virtual scroller - one row per planet for ROW
 *   and MICRO ("#46  ABCD"), DET as a continuous line grouped per 32 planets - with every dictionary hit in gold and
 *   the selected hit (app_set_word_hit) highlighted. Hit letters come from a per-stream bitmap built once per solar.
 * Words: the hit list of each stream (every occurrence: word, language, length, planet range, expected count, *
 *   when notable by SPEC 7.4's look-elsewhere rule) - click flies to the word's planets - and the statistics block
 *   (observed vs expected by length, Poisson p, shuffle mean +- sd and z, IoC vs the stream's own random IoC, chi2
 *   EN/DE, Caesar shifts, null model) with the verdict sentence of insight.c (never a claim of a message).
 * Export: universe_export_solar / universe_export_planets_csv (Save dialog; next to the exe in hidden mode) and the
 *   three streams to the clipboard. */
#include "app_panels_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const PN_STREAM_SHORT[XS_COUNT] = { "ROW", "DET", "MICRO" };
int pn_stream_tab = 0;
static float g_s = 1.0f;

static float minf_(float a, float b) { return a < b ? a : b; }
static float maxf_(float a, float b) { return a > b ? a : b; }

/* ===================================================================================== shared helpers === */
bool pn_planet_letters(const xstream *X, uint32_t planet, uint64_t *a, uint64_t *b)
{
    uint64_t v0, lo, hi;
    if (!X || !X->text || !X->per_planet || planet < X->first_planet || planet - X->first_planet >= X->planets) return false;
    v0 = (uint64_t)(planet - X->first_planet) * X->per_planet;
    if (!X->text_src) {
        *a = v0;
        *b = v0 + X->per_planet;
    } else {
        lo = 0; hi = X->text_len;
        while (lo < hi) { uint64_t mid = lo + (hi - lo) / 2u; if (X->text_src[mid] < v0) lo = mid + 1u; else hi = mid; }
        *a = lo;
        hi = X->text_len;
        while (lo < hi) { uint64_t mid = lo + (hi - lo) / 2u; if (X->text_src[mid] < v0 + X->per_planet) lo = mid + 1u; else hi = mid; }
        *b = lo;
    }
    if (*b > X->text_len) *b = X->text_len;
    return *a < *b;
}

/* first text position of value index v (runes: binary search) */
static uint64_t value_pos(const xstream *X, uint64_t v)
{
    uint64_t lo = 0, hi;
    if (!X->text_src) return v < X->text_len ? v : X->text_len;
    hi = X->text_len;
    while (lo < hi) { uint64_t mid = lo + (hi - lo) / 2u; if (X->text_src[mid] < v) lo = mid + 1u; else hi = mid; }
    return lo;
}

const char *pn_stream_verdict(const solar *s, int k, uint32_t *col, const char **full)
{
    /* the verdict insight: "Micro stream: ..." or, when the stream covers only part of the chain,
       "Micro stream (planets 0..116,507 of 200,000 only: ...): ..." */
    static const char *const SNAME[XS_COUNT] = { "Row stream", "Macro (DET) stream", "Micro stream" };
    size_t i;
    if (full) *full = NULL;
    if (col) *col = UI_COL_DIM;
    if (!s || k < 0 || k >= XS_COUNT) return "no statistics";
    for (i = 0; i < s->ins.n; i++) {
        const insight *x = &s->ins.v[i];
        const size_t L = strlen(SNAME[k]);
        if (x->kind != INSK_STATS || strncmp(x->text, SNAME[k], L) != 0) continue;
        if (x->text[L] != ':' && !(x->text[L] == ' ' && x->text[L + 1] == '(')) continue;
        if (full) *full = x->text;
        if (strstr(x->text, "not judged")) { if (col) *col = UI_COL_DIM; return "not judged: this stream needs the baseline that keeps its structure"; }
        if (strstr(x->text, "somewhat more hits than chance")) { if (col) *col = UI_COL_WARN; return "somewhat more hits than chance"; }
        if (strstr(x->text, "more hits than chance (statistically")) {
            if (col) *col = UI_COL_GOLD;
            return "more hits than chance (statistically significant; still not evidence of a message)";
        }
        if (strstr(x->text, "fewer hits than chance")) { if (col) *col = UI_COL_ACCENT; return "fewer hits than chance"; }
        if (strstr(x->text, "consistent with chance")) { if (col) *col = UI_COL_GOOD; return "consistent with chance"; }
        return "see the statistics";
    }
    return "no verdict (no word statistics for this stream)";
}

/* ==================================================================================== per-solar caches === */
static struct {
    const solar *s; uint32_t ver; size_t nh[XS_COUNT]; uint64_t len[XS_COUNT];
    uint8_t *bits[XS_COUNT]; size_t bcap[XS_COUNT]; uint64_t bitlen[XS_COUNT];   /* bitlen: letters the bitmap covers */
    double W[XS_COUNT][256]; bool wok[XS_COUNT];
    uint32_t *order[XS_COUNT]; size_t ocap[XS_COUNT]; int osort[XS_COUNT];
    size_t cut[XS_COUNT];                  /* runes29: hits that start or end inside one rune's transliteration */
} HC;

/* runes29: does the hit start or end inside the transliteration of one rune (EA, TH, ...)? A runic reader would not
 * read such a word: OEDE from the runes OE D EA uses only the E of EA. (1 = start, 2 = end, 3 = both) */
static int hit_cuts_rune(const xstream *X, const dict_hit *h)
{
    uint64_t a, e, L;
    int r = 0;
    if (!X->text_src || X->lmode != LET_RUNES29 || !X->text_len || !h->len) return 0;
    L = X->text_len;
    a = h->pos % L;
    e = (h->pos + h->len - 1u) % L;
    if ((a > 0 || X->cyclic) && X->text_src[a] == X->text_src[(a + L - 1u) % L] && (a > 0 || L > 1)) r |= 1;
    if ((e + 1u < L || X->cyclic) && X->text_src[e] == X->text_src[(e + 1u) % L] && L > 1) r |= 2;
    return r;
}

static void hit_cache(const solar *s)
{
    int k;
    if (HC.s == s && HC.ver == s->vis_version) {
        bool same = true;
        for (k = 0; k < XS_COUNT; k++) same = same && HC.nh[k] == s->hits[k].n && HC.len[k] == s->xs[k].text_len;
        if (same) return;
    }
    HC.s = s;
    HC.ver = s->vis_version;
    for (k = 0; k < XS_COUNT; k++) {
        const xstream *X = &s->xs[k];
        const dict_hits *H = &s->hits[k];
        size_t need = (size_t)((X->text_len + 7u) / 8u), h;
        HC.nh[k] = H->n;
        HC.len[k] = X->text_len;
        HC.bitlen[k] = 0;                                  /* no highlighting until the bitmap is filled */
        HC.wok[k] = false;
        HC.osort[k] = -1;
        HC.cut[k] = 0;
        if (!X->text || !X->text_len) continue;
        if (X->text_src)
            for (h = 0; h < H->n; h++) HC.cut[k] += hit_cuts_rune(X, &H->v[h]) != 0;
        if (need > HC.bcap[k]) {
            uint8_t *nb = (uint8_t *)realloc(HC.bits[k], need);
            if (!nb) continue;                             /* out of memory: hits are not highlighted */
            HC.bits[k] = nb;
            HC.bcap[k] = need;
        }
        memset(HC.bits[k], 0, need);
        HC.bitlen[k] = X->text_len;
        for (h = 0; h < H->n; h++) {
            uint64_t p = H->v[h].pos;
            uint32_t j;
            for (j = 0; j < H->v[h].len; j++, p++) {
                uint64_t t = p < X->text_len ? p : p % X->text_len;
                HC.bits[k][t >> 3] |= (uint8_t)(1u << (t & 7u));
            }
        }
        insight_stream_windows(X, 255u, HC.W[k]);          /* runes29: only windows on rune boundaries (SPEC 7.4) */
        HC.wok[k] = true;
    }
}

static bool hit_bit(int k, uint64_t t) { return HC.bits[k] && t < HC.bitlen[k] && (HC.bits[k][t >> 3] >> (t & 7u)) & 1u; }

bool pn_hit_letter(const solar *s, int k, uint64_t t)
{
    if (!s || k < 0 || k >= XS_COUNT) return false;
    hit_cache(s);
    return HC.s == s && hit_bit(k, t);
}

/* expected accidental count of one word in stream k (as mgfe_cli: letter windows x product of frequencies) */
static double word_expected(const solar *s, int k, const dict *D, uint32_t id)
{
    const dict_stats *st = s->stats ? &s->stats[k] : NULL;
    const uint32_t len = dict_word_len(D, id);
    const char *w = dict_word(D, id);
    if (!w || !len || !st) return 0.0;
    if (len <= 255u && HC.wok[k]) return HC.W[k][len] * dict_word_expected(st->letter_freq, w, len, len, false);
    return dict_word_expected(st->letter_freq, w, len, s->xs[k].text_len, s->xs[k].cyclic);
}

/* ============================================================================================ streams === */
/* The list shows LINES, not planets. A block (one planet; DET: 32 planets) is laid out into lines of at most cpl
 * characters that break only between groups (MICRO: one group of C(n,2) values per row pair, in the order of the
 * minors grid; DET: 8 planets; runes ROW: one value), so a planet of any size is shown whole (n = 16: 14,400 MICRO
 * letters on ~360 lines, where one row per planet used to be cut at 4,096) and a group is split only when it is wider
 * than a line. Equal groups are spread evenly (6 groups at 720p: 3 + 3, not 5 + 1). One letter per value (mod26,
 * mod26-a1) makes the layout arithmetic; runes (1-2 letters per value) are laid out greedily, the line count of every
 * block cached as prefix sums, so each block takes exactly the lines it needs. */
typedef struct {
    app *A;
    const solar *s;
    const xstream *X;
    int k;
    uint32_t per_row;          /* planets per block */
    uint32_t group;            /* values per group (space between groups), 0 = none */
    bool space_values;         /* a space between values (runes ROW) */
    bool uniform;              /* one letter per value: arithmetic layout */
    float cw, prefix_w;        /* mono char width, prefix width */
    uint32_t cpl;              /* characters per line after the prefix */
    uint32_t blocks;           /* blocks of the stream */
    uint32_t L0, Llast;        /* uniform: lines of a full block / of the last block */
    uint64_t rows;             /* list rows (lines) */
    uint32_t sel_block;        /* block of the selected planet (UINT32_MAX none) */
    uint64_t sel_a, sel_len;   /* selected hit (text positions), sel_len 0 = none */
} sview;

#define SV_MAXCH 4096u
#define SV_MAXL  16384u
static char     sv_line[SV_MAXCH + 8];
static uint64_t sv_pos[SV_MAXCH + 8];

/* runes: line starts of one block (cached) and the first row of every block (prefix sums, cached per layout key) */
static uint64_t sv_ls[SV_MAXL + 2];
static struct { const xstream *X; uint64_t len; uint32_t block, cpl, group; bool spv; uint32_t nl; bool valid; } SVB;
static struct { const xstream *X; uint64_t len; uint32_t cpl, group, per_row; bool spv; uint32_t blocks; uint64_t *pre; size_t cap; bool valid; } SVP;

static void sv_block_values(const sview *V, uint32_t block, uint64_t *v0, uint64_t *v1)
{
    const xstream *X = V->X;
    uint64_t p0 = (uint64_t)block * V->per_row, p1 = p0 + V->per_row;
    if (p1 > X->planets) p1 = X->planets;
    *v0 = p0 * X->per_planet;
    *v1 = p1 * X->per_planet;
}

/* unit (group / value / whole run) of a value index relative to the block start */
static uint64_t sv_unit(const sview *V, uint64_t rel) { return V->group ? rel / V->group : (V->space_values ? rel : 0u); }

/* uniform layout of a block of nvals values: lines, units per line (upl > 0) or lines per unit (lpu > 0), unit width */
static uint32_t sv_uni(const sview *V, uint64_t nvals, uint64_t *upl, uint64_t *lpu, uint64_t *W)
{
    const uint64_t w = V->group ? V->group : (V->space_values ? 1u : (nvals ? nvals : 1u));
    const uint64_t nunits = (nvals + w - 1u) / w, cpl = V->cpl ? V->cpl : 1u;
    *W = w;
    *upl = *lpu = 0;
    if (!nvals) return 1;
    if (w <= cpl) {
        const uint64_t mx = (cpl + 1u) / (w + 1u), lines = (nunits + mx - 1u) / (mx ? mx : 1u);
        *upl = (nunits + lines - 1u) / lines;
        return (uint32_t)lines;
    } else {
        const uint64_t lu = (w + cpl - 1u) / cpl, wlast = nvals - (nunits - 1u) * w;
        *lpu = lu;
        return (uint32_t)((nunits - 1u) * lu + (wlast + cpl - 1u) / cpl);
    }
}

/* greedy layout of a block (any letters per value); fills ls[0..nl] (ls[nl] = end) when ls != NULL; returns nl */
static uint32_t sv_greedy(const sview *V, uint32_t block, uint64_t *ls, uint32_t maxl)
{
    const xstream *X = V->X;
    uint64_t v0, v1, a, b, t, width = 0;
    uint32_t nl = 0;
    sv_block_values(V, block, &v0, &v1);
    a = value_pos(X, v0);
    b = value_pos(X, v1);
    if (ls) ls[0] = a;
    nl = 1;
    for (t = a; t < b;) {
        const uint64_t u = sv_unit(V, (X->text_src ? X->text_src[t] : t) - v0);
        uint64_t e = t + 1, uw;
        while (e < b && sv_unit(V, (X->text_src ? X->text_src[e] : e) - v0) == u) e++;
        uw = e - t;
        if (width > 0 && width + 1u + uw > V->cpl) {      /* this unit starts a new line */
            if (nl < maxl && ls) ls[nl] = t;
            if (nl < maxl) nl++;
            width = 0;
        }
        if (uw > V->cpl) {                                 /* wider than a line: split by characters */
            uint64_t c = t;
            if (width > 0) {
                if (nl < maxl && ls) ls[nl] = t;
                if (nl < maxl) nl++;
            }
            while (c + V->cpl < e) {
                c += V->cpl;
                if (nl < maxl && ls) ls[nl] = c;
                if (nl < maxl) nl++;
            }
            width = e - c;
        } else {
            width += (width ? 1u : 0u) + uw;
        }
        t = e;
    }
    if (ls) ls[nl] = b;
    return nl;
}

/* the line starts of block `block` (runes), cached */
static uint32_t sv_block_lines(const sview *V, uint32_t block)
{
    if (!(SVB.valid && SVB.X == V->X && SVB.len == V->X->text_len && SVB.block == block && SVB.cpl == V->cpl &&
          SVB.group == V->group && SVB.spv == V->space_values)) {
        SVB.nl = sv_greedy(V, block, sv_ls, SV_MAXL);
        SVB.X = V->X;
        SVB.len = V->X->text_len;
        SVB.block = block;
        SVB.cpl = V->cpl;
        SVB.group = V->group;
        SVB.spv = V->space_values;
        SVB.valid = true;
    }
    return SVB.nl;
}

/* rows of the list; runes: prefix sums of the lines of every block (rebuilt when the layout key changes) */
static bool sv_prepare(sview *V)
{
    const xstream *X = V->X;
    V->blocks = (X->planets + V->per_row - 1u) / V->per_row;
    if (V->uniform) {
        uint64_t upl, lpu, W, v0, v1;
        sv_block_values(V, 0, &v0, &v1);
        V->L0 = sv_uni(V, v1 - v0, &upl, &lpu, &W);
        sv_block_values(V, V->blocks ? V->blocks - 1u : 0u, &v0, &v1);
        V->Llast = sv_uni(V, v1 - v0, &upl, &lpu, &W);
        V->rows = V->blocks ? (uint64_t)(V->blocks - 1u) * V->L0 + V->Llast : 0u;
        return true;
    }
    if (!(SVP.valid && SVP.X == X && SVP.len == X->text_len && SVP.cpl == V->cpl && SVP.group == V->group &&
          SVP.per_row == V->per_row && SVP.spv == V->space_values && SVP.blocks == V->blocks)) {
        uint32_t b;
        if ((size_t)V->blocks + 1u > SVP.cap) {
            uint64_t *np = (uint64_t *)realloc(SVP.pre, sizeof(uint64_t) * ((size_t)V->blocks + 1u));
            if (!np) { SVP.valid = false; return false; }
            SVP.pre = np;
            SVP.cap = (size_t)V->blocks + 1u;
        }
        SVP.pre[0] = 0;
        for (b = 0; b < V->blocks; b++) SVP.pre[b + 1] = SVP.pre[b] + sv_greedy(V, b, NULL, UINT32_MAX);
        SVP.X = X;
        SVP.len = X->text_len;
        SVP.cpl = V->cpl;
        SVP.group = V->group;
        SVP.per_row = V->per_row;
        SVP.spv = V->space_values;
        SVP.blocks = V->blocks;
        SVP.valid = true;
    }
    V->rows = SVP.pre[V->blocks];
    return true;
}

static uint64_t sv_block_row(const sview *V, uint32_t block)
{
    if (V->uniform) return (uint64_t)block * V->L0;
    return SVP.pre ? SVP.pre[block] : 0u;
}

static void sv_row_block(const sview *V, uint64_t row, uint32_t *block, uint32_t *line)
{
    if (V->uniform) {
        const uint64_t full = V->blocks ? (uint64_t)(V->blocks - 1u) * V->L0 : 0u;
        if (row < full && V->L0) { *block = (uint32_t)(row / V->L0); *line = (uint32_t)(row % V->L0); }
        else { *block = V->blocks ? V->blocks - 1u : 0u; *line = (uint32_t)(row - full); }
        return;
    }
    {
        uint32_t lo = 0, hi = V->blocks;                   /* last block with pre[b] <= row */
        while (hi - lo > 1u) {
            const uint32_t mid = lo + (hi - lo) / 2u;
            if (SVP.pre[mid] <= row) lo = mid;
            else hi = mid;
        }
        *block = lo;
        *line = (uint32_t)(row - SVP.pre[lo]);
    }
}

/* text positions [*t0, *t1) of line `line` of block `block` */
static void sv_line_range(const sview *V, uint32_t block, uint32_t line, uint64_t *t0, uint64_t *t1)
{
    uint64_t v0, v1;
    sv_block_values(V, block, &v0, &v1);
    if (V->uniform) {
        uint64_t upl, lpu, W, vs, ve;
        const uint32_t L = sv_uni(V, v1 - v0, &upl, &lpu, &W);
        if (line >= L) { *t0 = *t1 = v1; return; }
        if (upl) {
            vs = (uint64_t)line * upl * W;
            ve = vs + upl * W;
        } else {
            const uint64_t u = line / lpu, part = line % lpu;
            vs = u * W + part * V->cpl;
            ve = vs + V->cpl;
            if (ve > u * W + W) ve = u * W + W;
        }
        if (ve > v1 - v0) ve = v1 - v0;
        *t0 = value_pos(V->X, v0 + vs);
        *t1 = value_pos(V->X, v0 + ve);
        return;
    }
    {
        const uint32_t nl = sv_block_lines(V, block);
        if (line >= nl) { *t0 = *t1 = value_pos(V->X, v1); return; }
        *t0 = sv_ls[line];
        *t1 = sv_ls[line + 1];
    }
}

/* the characters of one line into sv_line / sv_pos (UINT64_MAX for the spaces between units); returns the count */
static uint32_t sv_build_line(const sview *V, uint32_t block, uint32_t line)
{
    const xstream *X = V->X;
    uint64_t v0, v1, t0, t1, t, prev = UINT64_MAX;
    uint32_t nch = 0;
    sv_block_values(V, block, &v0, &v1);
    sv_line_range(V, block, line, &t0, &t1);
    for (t = t0; t < t1 && nch + 2u < SV_MAXCH; t++) {
        const uint64_t u = sv_unit(V, (X->text_src ? X->text_src[t] : t) - v0);
        if (t > t0 && u != prev) {
            sv_line[nch] = ' ';
            sv_pos[nch++] = UINT64_MAX;
        }
        prev = u;
        sv_line[nch] = X->text[t];
        sv_pos[nch++] = t;
    }
    return nch;
}

static bool sv_selected(const sview *V, uint64_t t)
{
    uint64_t d;
    if (!V->sel_len || !V->X->text_len) return false;
    d = t >= V->sel_a ? t - V->sel_a : (V->X->cyclic ? t + V->X->text_len - V->sel_a : UINT64_MAX);
    return d < V->sel_len;
}

static void stream_row(void *user, ui_ctx *ui, uint32_t row, float x, float y, float w, float h, bool hov, bool sel)
{
    const sview *V = (const sview *)user;
    const float s = g_s;
    uint32_t block, line, nch, c;
    (void)hov; (void)sel;
    sv_row_block(V, row, &block, &line);
    /* stripes and the selection belong to the planet (block), not to the line */
    if (block & 1u) ui_draw_rect(ui, x, y, w, h, UI_RGBA(255, 255, 255, 8));
    if (block == V->sel_block) {
        ui_draw_rect(ui, x, y, w, h, UI_COL_SEL_BG);
        ui_draw_rect(ui, x + 1.0f, y, roundf(2.0f * s), h, UI_COL_ACCENT);
    }
    if (line == 0) {
        char pre[32];
        snprintf(pre, sizeof pre, "#%lld", pn_round(V->s, V->X->first_planet + block * V->per_row));
        ui_draw_text(ui, UI_FONT_MONO, x + roundf(6.0f * s), y + 1.0f, UI_COL_DIM, pre);
    }
    nch = sv_build_line(V, block, line);
    for (c = 0; c < nch;) {                                /* runs of equal highlight state */
        const uint64_t t0 = sv_pos[c];
        const int st0 = t0 == UINT64_MAX ? 0 : sv_selected(V, t0) ? 2 : hit_bit(V->k, t0) ? 1 : 0;
        uint32_t e = c + 1;
        char tmp[SV_MAXCH + 8];
        while (e < nch) {
            const uint64_t t1 = sv_pos[e];
            const int st1 = t1 == UINT64_MAX ? 0 : sv_selected(V, t1) ? 2 : hit_bit(V->k, t1) ? 1 : 0;
            if (st1 != st0) break;
            e++;
        }
        memcpy(tmp, sv_line + c, e - c);
        tmp[e - c] = '\0';
        {
            const float rx = x + roundf(6.0f * s) + V->prefix_w + (float)c * V->cw;
            if (st0) ui_draw_rect(ui, rx, y + 1.0f, (float)(e - c) * V->cw, h - 2.0f, st0 == 2 ? PN_COL_SEL_BG : PN_COL_HIT_BG);
            ui_draw_text(ui, UI_FONT_MONO, rx, y + 1.0f, st0 ? (st0 == 2 ? UI_RGBA(255, 240, 200, 255) : UI_COL_GOLD) : UI_COL_TEXT, tmp);
        }
        c = e;
    }
}

static void stream_subtabs(app *A, const solar *so, bool with_counts)
{
    static char names[XS_COUNT][32];
    static const char *ptr[XS_COUNT];
    int k;
    for (k = 0; k < XS_COUNT; k++) {
        if (with_counts && so && so->xs[k].text) {
            char a[24];
            pn_u64(so->hits[k].n, a, sizeof a);
            snprintf(names[k], sizeof names[k], "%s (%s)", PN_STREAM_SHORT[k], a);
        } else {
            snprintf(names[k], sizeof names[k], "%s", PN_STREAM_SHORT[k]);
        }
        ptr[k] = names[k];
    }
    if (pn_stream_tab < 0 || pn_stream_tab >= XS_COUNT) pn_stream_tab = 0;
    pn_row1(A->ui);
    ui_tabs(A->ui, with_counts ? "##wordsub" : "##streamsub", ptr, XS_COUNT, &pn_stream_tab);
}

static bool need_ready(app *A, const pn_subject *S, const char *what)
{
    ui_ctx *ui = A->ui;
    if (S->s && S->ready) return true;
    ui_spacing(ui, roundf(8.0f * g_s));
    pn_row1(ui);
    ui_text_ex(ui, UI_FONT_UI, UI_COL_DIM, "%s", what);
    if (S->s && S->s->state != SS_COMPUTING && S->g && S->g->solars) {
        float wd[2];
        wd[0] = roundf(170.0f * g_s);
        wd[1] = 0.0f;
        ui_layout_row(ui, 2, wd, 0);
        if (ui_button(ui, "Open solar system")) app_open_solar(A, S->gi, S->si);
        {
            float x, y, w;
            ui_reserve(ui, 0.0f, &x, &y, &w);
        }
        pn_row1(ui);
    } else if (S->s && S->s->state == SS_COMPUTING) {
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_ACCENT, "Computing\xE2\x80\xA6");
    }
    return false;
}

/* the list row of text position t (its block, then the line of the block that holds it) */
static uint64_t sv_row_of_pos(const sview *V, uint64_t t)
{
    uint32_t pl = 0, sl = 0, block, line, L;
    xstream_locate(V->X, t, &pl, &sl);
    if (pl < V->X->first_planet) return 0;
    block = (pl - V->X->first_planet) / V->per_row;
    if (block >= V->blocks) return 0;
    if (V->uniform) {
        uint64_t v0, v1, upl, lpu, W;
        sv_block_values(V, block, &v0, &v1);
        L = sv_uni(V, v1 - v0, &upl, &lpu, &W);
    } else {
        L = sv_block_lines(V, block);
    }
    for (line = 0; line + 1u < L; line++) {
        uint64_t a, b;
        sv_line_range(V, block, line, &a, &b);
        if (t < b) break;
    }
    return sv_block_row(V, block) + line;
}

void pn_tab_streams(app *A, const pn_subject *S)
{
    static uint32_t last_planet = PN_NONE;
    static int last_ws = -1, last_tab = -1;
    static int32_t last_wh = -1;
    static const solar *last_s = NULL;
    ui_ctx *ui = A->ui;
    const solar *so = S->s;
    const xstream *X;
    sview V;
    char a[32], b[32], c[32];
    float cw;
    int k;
    g_s = A->dpi > 0.25f ? A->dpi : 1.0f;
    if (!need_ready(A, S, "Open a solar system to read its three letter streams.")) return;
    hit_cache(so);
    stream_subtabs(A, so, false);
    k = pn_stream_tab;
    X = &so->xs[k];
    if (!X->text || !X->text_len) {
        ui_text_ex(ui, UI_FONT_UI, UI_COL_DIM, "This stream was not built (the computation was cancelled; open the solar system again).");
        return;
    }
    pn_u64(X->planets, a, sizeof a);
    pn_u64(X->text_len, b, sizeof b);
    pn_u64(so->hits[k].n, c, sizeof c);
    {
        char pp[32];
        pn_u64(X->per_planet, pp, sizeof pp);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "%s: %s value%s per planet \xC3\x97 %s planet%s = %s letters (%s)%s \xC2\xB7 %s word %s in gold",
                   xs_name((xs_kind)k), pp, X->per_planet == 1 ? "" : "s", a, X->planets == 1 ? "" : "s", b,
                   letter_mode_name(X->lmode), X->cyclic ? ", cyclic: words may wrap" : "", c, so->hits[k].n == 1 ? "hit" : "hits");
    }
    if (X->planets < so->chain.count) {
        char p0[32], p1[32], pc[32];
        pn_u64(X->first_planet, p0, sizeof p0);
        pn_u64((uint64_t)X->first_planet + X->planets - 1u, p1, sizeof p1);
        pn_u64(so->chain.count, pc, sizeof pc);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "Limited to planets %s..%s of %s to keep memory bounded: the word search and the "
                   "statistics cover only these.", p0, p1, pc);
    }
    if (k == XS_DET) {
        /* the first determinants from P_0 as values (mgfe_cli streams prints the same), cached per solar and format */
        static const solar *vs = NULL;
        static uint32_t vver = 0, vcount = 0;
        static int vstyle = -2;
        static char vtxt[800];
        const chain_t *C = &so->chain;
        const int style = pn_style_for(&so->F);
        if (vs != so || vver != so->vis_version || vcount != C->count || vstyle != style) {
            size_t used = 0;
            uint32_t j;
            gf_limb d[GF_MAX_K];
            vs = so; vver = so->vis_version; vcount = C->count; vstyle = style;
            vtxt[0] = '\0';
            for (j = 0; j < 16 && C->start_index + j < C->count; j++) {
                char e[600];
                int w;
                extrap_det_of_row(&so->F, C->n, chain_row(C, C->start_index + j), d);
                pn_elem(&so->F, d, style, false, e, sizeof e);
                /* about 150 characters; det(P_0) always (a digit list of GF(3301^40) alone is ~250, wrapped between
                   its coefficients) - the line said only "..." for big fields */
                if (j > 0 && used + strlen(e) + 8 > 150) { if (used + 5 < sizeof vtxt) memcpy(vtxt + used, " \xE2\x80\xA6", 5); break; }
                w = snprintf(vtxt + used, sizeof vtxt - used, "%s%s", j ? " " : "", e);
                if (w < 0 || (size_t)w >= sizeof vtxt - used) break;
                used += (size_t)w;
            }
            if (C->start_index + j < C->count && j == 16 && used + 5 < sizeof vtxt) memcpy(vtxt + used, " \xE2\x80\xA6", 5);
        }
        pn_kv_font(ui, roundf(70.0f * g_s), "from P_0", UI_FONT_MONO, UI_COL_TEXT, "%s", vtxt);
        pn_tooltip_last(ui, "det(P_0), det(P_1), ... as field elements (the letters below are these values mod 26)");
    }

    memset(&V, 0, sizeof V);
    V.A = A;
    V.s = so;
    V.X = X;
    V.k = k;
    V.cw = pn_tw(ui, UI_FONT_MONO, "M");
    if (!(V.cw > 0.0f)) V.cw = 8.0f;
    V.uniform = X->lmode != LET_RUNES29 && !X->text_src;
    if (k == XS_DET) { V.per_row = 32; V.group = 8; }
    else if (k == XS_MICRO) { V.per_row = 1; { uint32_t pr = X->n * (X->n - 1u) / 2u; V.group = pr ? pr : 1u; } }
    else { V.per_row = 1; V.group = 0; V.space_values = X->lmode == LET_RUNES29; }
    {
        /* widest round label of the stream: the first planet may lie before the start (backward walk) */
        const long long r0 = pn_round(so, X->first_planet), r1 = pn_round(so, X->first_planet + X->planets - 1u);
        char t0[32], t1[32];
        snprintf(t0, sizeof t0, "#%lld ", r0);
        snprintf(t1, sizeof t1, "#%lld ", r1);
        V.prefix_w = maxf_(maxf_(pn_tw(ui, UI_FONT_MONO, t0), pn_tw(ui, UI_FONT_MONO, t1)), 5.0f * V.cw);
    }
    cw = pn_width(ui);
    {
        const float avail = cw - roundf(6.0f * g_s) - V.prefix_w - (float)ui_font_height(ui, UI_FONT_SMALL);
        V.cpl = (uint32_t)maxf_(4.0f, floorf(avail / V.cw));
        if (V.cpl > SV_MAXCH - 8u) V.cpl = SV_MAXCH - 8u;
    }
    if (!sv_prepare(&V) || V.rows > 0xFFFFFFF0ull) {
        ui_text_ex(ui, UI_FONT_UI, UI_COL_BAD, "Out of memory laying out the stream.");
        return;
    }
    if (A->word_stream == k && A->word_hit >= 0 && (size_t)A->word_hit < so->hits[k].n) {
        V.sel_a = so->hits[k].v[A->word_hit].pos % X->text_len;
        V.sel_len = so->hits[k].v[A->word_hit].len;
    }
    V.sel_block = UINT32_MAX;
    if (S->planet != PN_NONE && S->planet >= X->first_planet && S->planet - X->first_planet < X->planets)
        V.sel_block = (S->planet - X->first_planet) / V.per_row;
    {
        const float row_h = ui_font_height(ui, UI_FONT_MONO) + roundf(2.0f * g_s);
        const uint32_t rows = (uint32_t)V.rows;
        int r;
        /* follow the selection: a new planet, a new word hit or another sub-tab */
        if (so != last_s || last_tab != k || S->planet != last_planet || A->word_stream != last_ws || A->word_hit != last_wh) {
            uint64_t target = V.sel_block != UINT32_MAX ? sv_block_row(&V, V.sel_block) : UINT64_MAX;
            if (V.sel_len && (A->word_stream != last_ws || A->word_hit != last_wh)) target = sv_row_of_pos(&V, V.sel_a);
            if (target < rows) ui_list_scroll_to(ui, "##stream", (uint32_t)target);
        }
        last_s = so; last_tab = k; last_planet = S->planet; last_ws = A->word_stream; last_wh = A->word_hit;
        {
            float list_x, py, pw;
            pn_row1(ui);
            ui_reserve(ui, 0.0f, &list_x, &py, &pw);               /* x of the list (zero-height probe) */
            ui_spacing(ui, -roundf(6.0f * g_s));
            r = ui_list_ex(ui, "##stream", rows, row_h, 0, UINT32_MAX, stream_row, &V, UI_LIST_NO_ZEBRA);
            if (r >= 0 && (uint32_t)r < rows) {
                const plat_input *in = plat_input_state();
                uint32_t block, line, nch, planet;
                sv_row_block(&V, (uint32_t)r, &block, &line);
                planet = X->first_planet + block * V.per_row;
                nch = sv_build_line(&V, block, line);
                if (V.per_row > 1 && in && nch) {
                    /* which letter was clicked (DET lines hold several planets): the letter grid starts after the prefix */
                    float lx = (float)in->mx - (list_x + roundf(6.0f * g_s) + V.prefix_w);
                    if (lx >= 0.0f) {
                        uint32_t ch = (uint32_t)(lx / V.cw);
                        if (ch < nch && sv_pos[ch] != UINT64_MAX) {
                            uint32_t sl;
                            xstream_locate(X, sv_pos[ch], &planet, &sl);
                        }
                    }
                }
                {
                    const inspector_tab keep = A->tab;          /* app_select_planet switches to the Planet tab */
                    app_select_planet(A, planet, in && in->mdouble[0]);
                    A->tab = keep;
                }
            }
        }
    }
}

/* ============================================================================================== words === */
static const solar *g_ws;      /* qsort context */
static int g_wk;
static const dict *g_wd;
static double *g_wexp; static size_t g_wexp_cap;

static int cmp_hit_len(const void *a, const void *b)
{
    const dict_hit *x = &g_ws->hits[g_wk].v[*(const uint32_t *)a], *y = &g_ws->hits[g_wk].v[*(const uint32_t *)b];
    if (x->len != y->len) return x->len > y->len ? -1 : 1;
    return x->pos < y->pos ? -1 : x->pos > y->pos ? 1 : 0;
}
static int cmp_hit_rare(const void *a, const void *b)
{
    const uint32_t i = *(const uint32_t *)a, j = *(const uint32_t *)b;
    if (g_wexp[i] != g_wexp[j]) return g_wexp[i] < g_wexp[j] ? -1 : 1;
    return i < j ? -1 : i > j ? 1 : 0;
}
static int cmp_hit_word(const void *a, const void *b)
{
    const dict_hit *x = &g_ws->hits[g_wk].v[*(const uint32_t *)a], *y = &g_ws->hits[g_wk].v[*(const uint32_t *)b];
    const char *wx = dict_word(g_wd, x->id), *wy = dict_word(g_wd, y->id);
    int c = strcmp(wx ? wx : "", wy ? wy : "");
    if (c) return c;
    return x->pos < y->pos ? -1 : x->pos > y->pos ? 1 : 0;
}

/* order of the hits of stream k under sort mode (0 position, 1 longest, 2 rarest, 3 word) */
static const uint32_t *hit_order(const solar *s, int k, int sort, const dict *D)
{
    const size_t n = s->hits[k].n;
    size_t i;
    if (HC.osort[k] == sort && HC.order[k]) return HC.order[k];
    if (n > HC.ocap[k]) {
        uint32_t *o = (uint32_t *)realloc(HC.order[k], n * sizeof(uint32_t));
        if (!o) return NULL;
        HC.order[k] = o;
        HC.ocap[k] = n;
    }
    if (!HC.order[k]) {
        HC.order[k] = (uint32_t *)malloc(sizeof(uint32_t));
        if (!HC.order[k]) return NULL;
        HC.ocap[k] = 1;
    }
    for (i = 0; i < n; i++) HC.order[k][i] = (uint32_t)i;
    g_ws = s; g_wk = k; g_wd = D;
    if (sort == 1) qsort(HC.order[k], n, sizeof(uint32_t), cmp_hit_len);
    else if (sort == 3 && D) qsort(HC.order[k], n, sizeof(uint32_t), cmp_hit_word);
    else if (sort == 2 && D && n) {
        if (n > g_wexp_cap) {
            double *e = (double *)realloc(g_wexp, n * sizeof(double));
            if (!e) return HC.order[k];
            g_wexp = e;
            g_wexp_cap = n;
        }
        for (i = 0; i < n; i++) g_wexp[i] = word_expected(s, k, D, s->hits[k].v[i].id);
        qsort(HC.order[k], n, sizeof(uint32_t), cmp_hit_rare);
    }
    HC.osort[k] = sort;
    return HC.order[k];
}

typedef struct { app *A; const solar *s; int k; const uint32_t *order; const dict *D; } wview;

static void langs_text(uint8_t m, char *buf, size_t n)
{
    snprintf(buf, n, "%s%s%s%s%s", (m & (1u << LANG_EN)) ? "EN" : "", (m & (1u << LANG_EN)) && (m & 6u) ? " " : "",
             (m & (1u << LANG_DE)) ? "DE" : "", (m & (1u << LANG_DE)) && (m & (1u << LANG_USER)) ? " " : "",
             (m & (1u << LANG_USER)) ? "user" : "");
}

static void word_columns(float x, float w, float *c)
{
    /* word | lists | len | planets | expected | note */
    c[0] = x + roundf(8.0f * g_s);
    c[5] = x + w - roundf(22.0f * g_s);
    c[4] = c[5] - roundf(76.0f * g_s);
    c[3] = c[4] - roundf(92.0f * g_s);
    c[2] = c[3] - roundf(34.0f * g_s);
    c[1] = c[2] - roundf(50.0f * g_s);
}

static uint32_t g_word_hover = UINT32_MAX;   /* hit index under the pointer in the last drawn list (tooltip) */

static void word_row(void *user, ui_ctx *ui, uint32_t row, float x, float y, float w, float h, bool hov, bool sel)
{
    const wview *V = (const wview *)user;
    const dict_hits *H = &V->s->hits[V->k];
    const xstream *X = &V->s->xs[V->k];
    const dict_hit *hh;
    const float lh = ui_font_height(ui, UI_FONT_UI), lhs = ui_font_height(ui, UI_FONT_SMALL);
    float c[6], ty = y + roundf((h - lh) * 0.5f), tys = y + roundf((h - lhs) * 0.5f);
    char t[96], lg[24];
    uint32_t p0 = 0, s0 = 0, p1 = 0, s1 = 0, idx;
    bool notable, cut;
    double e;
    (void)sel;
    if (row >= H->n) return;
    idx = V->order ? V->order[row] : row;
    if (hov) g_word_hover = idx;
    hh = &H->v[idx];
    word_columns(x, w, c);
    notable = V->s->stats && insight_word_notable(&V->s->stats[V->k], hh->len);
    cut = hit_cuts_rune(X, hh) != 0;                   /* runes: starts / ends inside one rune's letters (dimmed) */
    pn_text_fit(ui, UI_FONT_MONO, c[0], ty + 1.0f, c[1] - c[0] - 6.0f, cut ? UI_COL_DIM : notable ? UI_COL_GOLD : UI_COL_TEXT,
                V->D ? dict_word(V->D, hh->id) : "?");
    langs_text(hh->langs, lg, sizeof lg);
    pn_text_fit(ui, UI_FONT_SMALL, c[1], tys, c[2] - c[1] - 4.0f, UI_COL_DIM, lg);
    snprintf(t, sizeof t, "%u", (unsigned)hh->len);
    pn_text_fit(ui, UI_FONT_SMALL, c[2], tys, c[3] - c[2] - 4.0f, UI_COL_DIM, t);
    xstream_locate(X, hh->pos, &p0, &s0);
    xstream_locate(X, hh->pos + (hh->len ? hh->len - 1u : 0u), &p1, &s1);
    if (p0 == p1) snprintf(t, sizeof t, "#%lld%s", pn_round(V->s, p0), hh->wraps ? " wrap" : "");
    else snprintf(t, sizeof t, "#%lld-%lld%s", pn_round(V->s, p0), pn_round(V->s, p1), hh->wraps ? " wrap" : "");
    pn_text_fit(ui, UI_FONT_MONO, c[3], ty + 1.0f, c[4] - c[3] - 4.0f, UI_COL_TEXT, t);
    e = V->D ? word_expected(V->s, V->k, V->D, hh->id) : 0.0;
    if (e < 0.01) snprintf(t, sizeof t, "%.2g", e);        /* two significant digits: 0.0098, 0.00048 */
    else if (e < 10.0) snprintf(t, sizeof t, "%.3f", e);   /* 0.012, 0.110, 3.360 */
    else pn_real(e, t, sizeof t);
    pn_text_fit(ui, UI_FONT_SMALL, c[4], tys, c[5] - c[4] - 4.0f, UI_COL_DIM, t);
    if (cut) ui_draw_text(ui, UI_FONT_SMALL, c[5], tys, UI_COL_DIM, "\xC2\xBD");                 /* half a rune */
    else if (notable) ui_draw_text(ui, UI_FONT_UI, c[5], ty, UI_COL_GOLD, "\xE2\x98\x85");
}

/* tooltip of a hit row: every letter traced to its planet and slot (APP.md 1.8, SPEC 4.4) */
static void word_trace_tooltip(app *A, const solar *so, int k, uint32_t idx)
{
    const xstream *X = &so->xs[k];
    const dict_hit *h;
    const dict *D = A->U.D ? A->U.D : A->D;
    char t[700];
    size_t used = 0;
    uint32_t j, pairs = X->n * (X->n - 1u) / 2u;
    int w, cutr;
    if (idx >= so->hits[k].n || !X->text_len) return;
    h = &so->hits[k].v[idx];
    w = snprintf(t, sizeof t, "%s (%s, %u letters): ", D ? dict_word(D, h->id) : "?", PN_STREAM_SHORT[k], (unsigned)h->len);
    if (w > 0) used = (size_t)w;
    for (j = 0; j < h->len && used + 80 < sizeof t; j++) {
        uint64_t pos = (h->pos + j) % X->text_len;
        uint32_t pl = 0, sl = 0;
        xstream_locate(X, pos, &pl, &sl);
        if (k == XS_ROW) w = snprintf(t + used, sizeof t - used, "%s%c\xE2\x86\x90P%lld row[%u]", j ? ", " : "", X->text[pos], pn_round(so, pl), sl);
        else if (k == XS_DET) w = snprintf(t + used, sizeof t - used, "%s%c\xE2\x86\x90" "det P%lld", j ? ", " : "", X->text[pos], pn_round(so, pl));
        else {
            uint32_t rp = pairs ? sl / pairs : 0, cp = pairs ? sl % pairs : 0, a, b, q = 0, r1 = 0, r2 = 0, c1 = 0, c2 = 0;
            for (a = 0; a + 1 < X->n; a++)
                for (b = a + 1; b < X->n; b++, q++) {
                    if (q == rp) { r1 = a; r2 = b; }
                    if (q == cp) { c1 = a; c2 = b; }
                }
            w = snprintf(t + used, sizeof t - used, "%s%c\xE2\x86\x90P%lld minor (%u,%u)\xC3\x97(%u,%u)", j ? ", " : "", X->text[pos],
                         pn_round(so, pl), r1, r2, c1, c2);
        }
        if (w > 0 && used + (size_t)w < sizeof t) used += (size_t)w;
    }
    cutr = hit_cuts_rune(X, h);
    if (cutr && used + 120 < sizeof t)
        snprintf(t + used, sizeof t - used, "\n\xC2\xBD the word %s inside the letters of one rune: a runic reader would not read it",
                 cutr == 3 ? "starts and ends" : cutr == 1 ? "starts" : "ends");
    ui_tooltip(A->ui, "%s", t);
}

/* streams with statistics among the opened solar systems of the galaxy (the look-elsewhere context of a verdict) */
static uint32_t streams_opened(const app *A, const solar *so)
{
    uint32_t gi, si, n = 0;
    for (gi = 0; gi < A->U.ng; gi++) {
        const galaxy *g = &A->U.g[gi];
        if (!g->solars || so < g->solars || so >= g->solars + g->n_solar) continue;
        for (si = 0; si < g->n_solar; si++) {
            const solar *s = &g->solars[si];
            int k;
            if (s->state != SS_READY || !s->stats) continue;
            for (k = 0; k < XS_COUNT; k++) n += s->stats[k].text_len ? 1u : 0u;
        }
        break;
    }
    return n;
}

/* The statistics block shows the numbers the verdict used (insight_stream_judgement, the code of insight.c's verdict):
 * per period when the stream repeats exactly R times per lap, the structure-aware baseline for MICRO and runes29, the
 * z with the chain-to-chain spread (the plain shuffle z is labelled raw), and the IoC of one period compared with the
 * stream's own random IoC (English / German only where they apply). */
static void stats_block(app *A, const solar *so, int k)
{
    ui_ctx *ui = A->ui;
    static const dict_stats none = { 0 };                  /* a solar system whose statistics could not be kept */
    const dict_stats *st = so->stats ? &so->stats[k] : &none;
    const xstream *X = &so->xs[k];
    const float kw = roundf(96.0f * g_s);
    static const char *const NULL_UNITS[4] = { "letters", "letters within one period", "whole runes", "whole classes of equal minors" };
    char a[48], b[48], c[48], t[600];
    const char *full = NULL;
    uint32_t vcol;
    const char *verdict;
    insight_judgement J;
    if (!st->text_len) {
        ui_text_ex(ui, UI_FONT_UI, UI_COL_DIM, A->U.D ? "No statistics for this stream." : "No dictionary loaded: words were not searched.");
        return;
    }
    insight_stream_judgement(X, k, so->chain.n, st, &J);
    verdict = pn_stream_verdict(so, k, &vcol, &full);
    if (X->planets < so->chain.count) {
        /* the verdict covers only the planets in the stream (crit-perf-03): it says so itself */
        pn_u64(X->first_planet, a, sizeof a);
        pn_u64((uint64_t)X->first_planet + X->planets - 1u, b, sizeof b);
        pn_u64(so->chain.count, c, sizeof c);
        pn_kv_font(ui, kw, "Verdict", UI_FONT_LABEL, vcol, "%s, over planets %s..%s of %s only", verdict, a, b, c);
    } else {
        pn_kv_font(ui, kw, "Verdict", UI_FONT_LABEL, vcol, "%s", verdict);
    }
    if (full) pn_tooltip_last(ui, "%s", full);
    if (J.judged && (J.verdict == INSV_SOMEWHAT_MORE || J.verdict == INSV_MORE || J.verdict == INSV_FEWER)) {
        /* SPEC 7.4: with the chain spread about 5 % of random starts still get a verdict other than chance */
        const uint32_t ns = streams_opened(A, so);
        pn_u64(ns, a, sizeof a);
        pn_kv(ui, kw, "", UI_COL_DIM, "about 1 stream in 20 gets a verdict other than chance by luck alone (SPEC 7.4); %s %s with "
              "statistics %s open in this galaxy, so about %.1f such verdicts are expected", a, ns == 1 ? "stream" : "streams",
              ns == 1 ? "is" : "are", 0.05 * (double)ns);
    }
    if (X->planets < so->chain.count) {
        pn_u64(so->chain.count - X->planets, a, sizeof a);
        pn_kv(ui, kw, "Coverage", UI_COL_WARN, "the stream stops there to keep memory bounded: the hits and every number here cover "
              "only those planets, and the other %s are not searched", a);
    }
    if (J.reps > 1.0) {
        /* a stream that repeats R times per lap holds every word R times: the verdict counts one period */
        pn_real(J.observed, a, sizeof a);
        pn_real(J.expected, b, sizeof b);
        pn_kv(ui, kw, "Per period", UI_COL_TEXT, "the stream repeats exactly %.0f times per lap: %s %s observed \xC2\xB7 %s %s "
              "(what the verdict uses)", J.reps, a, J.observed == 1.0 ? "hit" : "hits", b,
              J.baseline_mean ? "in the structure-aware shuffles" : "expected by chance");
        pn_real(st->observed_total, a, sizeof a);
        snprintf(b, sizeof b, "%.2f", st->expected_total);
        pn_kv(ui, kw, "Whole lap", UI_COL_DIM, "%s observed \xC2\xB7 %s expected (i.i.d. letters, every word counted %.0f times)", a, b,
              J.reps);
    } else {
        pn_real(st->observed_total, a, sizeof a);
        if (st->expected_total < 10000.0) snprintf(b, sizeof b, "%.2f", st->expected_total);   /* as mgfe_cli words */
        else pn_real(st->expected_total, b, sizeof b);
        if (J.baseline_mean) {
            pn_real(J.expected, c, sizeof c);
            pn_kv(ui, kw, "Hits", UI_COL_TEXT, "%s observed \xC2\xB7 %s in the structure-aware shuffles (what the verdict uses) "
                  "\xC2\xB7 %s by the i.i.d. formula", a, c, b);
        } else {
            pn_kv(ui, kw, "Hits", UI_COL_TEXT, "%s observed \xC2\xB7 %s expected by chance (i.i.d. letters)", a, b);
        }
    }
    {
        /* the tail and the z the verdict used */
        char zp[160] = "";
        if (J.have_z)
            snprintf(zp, sizeof zp, " \xC2\xB7 z = %+.2f%s with the %.3g %% chain spread%s", J.z, J.reps > 1.0 ? " per period" : "",
                     100.0 * J.chain_spread, J.z_ok ? "" : " (too few hits to use it)");
        if (J.normal_tails)
            pn_kv(ui, kw, "Basis", UI_COL_TEXT, "P(more) = %.3g, normal tail with the chain spread%s%s", J.p_more,
                  J.reps > 1.0 ? ", per period" : "", zp);
        else
            pn_kv(ui, kw, "Basis", UI_COL_TEXT, "Poisson P(X \xE2\x89\xA5 %.0f | %.2f) = %.3g%s%s", floor(J.observed + 0.5), J.expected,
                  J.p_more, J.reps > 1.0 ? " per period" : "", zp);
    }
    if (X->text_src && X->lmode == LET_RUNES29) {
        /* the job and mgfe_cli drop the hits that cut a rune (insight_keep_rune_aligned); HC.cut stays 0 then */
        if (HC.s == so && HC.cut[k]) {
            pn_u64(HC.cut[k], a, sizeof a);
            pn_u64(so->hits[k].n, b, sizeof b);
            pn_kv(ui, kw, "Runes", UI_COL_DIM, "%s of the %s hits start or end inside one rune's letters (dimmed, \xC2\xBD in the list): "
                  "a runic reader would not read them; the statistics ignore them", a, b);
        } else {
            pn_kv(ui, kw, "Runes", UI_COL_DIM, "words start and end on rune boundaries (a runic reader takes whole runes: OE D EA "
                  "never reads as OEDE); the hits, the expected counts and the shuffles use only such windows (SPEC 7.4)");
        }
    }
    /* the rest folds away so that the hit list keeps room on small windows (open by default on tall ones) */
    pn_row1(ui);
    if (!ui_collapsing(ui, "Shuffle, lengths, IoC, \xCF\x87\xC2\xB2##wstats", (float)A->height >= 950.0f * g_s)) return;
    if (st->shuffles) {
        pn_kv(ui, kw, "Shuffle", UI_COL_TEXT, "%u shuffles of %s: %.2f \xC2\xB1 %.2f (raw z = %+.2f, without the chain spread%s)",
              st->shuffles, NULL_UNITS[st->null_kind < 4 ? st->null_kind : 0], st->shuffle_mean, st->shuffle_sd, st->z_shuffle,
              J.reps > 1.0 ? ", whole lap" : "");
    } else {
        pn_kv(ui, kw, "Shuffle", UI_COL_DIM, "no shuffle baseline (shuffles = 0 in the settings)");
    }
    {
        size_t used = 0;
        int l;
        t[0] = '\0';
        for (l = 2; l <= DICT_MAXLEN_STATS; l++) {
            int w;
            if (!st->observed_by_len[l] && !(st->expected_by_len[l] >= 0.005)) continue;
            w = snprintf(t + used, sizeof t - used, "%s%d%s: %u / %.2f", used ? "   " : "", l, l == DICT_MAXLEN_STATS ? "+" : "",
                         st->observed_by_len[l], st->expected_by_len[l]);
            if (w < 0 || (size_t)w >= sizeof t - used) break;
            used += (size_t)w;
        }
        pn_kv(ui, kw, "By length", UI_COL_TEXT, "%s   (observed / expected%s)", t[0] ? t : "-", J.reps > 1.0 ? ", whole lap" : "");
    }
    {
        /* IoC of one period against the stream's own random IoC; the language values only where they apply */
        const char *per = J.reps > 1.0 ? " per period" : "";
        if (J.language_ioc) {
            /* near a language's IoC counts as language-like only with that language's letter profile (chi2 per letter) */
            const double v = J.ioc, dr = fabs(v - J.random_ioc), de = fabs(v - 0.066), dd = fabs(v - 0.076);
            const char *near = v > 0.09 ? "above both languages" : v < 0.83 * J.random_ioc ? "flatter than random"
                             : (dr <= de && dr <= dd) ? "closest to random letters"
                             : de <= dd ? (J.profile_en ? "closest to English" : "near English, but the letter profile is not English: "
                                                                                  "structure, not language")
                                        : (J.profile_de ? "closest to German" : "near German, but the letter profile is not German: "
                                                                                "structure, not language");
            pn_kv(ui, kw, "IoC", UI_COL_TEXT, "%.4f%s: %s (random values in this alphabet %.4f; English 0.066, German 0.076)", v, per,
                  near, J.random_ioc);
        } else {
            const double q = J.random_ioc > 0.0 ? J.ioc / J.random_ioc : 1.0;
            const char *near = q > 1.15 ? "above random" : q < 0.87 ? "flatter than random" : "close to random";
            pn_kv(ui, kw, "IoC", UI_COL_TEXT, "%.4f%s: %s (random values in this alphabet %.4f); %s", J.ioc, per, near, J.random_ioc,
                  k == XS_MICRO ? "the minors of a circulant are tied (SPEC 4.3): structure, not language"
                                : "the language values do not apply to this alphabet");
        }
    }
    {
        /* chi2 of one period: a stream repeated R times has every letter count R times, which multiplies chi2 by R */
        const double r = J.reps > 1.0 ? J.reps : 1.0;
        pn_kv(ui, kw, "\xCF\x87\xC2\xB2", UI_COL_TEXT, "English %.1f (best Caesar shift %d: %.1f) \xC2\xB7 German %.1f (shift %d: %.1f)%s%s",
              st->chi2_en / r, st->caesar_en, st->caesar_chi2_en / r, st->chi2_de / r, st->caesar_de, st->caesar_chi2_de / r,
              r > 1.0 ? " per period" : "", J.language_ioc ? "" : " \xC2\xB7 not a language test for this stream");
    }
    {
        const char *nk = st->null_kind == DICT_NULL_LETTERS ? "letters permuted (i.i.d. model)"
                       : st->null_kind == DICT_NULL_LETTERS_PERIOD ? "letters permuted within one period, then repeated"
                       : st->null_kind == DICT_NULL_RUNES ? "whole runes permuted (digraphs kept)"
                       : st->null_kind == DICT_NULL_MINOR_CLASSES ? "classes of equal minors permuted across planets"
                       : "?";
        if (st->period_reps > 1)
            pn_kv(ui, kw, "Null model", UI_COL_TEXT, "%s; the stream repeats exactly %u times per lap, so every word occurs %u times "
                  "(judged per period)", nk, st->period_reps, st->period_reps);
        else
            pn_kv(ui, kw, "Null model", UI_COL_TEXT, "%s", nk);
    }
    pn_u64(st->letters, a, sizeof a);
    pn_kv(ui, kw, "Letters", UI_COL_DIM, "%s letters%s; shuffle seed %llu (the CLI command in the Export tab reproduces these "
          "numbers)", a, X->cyclic ? " (cyclic)" : "", (unsigned long long)(A->U.set.sample_seed + (uint64_t)k));
}

void pn_tab_words(app *A, const pn_subject *S)
{
    static int sort = 0;
    static const char *sorts[4] = { "by position", "longest first", "rarest first", "alphabetical" };
    ui_ctx *ui = A->ui;
    const solar *so = S->s;
    const dict *D = A->U.D;
    const uint32_t *order;
    wview V;
    int k;
    g_s = A->dpi > 0.25f ? A->dpi : 1.0f;
    if (!need_ready(A, S, "Open a solar system to see its word hits and the statistics that separate chance from signal.")) return;
    hit_cache(so);
    stream_subtabs(A, so, true);
    k = pn_stream_tab;
    if (!so->xs[k].text) {
        ui_text_ex(ui, UI_FONT_UI, UI_COL_DIM, "This stream was not built (cancelled computation).");
        return;
    }
    if (so->xs[k].cyclic && so->xs[k].text_len && so->xs[k].text_len < (uint64_t)A->U.set.min_word_len) {
        /* (B9) a short cyclic stream (a fixed point: one planet per lap) - its hits are genuine but repeat the same letters */
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "This stream repeats every %llu letter%s: a word longer than that reads the same "
                   "letters again.", (unsigned long long)so->xs[k].text_len, so->xs[k].text_len == 1 ? "" : "s");
    }
    stats_block(A, so, k);
    if (!D) return;
    ui_spacing(ui, roundf(4.0f * g_s));
    {
        float wd[3];
        char a[32];
        wd[0] = 0.0f;
        wd[1] = roundf(44.0f * g_s);
        wd[2] = roundf(150.0f * g_s);
        ui_layout_row(ui, 3, wd, 0);
        pn_u64(so->hits[k].n, a, sizeof a);
        ui_text_ex(ui, UI_FONT_LABEL, UI_COL_TEXT, "%s hit%s (min %u letters)", a, so->hits[k].n == 1 ? "" : "s", A->U.set.min_word_len);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Sort");
        ui_combo(ui, "##wsort", &sort, sorts, 4);
        pn_row1(ui);
    }
    order = hit_order(so, k, sort, D);
    /* the list fills the rest of the panel: its notes go above it */
    pn_row1(ui);
    if (!so->hits[k].n) {
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "No dictionary word of %u+ letters in this stream (expected by chance: %.2f).",
                   A->U.set.min_word_len, so->stats ? so->stats[k].expected_total : 0.0);
        return;
    }
    ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "\xE2\x98\x85 notable (SPEC 7.4: a word of this length is expected < 0.01 times in the "
                                              "stream). Click a hit to fly along its planets (gold path; its letters turn gold in "
                                              "the Planet tab grids); click again to clear. Hover a hit for the letter \xE2\x86\x90 "
                                              "matrix entry / minor trace.");
    /* column header */
    {
        float x, y, w, c[6];
        const float lhs = ui_font_height(ui, UI_FONT_SMALL);
        ui_reserve(ui, lhs, &x, &y, &w);
        word_columns(x, w - roundf(10.0f * g_s), c);
        ui_draw_text(ui, UI_FONT_SMALL, c[0], y, UI_COL_DIM, "word");
        ui_draw_text(ui, UI_FONT_SMALL, c[1], y, UI_COL_DIM, "lists");
        ui_draw_text(ui, UI_FONT_SMALL, c[2], y, UI_COL_DIM, "len");
        ui_draw_text(ui, UI_FONT_SMALL, c[3], y, UI_COL_DIM, "planets");
        ui_draw_text(ui, UI_FONT_SMALL, c[4], y, UI_COL_DIM, "expected");
        ui_spacing(ui, -roundf(3.0f * g_s));
    }
    V.A = A; V.s = so; V.k = k; V.order = order; V.D = D;
    {
        uint32_t sel_row = UINT32_MAX;
        int r;
        const size_t n = so->hits[k].n;
        if (A->word_stream == k && A->word_hit >= 0 && order) {
            size_t i;
            for (i = 0; i < n; i++) if (order[i] == (uint32_t)A->word_hit) { sel_row = (uint32_t)i; break; }
        }
        g_word_hover = UINT32_MAX;
        r = ui_list(ui, "##hits", (uint32_t)n, ui_font_height(ui, UI_FONT_UI) + roundf(6.0f * g_s), 0, sel_row, word_row, &V);
        if (ui_last_hovered(ui) && g_word_hover != UINT32_MAX) word_trace_tooltip(A, so, k, g_word_hover);
        if (r >= 0 && (size_t)r < n) {
            const int32_t hit = (int32_t)(order ? order[r] : (uint32_t)r);
            if (A->word_stream == k && A->word_hit == hit) app_set_word_hit(A, -1, -1);
            else app_set_word_hit(A, k, hit);
        }
    }
}

/* ============================================================================================= export === */
static char ex_last[600];
static uint32_t ex_last_col;

static void sanitize(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (; *in && o + 1 < cap; in++) {
        const char c = *in;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') out[o++] = c;
        else if (o && out[o - 1] != '_') out[o++] = '_';
    }
    while (o && out[o - 1] == '_') o--;
    out[o] = '\0';
}

static bool export_path(app *A, const pn_subject *S, const char *ext, const char *filter, const char *title, char *path, size_t cap)
{
    char g[64], l[64];
    sanitize(S->g->name, g, sizeof g);
    sanitize(S->s->label, l, sizeof l);
    if (A->hidden) {
        snprintf(path, cap, "%smgfe_%s_%s.%s", gfx_exe_dir(), g, l, ext);
        return true;
    }
    snprintf(path, cap, "mgfe_%s_%s.%s", g, l, ext);
    return plat_save_file_dialog(title, filter, ext, path, cap);
}

static void export_result(app *A, int rc, const char *what, const char *path)
{
    if (A->hidden) {
        /* script mode writes next to mgfe.exe: the screen shows the file name only (a hidden run's screenshots are the
           ones that get shared, and the full folder names the Windows user) */
        const char *b1 = strrchr(path, '\\'), *b2 = strrchr(path, '/');
        const char *base = b1 && b2 ? (b1 > b2 ? b1 : b2) : (b1 ? b1 : b2);
        if (base) path = base + 1;
    }
    if (rc == GFX_OK) {
        snprintf(ex_last, sizeof ex_last, "Saved the %s: %s", what, path);
        ex_last_col = UI_COL_GOOD;
        ui_toast(A->ui, ex_last, UI_COL_GOOD, 5.0f);
    } else {
        snprintf(ex_last, sizeof ex_last, "Could not save the %s to %s: %s", what, path, gfx_err_str(rc));
        ex_last_col = UI_COL_BAD;
        ui_toast(A->ui, ex_last, UI_COL_BAD, 6.0f);
    }
    snprintf(A->status_line, sizeof A->status_line, "%s", ex_last);
}

static void copy_streams(app *A, const solar *so)
{
    const uint64_t cap_letters = 4000000u;
    size_t need = 512, used = 0;
    char *buf;
    int k;
    bool cut = false;
    for (k = 0; k < XS_COUNT; k++) need += (size_t)(so->xs[k].text_len < cap_letters ? so->xs[k].text_len : cap_letters) + 256u;
    buf = (char *)malloc(need);
    if (!buf) { ui_toast(A->ui, "Out of memory while copying the streams.", UI_COL_BAD, 4.0f); return; }
    for (k = 0; k < XS_COUNT; k++) {
        const xstream *X = &so->xs[k];
        uint64_t n = X->text_len < cap_letters ? X->text_len : cap_letters;
        int w;
        if (!X->text) continue;
        w = snprintf(buf + used, need - used, "%s%s (%s), %llu letters, %s%s:\n", used ? "\n\n" : "", PN_STREAM_SHORT[k],
                     xs_name((xs_kind)k), (unsigned long long)X->text_len, letter_mode_name(X->lmode), X->cyclic ? ", cyclic" : "");
        if (w > 0 && (size_t)w < need - used) used += (size_t)w;
        if (n > need - used - 64u) n = need - used - 64u;
        memcpy(buf + used, X->text, (size_t)n);
        used += (size_t)n;
        if (n < X->text_len) {
            cut = true;
            w = snprintf(buf + used, need - used, " [first %llu letters]", (unsigned long long)n);
            if (w > 0 && (size_t)w < need - used) used += (size_t)w;
        }
    }
    buf[used < need ? used : need - 1] = '\0';
    plat_clipboard_set(buf);
    snprintf(ex_last, sizeof ex_last, "Copied the streams to the clipboard (%llu + %llu + %llu letters%s).",
             (unsigned long long)so->xs[0].text_len, (unsigned long long)so->xs[1].text_len, (unsigned long long)so->xs[2].text_len,
             cut ? ", long streams cut" : "");
    ex_last_col = UI_COL_GOOD;
    ui_toast(A->ui, ex_last, UI_COL_GOOD, 4.0f);
    free(buf);
}

/* the two mgfe_cli commands that reproduce a computed solar system (Export tab; script 'dump'). Every option that
 * changes the numbers: the planet limit the app used (GF_POLY fields: the large-field limit, the CLI default is
 * 200,000), mapping, rule, letters, minimum word length, word lists, shuffles and the seed, the memory bound of the
 * streams when one was cut (--max-values) and the root walk (--back); a hash label (f#...) of a sampled IRR cannot be
 * parsed, so huge IRRs are given as coefficients, constant first */
void pn_cli_commands(const app *A, const galaxy *g, const solar *so, char *cmd, size_t cn, char *wcmd, size_t wn)
{
    const chain_t *C = &so->chain;
    const char *rule = C->rule == RULE_INV ? "inv" : C->rule == RULE_INV_STRICT ? "strict" : C->rule == RULE_FROB ? "frob" : "invfrob";
    const char *lets = A->U.set.letters == LET_RUNES29 ? "runes" : A->U.set.letters == LET_MOD26_A1 ? "a1" : "mod26";
    static char irr[1400], txt[2200];
    char nopt[32], lang[72] = "";
    const uint32_t cap = so->F.kind == GF_POLY ? (A->U.set.poly_planet_cap ? A->U.set.poly_planet_cap : 5000u)
                                               : (A->U.set.planet_cap ? A->U.set.planet_cap : 200000u);
    size_t o = 0;
    const char *in;
    int k;
    bool cut = false;
    if (A->U.set.nmode == SIZE_STRING_LENGTH) snprintf(nopt, sizeof nopt, "len");
    else snprintf(nopt, sizeof nopt, "%u", A->U.set.fixed_n);
    if (g->k == 1) snprintf(irr, sizeof irr, "first");
    else if (so->label[0] == 'f' && so->label[1] == '#') {
        uint32_t i;
        size_t u = 0;
        irr[0] = '\0';
        for (i = 0; i <= g->k && u + 16 < sizeof irr; i++) {
            int w = snprintf(irr + u, sizeof irr - u, "%s%u", i ? "," : "", so->irr[i]);
            if (w > 0) u += (size_t)w;
        }
    } else snprintf(irr, sizeof irr, "%s", so->label);
    for (in = A->U.input ? A->U.input : ""; *in && o + 3 < sizeof txt; in++) {   /* quotes escaped for the shell */
        if (*in == '"') txt[o++] = '\\';
        txt[o++] = *in;
    }
    txt[o] = '\0';
    if (A->U.set.lang_mask == (1u << LANG_EN)) snprintf(lang, sizeof lang, " --lang en");
    else if (A->U.set.lang_mask == (1u << LANG_DE)) snprintf(lang, sizeof lang, " --lang de");
    /* a stream cut to keep memory bounded: the CLI stops at the same value count */
    for (k = 0; k < XS_COUNT; k++) cut = cut || (so->xs[k].text && so->xs[k].planets < C->count);
    if (cut) {
        const size_t l = strlen(lang);
        snprintf(lang + l, sizeof lang - l, " --max-values %llu", (unsigned long long)universe_stream_max_values(A->U.set.letters));
    }
    snprintf(cmd, cn, "mgfe_cli chain %u %u %s \"%s\" --enc %s --n %s --map %s --rule %s --max %u%s%s", g->p, g->k, irr, txt,
             enc_name(A->U.sym.kind), nopt, map_name(A->U.set.map), rule, cap, C->start_index ? " --back" : "",
             A->U.set.numfmt == GFX_NUMFMT_HEX ? " --fmt hex" : A->U.set.numfmt == GFX_NUMFMT_POLY ? " --fmt poly" : "");
    snprintf(wcmd, wn, "mgfe_cli words %u %u %s \"%s\" --enc %s --n %s --map %s --rule %s --max %u --letters %s --min %u "
             "--shuffles %u --seed %llu%s%s", g->p, g->k, irr, txt, enc_name(A->U.sym.kind), nopt, map_name(A->U.set.map), rule, cap,
             lets, A->U.set.min_word_len, A->U.set.shuffles, (unsigned long long)A->U.set.sample_seed, lang,
             C->start_index ? " --back" : "");
}

void pn_tab_export(app *A, const pn_subject *S)
{
    ui_ctx *ui = A->ui;
    const float s = A->dpi > 0.25f ? A->dpi : 1.0f;
    float wd[2];
    char path[1024];
    g_s = s;
    if (!need_ready(A, S, "Open a solar system to export it.")) return;
    wd[0] = roundf(230.0f * s);
    wd[1] = 0.0f;
    ui_heading(ui, "Files");
    ui_layout_row(ui, 2, wd, 0);
    if (ui_button(ui, "Export report (.txt)\xE2\x80\xA6")) {
        if (export_path(A, S, "txt", "Text (*.txt)\0*.txt\0All files\0*.*\0", "Export solar system report", path, sizeof path))
            export_result(A, universe_export_solar(&A->U, S->gi, S->si, path), "report", path);
    }
    ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Identity, chain status, every planet (row, det), the three streams in letters, word "
                                              "hits with planet:slot traceability, statistics and insights.");
    ui_layout_row(ui, 2, wd, 0);
    if (ui_button(ui, "Export planets (.csv)\xE2\x80\xA6")) {
        if (export_path(A, S, "csv", "CSV (*.csv)\0*.csv\0All files\0*.*\0", "Export planets as CSV", path, sizeof path))
            export_result(A, universe_export_planets_csv(&A->U, S->gi, S->si, path), "planet table", path);
    }
    ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "One line per planet: index, round, flags, row (canonical integers), det, letters of "
                                              "ROW / DET / MICRO.");
    ui_heading(ui, "Clipboard");
    ui_layout_row(ui, 2, wd, 0);
    if (ui_button(ui, "Copy streams to clipboard")) copy_streams(A, S->s);
    ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "ROW, DET and MICRO letters (%s), each with a header line.", letter_mode_name(A->U.set.letters));
    pn_row1(ui);
    if (A->hidden) ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "Script mode: files are written next to mgfe.exe (the program's folder).");
    if (ex_last[0]) {
        ui_spacing(ui, roundf(6.0f * s));
        ui_text_ex(ui, UI_FONT_SMALL, ex_last_col, "%s", ex_last);
    }
    ui_heading(ui, "Reproduce with the CLI");
    {
        const solar *so = S->s;
        const chain_t *C = &so->chain;
        static char cmd[4000], wcmd[4400];
        pn_cli_commands(A, S->g, so, cmd, sizeof cmd, wcmd, sizeof wcmd);
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_MONO, UI_COL_TEXT, "%s", cmd);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "prints the same status, symmetric copy, DET blocks and J, K%s.",
                   C->start_index ? " (with --back: the same root walk)" : "");
        ui_spacing(ui, roundf(4.0f * s));
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_MONO, UI_COL_TEXT, "%s", wcmd);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "the word hits and statistics of the Words tab (stream k uses the shuffle seed "
                   "%llu + k)%s%s", (unsigned long long)A->U.set.sample_seed,
                   ((A->U.set.lang_mask & (1u << LANG_USER)) && A->D && dict_size(A->D, LANG_USER))
                       ? "; add --dict FILE for the user word lists" : "",
                   C->start_index ? "; --back walks to the root first, so the streams start there as in the app" : "");
        {
            float wd2[2];
            wd2[0] = roundf(230.0f * s);
            wd2[1] = 0.0f;
            ui_layout_row(ui, 2, wd2, 0);
            if (ui_button(ui, "Copy both commands")) {
                static char both[8600];
                snprintf(both, sizeof both, "%s\n%s\n", cmd, wcmd);
                plat_clipboard_set(both);
                snprintf(ex_last, sizeof ex_last, "Copied the two mgfe_cli commands to the clipboard.");
                ex_last_col = UI_COL_GOOD;
            }
            {
                float x, y, ww;
                ui_reserve(ui, 0.0f, &x, &y, &ww);
            }
            pn_row1(ui);
        }
    }
}
