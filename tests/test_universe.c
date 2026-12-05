/* test_universe.c - tests of the universe layer (src/universe): the applied row, hidden galaxies, live row changes,
 * the estimate of a draft row, identical chains, the visible extents, the galaxy-level seed, the number format of
 * exports and orphaned jobs (DESIGN_FINAL U12-U18, U21-U25; SPEC 2.5, 2.6). No GL, no app: the universe is created
 * with its own worker pool and no dictionary, and every test polls universe_poll until the jobs are done.
 *
 *   mgfe_utests [--verbose] [--big]      (--big: also time a live row change at max_q 2^24)
 *
 * Every check prints one line: PASS or FAIL (with the mismatching values). The exit code is the number of FAIL lines.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <inttypes.h>

#include "universe.h"

typedef struct {
    int pass, fail;
    bool verbose;
} tctx;

static bool t_check(tctx *T, bool ok, const char *fmt, ...)
{
    va_list ap;
    printf("%s [universe] ", ok ? "PASS" : "FAIL");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
    if (ok) T->pass++;
    else T->fail++;
    return ok;
}

/* mismatches of one composite check */
typedef struct {
    char s[2048];
    size_t len;
    int bad;
} msgbuf;

static void mb_init(msgbuf *m)
{
    m->s[0] = 0;
    m->len = 0;
    m->bad = 0;
}

static void mb_add(msgbuf *m, const char *fmt, ...)
{
    va_list ap;
    int k;
    m->bad++;
    if (m->len + 16 >= sizeof m->s) return;
    k = snprintf(m->s + m->len, sizeof m->s - m->len, "%s", m->len ? "; " : " -- MISMATCH: ");
    if (k > 0) m->len += (size_t)k;
    va_start(ap, fmt);
    k = vsnprintf(m->s + m->len, sizeof m->s - m->len, fmt, ap);
    va_end(ap);
    if (k > 0) m->len += (size_t)k;
    if (m->len >= sizeof m->s) m->len = sizeof m->s - 1;
}

/* poll until no job runs (max_s seconds); false on a timeout */
static bool wait_idle(universe *U, double max_s)
{
    const double t0 = gfx_now();
    for (;;) {
        universe_poll(U);
        if (!universe_busy(U, NULL, NULL, 0)) return true;
        if (gfx_now() - t0 > max_s) return false;
        gfx_sleep_ms(1);
    }
}

static int gidx(const universe *U, uint32_t p, uint32_t k)
{
    for (uint32_t i = 0; i < U->ng; i++)
        if (U->g[i].p == p && U->g[i].k == k) return (int)i;
    return -1;
}

static void settings(universe_settings *s, uint64_t max_q)
{
    universe_settings_default(s);
    s->max_q = max_q;
    s->device = BATCH_CPU;          /* deterministic, no GPU needed */
}

static uint32_t count_flags(const universe *U, uint64_t max_sym, map_kind mk, bool *agree)
{
    uint32_t n = 0;
    *agree = true;
    for (uint32_t i = 0; i < U->ng; i++) {
        const bool fits = enc_row_fits(max_sym, U->g[i].p, U->g[i].k, U->g[i].q, mk);
        if (fits == U->g[i].hidden) *agree = false;
        if (fits) n++;
    }
    return n;
}

static bool results_equal(const mgfe_batch_result *a, const mgfe_batch_result *b)
{
    return a->status == b->status && a->rounds == b->rounds && a->loop_len == b->loop_len && a->zero_events == b->zero_events &&
           a->final_hash == b->final_hash;
}

/* ------------------------------------------------------------------------------------------------ U12, U17 */
static void t_u12_flags(tctx *T)
{
    universe U;
    universe_settings s;
    msgbuf mb;
    double (*pos)[3] = NULL;
    char why[200];
    mb_init(&mb);
    settings(&s, 512);
    if (universe_create(&U, "300,1", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U12 universe_create(512, \"300,1\")");
        return;
    }
    {
        bool agree;
        const uint32_t n = count_flags(&U, 300, MAP_DIRECT, &agree);
        const uint32_t ex0 = U.explode_gen, v0 = U.version, r0 = U.row_version, vis0 = U.vis_version;
        if (U.ng != 117 || U.n_visible != 38 || n != 38 || !agree) mb_add(&mb, "300,1: %u galaxies, %u visible (flags %u, agree %d)", U.ng, U.n_visible, n, agree);
        if (U.row.n != 2 || U.row.m != 2 || U.row.max_sym != 300 || U.set.enc != ENC_AUTO || U.sym.kind != ENC_NUMBERS || U.set.map != MAP_DIRECT ||
            U.set.nmode != SIZE_STRING_LENGTH || U.set.numfmt != GFX_NUMFMT_DEC)
            mb_add(&mb, "row/defaults: n %u m %u max %" PRIu64 " enc %d kind %d map %d", U.row.n, U.row.m, U.row.max_sym, U.set.enc, U.sym.kind, U.set.map);
        pos = (double (*)[3])malloc(sizeof *pos * U.ng);
        for (uint32_t i = 0; pos && i < U.ng; i++) memcpy(pos[i], U.g[i].pos, sizeof pos[i]);
        if (universe_set_row(&U, "1,0", NULL, why, sizeof why) != GFX_OK) mb_add(&mb, "set_row 1,0: %s", why);
        if (U.n_visible != 117 || count_flags(&U, 1, MAP_DIRECT, &agree) != 117 || !agree) mb_add(&mb, "1,0: %u visible", U.n_visible);
        for (uint32_t i = 0; pos && i < U.ng; i++)
            if (memcmp(pos[i], U.g[i].pos, sizeof pos[i]) != 0) {
                mb_add(&mb, "galaxy %u moved", i);
                break;
            }
        if (U.explode_gen != ex0 || U.version != v0) mb_add(&mb, "explode_gen %u -> %u, version %u -> %u", ex0, U.explode_gen, v0, U.version);
        if (U.row_version != r0 + 1u) mb_add(&mb, "row_version %u -> %u", r0, U.row_version);
        if (U.vis_version == vis0) mb_add(&mb, "vis_version unchanged");
        /* a row that gives no symbols changes nothing */
        {
            universe_settings t = U.set;
            const uint32_t r1 = U.row_version;
            t.enc = ENC_NUMBERS;
            if (universe_set_row(&U, "abc", &t, why, sizeof why) != GFX_ERR_PARSE || !why[0] || U.row_version != r1 || strcmp(U.input, "1,0") != 0 ||
                U.set.enc != ENC_AUTO)
                mb_add(&mb, "set_row(\"abc\" as numbers) was not refused cleanly (%s)", why);
            if (universe_set_row(&U, "", NULL, why, sizeof why) != GFX_ERR_PARSE || U.row_version != r1) mb_add(&mb, "set_row(\"\") accepted");
        }
    }
    free(pos);
    t_check(T, mb.bad == 0, "U12 hidden flags: max_q 512, 300,1 -> 38 of 117 visible, every flag = enc_row_fits; set_row 1,0 -> 117, positions "
            "bit-identical, explode_gen and version kept, row_version + 1, vis_version changed; a text with no symbols changes nothing%s", mb.s);

    /* U17 */
    {
        static const uint64_t MX[] = {0, 1, 3, 16, 255, 300};
        mb_init(&mb);
        for (size_t i = 0; i < sizeof MX / sizeof MX[0]; i++) {
            char txt[32];
            bool agree;
            snprintf(txt, sizeof txt, "%" PRIu64, MX[i]);
            if (universe_set_row(&U, txt, NULL, why, sizeof why) != GFX_OK) mb_add(&mb, "set_row %s", txt);
            if (universe_count_fitting(&U, MX[i], MAP_DIRECT) != U.n_visible || count_flags(&U, MX[i], MAP_DIRECT, &agree) != U.n_visible || !agree)
                mb_add(&mb, "max %" PRIu64 ": count_fitting %u, visible %u", MX[i], universe_count_fitting(&U, MX[i], MAP_DIRECT), U.n_visible);
        }
        t_check(T, mb.bad == 0, "U17 universe_count_fitting equals the visible count for the largest symbols 0, 1, 3, 16, 255, 300%s", mb.s);
    }
    universe_destroy(&U);
}

/* ------------------------------------------------------------------------------------------------ U13, U21 */
static void t_u13_listing(tctx *T)
{
    universe U;
    universe_settings s;
    msgbuf mb;
    char why[200], lab[2][48];
    int gi;
    mb_init(&mb);
    settings(&s, 512);
    if (universe_create(&U, "1,0", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U13 universe_create");
        return;
    }
    gi = gidx(&U, 2, 3);
    if (gi < 0 || universe_open_galaxy(&U, (uint32_t)gi) != GFX_OK || !wait_idle(&U, 30.0)) mb_add(&mb, "open GF(2^3)");
    else {
        galaxy *g = &U.g[gi];
        if (g->state != GS_COMPLETE || g->n_solar != 2 || !g->visited) mb_add(&mb, "GF(2^3) state %d, %u listed, visited %d", g->state, g->n_solar, g->visited);
        if (g->n_fixed != 2 || g->n_loops != 2 || !g->identical) mb_add(&mb, "1,0 in GF(2^3): %u loops, %u fixed, identical %d", g->n_loops, g->n_fixed, g->identical);
        memcpy(lab[0], g->solars[0].label, sizeof lab[0]);
        memcpy(lab[1], g->solars[1].label, sizeof lab[1]);
        if (universe_set_row(&U, "1,2", NULL, why, sizeof why) != GFX_OK) mb_add(&mb, "set_row 1,2: %s", why);
        g = &U.g[gi];
        if (!g->solars || g->n_solar != 2 || strcmp(g->solars[0].label, lab[0]) || strcmp(g->solars[1].label, lab[1])) mb_add(&mb, "listing not kept");
        else {
            if (g->solars[0].summary_valid || g->solars[1].summary_valid || g->solars[0].state != SS_LISTED) mb_add(&mb, "summaries kept");
            if (g->state != GS_IDLE || !universe_galaxy_listed(g) || g->summaries_done || g->n_loops || g->n_fixed || g->identical || !g->visited)
                mb_add(&mb, "after set_row: state %d listed %d done %u visited %d", g->state, universe_galaxy_listed(g), g->summaries_done, g->visited);
            if (universe_open_solar(&U, (uint32_t)gi, 0) != GFX_OK || !wait_idle(&U, 30.0)) mb_add(&mb, "open_solar on a listed GS_IDLE galaxy");
            else if (U.g[gi].solars[0].state != SS_READY) mb_add(&mb, "solar 0 state %d", U.g[gi].solars[0].state);
            if (universe_open_galaxy(&U, (uint32_t)gi) != GFX_OK || !wait_idle(&U, 30.0) || U.g[gi].state != GS_COMPLETE || U.g[gi].summaries_done != 2)
                mb_add(&mb, "resume: state %d, %u summarised", U.g[gi].state, U.g[gi].summaries_done);
        }
    }
    t_check(T, mb.bad == 0, "U13 set_row keeps a listing: GF(2^3) opened with 1,0 (2 fixed points, identical), then 1,2 -> 2 listed with the "
            "same labels, every summary gone, GS_IDLE and universe_galaxy_listed; open_solar accepted; open_galaxy completes it%s", mb.s);
    universe_destroy(&U);

    /* U21 */
    mb_init(&mb);
    settings(&s, 512);
    if (universe_create(&U, "1,0", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U21 universe_create");
        return;
    }
    gi = gidx(&U, 3, 4);
    if (gi < 0 || universe_open_galaxy(&U, (uint32_t)gi) != GFX_OK || !wait_idle(&U, 30.0) || U.g[gi].n_solar != 18) mb_add(&mb, "open GF(3^4)");
    else {
        universe_settings t = U.set;
        char first[48];
        memcpy(first, U.g[gi].solars[0].label, sizeof first);
        t.sample_seed = 7;
        t.sample_count = 9;
        t.enum_limit = 4;
        if (universe_set_row(&U, "1,2", &t, why, sizeof why) != GFX_OK) mb_add(&mb, "set_row with new sampling: %s", why);
        if (!U.g[gi].solars || U.g[gi].n_solar != 18 || strcmp(U.g[gi].solars[0].label, first) || !U.g[gi].visited)
            mb_add(&mb, "after set_row: %u listed, visited %d", U.g[gi].n_solar, U.g[gi].visited);
        if (U.set.sample_seed != 7 || U.set.sample_count != 9) mb_add(&mb, "sampling settings not taken");
        if (universe_reconfigure(&U, "1,2", &U.set) != GFX_OK || U.g[gi].solars || U.g[gi].visited || U.g[gi].state != GS_IDLE)
            mb_add(&mb, "reconfigure kept the listing or the visit");
    }
    t_check(T, mb.bad == 0, "U21 listings and visits survive a row: GF(3^4) (18 listed), set_row 1,2 with new sample_seed / sample_count / "
            "enum_limit -> still 18, same labels, visited; universe_reconfigure drops the listing and the visit%s", mb.s);
    universe_destroy(&U);
}

/* ------------------------------------------------------------------------------------------------ U14, U15 */
static void t_u14_hidden(tctx *T)
{
    universe U;
    universe_settings s;
    msgbuf mb;
    char why[200], ht[200];
    int gi;
    search_result res[16];
    uint32_t hid = 99;
    size_t n;
    mb_init(&mb);
    settings(&s, 65536);
    if (universe_create(&U, "300,1", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U14 universe_create");
        return;
    }
    gi = gidx(&U, 2, 8);
    if (gi < 0 || !U.g[gi].hidden) mb_add(&mb, "GF(2^8) not hidden");
    else {
        if (universe_open_galaxy(&U, (uint32_t)gi) != GFX_ERR_RANGE) mb_add(&mb, "open_galaxy not refused");
        if (universe_open_solar(&U, (uint32_t)gi, 0) != GFX_ERR_RANGE) mb_add(&mb, "open_solar not refused");
        if (U.g[gi].visited || U.g[gi].state != GS_IDLE) mb_add(&mb, "a refused open changed the galaxy");
        universe_hidden_text(&U, (uint32_t)gi, ht, sizeof ht);
        if (strcmp(ht, "it holds the numbers 0 to 255; the row's largest is 300")) mb_add(&mb, "hidden text \"%s\"", ht);
        n = universe_search_ex(&U, "GF(2^8)", res, 16, &hid);
        if (n != 0 || hid != 1) mb_add(&mb, "search_ex GF(2^8): %zu results, %u hidden", n, hid);
        n = universe_search(&U, "GF(2^8)", res, 16);
        if (n != 1 || res[0].gi != (uint32_t)gi) mb_add(&mb, "search (no filter) GF(2^8): %zu results", n);
        n = universe_search_ex(&U, "GF(307)", res, 16, &hid);
        if (n != 1 || hid != 0) mb_add(&mb, "search_ex GF(307): %zu results, %u hidden", n, hid);
        {
            gf_field F;
            gf_limb *row = NULL;
            if (universe_galaxy_start(&U, (uint32_t)gi, &F, &row, NULL) != GFX_ERR_RANGE || row) mb_add(&mb, "galaxy_start on a hidden galaxy");
        }
    }
    if (U.n_visible != 6556) mb_add(&mb, "300,1 in the default universe: %u visible (want 6,556)", U.n_visible);
    t_check(T, mb.bad == 0, "U14 hidden refusals: with 300,1 GF(2^8) is hidden (\"it holds the numbers 0 to 255; ...\"), open_galaxy / "
            "open_solar / galaxy_start return GFX_ERR_RANGE; search_ex drops and counts it, search keeps it; 6,556 of 6,635 visible%s", mb.s);
    universe_destroy(&U);

    /* U15 */
    mb_init(&mb);
    settings(&s, 512);
    if (universe_create(&U, "600", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U15 universe_create");
        return;
    }
    {
        enc_fit_help h;
        int a, b;
        const uint32_t vv = U.vis_version;
        if (U.n_visible != 0) mb_add(&mb, "600 in 512: %u visible", U.n_visible);
        enc_fit_suggest(U.row.max_sym, U.set.max_q, &h);
        if (h.raise_max_q != 1024 || h.prime_p != 601 || h.pow2_k != 10) mb_add(&mb, "suggest {%" PRIu64 ", %u, %u}", h.raise_max_q, h.prime_p, h.pow2_k);
        a = universe_add_field(&U, 2, 10);
        if (a < 0 || U.g[a].hidden || U.n_visible != 1 || U.vis_version == vv) mb_add(&mb, "add GF(2^10): %d, visible %u", a, U.n_visible);
        b = universe_add_field(&U, 3, 5);
        if (b < 0 || (uint32_t)b >= 117u || !U.g[b].hidden || U.n_visible != 1) mb_add(&mb, "add GF(3^5): %d (default %d), visible %u", b, b >= 0 && b < 117, U.n_visible);
        if (universe_set_row(&U, "1,0", NULL, why, sizeof why) != GFX_OK || U.n_visible != 118) mb_add(&mb, "1,0 after adding: %u visible", U.n_visible);
    }
    t_check(T, mb.bad == 0, "U15 no galaxy holds 600 in max_q 512 (enc_fit_suggest {1024, 601, 10}); GF(2^10) added -> visible, 1; GF(3^5) "
            "is a default galaxy (found), still hidden%s", mb.s);
    universe_destroy(&U);
}

/* ------------------------------------------------------------------------------------------------ U16, U18 */
static void t_u16_identical(tctx *T)
{
    universe U;
    universe_settings s;
    msgbuf mb;
    char why[200];
    int gi;
    mb_init(&mb);
    settings(&s, 512);
    if (universe_create(&U, "1,2,0", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U16 universe_create");
        return;
    }
    gi = gidx(&U, 3, 4);
    if (gi < 0 || universe_open_galaxy(&U, (uint32_t)gi) != GFX_OK || !wait_idle(&U, 30.0)) mb_add(&mb, "open GF(3^4)");
    else {
        const galaxy *g = &U.g[gi];
        uint32_t bad = 0;
        if (!g->identical || g->n_solar != 18 || g->summaries_done != 18) mb_add(&mb, "1,2,0: identical %d, %u / %u", g->identical, g->summaries_done, g->n_solar);
        for (uint32_t i = 1; i < g->n_solar; i++)
            if (!results_equal(&g->solars[i].summary, &g->solars[0].summary)) bad++;
        if (bad) mb_add(&mb, "%u summaries differ", bad);
        /* the computed shortcut agrees with a real chain: open solar system 5 */
        if (universe_open_solar(&U, (uint32_t)gi, 5) != GFX_OK || !wait_idle(&U, 30.0)) mb_add(&mb, "open solar 5");
        else {
            const solar *x = &U.g[gi].solars[5];
            if (x->state != SS_READY || (uint32_t)x->chain.status != x->summary.status || x->chain.rounds != x->summary.rounds ||
                x->chain.loop_len != x->summary.loop_len)
                mb_add(&mb, "solar 5 chain %s %u vs summary %u", chain_status_name(x->chain.status), x->chain.loop_len, x->summary.loop_len);
        }
        if (universe_set_row(&U, "1,2,5", NULL, why, sizeof why) != GFX_OK || universe_open_galaxy(&U, (uint32_t)gi) != GFX_OK || !wait_idle(&U, 30.0))
            mb_add(&mb, "1,2,5");
        else if (U.g[gi].identical || U.g[gi].summaries_done != 18) mb_add(&mb, "1,2,5: identical %d", U.g[gi].identical);
    }
    t_check(T, mb.bad == 0, "U16 identical chains: GF(3^4) with 1,2,0 (every symbol < 3) -> galaxy.identical and 18 equal summaries (a real "
            "chain agrees); with 1,2,5 -> not identical%s", mb.s);
    universe_destroy(&U);

    /* U18 */
    mb_init(&mb);
    settings(&s, 65536);
    if (universe_create(&U, "1,0", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U18 universe_create");
        return;
    }
    gi = gidx(&U, 2, 8);
    if (gi < 0 || universe_open_galaxy(&U, (uint32_t)gi) != GFX_OK || !wait_idle(&U, 30.0) || U.g[gi].state != GS_COMPLETE)
        mb_add(&mb, "open GF(2^8) with 1,0");
    else {
        galaxy_estimate E;
        const uint32_t gen0 = universe_bench_generation();
        universe_estimate(&U, (uint32_t)gi, &E);
        if (E.to_compute != 0) mb_add(&mb, "the applied row's estimate of a complete galaxy: to_compute %u", E.to_compute);
        universe_estimate_row(&U, (uint32_t)gi, 3, 5, &E);
        if (E.to_compute != 30 || !(E.rounds_total > 0.0) || !(E.est_seconds > 0.0) || E.identical || !(E.solar_seconds > 0.0))
            mb_add(&mb, "draft (3, 5): to_compute %u, rounds %.3g, est %.3g s, identical %d, solar %.3g s", E.to_compute, E.rounds_total,
                   E.est_seconds, E.identical, E.solar_seconds);
        universe_estimate_row(&U, (uint32_t)gi, 2, 1, &E);
        if (E.to_compute != 1 || !E.identical || !strstr(E.text, "identical chain")) mb_add(&mb, "draft (2, 1): to_compute %u identical %d", E.to_compute, E.identical);
        if (universe_bench_generation() != gen0) mb_add(&mb, "a draft estimate measured (generation %u -> %u)", gen0, universe_bench_generation());
    }
    t_check(T, mb.bad == 0, "U18 the estimate of a draft ignores the old summaries: GF(2^8) complete for 1,0; universe_estimate_row(n 3, "
            "largest 5) counts all 30 (rounds, time > 0, not identical), (n 2, largest 1) one identical chain; nothing is measured%s", mb.s);
    universe_destroy(&U);
}

/* ------------------------------------------------------------------------------------------------ U22 */
static void brute_extent(const universe *U, double e[3], uint32_t *cv, uint32_t *ca)
{
    e[0] = e[1] = e[2] = 0.0;
    *cv = *ca = 0;
    for (uint32_t i = 0; i < U->ng; i++) {
        const galaxy *g = &U->g[i];
        const bool core = !g->custom && g->k >= 2;
        const double r = sqrt(g->pos[0] * g->pos[0] + g->pos[1] * g->pos[1] + g->pos[2] * g->pos[2]) + (double)g->radius;
        if (core) (*ca)++;
        if (g->hidden) continue;
        if (core) {
            (*cv)++;
            if (r > e[0]) e[0] = r;
        }
        if (r > e[1]) e[1] = r;
        if ((double)g->radius > e[2]) e[2] = (double)g->radius;
    }
}

static void t_u22_extent(tctx *T)
{
    universe U;
    universe_settings s;
    msgbuf mb;
    char why[200];
    double e[3], b[3];
    uint32_t cv, ca, bcv, bca;
    mb_init(&mb);
    settings(&s, 512);
    if (universe_create(&U, "300,1", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U22 universe_create");
        return;
    }
    universe_visible_extent(&U, e, &cv, &ca);
    brute_extent(&U, b, &bcv, &bca);
    if (memcmp(e, b, sizeof e) != 0 || cv != bcv || ca != bca) mb_add(&mb, "300,1: %.3f %.3f %.3f %u/%u vs %.3f %.3f %.3f %u/%u", e[0], e[1], e[2], cv, ca,
                                                                       b[0], b[1], b[2], bcv, bca);
    {
        const double e0 = e[1];
        universe_set_row(&U, "1,0", NULL, why, sizeof why);
        universe_visible_extent(&U, e, &cv, &ca);
        brute_extent(&U, b, &bcv, &bca);
        if (memcmp(e, b, sizeof e) != 0 || cv != bcv || ca != bca) mb_add(&mb, "1,0: cache not refreshed");
        if (e[0] != U.layout_core_extent || cv != ca || e[1] < e0) mb_add(&mb, "1,0: ext[0] %.6f vs layout_core_extent %.6f, core %u/%u", e[0],
                                                                          U.layout_core_extent, cv, ca);
    }
    t_check(T, mb.bad == 0, "U22 visible extents: max_q 512, 300,1 -> universe_visible_extent = a brute-force pass over the visible galaxies; "
            "after set_row 1,0 the full set's values, ext[0] = layout_core_extent%s", mb.s);
    universe_destroy(&U);
}

/* ------------------------------------------------------------------------------------------------ U23 */
static bool start_is(const universe *U, int gi, uint64_t a, uint64_t b, int *rc_out)
{
    gf_field F;
    gf_limb *row = NULL;
    uint64_t x = 0, y = 0;
    bool ok;
    const int rc = universe_galaxy_start(U, (uint32_t)gi, &F, &row, NULL);
    if (rc_out) *rc_out = rc;
    if (rc != GFX_OK) return false;
    ok = gf_to_u64(&F, row, &x) && gf_to_u64(&F, row + F.w, &y) && x == a && y == b;
    free(row);
    gf_free(&F);
    return ok;
}

static void t_u23_galaxy_start(tctx *T)
{
    universe U;
    universe_settings s;
    msgbuf mb;
    char why[200];
    int gi, rc = 0;
    mb_init(&mb);
    settings(&s, 65536);
    s.map = MAP_SPREAD;
    if (universe_create(&U, "1,0", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U23 universe_create");
        return;
    }
    gi = gidx(&U, 97, 2);
    if (gi < 0 || U.g[gi].hidden) mb_add(&mb, "GF(97^2) hidden under spread");
    else {
        if (!start_is(&U, gi, 1, 97, &rc)) mb_add(&mb, "spread, not listed: rc %d", rc);
        if (universe_open_galaxy(&U, (uint32_t)gi) != GFX_OK || !wait_idle(&U, 60.0) || !U.g[gi].solars) mb_add(&mb, "open GF(97^2) under spread");
        else if (!start_is(&U, gi, 1, 97, &rc)) mb_add(&mb, "spread, listed: rc %d", rc);
        if (U.g[gi].identical) mb_add(&mb, "spread marked identical");
        {
            universe_settings t = U.set;
            t.map = MAP_DIRECT;
            universe_set_row(&U, "1,0", &t, why, sizeof why);
            if (!start_is(&U, gi, 1, 0, &rc)) mb_add(&mb, "direct: rc %d", rc);
            universe_set_row(&U, "300,1", &t, why, sizeof why);
            if (start_is(&U, gidx(&U, 2, 8), 0, 0, &rc) || rc != GFX_ERR_RANGE) mb_add(&mb, "300,1 in GF(2^8): rc %d", rc);
        }
    }
    t_check(T, mb.bad == 0, "U23 galaxy seed of a research mapping: spread, 1,0, GF(97^2) -> P_0 = [1 97] before and after listing (the "
            "first IRR in code order and the first listed agree); direct -> [1 0]; 300,1 in GF(2^8) -> GFX_ERR_RANGE%s", mb.s);
    universe_destroy(&U);
}

/* ------------------------------------------------------------------------------------------------ U24 */
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *b;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = (char *)calloc((size_t)(n > 0 ? n : 0) + 1u, 1);
    if (b && n > 0 && fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    fclose(f);
    return b;
}

static void t_u24_exports(tctx *T)
{
    universe U;
    universe_settings s;
    msgbuf mb;
    int gi;
    char path[1200], csv[1200];
    mb_init(&mb);
    settings(&s, 512);
    snprintf(path, sizeof path, "%smgfe_utests_u24.txt", gfx_exe_dir());
    snprintf(csv, sizeof csv, "%smgfe_utests_u24.csv", gfx_exe_dir());
    if (universe_create(&U, "232 181 252 194", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U24 universe_create");
        return;
    }
    gi = gidx(&U, 2, 8);
    if (gi < 0 || universe_open_galaxy(&U, (uint32_t)gi) != GFX_OK || !wait_idle(&U, 60.0) || universe_open_solar(&U, (uint32_t)gi, 0) != GFX_OK ||
        !wait_idle(&U, 60.0) || U.g[gi].solars[0].state != SS_READY)
        mb_add(&mb, "compute GF(2^8) solar 0");
    else {
        static const int FMT[3] = {GFX_NUMFMT_POLY, GFX_NUMFMT_HEX, GFX_NUMFMT_DEC};
        if (strcmp(U.g[gi].solars[0].label, "283") || U.g[gi].solars[0].chain.loop_len != 1380) mb_add(&mb, "solar 0 is \"%s\"", U.g[gi].solars[0].label);
        for (int i = 0; i < 3; i++) {
            char *t, *c;
            universe_set_numfmt(&U, FMT[i]);
            if (strcmp(U.g[gi].solars[0].label, FMT[i] == GFX_NUMFMT_HEX ? "0x11B" : "283")) mb_add(&mb, "label in format %d: %s", FMT[i], U.g[gi].solars[0].label);
            if (universe_export_solar(&U, (uint32_t)gi, 0, path) != GFX_OK || universe_export_planets_csv(&U, (uint32_t)gi, 0, csv) != GFX_OK) {
                mb_add(&mb, "export in format %d", FMT[i]);
                continue;
            }
            t = slurp(path);
            c = slurp(csv);
            if (!t || !c) mb_add(&mb, "read the exports");
            else if (FMT[i] == GFX_NUMFMT_HEX) {
                if (!strstr(t, "numbers: hex\n") || !strstr(t, " E8 B5 FC C2  det ")) mb_add(&mb, "hex export");
            } else {
                if (!strstr(t, " 232 181 252 194  det ")) mb_add(&mb, "decimal rows in format %d", FMT[i]);
                if (FMT[i] == GFX_NUMFMT_POLY && !strstr(t, "numbers: decimal (polynomials are not used in exports")) mb_add(&mb, "POLY header");
                if (FMT[i] == GFX_NUMFMT_DEC && !strstr(t, "numbers: decimal\n")) mb_add(&mb, "DEC header");
            }
            if (c && !strstr(c, "\"232 181 252 194\"")) mb_add(&mb, "CSV not decimal in format %d", FMT[i]);
            free(t);
            free(c);
        }
    }
    remove(path);
    remove(csv);
    t_check(T, mb.bad == 0, "U24 exports in the number format: POLY writes decimal rows (232 181 252 194) with the header note, HEX two-digit "
            "hex rows (E8 B5 FC C2), DEC decimal; the CSV is decimal in every mode; universe_set_numfmt relabels (283 / 0x11B)%s", mb.s);
    universe_destroy(&U);
}

/* ------------------------------------------------------------------------------------------------ U25 */
static void t_u25_orphans(tctx *T)
{
    universe U;
    universe_settings s;
    msgbuf mb;
    char why[200];
    int gi;
    double t0, stop_s = -1.0;
    mb_init(&mb);
    settings(&s, 65536);
    if (universe_create(&U, "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "U25 universe_create");
        return;
    }
    gi = gidx(&U, 65521, 1);
    if (gi < 0 || universe_open_galaxy(&U, (uint32_t)gi) != GFX_OK) mb_add(&mb, "open GF(65521)");
    else {
        t0 = gfx_now();
        while (!U.g[gi].solars && gfx_now() - t0 < 10.0) {
            universe_poll(&U);
            gfx_sleep_ms(1);
        }
        if (!U.g[gi].solars || universe_open_solar(&U, (uint32_t)gi, 0) != GFX_OK) mb_add(&mb, "open the solar system");
        else {
            gfx_sleep_ms(30);                                   /* the jobs are inside their chains now */
            if (!universe_busy(&U, NULL, NULL, 0)) mb_add(&mb, "the jobs finished before the row change (no orphans tested)");
            if (universe_set_row(&U, "1,2", NULL, why, sizeof why) != GFX_OK) mb_add(&mb, "set_row: %s", why);
            if (universe_busy(&U, NULL, NULL, 0)) mb_add(&mb, "universe_busy after set_row");
            if (!universe_jobs_alive(&U)) mb_add(&mb, "no orphan alive right after set_row");
            t0 = gfx_now();
            while (universe_jobs_alive(&U) && gfx_now() - t0 < 5.0) {
                universe_poll(&U);
                gfx_sleep_ms(1);
            }
            stop_s = gfx_now() - t0;
            if (universe_jobs_alive(&U)) mb_add(&mb, "orphans still alive after 5 s");
            universe_poll(&U);
            {
                const solar *x = &U.g[gi].solars[0];
                if (x->state != SS_LISTED || x->pv || x->summary_valid || U.g[gi].summaries_done) mb_add(&mb, "something of the orphans was installed");
            }
        }
    }
    t_check(T, mb.bad == 0, "U25 orphans: GF(65521), row 1..16 (16x16, 200,000-planet cap), galaxy and solar jobs running, set_row 1,2 -> "
            "universe_busy false at once, universe_jobs_alive true until they stop (%.0f ms), nothing of theirs installed%s",
            stop_s * 1000.0, mb.s);
    universe_destroy(&U);
}

/* --big: the cost of a live row change in the largest universe (max_q 2^24, 1,078,555 galaxies): universe_set_row (the
 * flag pass and the reset of every galaxy), universe_count_fitting, universe_visible_extent (first pass and cached) */
static void t_big_timing(tctx *T)
{
    universe U;
    universe_settings s;
    char why[200];
    double t0, t_create, t_row1, t_row2, t_cnt, t_ext1, t_ext2, e[3];
    uint32_t cv = 0, ca = 0, vis1, vis2, cnt;
    settings(&s, 1u << 24);
    t0 = gfx_now();
    if (universe_create(&U, "1,0", &s, NULL, NULL) != GFX_OK) {
        t_check(T, false, "big: universe_create(2^24)");
        return;
    }
    t_create = gfx_now() - t0;
    t0 = gfx_now();
    universe_set_row(&U, "300,1", NULL, why, sizeof why);
    t_row1 = gfx_now() - t0;
    vis1 = U.n_visible;
    t0 = gfx_now();
    universe_set_row(&U, "60000", NULL, why, sizeof why);
    t_row2 = gfx_now() - t0;
    vis2 = U.n_visible;
    t0 = gfx_now();
    cnt = universe_count_fitting(&U, 300, MAP_DIRECT);
    t_cnt = gfx_now() - t0;
    t0 = gfx_now();
    universe_visible_extent(&U, e, &cv, &ca);
    t_ext1 = gfx_now() - t0;
    t0 = gfx_now();
    universe_visible_extent(&U, e, &cv, &ca);
    t_ext2 = gfx_now() - t0;
    t_check(T, vis1 == cnt && U.ng == 1078555u,
            "big: max_q 2^24, %u galaxies (create %.0f ms): set_row 300,1 %.1f ms (%u visible), set_row 60000 %.1f ms (%u visible), "
            "count_fitting %.1f ms, visible_extent %.2f ms first / %.4f ms cached (%u of %u core visible)",
            U.ng, t_create * 1000.0, t_row1 * 1000.0, vis1, t_row2 * 1000.0, vis2, t_cnt * 1000.0, t_ext1 * 1000.0, t_ext2 * 1000.0, cv, ca);
    universe_destroy(&U);
}

int main(int argc, char **argv)
{
    tctx T;
    double t0;
    bool big = false;
    memset(&T, 0, sizeof T);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--verbose") || !strcmp(argv[i], "-v")) T.verbose = true;
        else if (!strcmp(argv[i], "--big")) big = true;
        else {
            printf("usage: mgfe_utests [--verbose] [--big]\n  --big  also time a live row change at max_q 2^24 (about 2 s)\n"
                   "exit code = number of failed checks\n");
            return strcmp(argv[i], "--help") ? 1 : 0;
        }
    }
    printf("MGFE universe tests, version %s, %u logical processors\n", MGFE_VERSION_STR, gfx_cpu_count());
    t0 = gfx_now();
    t_u12_flags(&T);
    t_u13_listing(&T);
    t_u14_hidden(&T);
    t_u16_identical(&T);
    t_u22_extent(&T);
    t_u23_galaxy_start(&T);
    t_u24_exports(&T);
    t_u25_orphans(&T);
    if (big) t_big_timing(&T);
    printf("\nSUMMARY: %d passed, %d failed (%.1f s)\n", T.pass, T.fail, gfx_now() - t0);
    return T.fail;
}
