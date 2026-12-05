/* app_panels_left.c - the left panel (APP.md 1.3 and 1.5). Owner: app-panels.
 *   universe level : galaxy browser - filter box, all / computed / custom, every galaxy sorted by q with its name,
 *                    q, IRR count (exact or 10^x), state and outcome counts once computed.
 *   galaxy / solar : the galaxy's solar systems (virtual list: label, polynomial, outcome "ring 1,380" /
 *                    "blocked 6" / "capped ..."), sortable by label / outcome / length, filter rings / blocked /
 *                    capped; the IRR count and sampling note; universe_galaxy_insights in the Insights tab.
 * Click selects, double-click opens (app_select_* / app_open_*). Index arrays are rebuilt only when their key
 * (universe version, galaxy list_version, sort, filter) changes. */
#include "app_panels_int.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float g_s = 1.0f;

static float minf_local(float a, float b) { return a < b ? a : b; }

/* ======================================================================================= galaxy browser === */
static struct {
    char      filter[64];
    int       show;                 /* 0 all, 1 computed, 2 custom */
    uint32_t *sorted;  uint32_t n_sorted, cap_sorted;  /* every galaxy, by q */
    uint32_t *idx;     uint32_t n_idx, cap_idx;        /* filtered view (galaxies that hold the row only) */
    const galaxy *base; uint32_t ver, ng;              /* key of `sorted` */
    uint64_t  fkey;                                    /* key of `idx` */
    uint64_t  frame;
    uint32_t  last_sel;                                /* auto-scroll when the selection changes elsewhere */
    uint32_t  n_computed, n_custom;
    uint32_t  n_hidden_match;                          /* hidden galaxies the filter matches (M44, F27) */
    uint32_t  hidden_match_gi;                         /* the first of them */
} GB = { "", 0, NULL, 0, 0, NULL, 0, 0, NULL, UINT32_MAX, 0, 0, 0, PN_NONE, 0, 0, 0, PN_NONE };

static const galaxy *g_sort_base;
static int cmp_galaxy_q(const void *a, const void *b)
{
    const galaxy *x = &g_sort_base[*(const uint32_t *)a], *y = &g_sort_base[*(const uint32_t *)b];
    if (x->log2q != y->log2q) return x->log2q < y->log2q ? -1 : 1;
    if (x->p != y->p) return x->p < y->p ? -1 : 1;
    return x->k < y->k ? -1 : x->k > y->k ? 1 : 0;
}

static bool grow_u32(uint32_t **p, uint32_t *cap, uint32_t need)
{
    uint32_t c;
    uint32_t *q;
    if (need <= *cap && *p) return true;
    c = *cap ? *cap : 256u;
    while (c < need) c *= 2u;
    q = (uint32_t *)realloc(*p, sizeof(uint32_t) * c);
    if (!q) return false;
    *p = q;
    *cap = c;
    return true;
}

static void lower_nospace(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    for (; s && *s && o + 1 < cap; s++)
        if (*s != ' ' && *s != '\t') out[o++] = (char)tolower((unsigned char)*s);
    out[o] = '\0';
}

static bool galaxy_matches(const galaxy *g, const char *q, bool q_digits, uint64_t q_val)
{
    char nm[64], qs[32];
    if (!q[0]) return true;
    lower_nospace(g->name, nm, sizeof nm);
    if (strstr(nm, q)) return true;
    if (q_digits) {
        if (g->p == q_val) return true;
        if (g->q) {
            snprintf(qs, sizeof qs, "%llu", (unsigned long long)g->q);
            if (!strcmp(qs, q)) return true;
        }
    }
    return false;
}

static void galaxy_index_update(app *A)
{
    const universe *uv = &A->U;
    char q[64];
    uint64_t key, qv = 0;
    bool digits = true;
    uint32_t i;
    if (GB.base != uv->g || GB.ver != uv->version || GB.ng != uv->ng) {
        if (!grow_u32(&GB.sorted, &GB.cap_sorted, uv->ng ? uv->ng : 1u)) { GB.n_sorted = 0; return; }
        for (i = 0; i < uv->ng; i++) GB.sorted[i] = i;
        g_sort_base = uv->g;
        qsort(GB.sorted, uv->ng, sizeof(uint32_t), cmp_galaxy_q);
        GB.n_sorted = uv->ng;
        GB.base = uv->g;
        GB.ver = uv->version;
        GB.ng = uv->ng;
        GB.fkey = 0;
    }
    lower_nospace(GB.filter, q, sizeof q);
    {
        const char *c;
        if (!q[0]) digits = false;
        for (c = q; *c; c++) {
            if (*c < '0' || *c > '9') { digits = false; break; }
            if (qv < 1000000000000000000ull) qv = qv * 10u + (uint64_t)(*c - '0');
        }
    }
    key = 0xCBF29CE484222325ull;
    for (i = 0; q[i]; i++) key = gfx_hash_mix(key, (unsigned char)q[i]);
    key = gfx_hash_mix(key, (uint64_t)GB.show + 1u);
    key = gfx_hash_mix(key, (uint64_t)GB.ver + ((uint64_t)GB.ng << 32));
    key = gfx_hash_mix(key, (uint64_t)uv->vis_version + ((uint64_t)uv->explode_gen << 32));   /* hidden flags (B3.2) */
    /* states change while galaxies compute: refresh the counts (and the "computed" view) every 15 frames; the arrays
     * are already sized, so this never allocates */
    if (GB.fkey == key && !(A->frame != GB.frame && A->frame % 15u == 0u)) return;
    GB.frame = A->frame;
    GB.fkey = key;
    if (!grow_u32(&GB.idx, &GB.cap_idx, GB.n_sorted ? GB.n_sorted : 1u)) { GB.n_idx = 0; return; }
    GB.n_idx = 0;
    GB.n_computed = GB.n_custom = 0;
    GB.n_hidden_match = 0;
    GB.hidden_match_gi = PN_NONE;
    for (i = 0; i < GB.n_sorted; i++) {
        const galaxy *g = &uv->g[GB.sorted[i]];
        /* a released listing (universe_release_listings) keeps its counts: still computed */
        const bool computed = (g->solars != NULL || g->released != NULL) && g->summaries_done > 0;
        if (g->hidden) {
            /* a galaxy that cannot hold the row is never listed; a filter that matches only such galaxies says so (F27) */
            if (q[0] && galaxy_matches(g, q, digits, qv)) {
                if (GB.hidden_match_gi == PN_NONE) GB.hidden_match_gi = GB.sorted[i];
                GB.n_hidden_match++;
            }
            continue;
        }
        if (computed) GB.n_computed++;
        if (g->custom) GB.n_custom++;
        if (GB.show == 1 && !computed) continue;
        if (GB.show == 2 && !g->custom) continue;
        if (!galaxy_matches(g, q, digits, qv)) continue;
        GB.idx[GB.n_idx++] = GB.sorted[i];
    }
}

static void galaxy_row(void *user, ui_ctx *ui, uint32_t row, float x, float y, float w, float h, bool hov, bool sel)
{
    app *A = (app *)user;
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_UI), lhs = ui_font_height(ui, UI_FONT_SMALL);
    const galaxy *g;
    char q[48], cnt[48], t[160], a[24];
    float tx, ty1, ty2, cx, sw;
    uint32_t scol;
    const char *st;
    (void)hov; (void)sel;
    if (row >= GB.n_idx) return;
    g = &A->U.g[GB.idx[row]];
    ty1 = y + roundf((h - lh - lhs) * 0.5f);
    ty2 = ty1 + lh;
    /* colour swatch (galaxy hue by p, saturation by k: SPEC 10): an 8 px square (console theme) */
    {
        const float d = roundf(8.0f * s);
        ui_draw_rect(ui, x + roundf(12.0f * s) - roundf(d * 0.5f), ty1 + roundf((lh - d) * 0.5f), d, d, pn_srgb(g->color));
    }
    tx = x + roundf(24.0f * s);
    st = pn_galaxy_state_word(g, &scol);
    sw = st[0] ? pn_tw(ui, UI_FONT_SMALL, st) : 0.0f;
    pn_text_fit(ui, UI_FONT_UI, tx, ty1, w - (tx - x) - sw - roundf(16.0f * s), g->custom ? UI_COL_GOLD : UI_COL_TEXT, g->name);
    if (st[0]) {
        if (g->state == GS_COMPUTING && g->n_solar) {
            snprintf(t, sizeof t, "%u%%", (unsigned)(100.0 * (double)g->summaries_done / (double)g->n_solar));
            pn_text_fit_right(ui, UI_FONT_SMALL, x + w - roundf(8.0f * s), ty1 + roundf((lh - lhs) * 0.5f), roundf(80.0f * s), scol, t);
        } else {
            pn_text_fit_right(ui, UI_FONT_SMALL, x + w - roundf(8.0f * s), ty1 + roundf((lh - lhs) * 0.5f), roundf(90.0f * s), scol, st);
        }
    }
    /* second line: q, IRR count, outcome counts. Every count keeps its word: when the line is too long the labels
       give way first (q, then the IRR count: the name says q and the panel the IRRs), never a number or its unit
       (a cut "2,03..." or a bare "2,031" read like another value) */
    pn_q_text(g, q, sizeof q);
    pn_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);
    {
        struct { uint32_t n; uint32_t col; const char *w; } P[3];
        char head[3][96], part[3][48];
        float pw[3] = { 0.0f, 0.0f, 0.0f }, outw = 0.0f;
        const float avail = w - (tx - x) - roundf(8.0f * s);
        int np = 0, i, form;
        if (g->k == 1) {
            snprintf(head[0], sizeof head[0], "q %s \xC2\xB7 prime field", q);
            snprintf(head[1], sizeof head[1], "prime field");
        } else {
            snprintf(head[0], sizeof head[0], "q %s \xC2\xB7 %s %s", q, cnt, g->irr_exact_valid && g->irr_exact == 1 ? "IRR" : "IRRs");
            snprintf(head[1], sizeof head[1], "%s %s", cnt, g->irr_exact_valid && g->irr_exact == 1 ? "IRR" : "IRRs");
        }
        head[2][0] = '\0';
        if ((g->solars || g->released) && g->summaries_done) {
            const bool fixed = g->n_loops && g->n_fixed == g->n_loops;      /* every ring a fixed point (SPEC 3.2) */
            P[0].n = g->n_loops;   P[0].col = UI_COL_RING;
            P[0].w = fixed ? (g->n_loops == 1 ? "fixed point" : "fixed points") : (g->n_loops == 1 ? "ring" : "rings");
            P[1].n = g->n_blocked; P[1].col = UI_COL_BLOCKED; P[1].w = "blocked";
            P[2].n = g->n_capped;  P[2].col = UI_COL_CAPPED;  P[2].w = "capped";
            for (i = 0; i < 3; i++) {
                if (!P[i].n && i == 2) continue;
                pn_u64(P[i].n, a, sizeof a);
                snprintf(part[np], sizeof part[np], "%s%s %s", np ? " \xC2\xB7 " : "", a, P[i].w);
                P[np] = P[i];
                pw[np] = pn_tw(ui, UI_FONT_SMALL, part[np]);
                outw += pw[np];
                np++;
            }
        }
        /* the longest form whose head and outcomes fit; the outcomes alone as the last resort */
        for (form = 0; form < 2; form++)
            if (pn_tw(ui, UI_FONT_SMALL, head[form]) + (np ? pn_tw(ui, UI_FONT_SMALL, " \xC2\xB7 ") + outw : 0.0f) <= avail) break;
        cx = tx;
        if (form < 2 || !np) {
            cx += pn_text_fit(ui, UI_FONT_SMALL, cx, ty2, avail, UI_COL_DIM, head[form < 2 ? form : 1]);
            if (np) cx += pn_text_fit(ui, UI_FONT_SMALL, cx, ty2, x + w - roundf(8.0f * s) - cx, UI_COL_DIM, " \xC2\xB7 ");
        }
        for (i = 0; i < np; i++) {
            if (cx + pw[i] > x + w - roundf(8.0f * s) + 0.5f) break;          /* whole parts only */
            cx += pn_text_fit(ui, UI_FONT_SMALL, cx, ty2, x + w - roundf(8.0f * s) - cx, P[i].col, part[i]);
        }
    }
}

static void galaxy_browser(app *A, const pn_layout *L)
{
    ui_ctx *ui = A->ui;
    const universe *uv = &A->U;
    char title[96], a[32], b[32], c[32];
    float x = L->left_x, y = L->top, w = L->left_w, h = L->bottom - L->top;
    uint32_t sel = PN_NONE, sel_row = UINT32_MAX, i;
    int r;
    /* M17: the galaxies that hold the row, of all */
    pn_u64(uv->ng, a, sizeof a);
    if (uv->n_visible < uv->ng) {
        pn_u64(uv->n_visible, b, sizeof b);
        snprintf(title, sizeof title, "Galaxies \xC2\xB7 %s of %s fields", b, a);
    } else snprintf(title, sizeof title, "Galaxies \xC2\xB7 %s fields", a);
    if (ui_text_width(ui, UI_FONT_LABEL, title) > w - roundf(50.0f * L->s)) {
        /* a narrow title bar (1280 x 720): the word "fields" goes before the numbers are cut */
        const size_t tl = strlen(title);
        if (tl > 7 && strcmp(title + tl - 7, " fields") == 0) title[tl - 7] = '\0';
    }
    if (!ui_panel_begin(ui, "##left_galaxies", &x, &y, w, h, title, 0, NULL)) return;
    galaxy_index_update(A);
    pn_row1(ui);
    if (ui_input_text(ui, "Filter: GF(2^8), 2^8, 256, 3301\xE2\x80\xA6##gfilter", GB.filter, sizeof GB.filter, 0)) GB.fkey = 0;
    pn_tooltip_last(ui, "Part of a name (GF(2^8), 2^8), a field size q (256) or a characteristic p (3301)");
    {
        static const char *shows[3] = { "all fields", "computed only", "added (custom)" };
        float wd[2];
        int prev = GB.show;
        wd[0] = roundf(56.0f * L->s);
        wd[1] = 0.0f;
        ui_layout_row(ui, 2, wd, 0);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Show");
        ui_combo(ui, "##gshow", &GB.show, shows, 3);
        pn_tooltip_last(ui, "computed: galaxies whose solar systems have been summarised \xC2\xB7 added: fields you added "
                            "(Settings \xE2\x86\x92 Add field GF(p^k))");
        if (prev != GB.show) GB.fkey = 0;
        pn_row1(ui);
    }
    pn_u64(GB.n_idx, a, sizeof a);
    pn_u64(GB.n_computed, b, sizeof b);
    pn_u64(uv->set.max_q, c, sizeof c);
    pn_row1(ui);                                              /* wraps in a narrow panel (with added fields at 1280) */
    ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "%s shown \xC2\xB7 q \xE2\x89\xA4 %s%s \xC2\xB7 %s computed", a, c,
               GB.n_custom ? " + added" : "", b);
    pn_tooltip_last(ui, "Sorted by field size q. The default universe holds every prime power q up to the limit in Settings; the "
                        "fields that cannot hold your row are hidden.");
    if (uv->n_visible == 0) {
        /* M19: the empty state (the seed panel offers the ways out) */
        char mx[32];
        snprintf(mx, sizeof mx, "%llu", (unsigned long long)uv->row.max_sym);
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "No galaxy in this universe can hold your row (largest %s): the seed panel offers a "
                   "larger universe or a new field.", mx);
        ui_panel_end(ui);
        return;
    }
    if (uv->n_visible < uv->ng) {
        /* M18: how many are hidden and why (q <= the largest number) */
        char hn[32], mx[32];
        pn_u64(uv->ng - uv->n_visible, hn, sizeof hn);
        snprintf(mx, sizeof mx, "%llu", (unsigned long long)uv->row.max_sym);
        pn_row1(ui);
        if (uv->set.map == MAP_SPREAD)
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "%s hidden: with the spread mapping a field needs p > %s.", hn, mx);
        else
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "%s hidden: no field with q \xE2\x89\xA4 %s can hold %s.", hn, mx, mx);
    }

    if (A->sel_kind == PICK_GALAXY && A->sel_gi < uv->ng) sel = A->sel_gi;
    else if (A->level >= VIEW_GALAXY && A->gi < uv->ng) sel = A->gi;
    if (sel != PN_NONE)
        for (i = 0; i < GB.n_idx; i++) if (GB.idx[i] == sel) { sel_row = i; break; }
    if (sel != GB.last_sel && sel_row != UINT32_MAX) ui_list_scroll_to(ui, "##glist", sel_row);
    GB.last_sel = sel;
    if (!GB.n_idx) {
        /* nothing listed: say why ABOVE the (empty) list - the list fills the rest of the panel, so a line drawn after it
           fell below the panel and was never seen */
        pn_row1(ui);
        if (GB.n_hidden_match == 1 && GB.hidden_match_gi < uv->ng) {
            /* M44 (F27): the filter matches a galaxy that cannot hold the row */
            char why[200];
            app_hidden_reason(A, GB.hidden_match_gi, why, sizeof why);
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "%s matches but is hidden: %s.", uv->g[GB.hidden_match_gi].name, why);
        } else if (GB.n_hidden_match > 1) {
            char hn[32];
            pn_u64(GB.n_hidden_match, hn, sizeof hn);
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "%s galaxies match but are hidden: none can hold your row's largest number %llu.", hn,
                       (unsigned long long)uv->row.max_sym);
        } else {
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "No galaxy matches. Fields outside the range can be added: Settings \xE2\x86\x92 Add field.");
        }
    }
    {
        const float row_h = ui_font_height(ui, UI_FONT_UI) + ui_font_height(ui, UI_FONT_SMALL) + roundf(10.0f * L->s);
        r = ui_list(ui, "##glist", GB.n_idx, row_h, 0, sel_row, galaxy_row, A);
    }
    if (r >= 0 && (uint32_t)r < GB.n_idx) {
        uint32_t gi = GB.idx[r];
        GB.last_sel = gi;
        if (A->in.mdouble[0]) app_open_galaxy(A, gi, false);   /* this frame's input: real or a script's dblclick */
        else app_select_galaxy(A, gi);
    }
    ui_panel_end(ui);
}

/* ======================================================================================== solar browser === */
static struct {
    int       filter;               /* 0 all, 1 rings, 2 blocked, 3 capped */
    int       sort;                 /* 0 label, 1 outcome, 2 length */
    int       tab;                  /* 0 solar systems, 1 insights */
    uint32_t *idx; uint32_t n, cap;
    const solar *base; uint32_t gi, lver, nsol; int kfilter, ksort;
    uint32_t  last_sel;
    insights  ins;                  /* universe_galaxy_insights (allocation reused) */
    uint32_t  ins_gi, ins_lver, ins_uver; const solar *ins_base;
    uint64_t  ins_frame;
} SB = { 0, 0, 0, NULL, 0, 0, NULL, PN_NONE, 0, 0, -1, -1, PN_NONE, { NULL, 0, 0 }, PN_NONE, 0, 0, NULL, 0 };

static const solar *g_sbase;
static int outcome_class(const solar *s)
{
    switch (pn_solar_status(s)) {
    case CH_LOOP: return 0;
    case CH_BLOCKED: case CH_BLOCKED_ZERO: return 1;
    case CH_CAPPED: return 2;
    default: return 3;
    }
}
static int cmp_solar_outcome(const void *a, const void *b)
{
    const uint32_t i = *(const uint32_t *)a, j = *(const uint32_t *)b;
    const solar *x = &g_sbase[i], *y = &g_sbase[j];
    int cx = outcome_class(x), cy = outcome_class(y);
    uint32_t px, py;
    if (cx != cy) return cx < cy ? -1 : 1;
    px = pn_solar_planets(x);
    py = pn_solar_planets(y);
    if (px != py) return px > py ? -1 : 1;
    return i < j ? -1 : i > j ? 1 : 0;
}
static int cmp_solar_length(const void *a, const void *b)
{
    const uint32_t i = *(const uint32_t *)a, j = *(const uint32_t *)b;
    uint32_t px = pn_solar_planets(&g_sbase[i]), py = pn_solar_planets(&g_sbase[j]);
    if (px != py) return px > py ? -1 : 1;
    return i < j ? -1 : i > j ? 1 : 0;
}

static void solar_index_update(const galaxy *g, uint32_t gi)
{
    uint32_t i;
    if (SB.base == g->solars && SB.gi == gi && SB.lver == g->list_version && SB.nsol == g->n_solar && SB.kfilter == SB.filter &&
        SB.ksort == SB.sort)
        return;
    SB.base = g->solars;
    SB.gi = gi;
    SB.lver = g->list_version;
    SB.nsol = g->n_solar;
    SB.kfilter = SB.filter;
    SB.ksort = SB.sort;
    SB.n = 0;
    if (!g->solars || !g->n_solar || !grow_u32(&SB.idx, &SB.cap, g->n_solar)) return;
    for (i = 0; i < g->n_solar; i++) {
        const int c = outcome_class(&g->solars[i]);
        if (SB.filter == 1 && c != 0) continue;
        if (SB.filter == 2 && c != 1) continue;
        if (SB.filter == 3 && c != 2) continue;
        SB.idx[SB.n++] = i;
    }
    g_sbase = g->solars;
    if (SB.sort == 1) qsort(SB.idx, SB.n, sizeof(uint32_t), cmp_solar_outcome);
    else if (SB.sort == 2) qsort(SB.idx, SB.n, sizeof(uint32_t), cmp_solar_length);
}

static void solar_row(void *user, ui_ctx *ui, uint32_t row, float x, float y, float w, float h, bool hov, bool sel)
{
    app *A = (app *)user;
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_MONO), lhs = ui_font_height(ui, UI_FONT_SMALL);
    const galaxy *g;
    const solar *so;
    char out[64];
    uint32_t col;
    float tx, ty1, ty2, ow;
    (void)hov; (void)sel;
    if (row >= SB.n || SB.gi >= A->U.ng) return;
    g = &A->U.g[SB.gi];
    if (!g->solars || SB.idx[row] >= g->n_solar) return;
    so = &g->solars[SB.idx[row]];
    ty1 = y + roundf((h - lh - lhs) * 0.5f);
    ty2 = ty1 + lh;
    col = pn_solar_outcome(so, out, sizeof out);
    {
        /* the outcome as an 8 px square (console theme); an opened (computed) solar system wears a frame around it */
        const float d = roundf(8.0f * s), cx = x + roundf(12.0f * s), cy = ty1 + roundf(lh * 0.5f);
        ui_draw_rect(ui, cx - roundf(d * 0.5f), cy - roundf(d * 0.5f), d, d, col);
        if (so->state == SS_READY) ui_draw_rect_outline(ui, cx - roundf(7.0f * s), cy - roundf(7.0f * s), roundf(14.0f * s), roundf(14.0f * s), 1.0f, col);
    }
    tx = x + roundf(24.0f * s);
    ow = pn_tw(ui, UI_FONT_UI, out);
    /* the outcome keeps its whole number: the label gives way (a cut "capped 2,03..." read like another value) */
    pn_text_fit_right(ui, UI_FONT_UI, x + w - roundf(8.0f * s), ty1, w * 0.62f, col, out);
    {
        /* odd p: a bare integer code ("34" beside "ring 380") read like a count, so the list shows the name the stars
           and the breadcrumb use (the polynomial when it is short, else "c" + code) and the code below it */
        char nm[96], second[200];
        pn_solar_name(g, so, nm, sizeof nm);
        if (strcmp(nm, so->label) != 0 && g->k > 1 && nm[0] != 'c') snprintf(second, sizeof second, "code %s", so->label);
        else snprintf(second, sizeof second, "%s", so->form);
        pn_text_fit(ui, UI_FONT_MONO, tx, ty1 + 1.0f, w - (tx - x) - minf_local(ow, w * 0.62f) - roundf(16.0f * s), UI_COL_TEXT, nm);
        pn_text_fit(ui, UI_FONT_SMALL, tx, ty2, w - (tx - x) - roundf(8.0f * s), UI_COL_DIM, second);
    }
}

static void galaxy_insights_update(app *A, uint32_t gi)
{
    const galaxy *g = &A->U.g[gi];
    if (SB.ins_gi == gi && SB.ins_lver == g->list_version && SB.ins_uver == A->U.version && SB.ins_base == g->solars &&
        A->frame - SB.ins_frame < 120u)
        return;
    universe_galaxy_insights(&A->U, gi, &SB.ins);
    SB.ins_gi = gi;
    SB.ins_lver = g->list_version;
    SB.ins_uver = A->U.version;
    SB.ins_base = g->solars;
    SB.ins_frame = A->frame;
}

static void insights_list(ui_ctx *ui, const insights *I)
{
    size_t i;
    for (i = 0; i < I->n; i++) {
        const insight *x = &I->v[i];
        uint32_t dot = x->level == INS_STRIKING ? UI_COL_GOLD : x->level == INS_NOTABLE ? UI_COL_ACCENT : UI_COL_DIM;
        uint32_t col = x->kind == INSK_NUMEROLOGY ? UI_COL_WARN : (x->level == INS_INFO ? UI_COL_TEXT : UI_COL_TEXT);
        pn_bullet(ui, dot, UI_FONT_UI, col, "%s", x->text);
        ui_spacing(ui, (float)roundf(2.0f * g_s));
    }
}

static void solar_browser(app *A, const pn_layout *L)
{
    ui_ctx *ui = A->ui;
    const universe *uv = &A->U;
    const uint32_t gi = A->gi;
    const galaxy *g = &uv->g[gi];
    char title[96], cnt[48], a[32], b[32], t[256];
    float x = L->left_x, y = L->top, w = L->left_w, h = L->bottom - L->top;
    uint32_t flags = SB.tab == 1 ? UI_PANEL_SCROLL : 0u;
    static const char *tabs_names[2];
    static char tab1[32];
    pn_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);
    snprintf(title, sizeof title, "%s \xC2\xB7 solar systems", g->name);
    if (!ui_panel_begin(ui, "##left_solars", &x, &y, w, h, title, flags, NULL)) return;
    galaxy_insights_update(A, gi);
    pn_row1(ui);

    /* IRR count and sampling note */
    if (g->k == 1) {
        snprintf(t, sizeof t, "A prime field: one solar system, the integers mod %u (SPEC 1.2).", g->p);
    } else if (g->solars && g->sampled) {
        pn_u64(g->n_solar, a, sizeof a);
        snprintf(t, sizeof t, "Deterministic sample of %s out of %s irreducible polynomials (seed %llu, SPEC 8.2).", a, cnt,
                 (unsigned long long)uv->set.sample_seed);
    } else if (g->irr_exact_valid && g->irr_exact > uv->set.enum_limit && !g->solars) {
        pn_u64(uv->set.sample_count, a, sizeof a);
        snprintf(t, sizeof t, "%s irreducible polynomials of degree %u over GF(%u): opening samples %s of them.", cnt, g->k, g->p, a);
    } else if (!g->irr_exact_valid && !g->solars) {
        pn_u64(uv->set.sample_count, a, sizeof a);
        snprintf(t, sizeof t, "%s irreducible polynomials (log10 N = %.4f): opening samples %s of them.", cnt, g->irr_log10, a);
    } else if (g->irr_exact_valid && g->irr_exact == 1) {
        snprintf(t, sizeof t, "1 irreducible polynomial of degree %u over GF(%u).", g->k, g->p);
    } else {
        snprintf(t, sizeof t, "%s irreducible polynomials of degree %u over GF(%u), all listed in code order.", cnt, g->k, g->p);
    }
    ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "%s", t);

    /* M24: literal numbers all below p are constants of GF(p): every solar system runs one chain (SPEC 2.6) */
    if (uv->set.map == MAP_DIRECT && g->k > 1 && uv->row.max_sym < (uint64_t)g->p) {
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Your numbers are constants of GF(%u) here: every solar system runs the same chain "
                   "(one chain is computed, SPEC 2.6).", g->p);
    }

    if (!g->solars || !g->n_solar) {
        uint32_t scol;
        const char *st = pn_galaxy_state_word(g, &scol);
        ui_spacing(ui, roundf(4.0f * L->s));
        if (g->state == GS_LISTING) ui_text_ex(ui, UI_FONT_UI, UI_COL_ACCENT, "Listing the solar systems\xE2\x80\xA6");
        else if (g->state == GS_ERROR) ui_text_ex(ui, UI_FONT_UI, UI_COL_BAD, "Error: %s", g->error);
        else {
            if (st[0] || g->error[0]) ui_text_ex(ui, UI_FONT_SMALL, scol, "%s%s%s", st, g->error[0] ? ": " : "", g->error);
            if (ui_button(ui, "Open galaxy")) app_open_galaxy(A, gi, false);
            pn_tooltip_last(ui, "List the solar systems and compute every chain summary (asks first when the estimate is long)");
        }
        ui_heading(ui, "Insights");
        insights_list(ui, &SB.ins);
        ui_panel_end(ui);
        return;
    }
    if (g->state == GS_IDLE || (g->state == GS_PARTIAL && g->summaries_done < g->n_solar)) {
        /* listed, nothing (or not everything) computed for this row: after a row change the summaries are recomputed by
           themselves when that is light; this button asks first when it is heavy (design B5.4, M39) */
        float bw[2];
        bw[0] = roundf(pn_tw(ui, UI_FONT_UI, "Compute for this row") + 24.0f * L->s);
        bw[1] = 0.0f;
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "%s", g->state == GS_IDLE ? "Listed: not computed for this row."
                                                                             : "Partly computed: the rest is not computed yet.");
        ui_layout_row(ui, 2, bw, 0);
        if (ui_button_ex(ui, g->state == GS_IDLE ? "Compute for this row" : "Resume", UI_COL_TEXT, !g->hidden))
            app_recompute_galaxy(A, gi, AC_RECOMPUTE_ASK);
        pn_tooltip_last(ui, "Compute the chain summary of every listed solar system (asks first when the estimate is long)");
        {
            float sx, sy, sw;
            ui_reserve(ui, 0.0f, &sx, &sy, &sw);
        }
        pn_row1(ui);
    }

    /* state and outcome bar */
    {
        uint32_t scol;
        const char *st = pn_galaxy_state_word(g, &scol);
        double v[4];
        uint32_t cols[4];
        uint32_t notdone = g->n_solar > g->summaries_done ? g->n_solar - g->summaries_done : 0u;
        pn_u64(g->summaries_done, a, sizeof a);
        pn_u64(g->n_solar, b, sizeof b);
        if (g->state == GS_COMPLETE || g->state == GS_PARTIAL) {
            char sec[32];
            pn_secs(g->compute_seconds, sec, sizeof sec);
            snprintf(t, sizeof t, "%s \xC2\xB7 %s / %s summarised \xC2\xB7 %s \xC2\xB7 %s", st, a, b,
                     g->device_used == BATCH_GPU ? "GPU" : "CPU", sec);
        } else
            snprintf(t, sizeof t, "%s%s%s / %s summarised", st, st[0] ? " \xC2\xB7 " : "", a, b);
        ui_text_ex(ui, UI_FONT_SMALL, scol, "%s", t);
        v[0] = g->n_loops; v[1] = g->n_blocked; v[2] = g->n_capped; v[3] = (double)notdone + g->n_other;
        cols[0] = UI_COL_RING; cols[1] = UI_COL_BLOCKED; cols[2] = UI_COL_CAPPED; cols[3] = UI_RGBA(130, 130, 130, 90);
        pn_stack_bar(ui, roundf(8.0f * L->s), v, cols, 4);
        {
            char t1[96], t2[32], t3[32], t4[32];
            pn_rings_text(g, t1, sizeof t1);
            pn_u64(g->n_blocked, t2, sizeof t2);
            pn_u64(g->n_capped, t3, sizeof t3);
            pn_u64((uint64_t)notdone + g->n_other, t4, sizeof t4);
            pn_tooltip_last(ui, "%s (blue-white), %s blocked (orange-red), %s capped (violet), %s not computed (grey)", t1, t2, t3, t4);
        }
        {
            const char *labels[3];
            uint32_t colors[3];
            char l0[96], l1[40], l2[40];
            pn_rings_text(g, l0, sizeof l0);                 /* "64 fixed points" / "60 rings (4 fixed points)" (B9) */
            pn_u64(g->n_blocked, a, sizeof a); snprintf(l1, sizeof l1, "%s blocked", a);
            pn_u64(g->n_capped, a, sizeof a); snprintf(l2, sizeof l2, "%s capped", a);
            labels[0] = l0; labels[1] = l1; labels[2] = l2;
            colors[0] = UI_COL_RING; colors[1] = UI_COL_BLOCKED; colors[2] = UI_COL_CAPPED;
            {
                int c = pn_chips(ui, labels, colors, 3);
                if (c >= 0) { SB.filter = SB.filter == c + 1 ? 0 : c + 1; SB.tab = 0; }
            }
        }
    }

    snprintf(tab1, sizeof tab1, "Insights (%u)", (unsigned)SB.ins.n);
    tabs_names[0] = "Solar systems";
    tabs_names[1] = tab1;
    pn_row1(ui);
    ui_tabs(ui, "##lefttabs", tabs_names, 2, &SB.tab);

    if (SB.tab == 1) {
        ui_spacing(ui, roundf(2.0f * L->s));
        insights_list(ui, &SB.ins);
        ui_panel_end(ui);
        return;
    }

    /* filter and sort */
    {
        static const char *sorts[3] = { "by label", "by outcome", "by length" };
        static const char *filters[4] = { "all outcomes", "rings", "blocked", "capped" };
        ui_layout_row(ui, 2, NULL, 0);
        ui_combo(ui, "##sfilter", &SB.filter, filters, 4);
        pn_tooltip_last(ui, "Show only one outcome (the coloured chips above toggle it too)");
        ui_combo(ui, "##ssort", &SB.sort, sorts, 3);
        pn_tooltip_last(ui, "label = code order (SPEC 1.4); outcome = rings, blocked, capped, then by planet count; "
                            "length = planet count");
        pn_row1(ui);
    }
    solar_index_update(g, gi);
    {
        uint32_t sel = PN_NONE, sel_row = UINT32_MAX, i;
        int r;
        const float row_h = ui_font_height(ui, UI_FONT_MONO) + ui_font_height(ui, UI_FONT_SMALL) + roundf(10.0f * L->s);
        /* the highlighted row follows the selection, as in the galaxy list; the open solar system only when nothing
           of this galaxy is selected. (Highlighting the open one first made a click inside a solar system jump: the
           click selects its row, the next frame saw "another" row selected and scrolled to the open solar system,
           which in an order other than "by label" sits somewhere else in the list.) */
        if ((A->sel_kind == PICK_SOLAR || A->sel_kind == PICK_PLANET) && A->sel_gi == gi && A->sel_si < g->n_solar)
            sel = A->sel_si;
        else if (A->level == VIEW_SOLAR) sel = A->si;
        if (sel != PN_NONE)
            for (i = 0; i < SB.n; i++) if (SB.idx[i] == sel) { sel_row = i; break; }
        if (sel != SB.last_sel && sel_row != UINT32_MAX) ui_list_scroll_to(ui, "##slist", sel_row);
        SB.last_sel = sel;
        r = ui_list(ui, "##slist", SB.n, row_h, 0, sel_row, solar_row, A);
        if (r >= 0 && (uint32_t)r < SB.n) {
            const uint32_t si = SB.idx[r];
            SB.last_sel = si;
            if (A->in.mdouble[0]) app_open_solar(A, gi, si);   /* this frame's input: real or a script's dblclick */
            else app_select_solar(A, gi, si);
        }
        if (!SB.n) {
            pn_row1(ui);
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "No solar system with this outcome (yet).");
        }
    }
    ui_panel_end(ui);
}

void panels_left(app *A)
{
    pn_layout L;
    if (A->mode != APP_EXPLORE || !A->have_universe || !A->ui || !A->show_left_panel || !A->U.g) return;
    pn_layout_get(A, &L);
    g_s = L.s;
    if (A->level == VIEW_UNIVERSE || A->gi >= A->U.ng) galaxy_browser(A, &L);
    else solar_browser(A, &L);
}
