/* app_panels.c - shared panel helpers (app_panels_int.h), the title screen, the HUD, world labels and the help
 * overlay. Owner: app-panels. docs/APP.md sections 1-3, docs/SPEC.md section 10.
 *
 * All widget state lives in static variables of the app_panels*.c files (app.h is not extended). Nothing here
 * allocates per frame: the title-screen preview and numerology are recomputed only when the text or the encoding
 * changes. */
#include "app_panels_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int pn_numfmt = GFX_NUMFMT_DEC;         /* the number format of math values (pn_layout_get, app_set_number_format) */
static float g_s = 1.0f;                /* dpi scale of the current frame (set by every panels_* entry point) */

static float minf_(float a, float b) { return a < b ? a : b; }
static float maxf_(float a, float b) { return a > b ? a : b; }
static float clampf_(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ================================================================================================ layout === */
void pn_layout_get(const app *A, pn_layout *L)
{
    const float s = A->dpi > 0.25f ? A->dpi : 1.0f;
    const float lh = A->ui ? ui_font_height(A->ui, UI_FONT_UI) : roundf(22.0f * s);
    memset(L, 0, sizeof *L);
    g_s = s;
    pn_numfmt = A->have_universe ? A->U.set.numfmt : A->set.numfmt;   /* every panels pass takes the format here */
    if (pn_numfmt < GFX_NUMFMT_DEC || pn_numfmt > GFX_NUMFMT_POLY) pn_numfmt = GFX_NUMFMT_DEC;
    L->s = s;
    L->W = (float)(A->width > 0 ? A->width : 1);
    L->H = (float)(A->height > 0 ? A->height : 1);
    L->m = roundf(12.0f * s);
    L->row_h = maxf_(roundf(26.0f * s), lh + roundf(7.0f * s));     /* ui.c metrics_init */
    L->pad = roundf(10.0f * s);
    L->bar_h = L->row_h + 2.0f * L->pad;
    L->top = L->m + L->bar_h + roundf(8.0f * s);
    L->bottom = L->H - roundf(30.0f * s);
    L->left_w = clampf_(roundf(L->W * 0.19f), roundf(280.0f * s), roundf(380.0f * s));
    L->insp_w = clampf_(roundf(L->W * 0.25f), roundf(400.0f * s), roundf(520.0f * s));   /* 400: the six tab names fit */
    if (L->W - L->left_w - L->insp_w - 2.0f * L->m < roundf(300.0f * s)) {      /* very narrow windows */
        L->left_w = roundf(L->W * 0.3f);
        L->insp_w = roundf(L->W * 0.38f);
    }
    L->left_x = L->m;
    L->insp_x = L->W - L->m - L->insp_w;
    if (A->mode == APP_EXPLORE) {
        /* explosion (APP.md 1.2): the panels and the top bar slide in once the galaxies have appeared */
        const float r = pn_reveal(A);
        if (r < 1.0f) {
            L->left_x -= (1.0f - r) * (L->left_w + L->m + roundf(24.0f * s));
            L->insp_x += (1.0f - r) * (L->insp_w + L->m + roundf(24.0f * s));
            L->hud_dy = -(1.0f - r) * (L->bar_h + L->m + roundf(12.0f * s));
        }
    }
}

void pn_layout_revealed(const app *A, pn_layout *L)
{
    pn_layout_get(A, L);
    L->left_x = L->m;                                     /* the places the explosion reveal slides the panels to */
    L->insp_x = L->W - L->m - L->insp_w;
    L->hud_dy = 0.0f;
}

float pn_reveal(const app *A)
{
    double t;
    float x;
    if (!A || !(A->explode_time > 0.0)) return 1.0f;
    t = A->time - A->explode_time;
    x = clampf_((float)((t - 0.8) / 0.6), 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

const char *pn_pl(uint64_t v, const char *one, const char *many) { return v == 1 ? one : many; }

void pn_solar_name(const galaxy *g, const solar *s, char *buf, size_t n)
{
    if (!buf || !n) return;
    if (!g || !s) { snprintf(buf, n, "?"); return; }
    if (g->k == 1) { snprintf(buf, n, "x (prime field)"); return; }
    if ((g->p == 2 && pn_numfmt == GFX_NUMFMT_HEX) || !(s->label[0] >= '0' && s->label[0] <= '9')) {
        snprintf(buf, n, "%s", s->label);                    /* the hex code 0x11B, or a hash label f#... */
        return;
    }
    {
        char t[96];
        size_t o = 0;
        for (const char *q = s->form; *q && o + 1 < sizeof t; q++)
            if (*q != ' ') t[o++] = *q;
        t[o] = '\0';
        if (o > 0 && o <= 22 && !strstr(s->form, "...")) snprintf(buf, n, "%s", t);
        else snprintf(buf, n, "c%s", s->label);
    }
}

int pn_modal_owner(const app *A)
{
    if (A->est_modal && A->have_universe && A->mode == APP_EXPLORE) return PN_MODAL_EST;
    if (A->show_add_field) return PN_MODAL_ADD;
    if (A->show_settings) return PN_MODAL_SETTINGS;
    if (A->show_search && A->have_universe && A->mode == APP_EXPLORE) return PN_MODAL_SEARCH;
    if (A->show_help) return PN_MODAL_HELP;
    return PN_MODAL_NONE;
}

/* ============================================================================================ formatting === */
void pn_fmt(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    if (!buf || !n) return;
    va_start(ap, fmt);
    vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    buf[n - 1] = '\0';
}

void pn_u64(uint64_t v, char *buf, size_t n)
{
    char d[32], t[48];
    int nd, i, o = 0;
    if (!buf || !n) return;
    nd = snprintf(d, sizeof d, "%llu", (unsigned long long)v);
    for (i = 0; i < nd; i++) {
        if (i > 0 && (nd - i) % 3 == 0) t[o++] = ',';
        t[o++] = d[i];
    }
    t[o] = '\0';
    snprintf(buf, n, "%s", t);
}

void pn_sci(double log10v, int decimals, char *buf, size_t n)
{
    static const char *const SUP[10] = { "\xE2\x81\xB0", "\xC2\xB9", "\xC2\xB2", "\xC2\xB3", "\xE2\x81\xB4",
                                         "\xE2\x81\xB5", "\xE2\x81\xB6", "\xE2\x81\xB7", "\xE2\x81\xB8", "\xE2\x81\xB9" };
    char ex[96], dg[32];
    double e, m, sc;
    size_t o = 0, i;
    if (!buf || !n) return;
    if (!isfinite(log10v)) { snprintf(buf, n, "?"); return; }
    if (decimals < 0) decimals = 0;
    if (decimals > 6) decimals = 6;
    e = floor(log10v);
    m = pow(10.0, log10v - e);
    sc = pow(10.0, (double)decimals);
    m = floor(m * sc + 0.5) / sc;
    if (m >= 10.0) { m /= 10.0; e += 1.0; }
    snprintf(dg, sizeof dg, "%.0f", e);
    ex[0] = '\0';
    for (i = 0; dg[i] && o + 4 < sizeof ex; i++) {
        const char *sp = dg[i] == '-' ? "\xE2\x81\xBB" : (dg[i] >= '0' && dg[i] <= '9') ? SUP[dg[i] - '0'] : "";
        size_t l = strlen(sp);
        memcpy(ex + o, sp, l);
        o += l;
        ex[o] = '\0';
    }
    snprintf(buf, n, "%.*f \xC3\x97 10%s", decimals, m, ex);
}

void pn_count(double log10v, uint64_t exact, bool exact_valid, char *buf, size_t n)
{
    if (exact_valid && exact < 1000000000000000ull) pn_u64(exact, buf, n);
    else if (isfinite(log10v)) pn_sci(log10v, 2, buf, n);
    else snprintf(buf, n, "?");
}

void pn_q_text(const galaxy *g, char *buf, size_t n)
{
    if (g->q) pn_u64(g->q, buf, n);
    else pn_sci(g->log2q * 0.30102999566398119521, 2, buf, n);
}

void pn_real(double v, char *buf, size_t n)
{
    if (!isfinite(v)) { snprintf(buf, n, "%g", v); return; }
    if (v < 0.0) { char t[48]; pn_real(-v, t, sizeof t); snprintf(buf, n, "-%s", t); return; }
    if (v == floor(v) && v < 1e15) { pn_u64((uint64_t)v, buf, n); return; }
    if (v < 0.01) snprintf(buf, n, "%.2g", v);
    else if (v < 100.0) snprintf(buf, n, "%.2f", v);
    else if (v < 10000.0) {
        /* one decimal, grouped from 1,000 on (leftovers review: "1234.5") - the digits of the rounded value */
        const double r = floor(v * 10.0 + 0.5);
        if (r < 10000.0) snprintf(buf, n, "%.1f", r / 10.0);
        else {
            char t[32];
            pn_u64((uint64_t)(r / 10.0), t, sizeof t);
            snprintf(buf, n, "%s.%d", t, (int)fmod(r, 10.0));
        }
    } else if (v < 1e15) pn_u64((uint64_t)floor(v + 0.5), buf, n);
    else snprintf(buf, n, "%.3g", v);
}

/* a number of days: 3.5, 42.5, 1,234 - the decimal only below 100 (leftovers review: pn_real printed "1234.5") */
static void pn_days(double days, int decimals_below_10, char *buf, size_t n)
{
    if (days < 10.0) snprintf(buf, n, "%.*f", decimals_below_10, days);
    else if (floor(days * 10.0 + 0.5) < 1000.0) snprintf(buf, n, "%.1f", days);
    else if (days < 1e15) pn_u64((uint64_t)floor(days + 0.5), buf, n);
    else pn_sci(log10(days), 1, buf, n);
}

void pn_secs(double s, char *buf, size_t n)        /* number and unit joined by a no-break space (never wrapped apart) */
{
    if (!(s >= 0.0) || !isfinite(s)) snprintf(buf, n, "-");
    else if (s < 0.001) snprintf(buf, n, "<\xC2\xA0" "1\xC2\xA0ms");
    else if (s < 1.0) snprintf(buf, n, "%.0f\xC2\xA0ms", s * 1000.0);
    else if (s < 120.0) snprintf(buf, n, "%.2f\xC2\xA0s", s);
    else if (s < 7200.0) snprintf(buf, n, "%.1f\xC2\xA0min", s / 60.0);
    else if (s < 172800.0) snprintf(buf, n, "%.1f\xC2\xA0h", s / 3600.0);
    else {
        char d[64];
        pn_days(s / 86400.0, 1, d, sizeof d);                          /* 3.5 days, 1,234 days (leftovers) */
        snprintf(buf, n, "%s\xC2\xA0" "days", d);
    }
}

/* an estimated duration as the estimate dialog shows it: 9.11 s, 42.5 s, 4.1 min, 2.5 h, 3.21 days, 1,234 days
   (leftovers: "%.3g days" printed 1.23e+03 days, and the status line's "%.3g s" 1.35e+03 s; the review: %.3g still
   printed 1e+03 days from 999.5 days on) */
void pn_duration(double s, char *buf, size_t n)
{
    if (!(s >= 0.0) || !isfinite(s)) snprintf(buf, n, "unknown");
    else if (s < 10.0) snprintf(buf, n, "%.2f s", s);
    else if (s < 120.0) snprintf(buf, n, "%.1f s", s);
    else if (s < 7200.0) snprintf(buf, n, "%.1f min", s / 60.0);
    else if (s < 172800.0) snprintf(buf, n, "%.1f h", s / 3600.0);
    else {
        char d[64];
        pn_days(s / 86400.0, 2, d, sizeof d);
        snprintf(buf, n, "%s days", d);
    }
}

/* bytes: 512 KB, 29.9 MB, 1.95 GB, 1,234 GB - never four digits without a separator: the unit is chosen from the
   value as printed, so 999.6 KB is 0.98 MB rather than "1000 KB" (leftovers review) */
void pn_bytes(double b, char *buf, size_t n)
{
    if (!(b >= 0.0) || !isfinite(b)) snprintf(buf, n, "?");
    else if (floor(b / 1024.0 + 0.5) < 1000.0) snprintf(buf, n, "%.0f KB", b / 1024.0);
    else if (floor(b / 1048576.0 * 10.0 + 0.5) < 10000.0) snprintf(buf, n, "%.1f MB", b / 1048576.0);
    else if (floor(b / 1073741824.0 * 100.0 + 0.5) < 100000.0) snprintf(buf, n, "%.2f GB", b / 1073741824.0);
    else {
        char d[48];
        pn_u64((uint64_t)floor(b / 1073741824.0 + 0.5), d, sizeof d);
        snprintf(buf, n, "%s GB", d);
    }
}

int pn_style_for(const gf_field *F)
{
    (void)F;                                     /* one setting for every field (design B7.1): decimal by default */
    return pn_numfmt >= GFX_NUMFMT_DEC && pn_numfmt <= GFX_NUMFMT_POLY ? pn_numfmt : GFX_NUMFMT_DEC;
}

/* the longest text of one element: GF_MAX_K = 128 base-p digits of up to 10 places, ", " between them */
#define PN_ELEM_MAX 2048

/* s (len bytes) into buf[n]: whole, or cut after the last coefficient that fits and ended with an ellipsis - never
   inside a number (a cut "2755" would read as the value 275) */
static void elem_fit(const char *s, size_t len, char *buf, size_t n)
{
    size_t cut, i;
    if (len < n) { memcpy(buf, s, len + 1); return; }
    cut = n > 4 ? n - 4 : 0;                                 /* room for U+2026 (3 bytes) and the terminator */
    for (i = cut; i > 0; i--)
        if (s[i - 1] == ',' || s[i - 1] == ' ' || s[i - 1] == '+' || s[i - 1] == '[') break;
    if (i > 0) cut = i;
    while (cut > 0 && s[cut - 1] == ' ') cut--;
    memcpy(buf, s, cut);
    if (cut + 4 <= n) memcpy(buf + cut, "\xE2\x80\xA6", 4);
    else buf[cut] = '\0';
}

void pn_elem(const gf_field *F, const gf_limb *a, int style, bool shrt, char *buf, size_t n)
{
    char t[PN_ELEM_MAX], u[PN_ELEM_MAX];
    size_t len;
    if (!buf || !n) return;
    buf[0] = '\0';
    if (!F || !a) { snprintf(buf, n, "?"); return; }
    if (style == 1 && F->p == 2 && F->q != 0 && F->q <= 256) {
        uint64_t v = 0;
        gf_to_u64(F, a, &v);
        snprintf(buf, n, "%02llX", (unsigned long long)v);    /* bytes: two hex digits (research tables, mgfe_cli) */
        return;
    }
    gf_format(F, a, t, sizeof t, style);
    if (shrt && style == 1 && t[0] == '0' && t[1] == 'x') memmove(t, t + 2, strlen(t + 2) + 1);
    len = strlen(t);
    if (!shrt && t[0] == '[') {
        /* a digit list "[2986,2755,...]_3301": a space after each comma, so wrapped text breaks between the digits of
           two coefficients and never inside one (275 / 5 read as two values) */
        size_t i, o = 0;
        for (i = 0; i < len && o + 2 < sizeof u; i++) {
            u[o++] = t[i];
            if (t[i] == ',') u[o++] = ' ';
        }
        u[o] = '\0';
        elem_fit(u, o, buf, n);
        return;
    }
    elem_fit(t, len, buf, n);
}

void pn_row_text(const gf_field *F, const gf_limb *row, uint32_t n, int style, char *buf, size_t cap)
{
    size_t used = 0;
    uint32_t i;
    char e[PN_ELEM_MAX];
    if (!buf || !cap) return;
    buf[0] = '\0';
    for (i = 0; i < n && F; i++) {
        int w;
        pn_elem(F, row + (size_t)i * F->w, style, false, e, sizeof e);
        w = snprintf(buf + used, cap - used, "%s%s", i ? (style == 2 ? ", " : " ") : "", e);
        if (w < 0 || (size_t)w >= cap - used) {
            /* the row does not fit: stop after the last whole element (never inside a number) with an ellipsis */
            if (used + 5 <= cap) memcpy(buf + used, " \xE2\x80\xA6", 5);
            else buf[used] = '\0';
            break;
        }
        used += (size_t)w;
    }
}

void pn_symcopy_text(const gf_field *F, const chain_symcopy *sc, uint32_t n, char *buf, size_t cap)
{
    char lam[256];
    (void)n;
    if (!sc || !sc->found) { snprintf(buf, cap, "none"); return; }
    pn_elem(F, sc->lambda, pn_style_for(F), false, lam, sizeof lam);
    /* g = lambda * Frob^frob * mult_a * rot^rot (chain.h); trivial parts omitted, as mgfe_cli prints it */
    {
        char t[512];
        size_t u = 0;
        /* a polynomial (or a digit list with spaces) is one factor: in parentheses, so "x^2 + 1 * rot^2(P_0)" cannot be
           read as x^2 + (1 * rot^2(P_0)) */
        const bool paren = strchr(lam, ' ') != NULL || strchr(lam, '+') != NULL;
        int w = paren ? snprintf(t, sizeof t, "(%s) * ", lam) : snprintf(t, sizeof t, "%s * ", lam);
        if (w > 0) u = (size_t)w;
        if (sc->rot && u < sizeof t) { w = snprintf(t + u, sizeof t - u, "rot^%u(", sc->rot); if (w > 0) u += (size_t)w; }
        if (sc->mult != 1 && u < sizeof t) { w = snprintf(t + u, sizeof t - u, "mult_%u(", sc->mult); if (w > 0) u += (size_t)w; }
        if (sc->frob && u < sizeof t) { w = snprintf(t + u, sizeof t - u, "Frob^%u(", sc->frob); if (w > 0) u += (size_t)w; }
        if (u < sizeof t)
            snprintf(t + u, sizeof t - u, "P_0%s%s%s", sc->frob ? ")" : "", sc->mult != 1 ? ")" : "", sc->rot ? ")" : "");
        snprintf(buf, cap, "%s", t);
    }
}

/* ============================================================================================== outcomes === */
int pn_solar_status(const solar *s)
{
    if (!s) return -1;
    /* a chain cancelled part-way keeps the batch summary's outcome in the lists (the partial chain is no outcome) */
    if (s->state == SS_READY && s->chain.count && !(s->chain.status == CH_CANCELLED && s->summary_valid))
        return (int)s->chain.status;
    if (s->summary_valid) return (int)s->summary.status;
    return -1;
}

uint32_t pn_solar_planets(const solar *s)
{
    if (!s) return 0;
    if (s->state == SS_READY && s->chain.count && !(s->chain.status == CH_CANCELLED && s->summary_valid))
        return s->chain.count;
    if (s->summary_valid) {
        switch ((chain_status)s->summary.status) {
        case CH_LOOP: return s->summary.loop_len;
        case CH_BLOCKED: case CH_BLOCKED_ZERO: case CH_CAPPED:
            return s->summary.rounds == UINT32_MAX ? s->summary.rounds : s->summary.rounds + 1u;
        default: return 0;
        }
    }
    return 0;
}

uint32_t pn_status_color(int status)
{
    switch (status) {
    case CH_LOOP: return UI_COL_RING;
    case CH_BLOCKED: case CH_BLOCKED_ZERO: return UI_COL_BLOCKED;
    case CH_CAPPED: return UI_COL_CAPPED;
    case CH_CANCELLED: return UI_COL_WARN;
    default: return PN_COL_NOTCOMP;
    }
}

const char *pn_status_word(int status)
{
    switch (status) {
    case CH_LOOP: return "ring";
    case CH_BLOCKED: return "blocked";
    case CH_BLOCKED_ZERO: return "blocked (strict)";
    case CH_CAPPED: return "capped";
    case CH_CANCELLED: return "cancelled";
    case CH_RUNNING: return "running";
    default: return "not computed";
    }
}

uint32_t pn_solar_outcome(const solar *s, char *buf, size_t n)
{
    char a[32];
    int st;
    if (!s) { snprintf(buf, n, "-"); return PN_COL_NOTCOMP; }
    if (s->state == SS_COMPUTING) {
        if (s->progress) { pn_u64(s->progress, a, sizeof a); snprintf(buf, n, "computing %s", a); }
        else snprintf(buf, n, "computing\xE2\x80\xA6");
        return UI_COL_ACCENT;
    }
    if (s->state == SS_ERROR) { snprintf(buf, n, "error"); return UI_COL_BAD; }
    st = pn_solar_status(s);
    {
        /* every number of this column counts ROUNDS, as mgfe_cli's galaxy table: ring L (= L rounds back to P_0),
           blocked r, capped r (a chain capped at 200,000 planets ran 199,999 rounds) */
        const bool own = s->state == SS_READY && s->chain.count && s->chain.status == (chain_status)st;
        switch (st) {
        case CH_LOOP: {
            const uint32_t L = own ? s->chain.loop_len : s->summary.loop_len;
            pn_u64(L, a, sizeof a);
            if (L == 1) snprintf(buf, n, "fixed point");              /* P_1 = P_0 (SPEC 3.2); sorted as length 1 */
            else snprintf(buf, n, "ring %s", a);
            break;
        }
        case CH_BLOCKED: case CH_BLOCKED_ZERO:
            pn_u64(own ? s->chain.rounds : s->summary.rounds, a, sizeof a);
            snprintf(buf, n, st == CH_BLOCKED ? "blocked %s" : "blocked %s (strict)", a);
            break;
        case CH_CAPPED:
            pn_u64(own ? (uint64_t)s->chain.count - s->chain.start_index - 1u : s->summary.rounds, a, sizeof a);
            snprintf(buf, n, "capped %s", a);
            break;
        default:
            break;
        }
    }
    switch (st) {
    case CH_LOOP: case CH_BLOCKED: case CH_BLOCKED_ZERO: case CH_CAPPED:
        break;
    case CH_CANCELLED:
        snprintf(buf, n, "cancelled");
        break;
    default:
        snprintf(buf, n, "\xE2\x80\x93");      /* en dash: not computed */
        break;
    }
    return pn_status_color(st);
}

const char *pn_galaxy_state_word(const galaxy *g, uint32_t *col)
{
    uint32_t c = UI_COL_DIM;
    const char *w = "";
    switch (g->state) {
    /* GS_IDLE with a kept listing: listed, nothing computed for this row (after a row change) */
    case GS_IDLE: w = g->error[0] ? "cancelled" : (g->solars || g->released) ? "listed" : ""; c = UI_COL_DIM; break;
    case GS_LISTING: w = "listing\xE2\x80\xA6"; c = UI_COL_ACCENT; break;
    case GS_LISTED: w = "listed"; c = UI_COL_DIM; break;
    case GS_COMPUTING: w = "computing"; c = UI_COL_ACCENT; break;
    case GS_PARTIAL: w = "partial"; c = UI_COL_WARN; break;
    case GS_COMPLETE: w = "complete"; c = UI_COL_GOOD; break;
    case GS_ERROR: w = "error"; c = UI_COL_BAD; break;
    }
    if (col) *col = c;
    return w;
}

void pn_rings_text(const galaxy *g, char *buf, size_t n)
{
    char a[32], b[32];
    pn_u64(g->n_loops, a, sizeof a);
    if (g->n_loops && g->n_fixed == g->n_loops) snprintf(buf, n, "%s fixed point%s", a, g->n_loops == 1 ? "" : "s");
    else if (g->n_fixed) {
        pn_u64(g->n_fixed, b, sizeof b);
        snprintf(buf, n, "%s ring%s (%s fixed point%s)", a, g->n_loops == 1 ? "" : "s", b, g->n_fixed == 1 ? "" : "s");
    } else snprintf(buf, n, "%s ring%s", a, g->n_loops == 1 ? "" : "s");
}

uint32_t pn_label_color(int st)
{
    switch (st) {
    case PN_PROVEN: return UI_COL_GOOD;
    case PN_VERIFIED: return UI_COL_ACCENT;
    case PN_OBSERVED: return UI_COL_WARN;
    case PN_CITED: return UI_COL_CAPPED;
    default: return UI_COL_DIM;
    }
}

const char *pn_label_text(int st)
{
    switch (st) {
    case PN_PROVEN: return "PROVEN";
    case PN_VERIFIED: return "VERIFIED";
    case PN_OBSERVED: return "OBSERVED";
    case PN_CITED: return "CITED";
    default: return "CONVENTION";
    }
}

/* ================================================================================================= text === */
float pn_tw(ui_ctx *ui, int font, const char *s) { return (s && *s) ? ui_text_width(ui, font, s) : 0.0f; }

/* width of the span [a, b) */
static float span_w(ui_ctx *ui, int font, const char *a, const char *b)
{
    char t[512];
    size_t n = (size_t)(b - a);
    if (n == 0) return 0.0f;
    if (n >= sizeof t) n = sizeof t - 1;
    memcpy(t, a, n);
    t[n] = '\0';
    return ui_text_width(ui, font, t);
}

static void span_draw(ui_ctx *ui, int font, float x, float y, uint32_t col, const char *a, const char *b)
{
    char t[512];
    size_t n = (size_t)(b - a);
    if (n == 0) return;
    if (n >= sizeof t) n = sizeof t - 1;
    memcpy(t, a, n);
    t[n] = '\0';
    ui_draw_text(ui, font, x, y, col, t);
}

static const char *utf8_next(const char *p)
{
    if (!*p) return p;
    p++;
    while ((*(const unsigned char *)p & 0xC0) == 0x80) p++;
    return p;
}

/* bytes of s that fit (with an ellipsis of width ell) into maxw */
static const char *fit_end(ui_ctx *ui, int font, const char *s, float maxw, float ell)
{
    const char *p = s;
    float w = 0.0f;
    while (*p) {
        const char *q = utf8_next(p);
        float a = span_w(ui, font, p, q);
        if (w + a + ell > maxw) break;
        w += a;
        p = q;
    }
    return p;
}

float pn_text_fit(ui_ctx *ui, int font, float x, float y, float maxw, uint32_t col, const char *s)
{
    float w, ell;
    const char *e;
    char t[512];
    size_t n;
    if (!s || !*s || maxw <= 0.0f) return 0.0f;
    w = ui_text_width(ui, font, s);
    if (w <= maxw) { ui_draw_text(ui, font, x, y, col, s); return w; }
    ell = ui_text_width(ui, font, "\xE2\x80\xA6");
    e = fit_end(ui, font, s, maxw, ell);
    while (e > s && e[-1] == ' ') e--;
    n = (size_t)(e - s);
    if (n > sizeof t - 4) n = sizeof t - 4;
    memcpy(t, s, n);
    memcpy(t + n, "\xE2\x80\xA6", 4);
    ui_draw_text(ui, font, x, y, col, t);
    return ui_text_width(ui, font, t);
}

float pn_text_fit_right(ui_ctx *ui, int font, float right, float y, float maxw, uint32_t col, const char *s)
{
    float w;
    if (!s || !*s) return 0.0f;
    w = minf_(ui_text_width(ui, font, s), maxw);
    if (ui_text_width(ui, font, s) <= maxw) { ui_draw_text(ui, font, right - w, y, col, s); return w; }
    return pn_text_fit(ui, font, right - maxw, y, maxw, col, s);
}

int pn_wrap(ui_ctx *ui, int font, const char *s, float maxw, bool draw, float x, float y, uint32_t col)
{
    const float lh = ui_font_height(ui, font), sp = ui_text_width(ui, font, " ");
    const char *p = s;
    int lines = 0;
    if (!s) return 0;
    if (maxw < 8.0f) maxw = 8.0f;
    for (;;) {
        const char *ls = p, *le = p, *q = p;
        float w = 0.0f;
        /* collect words of one line */
        for (;;) {
            const char *ws = q, *we;
            float ww, add;
            while (*q && *q != ' ' && *q != '\n') q++;
            we = q;
            ww = span_w(ui, font, ws, we);
            add = (le > ls ? (float)(ws - le) * sp : 0.0f) + ww;        /* every blank between the words */
            if (le > ls && w + add > maxw) { q = ws; break; }             /* next line starts at this word */
            if (le == ls && ww > maxw) {                                   /* one word longer than the line */
                const char *cut = fit_end(ui, font, ws, maxw, 0.0f);
                if (cut == ws) cut = utf8_next(ws);
                if (cut > we) cut = we;
                le = cut;
                q = cut;
                break;
            }
            w += add;
            le = we;
            if (*q == ' ') {
                while (*q == ' ') q++;
                if (!*q || *q == '\n') break;
                continue;
            }
            break;                                                          /* '\n' or end */
        }
        if (draw) span_draw(ui, font, x, y + (float)lines * lh, col, ls, le);
        lines++;
        if (*q == '\n') q++;
        else if (!*q) break;
        if (!*q) break;
        p = q;
    }
    return lines;
}

uint32_t pn_srgb(const float lin[3])
{
    int c[3], i;
    for (i = 0; i < 3; i++) {
        float v = clampf_(lin[i], 0.0f, 1.0f);
        v = v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
        c[i] = (int)(clampf_(v, 0.0f, 1.0f) * 255.0f + 0.5f);
    }
    return UI_RGBA(c[0], c[1], c[2], 255);
}

/* ================================================================================================= flow === */
float pn_width(ui_ctx *ui)
{
    float x, y, w;
    ui_layout_row(ui, 1, NULL, 0);
    ui_reserve(ui, 0.0f, &x, &y, &w);
    ui_spacing(ui, -roundf(6.0f * g_s));         /* undo the row gap of the zero-height probe */
    return w;
}

void pn_row1(ui_ctx *ui) { ui_layout_row(ui, 1, NULL, 0); }

void pn_caption(ui_ctx *ui, const char *fmt, ...)
{
    char t[256];
    va_list ap;
    float x, y, w;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    pn_row1(ui);
    ui_reserve(ui, ui_font_height(ui, UI_FONT_SMALL), &x, &y, &w);
    pn_text_fit(ui, UI_FONT_SMALL, x, y, w, UI_COL_DIM, t);
}

static void kv_impl(ui_ctx *ui, float keyw, const char *key, int vfont, uint32_t vcol, const char *val)
{
    float w = pn_width(ui), x, y, ww;
    float vw = maxf_(roundf(40.0f * g_s), w - keyw);
    const float lv = ui_font_height(ui, vfont), lk = ui_font_height(ui, UI_FONT_SMALL);
    int lines = pn_wrap(ui, vfont, val, vw, false, 0, 0, 0);
    ui_reserve(ui, (float)(lines < 1 ? 1 : lines) * lv, &x, &y, &ww);
    if (key && *key) pn_text_fit(ui, UI_FONT_SMALL, x, y + roundf((lv - lk) * 0.6f), keyw - roundf(8.0f * g_s), UI_COL_DIM, key);
    pn_wrap(ui, vfont, val, vw, true, x + keyw, y, vcol);
    ui_spacing(ui, -roundf(2.0f * g_s));
}

void pn_kv(ui_ctx *ui, float keyw, const char *key, uint32_t vcol, const char *fmt, ...)
{
    char t[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    kv_impl(ui, keyw, key, UI_FONT_UI, vcol, t);
}

void pn_kv_font(ui_ctx *ui, float keyw, const char *key, int vfont, uint32_t vcol, const char *fmt, ...)
{
    char t[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    kv_impl(ui, keyw, key, vfont, vcol, t);
}

void pn_bullet(ui_ctx *ui, uint32_t dot, int font, uint32_t col, const char *fmt, ...)
{
    char t[1024];
    va_list ap;
    float w, x, y, ww, ind = roundf(16.0f * g_s);
    int lines;
    const float lh = ui_font_height(ui, font);
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    w = pn_width(ui);
    lines = pn_wrap(ui, font, t, w - ind, false, 0, 0, 0);
    ui_reserve(ui, (float)(lines < 1 ? 1 : lines) * lh, &x, &y, &ww);
    {
        const float d = roundf(6.0f * g_s);                  /* a square marker (console theme, F25) */
        ui_draw_rect(ui, x + roundf(2.0f * g_s), y + roundf((lh - d) * 0.5f), d, d, dot);
    }
    pn_wrap(ui, font, t, w - ind, true, x + ind, y, col);
}

int pn_chips(ui_ctx *ui, const char *const *labels, const uint32_t *colors, int n)
{
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_SMALL);
    const float padx = roundf(7.0f * s), h = lh + roundf(4.0f * s), gap = roundf(6.0f * s);
    float w = pn_width(ui), cx = 0.0f, cy = 0.0f, x, y, ww;
    float px[24], py[24], pw[24];
    int i, rows = 1, clicked = -1;
    const plat_input *in = plat_input_state();
    if (n > 24) n = 24;
    if (n <= 0) return -1;
    for (i = 0; i < n; i++) {
        float cw = pn_tw(ui, UI_FONT_SMALL, labels[i]) + 2.0f * padx;
        if (cx > 0.0f && cx + cw > w) { cx = 0.0f; cy += h + gap; rows++; }
        px[i] = cx; py[i] = cy; pw[i] = cw;
        cx += cw + gap;
    }
    ui_reserve(ui, (float)rows * h + (float)(rows - 1) * gap, &x, &y, &ww);
    {
        bool clk = ui_last_clicked(ui);
        for (i = 0; i < n; i++) {
            uint32_t c = colors ? colors[i] : UI_COL_ACCENT;
            float rx = x + px[i], ry = y + py[i];
            /* console chip: no fill, a 1 px outline and the text in its colour, square */
            ui_draw_rect_outline(ui, rx, ry, pw[i], h, 1.0f, c);
            ui_draw_text(ui, UI_FONT_SMALL, rx + padx, ry + roundf(2.0f * s), c, labels[i]);
            if (clk && in && (float)in->mx >= rx && (float)in->mx < rx + pw[i] && (float)in->my >= ry && (float)in->my < ry + h)
                clicked = i;
        }
    }
    return clicked;
}

void pn_status_row(ui_ctx *ui, int st, const char *statement, bool applies)
{
    const float s = g_s, lhs = ui_font_height(ui, UI_FONT_SMALL), lh = ui_font_height(ui, UI_FONT_UI);
    const float cw = maxf_(roundf(112.0f * s), pn_tw(ui, UI_FONT_SMALL, "[CONVENTION]") + roundf(10.0f * s));
    float w = pn_width(ui), x, y, ww;
    int lines = pn_wrap(ui, UI_FONT_UI, statement, w - cw, false, 0, 0, 0);
    uint32_t c = pn_label_color(st);
    char lt[32];
    snprintf(lt, sizeof lt, "[%s]", pn_label_text(st));      /* console: the label as bracketed text */
    ui_reserve(ui, (float)(lines < 1 ? 1 : lines) * lh, &x, &y, &ww);
    ui_draw_text(ui, UI_FONT_SMALL, x, y + roundf((lh - lhs) * 0.5f), c, lt);
    pn_wrap(ui, UI_FONT_UI, statement, w - cw, true, x + cw, y, applies ? UI_COL_TEXT : UI_COL_DIM);
}

void pn_center_text(ui_ctx *ui, int font, uint32_t col, const char *s)
{
    float x, y, w, tw;
    pn_row1(ui);
    ui_reserve(ui, ui_font_height(ui, font), &x, &y, &w);
    tw = pn_tw(ui, font, s);
    if (tw > w) pn_text_fit(ui, font, x, y, w, col, s);
    else ui_draw_text(ui, font, roundf(x + (w - tw) * 0.5f), y, col, s);
}

void pn_stack_bar(ui_ctx *ui, float h, const double *v, const uint32_t *col, int n)
{
    float x, y, w, cx;
    double total = 0.0;
    int i;
    pn_row1(ui);
    ui_reserve(ui, h, &x, &y, &w);
    for (i = 0; i < n; i++) total += v[i] > 0.0 ? v[i] : 0.0;
    if (total > 0.0) {
        cx = x;
        for (i = 0; i < n; i++) {                            /* square segments in the outcome colours */
            float sw = (float)((double)w * (v[i] > 0.0 ? v[i] : 0.0) / total);
            if (sw >= 0.5f) ui_draw_rect(ui, roundf(cx), y + 1.0f, maxf_(1.0f, roundf(cx + sw) - roundf(cx)), h - 2.0f, col[i]);
            cx += sw;
        }
    }
    ui_draw_rect_outline(ui, x, y, w, h, 1.0f, UI_COL_LINE_DIM);
}

void pn_tooltip_last(ui_ctx *ui, const char *fmt, ...)
{
    char t[1024];
    va_list ap;
    if (!ui_last_hovered(ui)) return;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    ui_tooltip(ui, "%s", t);
}

/* ============================================================================================== subject === */
void pn_subject_get(const app *A, pn_subject *S)
{
    const universe *uv = &A->U;
    uint32_t gi = PN_NONE, si = PN_NONE;
    memset(S, 0, sizeof *S);
    S->gi = S->si = S->planet = PN_NONE;
    if (!A->have_universe || !uv->g) return;
    if (A->level == VIEW_SOLAR) {
        gi = A->gi;
        si = A->si;
        S->focused = true;
    } else if (A->level == VIEW_GALAXY) {
        gi = A->gi;
        if ((A->sel_kind == PICK_SOLAR || A->sel_kind == PICK_PLANET) && A->sel_gi == gi) si = A->sel_si;
    } else {
        if (A->sel_kind == PICK_GALAXY) gi = A->sel_gi;
        else if (A->sel_kind == PICK_SOLAR || A->sel_kind == PICK_PLANET) { gi = A->sel_gi; si = A->sel_si; }
    }
    if (gi >= uv->ng) return;
    S->g = &uv->g[gi];
    S->gi = gi;
    if (si != PN_NONE && S->g->solars && si < S->g->n_solar) {
        S->s = &S->g->solars[si];
        S->si = si;
        S->ready = S->s->state == SS_READY && S->s->chain.count && S->s->field_ready && S->s->chain.rows;
        if (S->focused && S->ready && A->sel_kind == PICK_PLANET && A->sel_gi == gi && A->sel_si == si &&
            A->sel_planet < S->s->chain.count)
            S->planet = A->sel_planet;
    } else {
        S->focused = false;
    }
}

/* ========================================================================================== title screen === */
/* the title screen's numerology (recomputed only when the text changes); the symbols come from app_row_preview */
static struct {
    bool     valid;
    uint64_t key;
    numerology_values nv;
} T;

static uint64_t hash64(const char *s, uint64_t h)
{
    for (; s && *s; s++) { h ^= (unsigned char)*s; h *= 0x100000001B3ull; }
    return h;
}

static void title_refresh(app *A)
{
    uint64_t key = hash64(A->input, 0xCBF29CE484222325ull);
    if (T.valid && T.key == key) return;
    numerology_of_text(A->input, &T.nv);
    T.key = key;
    T.valid = true;
}

/* one numerology line: name, sum, reduced value (gold if a master number), keyword */
static void numer_line(ui_ctx *ui, float x, float y, float w, const char *name, uint64_t v)
{
    const float s = g_s;
    const uint32_t r = numerology_reduce(v);
    const bool master = numerology_is_master(r);
    const char *kw = numerology_keyword(r);
    char a[32], b[16], k[96];
    float c1 = roundf(150.0f * s), c2 = roundf(226.0f * s), c3 = roundf(270.0f * s);
    if (w < roundf(420.0f * s)) {
        /* the title's narrower card (beside the seed preview): tighter columns, more room for the keyword */
        c2 = roundf(212.0f * s);
        c3 = c2 + roundf(2.0f * pn_tw(ui, UI_FONT_MONO, "0") + 12.0f * s);
    }
    pn_u64(v, a, sizeof a);
    snprintf(b, sizeof b, "%u", r);
    pn_text_fit(ui, UI_FONT_UI, x, y, c1 - roundf(6.0f * s), UI_COL_DIM, name);
    ui_draw_text(ui, UI_FONT_MONO, x + c2 - roundf(30.0f * s) - pn_tw(ui, UI_FONT_MONO, a), y + 1.0f, UI_COL_TEXT, a);
    ui_draw_text(ui, UI_FONT_UI, x + c2 - roundf(22.0f * s), y, UI_COL_DIM, "\xE2\x86\x92");
    ui_draw_text(ui, UI_FONT_MONO, x + c2, y + 1.0f, master ? UI_COL_GOLD : UI_COL_ACCENT, b);
    snprintf(k, sizeof k, "%s%s%s", kw && kw[0] ? kw : "", master ? (kw && kw[0] ? "  \xC2\xB7  master number" : "master number") : "", "");
    if (pn_tw(ui, UI_FONT_UI, k) > w - c3) {
        /* a narrow card (the title's, beside the seed preview): the keyword's first word instead of a cut-off pair */
        char first[48];
        const char *comma = kw ? strchr(kw, ',') : NULL;
        snprintf(first, sizeof first, "%.*s", comma ? (int)(comma - kw) : 40, kw ? kw : "");
        if (master) snprintf(k, sizeof k, "%s \xC2\xB7 master", first);
        else snprintf(k, sizeof k, "%s", first);
        if (master && pn_tw(ui, UI_FONT_UI, k) > w - c3) snprintf(k, sizeof k, "master number");
    }
    pn_text_fit(ui, UI_FONT_UI, x + c3, y, w - c3, master ? UI_COL_GOLD : UI_COL_TEXT, k);
}

static float numerology_card_h(ui_ctx *ui)
{
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_UI), lhs = ui_font_height(ui, UI_FONT_SMALL);
    return roundf(12.0f * s) * 2.0f + lhs + roundf(8.0f * s) + 4.0f * (lh + roundf(3.0f * s)) + 2.0f * lhs + roundf(8.0f * s);
}

/* the card in the box (x, y, w, h): an outline, no fill (console theme) */
static void numerology_card_draw(ui_ctx *ui, const numerology_values *N, float x, float y, float w, float h)
{
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_UI), lhs = ui_font_height(ui, UI_FONT_SMALL);
    const float padx = roundf(12.0f * s), pady = roundf(12.0f * s), gap = roundf(3.0f * s);
    float cy;
    char t[256], a[32], b[32];
    ui_draw_rect_outline(ui, x, y, w, h, 1.0f, PN_COL_CARD_LINE);
    cy = y + pady;
    ui_draw_text(ui, UI_FONT_LABEL, x + padx, cy, UI_COL_TEXT, "Numerology");
    {
        /* the caveat in full when it fits, else a shorter form (the title card is half as wide as before) */
        const float avail = w - 2.0f * padx - ui_text_width(ui, UI_FONT_LABEL, "Numerology") - roundf(12.0f * s);
        const char *cav = "interpretive \xC2\xB7 letter sums, not mathematics";
        if (ui_text_width(ui, UI_FONT_SMALL, cav) > avail) cav = "interpretive, not mathematics";
        if (ui_text_width(ui, UI_FONT_SMALL, cav) > avail) cav = "interpretive";
        pn_text_fit_right(ui, UI_FONT_SMALL, x + w - padx, cy + 1.0f, avail, UI_COL_WARN, cav);
    }
    cy += lhs + roundf(8.0f * s);
    numer_line(ui, x + padx, cy, w - 2.0f * padx, "simple (A1Z26)", N->simple); cy += lh + gap;
    numer_line(ui, x + padx, cy, w - 2.0f * padx, "Pythagorean", N->pythagorean); cy += lh + gap;
    numer_line(ui, x + padx, cy, w - 2.0f * padx, "Chaldean", N->chaldean); cy += lh + gap;
    numer_line(ui, x + padx, cy, w - 2.0f * padx, "Gematria Primus", N->gematria_primus); cy += lh + gap;
    pn_u64(N->vowels_pyth, a, sizeof a);
    pn_u64(N->consonants_pyth, b, sizeof b);
    if (N->letters) {
        /* soul urge and personality: a master number (11, 22, 33) is gold with its keyword, as in the lines above */
        const bool mv = numerology_is_master(N->root_vowels), mc = numerology_is_master(N->root_consonants);
        char p1[160], p2[200], p3[160];
        float tx = x + padx, ty = cy + roundf(3.0f * s), maxw = w - 2.0f * padx;
        const char *kv = numerology_keyword(N->root_vowels), *kc = numerology_keyword(N->root_consonants);
        snprintf(p1, sizeof p1, "%u letter%s \xC2\xB7 soul urge (vowels) %s \xE2\x86\x92 ", N->letters, N->letters == 1 ? "" : "s", a);
        snprintf(p2, sizeof p2, "%u%s%s%s", N->root_vowels, mv ? " (master number" : "", mv && kv && kv[0] ? ": " : "",
                 mv ? (kv && kv[0] ? kv : "") : "");
        if (mv) { size_t l = strlen(p2); if (l + 2 < sizeof p2) { p2[l] = ')'; p2[l + 1] = '\0'; } }
        snprintf(p3, sizeof p3, "personality (consonants) %s \xE2\x86\x92 ", b);
        tx += pn_text_fit(ui, UI_FONT_SMALL, tx, ty, maxw, UI_COL_DIM, p1);
        tx += pn_text_fit(ui, UI_FONT_SMALL, tx, ty, x + w - padx - tx, mv ? UI_COL_GOLD : UI_COL_DIM, p2);
        /* the second line: personality (the card is half the column wide since the seed preview sits beside it) */
        ty += lhs;
        tx = x + padx;
        tx += pn_text_fit(ui, UI_FONT_SMALL, tx, ty, maxw, UI_COL_DIM, p3);
        snprintf(p2, sizeof p2, "%u%s%s%s", N->root_consonants, mc ? " (master number" : "", mc && kc && kc[0] ? ": " : "",
                 mc ? (kc && kc[0] ? kc : "") : "");
        if (mc) { size_t l = strlen(p2); if (l + 2 < sizeof p2) { p2[l] = ')'; p2[l + 1] = '\0'; } }
        if (x + w - padx - tx > 8.0f) pn_text_fit(ui, UI_FONT_SMALL, tx, ty, x + w - padx - tx, mc ? UI_COL_GOLD : UI_COL_DIM, p2);
        (void)t;
        (void)h;
    } else {
        snprintf(t, sizeof t, "no letters in the text: the letter sums are 0 (runes may still count for Gematria Primus)");
        pn_wrap(ui, UI_FONT_SMALL, t, w - 2.0f * padx, true, x + padx, cy + roundf(3.0f * s), UI_COL_DIM);
    }
}

static bool text_blank_title(const char *s)
{
    for (; s && *s; s++)
        if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') return false;
    return true;
}

void panels_title(app *A)
{
    static float content_h = 0.0f;
    static const char *enc_items[ENC_COUNT];
    static char enc_auto[48];
    static const char *rule_items[4];
    static char size_item0[32], size_items_buf[15][16];
    static const char *size_items[16];
    ui_ctx *ui = A->ui;
    pn_layout L;
    const app_row_info *P;
    float x, y, w, y0, cw, rx, ry, rw;
    int i, cur;
    if (A->mode != APP_TITLE || !ui) return;
    pn_layout_get(A, &L);
    title_refresh(A);
    P = app_row_preview(A);
    /* the options (design B4.6): Encoding in the UI order (auto first, showing what auto resolves to), Matrix size (row
       length first), Rule; the element mapping moved to Settings > Advanced */
    for (i = 0; i < ENC_COUNT; i++) enc_items[i] = enc_label(ENC_UI_ORDER[i]);
    snprintf(enc_auto, sizeof enc_auto, "auto: %s", enc_resolve_auto(A->input) == ENC_NUMBERS ? "numbers" : "UTF-8");
    for (i = 0; i < ENC_COUNT; i++) if (ENC_UI_ORDER[i] == ENC_AUTO) enc_items[i] = enc_auto;
    for (i = 0; i < 4; i++) rule_items[i] = chain_rule_name((chain_rule)i);
    snprintf(size_item0, sizeof size_item0, "%u\xC3\x97%u (row length)", P->row.n, P->row.n);
    size_items[0] = size_item0;
    for (i = 0; i < 15; i++) {
        snprintf(size_items_buf[i], sizeof size_items_buf[i], "%d\xC3\x97%d", i + 2, i + 2);
        size_items[i + 1] = size_items_buf[i];
    }

    cw = minf_(roundf(820.0f * L.s), L.W - roundf(48.0f * L.s));
    if (content_h <= 0.0f) content_h = roundf(560.0f * L.s);
    x = roundf((L.W - cw) * 0.5f);
    y = roundf(maxf_(roundf(16.0f * L.s), (L.H - content_h) * 0.45f));
    if (!ui_panel_begin(ui, "##title", &x, &y, cw, 0, NULL, UI_PANEL_NO_TITLE | UI_PANEL_NO_BG, NULL)) return;
    ui_reserve(ui, 0.0f, &rx, &y0, &rw);

    /* title + subtitle */
    pn_center_text(ui, UI_FONT_TITLE, UI_COL_TEXT, "MULTI-GALOIS FIELD EXPLORER");
    pn_center_text(ui, UI_FONT_UI, UI_COL_DIM,
                   "finite fields as galaxies \xC2\xB7 irreducible polynomials as solar systems \xC2\xB7 inverse chains as planets");
    ui_spacing(ui, roundf(18.0f * L.s));

    /* the big input field: Enter explodes (a text that cannot be applied is refused, the line below says why) */
    pn_row1(ui);
    if (ui_input_text(ui, "Enter a string or numbers\xE2\x80\xA6##main", A->input, sizeof A->input,
                      UI_INPUT_BIG | UI_INPUT_AUTOFOCUS | UI_INPUT_ENTER_RETURNS)) {
        P = app_row_preview(A);
        if (P->rc == GFX_OK) (void)app_explode(A);
    }
    P = app_row_preview(A);

    /* live preview of the row and the fit rule (no exact count here: that needs the universe; no sieve per keystroke) */
    {
        char t[480], vals[200];
        uint32_t col = UI_COL_DIM;
        bool raise = false;
        enc_fit_help help;
        memset(&help, 0, sizeof help);
        if (text_blank_title(A->input)) {
            snprintf(t, sizeof t, "your text becomes numbers (auto: digits and separators) or the codes of its characters; "
                     "they are the first row of an n\xC3\x97n circulant, the start of a chain in every finite field that "
                     "holds them");
        } else if (P->rc != GFX_OK) {
            snprintf(t, sizeof t, "%s", P->why);
            col = UI_COL_WARN;
        } else {
            const bool hex = A->set.numfmt == GFX_NUMFMT_HEX && P->row.max_sym < 256u;
            size_t used = 0;
            uint32_t k, shown = P->row.m < 16u ? P->row.m : 16u;
            char et[64];
            vals[0] = '\0';
            for (k = 0; k < shown; k++) {
                int wr = hex ? snprintf(vals + used, sizeof vals - used, "%s%02llX", k ? " " : "", (unsigned long long)P->v[k])
                             : snprintf(vals + used, sizeof vals - used, "%s%llu", k ? ", " : "", (unsigned long long)P->v[k]);
                if (wr < 0 || (size_t)wr >= sizeof vals - used) break;
                used += (size_t)wr;
            }
            if (P->row.capped && used + 5 < sizeof vals) memcpy(vals + used, " \xE2\x80\xA6", 5);
            if (P->requested == ENC_AUTO) snprintf(et, sizeof et, "auto: %s", enc_label(P->kind));
            else snprintf(et, sizeof et, "%s", enc_label(P->kind));
            {
                const uint64_t mx = P->row.max_sym;
                char fit[200];
                if (!enc_fit_any(A->set.max_q, mx, A->set.map)) {
                    /* M45 (F19): no field of the range can hold it - Explode stays allowed (the empty state offers ways
                       out) and a button raises the range */
                    char qa[32];
                    pn_u64(A->set.max_q, qa, sizeof qa);
                    snprintf(fit, sizeof fit, "Largest %llu: no field of this range (q \xE2\x89\xA4 %s) can hold it.",
                             (unsigned long long)mx, qa);
                    enc_fit_suggest(mx, A->set.max_q, &help);
                    raise = help.raise_max_q > A->set.max_q;
                    col = UI_COL_WARN;
                } else if (mx <= 1u) {
                    snprintf(fit, sizeof fit, "largest %llu: every galaxy holds it", (unsigned long long)mx);
                } else if (A->set.map == MAP_SPREAD) {
                    snprintf(fit, sizeof fit, "largest %llu: fields with p > %llu hold it (spread)", (unsigned long long)mx,
                             (unsigned long long)mx);
                } else {
                    snprintf(fit, sizeof fit, "largest %llu: fields with q > %llu hold it", (unsigned long long)mx,
                             (unsigned long long)mx);
                }
                snprintf(t, sizeof t, "%u %s (%s): %s \xE2\x86\x92 %u\xC3\x97%u circulant start \xC2\xB7 %s%s%s", P->row.m_in,
                         enc_unit(P->kind, P->row.m_in != 1), et, vals, P->row.n, P->row.n, fit,
                         P->note[0] ? " \xC2\xB7 " : "", P->note);
                if (P->row.capped && P->row.m_in > P->row.m) {
                    /* M7 in short: the symbols beyond the matrix size are ignored, never added in */
                    const size_t l = strlen(t);
                    snprintf(t + l, sizeof t - l, " \xC2\xB7 only the first %u are used (%u ignored)", P->row.m, P->row.m_in - P->row.m);
                }
                if (P->row.capped || P->n_skipped) col = UI_COL_WARN;
            }
        }
        ui_spacing(ui, roundf(2.0f * L.s));
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_SMALL, col, "%s", t);
        if (raise) {
            char lbl[96], qa[32];
            float bw[2];
            pn_u64(help.raise_max_q, qa, sizeof qa);
            snprintf(lbl, sizeof lbl, "Raise the field range to q \xE2\x89\xA4 %s", qa);
            bw[0] = roundf(pn_tw(ui, UI_FONT_UI, lbl) + 30.0f * L.s);
            bw[1] = 0.0f;
            ui_layout_row(ui, 2, bw, 0);
            if (ui_button_ex(ui, lbl, UI_COL_WARN, true)) A->set.max_q = help.raise_max_q;
            pn_tooltip_last(ui, "The universe will hold every prime power q up to this (Settings > Universe)");
            {
                float sx, sy, sw;
                ui_reserve(ui, 0.0f, &sx, &sy, &sw);
            }
            pn_row1(ui);
        }
    }
    ui_spacing(ui, roundf(6.0f * L.s));

    /* one row of options: captions, then the three combos */
    {
        float x4, y4, w4;
        float widths[3] = { 0.0f, 0.0f, 0.0f };
        const char *caps[3] = { "Encoding", "Matrix size", "Rule" };
        ui_layout_row(ui, 3, widths, 0);
        for (i = 0; i < 3; i++) {
            ui_reserve(ui, ui_font_height(ui, UI_FONT_SMALL), &x4, &y4, &w4);
            ui_draw_text(ui, UI_FONT_SMALL, x4 + roundf(2.0f * L.s), y4, UI_COL_DIM, caps[i]);
        }
        ui_spacing(ui, -roundf(3.0f * L.s));
        ui_layout_row(ui, 3, widths, 0);
        cur = 0;
        for (i = 0; i < ENC_COUNT; i++) if (ENC_UI_ORDER[i] == A->set.enc) cur = i;
        if (ui_combo(ui, "##enc", &cur, enc_items, ENC_COUNT) && cur >= 0 && cur < ENC_COUNT) A->set.enc = ENC_UI_ORDER[cur];
        pn_tooltip_last(ui, "%s", enc_description(A->set.enc));
        cur = A->set.nmode == SIZE_STRING_LENGTH ? 0 : (int)A->set.fixed_n - 1;
        if (cur < 0 || cur > 15) cur = 0;
        if (ui_combo(ui, "##nmode", &cur, size_items, 16)) {
            if (cur <= 0) A->set.nmode = SIZE_STRING_LENGTH;
            else { A->set.nmode = SIZE_FIXED; A->set.fixed_n = (uint32_t)cur + 1u; }
        }
        pn_tooltip_last(ui, "Matrix size n (SPEC 2.2): the row length (default: n follows the number of symbols, 2 to 16; "
                            "the first 16 are used) or a fixed n\xC3\x97n (zero padded, the first n used).");
        cur = (int)A->set.rule;
        if (ui_combo(ui, "##rule", &cur, rule_items, 4)) A->set.rule = (chain_rule)cur;
        pn_tooltip_last(ui, "Entrywise step of a round (SPEC 3.1). inverse: x \xE2\x86\x92 1/x, 0 stays 0 (all research). "
                            "inverse-strict: a round whose inverse has a 0 ends the chain. frobenius: x \xE2\x86\x92 x^p. "
                            "inverse-frobenius: x \xE2\x86\x92 x^-p.");
        pn_row1(ui);
    }
    ui_spacing(ui, roundf(10.0f * L.s));

    /* the seed preview (left) beside the numerology card (right): the matrix your row makes (design B4.6) */
    {
        /* both cards as tall as the taller content: the numerology lines, or the preview's rows plus its letter legend
           (measured first; at most 6 rows, 5 on a short window) */
        const float gap = roundf(16.0f * L.s), pad = roundf(12.0f * L.s);
        const float head = ui_font_height(ui, UI_FONT_LABEL) + roundf(6.0f * L.s);
        const int max_rows = L.H >= roundf(900.0f * L.s) ? 6 : 5;
        const float lw = roundf((rw - gap) * (400.0f / 804.0f));
        float h = numerology_card_h(ui), bx, by, bw;
        if (P->rc == GFX_OK) h = maxf_(h, 2.0f * pad + head + pn_seed_preview(A, 0.0f, 0.0f, lw - 2.0f * pad, max_rows, false));
        pn_row1(ui);
        ui_reserve(ui, h, &bx, &by, &bw);
        {
            ui_draw_rect_outline(ui, bx, by, lw, h, 1.0f, PN_COL_CARD_LINE);
            ui_draw_text(ui, UI_FONT_LABEL, bx + pad, by + pad, UI_COL_TEXT, "Seed P_0");
            if (P->rc == GFX_OK)
                pn_seed_preview(A, bx + pad, by + pad + head, lw - 2.0f * pad, max_rows, true);
            else
                pn_wrap(ui, UI_FONT_SMALL, "the circulant of your row appears here", lw - roundf(24.0f * L.s), true,
                        bx + roundf(12.0f * L.s), by + roundf(12.0f * L.s) + ui_font_height(ui, UI_FONT_LABEL) + roundf(6.0f * L.s),
                        UI_COL_DIM);
            numerology_card_draw(ui, &T.nv, bx + lw + gap, by, bw - lw - gap, h);
        }
    }
    ui_spacing(ui, roundf(12.0f * L.s));

    /* Explode */
    {
        float bw[3], bx, by, bww;
        bw[0] = 0.0f; bw[1] = roundf(260.0f * L.s); bw[2] = 0.0f;
        ui_layout_row(ui, 3, bw, roundf(40.0f * L.s));
        ui_reserve(ui, 0.0f, &bx, &by, &bww);
        if (ui_button_ex(ui, "Explode", UI_COL_ACCENT, P->rc == GFX_OK)) (void)app_explode(A);
        if (P->rc != GFX_OK) pn_tooltip_last(ui, "Nothing to explode: %s", P->why);
        else pn_tooltip_last(ui, "Create the universe: one galaxy per finite field GF(q), q \xE2\x89\xA4 %llu; the fields that "
                                 "cannot hold your row are hidden (Enter does the same).", (unsigned long long)A->set.max_q);
        ui_reserve(ui, 0.0f, &bx, &by, &bww);
        pn_row1(ui);
    }
    if (P->rc != GFX_OK) {
        const bool empty = text_blank_title(A->input);
        pn_center_text(ui, UI_FONT_SMALL, empty ? UI_COL_DIM : UI_COL_WARN,
                       empty ? "Type a text or numbers (1,0 or E8 B5 FC C2 with the hex encoding), then press Enter."
                             : "Explode needs a row it can use: change the text or the encoding.");
    } else {
        pn_center_text(ui, UI_FONT_SMALL, UI_COL_DIM, "Enter explodes \xC2\xB7 F11 fullscreen \xC2\xB7 F12 screenshot");
    }
    ui_spacing(ui, roundf(6.0f * L.s));
    {
        float bw[4];
        bw[0] = 0.0f; bw[1] = roundf(130.0f * L.s); bw[2] = roundf(130.0f * L.s); bw[3] = 0.0f;
        ui_layout_row(ui, 4, bw, 0);
        ui_reserve(ui, 0.0f, &rx, &ry, &rw);
        if (ui_button_ex(ui, "Settings\xE2\x80\xA6", UI_COL_DIM, true)) A->show_settings = true;
        pn_tooltip_last(ui, "Planet limits, sampling, words, letters, device, field range, numbers, element mapping");
        if (ui_button_ex(ui, "Help", UI_COL_DIM, true)) A->show_help = !A->show_help;
        ui_reserve(ui, 0.0f, &rx, &ry, &rw);
        pn_row1(ui);
    }
    ui_reserve(ui, 0.0f, &rx, &ry, &rw);
    content_h = maxf_(roundf(200.0f * L.s), ry - y0);
    ui_panel_end(ui);
    (void)w;
    /* app_core draws only panels_title on the title screen: its Settings and Help buttons open these here
     * (each dialog draws at most once per frame, so a second call from the frame loop is harmless) */
    panels_settings(A);
    panels_help(A);
}

/* ================================================================================================== HUD === */
enum { CR_HOME = 0, CR_GALAXY, CR_OPEN_GALAXY, CR_SOLAR, CR_OPEN_SOLAR, CR_PLANET };

static int view_depth(const app *A)
{
    int d = A->level == VIEW_SOLAR ? 2 : A->level == VIEW_GALAXY ? 1 : 0;
    if (A->level == VIEW_SOLAR && A->sel_kind == PICK_PLANET) d++;
    return d;
}

static void hud_breadcrumb(app *A, const pn_layout *L)
{
    ui_ctx *ui = A->ui;
    const universe *uv = &A->U;
    char text[4][72];
    int act[4], n = 0, i;
    bool dim[4];
    float widths[8], x, y, total, chev = roundf(10.0f * L->s);
    const galaxy *g = NULL;
    const solar *s = NULL;
    memset(dim, 0, sizeof dim);
    snprintf(text[n], sizeof text[n], "Universe");
    act[n++] = CR_HOME;
    if (A->level >= VIEW_GALAXY && A->gi < uv->ng) g = &uv->g[A->gi];
    if (g) {
        snprintf(text[n], sizeof text[n], "%s", g->name);
        act[n++] = CR_GALAXY;
        if (A->level == VIEW_SOLAR && g->solars && A->si < g->n_solar) {
            s = &g->solars[A->si];
            pn_solar_name(g, s, text[n], sizeof text[n]);
            act[n++] = CR_SOLAR;
            if (A->sel_kind == PICK_PLANET && A->sel_gi == A->gi && A->sel_si == A->si) {
                long long r = s->state == SS_READY && s->chain.count ? pn_round(s, A->sel_planet) : (long long)A->sel_planet;
                snprintf(text[n], sizeof text[n], "planet %lld", r);
                act[n++] = CR_PLANET;
            }
        } else if (A->level == VIEW_GALAXY && (A->sel_kind == PICK_SOLAR) && A->sel_gi == A->gi && g->solars &&
                   A->sel_si < g->n_solar) {
            pn_solar_name(g, &g->solars[A->sel_si], text[n], sizeof text[n]);
            dim[n] = true;
            act[n++] = CR_OPEN_SOLAR;
        }
    } else if (A->level == VIEW_UNIVERSE && A->sel_kind == PICK_GALAXY && A->sel_gi < uv->ng) {
        snprintf(text[n], sizeof text[n], "%s", uv->g[A->sel_gi].name);
        dim[n] = true;
        act[n++] = CR_OPEN_GALAXY;
    }
    total = 0.0f;
    for (i = 0; i < n; i++) {
        widths[2 * i] = roundf(pn_tw(ui, UI_FONT_UI, text[i]) + 2.0f);
        total += widths[2 * i];
        if (i + 1 < n) { widths[2 * i + 1] = chev; total += chev; }
    }
    total += (float)(2 * n - 2) * roundf(8.0f * L->s) + 2.0f * L->pad;
    total = minf_(total, L->W * 0.55f);
    x = L->m;
    y = L->m + L->hud_dy;
    if (!ui_panel_begin(ui, "##crumbs", &x, &y, total, 0, NULL, UI_PANEL_NO_TITLE, NULL)) return;
    ui_layout_row(ui, 2 * n - 1, widths, 0);
    for (i = 0; i < n; i++) {
        float cx, cy, cw;
        bool last = i == n - 1, hov, clk;
        uint32_t col;
        ui_reserve(ui, L->row_h, &cx, &cy, &cw);
        hov = ui_last_hovered(ui);
        clk = ui_last_clicked(ui);
        col = dim[i] ? UI_COL_DIM : last ? UI_COL_TEXT : UI_COL_ACCENT;
        if (hov && !(last && !dim[i])) col = dim[i] ? UI_COL_ACCENT : UI_COL_TEXT;
        {
            float ty = cy + roundf((L->row_h - ui_font_height(ui, UI_FONT_UI)) * 0.5f);
            pn_text_fit(ui, UI_FONT_UI, cx, ty, cw, col, text[i]);
            if (hov && !(last && !dim[i]))
                ui_draw_rect(ui, cx, ty + ui_font_height(ui, UI_FONT_UI) - 1.0f, minf_(cw, pn_tw(ui, UI_FONT_UI, text[i])), 1.0f, col);
        }
        if (act[i] == CR_HOME) pn_tooltip_last(ui, "Back to the universe overview (Home)");
        else if (act[i] == CR_OPEN_GALAXY || act[i] == CR_OPEN_SOLAR) pn_tooltip_last(ui, "Selected: click to open and fly in");
        else if (act[i] == CR_GALAXY && !last) pn_tooltip_last(ui, "Back to the galaxy");
        else if (act[i] == CR_SOLAR && !last) pn_tooltip_last(ui, "Back to the solar system");
        else if (act[i] == CR_PLANET) pn_tooltip_last(ui, "Fly to the selected planet (F)");
        if (clk) {
            int ups;
            switch (act[i]) {
            case CR_HOME: app_go_home(A); break;
            case CR_GALAXY:
                for (ups = view_depth(A) - 1; ups > 0; ups--) app_go_up(A);
                break;
            case CR_OPEN_GALAXY: app_open_galaxy(A, A->sel_gi, false); break;
            case CR_SOLAR:
                if (A->sel_kind == PICK_PLANET) app_go_up(A);
                else app_open_solar(A, A->gi, A->si);
                break;
            case CR_OPEN_SOLAR: app_open_solar(A, A->gi, A->sel_si); break;
            case CR_PLANET: app_fly_to_selection(A); break;
            default: break;
            }
        }
        if (i + 1 < n) {
            float sx, sy, sw, mx, my, k = roundf(3.5f * L->s);
            ui_reserve(ui, L->row_h, &sx, &sy, &sw);
            mx = sx + sw * 0.5f;
            my = sy + roundf(L->row_h * 0.5f);
            ui_draw_line(ui, mx - k * 0.5f, my - k, mx + k * 0.5f, my, maxf_(1.0f, 1.3f * L->s), UI_COL_DIM);
            ui_draw_line(ui, mx + k * 0.5f, my, mx - k * 0.5f, my + k, maxf_(1.0f, 1.3f * L->s), UI_COL_DIM);
        }
    }
    pn_row1(ui);
    ui_panel_end(ui);
}

static void hud_toggles(app *A, const pn_layout *L)
{
    ui_ctx *ui = A->ui;
    const float s = L->s;
    const bool narrow = L->W < roundf(1500.0f * s);
    const char *labels[7] = { "Orbits", "Filaments", "Labels", "Music", "##vol", "Settings", "Help" };
    float widths[9], total = 0.0f, x, y;
    char badge[160];
    int i, nc = 0;
    bool muted = A->S ? synth_muted(A->S) : true;
    /* device badge text */
    if (A->gpu_ok && A->gpu.available) {
        const char *nm = A->gpu.name;
        if (!strncmp(nm, "NVIDIA ", 7)) nm += 7;
        if (!strncmp(nm, "GeForce ", 8)) nm += 8;
        if (narrow) snprintf(badge, sizeof badge, "GPU");
        else snprintf(badge, sizeof badge, "GPU \xC2\xB7 %s", nm);
    } else {
        snprintf(badge, sizeof badge, narrow ? "CPU" : "CPU \xC2\xB7 %u threads", gfx_cpu_count());
    }
    const bool audio = A->S && A->audio_ok;
    /* the Music button shows the device state (leftovers): playing (accent), muted (dim), no device (amber: the audio
       thread retries every 2 s and the music starts when one is connected; mute and volume apply then) */
    int aerr = 0;
    const int ast = audio ? plat_audio_state(NULL, &aerr) : PLAT_AUDIO_OFF;
    const bool nodev = audio && ast != PLAT_AUDIO_PLAYING && aerr != 0;   /* error 0: the first open is under way */
    labels[3] = nodev ? (narrow ? "No audio" : "No audio device") : "Music";
    for (i = 0; i < 7; i++) {
        float w;
        if (i == 4 && !audio) continue;                  /* no volume slider without an audio device */
        if (i == 4) w = roundf((narrow ? 64.0f : 90.0f) * s);
        else w = roundf(pn_tw(ui, UI_FONT_UI, labels[i]) + 22.0f * s);
        widths[nc++] = w;
        total += w;
    }
    widths[nc] = roundf(minf_(pn_tw(ui, UI_FONT_SMALL, badge) + 30.0f * s, 240.0f * s));
    total += widths[nc++];
    total += (float)(nc - 1) * roundf(8.0f * s) + 2.0f * L->pad;
    x = L->W - L->m - total;
    y = L->m + L->hud_dy;
    if (!ui_panel_begin(ui, "##toggles", &x, &y, total, 0, NULL, UI_PANEL_NO_TITLE, NULL)) return;
    ui_layout_row(ui, nc, widths, 0);
    if (ui_button_ex(ui, "Orbits", A->show_orbits ? UI_COL_ACCENT : UI_COL_DIM, true)) A->show_orbits = !A->show_orbits;
    pn_tooltip_last(ui, "Orbit curves of the solar system (chain order; closed for rings)");
    if (ui_button_ex(ui, "Filaments", A->show_filaments ? UI_COL_ACCENT : UI_COL_DIM, true)) A->show_filaments = !A->show_filaments;
    pn_tooltip_last(ui, "Subfield filaments GF(p^d) \xE2\x8A\x82 GF(p^k), d | k (SPEC 10)");
    if (ui_button_ex(ui, "Labels", A->show_labels ? UI_COL_ACCENT : UI_COL_DIM, true)) A->show_labels = !A->show_labels;
    pn_tooltip_last(ui, "Names of galaxies, solar systems and planets in the view");
    if (ui_button_ex(ui, labels[3], nodev ? UI_COL_WARN : (audio && !muted) ? UI_COL_ACCENT : UI_COL_DIM, audio)) {
        if (A->S) synth_set_muted(A->S, !muted);
    }
    if (!audio)
        pn_tooltip_last(ui, A->S ? "Music off: script mode plays music only with --audio" : "Music off: the synthesiser could not start");
    else if (nodev)
        pn_tooltip_last(ui, "No audio device: the music starts when one is connected (checked every 2 s).\n%s",
                        muted ? "Muted: click or M to play it then." : "Click or M to mute it in advance.");
    else
        pn_tooltip_last(ui, muted ? "Procedural soundtrack: muted. Click or M to play it." : "Procedural soundtrack: playing. Click or M to mute it.");
    if (audio) {
        float v = synth_volume(A->S) * 100.0f;
        if (ui_slider_float(ui, "##vol", &v, 0.0f, 100.0f, "%.0f")) synth_set_volume(A->S, v / 100.0f);
        pn_tooltip_last(ui, "Music volume");
    }
    if (ui_button_ex(ui, "Settings", A->show_settings ? UI_COL_ACCENT : UI_COL_DIM, true)) A->show_settings = !A->show_settings;
    pn_tooltip_last(ui, "Limits, sampling, letters, words, device; Add field GF(p^k)");
    if (ui_button_ex(ui, "Help", A->show_help ? UI_COL_ACCENT : UI_COL_DIM, true)) A->show_help = !A->show_help;
    pn_tooltip_last(ui, "Controls, colour legend, rings / blocks / roots / J, K (H)");
    {
        float bx, by, bw, bh = roundf(22.0f * s), r = roundf(4.0f * s);
        bool gpu = A->gpu_ok && A->gpu.available;
        uint32_t dc = gpu ? UI_COL_GOOD : UI_COL_DIM;
        ui_reserve(ui, L->row_h, &bx, &by, &bw);
        by += roundf((L->row_h - bh) * 0.5f);
        /* console badge: no fill, an 8 px square in GOOD (GPU) or grey (CPU), white text */
        ui_draw_rect(ui, bx + roundf(11.0f * s) - r, by + roundf(bh * 0.5f) - r, 2.0f * r, 2.0f * r, dc);
        pn_text_fit(ui, UI_FONT_SMALL, bx + roundf(21.0f * s), by + roundf((bh - ui_font_height(ui, UI_FONT_SMALL)) * 0.5f),
                    bw - roundf(26.0f * s), UI_COL_TEXT, badge);
        if (gpu)
            pn_tooltip_last(ui, "%s\n%.1f GB, %d SMs, compute capability %d.%d\nGalaxy batches use the GPU when it is faster "
                                "(setting: %s); single chains run on the CPU.",
                            A->gpu.name, (double)A->gpu.mem_bytes / 1073741824.0, A->gpu.sm_count, A->gpu.cc_major,
                            A->gpu.cc_minor, A->set.device == BATCH_AUTO ? "auto" : A->set.device == BATCH_GPU ? "GPU" : "CPU");
        else
            pn_tooltip_last(ui, "No CUDA device: every computation runs on the %u CPU threads (identical results, SPEC 8.5).%s%s",
                            gfx_cpu_count(), A->gpu.error[0] ? "\n" : "", A->gpu.error);
    }
    pn_row1(ui);
    ui_panel_end(ui);
}

bool pn_inspector_shown(const app *A)
{
    if (!A->show_inspector || !A->have_universe) return false;
    if (A->level >= VIEW_GALAXY) return true;
    return A->sel_kind == PICK_GALAXY || A->sel_kind == PICK_SOLAR;
}

static void hud_progress(app *A, const pn_layout *L)
{
    ui_ctx *ui = A->ui;
    float p = 0.0f, x, y, w, gl, gr, wd[2];
    char what[256];
    if (!universe_busy(&A->U, &p, what, sizeof what)) return;
    gl = (A->show_left_panel ? L->left_x + L->left_w : 0.0f) + L->m;
    gr = (pn_inspector_shown(A) ? L->insp_x : L->W) - L->m;
    if (gr - gl < roundf(260.0f * L->s)) { gl = L->m; gr = L->W - L->m; }
    w = minf_(roundf(640.0f * L->s), gr - gl);
    x = roundf(gl + (gr - gl - w) * 0.5f);
    y = L->bottom - L->row_h - 2.0f * L->pad - roundf(6.0f * L->s);
    if (!ui_panel_begin(ui, "##progress", &x, &y, w, 0, NULL, UI_PANEL_NO_TITLE, NULL)) return;
    wd[0] = 0.0f;
    wd[1] = roundf(84.0f * L->s);
    ui_layout_row(ui, 2, wd, L->row_h);
    ui_progress(ui, p, what);
    pn_tooltip_last(ui, "%s (%.0f%%)", what, (double)p * 100.0);
    if (ui_button_ex(ui, "Cancel", UI_COL_WARN, true)) {
        universe_cancel(&A->U, UINT32_MAX);
        snprintf(A->status_line, sizeof A->status_line, "Cancelled: partial results are kept (open again to resume).");
    }
    pn_tooltip_last(ui, "Stop every running job; finished results are kept");
    pn_row1(ui);
    ui_panel_end(ui);
}

static void hud_status(app *A, const pn_layout *L)
{
    ui_ctx *ui = A->ui;
    const float lhs = ui_font_height(ui, UI_FONT_SMALL);
    /* the explosion reveal (APP.md 1.2): the status line rises in from below the edge with the top bar and panels */
    const float y = L->H - roundf((30.0f * L->s + lhs) * 0.5f) + roundf((1.0f - pn_reveal(A)) * (30.0f * L->s + lhs));
    char t[64];
    float gl, gr;
    const double fps = A->fps > 0.0f ? (double)A->fps : 60.0;     /* smoothed over real time by app_core */
    snprintf(t, sizeof t, "%.0f fps \xC2\xB7 %.1f ms", fps, 1000.0 / fps);
    {
        /* console plates: black, square, plain text on them (F25) - the FPS text gets its own */
        const float px = roundf(6.0f * L->s), py = roundf(3.0f * L->s);
        ui_draw_rect(ui, L->m - px, y - py, pn_tw(ui, UI_FONT_SMALL, t) + 2.0f * px, lhs + 2.0f * py, UI_RGBA(0, 0, 0, 200));
        ui_draw_text(ui, UI_FONT_SMALL, L->m, y, UI_COL_DIM, t);
    }
    gl = L->m + roundf(140.0f * L->s);
    gr = L->W - L->m - roundf(20.0f * L->s);
    {
        const char *msg = A->status_line[0] ? A->status_line
                                            : "W A S D fly \xC2\xB7 right-drag look \xC2\xB7 wheel speed \xC2\xB7 click select \xC2\xB7 "
                                              "double-click open \xC2\xB7 Backspace up \xC2\xB7 R edit the row \xC2\xB7 Ctrl+F search \xC2\xB7 H help";
        float tw = pn_tw(ui, UI_FONT_SMALL, msg), cx = roundf((L->W - minf_(tw, gr - gl)) * 0.5f);
        uint32_t col = A->status_line[0] ? UI_COL_TEXT : UI_COL_DIM;
        if (cx < gl) cx = gl;
        {
            /* a black plate: the line stays readable over bright planets (world labels keep out of it) */
            const float px = roundf(10.0f * L->s), py = roundf(3.0f * L->s), bw = minf_(tw, gr - gl);
            ui_draw_rect(ui, cx - px, y - py, bw + 2.0f * px, lhs + 2.0f * py, UI_RGBA(0, 0, 0, 200));
        }
        if (tw > gr - gl) pn_text_fit(ui, UI_FONT_SMALL, cx, y, gr - gl, col, msg);
        else ui_draw_text(ui, UI_FONT_SMALL, cx, y, col, msg);
    }
}

void panels_hud(app *A)
{
    pn_layout L;
    if (A->mode != APP_EXPLORE || !A->have_universe || !A->ui) return;
    pn_layout_get(A, &L);
    {
        /* the seed panel (row editor + seed disclosure) at the top left of the free view, every level (design B4). It is
           drawn before the top bar: while it slides in after an explosion it passes behind the breadcrumb and the
           toggles instead of over them (at 1280x720 its path crosses the toggles) */
        float seed[4];
        pn_seed_panel(A, &L, seed);
        hud_breadcrumb(A, &L);
        hud_toggles(A, &L);
        hud_progress(A, &L);
        hud_status(A, &L);
        {
            /* toasts stack in the free view between the side panels, from below the seed panel down to the progress bar:
               never over the inspector or the seed (F21). A narrow free view (1280x720: 552 px) shows them as a
               one-line ticker at the bottom of that area instead of cards that would cover the subject just opened */
            pn_layout LR;                                       /* the revealed places, as the seed's y: a toast issued */
            pn_layout_revealed(A, &LR);                         /* during the reveal keeps one style (card or ticker) */
            const float x0 = A->show_left_panel ? LR.left_x + LR.left_w : 0.0f;
            const float x1 = pn_inspector_shown(A) ? LR.insp_x : LR.W;
            const float y1 = L.bottom - L.row_h - 2.0f * L.pad - roundf(10.0f * L.s);
            float y0 = seed[2] > 0.0f ? seed[1] + seed[3] + L.m : L.top;
            if (y1 - y0 < roundf(60.0f * L.s)) y0 = y1 - roundf(60.0f * L.s);   /* the seed's height rule leaves >= 72 px */
            ui_set_toast_area(A->ui, x0, y0, x1 - x0, y1 - y0);
            if (x1 - x0 < roundf(800.0f * L.s)) ui_set_toast_style(A->ui, UI_TOAST_TICKER);
        }
    }
}

/* =========================================================================================== hover card === */
/* the hover card's rectangle of the last frame it was drawn in (app_core keeps world labels out of it) */
static struct { float r[4]; uint64_t frame; bool valid; } HCARD;

bool pn_hover_card_rect(float out[4])
{
    if (!HCARD.valid) return false;
    memcpy(out, HCARD.r, sizeof HCARD.r);
    return true;
}

/* APP.md 1.3: the object under the pointer gets a small card beside it (galaxy: name, p, k, q, IRRs, state; star:
 * IRR and outcome; planet: index, row, det, flags). Drawn on the base layer with the labels, so panels stay on top. */
static void hover_card(app *A)
{
    ui_ctx *ui = A->ui;
    const universe *uv = &A->U;
    const float s = g_s, pad = roundf(9.0f * s), gap = roundf(2.0f * s);
    const float lt = ui_font_height(ui, UI_FONT_UI), ls = ui_font_height(ui, UI_FONT_SMALL);
    char line[5][200];
    uint32_t col[5];
    int nl = 0, i;
    float w = 0.0f, h, x, y;
    const galaxy *g;
    HCARD.valid = false;
    if (A->hover_kind == PICK_NONE || A->hover_gi >= uv->ng || ui_wants_mouse(ui)) return;
    g = &uv->g[A->hover_gi];
    for (i = 0; i < 5; i++) { line[i][0] = '\0'; col[i] = UI_COL_DIM; }
    if (A->hover_kind == PICK_GALAXY) {
        char q[64], cnt[64];
        uint32_t scol;
        const char *st = pn_galaxy_state_word(g, &scol);
        pn_q_text(g, q, sizeof q);
        pn_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);
        snprintf(line[nl], sizeof line[0], "%s", g->name); col[nl++] = g->custom ? UI_COL_GOLD : UI_COL_TEXT;
        snprintf(line[nl], sizeof line[0], "p = %u \xC2\xB7 k = %u \xC2\xB7 q = %s", g->p, g->k, q); col[nl++] = UI_COL_TEXT;
        if (g->k == 1) snprintf(line[nl], sizeof line[0], "prime field: one solar system, the integers mod %u", g->p);
        else snprintf(line[nl], sizeof line[0], "%s solar system%s (irreducible polynomial%s)", cnt,
                      g->irr_exact_valid && g->irr_exact == 1 ? "" : "s", g->irr_exact_valid && g->irr_exact == 1 ? "" : "s");
        col[nl++] = UI_COL_DIM;
        if ((g->solars || g->released) && g->summaries_done) {
            char a[96], b[32], c[32];
            pn_rings_text(g, a, sizeof a);
            pn_u64(g->n_blocked, b, sizeof b);
            pn_u64(g->n_capped, c, sizeof c);
            snprintf(line[nl], sizeof line[0], "%s%s%s \xC2\xB7 %s blocked \xC2\xB7 %s capped", st[0] ? st : "", st[0] ? " \xC2\xB7 " : "",
                     a, b, c);
            col[nl++] = scol;
        } else {
            snprintf(line[nl], sizeof line[0], "%s", st[0] ? st : "not opened"); col[nl++] = scol;
        }
        if (!(A->level >= VIEW_GALAXY && A->gi == A->hover_gi)) { snprintf(line[nl], sizeof line[0], "double-click to open"); col[nl++] = UI_COL_ACCENT; }
    } else if (A->hover_kind == PICK_SOLAR && g->solars && A->hover_si < g->n_solar) {
        const solar *so = &g->solars[A->hover_si];
        char oc[96], nm[96];
        uint32_t oc_col = pn_solar_outcome(so, oc, sizeof oc);
        pn_solar_name(g, so, nm, sizeof nm);
        if (strcmp(nm, so->label) != 0 && g->k > 1)
            snprintf(line[nl], sizeof line[0], "%s \xC2\xB7 code %s \xC2\xB7 %s", nm, so->label, g->name);
        else
            snprintf(line[nl], sizeof line[0], "%s \xC2\xB7 %s", nm, g->name);
        col[nl++] = UI_COL_TEXT;
        snprintf(line[nl], sizeof line[0], "%s", so->form); col[nl++] = UI_COL_DIM;
        snprintf(line[nl], sizeof line[0], "%s", oc[0] && strcmp(oc, "-") ? oc : "not computed yet"); col[nl++] = oc_col;
        if (!(A->level == VIEW_SOLAR && A->gi == A->hover_gi && A->si == A->hover_si)) {
            snprintf(line[nl], sizeof line[0], "double-click to open"); col[nl++] = UI_COL_ACCENT;
        }
    } else if (A->hover_kind == PICK_PLANET && g->solars && A->hover_si < g->n_solar) {
        const solar *so = &g->solars[A->hover_si];
        const chain_t *C = &so->chain;
        char a[32], row[160];
        uint32_t pi = A->hover_planet;
        if (so->state != SS_READY || !C->count || pi >= C->count || !so->field_ready) return;
        pn_u64(C->count, a, sizeof a);
        if (C->status == CH_LOOP && C->loop_len == 1)        /* a fixed point: say so where the user looks (B9) */
            snprintf(line[nl], sizeof line[0], "planet #%lld of %s \xC2\xB7 fixed point: P_1 = P_0 \xC2\xB7 %s", pn_round(so, pi), a, g->name);
        else
            snprintf(line[nl], sizeof line[0], "planet #%lld of %s \xC2\xB7 %s \xC2\xB7 %s", pn_round(so, pi), a, so->label, g->name);
        col[nl++] = UI_COL_TEXT;
        pn_row_text(&so->F, chain_row(C, pi), C->n, pn_style_for(&so->F), row, sizeof row);
        if (strlen(row) > 60) memcpy(row + 57, "...", 4);
        snprintf(line[nl], sizeof line[0], "row %s", row); col[nl++] = UI_COL_TEXT;
        {
            gf_limb d[GF_MAX_K];
            char e[96];
            extrap_det_of_row(&so->F, C->n, chain_row(C, pi), d);
            pn_elem(&so->F, d, pn_style_for(&so->F), false, e, sizeof e);
            if (strlen(e) > 48) memcpy(e + 45, "...", 4);
            snprintf(line[nl], sizeof line[0], "det %s%s", e, gf_is_zero(&so->F, d) ? " (singular)" : ""); col[nl++] = UI_COL_DIM;
        }
        {
            const uint8_t f = C->flags[pi];
            snprintf(line[nl], sizeof line[0], "%s%s%s%s%s", (f & PL_START) ? "start P_0 \xC2\xB7 " : "", (f & PL_DEAD) ? "dead planet \xC2\xB7 " : "",
                     (f & PL_ROOT) ? "root \xC2\xB7 " : "", (f & PL_SYMCOPY) ? "symmetric copy \xC2\xB7 " : "",
                     (f & PL_ZERO_INV) ? "zero-inversion ring \xC2\xB7 " : "");
            if (line[nl][0]) { size_t L = strlen(line[nl]); if (L >= 4) line[nl][L - 4] = '\0'; col[nl++] = UI_COL_GOLD; }
        }
        snprintf(line[nl], sizeof line[0], "click: Planet tab \xC2\xB7 double-click: fly there"); col[nl++] = UI_COL_ACCENT;
    } else {
        return;
    }
    for (i = 0; i < nl; i++) w = maxf_(w, pn_tw(ui, i == 0 ? UI_FONT_UI : UI_FONT_SMALL, line[i]));
    w = minf_(roundf(w + 2.0f * pad), roundf(420.0f * s));
    h = roundf(2.0f * pad + lt + (float)(nl - 1) * (ls + gap));
    x = (float)A->in.mx + roundf(18.0f * s);
    y = (float)A->in.my + roundf(20.0f * s);
    if (x + w > (float)A->width - 4.0f) x = maxf_(4.0f, (float)A->in.mx - w - roundf(12.0f * s));
    if (y + h > (float)A->height - 4.0f) y = maxf_(4.0f, (float)A->in.my - h - roundf(12.0f * s));
    HCARD.r[0] = x; HCARD.r[1] = y; HCARD.r[2] = w; HCARD.r[3] = h;
    HCARD.valid = true;
    HCARD.frame = A->frame;
    ui_overlay_begin(ui);                                /* with the tooltips: above panels and toasts */
    ui_draw_rect(ui, x, y, w, h, UI_COL_PANEL);          /* console card: black, a 1 px white frame, square */
    ui_draw_rect_outline(ui, x, y, w, h, 1.0f, UI_COL_LINE);
    {
        float ty = y + pad;
        for (i = 0; i < nl; i++) {
            const int font = i == 0 ? UI_FONT_UI : UI_FONT_SMALL;
            pn_text_fit(ui, font, x + pad, ty, w - 2.0f * pad, col[i], line[i]);
            ty += (i == 0 ? lt : ls) + gap;
        }
    }
    ui_overlay_end(ui);
}

/* =============================================================================================== labels === */
void panels_labels(app *A)
{
    const render_label *lab = NULL;
    size_t n, i;
    if (A->mode == APP_EXPLORE && A->have_universe && A->ui) {
        g_s = A->dpi > 0.25f ? A->dpi : 1.0f;
    }
    if (A->mode != APP_EXPLORE || !A->have_universe || !A->R || !A->ui) return;
    if (!A->show_labels) { hover_card(A); return; }
    n = render_labels(A->R, &lab);
    for (i = 0; i < n && lab; i++) {
        uint32_t c = lab[i].color;
        float a = clampf_(lab[i].alpha, 0.0f, 1.0f) * (float)(c >> 24) / 255.0f;
        if (a <= 0.01f) continue;
        c = (c & 0x00FFFFFFu) | ((uint32_t)(a * 255.0f + 0.5f) << 24);
        ui_draw_text_shadow(A->ui, lab[i].big ? UI_FONT_UI : UI_FONT_LABEL, lab[i].x, lab[i].y, c, lab[i].text);
    }
    hover_card(A);
}

/* ================================================================================================= help === */
static void legend_row(ui_ctx *ui, uint32_t col, int shape, const char *name, const char *meaning)
{
    const float s = g_s, lh = ui_font_height(ui, UI_FONT_UI);
    const float c1 = roundf(34.0f * s), c2 = roundf(210.0f * s);
    float w = pn_width(ui), x, y, ww;
    int lines = pn_wrap(ui, UI_FONT_UI, meaning, w - c2, false, 0, 0, 0);
    ui_reserve(ui, (float)(lines < 1 ? 1 : lines) * lh, &x, &y, &ww);
    {
        float cx = x + roundf(12.0f * s), cy = y + roundf(lh * 0.5f), r = roundf(6.0f * s);
        switch (shape) {
        case 0: ui_draw_circle(ui, cx, cy, r, col, true); break;                                   /* dot */
        case 1: ui_draw_circle(ui, cx, cy, r, col, false); ui_draw_circle(ui, cx, cy, roundf(2.5f * s), col, true); break;
        case 2: ui_draw_rect_round(ui, cx - r, cy - r * 0.6f, 2.0f * r, 1.2f * r, roundf(2.0f * s), col); break;
        case 3: ui_draw_line(ui, cx - r, cy, cx + r, cy, maxf_(1.0f, 2.0f * s), col); break;          /* line */
        default:                                                                                    /* ringed planet */
            ui_draw_circle(ui, cx, cy, roundf(4.0f * s), col, true);
            ui_draw_line(ui, cx - r - 2.0f, cy + 2.0f, cx + r + 2.0f, cy - 2.0f, maxf_(1.0f, 1.2f * s), col);
            break;
        }
    }
    pn_text_fit(ui, UI_FONT_UI, x + c1, y, c2 - c1 - roundf(8.0f * s), UI_COL_TEXT, name);
    pn_wrap(ui, UI_FONT_UI, meaning, w - c2, true, x + c2, y, UI_COL_DIM);
    ui_spacing(ui, -roundf(2.0f * s));
}

int pn_help_tab = 0;

void panels_help(app *A)
{
    static const char *tabs[3] = { "Controls", "Colours", "Concepts" };
    int tab = pn_help_tab < 0 || pn_help_tab > 2 ? 0 : pn_help_tab;
    static uint64_t drawn_frame = UINT64_MAX;
    ui_ctx *ui = A->ui;
    pn_layout L;
    float w, h, kw;
    if (!ui || pn_modal_owner(A) != PN_MODAL_HELP) return;
    if (drawn_frame == A->frame) return;                  /* at most once per frame */
    drawn_frame = A->frame;
    pn_layout_get(A, &L);
    /* at most 1200 x 1020 px at 96 dpi, 15 px from the window's edges: the tallest tab (Colours: about 956 px in the
       clusters layout, 974 px in the wheel layout at this width) fits a 1920x1080 client area and a maximized window on
       a 1080p monitor (about 1017 px tall, 987 px of dialog); at 940 x 860 its last sections were hidden. Smaller
       windows (the default window is 80 % of the monitor) scroll the tab. */
    w = minf_(roundf(1200.0f * L.s), L.W - roundf(30.0f * L.s));
    h = minf_(roundf(1020.0f * L.s), L.H - roundf(30.0f * L.s));
    if (!ui_modal_begin(ui, "help", "Help \xC2\xB7 Multi-Galois Field Explorer", w, h)) { A->show_help = false; return; }
    {
        float bw[2];
        bw[0] = 0.0f;
        bw[1] = roundf(100.0f * L.s);
        ui_layout_row(ui, 2, bw, 0);
        if (ui_tabs(ui, "##helptabs", tabs, 3, &tab)) pn_help_tab = tab;
        if (ui_button_ex(ui, "Close", UI_COL_DIM, true)) A->show_help = false;
        pn_row1(ui);
    }
    ui_spacing(ui, roundf(4.0f * L.s));
    kw = roundf(230.0f * L.s);
    if (tab == 0) {
        static const char *const K[][2] = {
            { "W A S D / arrows", "fly" },
            { "Q / E", "down / up" },
            { "Shift", "\xC3\x97" "5 speed" },
            { "Right mouse drag", "look around (orbit around the selection when one is selected)" },
            { "Mouse wheel", "flight speed (or zoom toward the cursor in orbit mode)" },
            { "Left click", "select \xC2\xB7 double-click: fly in / open" },
            { "F", "fly to the selection" },
            { "Backspace / Esc", "up one level (planet \xE2\x86\x92 solar system \xE2\x86\x92 galaxy \xE2\x86\x92 universe); Esc also closes dialogs" },
            { "Home", "back to the universe overview" },
            { "PgUp / PgDn", "previous / next planet in the chain" },
            { "Ctrl+F", "search (galaxies, IRRs, planets, words, determinants)" },
            { "R or F2", "edit your row (top left): Enter or Apply applies, Esc or Revert reverts; a harmless edit applies by "
                         "itself 0.7 s after you stop typing; typing never flies the camera" },
            { "L", "switch the galaxy layout: clusters / colour wheel (Settings has the same choice; a universe much larger "
                   "than the default one is placed in the background, with the progress bar)" },
            { "M", "mute music" },
            { "F11", "fullscreen" },
            { "H", "help overlay (this window)" },
            { "F12", "screenshot (PNG next to the exe)" },
        };
        size_t i;
        ui_heading(ui, "Controls");
        for (i = 0; i < sizeof K / sizeof K[0]; i++) {
            float x, y, ww, lh = ui_font_height(ui, UI_FONT_UI);
            float cw = pn_width(ui);
            int lines = pn_wrap(ui, UI_FONT_UI, K[i][1], cw - kw, false, 0, 0, 0);
            ui_reserve(ui, (float)(lines < 1 ? 1 : lines) * lh, &x, &y, &ww);
            ui_draw_text(ui, UI_FONT_MONO, x, y + 1.0f, UI_COL_ACCENT, K[i][0]);
            pn_wrap(ui, UI_FONT_UI, K[i][1], cw - kw, true, x + kw, y, UI_COL_TEXT);
            ui_spacing(ui, -roundf(2.0f * L.s));
        }
        ui_heading(ui, "Script mode (verification)");
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM,
                   "mgfe.exe --hidden --script \"text E8 B5 FC C2;enc hex;explode;galaxy GF(2^8);wait;solar 0x11B;wait;"
                   "planet 46;tab planet;frames 30;shot p.png;quit\"  (docs/APP.md section 4)");
    } else if (tab == 1) {
        ui_heading(ui, "Galaxies (fields GF(p^k))");
        legend_row(ui, UI_RGBA(120, 190, 255, 255), 0, "hue", "characteristic p: a golden-ratio walk over the primes (each p its own hue and direction)");
        legend_row(ui, UI_RGBA(200, 200, 210, 255), 0, "saturation", "extension degree k (prime fields are the palest)");
        legend_row(ui, UI_COL_TEXT, 0, "arms, size", "number of spiral arms = min(k, 6); size grows with log q");
        /* the two rows describe the active galaxy layout (L switches it; Settings > Galaxy layout) */
        if ((A->have_universe ? A->U.set.layout : A->set.layout) == LAYOUT_WHEEL) {
            legend_row(ui, UI_COL_TEXT, 3, "position", "colour wheel layout (L: clusters): each characteristic p is a ray from "
                                                     "the centre (SPEC 10): its direction is p's place on the hue wheel, and "
                                                     "the distance from the centre is log q, so GF(p), GF(p\xC2\xB2), "
                                                     "GF(p\xC2\xB3), \xE2\x80\xA6 lie evenly spaced on it and fields of equal size are "
                                                     "equally far out (GF(2^8) beside GF(251)). The prime fields form the rim, a "
                                                     "colour wheel; the extension fields of p < 256 are the spokes; added giants "
                                                     "such as GF(3301^40) sit further out on their rays (distance log-compressed)");
            legend_row(ui, UI_RGBA(160, 190, 255, 120), 3, "filaments", "subfield inclusions GF(p^d) \xE2\x8A\x82 GF(p^k) for d | k: "
                                                                       "they run along the ray of p");
        } else {
            legend_row(ui, UI_COL_TEXT, 3, "position", "cluster layout (L: colour wheel): the fields of one characteristic p form "
                                                     "a cluster; its direction is p's place on the hue wheel and its distance "
                                                     "from the centre grows with p (the n-th prime at about 1,200\xC2\xB7\xE2\x88\x9An "
                                                     "units, p = 2 at the centre), so the extension fields of small primes form "
                                                     "the core and the prime fields surround it; inside a cluster GF(p^k) lies on "
                                                     "a small outward spiral by k; an added field joins the cluster of its p (or "
                                                     "starts one at the edge)");
            legend_row(ui, UI_RGBA(160, 190, 255, 120), 3, "filaments", "subfield inclusions GF(p^d) \xE2\x8A\x82 GF(p^k) for d | k: "
                                                                       "they stay inside the cluster of p");
        }
        legend_row(ui, UI_COL_GOLD, 0, "gold name", "a field you added (Add field GF(p^k))");
        legend_row(ui, UI_RGBA(150, 205, 255, 200), 1, "dashed ring", "a galaxy you have opened or computed (overview)");
        legend_row(ui, UI_COL_DIM, 3, "hidden", "a field too small for your row (q at most its largest number) is not shown; "
                                               "it comes back when a row fits it");
        ui_heading(ui, "Solar systems (stars = irreducible polynomials)");
        legend_row(ui, UI_COL_RING, 1, "blue-white", "ring: the chain returns to its start (a loop); the star wears a thin circle. "
                                                     "A ring of 1 planet is a fixed point: P_1 = P_0");
        legend_row(ui, UI_COL_BLOCKED, 0, "orange-red", "blocked: a singular planet ends the chain");
        legend_row(ui, UI_COL_CAPPED, 0, "violet", "capped: no ring or block within the planet limit");
        legend_row(ui, PN_COL_NOTCOMP, 0, "grey", "not computed yet");
        legend_row(ui, UI_COL_TEXT, 0, "star size", "log of the planet count");
        legend_row(ui, UI_COL_TEXT, 3, "orbit", "a ring lies on one closed circle (a torus coil from 400 planets on); a blocked "
                                              "chain is an open spiral whose turns widen toward the dead planet");
        ui_heading(ui, "Planets (matrices of the chain)");
        legend_row(ui, UI_RGBA(200, 170, 120, 255), 0, "base hue", "circular mean of the top-row values (angles 2\xCF\x80v/q)");
        legend_row(ui, UI_COL_TEXT, 0, "size", "multiplicative order of det(P) relative to q - 1 (else det mod 997)");
        legend_row(ui, UI_RGBA(150, 200, 255, 200), 1, "atmosphere", "diversity of the 2\xC3\x97" "2 minors (distinct values, ties broken "
                                                                    "by their spread) ranked within the solar system: clear skies "
                                                                    "on the least diverse planets, thick clouds on the most diverse");
        legend_row(ui, UI_RGBA(200, 180, 140, 255), 2, "bands, caps", "seeded by the MICRO zero count and the four smallest minors "
                                                                     "mod 64: a third banded giants, the rest rocky, a quarter with ice caps");
        legend_row(ui, UI_RGBA(220, 200, 160, 255), 4, "zero-inversion ring", "the round that made this planet inverted a 0 entry "
                                                                             "(zero-inversion event, SPEC 3.4)");
        legend_row(ui, UI_RGBA(210, 210, 220, 255), 1, "moon", "symmetric copy of the start, the start itself, or the root");
        legend_row(ui, UI_RGBA(40, 40, 44, 255), 0, "black, cracked", "the dead planet: singular, it blocks the chain (grey marker ring)");
        legend_row(ui, UI_COL_GOLD, 0, "gold glow", "contributes letters to the selected dictionary hit (gold path)");
        ui_heading(ui, "Interface (console: black panels, white text and frames)");
        legend_row(ui, UI_COL_TEXT, 2, "white", "text, numbers, frames; the current tab and a pressed button in inverse video");
        legend_row(ui, UI_COL_DIM, 2, "grey", "captions, hints, zero entries, inactive toggles");
        legend_row(ui, UI_COL_GOLD, 2, "gold", "discoveries: word hits, striking insights, master numbers");
        legend_row(ui, UI_COL_WARN, 2, "amber", "warnings, a row draft waiting for Enter, interpretive (numerology) content");
        legend_row(ui, UI_COL_BAD, 2, "red", "errors, a row that cannot be used, singular matrices");
        legend_row(ui, UI_COL_GOOD, 2, "green", "[PROVEN] statements, finished galaxies, the start P_0");
    } else {
        ui_heading(ui, "Your row and its seed");
        pn_row1(ui);
        ui_text_ex(ui, UI_FONT_UI, UI_COL_TEXT,
                   "The numbers you type (or the codes of your text: ASCII, UTF-8 bytes, UTF-16 units) are the first row of a "
                   "circulant matrix P_0, the seed, shown at the top left (R or F2 edits it at every level; the galaxy, solar "
                   "system and planet you are at are kept). A galaxy GF(q) holds the row when q is larger than every number "
                   "in it: its elements are those numbers themselves; the others are hidden. A ring of 1 planet is a fixed "
                   "point: P_1 = P_0 (the identity is one: it is its own inverse, and the entrywise inverse keeps 1 and 0). "
                   "Numbers are decimal by default (Settings or the Planet tab switch to hex or polynomials).");
        ui_heading(ui, "Chains");
        pn_status_row(ui, PN_CONVENTION, "A round is R = E \xE2\x88\x98 I: the matrix inverse I, then the entrywise inverse E with 0 \xE2\x86\x92 0 (0 stays 0). "
                                         "Planet P_r = R(P_(r-1)), P_0 = the circulant of your start row (SPEC 3.1).", true);
        pn_status_row(ui, PN_PROVEN, "Injectivity: R is injective, so the first repeated planet is always P_0. A chain either returns "
                                     "to its start (a ring) or runs into a singular matrix (blocked); it never enters a cycle that "
                                     "excludes its start (SPEC 3.2).", true);
        pn_status_row(ui, PN_PROVEN, "Rings: if some planet is a symmetric copy g\xC2\xB7P_0 of the start (scaling, rotation, reflection, "
                                     "multipliers, Frobenius), the chain is a ring whose length is a multiple of the FIRST round at "
                                     "which such a copy appears (later copies need not divide it: FC C2 30 C5 under 0x11B has "
                                     "copies at 6, 12, 18, ... and a ring of 60) (SPEC 3.5).", true);
        pn_status_row(ui, PN_PROVEN, "Blocks: blocked after r rounds means P_r is singular; it is kept as the dead planet. "
                                     "A singular start is blocked after 0 rounds (SPEC 3.2).", true);
        pn_status_row(ui, PN_PROVEN, "Roots: walking backwards (I \xE2\x88\x98 E) from P_0 either returns to P_0 (a ring) or reaches a "
                                     "matrix whose entrywise inverse is singular: the root. (polynomial, root) identifies a chain (SPEC 3.3).", true);
        pn_status_row(ui, PN_PROVEN, "Confinement: matrix and entrywise inverses never leave the subfield generated by the start, so a "
                                     "start inside GF(p^d) keeps the whole chain there (SPEC 1.8).", true);
        pn_status_row(ui, PN_PROVEN, "DET blocks: after a symmetric copy at round k without a Frobenius part (scaling, rotation, "
                                     "reflection, multipliers), det(P_(j+k)) = \xCE\xBC\xC2\xB7" "det(P_j): the determinant stream comes "
                                     "in blocks of k values (SPEC 4.2). With a Frobenius part det(P_(j+k)) = \xCE\xBC\xC2\xB7"
                                     "det(P_j)^(p^f) instead.", true);
        ui_heading(ui, "J and K (4\xC3\x97" "4 circulants in characteristic 2)");
        pn_status_row(ui, PN_CONVENTION, "For a row c0 c1 c2 c3 with p = c0+c2 \xE2\x89\xA0 0 and q = c1+c3 \xE2\x89\xA0 0: u = c0c2/p\xC2\xB2, "
                                         "v = c1c3/q\xC2\xB2, R = (p/q)\xC2\xB2, J = u+v, K = (R+1/R)u\xC2\xB2 + u + J\xC2\xB2/R (SPEC 5.1).", true);
        pn_status_row(ui, PN_VERIFIED, "J never changes along a chain; K changes only at zero-inversion events (60 GF(256) runs, "
                                       "SPEC 5.2).", true);
        pn_status_row(ui, PN_VERIFIED, "J and K are a postcode, not an identity: under AES 131,580 four-byte strings share (J, K) = "
                                       "(4, 225) (SPEC 5.3).", true);
        ui_heading(ui, "Words and numbers");
        pn_status_row(ui, PN_PROVEN, "Expected accidental hits E = \xE2\x88\x91 (L - |w| + 1) \xC3\x97 \xE2\x88\x8F f(letters) under an i.i.d. "
                                     "letter model; the app compares observed hits with E and with shuffles (SPEC 7.4).", true);
        pn_status_row(ui, PN_CONVENTION, "Word hits are experimental search results, never evidence of an intended message by "
                                         "themselves. Numerology is labelled interpretive (SPEC 7.5).", true);
        pn_status_row(ui, PN_OBSERVED, "Most general 5\xC3\x97" "5 loops pass through two bounce points (8 of 13 observed, SPEC 6).", true);
        /* the key to the status labels, on the tab that uses them (on every tab it cost the Colours tab its fit) */
        pn_row1(ui);
        ui_spacing(ui, roundf(8.0f * L.s));
        ui_text_ex(ui, UI_FONT_SMALL, UI_COL_DIM, "Status labels: [PROVEN] proof or standard theorem \xC2\xB7 [VERIFIED] checked "
                                                  "exhaustively or on large samples \xC2\xB7 [OBSERVED] hypothesis \xC2\xB7 [CITED] literature "
                                                  "\xC2\xB7 [CONVENTION] a definition of this project");
    }
    ui_modal_end(ui);
}
