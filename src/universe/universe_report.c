/* universe_report.c - galaxy-level insights, search and exports of the universe (universe.h). Main thread only.
 * Owner: universe.
 *
 * universe_galaxy_insights clears `out` (n = 0, its allocation is reused) and fills it; planet = UINT32_MAX for
 * every galaxy-level insight (the texts name the solar systems by label).
 * universe_search understands (case-insensitive, spaces ignored): "GF(2^8)", "2^8", "GF(256)", "256", "3301"
 * (q = N and every galaxy of characteristic N), IRR labels, codes and forms ("283", "0x11B", "x^3+2x+1": listed solar
 * systems - a code matches in decimal and in 0x hex whatever the number format - plus the galaxy an unlisted IRR belongs
 * to), "planet 46" / "round 46" (rounds from P_0 in every opened solar system), "det 35" / "det 0x35" (planets with that
 * determinant; a bare number is decimal, and in the hex number format for p = 2 it is read both ways), and dictionary
 * words found in opened solar systems (with their planet). universe_search_ex drops the results that name a hidden
 * galaxy (SPEC 2.5) and counts them.
 * Exports write decimal or hex numbers (U->set.numfmt; POLY falls back to decimal: a row must split into entries); the
 * CSV is always decimal.
 */
#include "universe_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UV_NONE UINT32_MAX

/* ================================================================================================
 * galaxy insights
 * ============================================================================================== */

/* singular or plural noun for a count */
static const char *pl(uint64_t v, const char *one, const char *many) { return v == 1 ? one : many; }

static const char *outcome_text(const mgfe_batch_result *r, char *buf, size_t n)
{
    char a[32];
    switch ((chain_status)r->status) {
    case CH_LOOP:
        if (r->loop_len == 1) {
            snprintf(buf, n, "fixed point");              /* a ring of 1 planet: P_1 = P_0 (SPEC 3.2) */
            break;
        }
        uv_fmt_u64(r->loop_len, a, sizeof a);
        snprintf(buf, n, "ring of %s %s", a, pl(r->loop_len, "planet", "planets"));
        break;
    case CH_BLOCKED: uv_fmt_u64(r->rounds, a, sizeof a); snprintf(buf, n, "blocked after %s %s", a, pl(r->rounds, "round", "rounds")); break;
    case CH_BLOCKED_ZERO:
        uv_fmt_u64(r->rounds, a, sizeof a);
        snprintf(buf, n, "blocked (strict) after %s %s", a, pl(r->rounds, "round", "rounds"));
        break;
    case CH_CAPPED: uv_fmt_u64(r->rounds + 1u, a, sizeof a); snprintf(buf, n, "unterminated within %s planets", a); break;
    default: snprintf(buf, n, "not finished"); break;
    }
    return buf;
}

typedef struct { uint32_t len, si; } len_si;

static int cmp_len_si(const void *a, const void *b)
{
    const len_si *x = (const len_si *)a, *y = (const len_si *)b;
    if (x->len != y->len) return x->len < y->len ? -1 : 1;
    return x->si < y->si ? -1 : (x->si > y->si ? 1 : 0);
}

/* groups of equal ring lengths, recomputed only when the galaxy's list changed (no allocation otherwise) */
static void equal_rings_update(const galaxy *g, ugal_priv *P)
{
    len_si *loops;
    uint32_t i, nl = 0, s0 = 0;
    if (P->eq_valid && P->eq_ver == g->list_version) return;
    P->eq_valid = true;
    P->eq_ver = g->list_version;
    P->n_eq = 0;
    if (!g->solars || g->n_solar < 2) return;
    loops = (len_si *)malloc(sizeof(len_si) * (size_t)g->n_solar);
    if (!loops) return;
    for (i = 0; i < g->n_solar; i++) {
        const solar *s = &g->solars[i];
        if (!s->summary_valid || s->summary.status != (uint32_t)CH_LOOP) continue;
        loops[nl].len = s->summary.loop_len;
        loops[nl].si = i;
        nl++;
    }
    qsort(loops, nl, sizeof *loops, cmp_len_si);
    while (s0 < nl && P->n_eq < 3u) {
        uint32_t e = s0 + 1u, t;
        while (e < nl && loops[e].len == loops[s0].len) e++;
        if (e - s0 >= 2u) {
            P->eq_len[P->n_eq] = loops[s0].len;
            P->eq_cnt[P->n_eq] = e - s0;
            for (t = 0; t < 4u; t++) P->eq_si[P->n_eq][t] = s0 + t < e ? loops[s0 + t].si : UV_NONE;
            P->n_eq++;
        }
        s0 = e;
    }
    free(loops);
}

static void numerology_insight(const universe *U, insights *out)
{
    const numerology_values *N = &U->numer;
    char a[32], b[32], c[32];
    if (N->letters == 0) {
        insights_add(out, INS_INFO, INSK_NUMEROLOGY, UV_NONE,
                     "Numerology (interpretive): your input has no letters, so the traditional letter sums are 0.");
        return;
    }
    uv_fmt_u64(N->simple, a, sizeof a);
    uv_fmt_u64(N->pythagorean, b, sizeof b);
    uv_fmt_u64(N->chaldean, c, sizeof c);
    {
        /* master numbers (11, 22, 33) are named as on the title card and in mgfe_cli */
#define MASTER(v) (numerology_is_master(v) ? " (master number)" : "")
        insights_add(out, INS_INFO, INSK_NUMEROLOGY, UV_NONE,
                     "Numerology of your input (interpretive, not mathematics): %u letter%s; simple sum %s -> root %u%s (%s), "
                     "Pythagorean %s -> %u%s, Chaldean %s -> %u%s, Gematria Primus %llu -> %u%s; soul urge (vowels) %u%s, "
                     "personality (consonants) %u%s.",
                     N->letters, N->letters == 1 ? "" : "s", a, N->root_simple, MASTER(N->root_simple),
                     numerology_keyword(N->root_simple)[0] ? numerology_keyword(N->root_simple) : "-",
                     b, N->root_pyth, MASTER(N->root_pyth), c, N->root_chald, MASTER(N->root_chald),
                     (unsigned long long)N->gematria_primus, N->root_primus, MASTER(N->root_primus),
                     N->root_vowels, MASTER(N->root_vowels), N->root_consonants, MASTER(N->root_consonants));
#undef MASTER
    }
}

void universe_galaxy_insights(const universe *U, uint32_t gi, insights *out)
{
    const galaxy *g;
    char cnt[64], a[32], b[32], o[96];
    uint32_t i;
    if (!out) return;
    out->n = 0;
    if (!U || !U->g || gi >= U->ng) return;
    g = &U->g[gi];
    uv_fmt_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);

    if (!g->solars || !g->n_solar) {
        if (g->k == 1)
            insights_add(out, INS_INFO, INSK_CHAIN, UV_NONE,
                         "%s is a prime field: one solar system, the integers mod %u (SPEC 1.2). Open it to compute its chain.",
                         g->name, g->p);
        else
            insights_add(out, INS_INFO, INSK_CHAIN, UV_NONE,
                         "%s has %s solar systems (monic irreducible polynomials of degree %u over GF(%u)). Open it to compute their chains.",
                         g->name, cnt, g->k, g->p);
        numerology_insight(U, out);
        return;
    }
    uv_fmt_u64(g->summaries_done, a, sizeof a);
    uv_fmt_u64(g->n_solar, b, sizeof b);
    {
        char samp[128] = "", rings[96];
        char capt[32], nl[32], nb[32], nc[32], nf[32];
        uv_fmt_u64(uv_planet_cap(&U->set, g->p, g->k), capt, sizeof capt);
        uv_fmt_u64(g->n_loops, nl, sizeof nl);
        uv_fmt_u64(g->n_blocked, nb, sizeof nb);
        uv_fmt_u64(g->n_capped, nc, sizeof nc);
        uv_fmt_u64(g->n_fixed, nf, sizeof nf);
        /* rings of 1 planet are fixed points (SPEC 3.2): "64 fixed points", or "60 rings (4 fixed points)" */
        if (g->n_loops && g->n_fixed == g->n_loops) snprintf(rings, sizeof rings, "%s %s", nf, pl(g->n_fixed, "fixed point", "fixed points"));
        else if (g->n_fixed)
            snprintf(rings, sizeof rings, "%s %s (%s %s)", nl, pl(g->n_loops, "ring", "rings"), nf, pl(g->n_fixed, "fixed point", "fixed points"));
        else snprintf(rings, sizeof rings, "%s %s", nl, pl(g->n_loops, "ring", "rings"));
        if (g->sampled) snprintf(samp, sizeof samp, " (a deterministic sample of %s out of %s)", b, cnt);
        insights_add(out, INS_INFO, INSK_CHAIN, UV_NONE,
                     "%s: %s of %s solar %s summarised%s: %s, %s blocked, %s unterminated within %s planets%s.",
                     g->name, a, b, pl(g->n_solar, "system", "systems"), samp, rings, nb, nc,
                     capt, g->n_other ? " (some not finished)" : "");
        if (g->n_solar && g->summaries_done == g->n_solar && g->n_fixed == g->n_solar)
            insights_add(out, INS_NOTABLE, INSK_CHAIN, UV_NONE,
                         "Every solar system has a fixed point: the start maps to itself (P_1 = P_0).");
        if (g->identical && g->k > 1)
            insights_add(out, INS_INFO, INSK_SUBFIELD, UV_NONE,
                         "Every number of your row is below %u, so in %s they are constants of GF(%u): all %s solar systems "
                         "run the same chain (one chain was computed, SPEC 2.6).", g->p, g->name, g->p, b);
    }

    /* extremes */
    {
        uint32_t lr = UV_NONE, sr = UV_NONE, qb = UV_NONE, lb = UV_NONE;
        for (i = 0; i < g->n_solar; i++) {
            const solar *s = &g->solars[i];
            if (!s->summary_valid) continue;
            if (s->summary.status == (uint32_t)CH_LOOP) {
                if (lr == UV_NONE || s->summary.loop_len > g->solars[lr].summary.loop_len) lr = i;
                if (sr == UV_NONE || s->summary.loop_len < g->solars[sr].summary.loop_len) sr = i;
            } else if (s->summary.status == (uint32_t)CH_BLOCKED || s->summary.status == (uint32_t)CH_BLOCKED_ZERO) {
                if (qb == UV_NONE || s->summary.rounds < g->solars[qb].summary.rounds) qb = i;
                if (lb == UV_NONE || s->summary.rounds > g->solars[lb].summary.rounds) lb = i;
            }
        }
        if (lr != UV_NONE && g->n_fixed < g->n_loops) {        /* rings that are all fixed points: said above */
            insights_add(out, INS_NOTABLE, INSK_CHAIN, UV_NONE, "Longest ring: %s (%s), %s.", g->solars[lr].label,
                         g->solars[lr].form, outcome_text(&g->solars[lr].summary, o, sizeof o));
            if (sr != lr)
                insights_add(out, INS_INFO, INSK_CHAIN, UV_NONE, "Shortest ring: %s, %s.", g->solars[sr].label,
                             outcome_text(&g->solars[sr].summary, o, sizeof o));
        }
        if (qb != UV_NONE) {
            insights_add(out, INS_NOTABLE, INSK_CHAIN, UV_NONE, "Quickest block: %s (%s), %s.", g->solars[qb].label,
                         g->solars[qb].form, outcome_text(&g->solars[qb].summary, o, sizeof o));
            if (lb != qb)
                insights_add(out, INS_INFO, INSK_CHAIN, UV_NONE, "Latest block: %s, %s.", g->solars[lb].label,
                             outcome_text(&g->solars[lb].summary, o, sizeof o));
        }
        if (g->n_capped) {
            char capt[32], ncap[32];
            uv_fmt_u64(uv_planet_cap(&U->set, g->p, g->k), capt, sizeof capt);
            uv_fmt_u64(g->n_capped, ncap, sizeof ncap);
            insights_add(out, INS_INFO, INSK_CHAIN, UV_NONE,
                         "%s solar system%s did not terminate within the limit of %s planets (capped, shown violet); "
                         "their chains are rings or blocks beyond the limit.", ncap, g->n_capped == 1 ? "" : "s", capt);
        }
        /* equal ring lengths (observed): groups of solar systems whose rings close after the same number of rounds */
        if (U->jobs) {
            ugal_priv *P = &U->jobs->gp[gi];
            uint32_t t, q;
            equal_rings_update(g, P);
            for (q = 0; q < P->n_eq; q++) {
                char names[200] = "";
                size_t used = 0;
                const uint32_t shown = P->eq_cnt[q] < 4u ? P->eq_cnt[q] : 4u;
                if (P->eq_len[q] == 1u) continue;              /* fixed points (SPEC 3.2), counted above */
                for (t = 0; t < shown; t++) {
                    const uint32_t s = P->eq_si[q][t];
                    const int wr = snprintf(names + used, sizeof names - used, "%s%s", t ? (t + 1u == shown ? " and " : ", ") : "",
                                            s < g->n_solar ? g->solars[s].label : "?");
                    if (wr > 0 && (size_t)wr < sizeof names - used) used += (size_t)wr;
                }
                uv_fmt_u64(P->eq_len[q], a, sizeof a);
                insights_add(out, INS_INFO, INSK_CHAIN, UV_NONE, "Equal ring lengths (observed): %s%s %s close after %s rounds.",
                             names, P->eq_cnt[q] > 4u ? " and others" : "", P->eq_cnt[q] == 2u ? "both" : "all", a);
            }
        }
    }

    /* the start (from the galaxy job) */
    if (U->jobs && U->jobs->gp[gi].sinfo_valid) {
        const start_info *si = &U->jobs->gp[gi].sinfo;
        if (si->singular)
            insights_add(out, INS_NOTABLE, INSK_SUBFIELD, UV_NONE,
                         "Your start is singular in every solar system of %s (proven, SPEC 2.3): every chain is blocked after 0 rounds.",
                         g->name);
        else if (g->k > 1 && si->subfield_degree && si->subfield_degree < g->k && !(g->identical && si->subfield_degree == 1))
            insights_add(out, INS_NOTABLE, INSK_SUBFIELD, UV_NONE,
                         "Your start lies in the subfield GF(%u^%u) of %s: every chain stays inside it (proven, SPEC 1.8).",
                         g->p, si->subfield_degree, g->name);
        if (si->repaired)
            insights_add(out, INS_INFO, INSK_SUBFIELD, UV_NONE, "The Spread start was repaired to be regular (SPEC 2.3): %s", si->note);
    }

    /* opened solar systems: their most striking fact */
    for (i = 0; i < g->n_solar; i++) {
        const solar *s = &g->solars[i];
        size_t t;
        if (s->state != SS_READY || !s->ins.n) continue;
        for (t = 0; t < s->ins.n; t++)
            if (s->ins.v[t].level == INS_STRIKING) {
                insights_add(out, INS_NOTABLE, s->ins.v[t].kind, UV_NONE, "%s (opened): %s", s->label, s->ins.v[t].text);
                break;
            }
    }
    numerology_insight(U, out);
}

/* ================================================================================================
 * search
 * ============================================================================================== */

static void norm_query(const char *q, char *out, size_t cap, bool keep_spaces)
{
    size_t o = 0;
    for (; *q && o + 1 < cap; q++) {
        const unsigned char c = (unsigned char)*q;
        if (!keep_spaces && (c == ' ' || c == '\t')) continue;
        out[o++] = (char)tolower(c);
    }
    out[o] = '\0';
    /* trim */
    while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '\t' || out[o - 1] == '\r' || out[o - 1] == '\n')) out[--o] = '\0';
}

static bool parse_u64_dec(const char *s, uint64_t *v)
{
    uint64_t x = 0;
    if (!*s) return false;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return false;
        if (x > (UINT64_MAX - 9u) / 10u) return false;
        x = x * 10u + (uint64_t)(*s - '0');
    }
    *v = x;
    return true;
}

static bool parse_u64_hex(const char *s, uint64_t *v)
{
    uint64_t x = 0;
    int n = 0;
    if (!*s) return false;
    for (; *s; s++, n++) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else return false;
        if (n >= 16) return false;
        x = x * 16u + (uint64_t)d;
    }
    *v = x;
    return true;
}

typedef struct {
    search_result *out;
    size_t n, max;
    const universe *U;
    uint32_t *hidden;           /* universe_search_ex: results in hidden galaxies are dropped and counted here */
    /* the hidden results counted so far (kind, galaxy, solar system, planet), so one found twice (an exact code and the
       same code as a prefix) is counted once; beyond SRES_HIDDEN_KEYS they are counted without that check */
#define SRES_HIDDEN_KEYS 64
    struct { search_kind kind; uint32_t gi, si, planet; } hk[SRES_HIDDEN_KEYS];
    uint32_t nhk;
} sres;

static bool add_res(sres *R, search_kind kind, uint32_t gi, uint32_t si, uint32_t planet, const char *fmt, ...)
{
    va_list ap;
    search_result *r;
    size_t i;
    if (R->n >= R->max) return false;
    if (R->hidden && R->U && gi < R->U->ng && R->U->g[gi].hidden) {
        /* the galaxy cannot hold the row (SPEC 2.5): counted once, never listed */
        uint32_t h;
        if (kind != SR_WORD)
            for (h = 0; h < R->nhk; h++)
                if (R->hk[h].kind == kind && R->hk[h].gi == gi && R->hk[h].si == si && R->hk[h].planet == planet) return true;
        if (R->nhk < SRES_HIDDEN_KEYS) {
            R->hk[R->nhk].kind = kind;
            R->hk[R->nhk].gi = gi;
            R->hk[R->nhk].si = si;
            R->hk[R->nhk].planet = planet;
            R->nhk++;
        }
        (*R->hidden)++;
        return true;
    }
    for (i = 0; i < R->n; i++)
        if (R->out[i].kind == kind && R->out[i].gi == gi && R->out[i].si == si && R->out[i].planet == planet &&
            kind != SR_WORD)
            return true;     /* duplicate */
    r = &R->out[R->n++];
    memset(r, 0, sizeof *r);
    r->kind = kind;
    r->gi = gi;
    r->si = si;
    r->planet = planet;
    va_start(ap, fmt);
    vsnprintf(r->text, sizeof r->text, fmt, ap);
    va_end(ap);
    r->text[sizeof r->text - 1] = '\0';
    return R->n < R->max;
}

static void galaxy_res(const universe *U, sres *R, uint32_t gi)
{
    const galaxy *g = &U->g[gi];
    char cnt[64], qs[48];
    uv_fmt_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);
    if (g->q) uv_fmt_u64(g->q, qs, sizeof qs);
    else uv_fmt_sci(g->log2q * 0.30102999566398119521, 2, qs, sizeof qs);
    add_res(R, SR_GALAXY, gi, UV_NONE, UV_NONE, "%s: p = %u, k = %u, q = %s, %s solar system%s%s", g->name, g->p, g->k, qs,
            cnt, (g->irr_exact_valid && g->irr_exact == 1) ? "" : "s", g->custom ? " (added)" : "");
}

static void solar_res(const universe *U, sres *R, uint32_t gi, uint32_t si)
{
    const galaxy *g = &U->g[gi];
    const solar *s = &g->solars[si];
    char o[96] = "";
    if (s->state == SS_READY && s->chain.count) {
        mgfe_batch_result r;
        memset(&r, 0, sizeof r);
        r.status = (uint32_t)s->chain.status;
        r.rounds = s->chain.rounds;
        r.loop_len = s->chain.loop_len;
        outcome_text(&r, o, sizeof o);
    } else if (s->summary_valid) outcome_text(&s->summary, o, sizeof o);
    add_res(R, SR_SOLAR, gi, si, UV_NONE, "%s in %s: %s%s%s%s", s->label, g->name, s->form, o[0] ? " (" : "", o, o[0] ? ")" : "");
}

static void strip_spaces_lower(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    for (; *s && o + 1 < cap; s++)
        if (*s != ' ' && *s != '\t') out[o++] = (char)tolower((unsigned char)*s);
    out[o] = '\0';
}

static bool looks_like_poly(const char *q)
{
    bool x = false;
    for (; *q; q++) {
        if (*q == 'x') x = true;
        else if (!((*q >= '0' && *q <= '9') || *q == '^' || *q == '+' || *q == '*')) return false;
    }
    return x;
}

/* planets with det = v (canonical integer) in an opened solar system; the value is written in the number format
 * (HEX: two hex digits for the bytes of GF(2^k <= 256), 0x... for a query read as hex; otherwise decimal) */
static void det_search(const universe *U, sres *R, uint32_t gi, uint32_t si, uint64_t v, bool as_hex)
{
    const solar *s = &U->g[gi].solars[si];
    const xstream *D = &s->xs[XS_DET];
    const gf_field *F = &s->F;
    const bool hexfmt = U->set.numfmt == GFX_NUMFMT_HEX;
    gf_limb tmp[GF_MAX_K];
    uint32_t i;
    if (s->state != SS_READY || !s->chain.count || !s->field_ready) return;
    for (i = 0; i < s->chain.count && R->n < R->max; i++) {
        const gf_limb *d;
        uint64_t x = 0;
        if (D->values && i >= D->first_planet && i - D->first_planet < D->planets)
            d = D->values + (size_t)(i - D->first_planet) * F->w;
        else {
            extrap_det_of_row(F, s->chain.n, chain_row(&s->chain, i), tmp);
            d = tmp;
        }
        if (!gf_to_u64(F, d, &x) || x != v) continue;
        if (hexfmt && F->p == 2 && F->q && F->q <= 256)         /* bytes: two hex digits, as the panels and mgfe_cli */
            add_res(R, SR_PLANET, gi, si, i, "planet %d of %s in %s: det = %02llX", (int)((int64_t)i - (int64_t)s->chain.start_index),
                    s->label, U->g[gi].name, (unsigned long long)v);
        else if (as_hex || (hexfmt && F->p == 2))
            add_res(R, SR_PLANET, gi, si, i, "planet %d of %s in %s: det = 0x%llX", (int)((int64_t)i - (int64_t)s->chain.start_index),
                    s->label, U->g[gi].name, (unsigned long long)v);
        else
            add_res(R, SR_PLANET, gi, si, i, "planet %d of %s in %s: det = %llu", (int)((int64_t)i - (int64_t)s->chain.start_index),
                    s->label, U->g[gi].name, (unsigned long long)v);
    }
}

static const char *stream_short(int k) { return k == XS_ROW ? "ROW" : (k == XS_DET ? "DET" : "MICRO"); }

static void langs_text(uint8_t m, char *buf, size_t n)
{
    snprintf(buf, n, "%s%s%s", (m & (1u << LANG_EN)) ? "EN" : "", (m & (1u << LANG_DE)) ? ((m & 1u) ? "/DE" : "DE") : "",
             (m & (1u << LANG_USER)) ? ((m & 3u) ? "/user" : "user") : "");
}

size_t universe_search(const universe *U, const char *query, search_result *out, size_t max)
{
    return universe_search_ex(U, query, out, max, NULL);
}

size_t universe_search_ex(const universe *U, const char *query, search_result *out, size_t max, uint32_t *hidden)
{
    char q[256], qs[256];
    sres R;
    uint32_t gi, si;
    if (hidden) *hidden = 0;
    if (!U || !U->g || !query || !out || max == 0) return 0;
    R.out = out;
    R.n = 0;
    R.max = max;
    R.U = U;
    R.hidden = hidden;
    R.nhk = 0;
    norm_query(query, q, sizeof q, true);
    while (q[0] == ' ') memmove(q, q + 1, strlen(q));
    strip_spaces_lower(q, qs, sizeof qs);
    if (!qs[0]) return 0;

    /* "planet N" / "round N" */
    if (!strncmp(qs, "planet", 6) || !strncmp(qs, "round", 5)) {
        const char *num = qs + (qs[0] == 'p' ? 6 : 5);
        bool neg = false;
        uint64_t v;
        if (*num == '-') {
            neg = true;
            num++;
        }
        if (parse_u64_dec(num, &v) && v < UINT32_MAX) {
            for (gi = 0; gi < U->ng && R.n < R.max; gi++) {
                const galaxy *g = &U->g[gi];
                if (!g->solars) continue;
                for (si = 0; si < g->n_solar && R.n < R.max; si++) {
                    const solar *s = &g->solars[si];
                    int64_t idx;
                    char dt[96] = "";
                    if (s->state != SS_READY || !s->chain.count) continue;
                    idx = (int64_t)s->chain.start_index + (neg ? -(int64_t)v : (int64_t)v);
                    if (idx < 0 || idx >= (int64_t)s->chain.count) continue;
                    {
                        gf_limb d[GF_MAX_K];
                        char e[64];
                        extrap_det_of_row(&s->F, s->chain.n, chain_row(&s->chain, (uint32_t)idx), d);
                        uv_elem_text(&s->F, d, U->set.numfmt, e, sizeof e);
                        snprintf(dt, sizeof dt, ", det %s", e);
                    }
                    add_res(&R, SR_PLANET, gi, si, (uint32_t)idx, "planet %s%llu of %s in %s%s", neg ? "-" : "",
                            (unsigned long long)v, s->label, g->name, dt);
                }
            }
            return R.n;
        }
    }

    /* "det V" */
    if (!strncmp(qs, "det", 3) && qs[3]) {
        const char *num = qs + 3;
        uint64_t vd = 0, vh = 0;
        bool hex_only = false, okd, okh;
        if (*num == '=') num++;
        if (num[0] == '0' && num[1] == 'x') {
            num += 2;
            hex_only = true;
        }
        okd = !hex_only && parse_u64_dec(num, &vd);
        okh = parse_u64_hex(num, &vh);
        for (gi = 0; gi < U->ng && R.n < R.max; gi++) {
            const galaxy *g = &U->g[gi];
            if (!g->solars) continue;
            for (si = 0; si < g->n_solar && R.n < R.max; si++) {
                if (g->solars[si].state != SS_READY) continue;
                if (hex_only) {
                    if (okh) det_search(U, &R, gi, si, vh, true);
                } else if (g->p == 2 && U->set.numfmt == GFX_NUMFMT_HEX) {
                    /* p = 2 fields shown in hex: a bare number is tried both ways */
                    if (okh) det_search(U, &R, gi, si, vh, true);
                    if (okd && (!okh || vd != vh)) det_search(U, &R, gi, si, vd, false);
                } else if (okd) {
                    det_search(U, &R, gi, si, vd, false);          /* decimal (the default number format) */
                } else if (okh) {
                    det_search(U, &R, gi, si, vh, true);           /* hex letters cannot be decimal */
                }
            }
        }
        return R.n;
    }

    /* galaxies: "gf(2^8)", "2^8", "gf(256)", "256", "3301" */
    {
        char inner[128];
        const char *t = qs;
        size_t L;
        if (!strncmp(t, "gf", 2)) t += 2;
        snprintf(inner, sizeof inner, "%s", t);
        L = strlen(inner);
        if (L >= 2 && inner[0] == '(' && inner[L - 1] == ')') {
            memmove(inner, inner + 1, L - 2);
            inner[L - 2] = '\0';
        }
        {
            char *caret = strchr(inner, '^');
            uint64_t a = 0, b = 0;
            if (caret) {
                *caret = '\0';
                if (parse_u64_dec(inner, &a) && parse_u64_dec(caret + 1, &b)) {
                    for (gi = 0; gi < U->ng; gi++)
                        if (U->g[gi].p == a && U->g[gi].k == b) galaxy_res(U, &R, gi);
                }
            } else if (parse_u64_dec(inner, &a)) {
                for (gi = 0; gi < U->ng && R.n < R.max; gi++)
                    if (U->g[gi].q == a) galaxy_res(U, &R, gi);
                for (gi = 0; gi < U->ng && R.n < R.max; gi++)
                    if (U->g[gi].p == a && U->g[gi].q != a) galaxy_res(U, &R, gi);
            }
        }
    }

    /* IRR labels ("283", "0x11B", "f#1A2B3C4D") and forms ("x^3+2x+1") in listed galaxies. A code matches in decimal and
     * in 0x hex whatever the number format of the labels (poly_code_u64), so "283" and "0x11B" both find AES. */
    {
        const bool poly = looks_like_poly(qs);
        bool exact = false;                    /* an exact label / code / form hit, also one dropped as hidden */
        uint64_t qcode = 0;
        bool code_q = false;
        if (qs[0] == '0' && qs[1] == 'x') code_q = parse_u64_hex(qs + 2, &qcode);
        else code_q = parse_u64_dec(qs, &qcode);
        for (gi = 0; gi < U->ng && R.n < R.max; gi++) {
            const galaxy *g = &U->g[gi];
            if (!g->solars) continue;
            for (si = 0; si < g->n_solar && R.n < R.max; si++) {
                const solar *s = &g->solars[si];
                char lab[64], form[200];
                bool hit;
                if (g->k == 1) continue;   /* "x" */
                strip_spaces_lower(s->label, lab, sizeof lab);
                hit = !strcmp(lab, qs);
                if (!hit && code_q) {
                    uint64_t code = 0;
                    hit = poly_code_u64(g->p, g->k, s->irr, &code) && code == qcode;
                }
                if (!hit && poly) {
                    strip_spaces_lower(s->form, form, sizeof form);
                    hit = !strcmp(form, qs);
                }
                if (hit) {
                    exact = true;
                    solar_res(U, &R, gi, si);
                }
            }
        }
        /* nothing exact while typing a code ("0x11", "f#DE8"): the codes (p = 2, written in hex) or hash labels that
           start with it. An exact hit in a hidden galaxy counts as exact: "0x11B" with GF(2^8) hidden is not a prefix
           of 0x11B3 being typed */
        if (!exact && strlen(qs) >= 3 && ((qs[0] == '0' && qs[1] == 'x') || (qs[0] == 'f' && qs[1] == '#'))) {
            const size_t L = strlen(qs);
            for (gi = 0; gi < U->ng && R.n < R.max; gi++) {
                const galaxy *g = &U->g[gi];
                if (!g->solars || g->k == 1) continue;
                for (si = 0; si < g->n_solar && R.n < R.max; si++) {
                    char lab[64];
                    if (qs[0] == '0') {
                        uint64_t code = 0;
                        if (g->p != 2 || !poly_code_u64(g->p, g->k, g->solars[si].irr, &code)) continue;
                        snprintf(lab, sizeof lab, "0x%llx", (unsigned long long)code);
                    } else {
                        strip_spaces_lower(g->solars[si].label, lab, sizeof lab);
                    }
                    if (!strncmp(lab, qs, L)) solar_res(U, &R, gi, si);
                }
            }
        }
        /* the galaxy of an IRR that is not listed: hex codes over GF(2), forms over every characteristic */
        if (qs[0] == '0' && qs[1] == 'x') {
            uint64_t v;
            if (parse_u64_hex(qs + 2, &v) && v >= 2) {
                uint32_t k = 0, f[65], i;
                while (k < 63 && (v >> (k + 1)) != 0) k++;
                for (i = 0; i <= k; i++) f[i] = (uint32_t)((v >> i) & 1u);
                if (k >= 1 && poly_is_irreducible(2, k, f)) {
                    for (gi = 0; gi < U->ng; gi++)
                        if (U->g[gi].p == 2 && U->g[gi].k == k && !U->g[gi].solars)
                            add_res(&R, SR_GALAXY, gi, UV_NONE, UV_NONE, "%s is a solar system of %s (open the galaxy to see it)",
                                    query, U->g[gi].name);
                }
            }
        } else if (poly) {
            for (gi = 0; gi < U->ng && R.n < R.max; gi++) {
                const galaxy *g = &U->g[gi];
                uint32_t f[GF_MAX_K + 1], k = 0, i;
                bool ok = true;
                if (g->solars || g->k < 2) continue;
                memset(f, 0, sizeof f);
                if (poly_parse(g->p, q, f, &k) != GFX_OK || k != g->k) continue;
                for (i = 0; i <= k; i++)
                    if (f[i] >= g->p) ok = false;
                if (!ok || f[k] != 1u) continue;
                /* the coefficients as written must already be digits mod p (no silent reduction) */
                {
                    char back[256], bn[256];
                    poly_format(g->p, k, f, back, sizeof back);
                    strip_spaces_lower(back, bn, sizeof bn);
                    if (strcmp(bn, qs) != 0) continue;
                }
                if (poly_is_irreducible(g->p, k, f))
                    add_res(&R, SR_GALAXY, gi, UV_NONE, UV_NONE, "%s is a solar system of %s (open the galaxy to see it)",
                            query, g->name);
            }
        }
    }

    /* dictionary words found in opened solar systems */
    if (U->D) {
        char W[128];
        size_t L = 0;
        bool letters = true;
        const char *c;
        for (c = qs; *c && L + 1 < sizeof W; c++) {
            if (*c < 'a' || *c > 'z') {
                letters = false;
                break;
            }
            W[L++] = (char)toupper((unsigned char)*c);
        }
        W[L] = '\0';
        if (letters && L >= 2) {
            for (gi = 0; gi < U->ng && R.n < R.max; gi++) {
                const galaxy *g = &U->g[gi];
                if (!g->solars) continue;
                for (si = 0; si < g->n_solar && R.n < R.max; si++) {
                    const solar *s = &g->solars[si];
                    int k;
                    if (s->state != SS_READY) continue;
                    for (k = 0; k < XS_COUNT && R.n < R.max; k++) {
                        size_t h;
                        for (h = 0; h < s->hits[k].n && R.n < R.max; h++) {
                            const dict_hit *x = &s->hits[k].v[h];
                            const char *wd = dict_word(U->D, x->id);
                            uint32_t pl = 0, sl = 0;
                            char lg[16];
                            if (!wd || strcmp(wd, W) != 0) continue;
                            xstream_locate(&s->xs[k], x->pos, &pl, &sl);
                            langs_text(x->langs, lg, sizeof lg);
                            add_res(&R, SR_WORD, gi, si, pl, "%s (%s, %u letters) in the %s stream of %s (%s), planet %d slot %u%s",
                                    W, lg, (unsigned)x->len, stream_short(k), s->label, g->name,
                                    (int)((int64_t)pl - (int64_t)s->chain.start_index), sl, x->wraps ? " (wraps)" : "");
                        }
                    }
                }
            }
        }
    }
    return R.n;
}

/* ================================================================================================
 * exports
 * ============================================================================================== */

static void flags_names(uint32_t f, char *buf, size_t n, char sep)
{
    /* the chain's own flags only: the renderer's VIS_* bits repeat them (ring = zero-inv, moon = start / sym-copy /
     * root) or are internal (detail), and "ring" read like the ring outcome of a loop */
    static const struct { uint32_t bit; const char *name; } T[] = {
        { PL_START, "start" }, { PL_ZERO_INV, "zero-inv" }, { PL_DEAD, "dead" }, { PL_SYMCOPY, "sym-copy" },
        { PL_ROOT, "root" }, { PL_BACKWARD, "backward" } };
    size_t used = 0, i;
    buf[0] = '\0';
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        if (!(f & T[i].bit)) continue;
        if (used && used + 1 < n) buf[used++] = sep;
        {
            const int w = snprintf(buf + used, n - used, "%s", T[i].name);
            if (w > 0 && (size_t)w < n - used) used += (size_t)w;
        }
        buf[used < n ? used : n - 1] = '\0';
    }
}

/* letters of one planet in a stream ("" if the stream does not cover it) */
static void planet_letters(const xstream *X, uint32_t planet, char *buf, size_t cap)
{
    uint64_t v0, a, b;
    buf[0] = '\0';
    if (!X->text || !X->per_planet || planet < X->first_planet || planet - X->first_planet >= X->planets) return;
    v0 = (uint64_t)(planet - X->first_planet) * X->per_planet;
    if (!X->text_src) {
        a = v0;
        b = v0 + X->per_planet;
    } else {
        uint64_t lo = 0, hi = X->text_len;
        while (lo < hi) {
            const uint64_t mid = lo + (hi - lo) / 2u;
            if (X->text_src[mid] < v0) lo = mid + 1u;
            else hi = mid;
        }
        a = lo;
        hi = X->text_len;
        while (lo < hi) {
            const uint64_t mid = lo + (hi - lo) / 2u;
            if (X->text_src[mid] < v0 + X->per_planet) lo = mid + 1u;
            else hi = mid;
        }
        b = lo;
    }
    if (b > X->text_len) b = X->text_len;
    if (a >= b) return;
    if (b - a >= cap) b = a + cap - 1u;
    memcpy(buf, X->text + a, (size_t)(b - a));
    buf[b - a] = '\0';
}

/* elements in the export's style: 0 decimal canonical integers, 1 hex (two hex digits for the bytes of GF(2^k <= 256),
 * as the panels and mgfe_cli). Exports never use polynomials: a row is written as space-separated entries. */
static void write_row(FILE *f, const gf_field *F, const gf_limb *row, uint32_t n, int style, char *tmp, size_t tcap)
{
    uint32_t j;
    for (j = 0; j < n; j++) {
        uv_elem_text(F, row + (size_t)j * F->w, style == 1 ? GFX_NUMFMT_HEX : GFX_NUMFMT_DEC, tmp, tcap);
        fprintf(f, "%s%s", j ? " " : "", tmp);
    }
}

static void write_wrapped(FILE *f, const char *text, uint64_t len, uint32_t width)
{
    uint64_t i;
    for (i = 0; i < len; i += width) {
        const uint64_t e = i + width < len ? i + width : len;
        fprintf(f, "  %.*s\n", (int)(e - i), text + i);
    }
}

static const char *status_long(const chain_t *C, char *buf, size_t n)
{
    char a[32];
    switch (C->status) {
    case CH_LOOP:
        uv_fmt_u64(C->loop_len, a, sizeof a);
        snprintf(buf, n, "LOOP (a ring) of %s %s: P_%u = P_0", a, pl(C->loop_len, "planet", "planets"), C->loop_len);
        break;
    case CH_BLOCKED:
        uv_fmt_u64(C->rounds, a, sizeof a);
        if (C->rounds == 0) snprintf(buf, n, "BLOCKED after 0 rounds: the start itself is singular");
        else snprintf(buf, n, "BLOCKED after %s %s: planet %u is singular (the dead planet)", a, pl(C->rounds, "round", "rounds"),
                      C->rounds);
        break;
    case CH_BLOCKED_ZERO:
        uv_fmt_u64(C->rounds, a, sizeof a);
        snprintf(buf, n, "BLOCKED_ZERO after %s %s (strict rule)", a, pl(C->rounds, "round", "rounds"));
        break;
    case CH_CAPPED: uv_fmt_u64(C->count - C->start_index, a, sizeof a); snprintf(buf, n, "CAPPED: unterminated within the limit of %s planets", a); break;
    case CH_CANCELLED: uv_fmt_u64(C->count, a, sizeof a); snprintf(buf, n, "CANCELLED after %s planets (partial)", a); break;
    default: snprintf(buf, n, "%s", chain_status_name(C->status)); break;
    }
    return buf;
}

static const char *ilevel(insight_level l) { return l == INS_STRIKING ? "STRIKING" : (l == INS_NOTABLE ? "notable " : "info    "); }

/* every letter of a word hit traced to its source (APP.md 1.8, SPEC 4.4): ROW letters to the matrix entry (0, slot),
 * DET letters to the planet's determinant, MICRO letters to the 2x2 minor rows (r1,r2) x cols (c1,c2); the letters of
 * one rune (runes29) share their value: "[S<-P55 entry (0,2), E<-P55 entry (0,3), ...]" */
static void write_hit_trace(FILE *f, const xstream *X, const chain_t *C, const dict_hit *x)
{
    uint64_t j = 0;
    const char *sep = "";
    if (!X->text || !X->text_len || !x->len) return;
    fprintf(f, "  [");
    while (j < x->len) {
        const uint64_t t = (x->pos + j) % X->text_len;
        const uint64_t v = X->text_src ? X->text_src[t] : t;
        uint64_t e = j + 1u;
        uint32_t pl = 0, sl = 0, r1, r2, c1, c2;
        char lt[8];
        int nl = 0;
        /* the letters of this value (one, or the 2-3 letters of a rune) */
        while (e < x->len && X->text_src && X->text_src[(x->pos + e) % X->text_len] == v) e++;
        for (uint64_t q = j; q < e && nl < 7; q++) lt[nl++] = X->text[(x->pos + q) % X->text_len];
        lt[nl] = '\0';
        xstream_locate(X, t, &pl, &sl);
        switch (X->kind) {
        case XS_ROW:
            fprintf(f, "%s%s<-P%d entry (0,%u)", sep, lt, (int)((int64_t)pl - (int64_t)C->start_index), sl);
            break;
        case XS_DET:
            fprintf(f, "%s%s<-P%d det", sep, lt, (int)((int64_t)pl - (int64_t)C->start_index));
            break;
        default:
            mat_minor2_index(C->n, sl, &r1, &r2, &c1, &c2);
            fprintf(f, "%s%s<-P%d minor rows (%u,%u) x cols (%u,%u)", sep, lt, (int)((int64_t)pl - (int64_t)C->start_index), r1, r2,
                    c1, c2);
            break;
        }
        sep = ", ";
        j = e;
    }
    fprintf(f, "]");
}

int universe_export_solar(const universe *U, uint32_t gi, uint32_t si, const char *path)
{
    const galaxy *g;
    const solar *s;
    const gf_field *F;
    const chain_t *C;
    FILE *f;
    char tmp[4096], a[64], b[64];
    int k, style;
    uint32_t i;
    gf_limb *det = NULL;
    if (!U || !U->g || gi >= U->ng || !path) return GFX_ERR_ARG;
    g = &U->g[gi];
    if (!g->solars || si >= g->n_solar) return GFX_ERR_ARG;
    s = &g->solars[si];
    if (s->state != SS_READY || !s->chain.count || !s->field_ready) return GFX_ERR_ARG;
    F = &s->F;
    C = &s->chain;
    /* the number format: decimal or hex only - a POLY row ("x^2 + 2x + 1") has spaces, and the planet table writes a
       row as space-separated entries, so POLY falls back to decimal (with the note below) */
    style = U->set.numfmt == GFX_NUMFMT_HEX ? 1 : 0;
    f = fopen(path, "wb");
    if (!f) return GFX_ERR_IO;
    det = (gf_limb *)malloc(sizeof(gf_limb) * F->w);
    if (!det) {
        fclose(f);
        return GFX_ERR_NOMEM;
    }

    fprintf(f, "MULTI-GALOIS FIELD EXPLORER - solar system report (MGFE %s)\n", MGFE_VERSION_STR);
    fprintf(f, "Word hits are experimental search results; a long stream contains many short words by chance (SPEC 7.4).\n");
    fprintf(f, "numbers: %s\n\n", style ? "hex"
                                        : U->set.numfmt == GFX_NUMFMT_POLY ? "decimal (polynomials are not used in exports: a row "
                                                                             "must split into entries)"
                                                                           : "decimal");
    fprintf(f, "Input         \"%s\" (encoding %s, %u symbols%s%s)\n", U->input ? U->input : "", enc_name(U->sym.kind), U->sym.m,
            U->sym.note[0] ? "; " : "", U->sym.note);
    if (U->row.capped)
        fprintf(f, "Row           the first %u of %u symbols are used (matrix size %ux%u); the rest is ignored\n", U->row.m,
                U->row.m_in, U->row.n, U->row.n);
    if (g->q) uv_fmt_u64(g->q, a, sizeof a);
    else snprintf(a, sizeof a, "10^%.2f", g->log2q * 0.30102999566398119521);
    gfx_format_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, b, sizeof b);
    fprintf(f, "Galaxy        %s: p = %u, k = %u, q = %s; %s solar systems%s\n", g->name, g->p, g->k, a, b,
            g->sampled ? " (a deterministic sample is shown)" : "");
    fprintf(f, "Solar system  %s: %s (weight %u, primitive %s)\n", s->label, s->form, s->weight,
            s->primitive_known ? (s->primitive ? "yes" : "no") : "unknown");
    {
        uint32_t c;
        fprintf(f, "IRR coeffs    ");
        for (c = 0; c <= g->k; c++) fprintf(f, "%s%u", c ? "," : "", s->irr[c]);
        fprintf(f, " (constant first)\n");
    }
    uv_fmt_u64(uv_planet_cap(&U->set, g->p, g->k), a, sizeof a);
    fprintf(f, "Settings      %ux%u circulants (%s), map %s -> %s, rule %s, letters %s, planet limit %s, min word %u, shuffles %u\n",
            C->n, C->n, U->set.nmode == SIZE_FIXED ? "fixed n" : "n = string length", map_name(U->set.map),
            map_name(s->sinfo.used), chain_rule_name(C->rule), letter_mode_name(U->set.letters), a, U->set.min_word_len,
            U->set.shuffles);
    fprintf(f, "Start         ");
    write_row(f, F, chain_row(C, C->start_index), C->n, style, tmp, sizeof tmp);
    fprintf(f, "\n              subfield degree %u of %u%s%s%s%s\n", s->sinfo.subfield_degree, g->k,
            s->sinfo.singular ? "; singular in every solar system (SPEC 2.3)" : "", s->sinfo.repaired ? "; repaired (SPEC 2.3)" : "",
            s->sinfo.note[0] ? "; " : "", s->sinfo.note);
    {
        /* zero-inversion events: the chain from P_0 on (as the galaxy list and mgfe_cli count them), plus those before
           P_0 when a backward walk added planets (SPEC 3.4) */
        uint32_t before = 0, after = 0, j, first = UINT32_MAX;
        if (C->flags && C->start_index)
            for (j = 1; j < C->count; j++)
                if (C->flags[j] & PL_ZERO_INV) {
                    if (j > C->start_index) after++;
                    else before++;
                    if (first == UINT32_MAX) first = j;
                }
        if (C->start_index) {
            char w[32], fp[64] = "", wb[32];
            uv_fmt_u64(after, a, sizeof a);
            uv_fmt_u64(before, b, sizeof b);
            uv_fmt_u64((uint64_t)after + before, w, sizeof w);
            uv_fmt_u64(C->start_index, wb, sizeof wb);
            /* the words of the Overview tab and of mgfe_cli chain --back, with the first event's planet (leftovers
               review: it was missing here); a walk stopped by its limit covers the planets walked, not the whole chain */
            if (first != UINT32_MAX)
                snprintf(fp, sizeof fp, ", the first at planet %lld", (long long)first - (long long)C->start_index);
            if (C->back_root_found)
                fprintf(f, "Chain         %s; %s zero-inversion %s after P_0 (as the galaxy list counts), %s before P_0 (root "
                        "walk), %s in the whole chain from the root%s; %.3f s\n", status_long(C, tmp, sizeof tmp), a,
                        pl(after, "event", "events"), b, w, fp, C->seconds);
            else
                fprintf(f, "Chain         %s; %s zero-inversion %s after P_0 (as the galaxy list counts), %s in the %s planets "
                        "walked back (root not reached), %s from planet -%s on%s; %.3f s\n", status_long(C, tmp, sizeof tmp), a,
                        pl(after, "event", "events"), b, wb, w, wb, fp, C->seconds);
        } else {
            uv_fmt_u64(C->zero_events, a, sizeof a);
            fprintf(f, "Chain         %s; %s zero-inversion %s; %.3f s\n", status_long(C, tmp, sizeof tmp), a,
                    pl(C->zero_events, "event", "events"), C->seconds);
        }
    }
    if (C->sym.found) {
        uv_elem_text(F, C->sym.lambda, style == 1 ? GFX_NUMFMT_HEX : GFX_NUMFMT_DEC, a, sizeof a);
        fprintf(f, "Sym. copy     round %u: P_%u = %s * rot^%u(mult_%u(Frob^%u(P_0))) (SPEC 3.5)\n", C->sym.round, C->sym.round, a,
                C->sym.rot, C->sym.mult, C->sym.frob);
    } else {
        fprintf(f, "Sym. copy     none%s\n", C->status == CH_LOOP ? " before the ring closes" : "");
    }
    if (C->back_rounds || C->back_root_found) {
        uv_fmt_u64(C->back_rounds, b, sizeof b);
        fprintf(f, "Backward      %s %s before P_0; %s\n", b, pl(C->back_rounds, "planet", "planets"),
                C->back_root_found ? "the root (first planet) was reached (SPEC 3.3)" : "the walk stopped at its limit");
    }

    fprintf(f, "\nINSIGHTS\n");
    for (i = 0; i < (uint32_t)s->ins.n; i++) {
        fprintf(f, "  %s %s", ilevel(s->ins.v[i].level), s->ins.v[i].text);
        if (s->ins.v[i].planet != UV_NONE)
            fprintf(f, "  [planet %d]", (int)((int64_t)s->ins.v[i].planet - (int64_t)C->start_index));
        fprintf(f, "\n");
    }

    fprintf(f, "\nSTREAMS (letters, %s)\n", letter_mode_name(U->set.letters));
    for (k = 0; k < XS_COUNT; k++) {
        const xstream *X = &s->xs[k];
        if (!X->text) {
            fprintf(f, "%s - %s: not built\n", stream_short(k), xs_name((xs_kind)k));
            continue;
        }
        uv_fmt_u64(X->text_len, a, sizeof a);
        fprintf(f, "%s - %s: %s letters%s, planets %u..%u%s\n", stream_short(k), xs_name((xs_kind)k), a, X->cyclic ? " (cyclic)" : "",
                X->first_planet, X->first_planet + (X->planets ? X->planets - 1u : 0u),
                X->planets < C->count ? " (limited to keep memory bounded)" : "");
        write_wrapped(f, X->text, X->text_len, 100);
    }

    if (U->D && s->stats) {
        fprintf(f, "\nWORD STATISTICS (SPEC 7.4)\n");
        for (k = 0; k < XS_COUNT; k++) {
            const dict_stats *st = &s->stats[k];
            int l;
            if (!s->xs[k].text) continue;
            fprintf(f, "%s: %.0f hits observed, %.2f expected by chance (Poisson P(X >= obs) = %.3g); shuffle %.2f +- %.2f (z = %+.2f, %u shuffles)%s\n",
                    stream_short(k), st->observed_total, st->expected_total, st->poisson_p, st->shuffle_mean, st->shuffle_sd,
                    st->z_shuffle, st->shuffles, st->period_reps > 1 ? " [periodic stream]" : "");
            if (s->xs[k].planets < C->count)
                fprintf(f, "  these numbers cover planets %u..%u of %u only (the stream stops there to keep memory bounded)\n",
                        s->xs[k].first_planet, s->xs[k].first_planet + (s->xs[k].planets ? s->xs[k].planets - 1u : 0u), C->count);
            fprintf(f, "  IoC %.4f (random %.4f), chi2 EN %.1f (Caesar %d: %.1f), DE %.1f (Caesar %d: %.1f)\n", st->ioc,
                    insight_random_ioc(&s->xs[k]), st->chi2_en, st->caesar_en, st->caesar_chi2_en, st->chi2_de, st->caesar_de,
                    st->caesar_chi2_de);
            fprintf(f, "  by length (observed / expected):");
            for (l = 2; l <= DICT_MAXLEN_STATS; l++)
                if (st->observed_by_len[l] || st->expected_by_len[l] >= 0.005)
                    fprintf(f, "  %d: %u / %.2f", l, st->observed_by_len[l], st->expected_by_len[l]);
            fprintf(f, "\n");
        }
        fprintf(f, "\nWORD HITS (stream, word, languages, letters, text position, planet:slot of the first and last letter, then "
                   "every letter traced to its matrix entry, determinant or 2x2 minor)\n");
        for (k = 0; k < XS_COUNT; k++) {
            const xstream *X = &s->xs[k];
            size_t h;
            for (h = 0; h < s->hits[k].n; h++) {
                const dict_hit *x = &s->hits[k].v[h];
                uint32_t p0 = 0, s0 = 0, p1 = 0, s1 = 0;
                char lg[16];
                xstream_locate(X, x->pos, &p0, &s0);
                xstream_locate(X, x->pos + (x->len ? x->len - 1u : 0u), &p1, &s1);
                langs_text(x->langs, lg, sizeof lg);
                fprintf(f, "  %-5s %-16s %-7s %2u  @%-9llu P%d:%u - P%d:%u%s%s", stream_short(k), dict_word(U->D, x->id), lg, (unsigned)x->len,
                        (unsigned long long)x->pos, (int)((int64_t)p0 - (int64_t)C->start_index), s0,
                        (int)((int64_t)p1 - (int64_t)C->start_index), s1, x->wraps ? " (wraps)" : "",
                        insight_word_notable(&s->stats[k], x->len) ? " notable" : "");
                write_hit_trace(f, X, C, x);
                fprintf(f, "\n");
            }
        }
    }

    fprintf(f, "\nPLANETS (index = chain index; round = index - start; row = canonical integers%s; det)\n", style ? " in hex" : "");
    for (i = 0; i < C->count; i++) {
        char fl[128];
        flags_names(s->pv ? s->pv[i].flags : C->flags[i], fl, sizeof fl, ' ');
        fprintf(f, "%7u %7d  %-28s ", i, (int)((int64_t)i - (int64_t)C->start_index), fl);
        write_row(f, F, chain_row(C, i), C->n, style, tmp, sizeof tmp);
        {
            const xstream *D = &s->xs[XS_DET];
            const gf_limb *dv;
            if (D->values && i >= D->first_planet && i - D->first_planet < D->planets) dv = D->values + (size_t)(i - D->first_planet) * F->w;
            else {
                extrap_det_of_row(F, C->n, chain_row(C, i), det);
                dv = det;
            }
            uv_elem_text(F, dv, style == 1 ? GFX_NUMFMT_HEX : GFX_NUMFMT_DEC, tmp, sizeof tmp);
            fprintf(f, "  det %s\n", tmp);
        }
    }
    free(det);
    if (fclose(f) != 0) return GFX_ERR_IO;
    return GFX_OK;
}

int universe_export_planets_csv(const universe *U, uint32_t gi, uint32_t si, const char *path)
{
    const galaxy *g;
    const solar *s;
    const gf_field *F;
    const chain_t *C;
    FILE *f;
    char tmp[4096], fl[160], *lb;
    size_t lcap;
    uint32_t i;
    gf_limb *det;
    if (!U || !U->g || gi >= U->ng || !path) return GFX_ERR_ARG;
    g = &U->g[gi];
    if (!g->solars || si >= g->n_solar) return GFX_ERR_ARG;
    s = &g->solars[si];
    if (s->state != SS_READY || !s->chain.count || !s->field_ready) return GFX_ERR_ARG;
    F = &s->F;
    C = &s->chain;
    lcap = (size_t)mat_minor2_count(C->n) * 3u + 16u;
    lb = (char *)malloc(lcap);
    det = (gf_limb *)malloc(sizeof(gf_limb) * F->w);
    f = (lb && det) ? fopen(path, "wb") : NULL;
    if (!f) {
        free(lb);
        free(det);
        return lb && det ? GFX_ERR_IO : GFX_ERR_NOMEM;
    }
    fprintf(f, "index,round,flags,row,det,row_letters,det_letters,micro_letters\n");
    for (i = 0; i < C->count; i++) {
        const xstream *D = &s->xs[XS_DET];
        const gf_limb *dv;
        uint32_t j;
        flags_names(s->pv ? s->pv[i].flags : C->flags[i], fl, sizeof fl, '|');
        fprintf(f, "%u,%d,%s,\"", i, (int)((int64_t)i - (int64_t)C->start_index), fl);
        for (j = 0; j < C->n; j++) {
            gf_format(F, chain_row(C, i) + (size_t)j * F->w, tmp, sizeof tmp, 0);
            fprintf(f, "%s%s", j ? " " : "", tmp);
        }
        if (D->values && i >= D->first_planet && i - D->first_planet < D->planets) dv = D->values + (size_t)(i - D->first_planet) * F->w;
        else {
            extrap_det_of_row(F, C->n, chain_row(C, i), det);
            dv = det;
        }
        gf_format(F, dv, tmp, sizeof tmp, 0);
        fprintf(f, "\",\"%s\",", tmp);
        planet_letters(&s->xs[XS_ROW], i, lb, lcap);
        fprintf(f, "%s,", lb);
        planet_letters(&s->xs[XS_DET], i, lb, lcap);
        fprintf(f, "%s,", lb);
        planet_letters(&s->xs[XS_MICRO], i, lb, lcap);
        fprintf(f, "%s\n", lb);
    }
    free(lb);
    free(det);
    if (fclose(f) != 0) return GFX_ERR_IO;
    return GFX_OK;
}
