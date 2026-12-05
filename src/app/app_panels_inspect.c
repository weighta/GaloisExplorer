/* app_panels_inspect.c - the inspector panel (right side) and its Overview, Planet and Math tabs (APP.md 1.6-1.7).
 * Streams, Words and Export live in app_panels_streams.c. Owner: app-panels.
 *
 * The inspector follows the subject: the opened solar system (VIEW_SOLAR), the selected solar system of the focused
 * galaxy (VIEW_GALAXY), or the selected galaxy (VIEW_UNIVERSE). Tabs degrade gracefully when the solar system is
 * not computed yet. Every number is computed with the core functions mgfe_cli uses (chain, extrap, jk_compute,
 * insight_det_blocks) and printed in the same format (hex for p = 2, two digits per byte; decimal otherwise).
 * Per-planet data is cached by (solar, vis_version, count, planet, format) - no work per frame. */
#include "app_panels_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float g_s = 1.0f;

static float minf_(float a, float b) { return a < b ? a : b; }
static float maxf_(float a, float b) { return a > b ? a : b; }

/* ============================================================================================= frame === */
void panels_inspector(app *A)
{
    static const char *const names[TAB_COUNT] = { "Overview", "Streams", "Words", "Planet", "Math", "Export" };
    static const char *const ids[TAB_COUNT] = { "##insp_overview", "##insp_streams", "##insp_words", "##insp_planet",
                                                "##insp_math", "##insp_export" };
    ui_ctx *ui = A->ui;
    pn_layout L;
    pn_subject S;
    char title[160];
    float x, y, w, h;
    int tab;
    uint32_t flags;
    if (A->mode != APP_EXPLORE || !A->have_universe || !ui || !pn_inspector_shown(A)) return;
    pn_subject_get(A, &S);
    if (!S.g) return;
    pn_layout_get(A, &L);
    g_s = L.s;
    {
        /* a newly selected word hit (Words tab, search, script 'word') shows its stream in Streams and Words */
        static int last_ws = -1;
        static int32_t last_wh = -1;
        if ((A->word_stream != last_ws || A->word_hit != last_wh) && A->word_stream >= 0 && A->word_stream < XS_COUNT &&
            A->word_hit >= 0)
            pn_stream_tab = A->word_stream;
        last_ws = A->word_stream;
        last_wh = A->word_hit;
    }
    tab = (int)A->tab;
    if (tab < 0 || tab >= TAB_COUNT) tab = TAB_OVERVIEW;
    flags = (tab == TAB_STREAMS || tab == TAB_WORDS) ? 0u : UI_PANEL_SCROLL;
    if (S.s) snprintf(title, sizeof title, "%s \xC2\xB7 %s%s", S.s->label, S.g->name, S.focused ? "" : " (selected)");
    else snprintf(title, sizeof title, "%s%s", S.g->name, A->level == VIEW_UNIVERSE ? " (selected)" : "");
    x = L.insp_x;
    y = L.top;
    w = L.insp_w;
    h = L.bottom - L.top;
    if (!ui_panel_begin(ui, ids[tab], &x, &y, w, h, title, flags, NULL)) return;
    pn_row1(ui);
    if (ui_tabs(ui, "##itabs", names, TAB_COUNT, &tab)) A->tab = (inspector_tab)tab;
    ui_spacing(ui, roundf(2.0f * L.s));
    switch (tab) {
    case TAB_OVERVIEW: pn_tab_overview(A, &S); break;
    case TAB_STREAMS: pn_tab_streams(A, &S); break;
    case TAB_WORDS: pn_tab_words(A, &S); break;
    case TAB_PLANET: pn_tab_planet(A, &S); break;
    case TAB_MATH: pn_tab_math(A, &S); break;
    case TAB_EXPORT: pn_tab_export(A, &S); break;
    default: break;
    }
    pn_row1(ui);
    ui_panel_end(ui);
}

/* ======================================================================================== shared bits === */
static void field_title(const galaxy *g, char *buf, size_t n)
{
    char q[48];
    /* q and the modulus are math values: plain digits ("GF(9409)", "mod 70001"), so the alias reads like the galaxy names
       and can be pasted into the filter or the search; a separator inside GF( ) reads like two arguments */
    if (g->k == 1) { snprintf(buf, n, "%s, the integers mod %u", g->name, g->p); return; }
    if (g->q) snprintf(buf, n, "%s = GF(%llu)", g->name, (unsigned long long)g->q);
    else { pn_q_text(g, q, sizeof q); snprintf(buf, n, "%s, q \xE2\x89\x88 %s", g->name, q); }
}

/* "fly" button in its own row; returns true when clicked */
static bool small_button(ui_ctx *ui, const char *label, float w, uint32_t col, bool enabled)
{
    float wd[2];
    bool r;
    wd[0] = w;
    wd[1] = 0.0f;
    ui_layout_row(ui, 2, wd, 0);
    r = ui_button_ex(ui, label, col, enabled);
    {
        float x, y, ww;
        ui_reserve(ui, 0.0f, &x, &y, &ww);
    }
    pn_row1(ui);
    return r;
}

/* the galaxy card shown when no solar system is the subject */
static void galaxy_overview(app *A, const galaxy *g, uint32_t gi)
{
    ui_ctx *ui = A->ui;
    const float kw = roundf(118.0f * g_s);
    char t[256], cnt[64], a[32], b[32];
    uint32_t scol;
    const char *st = pn_galaxy_state_word(g, &scol);
    ui_heading(ui, "Galaxy");
    field_title(g, t, sizeof t);
    pn_kv(ui, kw, "Field", UI_COL_TEXT, "%s", t);
    pn_kv(ui, kw, "Characteristic", UI_COL_TEXT, "p = %u, extension degree k = %u", g->p, g->k);
    pn_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);
    if (g->k == 1) pn_kv(ui, kw, "Solar systems", UI_COL_TEXT, "1 (prime field: the polynomial x, SPEC 1.2)");
    else pn_kv(ui, kw, "Solar systems", UI_COL_TEXT, "%s monic irreducible %s of degree %u over GF(%u)", cnt,
               (g->irr_exact_valid && g->irr_exact == 1) ? "polynomial" : "polynomials", g->k, g->p);
    pn_kv(ui, kw, "State", scol, "%s%s%s", st[0] ? st : "not opened", g->error[0] ? " \xC2\xB7 " : "", g->error);
    if ((g->solars || g->released) && g->summaries_done) {
        pn_u64(g->summaries_done, a, sizeof a);
        pn_u64(g->solars ? g->n_solar : g->n_released, b, sizeof b);     /* a released listing keeps its counts */
        pn_kv(ui, kw, "Summarised", UI_COL_TEXT, "%s of %s%s", a, b, g->sampled ? " (deterministic sample)" : "");
        {
            char o1[96], o2[32], o3[32];
            pn_rings_text(g, o1, sizeof o1);                 /* "64 fixed points" when every ring is one (B9) */
            pn_u64(g->n_blocked, o2, sizeof o2);
            pn_u64(g->n_capped, o3, sizeof o3);
            pn_kv(ui, kw, "Outcomes", UI_COL_TEXT, "%s \xC2\xB7 %s blocked \xC2\xB7 %s capped", o1, o2, o3);
        }
        if (g->identical && g->n_solar > 1)
            pn_kv(ui, kw, "", UI_COL_DIM, "every solar system runs the identical chain (your numbers lie in GF(%u), SPEC 2.6): one "
                  "chain was computed", g->p);
        pn_u64(g->planets_total, a, sizeof a);
        pn_kv(ui, kw, "Planets", UI_COL_TEXT, "%s in all chains (summaries)", a);
    }
    if (g->n_sub_of) {
        size_t used = 0;
        uint32_t i;
        t[0] = '\0';
        for (i = 0; i < g->n_sub_of && i < 8; i++) {
            if (g->sub_of[i] >= A->U.ng) continue;
            int wr = snprintf(t + used, sizeof t - used, "%s%s%s", used ? ", " : "", A->U.g[g->sub_of[i]].name,
                              A->U.g[g->sub_of[i]].hidden ? " (hidden)" : "");      /* B3.2: it cannot hold the row */
            if (wr < 0 || (size_t)wr >= sizeof t - used) break;
            used += (size_t)wr;
        }
        pn_kv(ui, kw, "Subfields", UI_COL_TEXT, "%s (filaments in the view)", t);
    }
    ui_spacing(ui, roundf(6.0f * g_s));
    if (A->level == VIEW_UNIVERSE) {
        if (small_button(ui, g->solars ? "Fly in" : "Open galaxy", roundf(150.0f * g_s), UI_COL_ACCENT, !g->hidden))
            app_open_galaxy(A, gi, false);
        pn_tooltip_last(ui, "Fly in and compute the chain summary of every solar system (asks first when it would take long)");
    } else if (universe_galaxy_listed(g) && g->state == GS_IDLE) {
        /* listed before a row change, nothing computed for this row: recompute in place (no flight; asks when heavy) */
        if (small_button(ui, "Compute", roundf(150.0f * g_s), UI_COL_ACCENT, !g->hidden)) app_recompute_galaxy(A, gi, AC_RECOMPUTE_ASK);
        pn_tooltip_last(ui, "Compute the chain summary of every listed solar system for this row (asks first when it would take long)");
    } else if (g->state == GS_PARTIAL) {
        if (small_button(ui, "Resume", roundf(150.0f * g_s), UI_COL_ACCENT, !g->hidden)) app_recompute_galaxy(A, gi, AC_RECOMPUTE_ASK);
    } else if (!g->solars || g->state == GS_IDLE) {
        if (small_button(ui, "Open galaxy", roundf(150.0f * g_s), UI_COL_ACCENT, !g->hidden)) app_open_galaxy(A, gi, false);
    }
    if (g->solars) {
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Select a solar system (a star, or a row of the list on the left) to inspect it; "
                                                  "double-click opens it.");
    }
}

/* DET block structure of a loop, cached per solar system (insight_det_blocks walks the chain) */
static struct {
    const solar *s; uint32_t ver, count;
    bool ok; uint32_t b; uint64_t per; gf_limb mu[GF_MAX_K];
} DB = { NULL, 0, 0, false, 0, 0, { 0 } };

static bool det_blocks(const solar *s, uint32_t *b, gf_limb **mu, uint64_t *per)
{
    if (DB.s != s || DB.ver != s->vis_version || DB.count != s->chain.count) {
        DB.s = s;
        DB.ver = s->vis_version;
        DB.count = s->chain.count;
        memset(DB.mu, 0, sizeof DB.mu);
        DB.ok = s->chain.status == CH_LOOP && insight_det_blocks(&s->chain, &DB.b, DB.mu, &DB.per);
    }
    *b = DB.b;
    *mu = DB.mu;
    *per = DB.per;
    return DB.ok;
}

static uint32_t first_zero_round(const chain_t *C)
{
    const uint32_t s0 = C->start_index;
    uint32_t i;
    for (i = s0 + 1; i < C->count; i++)
        if (C->flags[i] & PL_ZERO_INV) return i - s0;
    if (C->status == CH_LOOP && C->count > s0 && (C->flags[s0] & PL_ZERO_INV)) return C->loop_len;
    return 0;
}

/* one insight with an optional "Fly there" button on the right */
static void insight_row(app *A, const insight *x, bool has_planet)
{
    ui_ctx *ui = A->ui;
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_UI), ind = roundf(16.0f * s);
    const uint32_t dot = x->level == INS_STRIKING ? UI_COL_GOLD : x->level == INS_NOTABLE ? UI_COL_ACCENT : UI_COL_DIM;
    const uint32_t col = x->kind == INSK_NUMEROLOGY ? UI_COL_WARN : UI_COL_TEXT;
    float cw = pn_width(ui), bw = roundf(84.0f * s), tw, rx, ry, rw;
    int lines;
    if (!has_planet) {
        pn_bullet(ui, dot, UI_FONT_UI, col, "%s", x->text);
        if (x->kind == INSK_STATS && (strstr(x->text, "somewhat more hits than chance") || strstr(x->text, "more hits than chance (stat") ||
                                      strstr(x->text, "fewer hits than chance"))) {
            /* SPEC 7.4: about 5 % of random starts get a verdict other than chance (the look-elsewhere context) */
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "      about 1 stream in 20 gets a verdict other than chance by luck alone "
                                                      "(SPEC 7.4); the Words tab counts the streams open in this galaxy");
        }
        return;
    }
    {
        float wd[2];
        wd[0] = 0.0f;
        wd[1] = bw;
        tw = cw - bw - roundf(8.0f * s) - ind;
        lines = pn_wrap(ui, UI_FONT_UI, x->text, tw, false, 0, 0, 0);
        ui_layout_row(ui, 2, wd, 0);
        ui_reserve(ui, (float)(lines < 1 ? 1 : lines) * lh, &rx, &ry, &rw);
        {
            const float d = roundf(8.0f * s);                /* a square marker (console theme, F25) */
            ui_draw_rect(ui, rx + roundf(1.0f * s), ry + roundf((lh - d) * 0.5f), d, d, dot);
        }
        pn_wrap(ui, UI_FONT_UI, x->text, tw, true, rx + ind, ry, col);
        if (ui_button_ex(ui, "Fly there", UI_COL_ACCENT, true)) {
            A->tab = TAB_PLANET;
            app_select_planet(A, x->planet, true);
        }
        pn_row1(ui);
    }
}

/* ========================================================================================== overview === */
void pn_tab_overview(app *A, const pn_subject *S)
{
    ui_ctx *ui = A->ui;
    const float s = g_s, kw = roundf(118.0f * s);
    const galaxy *g = S->g;
    const solar *so = S->s;
    char t[640], a[48], b[48];
    if (!so) { galaxy_overview(A, g, S->gi); return; }

    ui_heading(ui, "Identity");
    field_title(g, t, sizeof t);
    pn_kv(ui, kw, "Field", UI_COL_TEXT, "%s \xC2\xB7 p = %u, k = %u", t, g->p, g->k);
    pn_kv_font(ui, kw, "Solar system", UI_FONT_MONO, UI_COL_TEXT, "%s", so->label);
    pn_kv(ui, kw, "IRR", UI_COL_TEXT, "%s", so->form);
    pn_kv(ui, kw, "Properties", UI_COL_TEXT, "%s \xC2\xB7 weight %u (nonzero coefficients)",
          so->primitive_known ? (so->primitive ? "primitive (x generates the multiplicative group)" : "not primitive")
                              : "primitive: unknown (q - 1 not factored)",
          so->weight);

    if (!S->ready) {
        uint32_t col = pn_solar_outcome(so, a, sizeof a);
        ui_heading(ui, "Chain");
        if (so->state == SS_COMPUTING) {
            pn_u64(so->progress, b, sizeof b);
            pn_kv(ui, kw, "State", UI_COL_ACCENT, "computing \xC2\xB7 %s planets so far", b);
        } else if (so->state == SS_ERROR) {
            pn_kv(ui, kw, "State", UI_COL_BAD, "error: %s", so->error);
        }
        if (so->summary_valid) {
            pn_kv(ui, kw, "Outcome", col, "%s (summary from the galaxy batch)", a);
            pn_u64(so->summary.zero_events, b, sizeof b);
            pn_kv(ui, kw, "Zero events", UI_COL_TEXT, "%s %s inverted a 0 (SPEC 3.4)", b,
                  pn_pl(so->summary.zero_events, "round", "rounds"));
        } else if (so->state != SS_COMPUTING) {
            pn_kv(ui, kw, "Outcome", PN_COL_NOTCOMP, "not computed yet");
        }
        ui_spacing(ui, roundf(6.0f * s));
        if (so->state != SS_COMPUTING) {
            if (small_button(ui, "Open solar system", roundf(170.0f * s), UI_COL_ACCENT, g->solars != NULL && g->state != GS_LISTING))
                app_open_solar(A, S->gi, S->si);
            pn_tooltip_last(ui, "Compute the full chain, the three streams, the word search and the insights, then fly in");
        }
        return;
    }

    {
        const chain_t *C = &so->chain;
        const gf_field *F = &so->F;
        const start_info *si = &so->sinfo;
        const int style = pn_style_for(F);
        const uint32_t n = C->n;
        char row[2048];

        /* ---- start ---- */
        ui_heading(ui, "Start");
        pn_row_text(F, chain_row(C, C->start_index), n, style, row, sizeof row);
        if (strlen(row) > 120) {
            /* large elements (GF_POLY digit lists): one short line per element, the full row in the tooltip */
            char shortrow[1024];
            size_t used = 0;
            uint32_t i;
            shortrow[0] = '\0';
            for (i = 0; i < n && used + 64 < sizeof shortrow; i++) {
                char e[256];
                int w;
                /* about 30 characters, cut after a whole coefficient ("232, 1..." read as a value 1) */
                pn_elem(F, chain_row(C, C->start_index) + (size_t)i * F->w, style, false, e, 31);
                w = snprintf(shortrow + used, sizeof shortrow - used, "%s%s", i ? "\n" : "", e);
                if (w < 0 || (size_t)w >= sizeof shortrow - used) break;
                used += (size_t)w;
            }
            pn_kv_font(ui, kw, "Row P_0", UI_FONT_MONO, UI_COL_TEXT, "%s", shortrow);
            pn_tooltip_last(ui, "%s", row);
        } else {
            pn_kv_font(ui, kw, "Row P_0", UI_FONT_MONO, UI_COL_TEXT, "%s", row);
        }
        if (A->U.set.map == MAP_AUTO) snprintf(a, sizeof a, "auto \xE2\x86\x92 %s", map_name(si->used));
        else snprintf(a, sizeof a, "%s", map_name(si->used));
        pn_kv(ui, kw, "Mapping", UI_COL_TEXT, "%u\xC3\x97%u circulant \xC2\xB7 map %s \xC2\xB7 %u symbol%s used (%s)", n, n, a,
              si->symbols_used, si->symbols_used == 1 ? "" : "s", enc_name(A->U.sym.kind));
        {
            const char *labels[6];
            uint32_t cols[6];
            int nc = 0;
            if (si->folded) { labels[nc] = "folded"; cols[nc++] = UI_COL_WARN; }
            if (si->summed) { labels[nc] = "summed"; cols[nc++] = UI_COL_WARN; }
            if (si->padded) { labels[nc] = "zero-padded"; cols[nc++] = UI_COL_DIM; }
            if (si->singular) { labels[nc] = "singular in every solar system"; cols[nc++] = UI_COL_BAD; }
            if (si->repaired) { labels[nc] = "repaired (spread)"; cols[nc++] = UI_COL_ACCENT; }
            if (nc) {
                pn_chips(ui, labels, cols, nc);
                pn_tooltip_last(ui, "folded: a symbol \xE2\x89\xA5 q (direct) or \xE2\x89\xA5 p (spread) was reduced \xC2\xB7 summed: more "
                                    "symbols than entries, added together \xC2\xB7 zero-padded: fewer symbols than entries \xC2\xB7 "
                                    "singular: a common factor with t^n - 1 makes the start singular under every IRR \xC2\xB7 "
                                    "repaired: spread changed one coefficient to avoid that (SPEC 2.3)");
            }
        }
        if (si->note[0]) pn_kv(ui, kw, "Note", UI_COL_DIM, "%s", si->note);
        if (A->U.sym.note[0]) pn_kv(ui, kw, "Input", UI_COL_DIM, "%s", A->U.sym.note);
        if (g->k == 1) {
            pn_kv(ui, kw, "Subfield", UI_COL_TEXT, "prime field: every element lies in GF(%u)", g->p);
        } else if (si->subfield_degree && si->subfield_degree < g->k) {
            pn_kv(ui, kw, "Subfield", UI_COL_WARN, "degree %u of %u: the start lies in GF(%u^%u), and the whole chain is confined "
                  "to it (proven, SPEC 1.8)%s", si->subfield_degree, g->k, g->p, si->subfield_degree,
                  si->subfield_degree == 1 ? "; every solar system of this galaxy runs the identical chain" : "");
        } else {
            pn_kv(ui, kw, "Subfield", UI_COL_TEXT, "degree %u of %u: the chain uses the whole field GF(%u^%u) (SPEC 1.8)",
                  si->subfield_degree, g->k, g->p, g->k);
        }

        /* ---- chain outcome ---- */
        ui_heading(ui, "Chain");
        {
            uint32_t col = pn_status_color((int)C->status);
            switch (C->status) {
            case CH_LOOP:
                pn_u64(C->loop_len, a, sizeof a);
                if (C->loop_len == 1) snprintf(t, sizeof t, "Fixed point: P_1 = P_0 (a ring of 1 planet)");   /* SPEC 3.2, B9 */
                else snprintf(t, sizeof t, "Ring of %s %s: P_%u = P_0", a, pn_pl(C->loop_len, "planet", "planets"), C->loop_len);
                break;
            case CH_BLOCKED:
                pn_u64(C->rounds, a, sizeof a);
                if (C->rounds == 0) snprintf(t, sizeof t, "Blocked after 0 rounds: the start itself is singular");
                else snprintf(t, sizeof t, "Blocked after %s %s: planet %s is singular (the dead planet)", a,
                              pn_pl(C->rounds, "round", "rounds"), a);
                break;
            case CH_BLOCKED_ZERO:
                pn_u64(C->rounds, a, sizeof a);
                pn_u64((uint64_t)C->rounds + 1u, b, sizeof b);
                snprintf(t, sizeof t, "Blocked (strict rule) after %s %s: the inverse in round %s contains a 0", a,
                         pn_pl(C->rounds, "round", "rounds"), b);
                break;
            case CH_CAPPED:
                pn_u64(C->count - C->start_index, a, sizeof a);
                snprintf(t, sizeof t, "Capped: unterminated within the limit of %s planets", a);
                break;
            case CH_CANCELLED:
                pn_u64(C->count, a, sizeof a);
                snprintf(t, sizeof t, "Cancelled after %s planets (partial chain; open it again to recompute)", a);
                break;
            default:
                snprintf(t, sizeof t, "%s", chain_status_name(C->status));
                break;
            }
            pn_kv_font(ui, kw, "Outcome", UI_FONT_LABEL, col, "%s", t);
            if (C->status == CH_LOOP && C->loop_len == 1 && A->U.set.map == MAP_DIRECT && A->U.sym.v && C->rule == RULE_INV) {
                /* why it is a fixed point, for the identity and the scalar rows (M10, M11: the words of the rule inverse;
                   under the strict rule these rows are blocked after 0 rounds, so they never reach this line) */
                uint64_t lam = 0;
                uint32_t per = 0;
                const uint32_t m = A->U.row.m < A->U.row.n ? A->U.row.m : A->U.row.n;
                const row_structure rs = enc_row_structure(A->U.sym.v, m, A->U.row.n, &lam, &per);
                if (rs == ROW_IDENTITY)
                    pn_kv(ui, kw, "", UI_COL_DIM, "This is the identity matrix. It is invertible (it is its own inverse), and the "
                          "entrywise inverse keeps 1 and 0, so one round gives it back: P_1 = P_0, a fixed point in every field.");
                else if (rs == ROW_SCALAR)
                    pn_kv(ui, kw, "", UI_COL_DIM, "This is %llu \xC3\x97 the identity: its inverse is %llu\xE2\x81\xBB\xC2\xB9 \xC3\x97 the identity, "
                          "and the entrywise inverse turns it back, so P_1 = P_0 (a fixed point) in every field.",
                          (unsigned long long)lam, (unsigned long long)lam);
            }
            pn_u64(C->rounds, a, sizeof a);
            pn_u64(C->count, b, sizeof b);
            {
                char sec[32];
                pn_secs(C->seconds, sec, sizeof sec);
                pn_kv(ui, kw, "Rounds", UI_COL_TEXT, "%s %s \xC2\xB7 %s %s stored \xC2\xB7 rule %s \xC2\xB7 %s", a,
                      pn_pl(C->rounds, "round", "rounds"), b, pn_pl(C->count, "planet", "planets"), chain_rule_name(C->rule), sec);
            }
            if (C->rule == RULE_FROB) {
                pn_kv(ui, kw, "Zero events", UI_COL_DIM, "not applicable (the Frobenius rule inverts no entries)");
            } else {
                /* after a root walk the chain holds rounds before P_0 too: count the forward ones (what the galaxy list
                   and mgfe_cli report) and the backward ones separately (SPEC 3.3, 3.4) */
                uint32_t fwd = 0, back = 0, i, fz = first_zero_round(C), first = UINT32_MAX;
                char f1[32], f2[32], f3[32], ftxt[64] = "", fp[48] = "";
                for (i = 1; i < C->count; i++)
                    if (C->flags[i] & PL_ZERO_INV) {
                        if (i > C->start_index) fwd++;
                        else back++;
                        if (first == UINT32_MAX) first = i;
                    }
                if (C->status == CH_LOOP && C->count > C->start_index && (C->flags[C->start_index] & PL_ZERO_INV) && C->start_index == 0)
                    fwd++;                                         /* the closing round P_(L-1) -> P_L = P_0 */
                pn_u64(fwd, f1, sizeof f1);
                if (fz) { pn_u64(fz, f3, sizeof f3); snprintf(ftxt, sizeof ftxt, ", first in round %s", f3); }
                if (C->start_index > 0) {
                    /* the words of mgfe_cli chain --back (leftovers), which now walks to the root before its summary; a
                       walk stopped by its limit covers the planets walked, not the whole chain (leftovers review) */
                    if (first != UINT32_MAX) snprintf(fp, sizeof fp, ", the first at planet %lld", pn_round(so, first));
                    pn_u64(back, f2, sizeof f2);
                    pn_u64((uint64_t)fwd + back, f3, sizeof f3);
                    if (C->back_root_found)
                        pn_kv(ui, kw, "Zero events", UI_COL_TEXT, "%s after P_0%s (as the galaxy list counts) \xC2\xB7 %s before P_0 "
                              "\xC2\xB7 %s in the whole chain root \xE2\x86\x92 %s%s (0 stays 0, SPEC 3.4)", f1, ftxt, f2, f3,
                              C->status == CH_BLOCKED ? "dead planet" : "last planet", fp);
                    else {
                        char wb[32];
                        pn_u64(C->start_index, wb, sizeof wb);
                        pn_kv(ui, kw, "Zero events", UI_COL_TEXT, "%s after P_0%s (as the galaxy list counts) \xC2\xB7 %s in the %s "
                              "planets walked back (root not reached) \xC2\xB7 %s from planet -%s on%s (0 stays 0, SPEC 3.4)", f1, ftxt,
                              f2, wb, f3, wb, fp);
                    }
                } else {
                    pn_kv(ui, kw, "Zero events", UI_COL_TEXT, "%s %s inverted a 0 (0 stays 0, SPEC 3.4)%s", f1,
                          pn_pl(fwd, "round", "rounds"), ftxt);
                }
            }
            if (so->error[0]) pn_kv(ui, kw, "Note", UI_COL_WARN, "%s", so->error);
        }
        /* first symmetric copy */
        if (C->sym.found) {
            char gtxt[600], lam[256];
            pn_symcopy_text(F, &C->sym, n, gtxt, sizeof gtxt);
            pn_elem(F, C->sym.lambda, style, false, lam, sizeof lam);
            pn_kv_font(ui, kw, "Symmetric copy", UI_FONT_MONO, UI_COL_ACCENT, "round %u: P_%u = %s", C->sym.round, C->sym.round, gtxt);
            pn_kv(ui, kw, "", UI_COL_DIM, "\xCE\xBB = %s \xC2\xB7 rotation %u right \xC2\xB7 multiplier %u%s \xC2\xB7 Frobenius power %u; a "
                  "symmetric copy of the start forces a loop (proven, SPEC 3.5)", lam, C->sym.rot, C->sym.mult,
                  C->sym.mult == n - 1u && n > 2u ? " (reflection)" : "", C->sym.frob);
            if (C->start_index + C->sym.round < C->count) {
                if (small_button(ui, "Fly to the copy", roundf(150.0f * s), UI_COL_ACCENT, true)) {
                    A->tab = TAB_PLANET;
                    app_select_planet(A, C->start_index + C->sym.round, true);
                }
            }
        } else {
            pn_kv(ui, kw, "Symmetric copy", UI_COL_DIM, "%s",
                  C->status == CH_LOOP ? "none before the ring closes" : "none (a copy would force a loop, SPEC 3.5)");
        }
        /* DET blocks */
        if (C->status == CH_LOOP) {
            uint32_t bl;
            gf_limb *mu;
            uint64_t per;
            if (det_blocks(so, &bl, &mu, &per)) {
                char e[256], bs[32];
                pn_elem(F, mu, style, false, e, sizeof e);
                pn_u64(per, a, sizeof a);
                pn_u64(bl, bs, sizeof bs);
                if (bl == 1 && per == 1)
                    pn_kv(ui, kw, "DET blocks", UI_COL_DIM, "every determinant equals the first (blocks of 1 value, \xCE\xBC = %s): a "
                          "constant DET stream (SPEC 4.2)", e);
                else
                    pn_kv(ui, kw, "DET blocks", UI_COL_TEXT, "%s %s per block, each block = previous \xC3\x97 %s; the DET stream "
                          "repeats every %s %s (SPEC 4.2)", bs, pn_pl(bl, "value", "values"), e, a, pn_pl(per, "value", "values"));
            } else {
                pn_kv(ui, kw, "DET blocks", UI_COL_DIM, "no block structure shorter than the loop");
            }
        }
        /* J, K */
        if (F->p == 2 && n == 4) {
            gf_limb J[GF_MAX_K], K[GF_MAX_K], R[GF_MAX_K], u[GF_MAX_K];
            if (jk_compute(F, 4, chain_row(C, C->start_index), J, K, R, u)) {
                char e1[64], e2[64], e3[64], e4[64];
                pn_elem(F, J, style, false, e1, sizeof e1);
                pn_elem(F, K, style, false, e2, sizeof e2);
                pn_elem(F, R, style, false, e3, sizeof e3);
                pn_elem(F, u, style, false, e4, sizeof e4);
                pn_kv_font(ui, kw, "J, K", UI_FONT_MONO, UI_COL_TEXT, "J = %s, K = %s at P_0 (R = %s, u = %s)", e1, e2, e3, e4);
            } else {
                pn_kv(ui, kw, "J, K", UI_COL_DIM, "undefined for this start (c0+c2 = 0 or c1+c3 = 0, SPEC 5.1)");
            }
        } else {
            pn_kv(ui, kw, "J, K", UI_COL_DIM, "defined only for 4\xC3\x97" "4 circulants in characteristic 2 (SPEC 5)");
        }
        /* root (backward walk) */
        if (C->status == CH_LOOP) {
            pn_kv(ui, kw, "Root", UI_COL_DIM, "a ring has no root: walking back returns to the start (SPEC 3.3)");
        } else if (C->rule != RULE_INV && C->rule != RULE_INV_STRICT) {
            pn_kv(ui, kw, "Root", UI_COL_DIM, "backward walks are defined for the inverse rules only");
        } else if (C->status != CH_BLOCKED && C->status != CH_CAPPED) {
            pn_kv(ui, kw, "Root", UI_COL_DIM, "not available for a %s chain", pn_status_word((int)C->status));
        } else if (C->back_root_found) {
            char row0[2048];                                  /* GF(3301^40): 4 digit lists of ~250 characters */
            pn_row_text(F, chain_row(C, 0), n, style, row0, sizeof row0);
            pn_kv_font(ui, kw, "Root", UI_FONT_MONO, UI_COL_CAPPED, "%s", row0);
            pn_u64(C->back_rounds, a, sizeof a);
            pn_kv(ui, kw, "", UI_COL_TEXT, "planet -%s, reached after %s backward %s; its entrywise inverse is singular "
                  "(SPEC 3.3). %s", a, a, pn_pl(C->back_rounds, "round", "rounds"),
                  C->status == CH_BLOCKED ? "(polynomial, root) identifies this chain." : "");
            if (C->status == CH_BLOCKED) {
                pn_u64((uint64_t)C->back_rounds + C->rounds, a, sizeof a);
                pn_u64(C->count, b, sizeof b);
                pn_kv(ui, kw, "Whole chain", UI_COL_TEXT, "root \xE2\x86\x92 dead planet: %s %s, %s %s", a,
                      pn_pl((uint64_t)C->back_rounds + C->rounds, "round", "rounds"), b, pn_pl(C->count, "planet", "planets"));
            }
            if (small_button(ui, "Fly to the root", roundf(150.0f * s), UI_COL_CAPPED, true)) {
                A->tab = TAB_PLANET;
                app_select_planet(A, 0, true);
            }
        } else {
            if (C->back_rounds) {
                pn_u64(C->back_rounds, a, sizeof a);
                pn_kv(ui, kw, "Root", UI_COL_WARN, "not reached within %s backward %s", a, pn_pl(C->back_rounds, "round", "rounds"));
            }
            else
                pn_kv(ui, kw, "Root", UI_COL_DIM, "walk backwards from P_0 (I \xE2\x88\x98 E) until the entrywise inverse is singular");
            if (small_button(ui, C->back_rounds ? "Walk further back" : "Walk back to the root", roundf(190.0f * s), UI_COL_CAPPED, true))
                app_extend_backward(A);
            pn_tooltip_last(ui, "Prepends the planets before your start; the solar system then shows root \xE2\x86\x92 dead planet");
        }

        /* ---- insights ---- */
        {
            size_t i;
            ui_heading(ui, "Insights (%u)", (unsigned)so->ins.n);
            if (!so->ins.n) ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "No insights for this solar system.");
            for (i = 0; i < so->ins.n; i++) {
                const insight *x = &so->ins.v[i];
                insight_row(A, x, x->planet != UINT32_MAX && x->planet < C->count);
                ui_spacing(ui, roundf(2.0f * s));
            }
            pn_row1(ui);
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Insights state their status (proven / verified / observed). Word hits are "
                                                      "experimental search results, never evidence of a message by themselves.");
        }
    }
}

/* ============================================================================================ planet === */
#define PC_MAXN    MAT_MAX_N
#define PC_MPAIRS  15u                 /* minors grid: at most 15 x 15 row/column pairs shown */
static struct {
    const solar *s; uint32_t ver, count, planet, start; int style;
    uint32_t n, w;
    gf_limb *buf; size_t cap;          /* row | inverse | det | minors (n*w + n*w + w + m2*w limbs) */
    bool inv_ok, det_zero;
    char rowt[PC_MAXN][96], invt[PC_MAXN][96];
    char dett[1024], detinfo[160];      /* GF(3301^40): 40 digits of up to 4 places, ", " between them (wraps between digits) */
    char mt[PC_MPAIRS * PC_MPAIRS][48];
    uint32_t pairs, shown;
    char jk[240]; bool jk_ok;
    uint32_t subdeg;
    char letters[XS_COUNT][160];
    uint64_t lpos[XS_COUNT];           /* text position of letters[k][0] in stream k */
    bool row_zero[PC_MAXN], inv_zero[PC_MAXN], m_zero[PC_MPAIRS * PC_MPAIRS];
} PC;

static uint32_t lcm_u32(uint32_t a, uint32_t b)
{
    uint32_t x = a, y = b;
    while (y) { uint32_t t = x % y; x = y; y = t; }
    return x ? a / x * b : 0;
}

static void planet_cache(const solar *so, uint32_t planet)
{
    const chain_t *C = &so->chain;
    const gf_field *F = &so->F;
    const int style = pn_style_for(F);
    const uint32_t n = C->n, w = F->w, m2 = mat_minor2_count(n);
    size_t need;
    uint32_t i, j;
    gf_limb *row, *inv, *det, *mm;
    if (PC.s == so && PC.ver == so->vis_version && PC.count == C->count && PC.planet == planet && PC.style == style &&
        PC.start == C->start_index)
        return;
    PC.s = so; PC.ver = so->vis_version; PC.count = C->count; PC.planet = planet; PC.style = style; PC.start = C->start_index;
    PC.n = n; PC.w = w;
    need = (size_t)(2u * n + 1u + m2) * w;
    if (need > PC.cap) {
        gf_limb *nb = (gf_limb *)realloc(PC.buf, need * sizeof(gf_limb));
        if (!nb) { PC.s = NULL; return; }
        PC.buf = nb;
        PC.cap = need;
    }
    row = PC.buf;
    inv = row + (size_t)n * w;
    det = inv + (size_t)n * w;
    mm = det + w;
    memcpy(row, chain_row(C, planet), sizeof(gf_limb) * n * w);
    for (i = 0; i < n; i++) {
        pn_elem(F, row + (size_t)i * w, style, true, PC.rowt[i], sizeof PC.rowt[i]);
        PC.row_zero[i] = gf_is_zero(F, row + (size_t)i * w);
    }
    PC.inv_ok = chain_planet_inverse(C, planet, inv);
    for (i = 0; i < n; i++) {
        if (PC.inv_ok) {
            pn_elem(F, inv + (size_t)i * w, style, true, PC.invt[i], sizeof PC.invt[i]);
            PC.inv_zero[i] = gf_is_zero(F, inv + (size_t)i * w);
        } else {
            PC.invt[i][0] = '\0';
            PC.inv_zero[i] = false;
        }
    }
    extrap_det_of_row(F, n, row, det);
    PC.det_zero = gf_is_zero(F, det);
    pn_elem(F, det, style, false, PC.dett, sizeof PC.dett);
    PC.detinfo[0] = '\0';
    {
        uint64_t v;
        char dec[64] = "";
        if (style != 0 && gf_to_u64(F, det, &v)) snprintf(dec, sizeof dec, "decimal %llu", (unsigned long long)v);
        if (PC.det_zero) snprintf(PC.detinfo, sizeof PC.detinfo, "singular: no inverse; this planet blocks the chain");
        else if (F->q) {
            uint64_t ord = gf_mult_order(F, det);
            char o[32], q1[32];
            pn_u64(ord, o, sizeof o);
            pn_u64(F->q - 1u, q1, sizeof q1);
            if (ord)
                snprintf(PC.detinfo, sizeof PC.detinfo, "%s%smultiplicative order %s of q - 1 = %s (planet size, SPEC 10)", dec,
                         dec[0] ? " \xC2\xB7 " : "", o, q1);
            else snprintf(PC.detinfo, sizeof PC.detinfo, "%s", dec);
        } else {
            snprintf(PC.detinfo, sizeof PC.detinfo, "%s", dec);
        }
    }
    extrap_micro_of_row(F, n, row, mm);
    PC.pairs = n * (n - 1u) / 2u;
    PC.shown = PC.pairs < PC_MPAIRS ? PC.pairs : PC_MPAIRS;
    for (i = 0; i < PC.shown; i++)
        for (j = 0; j < PC.shown; j++) {
            const gf_limb *v = mm + ((size_t)i * PC.pairs + j) * w;
            pn_elem(F, v, style, true, PC.mt[i * PC.shown + j], sizeof PC.mt[0]);
            PC.m_zero[i * PC.shown + j] = gf_is_zero(F, v);
        }
    /* J, K, R, u at this planet */
    PC.jk_ok = false;
    if (F->p == 2 && n == 4) {
        gf_limb J[GF_MAX_K], K[GF_MAX_K], R[GF_MAX_K], u[GF_MAX_K];
        if (jk_compute(F, 4, row, J, K, R, u)) {
            char e1[64], e2[64], e3[64], e4[64];
            pn_elem(F, J, style, false, e1, sizeof e1);
            pn_elem(F, K, style, false, e2, sizeof e2);
            pn_elem(F, R, style, false, e3, sizeof e3);
            pn_elem(F, u, style, false, e4, sizeof e4);
            /* no-break spaces keep each "X = v" together when the line wraps */
            snprintf(PC.jk, sizeof PC.jk, "J\xC2\xA0=\xC2\xA0%s \xC2\xB7 K\xC2\xA0=\xC2\xA0%s \xC2\xB7 R\xC2\xA0=\xC2\xA0%s \xC2\xB7 u\xC2\xA0=\xC2\xA0%s",
                     e1, e2, e3, e4);
            PC.jk_ok = true;
        } else {
            snprintf(PC.jk, sizeof PC.jk, "undefined at this planet (c0+c2 = 0 or c1+c3 = 0)");
        }
    } else {
        snprintf(PC.jk, sizeof PC.jk, "J/K defined only for 4x4 over GF(2^k)");
    }
    /* subfield degree of the planet: lcm of its entries' degrees */
    PC.subdeg = 1;
    for (i = 0; i < n; i++) PC.subdeg = lcm_u32(PC.subdeg, gf_subfield_degree(F, row + (size_t)i * w));
    /* letters of this planet in each stream */
    for (i = 0; i < XS_COUNT; i++) {
        uint64_t a, b;
        PC.letters[i][0] = '\0';
        PC.lpos[i] = 0;
        if (pn_planet_letters(&so->xs[i], planet, &a, &b)) {
            PC.lpos[i] = a;
            size_t len = (size_t)(b - a);
            if (len >= sizeof PC.letters[i]) len = sizeof PC.letters[i] - 1;
            memcpy(PC.letters[i], so->xs[i].text + a, len);
            PC.letters[i][len] = '\0';
        }
    }
}

/* is text position t of stream k inside the selected word hit (Words tab, search, script 'word')? */
static bool sel_hit_letter(const app *A, const solar *so, int k, uint64_t t)
{
    const xstream *X;
    const dict_hit *h;
    uint64_t a0, d;
    if (k < 0 || k >= XS_COUNT || A->word_stream != k || A->word_hit < 0 || (size_t)A->word_hit >= so->hits[k].n) return false;
    X = &so->xs[k];
    if (!X->text_len) return false;
    h = &so->hits[k].v[A->word_hit];
    a0 = h->pos % X->text_len;
    d = t >= a0 ? t - a0 : (X->cyclic ? t + X->text_len - a0 : UINT64_MAX);
    return d < h->len;
}

/* The selected word hit traced back to this planet (APP.md 1.8, SPEC 4.4): the ROW letters are entries (0, j) of the
 * matrix (row_mask bit j), the DET letter is the determinant, a MICRO letter is the minor of slot s = rowpair x pairs +
 * colpair (mcell[rowpair x shown + colpair] for the pairs shown in the grid). */
typedef struct { uint32_t row_mask; bool det; uint8_t mcell[15 * 15]; int k; char trace[400]; } hit_trace;

static void trace_hit(const app *A, const solar *so, uint32_t planet, uint32_t pairs, uint32_t shown, hit_trace *T)
{
    const xstream *X;
    const dict_hit *h;
    uint32_t j;
    size_t used = 0;
    memset(T, 0, sizeof *T);
    T->k = -1;
    if (A->word_stream < 0 || A->word_stream >= XS_COUNT || A->word_hit < 0 || (size_t)A->word_hit >= so->hits[A->word_stream].n)
        return;
    T->k = A->word_stream;
    X = &so->xs[T->k];
    h = &so->hits[T->k].v[A->word_hit];
    if (!X->text_len) return;
    for (j = 0; j < h->len; j++) {
        uint64_t pos = h->pos + j;
        uint32_t pl = 0, sl = 0;
        int w = 0;
        if (pos >= X->text_len) {
            if (!X->cyclic) break;
            pos %= X->text_len;
        }
        xstream_locate(X, pos, &pl, &sl);
        if (pl != planet) continue;
        if (T->k == XS_ROW) {
            if (sl < 32u) T->row_mask |= 1u << sl;
            if (used < sizeof T->trace) w = snprintf(T->trace + used, sizeof T->trace - used, "%s%c\xE2\x86\x90" "entry (0,%u)",
                                                     used ? ", " : "", X->text[pos], sl);
        } else if (T->k == XS_DET) {
            T->det = true;
            if (used < sizeof T->trace) w = snprintf(T->trace + used, sizeof T->trace - used, "%s%c\xE2\x86\x90" "det",
                                                     used ? ", " : "", X->text[pos]);
        } else if (pairs) {
            const uint32_t rp = sl / pairs, cp = sl % pairs;
            uint32_t r1 = 0, r2 = 0, c1 = 0, c2 = 0, a, b, q = 0;
            if (rp < shown && cp < shown) T->mcell[rp * shown + cp] = 1;
            for (a = 0; a + 1 < X->n; a++)                   /* pair index -> (first, second), lexicographic (SPEC 4.3) */
                for (b = a + 1; b < X->n; b++, q++) {
                    if (q == rp) { r1 = a; r2 = b; }
                    if (q == cp) { c1 = a; c2 = b; }
                }
            if (used < sizeof T->trace)
                w = snprintf(T->trace + used, sizeof T->trace - used, "%s%c\xE2\x86\x90minor rows (%u,%u) \xC3\x97 cols (%u,%u)",
                             used ? ", " : "", X->text[pos], r1, r2, c1, c2);
        }
        if (w > 0 && used + (size_t)w < sizeof T->trace) used += (size_t)w;
    }
}

/* key + this planet's letters of stream k (text positions [a, b)) in the mono font. Letters of a dictionary hit are gold
 * on the hit background, the selected hit on the stronger one (as in the Streams tab): gold means "word hit" (SPEC 10).
 * group > 0: a space after every `group` values - MICRO: one group per row pair, the order of the rows of the minors
 * grid below - and lines break only between groups (balanced when the groups are equally wide). */
#define LR_MAX 1600
static char     lr_ch[LR_MAX + 4];
static uint64_t lr_pos[LR_MAX + 4];

static void letters_row(app *A, float keyw, const char *key, const solar *so, int k, uint64_t a, uint64_t b, uint32_t group)
{
    ui_ctx *ui = A->ui;
    const xstream *X = &so->xs[k];
    const float lv = ui_font_height(ui, UI_FONT_MONO), lk = ui_font_height(ui, UI_FONT_SMALL);
    const float cw = maxf_(1.0f, pn_tw(ui, UI_FONT_MONO, "M"));
    float w = pn_width(ui), x, y, ww, vw = maxf_(roundf(40.0f * g_s), w - keyw);
    uint32_t per = (uint32_t)(vw / cw), n = 0, ng = 0, i, line;
    uint32_t gs[LR_MAX / 2 + 2], ge[LR_MAX / 2 + 2];        /* groups: [gs, ge) in lr_ch */
    uint32_t ls[160], le[160], nl = 0;                       /* lines: [ls, le) in lr_ch */
    uint64_t t, v0 = X->text_src ? X->text_src[a] : a, gprev = UINT64_MAX;
    bool cut = false;
    if (per < 4) per = 4;
    for (t = a; t < b; t++) {
        const uint64_t v = X->text_src ? X->text_src[t] : t;
        const uint64_t gi = group ? (v - v0) / group : 0;
        if (n >= LR_MAX || ng >= LR_MAX / 2) { cut = true; break; }
        if (gi != gprev) {
            if (ng) ge[ng - 1] = n;
            gs[ng++] = n;
            gprev = gi;
        }
        lr_ch[n] = X->text[t];
        lr_pos[n++] = t;
    }
    if (ng) ge[ng - 1] = n;
    /* lines: whole groups; equal groups are spread evenly (6 groups of 6 at 720p: 3 + 3, not 5 + 1) */
    {
        bool equal = ng > 0;
        uint32_t gw = ng ? ge[0] - gs[0] : 0, gpl = 0;
        for (i = 1; i < ng && equal; i++) {
            const uint32_t wi = ge[i] - gs[i];
            equal = (i + 1 < ng) ? wi == gw : wi <= gw;      /* the last group may be shorter */
        }
        if (equal && gw <= per) {
            const uint32_t mx = (per + 1u) / (gw + 1u), lines = (ng + mx - 1u) / (mx ? mx : 1u);
            gpl = (ng + lines - 1u) / (lines ? lines : 1u);
        }
        i = 0;
        while (i < ng && nl < 160) {
            uint32_t s0 = gs[i], e0 = ge[i], take = 1;
            if (e0 - s0 > per) {                              /* a group wider than the line: break it by characters */
                uint32_t c = s0;
                while (c < e0 && nl < 160) { ls[nl] = c; le[nl] = c + per < e0 ? c + per : e0; c = le[nl]; nl++; }
                i++;
                continue;
            }
            while (i + take < ng && (gpl ? take < gpl : true)) {
                const uint32_t wnext = ge[i + take] - gs[i];   /* chars incl. the spaces between the groups */
                if (wnext + take > per) break;
                take++;
            }
            ls[nl] = s0;
            le[nl] = ge[i + take - 1];
            nl++;
            i += take;
        }
    }
    if (!nl) { ls[0] = le[0] = 0; nl = 1; }
    ui_reserve(ui, (float)nl * lv, &x, &y, &ww);
    pn_text_fit(ui, UI_FONT_SMALL, x, y + roundf((lv - lk) * 0.6f), keyw - roundf(8.0f * g_s), UI_COL_DIM, key);
    for (line = 0; line < nl; line++) {
        uint32_t c = ls[line], gidx = 0, col = 0;
        const float ry = y + (float)line * lv;
        while (gidx < ng && ge[gidx] <= c) gidx++;
        while (c < le[line]) {                                /* runs of equal state; a space between groups */
            const int st = sel_hit_letter(A, so, k, lr_pos[c]) ? 2 : pn_hit_letter(so, k, lr_pos[c]) ? 1 : 0;
            uint32_t e = c + 1;
            char run[LR_MAX + 4];
            while (e < le[line] && !(gidx < ng && e == ge[gidx])) {
                const int s2 = sel_hit_letter(A, so, k, lr_pos[e]) ? 2 : pn_hit_letter(so, k, lr_pos[e]) ? 1 : 0;
                if (s2 != st) break;
                e++;
            }
            memcpy(run, lr_ch + c, e - c);
            run[e - c] = '\0';
            {
                const float rx = x + keyw + (float)col * cw;
                if (st) ui_draw_rect(ui, rx, ry + 1.0f, (float)(e - c) * cw, lv - 2.0f, st == 2 ? PN_COL_SEL_BG : PN_COL_HIT_BG);
                ui_draw_text(ui, UI_FONT_MONO, rx, ry, st == 2 ? UI_RGBA(255, 240, 200, 255) : st ? UI_COL_GOLD : UI_COL_TEXT, run);
            }
            col += e - c;
            c = e;
            if (gidx < ng && c == ge[gidx] && c < le[line]) { col++; gidx++; }   /* the space after a group */
        }
    }
    ui_spacing(ui, -roundf(2.0f * g_s));
    if (cut) {
        char t1[32], t2[32];
        pn_u64(n, t1, sizeof t1);
        pn_u64(b - a, t2, sizeof t2);
        pn_kv(ui, keyw, "", UI_COL_DIM, "the first %s of %s letters (the Streams tab shows them all)", t1, t2);
    }
}

/* a grid cell's value cut to maxw px after a whole coefficient, ending in an ellipsis: cut by pixels a digit list
 * "[1981,989,3770,..." showed "[1981,989,3..." (a value 3); s itself when it fits or when not even one coefficient does */
static const char *cell_fit(ui_ctx *ui, const char *s, float maxw, char *tmp, size_t cap)
{
    const float cw = maxf_(1.0f, pn_tw(ui, UI_FONT_MONO, "M"));
    size_t len = strlen(s), fit, i;
    if (pn_tw(ui, UI_FONT_MONO, s) <= maxw) return s;
    fit = (size_t)maxf_(0.0f, floorf(maxw / cw));
    if (fit < 3) return s;
    fit -= 1;                                                /* room for the ellipsis */
    if (fit > len) fit = len;
    for (i = fit; i > 0 && s[i - 1] != ','; i--) {}
    if (i < 2 || i + 4 > cap) return s;
    memcpy(tmp, s, i);
    memcpy(tmp + i, "\xE2\x80\xA6", 4);
    return tmp;
}

/* n x n circulant of the strings cell[(j - i) mod n]; gold_row0: entries (0, j) traced by the selected word hit */
static void circ_grid(app *A, const char (*cell)[96], const bool *zero, uint32_t n, const gf_field *F, const gf_limb *vals,
                      const char *what, uint32_t gold_row0)
{
    ui_ctx *ui = A->ui;
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_MONO), cellh = lh + roundf(6.0f * s), lab = roundf(26.0f * s);
    const plat_input *in = &A->in;                      /* the pointer the UI saw this frame (also a script's 'hover') */
    float cw = pn_width(ui), maxw = 0.0f, cellw, x, y, ww, h;
    uint32_t i, j;
    int hi = -1, hj = -1;
    for (i = 0; i < n; i++) maxw = maxf_(maxw, pn_tw(ui, UI_FONT_MONO, cell[i]));
    cellw = roundf(maxf_(maxw + 18.0f * s, 46.0f * s));
    if (cellw * (float)n > cw - lab) cellw = floorf((cw - lab) / (float)n);
    h = (float)n * cellh + roundf(18.0f * s);
    ui_reserve(ui, h, &x, &y, &ww);
    /* column and row indices */
    for (j = 0; j < n; j++) {
        char t[8];
        snprintf(t, sizeof t, "%u", j);
        ui_draw_text(ui, UI_FONT_SMALL, x + lab + (float)j * cellw + roundf((cellw - pn_tw(ui, UI_FONT_SMALL, t)) * 0.5f), y,
                     UI_COL_DIM, t);
    }
    y += roundf(18.0f * s);
    if (in && ui_last_hovered(ui)) {
        float mx = (float)in->mx - (x + lab), my = (float)in->my - y;
        if (mx >= 0.0f && my >= 0.0f) {
            hj = (int)(mx / cellw);
            hi = (int)(my / cellh);
            if (hj >= (int)n || hi >= (int)n) hi = hj = -1;
        }
    }
    ui_draw_rect_outline(ui, x + lab - 2.0f, y - 2.0f, cellw * (float)n + 4.0f, cellh * (float)n + 4.0f, 1.0f, PN_COL_CARD_LINE);
    for (i = 0; i < n; i++) {
        char t[8];
        snprintf(t, sizeof t, "%u", i);
        ui_draw_text(ui, UI_FONT_SMALL, x + 2.0f, y + (float)i * cellh + roundf((cellh - ui_font_height(ui, UI_FONT_SMALL)) * 0.5f),
                     UI_COL_DIM, t);
        for (j = 0; j < n; j++) {
            const uint32_t k = (j + n - i) % n;
            const float cx = x + lab + (float)j * cellw, cy = y + (float)i * cellh;
            const bool hv = (int)i == hi && (int)j == hj;
            const bool gold = i == 0 && j < 32u && ((gold_row0 >> j) & 1u);   /* a letter of the selected word hit */
            if (gold) ui_draw_rect(ui, cx + 1.0f, cy + 1.0f, cellw - 2.0f, cellh - 2.0f, PN_COL_SEL_BG);
            if (hv) ui_draw_rect(ui, cx, cy, cellw, cellh, UI_RGBA(255, 255, 255, 40));
            else if (k == 0 && !gold) ui_draw_rect(ui, cx, cy, cellw, cellh, UI_RGBA(255, 255, 255, 16));
            {
                char cut[100];
                const char *ct = cell_fit(ui, cell[k], cellw - 4.0f, cut, sizeof cut);
                float tw = pn_tw(ui, UI_FONT_MONO, ct);
                float tx = tw < cellw - 4.0f ? cx + roundf((cellw - tw) * 0.5f) : cx + 2.0f;
                pn_text_fit(ui, UI_FONT_MONO, tx, cy + roundf(3.0f * s), cellw - 4.0f,
                            gold ? UI_RGBA(255, 240, 200, 255) : zero[k] ? UI_COL_DIM : UI_COL_TEXT, ct);
            }
        }
    }
    if (hi >= 0 && F && vals) {
        /* the full value; a digit list with ", " between the coefficients so the tooltip wraps between numbers (a cut
           "2755" would read as 275 and 5) and no fixed buffer cuts a big element short */
        const uint32_t k = ((uint32_t)hj + n - (uint32_t)hi) % n;
        static char d[600], p[800];
        size_t room;
        pn_elem(F, vals + (size_t)k * F->w, 0, false, d, sizeof d);
        room = 1000u - 140u - strlen(d);                        /* the tooltip holds 1,023 bytes: cut the polynomial, not d */
        pn_elem(F, vals + (size_t)k * F->w, 2, false, p, room < sizeof p ? room : sizeof p);
        ui_tooltip(ui, "%s[%d][%d] = row[%u] (circulant: C[i][j] = c[(j - i) mod n])\ndecimal %s\npolynomial %s%s", what, hi, hj, k,
                   d, p, (hi == 0 && hj < 32 && ((gold_row0 >> hj) & 1u)) ? "\nletter of the selected word hit (ROW stream)" : "");
    }
    /* cells cut with an ellipsis: the first row in full below the grid (it determines the circulant) */
    if (F && vals && maxw + 6.0f > cellw) {
        char full[2048];
        pn_row_text(F, vals, n, pn_style_for(F), full, sizeof full);
        if (strlen(full) < 700) pn_kv_font(ui, roundf(64.0f * s), "row 0", UI_FONT_MONO, UI_COL_TEXT, "%s", full);
        else ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Hover a cell for its full value (the export lists every row).");
    }
}

static void minors_grid(app *A, const gf_field *F, const uint8_t *gold)
{
    ui_ctx *ui = A->ui;
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_MONO), cellh = lh + roundf(4.0f * s);
    const plat_input *in = &A->in;                      /* the pointer the UI saw this frame (also a script's 'hover') */
    const uint32_t P = PC.shown, n = PC.n;
    float cw = pn_width(ui), maxw = 0.0f, lab = roundf(40.0f * s), cellw, x, y, ww, h;
    uint32_t i, j;
    int hi = -1, hj = -1;
    uint32_t pr1[PC_MPAIRS], pr2[PC_MPAIRS];
    {
        uint32_t a, b, k = 0;
        for (a = 0; a < n && k < P; a++)
            for (b = a + 1; b < n && k < P; b++) { pr1[k] = a; pr2[k] = b; k++; }
    }
    for (i = 0; i < P * P; i++) maxw = maxf_(maxw, pn_tw(ui, UI_FONT_MONO, PC.mt[i]));
    cellw = roundf(maxf_(maxw + 10.0f * s, pn_tw(ui, UI_FONT_SMALL, "(0,1)") + 6.0f * s));
    if (cellw * (float)P > cw - lab) cellw = floorf((cw - lab) / (float)P);
    h = (float)P * cellh + roundf(18.0f * s);
    ui_reserve(ui, h, &x, &y, &ww);
    for (j = 0; j < P; j++) {
        char t[16];
        snprintf(t, sizeof t, "%u,%u", pr1[j], pr2[j]);
        pn_text_fit(ui, UI_FONT_SMALL, x + lab + (float)j * cellw + maxf_(0.0f, roundf((cellw - pn_tw(ui, UI_FONT_SMALL, t)) * 0.5f)),
                    y, cellw, UI_COL_DIM, t);
    }
    y += roundf(18.0f * s);
    if (in && ui_last_hovered(ui)) {
        float mx = (float)in->mx - (x + lab), my = (float)in->my - y;
        if (mx >= 0.0f && my >= 0.0f) {
            hj = (int)(mx / cellw);
            hi = (int)(my / cellh);
            if (hj >= (int)P || hi >= (int)P) hi = hj = -1;
        }
    }
    ui_draw_rect_outline(ui, x + lab - 2.0f, y - 2.0f, cellw * (float)P + 4.0f, cellh * (float)P + 4.0f, 1.0f, PN_COL_CARD_LINE);
    for (i = 0; i < P; i++) {
        char t[16];
        snprintf(t, sizeof t, "%u,%u", pr1[i], pr2[i]);
        ui_draw_text(ui, UI_FONT_SMALL, x + 2.0f, y + (float)i * cellh + roundf((cellh - ui_font_height(ui, UI_FONT_SMALL)) * 0.5f),
                     UI_COL_DIM, t);
        for (j = 0; j < P; j++) {
            const float cx = x + lab + (float)j * cellw, cy = y + (float)i * cellh;
            char cut[52];
            const char *v = cell_fit(ui, PC.mt[i * P + j], cellw - 2.0f, cut, sizeof cut);
            const bool g = gold && gold[i * P + j];          /* a letter of the selected word hit */
            float tw = pn_tw(ui, UI_FONT_MONO, v);
            if (g) ui_draw_rect(ui, cx + 1.0f, cy + 1.0f, cellw - 2.0f, cellh - 2.0f, PN_COL_SEL_BG);
            if ((int)i == hi && (int)j == hj) ui_draw_rect(ui, cx, cy, cellw, cellh, UI_RGBA(255, 255, 255, 40));
            else if (((i + j) & 1u) == 0u && !g) ui_draw_rect(ui, cx, cy, cellw, cellh, UI_RGBA(255, 255, 255, 10));
            pn_text_fit(ui, UI_FONT_MONO, tw < cellw - 2.0f ? cx + roundf((cellw - tw) * 0.5f) : cx + 1.0f, cy + roundf(2.0f * s),
                        cellw - 2.0f, g ? UI_RGBA(255, 240, 200, 255) : PC.m_zero[i * P + j] ? UI_COL_DIM : UI_COL_TEXT, v);
        }
    }
    if (hi >= 0) {
        const uint32_t idx = (uint32_t)hi * PC.pairs + (uint32_t)hj;
        /* the full value (the cell shows it cut): a digit list wraps between its coefficients */
        static char v[800];
        if (F && PC.buf) pn_elem(F, PC.buf + ((size_t)2u * PC.n + 1u + idx) * PC.w, pn_style_for(F), false, v, sizeof v);
        else snprintf(v, sizeof v, "%s", PC.mt[hi * (int)P + hj]);
        ui_tooltip(ui, "minor %u: rows (%u,%u) x columns (%u,%u) = a[%u][%u] a[%u][%u] - a[%u][%u] a[%u][%u] = %s\n"
                       "MICRO stream slot %u of this planet (SPEC 4.3)%s",
                   idx, pr1[hi], pr2[hi], pr1[hj], pr2[hj], pr1[hi], pr1[hj], pr2[hi], pr2[hj], pr1[hi], pr2[hj], pr2[hi], pr1[hj],
                   v, idx, (gold && gold[hi * (int)P + hj]) ? "\nletter of the selected word hit" : "");
    }
}

void pn_tab_planet(app *A, const pn_subject *S)
{
    ui_ctx *ui = A->ui;
    const float s = g_s, kw = roundf(118.0f * s);
    const solar *so = S->s;
    const chain_t *C;
    const gf_field *F;
    uint32_t planet, i;
    bool shown_start = false, last, next_exists;
    char a[48], b[48];
    hit_trace HT;
    if (!so || !S->ready || !S->focused) {
        ui_spacing(ui, roundf(8.0f * s));
        ui_text_ex(ui, UI_FONT_UI, UI_COL_DIM, so ? "Open this solar system to inspect its planets (double-click its star or "
                                                     "its row in the list)."
                                                  : "Open a solar system to inspect its planets.");
        if (so && !S->focused && so->state != SS_COMPUTING && small_button(ui, "Open solar system", roundf(170.0f * s), UI_COL_ACCENT, true))
            app_open_solar(A, S->gi, S->si);
        return;
    }
    C = &so->chain;
    F = &so->F;
    planet = S->planet;
    if (planet == PN_NONE || planet >= C->count) { planet = C->start_index < C->count ? C->start_index : 0; shown_start = true; }
    planet_cache(so, planet);
    if (PC.s != so) { ui_text_ex(ui, UI_FONT_UI, UI_COL_BAD, "out of memory"); return; }
    trace_hit(A, so, planet, PC.pairs, PC.shown, &HT);
    /* is there a next round from this planet? (a ring always continues; the last stored planet of a blocked, strict,
       capped or cancelled chain has none: the chain ends or stopped there) */
    last = planet + 1u >= C->count;
    next_exists = !PC.det_zero && (!last || C->status == CH_LOOP);

    /* ---- index, navigation ---- */
    {
        const uint8_t f = C->flags[planet];
        pn_u64(C->count, b, sizeof b);
        snprintf(a, sizeof a, "%lld", pn_round(so, planet));
        ui_heading(ui, "Planet #%s of %s", a, b);
        if (shown_start)
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Showing the start. Select a planet in the view, in the Streams tab or with PgUp / PgDn.");
        if (C->start_index)
            pn_kv(ui, kw, "Position", UI_COL_TEXT, "chain index %u; round %lld from the start (planets before the start come from "
                  "the backward walk)", planet, pn_round(so, planet));
        {
            const char *labels[10];
            uint32_t cols[10];
            int nc = 0;
            if (f & PL_START) { labels[nc] = "start P_0"; cols[nc++] = UI_COL_GOOD; }
            if (C->status == CH_LOOP && C->loop_len == 1) { labels[nc] = "fixed point"; cols[nc++] = UI_COL_RING; }   /* B9 */
            if (f & PL_ZERO_INV) { labels[nc] = "zero-inversion ring"; cols[nc++] = UI_RGBA(230, 200, 150, 255); }
            if (f & PL_SYMCOPY) { labels[nc] = "symmetric copy"; cols[nc++] = UI_COL_ACCENT; }
            if (f & PL_DEAD) { labels[nc] = "dead (singular)"; cols[nc++] = UI_COL_BAD; }
            if (f & PL_ROOT) { labels[nc] = "root"; cols[nc++] = UI_COL_CAPPED; }
            if (f & PL_BACKWARD) { labels[nc] = "backward"; cols[nc++] = UI_COL_DIM; }
            if (last && !(f & PL_DEAD)) {
                if (C->status == CH_BLOCKED_ZERO) { labels[nc] = "strict end (BLOCKED_ZERO)"; cols[nc++] = UI_COL_BLOCKED; }
                else if (C->status == CH_CAPPED) { labels[nc] = "last computed (capped)"; cols[nc++] = UI_COL_CAPPED; }
                else if (C->status == CH_CANCELLED) { labels[nc] = "last computed (cancelled)"; cols[nc++] = UI_COL_WARN; }
                else if (C->status == CH_LOOP && C->loop_len > 1) { labels[nc] = "last before the ring closes"; cols[nc++] = UI_COL_RING; }
            }
            {
                /* the selected word hit spans this planet (app_set_word_hit fills word_planets; pv flags stay as computed) */
                bool word = so->pv && planet < C->count && (so->pv[planet].flags & VIS_WORD_HIT);
                for (uint32_t w = 0; !word && A->word_planets && w < A->n_word_planets; w++) word = A->word_planets[w] == planet;
                if (word) { labels[nc] = "selected word hit"; cols[nc++] = UI_COL_GOLD; }
            }
            if (!nc) { labels[nc] = "no flags"; cols[nc++] = UI_COL_DIM; }
            pn_chips(ui, labels, cols, nc);
            pn_tooltip_last(ui, "start: your matrix P_0 \xC2\xB7 zero-inversion ring: the round that made this planet inverted a 0 "
                                "entry (SPEC 3.4) \xC2\xB7 symmetric copy: P = g\xC2\xB7P_0 (SPEC 3.5) \xC2\xB7 dead: singular, ends "
                                "the chain \xC2\xB7 root: first planet of the backward walk (SPEC 3.3) \xC2\xB7 strict end / last "
                                "computed: the chain ends or stopped at this planet");
        }
        if (HT.k >= 0 && HT.trace[0]) {
            const dict *D = A->U.D ? A->U.D : A->D;
            const char *wd = D ? dict_word(D, so->hits[HT.k].v[A->word_hit].id) : NULL;
            pn_kv(ui, kw, "Word hit", UI_COL_GOLD, "%s (%s): %s", wd ? wd : "?", PN_STREAM_SHORT[HT.k], HT.trace);
            pn_tooltip_last(ui, "The letters of the selected hit on this planet, traced to the matrix entries / 2x2 minors / "
                                "determinant that produced them (gold cells below; SPEC 4.4)");
        }
        {
            const bool loop = C->status == CH_LOOP && C->count > 1u;   /* a fixed point has no other planet (B9) */
            const bool has_prev = planet > 0 || loop, has_next = planet + 1u < C->count || loop;
            float wd[4];
            wd[0] = 0.0f; wd[1] = 0.0f; wd[2] = 0.0f; wd[3] = 0.0f;
            ui_layout_row(ui, 4, wd, 0);
            if (ui_button_ex(ui, "\xE2\x86\x90 Prev", UI_COL_ACCENT, has_prev))
                app_select_planet(A, planet > 0 ? planet - 1u : C->count - 1u, true);
            pn_tooltip_last(ui, "Previous planet (PgUp)");
            if (ui_button_ex(ui, "Next \xE2\x86\x92", UI_COL_ACCENT, has_next))
                app_select_planet(A, planet + 1u < C->count ? planet + 1u : 0u, true);
            pn_tooltip_last(ui, "Next planet (PgDn)");
            if (ui_button_ex(ui, "Start", UI_COL_GOOD, planet != C->start_index)) app_select_planet(A, C->start_index, true);
            pn_tooltip_last(ui, "Fly to the start P_0");
            if (C->back_root_found) {
                if (ui_button_ex(ui, "Root", UI_COL_CAPPED, planet != 0)) app_select_planet(A, 0, true);
                pn_tooltip_last(ui, "Fly to the root (first planet of the backward walk)");
            } else if (C->status == CH_BLOCKED) {
                if (ui_button_ex(ui, "Dead", UI_COL_BLOCKED, planet != C->count - 1u)) app_select_planet(A, C->count - 1u, true);
                pn_tooltip_last(ui, "Fly to the dead planet (the singular matrix that blocks the chain)");
            } else {
                if (ui_button_ex(ui, "Fly to", UI_COL_ACCENT, true)) app_select_planet(A, planet, true);
                pn_tooltip_last(ui, "Fly to this planet (F)");
            }
            pn_row1(ui);
        }
    }

    /* ---- the matrix ---- */
    {
        static const char *fmts[3] = { "decimal", "hex", "polynomial" };
        int cur = pn_style_for(F);
        float wd[2];
        float wd3[3];
        ui_heading(ui, "Matrix P_%lld (%u\xC3\x97%u circulant)", pn_round(so, planet), PC.n, PC.n);
        (void)wd;
        wd3[0] = roundf(64.0f * s);
        wd3[1] = roundf(170.0f * s);
        wd3[2] = 0.0f;
        ui_layout_row(ui, 3, wd3, 0);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Numbers");
        if (ui_combo(ui, "##efmt", &cur, fmts, 3)) app_set_number_format(A, cur);
        pn_tooltip_last(ui, "The number format of every math value (decimal by default; Settings > Display has the same choice): "
                            "canonical integer, hex, or polynomial in x (SPEC 1.3)");
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "row i is row 0 shifted i places right");
        pn_row1(ui);
        planet_cache(so, planet);
        circ_grid(A, (const char (*)[96])PC.rowt, PC.row_zero, PC.n, F, PC.buf, "P", HT.k == XS_ROW ? HT.row_mask : 0u);
    }
    /* ---- inverse: what the next round does with it (or why there is no next round) ---- */
    {
        const char *estep = C->rule == RULE_FROB ? "the entrywise Frobenius x \xE2\x86\x92 x^p" :
                            C->rule == RULE_INV_FROB ? "the entrywise x \xE2\x86\x92 x^-p" : "the entrywise inverse";
        const char *hstep = C->rule == RULE_FROB ? "x \xE2\x86\x92 x^p" : C->rule == RULE_INV_FROB ? "x \xE2\x86\x92 x^-p"
                                                                                                   : "entrywise inverse";
        const long long r = pn_round(so, planet);
        bool any0 = false;
        for (i = 0; PC.inv_ok && i < PC.n; i++) any0 = any0 || PC.inv_zero[i];
        {
            /* the heading in full when it fits the inspector; else without the remark in brackets (the chips above say
               "fixed point" / the outcome already), then without the name of the step (1280 x 720) */
            const bool closes = PC.inv_ok && next_exists && last && C->status == CH_LOOP;
            pn_layout Lw;
            char hd[200];
            float maxw;
            pn_layout_get(A, &Lw);
            maxw = Lw.insp_w - 2.0f * Lw.pad - roundf(24.0f * Lw.s);
            if (closes && C->loop_len == 1)
                snprintf(hd, sizeof hd, "Inverse I(P_0) \xE2\x86\x92 %s gives P_1 = P_0 (a fixed point)", hstep);
            else if (closes)
                snprintf(hd, sizeof hd, "Inverse I(P_%lld) \xE2\x86\x92 %s gives P_%lld = P_0 (the ring closes)", r, hstep, r + 1);
            else if (PC.inv_ok && next_exists)
                snprintf(hd, sizeof hd, "Inverse I(P_%lld) \xE2\x86\x92 %s gives P_%lld", r, hstep, r + 1);
            else snprintf(hd, sizeof hd, "Inverse I(P_%lld)", r);
            if (ui_text_width(ui, UI_FONT_LABEL, hd) > maxw) {
                char *br = strstr(hd, " (");
                if (br) *br = '\0';
            }
            if (ui_text_width(ui, UI_FONT_LABEL, hd) > maxw && PC.inv_ok && next_exists)
                snprintf(hd, sizeof hd, "Inverse I(P_%lld) \xE2\x86\x92 P_%lld%s", r, r + 1, closes ? " = P_0" : "");
            ui_heading(ui, "%s", hd);
        }
        if (PC.inv_ok) circ_grid(A, (const char (*)[96])PC.invt, PC.inv_zero, PC.n, F, PC.buf + (size_t)PC.n * PC.w, "I(P)", 0u);
        else ui_text_ex(ui, UI_FONT_UI, UI_COL_BAD, "P_%lld is singular: it has no inverse, so the chain ends here (the dead planet, "
                                                    "SPEC 3.2).", r);
        if (PC.inv_ok && !next_exists) {
            if (C->status == CH_BLOCKED_ZERO)
                ui_text_ex(ui, UI_FONT_SMALL, UI_COL_BLOCKED, "I(P_%lld) contains a 0: the inverse-strict rule ends the chain here "
                                                              "(BLOCKED_ZERO, SPEC 3.1). There is no P_%lld.", r, r + 1);
            else if (C->status == CH_CAPPED)
                ui_text_ex(ui, UI_FONT_SMALL, UI_COL_CAPPED, "The last planet computed: the chain reached the planet limit here "
                                                             "(capped), so the next round was not computed.");
            else
                ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "The last planet computed: the computation stopped here, so the next "
                                                           "round was not computed.");
        } else if (PC.inv_ok && any0) {
            if (C->rule == RULE_FROB)
                ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "The inverse has 0 entries; the Frobenius step maps 0 to 0 (no inversion).");
            else
                ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "The inverse has 0 entries: the next round applies %s to a 0 (0 stays 0), "
                                                           "a zero-inversion event (SPEC 3.4).", estep);
        }
    }
    /* ---- determinant, invariants ---- */
    ui_heading(ui, "Determinant and invariants");
    pn_kv_font(ui, kw, "det", UI_FONT_MONO, (HT.k == XS_DET && HT.det) ? UI_COL_GOLD : PC.det_zero ? UI_COL_BAD : UI_COL_TEXT, "%s", PC.dett);
    if (HT.k == XS_DET && HT.det) pn_tooltip_last(ui, "The DET letter of this planet belongs to the selected word hit");
    if (PC.detinfo[0]) pn_kv(ui, kw, PC.det_zero ? "" : "det value", UI_COL_DIM, "%s", PC.detinfo);
    pn_kv_font(ui, kw, "J / K / R / u", PC.jk_ok ? UI_FONT_MONO : UI_FONT_UI, PC.jk_ok ? UI_COL_TEXT : UI_COL_DIM, "%s", PC.jk);
    pn_kv(ui, kw, "Subfield", UI_COL_TEXT, "degree %u of %u (the entries of this planet lie in GF(%u^%u))", PC.subdeg, F->k, F->p, PC.subdeg);
    /* ---- letters ---- */
    ui_heading(ui, "Letters of this planet (%s)", letter_mode_name(A->U.set.letters));
    for (i = 0; i < XS_COUNT; i++) {
        uint64_t la, lb;
        if (!so->xs[i].text) pn_kv(ui, kw, PN_STREAM_SHORT[i], UI_COL_DIM, "stream not built");
        else if (!pn_planet_letters(&so->xs[i], planet, &la, &lb))
            pn_kv(ui, kw, PN_STREAM_SHORT[i], UI_COL_DIM, "outside the stream (limited to keep memory bounded)");
        else letters_row(A, kw, PN_STREAM_SHORT[i], so, (int)i, la, lb, i == XS_MICRO ? PC.pairs : 0u);
    }
    /* ---- minors ---- */
    {
        const uint32_t m2 = mat_minor2_count(PC.n);
        ui_heading(ui, "2\xC3\x97" "2 minors: C(%u,2)\xC2\xB2 = %u (MICRO stream)", PC.n, m2);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "rows = row pair (r1,r2), columns = column pair (c1,c2); "
                                                  "minor = a[r1][c1] a[r2][c2] - a[r1][c2] a[r2][c1] (SPEC 4.3); the MICRO letters "
                                                  "above follow the rows of this grid, one group per row pair");
        minors_grid(A, F, HT.k == XS_MICRO ? HT.mcell : NULL);
        if (PC.shown < PC.pairs)
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "Showing %u of %u row and column pairs; the export has all minors.", PC.shown,
                       PC.pairs);
    }
}

/* ============================================================================================== math === */
static const struct { const char *stmt; int st; uint32_t n; } RESEARCH[] = {
    { "3\xC3\x97" "3: three rounds return the transpose of the start with rows/columns rescaled (any ring). Iyudu-Shkarin; "
      "verified on 8,635 GF(256) tests.", PN_CITED, 3 },
    { "3\xC3\x97" "3 circulant loop lengths divide 6\xC2\xB7(q-1) (verified on GF(256)).", PN_VERIFIED, 3 },
    { "General 5\xC3\x97" "5 circulants: degree growth \xCE\xBB = (7+3\xE2\x88\x9A" "5)/2 (chaotic). Angl\xC3\xA8s d'Auriac et al.", PN_CITED, 5 },
    { "General 5\xC3\x97" "5 over GF(27): no conserved quantity up to degree 8.", PN_VERIFIED, 5 },
    { "Symmetric 5\xC3\x97" "5 (a,b,c,c,b): F = U/Y conserved in every characteristic, U = (a\xC2\xB2+bc)(b\xC2\xB2+bc+c\xC2\xB2) - "
      "3abc(b+c), Y = a(b+c)(b\xC2\xB2+c\xC2\xB2) - 2bc(a\xC2\xB2+bc) (GF(27), GF(256), GF(125), GF(101)).", PN_VERIFIED, 5 },
    { "6\xC3\x97" "6 in characteristic 2 is invertible iff the 3\xC3\x97" "3 circulant of pair sums c_r + c_(r+3) is (proven); in "
      "characteristic 3 iff S_0 \xE2\x89\xA0 \xC2\xB1S_1, the even/odd position sums (verified).", PN_PROVEN, 6 },
    { "Symmetric 6\xC3\x97" "6 (a,b,c,d,c,b), characteristic 2: H\xE2\x82\x81 = a/d + d/a and H\xE2\x82\x82 = (ab+cd)\xC2\xB3/"
      "[ad(a+c)(b+d)(b+c)\xC2\xB2] conserved (GF(16), GF(64), GF(256)).", PN_VERIFIED, 6 },
    { "Symmetric 6\xC3\x97" "6, characteristic 3: F\xE2\x82\x83 = ((ad)\xC2\xB2+(bc)\xC2\xB2+(ad+bc)(ab+cd))/(ab-cd)\xC2\xB2 conserved "
      "(GF(27), GF(729)).", PN_VERIFIED, 6 },
    { "Random general 6\xC3\x97" "6 over GF(256): a loop about 1 in 6,000; general 5\xC3\x97" "5 about 0.2%; mirror strings about "
      "33-38%.", PN_OBSERVED, 0 },
    { "Most general 5\xC3\x97" "5 loops pass through two bounce points (E(x) or I(x) a symmetric copy of x): 8 of 13.", PN_OBSERVED, 5 },
};

static void kind_text(const galaxy *g, const solar *so, bool ready, char *buf, size_t n)
{
    uint64_t q = 0;
    if (ready && so) {
        const gf_field *F = &so->F;
        if (F->kind == GF_PRIME) snprintf(buf, n, "integers mod p (GF_PRIME)%s", F->inv_tab ? ", inverse table" : ", inverses by extended Euclid");
        else if (F->kind == GF_TABLE) snprintf(buf, n, "log/antilog tables (GF_TABLE), generator %u, 1 limb per element", F->gen);
        else snprintf(buf, n, "polynomial arithmetic mod the IRR (GF_POLY), %u limbs per element", F->w);
        return;
    }
    if (g->k == 1) snprintf(buf, n, "integers mod p (GF_PRIME)");
    else if (gfx_ipow_u64(g->p, g->k, &q) && q <= GF_TABLE_MAX_Q) snprintf(buf, n, "log/antilog tables (GF_TABLE), 1 limb per element");
    else snprintf(buf, n, "polynomial arithmetic mod the IRR (GF_POLY), %u limbs per element", g->k);
}

void pn_tab_math(app *A, const pn_subject *S)
{
    ui_ctx *ui = A->ui;
    const float s = g_s, kw = roundf(118.0f * s);
    const galaxy *g = S->g;
    const solar *so = S->s;
    char t[640], cnt[64];
    uint32_t n = enc_matrix_size(&A->U.sym, A->U.set.nmode, A->U.set.fixed_n);
    if (S->ready && so) n = so->chain.n;

    ui_heading(ui, "Field");
    field_title(g, t, sizeof t);
    pn_kv(ui, kw, "GF(q)", UI_COL_TEXT, "%s", t);
    {
        char q[64];
        if (g->q) pn_u64(g->q, q, sizeof q);
        else {
            char sci[64];
            pn_sci(g->log2q * 0.30102999566398119521, 3, sci, sizeof sci);
            snprintf(q, sizeof q, "%s (log10 q = %.4f, %.2f bits)", sci, g->log2q * 0.30102999566398119521, g->log2q);
        }
        pn_kv(ui, kw, "p, k, q", UI_COL_TEXT, "p = %u (characteristic), k = %u (degree), q = p^k = %s", g->p, g->k, q);
    }
    kind_text(g, so, S->ready, t, sizeof t);
    pn_kv(ui, kw, "Arithmetic", UI_COL_TEXT, "%s (SPEC 1.7)", t);
    {
        uint32_t d[64], nd = gfx_divisors_u32(g->k, d, 64), i;
        size_t used = 0;
        t[0] = '\0';
        for (i = 0; i < nd; i++) {
            int w;
            if (d[i] == 1) w = snprintf(t + used, sizeof t - used, "%sGF(%u)", used ? ", " : "", g->p);
            else w = snprintf(t + used, sizeof t - used, "%sGF(%u^%u)", used ? ", " : "", g->p, d[i]);
            if (w < 0 || (size_t)w >= sizeof t - used) break;
            used += (size_t)w;
        }
        pn_kv(ui, kw, "Subfields", UI_COL_TEXT, "%s: GF(p^d) \xE2\x8A\x86 GF(p^k) iff d | k (proven, SPEC 1.8)", t);
    }
    {
        double l = g->irr_log10;
        if (g->irr_exact_valid && g->irr_exact < 1000000000000000ull) {
            pn_count(l, g->irr_exact, true, cnt, sizeof cnt);
            pn_kv(ui, kw, "IRRs", UI_COL_TEXT, "N_%u(%u) = %s monic irreducible %s (Gauss, SPEC 1.5)", g->p, g->k, cnt,
                  pn_pl(g->irr_exact, "polynomial", "polynomials"));
        } else {
            char sci[64];
            pn_sci(l, 3, sci, sizeof sci);
            pn_kv(ui, kw, "IRRs", UI_COL_TEXT, "N_%u(%u) \xE2\x89\x88 %s, log10 N = %.4f (Gauss, SPEC 1.5)", g->p, g->k, sci, l);
        }
        if (g->k == 1) pn_kv(ui, kw, "", UI_COL_DIM, "a prime field has exactly one solar system, x (SPEC 1.2)");
        else if (g->solars && g->sampled) {
            char a[32];
            pn_u64(g->n_solar, a, sizeof a);
            pn_kv(ui, kw, "Solar systems", UI_COL_TEXT, "a deterministic sample of %s (seed %llu; Rabin's test, SPEC 1.6 and 8.2)", a,
                  (unsigned long long)A->U.set.sample_seed);
        } else if (g->solars) {
            pn_kv(ui, kw, "Solar systems", UI_COL_TEXT, "all of them, in increasing code order (SPEC 1.4)");
        }
    }

    if (so) {
        ui_heading(ui, "Solar system (IRR)");
        pn_kv_font(ui, kw, "Label", UI_FONT_MONO, UI_COL_TEXT, "%s", so->label);
        pn_kv(ui, kw, "Polynomial", UI_COL_TEXT, "%s", so->form);
        {
            uint64_t code;
            if (poly_code_u64(g->p, g->k, so->irr, &code))
                pn_kv(ui, kw, "Code", UI_COL_TEXT, "%llu = \xE2\x88\x91 f_i p^i including the leading term (SPEC 1.4)", (unsigned long long)code);
        }
        pn_kv(ui, kw, "Weight", UI_COL_TEXT, "%u nonzero coefficients", so->weight);
        pn_kv(ui, kw, "Primitive", so->primitive_known ? UI_COL_TEXT : UI_COL_DIM, "%s",
              so->primitive_known ? (so->primitive ? "yes: x generates the multiplicative group GF(q)*" : "no: x does not generate GF(q)*")
                                  : "unknown: q - 1 does not factor within 64 bits");
        pn_kv(ui, kw, "Meaning", UI_COL_DIM, "the field is GF(%u)[x]/(f); the same input digits are different abstract elements under "
              "different IRRs, which is why the chains of one galaxy differ (SPEC 1.2)", g->p);
    }

    ui_heading(ui, "Theorems used here");
    {
        const chain_t *C = S->ready ? &so->chain : NULL;
        char e[600];
        pn_status_row(ui, PN_PROVEN, "Injectivity (SPEC 3.2): I and E are bijections, so R = E\xE2\x88\x98I is injective and the first "
                                     "repeated planet is always P_0: loop detection compares with the start only.", true);
        if (C && C->sym.found) {
            pn_symcopy_text(&so->F, &C->sym, C->n, e, sizeof e);
            snprintf(t, sizeof t, "Symmetry forces a loop (SPEC 3.5): reaching g\xC2\xB7P_0 makes the chain a ring whose length is a "
                     "multiple of the first such round. Here P_%u = %s, and the ring has %u %s = %u \xC3\x97 %u.", C->sym.round, e,
                     C->loop_len, pn_pl(C->loop_len, "planet", "planets"), C->sym.round, C->sym.round ? C->loop_len / C->sym.round : 0u);
            pn_status_row(ui, PN_PROVEN, t, true);
        } else {
            pn_status_row(ui, PN_PROVEN, "Symmetry forces a loop (SPEC 3.5): if a planet equals g\xC2\xB7P_0 for a scaling, rotation, "
                                         "reflection, multiplier or Frobenius g, the chain is a ring.", false);
        }
        if (C && C->status == CH_LOOP) {
            uint32_t bl;
            gf_limb *mu;
            uint64_t per;
            if (det_blocks(so, &bl, &mu, &per)) {
                char m[200], pp[32];
                pn_elem(&so->F, mu, pn_style_for(&so->F), false, m, sizeof m);
                pn_u64(per, pp, sizeof pp);
                snprintf(t, sizeof t, "DET blocks (SPEC 4.2): det(\xCE\xBB\xC2\xB7rot^s(c)) = \xCE\xBB^n (-1)^(s(n-1)) det(c), so a copy at "
                         "round k makes the DET stream blocks of k values times \xCE\xBC. Here blocks of %u %s \xC3\x97 %s, period %s.",
                         bl, pn_pl(bl, "value", "values"), m, pp);
                pn_status_row(ui, PN_PROVEN, t, true);
            } else {
                pn_status_row(ui, PN_PROVEN, "DET blocks (SPEC 4.2): after a symmetric copy at round k the determinant stream comes "
                                             "in blocks of k values (no such structure in this ring).", false);
            }
        } else {
            pn_status_row(ui, PN_PROVEN, "DET blocks (SPEC 4.2): after a symmetric copy at round k the determinant stream comes in "
                                         "blocks of k values, each the previous times a constant \xCE\xBC.", false);
        }
        {
            bool applies = S->ready && so->sinfo.subfield_degree && so->sinfo.subfield_degree < g->k;
            pn_status_row(ui, PN_PROVEN, "Confinement (SPEC 1.8): a chain never leaves the subfield generated by its start.", applies || g->k == 1);
        }
        if (S->ready && so->sinfo.singular)
            pn_status_row(ui, PN_PROVEN, "Singular start (SPEC 2.3): a common factor of t^n - 1 and the column polynomials makes the "
                                         "start singular under every IRR of the galaxy.", true);
        pn_status_row(ui, PN_PROVEN, "Characteristic 2, 4\xC3\x97" "4: det C(c) = (c0+c1+c2+c3)^4, since t^4 - 1 = (t - 1)^4 (SPEC 4.2).",
                      g->p == 2 && n == 4);
        pn_status_row(ui, PN_PROVEN, "Minors (SPEC 4.3): C\xE2\x82\x82(AB) = C\xE2\x82\x82(A)C\xE2\x82\x82(B) (Cauchy-Binet), det C\xE2\x82\x82(A) = det(A)^(n-1); "
                                     "the minors of a circulant are invariant under shifting all four indices.", true);
        pn_status_row(ui, PN_VERIFIED, "J never changes along a chain; K changes only at zero-inversion events (SPEC 5.2).",
                      g->p == 2 && n == 4);
        pn_status_row(ui, PN_CONVENTION, "Termination (SPEC 3.2): blocked at round r = P_r singular (kept as the dead planet); ring = "
                                         "P_L = P_0; capped = neither within the planet limit.", true);
    }

    ui_heading(ui, "Research notes (SPEC 6)");
    ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Bright: applies to the current matrix size %u\xC3\x97%u.", n, n);
    {
        size_t i;
        for (i = 0; i < sizeof RESEARCH / sizeof RESEARCH[0]; i++)
            pn_status_row(ui, RESEARCH[i].st, RESEARCH[i].stmt, RESEARCH[i].n == n || (RESEARCH[i].n == 0 && (n == 5 || n == 6)));
    }
}
