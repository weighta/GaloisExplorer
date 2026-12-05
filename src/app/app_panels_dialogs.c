/* app_panels_dialogs.c - search popup (Ctrl+F), settings, the heavy-galaxy estimate dialog and the add-field dialog.
 * Owner: app-panels. Only one dialog is shown at a time (pn_modal_owner: estimate > add field > settings > search >
 * help); every dialog is a ui modal, so Esc cancels it without reaching the app's "up one level".
 *
 * Settings edit a draft copy of A->set; Apply copies it and applies it to the open universe at once (app_apply_row:
 * the place is kept, what is open is recomputed), or rebuilds the universe when the field range or the sampling changes
 * (app_rebuild: the explosion plays, added fields are kept); a row draft that cannot be applied leaves the settings on the
 * applied row (M46). The number format, the device and the heavy-galaxy threshold apply at once (also to the universe's
 * own settings copy, which jobs copy when they are submitted). Loading a word list rebuilds the shared dictionary, so it
 * is allowed only while no job is alive, the orphans of a row change included (jobs read the dictionary). The search
 * drops the results that name a hidden galaxy and says how many (M22); the estimate dialog recomputes in place after a
 * row change (M38). */
#include "app_panels_int.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float g_s = 1.0f;

static float minf_(float a, float b) { return a < b ? a : b; }

static void bump_dpi(const app *A) { g_s = A->dpi > 0.25f ? A->dpi : 1.0f; }

static bool parse_u64_text(const char *s, uint64_t *v)
{
    uint64_t x = 0;
    bool any = false;
    while (*s == ' ') s++;
    for (; *s; s++) {
        if (*s == ',' || *s == '_' || *s == '\'') continue;          /* 200,000 */
        if (*s == ' ') { while (*s == ' ') s++; if (*s) return false; break; }
        if (*s < '0' || *s > '9') return false;
        if (x > (UINT64_MAX - 9u) / 10u) return false;
        x = x * 10u + (uint64_t)(*s - '0');
        any = true;
    }
    if (any) *v = x;
    return any;
}

/* ============================================================================================= search === */
static struct {
    char q[128], last_q[128];
    search_result res[128];
    size_t n;
    int sel;
    bool was_open;
    int disp[160];          /* >= 0: result index; < 0: header of kind (-1 - kind) */
    int ndisp;
    uint32_t hidden;        /* matches in galaxies that cannot hold the row (dropped, M22) */
    uint32_t vis_version;   /* the query runs again when the hidden flags change */
} SR;

static const char *const SR_KIND[4] = { "Galaxies", "Solar systems", "Planets", "Words" };

static void search_go(app *A, const search_result *r)
{
    A->show_search = false;
    switch (r->kind) {
    case SR_GALAXY:
        app_open_galaxy(A, r->gi, false);
        break;
    case SR_SOLAR:
        app_open_solar(A, r->gi, r->si);
        break;
    case SR_PLANET:
        app_open_solar(A, r->gi, r->si);
        if (r->planet != UINT32_MAX) app_select_planet(A, r->planet, true);
        A->tab = TAB_PLANET;
        break;
    case SR_WORD: {
        /* select the word hit itself (gold path, highlighted letters), not only its first planet */
        const solar *s;
        bool done = false;
        app_open_solar(A, r->gi, r->si);
        s = app_focused_solar(A);
        if (s && r->gi < A->U.ng && A->U.g[r->gi].solars && s == &A->U.g[r->gi].solars[r->si]) {
            const dict *D = A->U.D ? A->U.D : A->D;
            char W[128];
            size_t L = 0, h;
            const char *c;
            int k;
            for (c = SR.q; *c && L + 1 < sizeof W; c++)
                if (*c != ' ' && *c != '\t') W[L++] = (char)toupper((unsigned char)*c);
            W[L] = '\0';
            for (k = 0; D && k < XS_COUNT && !done; k++) {
                const xstream *X = &s->xs[k];
                for (h = 0; h < s->hits[k].n && X->text_len; h++) {
                    const char *wd = dict_word(D, s->hits[k].v[h].id);
                    uint32_t pl = 0, sl = 0;
                    if (!wd || strcmp(wd, W) != 0) continue;
                    xstream_locate(X, s->hits[k].v[h].pos % X->text_len, &pl, &sl);
                    if (pl != r->planet) continue;
                    app_set_word_hit(A, k, (int32_t)h);
                    done = true;
                    break;
                }
            }
        }
        if (!done && r->planet != UINT32_MAX) app_select_planet(A, r->planet, true);
        A->tab = TAB_WORDS;
        break;
    }
    default:
        break;
    }
}

static void search_rebuild(app *A)
{
    int k;
    size_t i;
    SR.hidden = 0;
    SR.n = SR.q[0] ? universe_search_ex(&A->U, SR.q, SR.res, sizeof SR.res / sizeof SR.res[0], &SR.hidden) : 0;
    SR.vis_version = A->U.vis_version;
    snprintf(SR.last_q, sizeof SR.last_q, "%s", SR.q);
    SR.ndisp = 0;
    for (k = 0; k < 4; k++) {
        bool any = false;
        for (i = 0; i < SR.n; i++) if ((int)SR.res[i].kind == k) { any = true; break; }
        if (!any) continue;
        if (SR.ndisp < 160) SR.disp[SR.ndisp++] = -1 - k;
        for (i = 0; i < SR.n && SR.ndisp < 160; i++) if ((int)SR.res[i].kind == k) SR.disp[SR.ndisp++] = (int)i;
    }
    /* keyboard selection: the first result in display order */
    SR.sel = -1;
    for (k = 0; k < SR.ndisp; k++) if (SR.disp[k] >= 0) { SR.sel = SR.disp[k]; break; }
}

static void search_row(void *user, ui_ctx *ui, uint32_t row, float x, float y, float w, float h, bool hov, bool sel)
{
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_UI), lhs = ui_font_height(ui, UI_FONT_SMALL);
    int d;
    (void)user; (void)hov; (void)sel;
    if ((int)row >= SR.ndisp) return;
    d = SR.disp[row];
    if (d < 0) {
        const int kind = -1 - d;
        size_t i, c = 0;
        char t[64];
        for (i = 0; i < SR.n; i++) c += (int)SR.res[i].kind == kind;
        snprintf(t, sizeof t, "%s (%u)", SR_KIND[kind], (unsigned)c);
        ui_draw_rect(ui, x, y, w, h, UI_RGBA(0, 0, 0, 255));
        ui_draw_text(ui, UI_FONT_SMALL, x + roundf(8.0f * s), y + h - lhs - roundf(3.0f * s), UI_COL_DIM, t);
        return;
    }
    {
        const search_result *r = &SR.res[d];
        uint32_t col = r->kind == SR_WORD ? UI_COL_GOLD : r->kind == SR_PLANET ? UI_COL_TEXT : UI_COL_TEXT;
        if (d == SR.sel) {                                   /* the keyboard selection: SEL_BG + a white bar */
            ui_draw_rect(ui, x, y, w, h, UI_COL_SEL_BG);
            ui_draw_rect(ui, x + 1.0f, y, roundf(2.0f * s), h, UI_COL_TEXT);
        }
        pn_text_fit(ui, UI_FONT_UI, x + roundf(18.0f * s), y + roundf((h - lh) * 0.5f), w - roundf(26.0f * s), col, r->text);
    }
}

void panels_search(app *A)
{
    ui_ctx *ui = A->ui;
    pn_layout L;
    float w, h;
    bool enter;
    if (!ui || pn_modal_owner(A) != PN_MODAL_SEARCH) { SR.was_open = false; return; }
    {
        static uint64_t drawn_frame = UINT64_MAX;          /* at most once per frame */
        if (drawn_frame == A->frame) return;
        drawn_frame = A->frame;
    }
    bump_dpi(A);
    pn_layout_get(A, &L);
    if (!SR.was_open) SR.last_q[0] = '\x01';               /* re-run the query when the popup opens */
    SR.was_open = true;
    w = minf_(roundf(700.0f * L.s), L.W - roundf(40.0f * L.s));
    h = minf_(roundf(560.0f * L.s), L.H - roundf(60.0f * L.s));
    if (!ui_modal_begin(ui, "search", "Search", w, h)) { A->show_search = false; return; }
    if (A->in.pressed[PK_ESCAPE]) {                        /* "Esc closes": also while typing (ui gives Esc to the field) */
        A->show_search = false;
        ui_modal_end(ui);
        return;
    }
    pn_row1(ui);
    enter = ui_input_text(ui, "GF(2^8), 3301, 0x11B, x^3+2x+1, planet 46, det 35, a word\xE2\x80\xA6##search", SR.q, sizeof SR.q,
                          UI_INPUT_AUTOFOCUS | UI_INPUT_ENTER_RETURNS);
    if (strcmp(SR.q, SR.last_q) != 0 || SR.vis_version != A->U.vis_version) search_rebuild(A);
    {
        const plat_input *in = &A->in;                     /* the frame's input (includes keys simulated by a script) */
        if (SR.n && (in->pressed[PK_DOWN] || in->pressed[PK_UP])) {
            int i, pos = -1, dir = in->pressed[PK_DOWN] ? 1 : -1;
            for (i = 0; i < SR.ndisp; i++) if (SR.disp[i] == SR.sel) { pos = i; break; }
            for (i = pos + dir; i >= 0 && i < SR.ndisp; i += dir)
                if (SR.disp[i] >= 0) { SR.sel = SR.disp[i]; ui_list_scroll_to(ui, "##sres", (uint32_t)i); break; }
        }
    }
    {
        float wd[2];
        wd[0] = 0.0f;
        wd[1] = roundf(100.0f * L.s);
        ui_layout_row(ui, 2, wd, 0);
        if (!SR.q[0]) {
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Fields: GF(2^8), 2^8, GF(256), 256, 3301 (every galaxy of characteristic 3301). "
                                                      "Solar systems: 0x11B, 283, x^3+2x+1. Planets and words of opened solar systems: "
                                                      "planet 46, round -12, det 35, det 0x5C, TIGER.");
        } else {
            char a[24], hid[160] = "";
            pn_u64(SR.n, a, sizeof a);
            if (SR.hidden == 1) snprintf(hid, sizeof hid, " 1 match is in a hidden galaxy (it cannot hold your row).");
            else if (SR.hidden > 1) {
                char hb[24];
                pn_u64(SR.hidden, hb, sizeof hb);
                snprintf(hid, sizeof hid, " %s matches are in hidden galaxies (they cannot hold your row).", hb);   /* M22 */
            }
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "%s result%s%s \xC2\xB7 \xE2\x86\x91 \xE2\x86\x93 choose \xC2\xB7 Enter flies there \xC2\xB7 "
                       "Esc closes. Planets and words are found in opened solar systems.%s",
                       a, SR.n == 1 ? "" : "s", SR.n >= sizeof SR.res / sizeof SR.res[0] ? " (first ones)" : "", hid);
        }
        if (ui_button_ex(ui, "Close", UI_COL_DIM, true)) {
            A->show_search = false;
            pn_row1(ui);
            ui_modal_end(ui);
            return;
        }
        pn_row1(ui);
    }
    {
        uint32_t sel_row = UINT32_MAX;
        int i, r;
        for (i = 0; i < SR.ndisp; i++) if (SR.disp[i] == SR.sel) { sel_row = (uint32_t)i; break; }
        r = ui_list(ui, "##sres", (uint32_t)SR.ndisp, ui_font_height(ui, UI_FONT_UI) + roundf(8.0f * L.s), 0, sel_row, search_row, NULL);
        if (r >= 0 && r < SR.ndisp && SR.disp[r] >= 0) {
            search_go(A, &SR.res[SR.disp[r]]);
            ui_modal_end(ui);
            return;
        }
    }
    if (enter && SR.sel >= 0 && (size_t)SR.sel < SR.n) {
        search_go(A, &SR.res[SR.sel]);
        ui_modal_end(ui);
        return;
    }
    ui_modal_end(ui);
}

/* preset the query (tests; a future "search <text>" script command): the popup shows its results when it opens */
void pn_search_preset(const char *q)
{
    snprintf(SR.q, sizeof SR.q, "%s", q ? q : "");
    SR.last_q[0] = '\x01';
}

/* =========================================================================================== settings === */
enum { NF_PCAP = 0, NF_POLYCAP, NF_ENUM, NF_SAMPLE, NF_SEED, NF_MAXQ, NF_HEAVY, NF_COUNT };
static struct {
    bool was_open;
    universe_settings d;
    char buf[NF_COUNT][24];
    bool bad[NF_COUNT];
    char msg[300];
    uint32_t msg_col;
} ST;

static void settings_load(const app *A)
{
    /* the counts with separators like the ranges beside them (leftovers: "1024" next to "1..100,000"; the fields
       accept commas, parse_u64_text); the seed is an identifier and stays as typed */
    ST.d = A->set;
    pn_u64(ST.d.planet_cap, ST.buf[NF_PCAP], sizeof ST.buf[0]);
    pn_u64(ST.d.poly_planet_cap, ST.buf[NF_POLYCAP], sizeof ST.buf[0]);
    pn_u64(ST.d.enum_limit, ST.buf[NF_ENUM], sizeof ST.buf[0]);
    pn_u64(ST.d.sample_count, ST.buf[NF_SAMPLE], sizeof ST.buf[0]);
    snprintf(ST.buf[NF_SEED], sizeof ST.buf[0], "%llu", (unsigned long long)ST.d.sample_seed);
    pn_u64(ST.d.max_q, ST.buf[NF_MAXQ], sizeof ST.buf[0]);
    snprintf(ST.buf[NF_HEAVY], sizeof ST.buf[0], "%g", ST.d.heavy_seconds);
    memset(ST.bad, 0, sizeof ST.bad);
}

/* label | numeric field; parses into *v when valid (lo..hi). Returns true when the user changed it to a valid value. */
static bool num_row(ui_ctx *ui, int f, const char *label, uint64_t *v, uint64_t lo, uint64_t hi, const char *tip)
{
    float wd[3];
    char id[48];
    bool changed = false;
    wd[0] = 0.0f;
    wd[1] = roundf(150.0f * g_s);
    wd[2] = roundf(150.0f * g_s);
    ui_layout_row(ui, 3, wd, 0);
    ui_text_ex(ui, UI_FONT_UI, UI_COL_TEXT, "%s", label);
    if (tip) pn_tooltip_last(ui, "%s", tip);
    snprintf(id, sizeof id, "##num%d", f);
    if (ui_input_text(ui, id, ST.buf[f], sizeof ST.buf[f], UI_INPUT_NUMERIC | UI_INPUT_MONO)) {
        uint64_t x = 0;
        ST.bad[f] = !parse_u64_text(ST.buf[f], &x) || x < lo || x > hi;
        if (!ST.bad[f]) { *v = x; changed = true; }
    }
    if (tip) pn_tooltip_last(ui, "%s", tip);
    {
        char a[32], b[32];
        pn_u64(lo, a, sizeof a);
        if (hi == UINT64_MAX) snprintf(b, sizeof b, "2^64 - 1");
        else pn_u64(hi, b, sizeof b);
        ui_text_ex(ui, UI_FONT_SMALL, ST.bad[f] ? UI_COL_BAD : UI_COL_DIM, "%s%s..%s", ST.bad[f] ? "must be " : "", a, b);
    }
    pn_row1(ui);
    return changed;
}

static void load_word_list(app *A)
{
    char path[1024] = "";
    dict *D = A->D;
    bool created = false;
    int rc;
    if (A->hidden) {
        snprintf(ST.msg, sizeof ST.msg, "File dialogs are not available in script mode.");
        ST.msg_col = UI_COL_WARN;
        return;
    }
    if (!plat_open_file_dialog("Load a word list", "Word lists (*.txt;*.dic)\0*.txt;*.dic\0All files\0*.*\0", path, sizeof path)) return;
    if (!D) {
        D = dict_new();
        if (!D) { snprintf(ST.msg, sizeof ST.msg, "Out of memory."); ST.msg_col = UI_COL_BAD; return; }
        created = true;
    }
    rc = dict_load_file(D, path, LANG_USER);
    if (rc < 0) {
        snprintf(ST.msg, sizeof ST.msg, "Could not load %s: %s", path, gfx_err_str(rc));
        ST.msg_col = UI_COL_BAD;
        if (created) dict_free(D);
        return;
    }
    {
        int brc = dict_build(D);
        char c[24];
        pn_u64((uint64_t)rc, c, sizeof c);                   /* rc >= 0 here: the words added, with separators */
        if (brc != GFX_OK) {
            snprintf(ST.msg, sizeof ST.msg, "Loaded %s words but building the search automaton failed: %s", c, gfx_err_str(brc));
            ST.msg_col = UI_COL_BAD;
        } else {
            char a[24];
            pn_u64(dict_size(D, LANG_USER), a, sizeof a);
            snprintf(ST.msg, sizeof ST.msg, "Added %s words from %s (%s user words). Solar systems opened from now on search them "
                     "too.", c, path, a);
            ST.msg_col = UI_COL_GOOD;
        }
    }
    if (created) {
        A->D = D;
        if (A->have_universe) A->U.D = D;
    }
    A->dict_words_en = dict_size(D, LANG_EN);
    A->dict_words_de = dict_size(D, LANG_DE);
}

void pn_settings_open_add_field(app *A) { A->show_add_field = true; }

void panels_settings(app *A)
{
    static const char *encs[ENC_COUNT];
    static const char *rules[4];
    static const char *lets[LET_COUNT];
    static const char *sizes[2] = { "row length", "fixed n" };
    ui_ctx *ui = A->ui;
    pn_layout L;
    float w, h, wd[3];
    int i, cur;
    bool busy;
    uint64_t v;
    if (!ui || pn_modal_owner(A) != PN_MODAL_SETTINGS) { ST.was_open = A->show_settings; if (!A->show_settings) ST.was_open = false; return; }
    bump_dpi(A);
    pn_layout_get(A, &L);
    if (!ST.was_open) { settings_load(A); ST.msg[0] = '\0'; }
    ST.was_open = true;
    for (i = 0; i < ENC_COUNT; i++) encs[i] = enc_label(ENC_UI_ORDER[i]);   /* auto, ASCII, UTF-8, UTF-16, numbers, ... */
    for (i = 0; i < 4; i++) rules[i] = chain_rule_name((chain_rule)i);
    for (i = 0; i < LET_COUNT; i++) lets[i] = letter_mode_name((letter_mode)i);
    {
        static uint64_t drawn_frame = UINT64_MAX;          /* at most once per frame (also called from panels_title) */
        if (drawn_frame == A->frame) return;
        drawn_frame = A->frame;
    }
    /* the word-list loader rebuilds the shared dictionary: no job may read it, the orphans of a row change included */
    busy = A->have_universe && universe_jobs_alive(&A->U);
    w = minf_(roundf(780.0f * L.s), L.W - roundf(40.0f * L.s));
    h = minf_(roundf(860.0f * L.s), L.H - roundf(40.0f * L.s));
    /* the action row is a footer pinned under the scrolling content: at 1280x720 Apply / Revert / Close stay visible */
    if (!ui_modal_begin_footer(ui, "settings", "Settings", w, h, L.row_h + 2.0f * L.pad)) {
        A->show_settings = false;
        ST.was_open = false;
        return;
    }

    ui_heading(ui, "Galaxy layout (applies without rebuilding)");
    {
        /* switches the universe without rebuilding it (app_set_layout: positions only, nothing recomputed; a large
           universe is placed by a background task, with the progress bar). The radios show the layout asked for (one
           still being placed included) and the draft follows it, so Apply / Revert never switch it back (the L key and
           the script change it too) */
        const galaxy_layout live = A->have_universe ? A->U.set.layout : A->set.layout;
        galaxy_layout pend = live;
        const bool placing = app_layout_pending(A, &pend);
        const galaxy_layout shown = placing ? pend : live;
        int lay = (int)shown;
        ST.d.layout = shown;
        wd[0] = roundf(160.0f * L.s);
        wd[1] = 0.0f;
        ui_layout_row(ui, 2, wd, 0);
        ui_radio(ui, "Clusters", &lay, LAYOUT_CLUSTERS);
        pn_tooltip_last(ui, "The original layout (default). Hotkey L switches between the two");
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "the fields of each p form a cluster: GF(2^k) at the centre, larger p further out");
        ui_radio(ui, "Colour wheel", &lay, LAYOUT_WHEEL);
        pn_tooltip_last(ui, "SPEC 10 read literally: direction by p, distance by log q. Hotkey L switches between the two");
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "each p is a ray from the centre at distance log q: the prime fields form a ring");
        if (placing) {
            pn_row1(ui);
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "Placing the %s\xE2\x80\xA6 the progress bar shows how far (its Cancel stops "
                       "it); the galaxies stay where they are until then", pend == LAYOUT_WHEEL ? "colour wheel" : "clusters");
        }
        if (lay != (int)shown) {
            app_set_layout(A, (galaxy_layout)lay);
            ST.d.layout = A->set.layout;
        }
        pn_row1(ui);
    }

    ui_heading(ui, "Display (applies at once)");
    {
        /* the one number format of every math value (decimal by default, design B7); the Planet tab's combo is the same
           setting. It changes no result, so it applies at once (never waits for Apply) */
        int nf = pn_numfmt;
        wd[0] = roundf(160.0f * L.s);
        wd[1] = roundf(110.0f * L.s);
        wd[2] = 0.0f;
        ui_layout_row(ui, 4, NULL, 0);
        ui_text_ex(ui, UI_FONT_UI, UI_COL_TEXT, "Numbers");
        ui_radio(ui, "decimal##nf0", &nf, GFX_NUMFMT_DEC);
        pn_tooltip_last(ui, "Canonical integers and decimal codes: 283 for x^8+x^4+x^3+x+1 (default)");
        ui_radio(ui, "hex##nf1", &nf, GFX_NUMFMT_HEX);
        pn_tooltip_last(ui, "Elements in hex (two digits for q \xE2\x89\xA4 256 in characteristic 2), codes 0x... for p = 2 (0x11B)");
        ui_radio(ui, "polynomial##nf2", &nf, GFX_NUMFMT_POLY);
        pn_tooltip_last(ui, "Elements as polynomials in x (codes stay decimal); explanatory sentences stay decimal");
        if (nf != pn_numfmt) { app_set_number_format(A, nf); ST.d.numfmt = nf; }
        pn_row1(ui);
    }

    ui_heading(ui, A->mode == APP_EXPLORE ? "Row and chain (Apply applies them to the open universe at once)" : "Row and chain");
    ui_layout_row(ui, 2, NULL, 0);
    cur = 0;
    for (i = 0; i < ENC_COUNT; i++) if (ENC_UI_ORDER[i] == ST.d.enc) cur = i;
    if (ui_combo(ui, "Encoding##s_enc", &cur, encs, ENC_COUNT) && cur >= 0 && cur < ENC_COUNT) ST.d.enc = ENC_UI_ORDER[cur];
    pn_tooltip_last(ui, "%s", enc_description(ST.d.enc));
    cur = ST.d.nmode == SIZE_STRING_LENGTH ? 0 : 1;
    if (ui_combo(ui, "Matrix size##s_nmode", &cur, sizes, 2)) ST.d.nmode = cur ? SIZE_FIXED : SIZE_STRING_LENGTH;
    pn_tooltip_last(ui, "row length (default): n follows the number of symbols, 2 to 16 (the first 16 are used; the rest is "
                        "ignored, never added in). fixed n: the first n symbols, zero padded (SPEC 2.2)");
    {
        int n = (int)ST.d.fixed_n;
        if (ST.d.nmode == SIZE_FIXED) {
            if (ui_slider_int(ui, "n##s_n", &n, 2, (int)MAT_MAX_N)) ST.d.fixed_n = (uint32_t)n;
            pn_tooltip_last(ui, "n \xC3\x97 n circulants (SPEC 2.2)");
        } else {
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "n = number of symbols, 2..16");
        }
    }
    cur = (int)ST.d.rule;
    if (ui_combo(ui, "Rule##s_rule", &cur, rules, 4)) ST.d.rule = (chain_rule)cur;
    pn_tooltip_last(ui, "Entrywise step of a round (SPEC 3.1)");
    cur = (int)ST.d.letters;
    if (ui_combo(ui, "Letters##s_let", &cur, lets, LET_COUNT)) ST.d.letters = (letter_mode)cur;
    pn_tooltip_last(ui, "mod26: A + v mod 26 \xC2\xB7 mod26-a1: 0 \xE2\x86\x92 '.', v \xE2\x86\x92 A + (v-1) mod 26 \xC2\xB7 runes29: "
                        "Gematria Primus transliteration (SPEC 7.1)");
    pn_row1(ui);
    if (ui_collapsing(ui, "Advanced: element mapping", ST.d.map != MAP_DIRECT)) {
        /* the research mappings (design B2.2): kept for the GF(3301^40) work and SPEC 2.3, out of the main flow */
        int mp = (int)ST.d.map;
        pn_row1(ui);
        ui_radio(ui, "direct (default): each number is one element, exactly as typed", &mp, MAP_DIRECT);
        ui_radio(ui, "spread (research): the numbers become polynomial coefficients", &mp, MAP_SPREAD);
        ui_radio(ui, "pack (research): several symbols per element", &mp, MAP_PACK);
        ui_radio(ui, "auto (research): spread when k > 1 and the alphabet fits GF(p), else direct", &mp, MAP_AUTO);
        ST.d.map = (map_kind)mp;
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "direct: each number is one element, exactly as typed. spread: the numbers become "
                                                  "polynomial coefficients, so a row of small numbers uses the whole extension field "
                                                  "(each galaxy then has its own matrix: the seed panel shows it in a galaxy). pack: "
                                                  "several symbols per element.");
    }

    ui_heading(ui, "Limits and sampling (a new field range or new sampling rebuilds the universe)");
    v = ST.d.planet_cap;
    num_row(ui, NF_PCAP, "Planet limit (small fields)", &v, 1, 100000000ull,
            "Planets per chain for fields with one limb per element (q \xE2\x89\xA4 2^20 or prime): a chain that reaches it is capped (SPEC 8.3)");
    ST.d.planet_cap = (uint32_t)v;
    v = ST.d.poly_planet_cap;
    num_row(ui, NF_POLYCAP, "Planet limit (large fields)", &v, 1, 10000000ull,
            "Planets per chain for GF_POLY fields (large elements, e.g. GF(3301^40)); memory is n\xC2\xB7k\xC2\xB7" "4 bytes per planet");
    ST.d.poly_planet_cap = (uint32_t)v;
    {
        /* memory guard: one opened solar system at the limit, by the estimate's formula (universe_solar_memory: rows,
           flags, the letters of the three streams, the values kept, planet visuals and the renderer's copy, word hits;
           calibrated against measured private bytes) */
        /* (F26) n = the fixed size, else the draft row's n when it parses, else the applied row's, else the largest (16) */
        uint32_t n = 16u;
        if (ST.d.nmode == SIZE_FIXED) n = ST.d.fixed_n;
        else {
            const app_row_info *P = app_row_preview(A);
            if (P->rc == GFX_OK) n = P->row.n;
            else if (A->have_universe) n = A->U.row.n;
        }
        const double bytes = universe_solar_memory(ST.d.letters, n, 1u, ST.d.planet_cap), ram = (double)plat_memory_bytes();
        char mb[48], rb[48];
        pn_bytes(bytes, mb, sizeof mb);                      /* "1009 MB" had no separator (leftovers review) */
        if (ram > 0.0) {
            char g[32];
            pn_u64((uint64_t)floor(ram / 1073741824.0 + 0.5), g, sizeof g);
            snprintf(rb, sizeof rb, "%s GB", g);
        } else rb[0] = '\0';
        pn_row1(ui);
        if (ram > 0.0 && bytes > 0.25 * ram)
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_BAD, "\xE2\x89\x88 %s per opened solar system at this limit (%u\xC3\x97%u): more than a "
                       "quarter of this computer's %s of memory. A chain this long may exhaust it; lower the limit.", mb, n, n, rb);
        else if (rb[0])
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "\xE2\x89\x88 %s per opened solar system at this limit (%u\xC3\x97%u; this computer "
                       "has %s)", mb, n, n, rb);
        else
            ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "\xE2\x89\x88 %s per opened solar system at this limit (%u\xC3\x97%u)", mb, n, n);
    }
    v = ST.d.enum_limit;
    num_row(ui, NF_ENUM, "Enumerate all IRRs up to", &v, 1, 1000000ull,
            "A galaxy with at most this many irreducible polynomials lists all of them; larger ones are sampled (SPEC 8.2)");
    ST.d.enum_limit = (uint32_t)v;
    v = ST.d.sample_count;
    num_row(ui, NF_SAMPLE, "Sample size", &v, 1, 100000ull, "Solar systems sampled in a huge galaxy (deterministic, SPEC 8.2)");
    ST.d.sample_count = (uint32_t)v;
    v = ST.d.sample_seed;
    num_row(ui, NF_SEED, "Seed", &v, 0, UINT64_MAX, "Seed of the IRR sampler and of the shuffle baselines (stream k uses seed + k)");
    ST.d.sample_seed = v;
    v = ST.d.max_q;
    num_row(ui, NF_MAXQ, "Universe: every q up to", &v, 4, 16777216ull,
            "The default universe has one galaxy per prime power q \xE2\x89\xA4 this (65,536 gives about 6,600 galaxies; SPEC 8.1)");
    ST.d.max_q = v;

    ui_heading(ui, "Words (Apply recomputes what is open)");
    {
        int ml = (int)ST.d.min_word_len, sh = (int)ST.d.shuffles;
        bool en = (ST.d.lang_mask & (1u << LANG_EN)) != 0, de = (ST.d.lang_mask & (1u << LANG_DE)) != 0,
             us = (ST.d.lang_mask & (1u << LANG_USER)) != 0;
        /* two sliders side by side with a spacer column: the value of the first ("4") must not read as part of the
           second label ("4 Shuffles") */
        {
            float sw3[3];
            sw3[0] = 0.0f;
            sw3[1] = roundf(36.0f * L.s);
            sw3[2] = 0.0f;
            ui_layout_row(ui, 3, sw3, 0);
        }
        if (ui_slider_int(ui, "Min length##s_ml", &ml, 2, 16)) ST.d.min_word_len = (uint32_t)ml;
        pn_tooltip_last(ui, "Shortest word searched (default 4, SPEC 7.3)");
        {
            float sx, sy, sww;
            ui_reserve(ui, 0.0f, &sx, &sy, &sww);           /* the spacer column */
        }
        if (ui_slider_int(ui, "Shuffles##s_sh", &sh, 0, 200)) ST.d.shuffles = (uint32_t)sh;
        pn_tooltip_last(ui, "Random permutations for the chance baseline (default 8, SPEC 7.4); 0 = none");
        ui_layout_row(ui, 4, NULL, 0);
        ui_text_ex(ui, UI_FONT_UI, UI_COL_TEXT, "Languages");
        ui_checkbox(ui, "English", &en);
        ui_checkbox(ui, "German", &de);
        ui_checkbox(ui, "User lists", &us);
        ST.d.lang_mask = (uint8_t)((en ? 1u << LANG_EN : 0u) | (de ? 1u << LANG_DE : 0u) | (us ? 1u << LANG_USER : 0u));
        if (!ST.d.lang_mask) ST.d.lang_mask = (uint8_t)(1u << LANG_EN);
        pn_row1(ui);
    }

    ui_heading(ui, "Compute (applies at once)");
    {
        int dev = (int)ST.d.device;
        const bool gpu = A->gpu_ok && A->gpu.available;
        ui_layout_row(ui, 4, NULL, 0);
        ui_text_ex(ui, UI_FONT_UI, UI_COL_TEXT, "Galaxy batches on");
        ui_radio(ui, "auto", &dev, BATCH_AUTO);
        pn_tooltip_last(ui, "GPU when it is faster for the batch (measured break-even), else the CPU threads");
        ui_radio(ui, "CPU", &dev, BATCH_CPU);
        if (gpu) ui_radio(ui, "GPU", &dev, BATCH_GPU);
        else ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "no CUDA device");
        if ((batch_device)dev != ST.d.device) {
            ST.d.device = (batch_device)dev;
            A->set.device = ST.d.device;
            if (A->have_universe) A->U.set.device = ST.d.device;
        }
        pn_row1(ui);
        v = (uint64_t)(ST.d.heavy_seconds + 0.5);
        if (num_row(ui, NF_HEAVY, "Ask before computing longer than (s)", &v, 1, 86400ull,
                    "Opening a galaxy whose estimate exceeds this asks first (SPEC 8.4)")) {
            ST.d.heavy_seconds = (double)v;                 /* only an edit changes it (a fractional value stays) */
            A->set.heavy_seconds = ST.d.heavy_seconds;
            if (A->have_universe) A->U.set.heavy_seconds = ST.d.heavy_seconds;
        }
    }

    ui_heading(ui, "Dictionary");
    {
        char a[24], b[24], c[24];
        pn_u64(A->D ? dict_size(A->D, LANG_EN) : 0u, a, sizeof a);
        pn_u64(A->D ? dict_size(A->D, LANG_DE) : 0u, b, sizeof b);
        pn_u64(A->D ? dict_size(A->D, LANG_USER) : 0u, c, sizeof c);
        wd[0] = 0.0f;
        wd[1] = roundf(190.0f * L.s);
        ui_layout_row(ui, 2, wd, 0);
        ui_text_ex(ui, UI_FONT_UI, A->D ? UI_COL_TEXT : UI_COL_WARN, "%s English, %s German, %s user words%s", a, b, c,
                   A->D ? "" : " (no dictionary loaded)");
        if (ui_button_ex(ui, "Load word list\xE2\x80\xA6", UI_COL_ACCENT, !busy && !A->hidden)) load_word_list(A);
        if (busy) pn_tooltip_last(ui, "Wait until no job is running: the dictionary is shared with the running jobs");
        else pn_tooltip_last(ui, "One word per line (UTF-8) or a hunspell .dic; searched as the 'user' list");
        pn_row1(ui);
    }

    ui_heading(ui, "Fields");
    {
        wd[0] = roundf(190.0f * L.s);
        wd[1] = 0.0f;
        ui_layout_row(ui, 2, wd, 0);
        if (ui_button_ex(ui, "Add field GF(p^k)\xE2\x80\xA6", UI_COL_ACCENT, A->have_universe)) A->show_add_field = true;
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, A->have_universe ? "Any prime p < 2^32 and degree k \xE2\x89\xA4 128, e.g. GF(3301^40)."
                                                                   : "Explode first: fields are added to a universe.");
        pn_row1(ui);
    }

    if (ST.msg[0]) {
        ui_spacing(ui, roundf(4.0f * L.s));
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_SMALL, ST.msg_col, "%s", ST.msg);
    }
    ui_modal_footer(ui);                                  /* the action row: pinned, never scrolled away */
    {
        bool bad = false;
        float wd4[4];
        for (i = 0; i < NF_COUNT; i++) bad = bad || ST.bad[i];
        wd4[0] = roundf(190.0f * L.s);
        wd4[1] = roundf(110.0f * L.s);
        wd4[2] = 0.0f;                                     /* spacer: Close sits at the right edge */
        wd4[3] = roundf(110.0f * L.s);
        /* (B5.6) Apply: live, unless the field range or the sampling changes (then the universe is rebuilt: the explosion
           plays, the fields you added are kept) */
        const bool explore = A->mode == APP_EXPLORE && A->have_universe;
        const bool new_range = explore && ST.d.max_q != A->U.set.max_q;
        const bool new_sampling = explore && (ST.d.sample_count != A->U.set.sample_count || ST.d.sample_seed != A->U.set.sample_seed ||
                                              ST.d.enum_limit != A->U.set.enum_limit);
        wd4[0] = roundf((new_range || new_sampling ? 300.0f : 190.0f) * L.s);
        ui_layout_row(ui, 4, wd4, 0);
        if (ui_button_ex(ui, new_range ? "Apply (rebuilds: new field range)" : new_sampling ? "Apply (rebuilds: new sampling)" : "Apply",
                         UI_COL_ACCENT, !bad)) {
            const universe_settings keep_draft = A->set;     /* the row field's draft settings */
            A->set = ST.d;
            ST.msg[0] = '\0';
            if (!explore) {
                A->show_settings = false;
                ST.was_open = false;
            } else if (new_range || new_sampling) {
                A->show_settings = false;
                ST.was_open = false;
                app_rebuild(A);
            } else if (app_row_preview(A)->rc == GFX_OK) {
                char why[200];
                A->show_settings = false;
                ST.was_open = false;
                if (!app_apply_row(A, why, sizeof why) && why[0]) snprintf(A->status_line, sizeof A->status_line, "%s", why);
            } else {
                /* (F7) the row field holds a draft that cannot be applied: the settings go to the applied row (its text and
                   enc / nmode / fixed_n / map), through the same place logic; the draft stays a draft (M46) */
                static char draft_text[2048];
                char why[200], cur_row[160];
                const app_row_info *P = app_row_preview(A);
                snprintf(why, sizeof why, "%s", P->why);
                snprintf(draft_text, sizeof draft_text, "%s", A->input);
                snprintf(A->input, sizeof A->input, "%s", A->U.input ? A->U.input : "");
                A->set.enc = A->U.set.enc;
                A->set.nmode = A->U.set.nmode;
                A->set.fixed_n = A->U.set.fixed_n;
                A->set.map = A->U.set.map;
                (void)app_apply_row(A, NULL, 0);
                snprintf(cur_row, sizeof cur_row, "%.120s", A->U.input ? A->U.input : "");
                snprintf(A->input, sizeof A->input, "%s", draft_text);
                A->set.enc = keep_draft.enc;
                A->set.nmode = keep_draft.nmode;
                A->set.fixed_n = keep_draft.fixed_n;
                A->set.map = keep_draft.map;
                snprintf(ST.msg, sizeof ST.msg, "The row field holds a draft that cannot be applied (%s): the settings were applied to "
                         "the current row \"%s\".", why, cur_row);
                ST.msg_col = UI_COL_WARN;
            }
            ui_modal_end(ui);
            return;
        }
        if (bad) pn_tooltip_last(ui, "Fix the fields marked in red first");
        else if (new_range || new_sampling)
            pn_tooltip_last(ui, "A new field range or new sampling rebuilds the universe (the explosion plays; the fields you added are kept)");
        else if (explore) pn_tooltip_last(ui, "Applies to the open universe at once: the place is kept, what is open is recomputed");
        if (ui_button_ex(ui, "Revert", UI_COL_DIM, true)) { settings_load(A); ST.msg[0] = '\0'; }
        pn_tooltip_last(ui, "Back to the settings in use");
        {
            float sx, sy, sw;
            ui_reserve(ui, 0.0f, &sx, &sy, &sw);
        }
        if (ui_button_ex(ui, "Close", UI_COL_DIM, true)) { A->show_settings = false; ST.was_open = false; }
        pn_row1(ui);
    }
    ui_modal_end(ui);
}

/* ============================================================================================ dialogs === */
static struct {
    char p[16], k[8];
    char key[48];
    bool valid;
    uint32_t pv, kv;
    char info[400];
    uint32_t info_col;
} AF = { "3301", "40", "", false, 0, 0, "", 0 };

static void add_field_check(app *A)
{
    char key[48];
    uint64_t p = 0, k = 0, exact = 0, q = 0;
    double l10 = 0.0;
    /* the row's largest number and the mapping are part of the key: the hidden note (M23) follows a row change */
    snprintf(key, sizeof key, "%s^%s|%llu|%d", AF.p, AF.k, A->have_universe ? (unsigned long long)A->U.row.max_sym : 0ull,
             A->have_universe ? (int)A->U.set.map : -1);
    if (!strcmp(key, AF.key)) return;
    snprintf(AF.key, sizeof AF.key, "%s", key);
    AF.valid = false;
    AF.info_col = UI_COL_BAD;
    if (!parse_u64_text(AF.p, &p) || p < 2 || p > 4294967295ull) { snprintf(AF.info, sizeof AF.info, "p must be a prime 2 \xE2\x89\xA4 p < 2^32."); return; }
    if (!gfx_is_prime_u64(p)) { snprintf(AF.info, sizeof AF.info, "%llu is not prime.", (unsigned long long)p); return; }
    if (!parse_u64_text(AF.k, &k) || k < 1 || k > GF_MAX_K) { snprintf(AF.info, sizeof AF.info, "k must be 1..%u.", GF_MAX_K); return; }
    AF.pv = (uint32_t)p;
    AF.kv = (uint32_t)k;
    AF.valid = true;
    AF.info_col = UI_COL_TEXT;
    {
        char qs[64], cnt[64], ex[64] = "";
        bool fits = poly_count_irreducible(AF.pv, AF.kv, &exact, &l10);
        if (gfx_ipow_u64(p, (uint32_t)k, &q)) pn_u64(q, qs, sizeof qs);
        else pn_sci((double)k * log10((double)p), 2, qs, sizeof qs);
        if (AF.kv == 1) snprintf(cnt, sizeof cnt, "1 solar system (prime field)");
        else if (fits && exact < 1000000000000000ull) pn_count(l10, exact, fits, cnt, sizeof cnt);
        else {
            char sci[64];
            pn_sci(l10, 3, sci, sizeof sci);
            snprintf(cnt, sizeof cnt, "N \xE2\x89\x88 %s", sci);
            snprintf(ex, sizeof ex, " (log10 N = %.4f)", l10);
        }
        snprintf(AF.info, sizeof AF.info, "GF(%u^%u): q = %s \xC2\xB7 %s%s%s", AF.pv, AF.kv, qs, cnt, AF.kv == 1 ? "" : " irreducible polynomials", ex);
        if (A->have_universe) {
            uint32_t i;
            uint64_t qq = 0;
            for (i = 0; i < A->U.ng; i++)
                if (A->U.g[i].p == AF.pv && A->U.g[i].k == AF.kv) {
                    size_t u = strlen(AF.info);
                    snprintf(AF.info + u, sizeof AF.info - u, " \xC2\xB7 already in the universe (Add flies there)");
                    break;
                }
            if (!gfx_ipow_u64(p, (uint32_t)k, &qq)) qq = 0;
            if (!enc_row_fits(A->U.row.max_sym, AF.pv, AF.kv, qq, A->U.set.map)) {
                /* M23: it would be added but hidden (it cannot hold the row) */
                size_t u = strlen(AF.info);
                if (A->U.set.map == MAP_SPREAD && AF.kv >= 2)
                    snprintf(AF.info + u, sizeof AF.info - u, "\nWith the spread mapping GF(%u^%u) needs every number below %u: your "
                             "row's largest is %llu, so it will be hidden.", AF.pv, AF.kv, AF.pv, (unsigned long long)A->U.row.max_sym);
                else
                    snprintf(AF.info + u, sizeof AF.info - u, "\nGF(%u^%u) holds the numbers 0 to %llu: your row's largest is %llu, so it "
                             "will be hidden.", AF.pv, AF.kv, (unsigned long long)(qq - 1u), (unsigned long long)A->U.row.max_sym);
                AF.info_col = UI_COL_WARN;
            }
        }
    }
}

static void modal_add_field(app *A, const pn_layout *L)
{
    ui_ctx *ui = A->ui;
    float w = minf_(roundf(600.0f * L->s), L->W - roundf(40.0f * L->s)), wd[4];
    if (!ui_modal_begin(ui, "addfield", "Add field GF(p^k)", w, 0)) { A->show_add_field = false; return; }
    if (A->in.pressed[PK_ESCAPE]) {                        /* Esc cancels even while the p field has the focus */
        A->show_add_field = false;
        ui_modal_end(ui);
        return;
    }
    pn_row1(ui);
    ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "A galaxy for any finite field: p prime (2 \xE2\x89\xA4 p < 2^32), degree 1 \xE2\x89\xA4 k \xE2\x89\xA4 128 "
                                              "(SPEC 1.1). Large fields sample their solar systems.");
    wd[0] = roundf(30.0f * L->s); wd[1] = 0.0f; wd[2] = roundf(30.0f * L->s); wd[3] = roundf(110.0f * L->s);
    ui_layout_row(ui, 4, wd, 0);
    ui_text_ex(ui, UI_FONT_UI, UI_COL_TEXT, "p");
    ui_input_text(ui, "prime##afp", AF.p, sizeof AF.p, UI_INPUT_NUMERIC | UI_INPUT_MONO | UI_INPUT_AUTOFOCUS);
    ui_text_ex(ui, UI_FONT_UI, UI_COL_TEXT, "k");
    ui_input_text(ui, "degree##afk", AF.k, sizeof AF.k, UI_INPUT_NUMERIC | UI_INPUT_MONO);
    pn_row1(ui);
    add_field_check(A);
    ui_text_ex(ui, UI_FONT_UI, AF.info_col, "%s", AF.info);
    {
        static const char *pre[5] = { "GF(3301^40)", "GF(2^32)", "GF(65537)", "GF(7^20)", "GF(2^128)" };
        static const char *pp[5] = { "3301", "2", "65537", "7", "2" };
        static const char *kk[5] = { "40", "32", "1", "20", "128" };
        uint32_t cols[5] = { UI_COL_GOLD, UI_COL_ACCENT, UI_COL_ACCENT, UI_COL_ACCENT, UI_COL_ACCENT };
        int c;
        ui_spacing(ui, roundf(2.0f * L->s));
        pn_caption(ui, "Presets");
        c = pn_chips(ui, pre, cols, 5);
        if (c >= 0) {
            snprintf(AF.p, sizeof AF.p, "%s", pp[c]);
            snprintf(AF.k, sizeof AF.k, "%s", kk[c]);
        }
    }
    ui_spacing(ui, roundf(6.0f * L->s));
    wd[0] = roundf(170.0f * L->s); wd[1] = roundf(110.0f * L->s); wd[2] = 0.0f;
    ui_layout_row(ui, 3, wd, 0);
    if (ui_button_ex(ui, "Add and fly there", UI_COL_ACCENT, AF.valid && A->have_universe)) {
        A->show_add_field = false;
        app_add_field(A, AF.pv, AF.kv);
        ui_modal_end(ui);
        return;
    }
    if (!A->have_universe) pn_tooltip_last(ui, "Explode first: fields are added to a universe");
    if (ui_button_ex(ui, "Cancel", UI_COL_DIM, true)) A->show_add_field = false;
    {
        float x, y, ww;
        ui_reserve(ui, 0.0f, &x, &y, &ww);
    }
    pn_row1(ui);
    ui_modal_end(ui);
}

static void modal_estimate(app *A, const pn_layout *L)
{
    ui_ctx *ui = A->ui;
    const uint32_t gi = A->est_gi;
    const galaxy *g = gi < A->U.ng ? &A->U.g[gi] : NULL;
    const galaxy_estimate *E = &A->est;
    char title[96], a[48], b[48], c[48], d[48];
    float w = minf_(roundf(700.0f * L->s), L->W - roundf(40.0f * L->s)), wd[5];
    const bool gpu = A->gpu_ok && A->gpu.available;
    if (!g) { A->est_modal = false; A->est_in_place = false; return; }
    /* M38: recomputing a galaxy for a new row (in place: no flight) or opening one */
    if (A->est_in_place) snprintf(title, sizeof title, "Recompute %s for this row?", g->name);
    else snprintf(title, sizeof title, "Open %s?", g->name);
    if (!ui_modal_begin(ui, "estimate", title, w, 0)) { A->est_modal = false; A->est_in_place = false; return; }
    pn_row1(ui);
    /* key numbers */
    {
        /* every number with separators (leftovers: "%.3g days" printed 1.23e+03 days, a size of 1,000-1,023 MB had none) */
        if (A->est_measuring) snprintf(a, sizeof a, "measuring\xE2\x80\xA6");
        else {
            char t[40];
            pn_duration(E->est_seconds, t, sizeof t);
            snprintf(a, sizeof a, "%s%s", E->rate_bound ? "up to " : "", t);   /* a bound (leftovers review) */
        }
        if (E->rate_model && !A->est_measuring) {
            const size_t l = strlen(a);
            snprintf(a + l, sizeof a - l, " (model)");
        }
        pn_bytes(E->mem_bytes, b, sizeof b);
        pn_u64(E->to_compute, c, sizeof c);
        if (E->identical) {
            /* every solar system runs the identical chain (SPEC 2.6): to_compute is 1, the card names both numbers so it
               agrees with the text ("All 30 solar systems run the identical chain ... one chain is computed") */
            uint64_t nsys = g->solars ? g->n_solar : g->released ? g->n_released : 0u;
            if (!nsys) {
                if (E->sampled) nsys = A->U.set.sample_count;
                else if (E->irr_exact_valid) nsys = E->irr_exact;
            }
            if (nsys > 1u) {
                char ns[40];
                pn_u64(nsys, ns, sizeof ns);
                snprintf(c, sizeof c, "%s (1 chain)", ns);
            }
        }
        snprintf(d, sizeof d, "%s", E->device == BATCH_GPU ? "GPU" : "CPU");
        {
            const char *keys[4] = { "estimated time", "solar systems", "memory per solar", "device" };
            const char *vals[4];
            float x, y, ww, cw4;
            int i;
            const float lh = ui_font_height(ui, UI_FONT_LABEL), lhs = ui_font_height(ui, UI_FONT_SMALL);
            vals[0] = a; vals[1] = c; vals[2] = b; vals[3] = d;
            ui_reserve(ui, lh + lhs + roundf(14.0f * L->s), &x, &y, &ww);
            cw4 = ww / 4.0f;
            for (i = 0; i < 4; i++) {
                float cx = x + (float)i * cw4;
                ui_draw_rect_outline(ui, cx + 2.0f, y, cw4 - 4.0f, lh + lhs + roundf(14.0f * L->s), 1.0f, PN_COL_CARD_LINE);
                ui_draw_text(ui, UI_FONT_SMALL, cx + roundf(10.0f * L->s), y + roundf(5.0f * L->s), UI_COL_DIM, keys[i]);
                pn_text_fit(ui, UI_FONT_LABEL, cx + roundf(10.0f * L->s), y + roundf(7.0f * L->s) + lhs, cw4 - roundf(20.0f * L->s),
                            i == 0 && E->heavy ? UI_COL_WARN : UI_COL_TEXT, vals[i]);
            }
        }
    }
    ui_spacing(ui, roundf(4.0f * L->s));
    ui_text_ex(ui, UI_FONT_UI, UI_COL_TEXT, "%s", E->text);
    if (A->est_measuring)
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_ACCENT, "Measuring the throughput now that the other jobs are done (a short benchmark, "
                                                     "SPEC 8.4); the time above updates when it is ready.");
    else if (E->rate_model)
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_WARN, "The time is a rough cost-model estimate: other jobs are running, and a benchmark "
                                                   "now would share the cores / GPU with them. It is measured once they finish "
                                                   "(SPEC 8.4).");
    else if (E->rate_bound)
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "The time is an upper bound: a GPU batch call has a fixed cost (memory, the test "
                                                  "of every polynomial) that the short benchmark could not tell apart from the "
                                                  "time per round (SPEC 8.4).");
    ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "%s%s; stars light up as results arrive and the job can be cancelled at any time "
                                              "(partial results are kept).",
               E->rate_model || E->rate_bound || A->est_measuring ? "" : "The time is an estimate from a short measured benchmark (SPEC 8.4). ",
               A->est_in_place ? "Recomputing keeps the listed solar systems and computes every chain summary again for the new row"
                               : "Opening lists the solar systems and computes every chain summary");
    if (E->sampled) {
        /* the sample size with separators (leftovers: "now 1024"); the seed is an identifier, typed as such in Settings
           and mgfe_cli --seed, so it stays as it is */
        char now[32];
        pn_u64(A->U.set.sample_count, now, sizeof now);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Sampled galaxy: a deterministic sample (seed %llu) of the irreducible polynomials; "
                                                  "Sample fewer halves it (now %s).", (unsigned long long)A->U.set.sample_seed, now);
    }
    ui_spacing(ui, roundf(6.0f * L->s));
    wd[0] = 0.0f; wd[1] = 0.0f; wd[2] = 0.0f; wd[3] = 0.0f; wd[4] = 0.0f;
    ui_layout_row(ui, 5, wd, 0);
    {
        /* Compute / Use CPU / Use GPU: recompute in place after a row change (no flight, F5), else open as before */
        int pressed = 0;
        if (ui_button_ex(ui, "Compute", UI_COL_ACCENT, true)) pressed = 1;
        pn_tooltip_last(ui, "Compute on the %s as estimated", E->device == BATCH_GPU ? "GPU" : "CPU");
        if (ui_button_ex(ui, "Use CPU", UI_COL_DIM, true)) {
            A->open_device_once = (int)BATCH_CPU;           /* this galaxy only (Settings keep the device setting) */
            pressed = 2;
        }
        pn_tooltip_last(ui, "Compute this galaxy on the CPU threads (the device setting stays %s)",
                        A->set.device == BATCH_AUTO ? "auto" : A->set.device == BATCH_GPU ? "GPU" : "CPU");
        if (ui_button_ex(ui, "Use GPU", UI_COL_GOOD, gpu)) {
            A->open_device_once = (int)BATCH_GPU;
            pressed = 3;
        }
        if (pressed) {
            const bool in_place = A->est_in_place;
            A->est_modal = false;
            A->est_in_place = false;
            if (in_place) app_recompute_galaxy(A, gi, AC_RECOMPUTE_CONFIRMED);
            else app_open_galaxy(A, gi, true);
            ui_modal_end(ui);
            return;
        }
    }
    pn_tooltip_last(ui, gpu ? "Compute this galaxy on the GPU (the device setting stays as it is)" : "No CUDA device available");
    if (ui_button_ex(ui, "Sample fewer", UI_COL_WARN, E->sampled && A->U.set.sample_count > 1 && !g->solars)) {
        uint32_t nc = A->U.set.sample_count / 2u;
        if (nc < 1) nc = 1;
        A->set.sample_count = nc;
        A->U.set.sample_count = nc;
        universe_estimate(&A->U, gi, &A->est);
        app_estimate_status(A);                             /* the status line kept the first estimate (leftovers) */
    }
    pn_tooltip_last(ui, E->sampled ? (g->solars ? "The sample is already listed; reopen after a rebuild to change it"
                                                : "Halve the number of sampled solar systems and estimate again")
                                   : "This galaxy is not sampled: all its solar systems are computed");
    if (ui_button_ex(ui, "Cancel", UI_COL_DIM, true)) { A->est_modal = false; A->est_in_place = false; }
    pn_row1(ui);
    ui_modal_end(ui);
}

void panels_modals(app *A)
{
    pn_layout L;
    int owner;
    if (!A->ui) return;
    owner = pn_modal_owner(A);
    if (owner != PN_MODAL_EST && owner != PN_MODAL_ADD) return;
    {
        static uint64_t drawn_frame = UINT64_MAX;          /* at most once per frame */
        if (drawn_frame == A->frame) return;
        drawn_frame = A->frame;
    }
    bump_dpi(A);
    pn_layout_get(A, &L);
    if (owner == PN_MODAL_EST) modal_estimate(A, &L);
    else modal_add_field(A, &L);
}
