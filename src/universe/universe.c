/* universe.c - the universe data model (universe.h): settings, creation and layout of the galaxies, custom fields,
 * estimates (SPEC 8.4), job submission, installation of results (universe_poll), cancel, trim and positions.
 * The work itself runs in universe_jobs.c; insights, search and exports are in universe_report.c.
 * Owner: universe. C11 (MSVC), no third-party libraries.
 *
 * LAYOUT OF THE GALAXIES (SPEC 10; deterministic, no randomness). Two layouts, switchable at run time: a switch
 * re-places every galaxy and changes nothing else (galaxy.pos, universe.radius). Both walk the characteristics in the
 * order of log p: the walk index i of p is its index among the primes (exact from a sieve up to max(max_q, 65536);
 * beyond it extrapolated with li(x)). Galaxies are placed in order - the default ones (p ascending, k ascending), then
 * the added ones in the order they were added - so a switch gives exactly what creating the universe and adding the
 * same fields in that layout gives.
 *
 * SWITCHING (layout review). universe_set_layout places the galaxies on the calling thread (universe_create,
 * universe_reconfigure, layoutcheck). universe_request_layout (the app's L key and Settings) never blocks: it installs
 * the cached positions of the other layout when they are still valid (a swap), else a pool task places the galaxies
 * from a snapshot of what the layout reads (p, k, radius, custom; the sieve) and universe_poll installs the result if no
 * field was added meanwhile (universe_add_field restarts the task with the new field). Both ways run the same code on
 * the same values, so they give bit-identical positions. The positions a switch replaces are kept (alt_pos) until a
 * field is added: switching back is a swap. Measured (Ryzen 9 5900X, app in a hidden run, layout review), placing on a
 * worker: default universe 2-3 ms; max_q 2^20 (82,267 galaxies) 0.03 s clusters / 0.14 s wheel; 2^24 (1,078,555)
 * 0.8 s clusters / 2.5 s wheel. On the main thread a switch costs the snapshot (one copy of 16 bytes per galaxy:
 * 2 ms at 2^24) and the install or swap (one pass over the galaxies: 8.5-10.5 ms at 2^24, 0.03-0.16 ms by default).
 *
 * CLUSTERS (LAYOUT_CLUSTERS, the default: the original layout, restored unchanged):
 *   - Galaxies of one characteristic p form a cluster. Cluster centre: direction on a golden-angle spiral, azimuth =
 *     2 pi frac(i (sqrt5 - 1)/2) (consecutive primes 137.5 degrees apart) and y = cos(polar) = 1 - 2 frac((i + 1/2) /
 *     1.3247...) (plastic number, so every shell is covered evenly), with a hashed jitter of +-0.12 in y and +-0.08 rad
 *     in azimuth; distance 1200 sqrt(i). So the distance from the centre grows with the prime index of p, not with
 *     log q: p = 2 sits at the centre, the small primes near it (the extension fields of the 54 primes below 256 form
 *     a core within about 10,400 units of the centre), and the ~6,500 prime fields of 257 <= p < 65,536 fill a ball of
 *     radius about 97,500 around it. A cluster is pushed outward along its direction until its bounding sphere clears
 *     every placed cluster by 4 % + 24 units.
 *   - Inside a cluster GF(p^k) lies on a small outward spiral by k (angle (k - 1) x golden angle in a plane tilted
 *     by a hash of p); each member starts where the previous one ended and moves outward until it clears every
 *     earlier member by 12 % + 4 units. The subfield filaments GF(p^d) - GF(p^k) stay inside the cluster.
 *   - Added fields (universe_add_field) continue their characteristic's spiral (or start a new cluster in the walk
 *     direction of p, at its walk radius but never farther out than just beyond the current edge) and move outward
 *     until they clear every galaxy placed before them by 12 % + 4 units.
 *   - Clearance (layoutcheck): two galaxies of one cluster, and any pair with an added field, are at least
 *     (sum of radii) x 1.12 + 4 apart; two default galaxies of different clusters at least (sum of radii) x 1.04 + 24.
 *
 * WHEEL (LAYOUT_WHEEL, polish-a: SPEC 10 read literally - the characteristic p sets the direction, log q the distance):
 *   - Every characteristic p is a RAY from the centre: azimuth 2 pi frac(i (sqrt5 - 1)/2) - the golden-ratio "hue
 *     wheel" of the galaxy colour, consecutive primes 137.5 degrees apart - and elevation
 *     0.30 rad x (1 - 2 frac((i + 1/2) / 1.3247...)) (plastic number: the rays fill a thick disk evenly).
 *   - GF(p^k) lies on the straight ray of p at distance S ln q units (q <= the default range: the rim is ln max_q,
 *     11.09 for 65,536); S = 2400 up to max_q = 65,536, and S = 2400 (max_q / 65,536)^(1/3) above it so a larger
 *     universe's rim is about as dense as the default one (layout_scale), so GF(p), GF(p^2), GF(p^3), ... are evenly
 *     spaced along the ray, the subfield filaments
 *     GF(p^d) - GF(p^k) run along it, and fields of equal size lie on one sphere (GF(2^8) next to GF(251)). The prime
 *     fields - most galaxies, ln p from 5.5 to 11.1 for 257 <= p < 65,536 - form the rim, a colour wheel (hue =
 *     azimuth) that piles up into a thick ring (a torus); the extension fields of the 54 primes below 256 are the
 *     spokes inside it. Beyond the rim the distance is log-compressed, S rim (1 + ln(ln q / rim)), so added giants
 *     such as GF(3301^40) (ln q = 324) sit a few rim radii out instead of 30.
 *   - No overlaps: a galaxy that would come closer to a placed galaxy than (sum of radii) x 1.12 + 4 moves its
 *     elevation by up to +-0.21 rad and its azimuth by +-0.02 rad (its distance stays exact); only if that fails, it
 *     moves outward in small steps. With 2400 units per ln unit about 140 of the 6,635 default galaxies move a little
 *     (all prime fields at the rim) and none moves outward. Added fields are placed the same way on the ray of their p
 *     (brute-force overlap test).
 *   - Clearance (layoutcheck): every pair at least (sum of radii) x 1.12 + 4 apart.
 *
 * APPEARANCE (both layouts): galaxy radius = clamp(30 + 26 log2 q, 30, 2000); colour hue = frac(i (sqrt5 - 1)/2) (the
 *   golden-ratio walk over log p: the azimuth of p's cluster or ray on the "hue wheel"), saturation
 *   0.30 + 0.60 (1 - exp(-(k - 1)/3)) (grows with k), value 1, stored as linear RGB; arms = min(k, 6); tilt and seed
 *   from a hash of (p, k).
 *
 * STARS (solar systems) are placed by universe_jobs.c rules here (layout_stars): along the galaxy's spiral arms with
 * the renderer's arm formula phi = phi0 + wind ln(rho) + 2 pi j / arms (render_shaders.c galaxy_shape), solar i on
 * arm i mod arms, ranked outward, with hashed jitter; local_pos in universe axes (galaxy tilt applied).
 *
 * THE APPLIED ROW (SPEC 2.2, 2.5, 2.6). U->sym keeps every parsed symbol, U->row its shape (enc_row_shape: n, the
 * symbols used - Direct: the first n, never summed -, the largest symbol). Every galaxy of max_q is created whatever
 * the row; galaxy.hidden marks those that cannot hold it (enc_row_fits: q > the largest symbol; Spread with k >= 2:
 * p > it), so positions, indices, listings and layouts never depend on the row. vis_update recomputes the flags
 * (create, reconfigure, set_row; add_field sets the new galaxy's). A hidden galaxy cannot be opened (GFX_ERR_RANGE),
 * so nothing ever folds. universe_set_row changes the row live: listings and positions stay, summaries and computed
 * solar systems go, every job is detached (orphans stop their tail work). Jobs receive the first row.m symbols.
 */
#include "universe_internal.h"
#include "gpu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UV_MAX_Q_LIMIT    (1u << 24)
#define UV_SIEVE_MIN      65536u
#define UV_GAL_SEP        1.12     /* galaxy clearance: (sum of radii) x UV_GAL_SEP + UV_GAL_GAP (both layouts) */
#define UV_GAL_GAP        4.0
#define UV_PLASTIC_INV    0.75487766624669276005   /* 1 / 1.3247... */
#define UV_CLUSTER_SCALE  1200.0   /* CLUSTERS: a cluster's walk radius is UV_CLUSTER_SCALE sqrt(prime index of p) */
#define UV_CL_SEP         1.04     /* CLUSTERS: cluster spheres clear each other by (sum of bounds) x 1.04 + 24 */
#define UV_CL_GAP         24.0
#define UV_LAYOUT_SCALE   2400.0   /* WHEEL: units per natural-log unit of q (distance from the centre = log q) */
#define UV_LAYOUT_ELEV    0.30     /* rad: elevations of the rays lie within +- this (a thick disk) */
#define UV_LAYOUT_STEP_B  0.035    /* rad: elevation step of the overlap search */
#define UV_LAYOUT_STEP_T  0.02     /* rad: azimuth step of the overlap search */
#define UV_BENCH_SECONDS  0.1
#define UV_BENCH_CACHE    512

/* one solar system of a released listing (universe_release_listings; see "released listings" below) */
struct uv_listing_record {
    mgfe_batch_result summary;
    uint32_t weight;
    uint8_t  flags;                       /* 1 summary_valid, 2 primitive, 4 primitive_known */
};

/* ================================================================================================
 * small helpers
 * ============================================================================================== */

uint32_t uv_hash32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

double uv_u01(uint32_t h) { return (double)(h >> 8) * (1.0 / 16777216.0); }

static double frac01(double x) { return x - floor(x); }

static double srgb_to_lin(double c)
{
    if (c <= 0.04045) return c / 12.92;
    return pow((c + 0.055) / 1.055, 2.4);
}

void uv_hsv_to_linear(double h, double s, double v, float out[3])
{
    double c, hp, x, m, r = 0.0, g = 0.0, b = 0.0;
    h = frac01(h);
    if (s < 0.0) s = 0.0;
    if (s > 1.0) s = 1.0;
    if (v < 0.0) v = 0.0;
    if (v > 1.0) v = 1.0;
    c = v * s;
    hp = h * 6.0;
    x = c * (1.0 - fabs(fmod(hp, 2.0) - 1.0));
    m = v - c;
    switch ((int)hp) {
    case 0: r = c; g = x; break;
    case 1: r = x; g = c; break;
    case 2: g = c; b = x; break;
    case 3: g = x; b = c; break;
    case 4: r = x; b = c; break;
    default: r = c; b = x; break;
    }
    out[0] = (float)srgb_to_lin(r + m);
    out[1] = (float)srgb_to_lin(g + m);
    out[2] = (float)srgb_to_lin(b + m);
}

/* galaxy disk axes (render.c convention): U = (cos t1, 0, -sin t1), V = (cos t0 sin t1, -sin t0, cos t0 cos t1),
 * N = V x U */
void uv_disk_axes(const float tilt[2], double U[3], double V[3], double N[3])
{
    const double t0 = isfinite(tilt[0]) ? (double)tilt[0] : 0.0, t1 = isfinite(tilt[1]) ? (double)tilt[1] : 0.0;
    U[0] = cos(t1);
    U[1] = 0.0;
    U[2] = -sin(t1);
    V[0] = cos(t0) * sin(t1);
    V[1] = -sin(t0);
    V[2] = cos(t0) * cos(t1);
    N[0] = V[1] * U[2] - V[2] * U[1];
    N[1] = V[2] * U[0] - V[0] * U[2];
    N[2] = V[0] * U[1] - V[1] * U[0];
}

void uv_fmt_u64(uint64_t v, char *buf, size_t n)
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

void uv_fmt_sci(double log10v, int decimals, char *buf, size_t n)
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

void uv_fmt_count(double log10v, uint64_t exact, bool exact_valid, char *buf, size_t n)
{
    if (exact_valid && exact < 1000000000000000ull) uv_fmt_u64(exact, buf, n);
    else uv_fmt_sci(log10v, 2, buf, n);
}

void uv_elem_text(const gf_field *F, const gf_limb *a, int fmt, char *buf, size_t n)
{
    if (!buf || !n) return;
    buf[0] = '\0';
    if (!F || !a) return;
    if (fmt < GFX_NUMFMT_DEC || fmt > GFX_NUMFMT_POLY) fmt = GFX_NUMFMT_DEC;
    if (fmt == GFX_NUMFMT_HEX && F->p == 2 && F->q != 0 && F->q <= 256) {
        uint64_t v = 0;
        gf_to_u64(F, a, &v);
        snprintf(buf, n, "%02llX", (unsigned long long)v);   /* bytes: two hex digits, as the panels and mgfe_cli */
        return;
    }
    gf_format(F, a, buf, n, fmt);
}

uint32_t uv_planet_cap(const universe_settings *set, uint32_t p, uint32_t k)
{
    uint64_t q = 0;
    const bool single = k == 1 || (gfx_ipow_u64(p, k, &q) && q <= GF_TABLE_MAX_Q);
    uint32_t cap = single ? set->planet_cap : set->poly_planet_cap;
    return cap ? cap : 1u;
}

uint32_t uv_matrix_n(const universe *U) { return U->row.n ? U->row.n : enc_matrix_size(&U->sym, U->set.nmode, U->set.fixed_n); }

bool uv_symbols_copy(symbols *dst, const symbols *src) { return uv_symbols_copy_n(dst, src, src->m); }

bool uv_symbols_copy_n(symbols *dst, const symbols *src, uint32_t m)
{
    *dst = *src;
    dst->v = NULL;
    if (m > src->m) m = src->m;
    dst->m = m;
    if (m && src->v) {
        dst->v = (uint64_t *)malloc(sizeof(uint64_t) * (size_t)m);
        if (!dst->v) {
            dst->m = 0;
            return false;
        }
        memcpy(dst->v, src->v, sizeof(uint64_t) * (size_t)m);
    } else {
        dst->m = 0;
    }
    return true;
}

void uv_solar_free_heavy(solar *s)
{
    int k;
    for (k = 0; k < XS_COUNT; k++) {
        xstream_free(&s->xs[k]);
        dict_hits_free(&s->hits[k]);
    }
    free(s->stats);
    s->stats = NULL;
    insights_free(&s->ins);
    memset(&s->ins, 0, sizeof s->ins);
    chain_free(&s->chain);
    free(s->pv);
    s->pv = NULL;
    if (s->field_ready) gf_free(&s->F);
    memset(&s->F, 0, sizeof s->F);
    s->field_ready = false;
    s->orbit_extent = 0.0f;
}

int uv_solar_outcome(const solar *s)
{
    /* a chain cancelled part-way keeps the batch summary's outcome (the partial chain is not an outcome) */
    if (s->state == SS_READY && s->chain.count && !(s->chain.status == CH_CANCELLED && s->summary_valid))
        return (int)s->chain.status;
    if (s->summary_valid) return (int)s->summary.status;
    return -1;
}

static uint32_t summary_planets(const mgfe_batch_result *r)
{
    switch ((chain_status)r->status) {
    case CH_LOOP: return r->loop_len;
    case CH_BLOCKED: case CH_BLOCKED_ZERO: case CH_CAPPED:
        return r->rounds == UINT32_MAX ? r->rounds : r->rounds + 1u;
    default: return 0;
    }
}

uint32_t uv_solar_planets(const solar *s)
{
    if (s->state == SS_READY && s->chain.count) return s->chain.count;
    if (s->summary_valid) return summary_planets(&s->summary);
    return 0;
}

/* SPEC 10 star colour (the renderer's outcome palette, linear RGB) and size (log of the planet count) */
static void star_update(const galaxy *g, solar *s)
{
    static const double C[5][3] = { { 140, 150, 170 }, { 150, 210, 255 }, { 255, 140, 90 }, { 190, 150, 255 },
                                    { 140, 150, 170 } };
    const int oc = uv_solar_outcome(s);
    int c = 0, i;
    uint32_t planets = uv_solar_planets(s);
    switch (oc) {
    case CH_LOOP: c = 1; break;
    case CH_BLOCKED: case CH_BLOCKED_ZERO: c = 2; break;
    case CH_CAPPED: c = 3; break;
    case -1: c = 0; break;
    default: c = 4; break;
    }
    for (i = 0; i < 3; i++) s->star_color[i] = (float)srgb_to_lin(C[c][i] / 255.0);
    /* world radius in galaxy units around the renderer's default 0.002 R: R (0.0006 + 0.00035 ln(1 + planets)),
     * i.e. 0.0008 R for one planet, 0.0031 R for 1,380, 0.0049 R for 200,000; not computed 0.0006 R */
    if (planets) s->star_radius = (float)((double)g->radius * (0.0006 + 0.00035 * log(1.0 + (double)planets)));
    else s->star_radius = g->radius * 0.0006f;
}

static void galaxy_recount(galaxy *g)
{
    uint32_t i;
    g->n_loops = g->n_blocked = g->n_capped = g->n_other = g->n_fixed = 0;
    g->summaries_done = 0;
    g->planets_total = 0;
    if (!g->solars) return;
    for (i = 0; i < g->n_solar; i++) {
        const solar *s = &g->solars[i];
        if (!s->summary_valid) continue;
        g->summaries_done++;
        g->planets_total += summary_planets(&s->summary);
        switch ((chain_status)s->summary.status) {
        case CH_LOOP:
            g->n_loops++;
            if (s->summary.loop_len == 1) g->n_fixed++;   /* a ring of 1 planet: a fixed point, P_1 = P_0 (SPEC 3.2) */
            break;
        case CH_BLOCKED: case CH_BLOCKED_ZERO: g->n_blocked++; break;
        case CH_CAPPED: g->n_capped++; break;
        default: g->n_other++; break;
        }
    }
}

/* ================================================================================================
 * settings
 * ============================================================================================== */

void universe_settings_default(universe_settings *s)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    /* literal rows (SPEC 2.1, 2.2, 2.5): the text's numbers (or codes) are the first row as typed, n = their count */
    s->enc = ENC_AUTO;
    s->nmode = SIZE_STRING_LENGTH;
    s->fixed_n = 4;
    s->map = MAP_DIRECT;
    s->numfmt = GFX_NUMFMT_DEC;
    s->rule = RULE_INV;
    s->letters = LET_MOD26;
    s->planet_cap = 200000;
    s->poly_planet_cap = 5000;
    s->enum_limit = 4096;
    s->sample_count = 64;
    s->sample_seed = 3301;
    s->min_word_len = 4;
    s->lang_mask = LANGMASK_ALL;
    s->shuffles = 8;
    s->device = BATCH_AUTO;
    s->max_q = 65536;
    s->heavy_seconds = 3.0;
    s->layout = LAYOUT_CLUSTERS;
}

static void settings_sanitize(universe_settings *s)
{
    if ((unsigned)s->enc >= (unsigned)ENC_COUNT) s->enc = ENC_AUTO;
    if ((unsigned)s->nmode > (unsigned)SIZE_STRING_LENGTH) s->nmode = SIZE_STRING_LENGTH;
    if (s->fixed_n < 2 || s->fixed_n > MAT_MAX_N) s->fixed_n = 4;
    if ((unsigned)s->map > (unsigned)MAP_PACK) s->map = MAP_DIRECT;
    if (s->numfmt < GFX_NUMFMT_DEC || s->numfmt > GFX_NUMFMT_POLY) s->numfmt = GFX_NUMFMT_DEC;
    if ((unsigned)s->rule > (unsigned)RULE_INV_FROB) s->rule = RULE_INV;
    if ((unsigned)s->letters >= (unsigned)LET_COUNT) s->letters = LET_MOD26;
    if (s->planet_cap == 0) s->planet_cap = 200000;
    if (s->poly_planet_cap == 0) s->poly_planet_cap = 5000;
    if (s->sample_count == 0) s->sample_count = 64;
    if (s->min_word_len < 2) s->min_word_len = 2;
    if (s->min_word_len > DICT_MAXLEN_STATS) s->min_word_len = DICT_MAXLEN_STATS;
    if (s->lang_mask == 0) s->lang_mask = LANGMASK_ALL;
    if (s->shuffles > 1000) s->shuffles = 1000;
    if ((unsigned)s->device > (unsigned)BATCH_AUTO) s->device = BATCH_AUTO;
    if (s->max_q > UV_MAX_Q_LIMIT) s->max_q = UV_MAX_Q_LIMIT;
    if (!(s->heavy_seconds > 0.0)) s->heavy_seconds = 3.0;
    if ((unsigned)s->layout >= (unsigned)LAYOUT_COUNT) s->layout = LAYOUT_CLUSTERS;
}

/* ================================================================================================
 * primes and the walk index
 * ============================================================================================== */

static int sieve_primes(uint32_t limit, uint32_t **out, uint32_t *count)
{
    uint8_t *comp;
    uint32_t i, n = 0, *pr;
    *out = NULL;
    *count = 0;
    if (limit < 2) return GFX_OK;
    comp = (uint8_t *)calloc((size_t)limit + 1u, 1);
    if (!comp) return GFX_ERR_NOMEM;
    for (i = 2; (uint64_t)i * i <= limit; i++)
        if (!comp[i])
            for (uint64_t j = (uint64_t)i * i; j <= limit; j += i) comp[j] = 1;
    for (i = 2; i <= limit; i++)
        if (!comp[i]) n++;
    pr = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(n ? n : 1));
    if (!pr) {
        free(comp);
        return GFX_ERR_NOMEM;
    }
    n = 0;
    for (i = 2; i <= limit; i++)
        if (!comp[i]) pr[n++] = i;
    free(comp);
    *out = pr;
    *count = n;
    return GFX_OK;
}

/* logarithmic integral (asymptotic series, accurate to < 0.1 % for x >= 2^16) */
static double li_approx(double x)
{
    const double L = log(x);
    double term = 1.0, sum = 1.0;
    int k;
    for (k = 1; k < 60; k++) {
        const double nt = term * (double)k / L;
        if (nt >= term) break;
        term = nt;
        sum += term;
    }
    return x / L * sum;
}

/* walk index of a prime: its index in the sieve primes[0 .. nprimes), or an extrapolation beyond it */
static double walk_index_of(const uint32_t *primes, uint32_t nprimes, uint32_t p)
{
    uint32_t lo = 0, hi = nprimes;
    if (nprimes && p <= primes[nprimes - 1]) {
        while (lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2u;
            if (primes[mid] < p) lo = mid + 1u;
            else hi = mid;
        }
        return (double)lo;
    }
    if (!nprimes) return 0.0;
    {
        const double last = (double)primes[nprimes - 1];
        double ex = li_approx((double)p) - li_approx(last);
        if (!(ex > 1e-6)) ex = 1e-6;
        return (double)(nprimes - 1u) + ex;
    }
}

static double walk_index(const universe_jobs *J, uint32_t p) { return walk_index_of(J->primes, J->nprimes, p); }

/* ================================================================================================
 * galaxies: identity and appearance
 * ============================================================================================== */

static float galaxy_radius_of(double log2q)
{
    double r = 30.0 + 26.0 * log2q;
    if (!(r >= 30.0)) r = 30.0;
    if (r > 2000.0) r = 2000.0;
    return (float)r;
}

static void galaxy_init(galaxy *g, uint32_t index, uint32_t p, uint32_t k, double widx, bool custom)
{
    uint64_t q = 0, exact = 0;
    double lg = 0.0, sat;
    uint32_t h;
    memset(g, 0, sizeof *g);
    g->index = index;
    g->p = p;
    g->k = k;
    g->q = gfx_ipow_u64(p, k, &q) ? q : 0;
    g->log2q = (double)k * log2((double)p);
    if (k == 1) snprintf(g->name, sizeof g->name, "GF(%u)", p);
    else snprintf(g->name, sizeof g->name, "GF(%u^%u)", p, k);
    if (k == 1) {                              /* SPEC 1.2: one solar system, labelled x */
        g->irr_exact = 1;
        g->irr_exact_valid = true;
        g->irr_log10 = 0.0;
    } else {
        g->irr_exact_valid = poly_count_irreducible(p, k, &exact, &lg);
        g->irr_exact = g->irr_exact_valid ? exact : 0;
        g->irr_log10 = lg;
    }
    g->custom = custom;
    g->state = GS_IDLE;
    g->device_used = BATCH_CPU;
    g->radius = galaxy_radius_of(g->log2q);
    sat = 0.30 + 0.60 * (1.0 - exp(-((double)k - 1.0) / 3.0));
    uv_hsv_to_linear(frac01(widx * UV_PHI_CONJ), sat, 1.0, g->color);
    g->arms = k < 6 ? k : 6;
    h = uv_hash32(p * 0x9E3779B1u ^ uv_hash32(k * 0x85EBCA6Bu + 0x27D4EB2Fu));
    g->tilt[0] = (float)((uv_u01(uv_hash32(h ^ 0x01u)) - 0.5) * 2.4);   /* +-1.2 rad */
    g->tilt[1] = (float)(uv_u01(uv_hash32(h ^ 0x02u)) * UV_TAU);
    g->seed = uv_hash32(h ^ 0x03u) | 1u;
}

/* ================================================================================================
 * layout (SPEC 10): CLUSTERS (the default) and WHEEL - see the header comment
 * ============================================================================================== */

static double dist3(const double a[3], const double b[3])
{
    const double x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrt(x * x + y * y + z * z);
}

static double norm3(const double a[3]) { return sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

static double gal_required(double ra, double rb) { return (ra + rb) * UV_GAL_SEP + UV_GAL_GAP; }

/* the galaxy positions a placement reads and writes: galaxy i at base + i * stride bytes - the galaxies themselves
 * (universe_add_field), or a scratch array while a whole layout is computed */
typedef struct { double *base; size_t stride; } gpos;
static double *gpos_at(const gpos *V, uint32_t i) { return (double *)((char *)V->base + (size_t)i * V->stride); }

/* What a placement reads (layout review): one record per galaxy - the universe's own records (universe_jobs.lg) for a
 * synchronous placement, or a copy of them owned by the task of an asynchronous switch - and the sieve (shared with
 * the universe: only universe_destroy frees it, after waiting for the tasks). cancel / progress: the task's flags, NULL
 * otherwise. The values are the galaxies' own (radius is the same float), so both ways give bit-identical positions. */
typedef ulgal lgal;
typedef struct {
    const lgal     *g;
    uint32_t        ng, n_default;
    uint64_t        max_q;
    const uint32_t *primes;
    uint32_t        nprimes;
    volatile const int *cancel;
    volatile uint32_t  *progress;              /* galaxies placed so far */
} lay_in;

static bool lay_cancelled(const lay_in *X) { return X->cancel && gfx_atomic_load_int(X->cancel) != 0; }
static void lay_progress(const lay_in *X, uint32_t placed)
{
    if (X->progress) gfx_atomic_store_u32(X->progress, placed);
}

/* the record of galaxy gi in universe_jobs.lg (after galaxy_init) */
static void lay_record(universe *U, uint32_t gi)
{
    const galaxy *s = &U->g[gi];
    lgal *g = &U->jobs->lg[gi];
    g->p = s->p;
    g->k = s->k;
    g->radius = s->radius;
    g->custom = s->custom ? 1u : 0u;
}

/* the layout inputs of the galaxies [0, n) of U, reading the records g (U's own, or a copy) */
static void lay_inputs(const universe *U, uint32_t n, const lgal *g, lay_in *X)
{
    memset(X, 0, sizeof *X);
    X->g = g;
    X->ng = n;
    X->n_default = U->jobs->n_default;
    X->max_q = U->set.max_q;
    X->primes = U->jobs->primes;
    X->nprimes = U->jobs->nprimes;
}

/* worst overlap of a galaxy of radius r at c with the galaxies [0, n) (brute force) */
static double overlap_upto(const lay_in *X, const gpos *V, uint32_t n, const double c[3], double r)
{
    double worst = 0.0;
    uint32_t i;
    for (i = 0; i < n; i++) {
        const double need = gal_required(r, X->g[i].radius) - dist3(c, gpos_at(V, i));
        if (need > worst) worst = need;
    }
    return worst;
}

/* K(p): the default galaxies GF(p^k), k = 1 .. K, of a prime p <= max_q */
static uint32_t default_k(uint64_t maxq, uint32_t p)
{
    uint32_t K = 0;
    uint64_t q = p;
    while (q <= maxq && K < GF_MAX_K) {
        K++;
        q *= p;
    }
    return K;
}

/* ---- CLUSTERS: one cluster per characteristic (the original layout, restored as it was before polish-a) ---- */

static void cluster_axes(uint32_t p, double A[3], double B[3], double N[3])
{
    float t[2];
    const uint32_t h = uv_hash32(p ^ 0xC2B2AE35u);
    t[0] = (float)((uv_u01(uv_hash32(h ^ 0x11u)) - 0.5) * 1.4);
    t[1] = (float)(uv_u01(uv_hash32(h ^ 0x12u)) * UV_TAU);
    uv_disk_axes(t, A, B, N);
}

/* direction of walk index i (golden-angle azimuth, plastic-number polar sequence) */
static void walk_dir(double idx, double d[3])
{
    /* polar sequence plus a hashed jitter (+-0.12 in z, +-0.08 rad in azimuth) that hides the rows of the
     * Kronecker lattice (primes whose azimuths nearly coincide recur with Fibonacci gaps) */
    const uint32_t h = uv_hash32((uint32_t)idx * 0x9E3779B1u ^ 0x5bd1e995u);
    const double az = UV_TAU * frac01(idx * UV_PHI_CONJ) + (uv_u01(uv_hash32(h ^ 0x2Fu)) - 0.5) * 0.16;
    double z = 1.0 - 2.0 * frac01((idx + 0.5) * UV_PLASTIC_INV) + (uv_u01(h) - 0.5) * 0.24;
    double s;
    if (z > 1.0) z = 2.0 - z;
    if (z < -1.0) z = -2.0 - z;
    if (z > 1.0) z = 1.0;
    if (z < -1.0) z = -1.0;
    s = sqrt(fmax(0.0, 1.0 - z * z));
    d[0] = s * cos(az);
    d[1] = z;
    d[2] = s * sin(az);
}

/* offset of cluster member k (2 ..) at spiral radius rho */
static void member_offset(const double A[3], const double B[3], const double N[3], uint32_t k, double rho,
                          double o[3])
{
    const double th = (double)(k - 1u) * UV_GOLDEN_ANGLE;
    const double c = cos(th), s = sin(th), h = 0.12 * rho * sin(1.7 * (double)k);
    int i;
    for (i = 0; i < 3; i++) o[i] = rho * (c * A[i] + s * B[i]) + h * N[i];
}

/* in-cluster spiral for members k = 1..K (radii r[0..K-1]); returns the bounding radius */
static double cluster_layout(uint32_t p, uint32_t K, const float *r, double (*off)[3], double *rho_end)
{
    double A[3], B[3], N[3], rho = 0.0, bound = r[0];
    uint32_t k, j;
    cluster_axes(p, A, B, N);
    off[0][0] = off[0][1] = off[0][2] = 0.0;
    for (k = 2; k <= K; k++) {
        const double rk = r[k - 1];
        double o[3];
        if (rho < gal_required(r[0], rk)) rho = gal_required(r[0], rk);
        for (;;) {
            double worst = 0.0;
            member_offset(A, B, N, k, rho, o);
            for (j = 0; j + 1 < k; j++) {
                const double need = gal_required(rk, r[j]) - dist3(o, off[j]);
                if (need > worst) worst = need;
            }
            if (worst <= 0.0) break;
            rho += fmax(0.05 * rk, 0.5 * worst) + 1.0;
        }
        memcpy(off[k - 1], o, sizeof o);
        if (norm3(o) + rk > bound) bound = norm3(o) + rk;
    }
    if (rho_end) *rho_end = rho;
    return bound;
}

/* sorted (by distance from the origin) list of placed clusters, for the radial-window overlap test */
typedef struct {
    uint32_t *order;
    double   *R;
    uint32_t  n;
    double    bmax;
} radial_index;

static void radial_insert(radial_index *X, uint32_t ci, double R)
{
    uint32_t lo = 0, hi = X->n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (X->R[mid] < R) lo = mid + 1u;
        else hi = mid;
    }
    memmove(X->R + lo + 1, X->R + lo, sizeof(double) * (X->n - lo));
    memmove(X->order + lo + 1, X->order + lo, sizeof(uint32_t) * (X->n - lo));
    X->R[lo] = R;
    X->order[lo] = ci;
    X->n++;
}

/* The placed clusters for the overlap test of cluster_place (layout review). The original test scanned every placed
 * cluster within a radial window of (B + the largest bound) x 1.04 + 24: the p = 2 cluster made that window about
 * +-9,000 units wide, some 30,000 clusters per test at max_q 2^24, and placing 1,078,555 clusters took 10.4 s. Now
 * the clusters whose bound is at most T (T = the radius of a galaxy of q = max_q: every single-galaxy cluster) sit in a
 * uniform hash grid, and the bigger ones (the extension-field clusters of the small primes: 54 by default, 564 at
 * 2^24) in the radial index as before. Only clusters within (sum of bounds) x 1.04 + 24 can overlap, and both find
 * every one of those, so the worst overlap - and every position - is bit-identical to the original's (checked against
 * the verbatim old code from max_q 4 to 2^24); 2^24 takes 0.9 s. */
typedef struct {
    radial_index big;             /* clusters with bound > T, by distance from the origin */
    uint32_t *head, *next;        /* grid: head[bucket] -> cluster, next[cluster] */
    int32_t  *cell;               /* 3 per cluster: its grid cell */
    uint32_t  nb;
    double    cs, T;
} cl_index;

static uint32_t cl_bucket(const cl_index *X, int32_t x, int32_t y, int32_t z)
{
    uint32_t h = uv_hash32((uint32_t)x * 0x9E3779B1u ^ uv_hash32((uint32_t)y * 0x85EBCA77u ^ uv_hash32((uint32_t)z + 0x27D4EB2Fu)));
    return h & (X->nb - 1u);
}

static void cl_index_add(cl_index *X, const ucluster *cl, uint32_t ci)
{
    int32_t o[3];
    uint32_t b;
    int t;
    if (cl[ci].bound > X->T) {
        radial_insert(&X->big, ci, norm3(cl[ci].c));
        if (cl[ci].bound > X->big.bmax) X->big.bmax = cl[ci].bound;
        return;
    }
    for (t = 0; t < 3; t++) o[t] = (int32_t)floor(cl[ci].c[t] / X->cs);
    b = cl_bucket(X, o[0], o[1], o[2]);
    memcpy(X->cell + 3u * (size_t)ci, o, sizeof o);
    X->next[ci] = X->head[b];
    X->head[b] = ci;
}

/* place cluster ci (bound B) along its walk direction, pushed outward until it clears every placed cluster: returns
 * the centre */
static void cluster_place(const ucluster *cl, const cl_index *X, uint32_t ci, double B, double c[3])
{
    double d[3], R = UV_CLUSTER_SCALE * sqrt(cl[ci].idx);
    walk_dir(cl[ci].idx, d);
    for (;;) {
        double worst = 0.0, rq;
        int32_t lo[3], hi[3], x, y, z;
        int i;
        for (i = 0; i < 3; i++) c[i] = R * d[i];
        if (X->big.n) {                                    /* the big clusters: the original radial window */
            const double w = (B + X->big.bmax) * UV_CL_SEP + UV_CL_GAP;
            uint32_t a = 0, e = X->big.n, t;
            while (a < e) {
                const uint32_t mid = a + (e - a) / 2u;
                if (X->big.R[mid] < R - w) a = mid + 1u;
                else e = mid;
            }
            for (t = a; t < X->big.n && X->big.R[t] <= R + w; t++) {
                const ucluster *o = &cl[X->big.order[t]];
                const double need = (B + o->bound) * UV_CL_SEP + UV_CL_GAP - dist3(c, o->c);
                if (need > worst) worst = need;
            }
        }
        rq = (B + X->T) * UV_CL_SEP + UV_CL_GAP + 1.0;     /* the others: the grid cells within reach */
        for (i = 0; i < 3; i++) {
            lo[i] = (int32_t)floor((c[i] - rq) / X->cs);
            hi[i] = (int32_t)floor((c[i] + rq) / X->cs);
        }
        for (x = lo[0]; x <= hi[0]; x++)
            for (y = lo[1]; y <= hi[1]; y++)
                for (z = lo[2]; z <= hi[2]; z++) {
                    uint32_t j = X->head[cl_bucket(X, x, y, z)];
                    for (; j != UINT32_MAX; j = X->next[j]) {
                        const int32_t *cj = X->cell + 3u * (size_t)j;
                        double need;
                        if (cj[0] != x || cj[1] != y || cj[2] != z) continue;   /* another cell in the same bucket */
                        need = (B + cl[j].bound) * UV_CL_SEP + UV_CL_GAP - dist3(c, cl[j].c);
                        if (need > worst) worst = need;
                    }
                }
        if (worst <= 0.0) return;
        R += worst + 1.0;
    }
}

static int find_cluster(const ucluster *cl, uint32_t ncl, uint32_t p)
{
    uint32_t lo = 0, hi = ncl, i;
    /* the default clusters are sorted by p; added ones are appended */
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (cl[mid].p < p) lo = mid + 1u;
        else hi = mid;
    }
    if (lo < ncl && cl[lo].p == p) return (int)lo;
    for (i = 0; i < ncl; i++)
        if (cl[i].p == p) return (int)i;
    return -1;
}

/* the position of added galaxy gi (the galaxies [0, gi) are placed) in the CLUSTERS layout, written to V: it continues
 * the outward spiral of its characteristic's cluster, or starts a new cluster in the walk direction of p; then it
 * moves outward until it clears every galaxy placed before it. Updates the cluster table (*pcl, *pncl, *pcap; it may
 * grow). universe_add_field and the switch to CLUSTERS both use it, so both give the same position. GFX_OK, or
 * GFX_ERR_NOMEM / GFX_ERR_CANCELLED (X->cancel was set: V is then incomplete). */
static int cluster_add(const lay_in *X, ucluster **pcl, uint32_t *pncl, uint32_t *pcap, const gpos *V, uint32_t gi)
{
    const lgal *g = &X->g[gi];
    const uint32_t p = g->p, k = g->k;
    const double r = (double)g->radius;
    const int ci = find_cluster(*pcl, *pncl, p);
    double c[3];
    uint32_t i;
    if (ci >= 0) {
        /* continue the cluster's outward spiral: start beyond its members, then move out until clear */
        double A[3], B[3], N[3], rho = 0.0, o[3];
        ucluster *cl = &(*pcl)[ci];
        cluster_axes(p, A, B, N);
        for (i = 0; i < gi; i++)
            if (X->g[i].p == p) {
                const double e = dist3(gpos_at(V, i), cl->c) + (double)X->g[i].radius;
                if (e > rho) rho = e;
            }
        rho += r * UV_GAL_SEP + UV_GAL_GAP;
        for (;;) {
            double worst;
            int t;
            member_offset(A, B, N, k, rho, o);
            for (t = 0; t < 3; t++) c[t] = cl->c[t] + o[t];
            worst = overlap_upto(X, V, gi, c, r);
            if (worst <= 0.0) break;
            if (lay_cancelled(X)) return GFX_ERR_CANCELLED;
            rho += fmax(0.05 * r, 0.5 * worst) + 1.0;
        }
        if (norm3(o) + r > cl->bound) cl->bound = norm3(o) + r;
    } else {
        /* a new characteristic: a new cluster in the walk direction of p, at its walk radius but never farther out
         * than just beyond the current edge (a prime far above max_q must not blow up the universe's extent) */
        const double widx = walk_index_of(X->primes, X->nprimes, p);
        double d[3], R = UV_CLUSTER_SCALE * sqrt(widx), edge = 0.0;
        ucluster *cl;
        for (i = 0; i < *pncl; i++) {
            const double e = norm3((*pcl)[i].c) + (*pcl)[i].bound;
            if (e > edge) edge = e;
        }
        if (R > edge + r * UV_GAL_SEP + UV_CL_GAP) R = edge + r * UV_GAL_SEP + UV_CL_GAP;
        if (*pncl == *pcap) {
            const uint32_t nc = *pcap ? *pcap * 2u : 16u;
            ucluster *ncls = (ucluster *)realloc(*pcl, sizeof(ucluster) * nc);
            if (!ncls) return GFX_ERR_NOMEM;
            *pcl = ncls;
            *pcap = nc;
        }
        walk_dir(widx, d);
        for (;;) {
            double worst;
            int t;
            for (t = 0; t < 3; t++) c[t] = R * d[t];
            worst = overlap_upto(X, V, gi, c, r);
            if (worst <= 0.0) break;
            if (lay_cancelled(X)) return GFX_ERR_CANCELLED;
            R += worst + 1.0;
        }
        cl = &(*pcl)[(*pncl)++];
        memset(cl, 0, sizeof *cl);
        cl->p = p;
        cl->idx = widx;
        memcpy(cl->c, c, sizeof c);
        cl->bound = r;
    }
    memcpy(gpos_at(V, gi), c, sizeof c);
    return GFX_OK;
}

/* the whole CLUSTERS layout into V: the default clusters (sorted by p; their members are galaxies [0 .. n_default) in
 * build_galaxies' order, which is checked), then the added fields in the order they were added. The new cluster table
 * goes to *out_cl / *out_ncl / *out_cap (the caller owns it) on success. */
static int layout_clusters(const lay_in *X, const gpos *V, ucluster **out_cl, uint32_t *out_ncl, uint32_t *out_cap)
{
    const uint64_t maxq = X->max_q;
    uint32_t i, ndcl = 0, ncl, cap, gi = 0;
    cl_index CX;
    ucluster *cl;
    float r[64];
    double off[64][3];
    int rc = GFX_OK;

    memset(&CX, 0, sizeof CX);
    for (i = 0; i < X->nprimes && X->primes[i] <= maxq; i++) ndcl++;
    cap = ndcl + 16u + (X->ng > X->n_default ? X->ng - X->n_default : 0u);
    cl = (ucluster *)calloc(cap, sizeof(ucluster));
    CX.big.order = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(ndcl + 1u));
    CX.big.R = (double *)malloc(sizeof(double) * (size_t)(ndcl + 1u));
    CX.nb = 1024;
    while (CX.nb < 2u * ndcl && CX.nb < (1u << 24)) CX.nb *= 2u;
    CX.head = (uint32_t *)malloc(sizeof(uint32_t) * CX.nb);
    CX.next = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(ndcl + 1u));
    CX.cell = (int32_t *)malloc(sizeof(int32_t) * 3u * (size_t)(ndcl + 1u));
    if (!cl || !CX.big.order || !CX.big.R || !CX.head || !CX.next || !CX.cell) {
        rc = GFX_ERR_NOMEM;
        goto out;
    }
    memset(CX.head, 0xFF, sizeof(uint32_t) * CX.nb);
    CX.T = (double)galaxy_radius_of(log2((double)(maxq > 2u ? maxq : 2u)));   /* >= every single-galaxy bound */
    CX.cs = 2.0 * CX.T * UV_CL_SEP + UV_CL_GAP + 1.0;
    for (i = 0; i < ndcl; i++) {
        const uint32_t p = X->primes[i], K = default_k(maxq, p);
        uint32_t k;
        ucluster *c = &cl[i];
        if (K < 1u || K > 64u || K > X->ng - gi) {
            rc = GFX_ERR_ARG;
            goto out;
        }
        for (k = 1; k <= K; k++) {
            const lgal *g = &X->g[gi + k - 1u];
            if (g->p != p || g->k != k || g->custom) {
                rc = GFX_ERR_ARG;
                goto out;
            }
            r[k - 1] = g->radius;
        }
        c->p = p;
        c->idx = (double)i;
        c->bound = cluster_layout(p, K, r, off, NULL);
        cluster_place(cl, &CX, i, c->bound, c->c);
        cl_index_add(&CX, cl, i);
        for (k = 1; k <= K; k++) {
            double *o = gpos_at(V, gi + k - 1u);
            int t;
            for (t = 0; t < 3; t++) o[t] = c->c[t] + off[k - 1][t];
        }
        gi += K;
        if ((i & 1023u) == 1023u) {
            if (lay_cancelled(X)) {
                rc = GFX_ERR_CANCELLED;
                goto out;
            }
            lay_progress(X, gi);
        }
    }
    ncl = ndcl;
    for (; gi < X->ng; gi++) {
        if (!X->g[gi].custom) {
            rc = GFX_ERR_ARG;
            goto out;
        }
        rc = cluster_add(X, &cl, &ncl, &cap, V, gi);
        if (rc != GFX_OK) goto out;
        lay_progress(X, gi + 1u);
    }
    *out_cl = cl;
    *out_ncl = ncl;
    *out_cap = cap;
    cl = NULL;
out:
    free(cl);
    free(CX.big.order);
    free(CX.big.R);
    free(CX.head);
    free(CX.next);
    free(CX.cell);
    return rc;
}

/* ---- WHEEL (polish-a): direction by the characteristic, distance by log q (see the header comment) ---- */

/* the rim: ln of the largest field of the default universe (at least 2^16) */
static double layout_rim(uint64_t max_q)
{
    const double mq = (double)(max_q > 65536u ? max_q : 65536u);
    return log(mq);
}

/* units per natural-log unit of q (layout review): UV_LAYOUT_SCALE up to max_q = 65,536 (so every universe up to the
 * default one is placed exactly as before); a larger one scales it by the cube root of max_q / 65,536. The rim then
 * holds its prime fields about as densely as the default rim does (their number per ln unit grows like max_q / ln
 * max_q, the volume of a shell of the thick disk like scale^3 ln^2 max_q, a galaxy's like ln^3 max_q), instead of
 * piling them up in an ever thicker crust that every galaxy had to be pushed through in steps of ~20 units: with 2400
 * at every size, packing max_q = 2^18 took 2.4 s, 2^19 31 s, 2^20 about 150 s and 2^24 more than 15 minutes; scaled,
 * 2^20 takes about 0.14 s and 2^24 (1,078,555 galaxies) 1.8 s alone, 2.5 s on a worker while the app draws frames.
 * Distances stay proportional to ln q. */
static double layout_scale(uint64_t max_q)
{
    if (max_q <= 65536u) return UV_LAYOUT_SCALE;
    return UV_LAYOUT_SCALE * cbrt((double)max_q / 65536.0);
}

/* distance from the centre in ln units: ln q up to the rim, log-compressed beyond it (added huge fields such as
 * GF(3301^40), ln q = 324, stay within a few rim radii instead of 30) */
static double layout_rho(double lnq, double rim)
{
    if (!(lnq > 0.0)) return 0.0;
    return lnq <= rim ? lnq : rim * (1.0 + log(lnq / rim));
}

/* direction of the ray of walk index idx (prime index of p): azimuth = the hue-wheel angle of p, elevation =
 * UV_LAYOUT_ELEV times a plastic-number sequence in [-1, 1] (a thick disk); dbeta / dth: the small offsets of the
 * overlap search */
static void layout_dir(double idx, double dbeta, double dth, double d[3])
{
    const double th = UV_TAU * frac01(idx * UV_PHI_CONJ) + dth;
    const double e = 1.0 - 2.0 * frac01((idx + 0.5) * UV_PLASTIC_INV);
    const double b = UV_LAYOUT_ELEV * e + dbeta;
    d[0] = cos(b) * cos(th);
    d[1] = sin(b);
    d[2] = cos(b) * sin(th);
}

/* spatial hash of placed galaxies (cell = the largest clearance): chained lists in arrays */
typedef struct {
    uint32_t *head, *next, *key_ix;   /* head[bucket] -> galaxy, next[galaxy]; key_ix: bucket of each galaxy */
    int32_t  *cell;                   /* 3 ints per galaxy: its cell */
    uint32_t  nb, n;
    double    cs;
} lgrid;

static uint32_t lgrid_bucket(const lgrid *G, int32_t x, int32_t y, int32_t z)
{
    uint32_t h = uv_hash32((uint32_t)x * 0x9E3779B1u ^ uv_hash32((uint32_t)y * 0x85EBCA77u ^ uv_hash32((uint32_t)z + 0x27D4EB2Fu)));
    return h & (G->nb - 1u);
}

static bool lgrid_init(lgrid *G, uint32_t cap, double cell)
{
    memset(G, 0, sizeof *G);
    G->nb = 1024;
    while (G->nb < 2u * cap && G->nb < (1u << 24)) G->nb *= 2u;
    G->head = (uint32_t *)malloc(sizeof(uint32_t) * G->nb);
    G->next = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(cap ? cap : 1u));
    G->key_ix = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(cap ? cap : 1u));
    G->cell = (int32_t *)malloc(sizeof(int32_t) * 3u * (size_t)(cap ? cap : 1u));
    G->cs = cell > 1.0 ? cell : 1.0;
    if (!G->head || !G->next || !G->key_ix || !G->cell) return false;
    memset(G->head, 0xFF, sizeof(uint32_t) * G->nb);
    return true;
}

static void lgrid_free(lgrid *G)
{
    free(G->head);
    free(G->next);
    free(G->key_ix);
    free(G->cell);
    memset(G, 0, sizeof *G);
}

static void lgrid_cell(const lgrid *G, const double c[3], int32_t o[3])
{
    int t;
    for (t = 0; t < 3; t++) o[t] = (int32_t)floor(c[t] / G->cs);
}

static void lgrid_add(lgrid *G, uint32_t gi, const double c[3])
{
    int32_t o[3];
    uint32_t b;
    lgrid_cell(G, c, o);
    b = lgrid_bucket(G, o[0], o[1], o[2]);
    memcpy(G->cell + 3u * (size_t)gi, o, sizeof o);
    G->next[gi] = G->head[b];
    G->head[b] = gi;
    G->key_ix[gi] = b;
    G->n++;
}

/* worst overlap of a galaxy of radius r at c with the galaxies in the grid (neighbouring cells; positions in V) */
static double lgrid_overlap(const lgrid *G, const lgal *gal, const gpos *V, const double c[3], double r)
{
    int32_t o[3], dx, dy, dz;
    double worst = 0.0;
    lgrid_cell(G, c, o);
    for (dx = -1; dx <= 1; dx++)
        for (dy = -1; dy <= 1; dy++)
            for (dz = -1; dz <= 1; dz++) {
                const int32_t x = o[0] + dx, y = o[1] + dy, z = o[2] + dz;
                uint32_t j = G->head[lgrid_bucket(G, x, y, z)];
                for (; j != UINT32_MAX; j = G->next[j]) {
                    const int32_t *cj = G->cell + 3u * (size_t)j;
                    double need;
                    if (cj[0] != x || cj[1] != y || cj[2] != z) continue;   /* another cell in the same bucket */
                    need = gal_required(r, gal[j].radius) - dist3(c, gpos_at(V, j));
                    if (need > worst) worst = need;
                }
            }
    return worst;
}

/* the position of a galaxy: on its ray at distance scale rho; when it would overlap a placed galaxy, its elevation and
 * azimuth move a little (the distance stays exact), and only if no such spot is clear the distance grows.
 * overlap(c, r) returns the worst overlap with the galaxies placed so far. Deterministic. A set *cancel ends it early
 * (the position is then meaningless; the caller discards the layout). */
typedef double (*overlap_fn)(const void *ctx, const double c[3], double r);

static void layout_place(double idx, double lnq, double rim, double scale, double r, overlap_fn ov, const void *ctx,
                         volatile const int *cancel, double c[3])
{
    const double rho = layout_rho(lnq, rim);
    double dist = scale * rho;
    int attempt, j, t;
    for (attempt = 0; attempt < 4000; attempt++) {
        for (j = 0; j < 13; j++) {
            const double db = j == 0 ? 0.0 : UV_LAYOUT_STEP_B * (double)((j + 1) / 2) * ((j & 1) ? 1.0 : -1.0);
            for (t = 0; t < 3; t++) {
                const double dt = t == 0 ? 0.0 : (t == 1 ? UV_LAYOUT_STEP_T : -UV_LAYOUT_STEP_T);
                double d[3];
                int u;
                layout_dir(idx, db, dt, d);
                for (u = 0; u < 3; u++) c[u] = dist * d[u];
                if (ov(ctx, c, r) <= 0.0) return;
            }
        }
        dist += 0.02 * r + 10.0;
        if (cancel && gfx_atomic_load_int(cancel)) return;
    }
    /* not reached in practice (4000 pushes of >= 10 units); keep the last candidate */
}

typedef struct { const lgrid *G; const lgal *gal; const gpos *V; } lgrid_ctx;
static double lgrid_overlap_cb(const void *ctx, const double c[3], double r)
{
    const lgrid_ctx *X = (const lgrid_ctx *)ctx;
    return lgrid_overlap(X->G, X->gal, X->V, c, r);
}

typedef struct { const lay_in *X; const gpos *V; uint32_t n; } upto_ctx;
static double overlap_upto_cb(const void *ctx, const double c[3], double r)
{
    const upto_ctx *C = (const upto_ctx *)ctx;
    return overlap_upto(C->X, C->V, C->n, c, r);
}

/* the position of added galaxy gi in the WHEEL layout, written to V: on the ray of p at distance log q (log-compressed
 * beyond the rim), clear of every galaxy placed before it (brute force) */
static void wheel_add(const lay_in *X, const gpos *V, uint32_t gi)
{
    const lgal *g = &X->g[gi];
    upto_ctx C;
    C.X = X;
    C.V = V;
    C.n = gi;
    layout_place(walk_index_of(X->primes, X->nprimes, g->p), (double)g->k * log((double)g->p), layout_rim(X->max_q),
                 layout_scale(X->max_q), (double)g->radius, overlap_upto_cb, &C, X->cancel, gpos_at(V, gi));
}

/* the whole WHEEL layout into V: the default galaxies on the rays of their characteristics (spatial-hash overlap test;
 * galaxies [0 .. n_default) in build_galaxies' order, which is checked), then the added fields in the order they were
 * added */
static int layout_wheel(const lay_in *X, const gpos *V)
{
    const uint64_t maxq = X->max_q;
    const double rim = layout_rim(maxq), scale = layout_scale(maxq);
    uint32_t i, ng = 0, np = 0, gi = 0;
    double rmax = 30.0;
    lgrid G;
    lgrid_ctx C;
    int rc = GFX_OK;

    memset(&G, 0, sizeof G);
    for (i = 0; i < X->nprimes && X->primes[i] <= maxq; i++) {
        uint64_t q = X->primes[i], qlast = q;
        np++;
        while (q <= maxq) {
            ng++;
            qlast = q;
            q *= X->primes[i];
        }
        if ((double)galaxy_radius_of(log2((double)qlast)) > rmax) rmax = (double)galaxy_radius_of(log2((double)qlast));
    }
    if (ng > X->ng) {
        rc = GFX_ERR_ARG;
        goto out;
    }
    if (!lgrid_init(&G, ng, gal_required(rmax, rmax))) {
        rc = GFX_ERR_NOMEM;
        goto out;
    }
    C.G = &G;
    C.gal = X->g;
    C.V = V;
    for (i = 0; i < np; i++) {
        const uint32_t p = X->primes[i];
        uint32_t k;
        uint64_t q = p;
        for (k = 1; q <= maxq && k <= GF_MAX_K; k++, q *= p) {
            const lgal *g = &X->g[gi];
            double *c;
            if (gi >= ng || g->p != p || g->k != k || g->custom) {
                rc = GFX_ERR_ARG;
                goto out;
            }
            c = gpos_at(V, gi);
            layout_place((double)i, (double)k * log((double)p), rim, scale, (double)g->radius, lgrid_overlap_cb, &C,
                         X->cancel, c);
            lgrid_add(&G, gi, c);
            gi++;
        }
        if ((i & 1023u) == 1023u) {
            if (lay_cancelled(X)) {
                rc = GFX_ERR_CANCELLED;
                goto out;
            }
            lay_progress(X, gi);
        }
    }
    for (; gi < X->ng; gi++) {
        if (!X->g[gi].custom) {
            rc = GFX_ERR_ARG;
            goto out;
        }
        wheel_add(X, V, gi);
        if (lay_cancelled(X)) {
            rc = GFX_ERR_CANCELLED;
            goto out;
        }
        lay_progress(X, gi + 1u);
    }
out:
    lgrid_free(&G);
    return rc;
}

/* the whole layout L of X's galaxies into P (X->ng entries), the universe radius it gives (max over galaxies of
 * |pos| + radius, at least 1) and its extents ext[3] (universe.layout_core_extent, layout_default_extent,
 * layout_default_rmax); for CLUSTERS also the new cluster table (*cl, owned by the caller; NULL for WHEEL) */
static int layout_compute(const lay_in *X, galaxy_layout L, double (*P)[3], double *radius, double ext[3],
                          ucluster **cl, uint32_t *ncl, uint32_t *clcap)
{
    gpos V;
    uint32_t i;
    double R = 1.0, core = 0.0, all = 0.0, rmax = 0.0;
    int rc;
    *cl = NULL;
    *ncl = *clcap = 0;
    V.base = &P[0][0];
    V.stride = sizeof *P;
    rc = L == LAYOUT_CLUSTERS ? layout_clusters(X, &V, cl, ncl, clcap) : layout_wheel(X, &V);
    if (rc != GFX_OK) return rc;
    for (i = 0; i < X->ng; i++) {
        const double e = norm3(P[i]) + (double)X->g[i].radius;
        if (e > R) R = e;
        if (X->g[i].custom) continue;
        if ((double)X->g[i].radius > rmax) rmax = (double)X->g[i].radius;
        if (e > all && isfinite(e)) all = e;
        if (X->g[i].k >= 2 && e > core && isfinite(e)) core = e;
    }
    *radius = R;
    ext[0] = core;
    ext[1] = all;
    ext[2] = rmax;
    return GFX_OK;
}

const char *universe_layout_name(galaxy_layout L) { return L == LAYOUT_WHEEL ? "wheel" : "clusters"; }

/* ---- switching (layout review): install, cache of the other layout, the asynchronous task ---- */

/* exchange the galaxies' positions with P's in one pass (afterwards P holds the positions that were active) */
static void lay_swap_in(universe *U, double (*P)[3])
{
    uint32_t i;
    for (i = 0; i < U->ng; i++) {
        double t[3];
        memcpy(t, U->g[i].pos, sizeof t);
        memcpy(U->g[i].pos, P[i], sizeof t);
        memcpy(P[i], t, sizeof t);
    }
}

static void lay_ext_get(const universe *U, double e[3])
{
    e[0] = U->layout_core_extent;
    e[1] = U->layout_default_extent;
    e[2] = U->layout_default_rmax;
}

static void lay_ext_set(universe *U, const double e[3])
{
    U->layout_core_extent = e[0];
    U->layout_default_extent = e[1];
    U->layout_default_rmax = e[2];
}

/* make P (the positions of layout L for all galaxies; universe radius `radius`, extents ext) the active layout. The
 * positions it replaces become the cached other layout (in P's array) when they were a placed, different layout.
 * Takes P and, for CLUSTERS, the cluster table cl. (An asynchronous switch hands the arrays this replaces - a stale
 * cache, the old cluster table - to its task, which frees them on the worker: tens of MB for a million galaxies.) */
static void lay_install(universe *U, galaxy_layout L, double (*P)[3], double radius, const double ext[3], ucluster *cl,
                        uint32_t ncl, uint32_t clcap)
{
    universe_jobs *J = U->jobs;
    const galaxy_layout L0 = U->set.layout;
    const double r0 = U->radius;
    double e0[3];
    lay_ext_get(U, e0);
    lay_swap_in(U, P);
    if (J->placed && L0 != L) {
        free(J->alt_pos);
        J->alt_pos = P;
        J->alt_ng = U->ng;
        J->alt_gen = J->lay_gen;
        J->alt_radius = r0;
        memcpy(J->alt_ext, e0, sizeof e0);
        J->alt_layout = L0;
        J->alt_valid = true;
    } else {
        free(P);                                   /* the first placement, or the same layout again (same positions) */
    }
    if (L == LAYOUT_CLUSTERS && cl) {
        free(J->cl);
        J->cl = cl;
        J->ncl = ncl;
        J->clcap = clcap;
    } else {
        free(cl);
    }
    U->set.layout = L;
    U->radius = radius;
    lay_ext_set(U, ext);
    U->layout_version++;
    J->placed = true;
}

/* the cached positions of layout L can be installed: computed by an earlier switch, and no field was added since */
static bool lay_alt_ok(const universe *U, galaxy_layout L)
{
    const universe_jobs *J = U->jobs;
    return J->alt_valid && J->alt_pos && J->alt_layout == L && J->alt_gen == J->lay_gen && J->alt_ng == U->ng;
}

/* switch to the cached layout: a swap of positions (the cluster table belongs to the CLUSTERS positions of this
 * generation either way: it was built with them and no field was added since) */
static void lay_install_alt(universe *U)
{
    universe_jobs *J = U->jobs;
    const galaxy_layout L0 = U->set.layout;
    const double r0 = U->radius;
    double e0[3];
    lay_ext_get(U, e0);
    lay_swap_in(U, J->alt_pos);
    U->set.layout = J->alt_layout;
    U->radius = J->alt_radius;
    lay_ext_set(U, J->alt_ext);
    J->alt_layout = L0;
    J->alt_radius = r0;
    memcpy(J->alt_ext, e0, sizeof e0);
    U->layout_version++;
}

struct ulay_task {
    gfx_task *task;
    galaxy_layout L;
    uint32_t  gen, ng;            /* J->lay_gen and U->ng at the snapshot */
    lgal     *gal;                /* the snapshot (owned) */
    lay_in    in;                 /* reads gal and the universe's sieve */
    double  (*P)[3];              /* result: ng positions */
    double    radius, ext[3];
    ucluster *cl;                 /* result (CLUSTERS): the cluster table */
    uint32_t  ncl, clcap;
    int       rc;
    double    ms;                 /* placing (worker) */
    double    main_ms;            /* the snapshot (main thread) */
    void     *trash[2];           /* arrays the switch replaces (a stale cache, the old cluster table): freed here */
    volatile int cancel;
    volatile uint32_t progress;   /* galaxies placed */
    ulay_task *next;              /* J->lay_dead */
};

static void lay_task_fn(void *arg)
{
    ulay_task *T = (ulay_task *)arg;
    const double t0 = gfx_now();
    free(T->trash[0]);
    free(T->trash[1]);
    T->trash[0] = T->trash[1] = NULL;
    T->P = (double (*)[3])malloc(sizeof *T->P * (size_t)(T->ng ? T->ng : 1u));
    T->rc = T->P ? layout_compute(&T->in, T->L, T->P, &T->radius, T->ext, &T->cl, &T->ncl, &T->clcap) : GFX_ERR_NOMEM;
    free(T->gal);                                  /* the snapshot is not needed any more */
    T->gal = NULL;
    T->ms = (gfx_now() - t0) * 1000.0;
}

/* free a task (waits for it if it still runs) */
static void lay_task_free(ulay_task *T)
{
    if (!T) return;
    if (T->task) {
        gfx_task_wait(T->task);
        gfx_task_release(T->task);
    }
    free(T->trash[0]);
    free(T->trash[1]);
    free(T->gal);
    free(T->P);
    free(T->cl);
    free(T);
}

/* the pending switch, if any, is cancelled: it stops at its next check and universe_poll frees it */
static void lay_drop(universe *U)
{
    universe_jobs *J = U->jobs;
    ulay_task *T = J ? J->lay : NULL;
    if (!T) return;
    gfx_atomic_store_int(&T->cancel, 1);
    T->next = J->lay_dead;
    J->lay_dead = T;
    J->lay = NULL;
    U->layout_rc = GFX_ERR_CANCELLED;
}

/* free the cancelled tasks that have stopped (wait: all of them) */
static void lay_reap(universe *U, bool wait)
{
    ulay_task **pp = &U->jobs->lay_dead;
    while (*pp) {
        ulay_task *T = *pp;
        if (!wait && T->task && !gfx_task_done(T->task)) {
            pp = &T->next;
            continue;
        }
        *pp = T->next;
        lay_task_free(T);
    }
}

/* bumps whenever a job (job_start) or a layout placement (lay_start) starts: see bench_rate (crit-perf-02) */
static volatile uint32_t g_job_epoch;

/* start placing layout L on the pool (main thread: only the snapshot, one copy of 16 bytes per galaxy) */
static int lay_start(universe *U, galaxy_layout L)
{
    universe_jobs *J = U->jobs;
    const double t0 = gfx_now();
    ulay_task *T = (ulay_task *)calloc(1, sizeof *T);
    if (!T) return GFX_ERR_NOMEM;
    T->L = L;
    T->gen = J->lay_gen;
    T->ng = U->ng;
    T->gal = (lgal *)malloc(sizeof *T->gal * (size_t)(U->ng ? U->ng : 1u));
    if (!T->gal) {
        free(T);
        return GFX_ERR_NOMEM;
    }
    memcpy(T->gal, J->lg, sizeof *T->gal * (size_t)U->ng);
    lay_inputs(U, U->ng, T->gal, &T->in);
    T->in.cancel = &T->cancel;
    T->in.progress = &T->progress;
    /* what this switch will replace goes to the worker to be freed: the cached positions (they cannot be valid for
       L, or universe_request_layout would have swapped them in) and, for CLUSTERS, the cluster table of positions
       that are not shown (the task builds a new one; nothing reads it meanwhile: fields are added to the shown layout) */
    {
        void *stale_alt = lay_alt_ok(U, L) ? NULL : (void *)J->alt_pos;
        void *stale_cl = (L == LAYOUT_CLUSTERS && U->set.layout != LAYOUT_CLUSTERS) ? (void *)J->cl : NULL;
        T->trash[0] = stale_alt;                   /* set before the task can run: it frees them first thing */
        T->trash[1] = stale_cl;
        gfx_atomic_inc_u32(&g_job_epoch);       /* a throughput measurement running now shares the cores (bench_rate) */
        T->task = gfx_task_submit(U->pool, lay_task_fn, T);
        if (!T->task) {
            free(T->gal);
            free(T);
            return GFX_ERR_NOMEM;                  /* (the arrays stay where they were) */
        }
        if (stale_alt) {
            J->alt_pos = NULL;
            J->alt_valid = false;
        }
        if (stale_cl) {
            J->cl = NULL;
            J->ncl = J->clcap = 0;
        }
    }
    T->main_ms = (gfx_now() - t0) * 1000.0;
    J->lay = T;
    return GFX_OK;
}

/* universe_poll: install a finished switch (main thread: one pass over the galaxies) */
static void lay_poll(universe *U)
{
    universe_jobs *J = U->jobs;
    ulay_task *T = J->lay;
    if (J->lay_dead) lay_reap(U, false);
    if (!T || !gfx_task_done(T->task)) return;
    J->lay = NULL;
    gfx_task_release(T->task);
    T->task = NULL;
    if (T->rc == GFX_OK && (T->gen != J->lay_gen || T->ng != U->ng)) {
        /* placed without a field added meanwhile (universe_add_field restarts the task, so this is a safety net) */
        const galaxy_layout L = T->L;
        lay_task_free(T);
        U->layout_rc = lay_start(U, L);
        return;
    }
    if (T->rc == GFX_OK) {
        const double t0 = gfx_now();
        lay_install(U, T->L, T->P, T->radius, T->ext, T->cl, T->ncl, T->clcap);
        T->P = NULL;
        T->cl = NULL;
        U->layout_task_ms = T->ms;
        U->layout_main_ms = T->main_ms + (gfx_now() - t0) * 1000.0;
    }
    U->layout_rc = T->rc;
    lay_task_free(T);
}

int universe_set_layout(universe *U, galaxy_layout L)
{
    double (*P)[3];
    lay_in X;
    ucluster *cl = NULL;
    uint32_t ncl = 0, clcap = 0;
    double radius = 1.0, ext[3] = { 0.0, 0.0, 0.0 }, t0, t1;
    int rc;
    if (!U || !U->jobs || (!U->g && U->ng) || (U->ng && !U->jobs->lg) || (unsigned)L >= (unsigned)LAYOUT_COUNT)
        return GFX_ERR_ARG;
    t0 = gfx_now();
    lay_drop(U);                                   /* this switch replaces a pending asynchronous one */
    /* computed into a scratch array and installed only when complete: a failure changes nothing */
    lay_inputs(U, U->ng, U->jobs->lg, &X);
    P = (double (*)[3])malloc(sizeof *P * (size_t)(U->ng ? U->ng : 1u));
    if (!P) return GFX_ERR_NOMEM;
    rc = layout_compute(&X, L, P, &radius, ext, &cl, &ncl, &clcap);
    if (rc != GFX_OK) {
        free(P);
        free(cl);
        return rc;
    }
    t1 = gfx_now();
    lay_install(U, L, P, radius, ext, cl, ncl, clcap);
    U->layout_task_ms = (t1 - t0) * 1000.0;
    U->layout_main_ms = (gfx_now() - t0) * 1000.0;
    return GFX_OK;
}

int universe_request_layout(universe *U, galaxy_layout L)
{
    universe_jobs *J;
    int rc;
    if (!U || !U->jobs || !U->pool || (!U->g && U->ng) || (unsigned)L >= (unsigned)LAYOUT_COUNT) return GFX_ERR_ARG;
    J = U->jobs;
    if (J->lay) return UL_PENDING;
    if (U->set.layout == L && J->placed) return UL_SAME;
    if (lay_alt_ok(U, L)) {
        const double t0 = gfx_now();
        lay_install_alt(U);
        U->layout_task_ms = 0.0;
        U->layout_main_ms = (gfx_now() - t0) * 1000.0;
        U->layout_rc = GFX_OK;
        return UL_INSTALLED;
    }
    rc = lay_start(U, L);
    return rc == GFX_OK ? UL_STARTED : rc;
}

bool universe_layout_pending(const universe *U, galaxy_layout *target, float *progress01, uint32_t *galaxies)
{
    const ulay_task *T = U && U->jobs ? U->jobs->lay : NULL;
    if (!T) return false;
    if (target) *target = T->L;
    if (progress01)
        *progress01 = T->ng ? (float)fmin(1.0, (double)gfx_atomic_load_u32(&T->progress) / (double)T->ng) : 0.0f;
    if (galaxies) *galaxies = T->ng;
    return true;
}

/* the clearance a layout guarantees between galaxies a and b (the header comment) */
static double layout_clearance(galaxy_layout L, const galaxy *a, const galaxy *b)
{
    const double s = (double)a->radius + (double)b->radius;
    if (L == LAYOUT_CLUSTERS && a->p != b->p && !a->custom && !b->custom) return s * UV_CL_SEP + UV_CL_GAP;
    return s * UV_GAL_SEP + UV_GAL_GAP;
}

int universe_layout_check(universe *U, universe_layout_report *out)
{
    universe_layout_report r;
    double (*P0)[3] = NULL, rad0, ext0[3];
    uint32_t i, j;
    memset(&r, 0, sizeof r);
    r.rc = GFX_ERR_ARG;
    if (out) *out = r;
    if (!U || !U->jobs || !U->g || !U->ng || !out) return GFX_ERR_ARG;
    r.layout = U->set.layout;
    r.n = U->ng;
    r.radius = U->radius;
    r.min_gap = HUGE_VAL;
    r.min_a = r.min_b = UINT32_MAX;
    for (i = 0; i < U->ng; i++) {
        const galaxy *a = &U->g[i];
        if (!isfinite(a->pos[0]) || !isfinite(a->pos[1]) || !isfinite(a->pos[2])) {
            r.nonfinite++;
            continue;
        }
        if (norm3(a->pos) + (double)a->radius > r.bound) r.bound = norm3(a->pos) + (double)a->radius;
        for (j = i + 1u; j < U->ng; j++) {
            const galaxy *b = &U->g[j];
            double d, gap, need;
            if (!isfinite(b->pos[0]) || !isfinite(b->pos[1]) || !isfinite(b->pos[2])) continue;
            d = dist3(a->pos, b->pos);
            gap = d - ((double)a->radius + (double)b->radius);
            need = layout_clearance(r.layout, a, b);
            r.pairs++;
            if (gap < r.min_gap) {
                r.min_gap = gap;
                r.min_a = i;
                r.min_b = j;
            }
            if (d < need) {
                r.closer++;
                if (need - d > r.worst_short) r.worst_short = need - d;
            }
        }
    }
    /* the round trip: the other layout and back must reproduce every position bit for bit */
    P0 = (double (*)[3])malloc(sizeof *P0 * (size_t)U->ng);
    if (!P0) {
        r.rc = GFX_ERR_NOMEM;
        *out = r;
        return r.rc;
    }
    for (i = 0; i < U->ng; i++) memcpy(P0[i], U->g[i].pos, sizeof P0[i]);
    rad0 = U->radius;
    lay_ext_get(U, ext0);
    {
        const galaxy_layout L0 = U->set.layout, L1 = L0 == LAYOUT_CLUSTERS ? LAYOUT_WHEEL : LAYOUT_CLUSTERS;
        double t0 = gfx_now();
        r.rc = universe_set_layout(U, L1);
        r.ms_other = (gfx_now() - t0) * 1000.0;
        if (r.rc == GFX_OK) {
            t0 = gfx_now();
            r.rc = universe_set_layout(U, L0);
            r.ms_back = (gfx_now() - t0) * 1000.0;
        }
        if (r.rc != GFX_OK && U->set.layout != L0) {
            /* the way back failed (out of memory): restore the positions as they were (the cache then holds L0's
               positions under the name L0: drop it) */
            for (i = 0; i < U->ng; i++) memcpy(U->g[i].pos, P0[i], sizeof P0[i]);
            U->set.layout = L0;
            U->radius = rad0;
            lay_ext_set(U, ext0);
            U->layout_version++;
            U->jobs->alt_valid = false;
        }
    }
    for (i = 0; i < U->ng; i++)
        if (memcmp(P0[i], U->g[i].pos, sizeof P0[i]) != 0) r.roundtrip_diff++;
    r.roundtrip_ok = r.rc == GFX_OK && r.roundtrip_diff == 0 && memcmp(&rad0, &U->radius, sizeof rad0) == 0;
    free(P0);
    *out = r;
    return r.rc;
}

/* every prime power q <= max_q: the galaxies (p-major, k ascending) with their identity, appearance and subfield links;
 * universe_create then places them (universe_set_layout) */
static int build_galaxies(universe *U)
{
    universe_jobs *J = U->jobs;
    const uint64_t maxq = U->set.max_q;
    uint32_t i, ng = 0, np = 0, gi = 0;

    for (i = 0; i < J->nprimes && J->primes[i] <= maxq; i++) {
        np++;
        ng += default_k(maxq, J->primes[i]);
    }
    U->g_cap = ng + 16u;
    U->g = (galaxy *)calloc(U->g_cap, sizeof(galaxy));
    J->gp = (ugal_priv *)calloc(U->g_cap, sizeof(ugal_priv));
    J->lg = (ulgal *)calloc(U->g_cap, sizeof(ulgal));
    if (!U->g || !J->gp || !J->lg) return GFX_ERR_NOMEM;
    for (i = 0; i < np; i++) {
        const uint32_t p = J->primes[i], K = default_k(maxq, p);
        uint32_t k;
        for (k = 1; k <= K; k++) {
            galaxy *g = &U->g[gi];
            galaxy_init(g, gi, p, k, (double)i, false);
            lay_record(U, gi);
            /* subfields GF(p^d), d | k, d < k: members gi - k + d of this characteristic (the largest 8) */
            {
                uint32_t d, m = 0;
                for (d = k - 1; d >= 1 && m < 8u; d--)
                    if (k % d == 0) g->sub_of[m++] = gi - k + d;
                g->n_sub_of = m;
            }
            gi++;
        }
    }
    U->ng = gi;
    J->n_default = gi;
    return GFX_OK;
}

/* ================================================================================================
 * create / destroy / reconfigure
 * ============================================================================================== */

static void jobs_cancel_wait_all(universe *U);
static void jobs_cancel_detach_all(universe *U);
static void jobs_reap_orphans(universe *U);

static void free_galaxy_data(galaxy *g)
{
    uint32_t i;
    if (g->solars) {
        for (i = 0; i < g->n_solar; i++) uv_solar_free_heavy(&g->solars[i]);
        free(g->solars);
    }
    g->solars = NULL;
    g->n_solar = 0;
    free(g->irr_pool);
    g->irr_pool = NULL;
    free(g->released);
    g->released = NULL;
    g->n_released = 0;
}

static int parse_input(universe *U)
{
    int rc;
    enc_free(&U->sym);
    rc = enc_parse(U->input ? U->input : "", U->set.enc, &U->sym);
    if (rc != GFX_OK) {
        /* keep going with an empty symbol list (the zero row of the default size, held by every galaxy); the reason
           stays in sym.note, and sym.kind / sym.requested are what enc_parse set (auto: the resolved kind) */
        free(U->sym.v);
        U->sym.v = NULL;
        U->sym.m = 0;
    }
    U->jobs->parse_rc = rc;
    enc_row_shape(&U->sym, U->set.nmode, U->set.fixed_n, U->set.map, &U->row);   /* n >= 2 also for no symbols */
    numerology_of_text(U->input ? U->input : "", &U->numer);
    return rc;
}

/* SPEC 2.5: the hidden flag of every galaxy for the applied row (U->row, U->set.map), n_visible, and vis_version when a
 * flag changed. One pass over the galaxy structs (default universe: microseconds; max_q 2^24: a few ms). */
static void vis_update(universe *U)
{
    uint32_t i, nv = 0;
    bool changed = false;
    for (i = 0; i < U->ng; i++) {
        galaxy *g = &U->g[i];
        const bool h = !enc_row_fits(U->row.max_sym, g->p, g->k, g->q, U->set.map);
        if (h != g->hidden) {
            g->hidden = h;
            changed = true;
        }
        if (!h) nv++;
    }
    U->n_visible = nv;
    if (changed) U->vis_version++;
}

/* explode_gen: process-unique, so a universe created at the same address never repeats it */
static uint32_t g_explode_counter;

static char *dup_text(const char *s)
{
    size_t n;
    char *d;
    if (!s) s = "";
    n = strlen(s);
    d = (char *)malloc(n + 1u);
    if (d) memcpy(d, s, n + 1u);
    return d;
}

int universe_create(universe *U, const char *input, const universe_settings *set, const dict *D, gfx_pool *pool)
{
    universe_settings s;
    uint32_t limit;
    int rc;
    if (!U) return GFX_ERR_ARG;
    memset(U, 0, sizeof *U);
    if (set) s = *set;
    else universe_settings_default(&s);
    settings_sanitize(&s);
    U->set = s;
    U->D = D;
    U->input = dup_text(input);
    U->jobs = (universe_jobs *)calloc(1, sizeof(universe_jobs));
    if (!U->input || !U->jobs) {
        rc = GFX_ERR_NOMEM;
        goto fail;
    }
    if (pool) U->pool = pool;
    else {
        U->pool = gfx_pool_create(0);
        if (!U->pool) {
            rc = GFX_ERR_NOMEM;
            goto fail;
        }
        U->jobs->own_pool = true;
    }
    parse_input(U);
    limit = (uint32_t)(s.max_q > UV_SIEVE_MIN ? s.max_q : UV_SIEVE_MIN);
    rc = sieve_primes(limit, &U->jobs->primes, &U->jobs->nprimes);
    if (rc != GFX_OK) goto fail;
    U->jobs->sieve_limit = limit;
    rc = build_galaxies(U);
    if (rc != GFX_OK) goto fail;
    vis_update(U);                           /* the fit rule (SPEC 2.5): positions never depend on the row */
    U->vis_version++;
    rc = universe_set_layout(U, s.layout);   /* positions, the cluster table and the radius */
    if (rc != GFX_OK) goto fail;
    U->version = 1;
    U->row_version = 1;
    U->explode_gen = ++g_explode_counter;
    return GFX_OK;
fail:
    universe_destroy(U);
    return rc;
}

static void bench_task_drop(universe *U);

void universe_destroy(universe *U)
{
    uint32_t i;
    if (!U) return;
    if (U->jobs) jobs_cancel_wait_all(U);
    if (U->jobs) bench_task_drop(U);
    if (U->jobs) {
        lay_drop(U);                                   /* a layout placement stops at its next check */
        lay_reap(U, true);                             /* before the sieve it reads is freed */
    }
    if (U->g) {
        for (i = 0; i < U->ng; i++) free_galaxy_data(&U->g[i]);
        free(U->g);
    }
    enc_free(&U->sym);
    free(U->input);
    if (U->jobs) {
        free(U->jobs->gp);
        free(U->jobs->primes);
        free(U->jobs->cl);
        free(U->jobs->alt_pos);
        free(U->jobs->lg);
        if (U->jobs->own_pool && U->pool) gfx_pool_destroy(U->pool);
        free(U->jobs);
    }
    memset(U, 0, sizeof *U);
}

int universe_reconfigure(universe *U, const char *input, const universe_settings *set)
{
    uint32_t i;
    galaxy_layout relayout = LAYOUT_COUNT;
    if (!U || !U->jobs) return GFX_ERR_ARG;
    jobs_cancel_detach_all(U);                /* the old jobs stop on their own; nothing of theirs is installed */
    if (input) {
        char *t = dup_text(input);
        if (!t) return GFX_ERR_NOMEM;
        free(U->input);
        U->input = t;
    }
    if (set) {
        universe_settings s = *set;
        settings_sanitize(&s);
        s.max_q = U->set.max_q;               /* the galaxies are kept */
        if (s.layout != U->set.layout) relayout = s.layout;
        s.layout = U->set.layout;             /* the positions are kept: universe_set_layout below switches them */
        U->set = s;
    }
    for (i = 0; i < U->ng; i++) {
        galaxy *g = &U->g[i];
        free_galaxy_data(g);
        g->state = GS_IDLE;
        g->sampled = false;
        g->summaries_done = 0;
        g->n_loops = g->n_blocked = g->n_capped = g->n_other = g->n_fixed = 0;
        g->planets_total = 0;
        g->compute_seconds = 0.0;
        g->list_seconds = g->batch_seconds = 0.0;
        g->device_used = BATCH_CPU;
        g->identical = false;
        g->visited = false;                   /* an explicit rebuild: nothing has been opened in it yet */
        g->cancel = 0;
        g->progress = 0;
        g->error[0] = '\0';
        g->list_version++;
        U->jobs->gp[i].gen++;
        U->jobs->gp[i].sinfo_valid = false;
        U->jobs->gp[i].eq_valid = false;
    }
    parse_input(U);
    vis_update(U);
    /* another layout in the settings: switch to it (out of memory keeps the current one, which set.layout then names) */
    if (relayout != LAYOUT_COUNT) (void)universe_set_layout(U, relayout);
    U->version++;
    U->row_version++;
    U->explode_gen = ++g_explode_counter;
    return GFX_OK;
}

/* the labels of the listed solar systems in the number format U->set.numfmt: only those of p = 2 galaxies with k >= 2
 * differ between the formats (poly_label_fmt) */
static void relabel_listings(universe *U)
{
    uint32_t gi, si;
    for (gi = 0; gi < U->ng; gi++) {
        galaxy *g = &U->g[gi];
        if (g->p != 2 || g->k < 2 || !g->solars) continue;
        for (si = 0; si < g->n_solar; si++) {
            solar *s = &g->solars[si];
            poly_label_fmt(g->p, g->k, s->irr, U->set.numfmt, s->label, sizeof s->label);
        }
        g->list_version++;
    }
}

void universe_set_numfmt(universe *U, int fmt)
{
    if (!U || !U->g) return;
    if (fmt < GFX_NUMFMT_DEC || fmt > GFX_NUMFMT_POLY) fmt = GFX_NUMFMT_DEC;
    if (U->set.numfmt == fmt) return;
    U->set.numfmt = fmt;
    relabel_listings(U);
}

int universe_set_row(universe *U, const char *input, const universe_settings *set, char *why, size_t why_cap)
{
    universe_settings s;
    symbols sym;
    enc_row row;
    char *text;
    uint32_t i, nv = 0, cv = 0, ca = 0;
    double e0 = 0.0, e1 = 0.0, e2 = 0.0;
    bool changed = false;
    int rc, old_fmt;
    if (why && why_cap) why[0] = '\0';
    if (!U || !U->jobs || !U->g) return GFX_ERR_ARG;
    s = set ? *set : U->set;
    settings_sanitize(&s);
    s.max_q = U->set.max_q;                   /* the galaxies are kept */
    s.layout = U->set.layout;                 /* and their positions */
    /* (1) parse; nothing changes when the text gives no symbols */
    rc = enc_parse(input ? input : "", s.enc, &sym);
    if (rc != GFX_OK || sym.m == 0) {
        if (why && why_cap) snprintf(why, why_cap, "%s", sym.note[0] ? sym.note : gfx_err_str(rc != GFX_OK ? rc : GFX_ERR_PARSE));
        enc_free(&sym);
        return rc == GFX_ERR_NOMEM ? GFX_ERR_NOMEM : GFX_ERR_PARSE;
    }
    enc_row_shape(&sym, s.nmode, s.fixed_n, s.map, &row);
    /* (2) the text */
    text = dup_text(input);
    if (!text) {
        enc_free(&sym);
        if (why && why_cap) snprintf(why, why_cap, "out of memory");
        return GFX_ERR_NOMEM;
    }
    /* (3) every job stops on its own (orphans: nothing of theirs is installed; they skip their tail work) */
    jobs_cancel_detach_all(U);
    /* (4) the settings (sampling applies to galaxies listed from now on: the listings are kept) */
    old_fmt = U->set.numfmt;
    U->set = s;
    /* (5) the row */
    free(U->input);
    U->input = text;
    enc_free(&U->sym);
    U->sym = sym;
    U->row = row;
    U->jobs->parse_rc = GFX_OK;
    numerology_of_text(U->input, &U->numer);
    /* (6) one pass: the hidden flags and the visible extents (universe_visible_extent's numbers, so the overview framing
       right after a row change needs no second pass: 13-15 ms each at max_q 2^24); every summary and computed solar
       system goes, the listings stay */
    for (i = 0; i < U->ng; i++) {
        galaxy *g = &U->g[i];
        const bool h = !enc_row_fits(row.max_sym, g->p, g->k, g->q, s.map);
        const bool core = !g->custom && g->k >= 2;    /* the default extension fields (layout_core_extent) */
        if (h != g->hidden) {
            g->hidden = h;
            changed = true;
        }
        if (core) ca++;
        if (!h) {
            /* |pos| + radius as universe_visible_extent computes it (norm3), but the square root only for a galaxy that
               may raise a maximum (the squared test is lenient, so the maxima are bit-identical to that pass) */
            const double r = (double)g->radius;
            const double n2 = g->pos[0] * g->pos[0] + g->pos[1] * g->pos[1] + g->pos[2] * g->pos[2];
            const double t = (core ? fmin(e0, e1) : e1) - r;
            nv++;
            if (core) cv++;
            if (isfinite(n2) && isfinite(r)) {
                if (t < 0.0 || n2 >= t * t * (1.0 - 1e-9)) {
                    const double e = norm3(g->pos) + r;
                    if (core && e > e0) e0 = e;
                    if (e > e1) e1 = e;
                }
                if (r > e2) e2 = r;
            }
        }
        if (g->solars) {
            uint32_t si;
            for (si = 0; si < g->n_solar; si++) {
                solar *x = &g->solars[si];
                uv_solar_free_heavy(x);
                x->summary_valid = false;
                memset(&x->summary, 0, sizeof x->summary);
                x->state = SS_LISTED;
                x->error[0] = '\0';
                x->progress = 0;
                x->cancel = 0;
                x->vis_version++;
                star_update(g, x);
            }
        } else if (g->released) {
            uint32_t r;
            for (r = 0; r < g->n_released; r++) g->released[r].flags = (uint8_t)(g->released[r].flags & 0xFEu);   /* summary_valid */
        }
        if (g->solars || g->released || g->state != GS_IDLE || g->error[0]) {
            g->state = GS_IDLE;               /* "listed, not computed": universe_galaxy_listed */
            g->summaries_done = 0;
            g->n_loops = g->n_blocked = g->n_capped = g->n_other = g->n_fixed = 0;
            g->planets_total = 0;
            g->compute_seconds = 0.0;
            g->list_seconds = g->batch_seconds = 0.0;
            g->device_used = BATCH_CPU;
            g->identical = false;
            g->cancel = 0;
            g->progress = 0;
            g->error[0] = '\0';
            g->list_version++;
            U->jobs->gp[i].gen++;
            U->jobs->gp[i].sinfo_valid = false;
            U->jobs->gp[i].eq_valid = false;
        }
    }
    /* (7) */
    U->n_visible = nv;
    if (changed) U->vis_version++;
    {
        universe_jobs *J = U->jobs;                    /* the extents of this pass, valid for the new visible set */
        J->vx_ext[0] = e0;
        J->vx_ext[1] = e1;
        J->vx_ext[2] = e2;
        J->vx_core_vis = cv;
        J->vx_core_all = ca;
        J->vx_vis = U->vis_version;
        J->vx_lay = U->layout_version;
        J->vx_ng = U->ng;
        J->vx_valid = true;
    }
    U->row_version++;
    if (old_fmt != s.numfmt) relabel_listings(U);
    return GFX_OK;
}

uint32_t universe_count_fitting(const universe *U, uint64_t max_sym, map_kind mk)
{
    uint32_t i, n = 0;
    if (!U || !U->g) return 0;
    for (i = 0; i < U->ng; i++)
        if (enc_row_fits(max_sym, U->g[i].p, U->g[i].k, U->g[i].q, mk)) n++;
    return n;
}

void universe_hidden_text(const universe *U, uint32_t gi, char *buf, size_t cap)
{
    const galaxy *g;
    if (!buf || !cap) return;
    buf[0] = '\0';
    if (!U || !U->g || gi >= U->ng) return;
    g = &U->g[gi];
    if (!g->hidden) return;
    if (U->set.map == MAP_SPREAD && g->k >= 2)
        snprintf(buf, cap, "with the spread mapping it needs every symbol below %u; the row's largest is %llu", g->p,
                 (unsigned long long)U->row.max_sym);
    else
        snprintf(buf, cap, "it holds the numbers 0 to %llu; the row's largest is %llu", (unsigned long long)(g->q - 1u),
                 (unsigned long long)U->row.max_sym);
}

void universe_visible_extent(universe *U, double ext[3], uint32_t *n_core_vis, uint32_t *n_core_all)
{
    universe_jobs *J;
    if (ext) ext[0] = ext[1] = ext[2] = 0.0;
    if (n_core_vis) *n_core_vis = 0;
    if (n_core_all) *n_core_all = 0;
    if (!U || !U->jobs || !U->g) return;
    J = U->jobs;
    if (!J->vx_valid || J->vx_vis != U->vis_version || J->vx_lay != U->layout_version || J->vx_ng != U->ng) {
        double e0 = 0.0, e1 = 0.0, e2 = 0.0;
        uint32_t cv = 0, ca = 0, i;
        for (i = 0; i < U->ng; i++) {
            const galaxy *g = &U->g[i];
            const bool core = !g->custom && g->k >= 2;     /* the default extension fields (layout_core_extent) */
            double e;
            if (core) ca++;
            if (g->hidden) continue;
            if (core) cv++;
            e = norm3(g->pos) + (double)g->radius;
            if (!isfinite(e)) continue;
            if (core && e > e0) e0 = e;
            if (e > e1) e1 = e;
            if ((double)g->radius > e2) e2 = (double)g->radius;
        }
        J->vx_ext[0] = e0;
        J->vx_ext[1] = e1;
        J->vx_ext[2] = e2;
        J->vx_core_vis = cv;
        J->vx_core_all = ca;
        J->vx_vis = U->vis_version;
        J->vx_lay = U->layout_version;
        J->vx_ng = U->ng;
        J->vx_valid = true;
    }
    if (ext) memcpy(ext, J->vx_ext, sizeof J->vx_ext);
    if (n_core_vis) *n_core_vis = J->vx_core_vis;
    if (n_core_all) *n_core_all = J->vx_core_all;
}

int universe_galaxy_start(const universe *U, uint32_t gi, gf_field *F, gf_limb **row, start_info *info)
{
    const galaxy *g;
    uint32_t f[GF_MAX_K + 1];
    const uint32_t *irr = NULL;
    start_info local;
    symbols sym;
    int rc;
    if (F) memset(F, 0, sizeof *F);
    if (row) *row = NULL;
    if (!U || !U->g || gi >= U->ng || !F || !row) return GFX_ERR_ARG;
    g = &U->g[gi];
    if (g->hidden) return GFX_ERR_RANGE;
    if (!info) info = &local;
    memset(f, 0, sizeof f);
    if (g->k == 1) {
        f[0] = 0;
        f[1] = 1;
        irr = f;
    } else if (g->solars && g->n_solar) {
        irr = g->solars[0].irr;                          /* the first listed IRR (the galaxy job's gal_start) */
    } else if (g->released && g->n_released && g->irr_pool) {
        irr = g->irr_pool;                               /* a released listing keeps its IRRs in listing order */
    } else {
        poly_iter it;                                    /* not listed: the first irreducible in code order */
        poly_iter_init(&it, g->p, g->k);
        if (!poly_iter_next(&it, f)) return GFX_ERR_REDUCIBLE;
        irr = f;
    }
    rc = gf_init(F, g->p, g->k, irr);
    if (rc != GFX_OK) {
        gf_free(F);
        memset(F, 0, sizeof *F);
        return rc;
    }
    *row = (gf_limb *)malloc(sizeof(gf_limb) * (size_t)U->row.n * F->w);
    if (!*row || !uv_symbols_copy_n(&sym, &U->sym, U->row.m)) {
        free(*row);
        *row = NULL;
        gf_free(F);
        memset(F, 0, sizeof *F);
        return GFX_ERR_NOMEM;
    }
    rc = enc_start_row(F, &sym, U->row.n, U->set.map, *row, info);
    enc_free(&sym);
    if (rc != GFX_OK) {
        free(*row);
        *row = NULL;
        gf_free(F);
        memset(F, 0, sizeof *F);
    }
    return rc;
}

/* ================================================================================================
 * custom fields
 * ============================================================================================== */

static int find_galaxy(const universe *U, uint32_t p, uint32_t k)
{
    uint32_t i;
    for (i = 0; i < U->ng; i++)
        if (U->g[i].p == p && U->g[i].k == k) return (int)i;
    return -1;
}

static void add_sub_link(galaxy *g, uint32_t idx, uint32_t d, const universe *U)
{
    uint32_t j;
    for (j = 0; j < g->n_sub_of; j++)
        if (g->sub_of[j] == idx) return;
    if (g->n_sub_of < 8u) {
        g->sub_of[g->n_sub_of++] = idx;
        return;
    }
    /* full: replace the smallest subfield if this one is larger (closest relatives are kept) */
    {
        uint32_t best = 0, bd = UINT32_MAX;
        for (j = 0; j < 8u; j++) {
            const uint32_t dd = g->sub_of[j] < U->ng ? U->g[g->sub_of[j]].k : 0;
            if (dd < bd) {
                bd = dd;
                best = j;
            }
        }
        if (d > bd) g->sub_of[best] = idx;
    }
}

int universe_add_field(universe *U, uint32_t p, uint32_t k)
{
    universe_jobs *J;
    galaxy *g;
    int found;
    uint32_t gi, i;
    double widx;
    gpos V;
    if (!U || !U->jobs) return GFX_ERR_ARG;
    J = U->jobs;
    if (p < 2 || !gfx_is_prime_u64(p)) return GFX_ERR_NOT_PRIME;
    if (k < 1 || k > GF_MAX_K) return GFX_ERR_RANGE;
    found = find_galaxy(U, p, k);
    if (found >= 0) return found;
    if (U->ng >= 0x3FFFFFFFu) return GFX_ERR_RANGE;

    if (U->ng == U->g_cap) {
        const uint32_t nc = U->g_cap ? U->g_cap * 2u : 16u;
        galaxy *ng = (galaxy *)realloc(U->g, sizeof(galaxy) * nc);
        ugal_priv *np;
        ulgal *nl;
        if (!ng) return GFX_ERR_NOMEM;
        U->g = ng;
        np = (ugal_priv *)realloc(J->gp, sizeof(ugal_priv) * nc);
        if (!np) return GFX_ERR_NOMEM;
        J->gp = np;
        nl = (ulgal *)realloc(J->lg, sizeof(ulgal) * nc);  /* a task never reads it: it has its own copy */
        if (!nl) return GFX_ERR_NOMEM;
        J->lg = nl;
        memset(U->g + U->g_cap, 0, sizeof(galaxy) * (nc - U->g_cap));
        memset(J->gp + U->g_cap, 0, sizeof(ugal_priv) * (nc - U->g_cap));
        memset(J->lg + U->g_cap, 0, sizeof(ulgal) * (nc - U->g_cap));
        U->g_cap = nc;
    }
    widx = walk_index(J, p);              /* the colour of p (the default universe used the same prime index) */
    gi = U->ng;
    g = &U->g[gi];
    galaxy_init(g, gi, p, k, widx, true);
    lay_record(U, gi);
    memset(&J->gp[gi], 0, sizeof J->gp[gi]);
    /* placed in the active layout among the galaxies [0, gi): exactly where a switch to that layout puts it */
    {
        lay_in X;
        int rc = GFX_OK;
        lay_inputs(U, gi + 1u, J->lg, &X);
        V.base = U->g[0].pos;
        V.stride = sizeof(galaxy);
        if (U->set.layout == LAYOUT_CLUSTERS) rc = cluster_add(&X, &J->cl, &J->ncl, &J->clcap, &V, gi);
        else wheel_add(&X, &V, gi);
        if (rc != GFX_OK) return rc;
    }
    U->ng++;
    J->lay_gen++;                         /* the cached positions of the other layout lack this field */

    /* filaments: proper subfields of the new galaxy, and the new galaxy as a subfield of larger ones */
    {
        uint32_t d;
        g->n_sub_of = 0;
        for (d = k - 1; d >= 1; d--)
            if (k % d == 0) {
                const int s = find_galaxy(U, p, d);
                if (s >= 0) add_sub_link(g, (uint32_t)s, d, U);
            }
        for (i = 0; i < U->ng; i++) {
            galaxy *h = &U->g[i];
            if (h->p == p && h->k > k && h->k % k == 0) add_sub_link(h, gi, k, U);
        }
    }
    {
        const double e = norm3(g->pos) + (double)g->radius;
        if (e > U->radius) U->radius = e;
    }
    /* the fit rule for the new galaxy (it is added either way: it may hold a later row) */
    g->hidden = !enc_row_fits(U->row.max_sym, g->p, g->k, g->q, U->set.map);
    if (!g->hidden) U->n_visible++;
    U->vis_version++;                     /* the visible set or the galaxy count changed */
    U->version++;
    if (J->lay) {
        /* a layout switch being placed lacks this field: it starts again with it */
        const galaxy_layout L = J->lay->L;
        lay_drop(U);
        U->layout_rc = lay_start(U, L);
    }
    return (int)gi;
}

/* ================================================================================================
 * estimates (SPEC 8.4)
 * ============================================================================================== */

/* (leftovers) a GPU batch call has a fixed cost of ~11 ms (1,024 chains of GF(3301^40)) to ~0.3 s (64 chains of
 * GF(4294967291^64)) - allocation, the Rabin test of every modulus: within 0.1 s too few calls fit to separate it from
 * the per-round time (GF(3301^40), 1,024 chains: 0.29 - 1.0 x 10^6 rounds/s measured against 1.3 x 10^6 in the
 * batch). The benchmark runs as a task, so the longer budget freezes nothing; it grows by itself when one call is
 * slow (batch_benchmark_ex, at most 2 s) and stops early when the batch it measures for is shorter. */
#define UV_BENCH_SECONDS_GPU 0.25

/* chains: the GPU's rate is measured at the batch's chain count (it grows with the count); 0 for the CPU, whose rate is
 * the whole machine's (the estimate scales it to the chains). fixed: the GPU's fixed cost of one batch call; bound: the
 * GPU's rate is a lower bound (batch_bench_info.bound) (leftovers) */
typedef struct { uint32_t p, k, n, dev, chains; double rate, fixed; bool bound; } bench_entry;
static bench_entry g_bench[UV_BENCH_CACHE];
static uint32_t g_bench_n, g_bench_next;
static gfx_mutex g_bench_lock;
static volatile uint32_t g_bench_once;
static volatile int g_bench_ready;
static volatile uint32_t g_bench_gen;     /* bumps whenever bench_rate caches a rate (universe_bench_generation) */

uint32_t universe_bench_generation(void) { return gfx_atomic_load_u32(&g_bench_gen); }
/* g_job_epoch (defined with the layout switch, which bumps it too) bumps whenever a job or a layout placement starts
 * (job_start, lay_start): a measurement during which it changed shared the cores / the GPU with that work, so it is
 * thrown away instead of cached (crit-perf-02) */

static void bench_lock(void)
{
    if (!gfx_atomic_load_int(&g_bench_ready)) {
        if (gfx_atomic_inc_u32(&g_bench_once) == 1u) {
            gfx_mutex_init(&g_bench_lock);
            gfx_atomic_store_int(&g_bench_ready, 1);
        } else {
            while (!gfx_atomic_load_int(&g_bench_ready)) gfx_sleep_ms(0);
        }
    }
    gfx_mutex_lock(&g_bench_lock);
}

/* measured rounds per second for (p, k, n, device), cached for the session (one short benchmark, <= ~0.1 s).
 * Only measurements of an idle machine are cached: a GPU shared with a running batch measured 2 x 10^4 instead of
 * 2.6 x 10^8 rounds/s, and that rate, cached for the session, made later dialogs promise 54 min for 1.3 s of work.
 * Callers therefore never measure while jobs run (estimate_impl uses bench_model then), and a measurement during which
 * a job started (g_job_epoch changed) is discarded: the function returns 0 and caches nothing.
 * chains: the GPU is measured at this chain count (batch_benchmark_ex; 0 for the CPU); job_work: the rounds of the
 * batch the estimate is for (the GPU's benchmark stops early when that batch is short); *fixed and *bound (may be
 * NULL) receive the GPU's fixed cost of one batch call, which the rate excludes, and whether the rate is a bound. */
static bool bench_find(uint32_t p, uint32_t k, uint32_t n, batch_device dev, uint32_t chains, double *rate, double *fixed,
                       bool *bound);

static double bench_rate(uint32_t p, uint32_t k, uint32_t n, batch_device dev, uint32_t chains, double job_work,
                         double *fixed, bool *bound)
{
    uint32_t i, epoch0;
    double rate = 0.0;
    batch_bench_info bi;
    if (dev != BATCH_GPU) chains = 0;
    if (fixed) *fixed = 0.0;
    if (bound) *bound = false;
    if (bench_find(p, k, n, dev, chains, &rate, fixed, bound)) return rate;
    epoch0 = gfx_atomic_load_u32(&g_job_epoch);
    rate = batch_benchmark_ex(p, k, n, dev, dev == BATCH_GPU ? UV_BENCH_SECONDS_GPU : UV_BENCH_SECONDS, chains, job_work,
                              &bi);
    if (gfx_atomic_load_u32(&g_job_epoch) != epoch0) return 0.0;   /* a job started meanwhile: contaminated */
    bench_lock();
    {
        bench_entry *e = NULL;
        for (i = 0; i < g_bench_n && !e; i++)          /* another task may have measured the same key meanwhile */
            if (g_bench[i].p == p && g_bench[i].k == k && g_bench[i].n == n && g_bench[i].dev == (uint32_t)dev &&
                g_bench[i].chains == chains)
                e = &g_bench[i];
        if (!e) e = g_bench_n < UV_BENCH_CACHE ? &g_bench[g_bench_n++] : &g_bench[g_bench_next++ % UV_BENCH_CACHE];
        e->p = p;
        e->k = k;
        e->n = n;
        e->dev = (uint32_t)dev;
        e->chains = chains;
        e->rate = rate;
        e->fixed = bi.fixed_seconds;
        e->bound = bi.bound;
        gfx_atomic_inc_u32(&g_bench_gen);
    }
    gfx_mutex_unlock(&g_bench_lock);
    if (fixed) *fixed = bi.fixed_seconds;
    if (bound) *bound = bi.bound;
    return rate;
}

/* cost of one round on one CPU thread while every thread works (model), calibrated against mgfe_cli bench (24 / the
 * 24-thread batch rate, Ryzen 9 5900X, leftovers pass), in ns: 4x4 GF(2^8) 23, GF(2^16) 87, GF(2^20) 100, GF(65521) 103,
 * GF(2^32 - 5) 266, GF(3^12) 672, GF(5^8) 659, GF(65521^2) 1,060, GF(101^10) 4,660, GF(3^40) 32,300, GF(3301^40)
 * 34,800; 8x8 GF(2^16) 1,830, GF(3^12) 5,020, GF(101^10) 44,900; 16x16 GF(2^16) 8,480, GF(101^10) 274,000. The former
 * 0.5 n^3 w^2 + 20 ns was 5-18x optimistic for two-limb fields, odd-characteristic table fields (Zech additions), primes
 * beyond the inverse table and one-limb fields with n != 4, so "small jobs" (never measured) ran 10-13x longer than
 * estimated (GF(65521^2), GF(3^12)). This one is within 1.6x of every point above (at most 1.35x optimistic). */
static double round_cost_model(uint32_t p, uint32_t k, uint32_t n, uint32_t w)
{
    const double nn = (double)n, n2 = nn * nn, n3 = n2 * nn, ww = (double)w;
    uint64_t q = 0;
    const bool fits = gfx_ipow_u64(p, k, &q);
    double c = 0.35 * n3 * ww * ww + 20.0;                                /* the products of a round */
    if (w > 1 || n != 4) c += 25.0 * n2 * ww;                              /* generic paths: per-limb work, bookkeeping */
    if (k >= 2 && p != 2 && fits && q <= GF_TABLE_MAX_Q) c += 8.0 * n3;   /* odd table fields: Zech-log additions */
    else if (w == 1 && fits && q > 4096u) c += 60.0;                      /* tables beyond the first cache levels */
    if (k == 1 && p > GF_PRIME_TABLE_MAX) c += 220.0;                     /* no inverse table: extended Euclid */
    return c * 1e-9;
}

/* A throughput WITHOUT measuring, for estimates made while other jobs run: an idle rate measured earlier on the same
 * device and matrix size, scaled by the cost model to this field (the nearest cost wins; a GPU rate also by the chain
 * count, which it grows with, never above the count measured); without one the CPU model of the whole machine (the
 * caller spreads it over min(threads, chains)). Never cached. */
static double bench_model(uint32_t p, uint32_t k, uint32_t n, uint32_t w, batch_device dev, uint32_t chains)
{
    const double c = round_cost_model(p, k, n, w);
    double best = 0.0, bd = 1e300;
    uint32_t i;
    bench_lock();
    for (i = 0; i < g_bench_n; i++) {
        const bench_entry *e = &g_bench[i];
        uint64_t q = 0;
        uint32_t we;
        double ce, d, r;
        if (e->dev != (uint32_t)dev || e->n != n || !(e->rate > 0.0)) continue;
        we = (e->k == 1 || (gfx_ipow_u64(e->p, e->k, &q) && q <= GF_TABLE_MAX_Q)) ? 1u : e->k;
        ce = round_cost_model(e->p, e->k, e->n, we);
        r = e->rate * ce / c;
        d = fabs(log(ce / c)) + (e->p == p && e->k == k ? 0.0 : 1e-9);
        if (dev == BATCH_GPU && e->chains && chains != e->chains) {
            r *= fmin(1.0, (double)chains / (double)e->chains);
            d += fabs(log((double)(chains ? chains : 1u) / (double)e->chains));
        }
        if (d < bd) {
            bd = d;
            best = r;
        }
    }
    gfx_mutex_unlock(&g_bench_lock);
    return best > 0.0 ? best : (double)gfx_cpu_count() / c;
}

/* P(random n x n circulant over GF(q) singular) = 1 - prod_g (1 - q^-deg g) over the distinct irreducible factors g
 * of t^n - 1 over GF(q): one per q-cyclotomic coset modulo n' (n with the p-part removed). Also log10 of it. */
static double p_singular_of(uint32_t p, uint32_t k, uint32_t n, double log2q, double *log10_out)
{
    uint32_t np = n, i, sizes[MAT_MAX_N + 1], ns = 0, mind = UINT32_MAX, cnt_min = 0;
    bool seen[MAT_MAX_N + 1];
    uint64_t qm;
    double lsum = 0.0, ps;
    while (np % p == 0 && np > 1) np /= p;
    qm = gfx_powmod_u64(p % np == 0 ? 0 : p, k, np);   /* q mod n' (n' = 1: everything is 0) */
    memset(seen, 0, sizeof seen);
    for (i = 0; i < np; i++) {
        uint32_t e = i, sz = 0;
        if (seen[i]) continue;
        do {
            seen[e] = true;
            sz++;
            e = (uint32_t)(((uint64_t)e * qm) % np);
        } while (e != i && sz <= np);
        sizes[ns++] = sz;
    }
    for (i = 0; i < ns; i++) {
        const double t = exp2(-(double)sizes[i] * log2q);
        lsum += log1p(-t);
        if (sizes[i] < mind) {
            mind = sizes[i];
            cnt_min = 0;
        }
        if (sizes[i] == mind) cnt_min++;
    }
    ps = -expm1(lsum);
    if (log10_out) {
        if (ps > 0.0) *log10_out = log10(ps);
        else *log10_out = log10((double)(cnt_min ? cnt_min : 1u)) - (double)mind * log2q * 0.30102999566398119521;
    }
    return ps;
}

static const char *device_name(batch_device d) { return d == BATCH_GPU ? "GPU" : d == BATCH_CPU ? "CPU" : "auto"; }

const char *est_rate_source_name(est_rate_source s)
{
    switch (s) {
    case EST_RATE_SMALL: return "small-job cost model, not measured";
    case EST_RATE_MODEL: return "cost model: other jobs are running";
    case EST_RATE_MEASURED: return "measured now";
    case EST_RATE_CACHED: return "measured earlier this session";
    case EST_RATE_SCALED: return "scaled from a measurement with more chains";
    default: return "none";
    }
}

static void fmt_seconds(double s, char *buf, size_t n)
{
    if (!(s >= 0.0) || !isfinite(s)) snprintf(buf, n, "unknown");
    else if (s < 1.0) snprintf(buf, n, "%.2f s", s);
    else if (s < 120.0) snprintf(buf, n, "%.1f s", s);
    else if (s < 7200.0) snprintf(buf, n, "%.1f min", s / 60.0);
    else if (s < 172800.0) snprintf(buf, n, "%.1f h", s / 3600.0);
    else {
        /* %.3g printed 1.23e+03 days, and from 999.5 days on 1e+03 days: 3.21, 42.5, 1,234 days, or 1.2 x 10^9 days
           (leftovers and its review) */
        const double days = s / 86400.0;
        char d[48];
        if (days < 10.0) snprintf(d, sizeof d, "%.2f", days);
        else if (floor(days * 10.0 + 0.5) < 1000.0) snprintf(d, sizeof d, "%.1f", days);
        else if (days < 1e15) uv_fmt_u64((uint64_t)floor(days + 0.5), d, sizeof d);
        else uv_fmt_sci(log10(days), 1, d, sizeof d);
        snprintf(buf, n, "%s days", d);
    }
}

/* (leftovers) a size of 1,000-1,023 of a unit takes the next one, so no number has four digits without a separator;
   the unit is chosen from the value as printed (the review: 999.6 KB printed "1000 KB") */
static void fmt_bytes(double b, char *buf, size_t n)
{
    if (floor(b / 1024.0 + 0.5) < 1000.0) snprintf(buf, n, "%.0f KB", b / 1024.0);
    else if (floor(b / 1048576.0 * 10.0 + 0.5) < 10000.0) snprintf(buf, n, "%.1f MB", b / 1048576.0);
    else if (floor(b / 1073741824.0 * 100.0 + 0.5) < 100000.0) snprintf(buf, n, "%.2f GB", b / 1073741824.0);
    else {
        char d[48];
        uv_fmt_u64((uint64_t)floor(b / (1024.0 * 1024.0 * 1024.0) + 0.5), d, sizeof d);
        snprintf(buf, n, "%s GB", d);
    }
}

/* a count for the estimate text: 1,380 below a million, else 5.40 x 10^8 (superscript, as the panels) */
static void fmt_amount(double v, char *buf, size_t n)
{
    if (!(v >= 0.0) || !isfinite(v)) snprintf(buf, n, "?");
    else if (v < 1e6) uv_fmt_u64((uint64_t)floor(v + 0.5), buf, n);
    else uv_fmt_sci(log10(v), 2, buf, n);
}

/* a cached (idle) rate for (p, k, n, device, chains) without measuring (chains: GPU entries only; 0 for the CPU) */
static bool bench_find(uint32_t p, uint32_t k, uint32_t n, batch_device dev, uint32_t chains, double *rate, double *fixed,
                       bool *bound)
{
    uint32_t i;
    bool found = false;
    if (dev != BATCH_GPU) chains = 0;
    bench_lock();
    for (i = 0; i < g_bench_n; i++)
        if (g_bench[i].p == p && g_bench[i].k == k && g_bench[i].n == n && g_bench[i].dev == (uint32_t)dev &&
            g_bench[i].chains == chains) {
            *rate = g_bench[i].rate;
            if (fixed) *fixed = g_bench[i].fixed;
            if (bound) *bound = g_bench[i].bound;
            found = true;
            break;
        }
    gfx_mutex_unlock(&g_bench_lock);
    return found;
}

/* bench_find, and for the GPU also the rate measured with more chains, scaled down to this count (the GPU's rate grows
 * about linearly with the chain count below its capacity): "Sample fewer" then needs no new measurement on the main
 * thread. A rate measured with fewer chains is never scaled up (the capacity is unknown). */
static bool bench_find_any(uint32_t p, uint32_t k, uint32_t n, batch_device dev, uint32_t chains, double *rate, double *fixed,
                           bool *bound, uint32_t *measured_chains)
{
    uint32_t i, best = UINT32_MAX;
    if (measured_chains) *measured_chains = chains;
    if (bench_find(p, k, n, dev, chains, rate, fixed, bound)) return true;
    if (dev != BATCH_GPU || !chains) return false;
    bench_lock();
    for (i = 0; i < g_bench_n; i++)
        if (g_bench[i].p == p && g_bench[i].k == k && g_bench[i].n == n && g_bench[i].dev == (uint32_t)BATCH_GPU &&
            g_bench[i].chains > chains && (best == UINT32_MAX || g_bench[i].chains < g_bench[best].chains))
            best = i;
    if (best != UINT32_MAX) {
        *rate = g_bench[best].rate * (double)chains / (double)g_bench[best].chains;
        if (fixed) *fixed = g_bench[best].fixed;
        if (bound) *bound = g_bench[best].bound;
        if (measured_chains) *measured_chains = g_bench[best].chains;
    }
    gfx_mutex_unlock(&g_bench_lock);
    return best != UINT32_MAX;
}

static bool bench_lookup(uint32_t p, uint32_t k, uint32_t n, batch_device dev, uint32_t chains, double *rate)
{
    return bench_find_any(p, k, n, dev, chains, rate, NULL, NULL, NULL);
}

/* the throughput measurement of an estimate, run as a task (universe_estimate_prepare): it touches no universe struct,
 * only the session cache (bench_rate, under its lock). job_work: the rounds of the batch (the GPU's benchmark stops
 * early when the batch is short) */
typedef struct { uint32_t p, k, n, chains; batch_device dev; double job_work; gfx_task *task; } bench_task;

static void bench_task_fn(void *arg)
{
    bench_task *T = (bench_task *)arg;
    const uint32_t epoch0 = gfx_atomic_load_u32(&g_job_epoch);
    double r = bench_rate(T->p, T->k, T->n, T->dev, T->chains, T->job_work, NULL, NULL);
    if (!(r > 0.0) && T->dev != BATCH_CPU && gfx_atomic_load_u32(&g_job_epoch) == epoch0)
        (void)bench_rate(T->p, T->k, T->n, BATCH_CPU, 0u, T->job_work, NULL, NULL);   /* the GPU cannot run it: the CPU's */
}

static void bench_task_drop(universe *U)
{
    bench_task *T = U && U->jobs ? (bench_task *)U->jobs->bench : NULL;
    if (!T) return;
    if (T->task) {
        gfx_task_wait(T->task);
        gfx_task_release(T->task);
    }
    free(T);
    U->jobs->bench = NULL;
}

double universe_solar_memory(letter_mode letters, uint32_t n, uint32_t w, uint32_t planets)
{
    /* one opened solar system of `planets` planets: chain rows (+ growth) and flags, the letters of the three streams
     * (runes: ~1.6 letters per value plus an 8-byte source index each; the streams stop at 16M values, runes 4M), the
     * field values kept for small streams, planet visuals + the renderer's copy + label grid, word hits */
    const bool runes = letters == LET_RUNES29;
    const double maxv = (double)universe_stream_max_values(letters), lb = runes ? 1.6 * 9.0 : 1.0, c = (double)planets;
    const uint32_t m2 = mat_minor2_count(n);
    const double per[3] = { (double)n, 1.0, (double)m2 };
    double sum = 0.0;
    int k;
    for (k = 0; k < 3; k++) sum += fmin(c * per[k], maxv) * lb;
    /* measured private bytes (polish-a, 4x4 GF(2^8) / GF(2^16)): 64 MB for a 200,000-planet capped chain, 458 MB for
     * 2M, 4.16 GB for 20M; the terms below gave 64 / 409 / 3,640 MB. The rest is the statistics' working copy of the
     * longest stream (shuffles) and heap kept by the allocator: + 2 bytes per MICRO letter, x 1.1 */
    return 1.1 * (c * n * w * 4.0 * 2.0 + c +                                          /* rows, flags */
                  sum +                                                                  /* stream letters */
                  fmin(c * n * w * 4.0, 4194304.0) + fmin(c * w * 4.0, 33554432.0) +
                  fmin(c * m2 * w * 4.0, 16777216.0) +                                  /* values kept */
                  c * ((double)sizeof(planet_vis) + 64.0 + 8.0) +                        /* visuals, GPU copy, grid */
                  c * 16.0 +                                                             /* word hits */
                  2.0 * fmin(c * (double)m2, maxv) * lb);                                /* statistics working copy */
}

/* what an estimate is for: the applied row (NULL), or a draft row (n, its largest symbol; never measures, never reads
 * the summaries: universe_estimate_row) */
typedef struct { uint32_t n; uint64_t row_max; } est_draft;

/* universe_estimate; with plan != NULL it stops where the benchmark would run: returns true (and fills plan) when a
 * measurement is needed (not tiny work, no usable cached rate), false otherwise (E is then incomplete) */
static bool estimate_impl(universe *U, uint32_t gi, galaxy_estimate *E, bench_task *plan, const est_draft *draft);

void universe_estimate(universe *U, uint32_t gi, galaxy_estimate *E) { (void)estimate_impl(U, gi, E, NULL, NULL); }

void universe_estimate_row(universe *U, uint32_t gi, uint32_t n, uint64_t row_max, galaxy_estimate *E)
{
    est_draft d;
    d.n = n < 2u ? 2u : (n > MAT_MAX_N ? MAT_MAX_N : n);
    d.row_max = row_max;
    (void)estimate_impl(U, gi, E, NULL, &d);
}

/* a detached job (an orphan) has not stopped yet */
static bool orphans_running(const universe *U)
{
    const ujob *J;
    for (J = U->jobs->orphans; J; J = J->next)
        if (J->task && !gfx_task_done(J->task)) return true;
    return false;
}

bool universe_jobs_alive(const universe *U)
{
    if (!U || !U->jobs) return false;
    return U->jobs->head != NULL || orphans_running(U);
}

bool universe_estimate_prepare(universe *U, uint32_t gi)
{
    bench_task *T;
    galaxy_estimate *E;
    bool need;
    if (!U || !U->jobs || !U->g || gi >= U->ng || !U->pool) return false;
    T = (bench_task *)U->jobs->bench;
    if (T) {
        if (T->task && !gfx_task_done(T->task)) return true;          /* one measurement at a time */
        bench_task_drop(U);                                            /* finished: its rate is in the cache */
    }
    T = (bench_task *)calloc(1, sizeof *T);
    E = (galaxy_estimate *)malloc(sizeof *E);
    if (!T || !E) {
        free(T);
        free(E);
        return false;                                                  /* the estimate measures synchronously */
    }
    need = estimate_impl(U, gi, E, T, NULL);
    free(E);
    if (!need) {
        free(T);
        return false;
    }
    T->task = gfx_task_submit(U->pool, bench_task_fn, T);
    if (!T->task) {
        free(T);
        return false;
    }
    U->jobs->bench = T;
    return true;
}

static bool estimate_impl(universe *U, uint32_t gi, galaxy_estimate *E, bench_task *plan, const est_draft *draft)
{
    const galaxy *g;
    uint32_t n, w, cap, chains, measured = 0, n_systems;
    uint64_t q = 0, row_max;
    bool table, tiny = false, model = false, busy, bound = false;
    double rate = 0.0, fixed = 0.0, lps = 0.0, per_chain, t_model, par, share;
    est_rate_source src = EST_RATE_NONE;
    mgfe_batch_desc d;
    char cnt[64], tc[32], cp[32], er[64], rt[224], tt[48], mb[32], eb[160], wk[64], idl[200] = "";
    if (!E) return false;
    memset(E, 0, sizeof *E);
    if (!U || !U->g || gi >= U->ng) {
        snprintf(E->text, sizeof E->text, "estimate: no such galaxy");
        return false;
    }
    g = &U->g[gi];
    n = draft ? draft->n : uv_matrix_n(U);
    row_max = draft ? draft->row_max : U->row.max_sym;
    E->irr_log10 = g->irr_log10;
    E->irr_exact = g->irr_exact;
    E->irr_exact_valid = g->irr_exact_valid;
    if (g->k == 1) E->to_compute = 1;
    else if (g->irr_exact_valid && g->irr_exact <= U->set.enum_limit) E->to_compute = (uint32_t)g->irr_exact;
    else {
        E->sampled = true;
        E->to_compute = U->set.sample_count;
        if (g->irr_exact_valid && g->irr_exact < E->to_compute) E->to_compute = (uint32_t)g->irr_exact;
    }
    if (g->solars && g->n_solar) {
        /* the rest of an open; a draft row recomputes every listed solar system, whatever the applied row computed
           (a finished galaxy holds every summary of the OLD row) */
        E->to_compute = draft ? g->n_solar : g->n_solar - (g->summaries_done < g->n_solar ? g->summaries_done : g->n_solar);
        E->sampled = g->sampled;
    } else if (draft && g->released && g->n_released) {
        E->to_compute = g->n_released;
        E->sampled = g->sampled;
    }
    /* SPEC 2.6: literal numbers all below p are constants of GF(p) inside GF(p^k): every solar system runs the identical
       chain, so the galaxy job computes one chain on the CPU and copies its result */
    n_systems = E->to_compute;
    E->identical = U->set.map == MAP_DIRECT && g->k > 1 && row_max < (uint64_t)g->p;
    if (E->identical && E->to_compute > 1) E->to_compute = 1;
    cap = uv_planet_cap(&U->set, g->p, g->k);
    E->planet_cap = cap;
    table = g->k == 1 || (gfx_ipow_u64(g->p, g->k, &q) && q <= GF_TABLE_MAX_Q);
    w = table ? 1u : g->k;
    E->p_singular = p_singular_of(g->p, g->k, n, g->log2q, &lps);
    E->expected_rounds = E->p_singular > 0.0 ? fmin((double)cap, 1.0 / E->p_singular) : (double)cap;
    /* a chain that blocks runs about 1/P rounds; one that does not (a ring longer than the limit, or a long ring) runs
     * to the planet limit. When the limit lies beyond the typical block, count half of the chains at the limit (GF(2^16):
     * 2,031 of 4,080 chains capped; a raised limit made the old estimate 0.51 s against 71 s): an "up to" estimate */
    per_chain = (double)cap > 1.0001 * E->expected_rounds ? 0.5 * E->expected_rounds + 0.5 * (double)cap : E->expected_rounds;
    E->rounds_total = (double)E->to_compute * per_chain;
    /* detached jobs (orphans of a row change) still use the cores or the GPU: no measurement then either (a rate measured
       on a loaded machine would be cached as an idle one) */
    busy = U->jobs && (U->jobs->head || orphans_running(U));

    memset(&d, 0, sizeof d);
    d.abi_version = MGFE_GPU_ABI_VERSION;
    d.p = g->p;
    d.k = g->k;
    d.n = n;
    d.rule = (uint32_t)U->set.rule;
    d.max_planets = cap;
    d.count = E->to_compute ? E->to_compute : 1u;
    if (U->set.device == BATCH_AUTO) E->device = batch_auto_device(&d);
    else if (U->set.device == BATCH_GPU && !gpu_is_loaded()) E->device = BATCH_CPU;
    else E->device = U->set.device;
    if (E->identical) E->device = BATCH_CPU;                  /* the one chain runs on the CPU (gal_batch) */
    /* obviously tiny work needs no benchmark (each first open of a galaxy froze the UI ~90 ms measuring): a model of
     * the cost of one round on one thread (round_cost_model, calibrated per field kind), taken 10x pessimistic; below a
     * tenth of the dialog threshold (at most 0.3 s) the galaxy opens at once */
    t_model = round_cost_model(g->p, g->k, n, w);
    E->solar_seconds = per_chain * t_model;                   /* one chain on one thread, by the cost model */
    /* the chains of a galaxy run in parallel (one per thread): the model time is the work spread over the threads.
     * GF(2^8): 3.0e6 rounds x 42 ns / 24 = 5.3 ms (measured 3 ms) - no benchmark freeze; GF(2^16): 5.4e8 rounds, about
     * 1.2 s - measured (once per field size and device, cached). t_model and the CPU's measured rate hold while every
     * thread works; fewer chains than physical cores each get a whole core, about twice an SMT thread's speed (one chain
     * of GF(2^32 - 5): 5.2 x 10^6 rounds/s; the 24-thread machine 6.6 x 10^7 on 12 cores), so they get the share
     * chains / cores of the machine (leftovers: it was chains / threads, and before that the whole machine) */
    share = fmin(1.0, (double)(E->to_compute ? E->to_compute : 1u) / fmax(1.0, (double)gfx_core_count()));
    par = (double)gfx_cpu_count() * share;                     /* thread-equivalents at full load */
    tiny = E->rounds_total * t_model / par * 10.0 < fmin(0.3, 0.1 * U->set.heavy_seconds);
    /* the GPU is measured at the batch's own chain count, as its rate grows with the count (GF(3301^40): 3.2 x 10^5
     * rounds/s with 256 chains, 1.3 x 10^6 with 1,024; a 256-chain rate was never scaled up); the CPU's rate is the
     * whole machine's and gets the share above */
    chains = E->to_compute ? E->to_compute : 1u;
    measured = chains;
    if (plan) {
        /* universe_estimate_prepare: would the estimate measure now? Never while jobs run (the measurement would share
         * the cores / the GPU with them); a GPU rate of 0 falls back to the CPU's */
        double r = 0.0;
        if (tiny || busy) return false;
        if (bench_lookup(g->p, g->k, n, E->device, chains, &r) &&
            (r > 0.0 || E->device == BATCH_CPU || bench_lookup(g->p, g->k, n, BATCH_CPU, 0u, &r)))
            return false;
        plan->p = g->p;
        plan->k = g->k;
        plan->n = n;
        plan->dev = E->device;
        plan->chains = chains;
        plan->job_work = E->rounds_total;
        return true;
    }
    if (tiny) {
        rate = par / t_model;
        src = EST_RATE_SMALL;
    } else {
        /* an idle rate from the cache, else a measurement when nothing runs, else (jobs running, or the measurement was
         * spoiled by a job that started meanwhile) the cost model, flagged so that the dialog measures once idle */
        bool have = bench_find_any(g->p, g->k, n, E->device, chains, &rate, &fixed, &bound, &measured);
        src = have ? (measured != chains ? EST_RATE_SCALED : EST_RATE_CACHED) : EST_RATE_MEASURED;
        if (!have && !busy && !draft) {                       /* a draft's estimate never measures */
            rate = bench_rate(g->p, g->k, n, E->device, chains, E->rounds_total, &fixed, &bound);
            have = rate > 0.0 || bench_find(g->p, g->k, n, E->device, chains, &rate, &fixed, &bound);
        }
        if (have && !(rate > 0.0) && E->device != BATCH_CPU) {
            /* the GPU cannot run this field (measured 0): the CPU computes it */
            E->device = BATCH_CPU;
            fixed = 0.0;
            bound = false;
            measured = chains;
            have = bench_lookup(g->p, g->k, n, BATCH_CPU, 0u, &rate);
            src = have ? EST_RATE_CACHED : EST_RATE_MEASURED;
            if (!have && !busy && !draft) {
                rate = bench_rate(g->p, g->k, n, BATCH_CPU, 0u, E->rounds_total, NULL, NULL);
                have = rate > 0.0;
            }
        }
        if (!have || !(rate > 0.0)) {
            model = true;
            fixed = 0.0;
            bound = false;
            src = EST_RATE_MODEL;
            rate = bench_model(g->p, g->k, n, w, E->device, chains);
        }
        /* the CPU's rate keeps every thread busy: fewer chains than cores leave cores idle (the one chain of a prime
           field with a 20M-planet limit: estimated 0.35 s from the machine's rate, it ran 3.9 s) */
        if (rate > 0.0 && E->device == BATCH_CPU) rate *= share;
    }
    E->rate_model = model;
    E->rate_source = rate > 0.0 ? src : EST_RATE_NONE;
    E->rate_bound = bound && E->device == BATCH_GPU;
    E->rate_chains = E->device == BATCH_GPU ? measured : 0u;
    E->rounds_per_sec = rate;
    /* the GPU's rate is per round; one batch call also has a fixed cost (allocation, the Rabin test of every modulus) */
    E->fixed_seconds = E->device == BATCH_GPU ? fixed : 0.0;
    E->est_seconds = rate > 0.0 ? E->fixed_seconds + E->rounds_total / rate : -1.0;
    E->mem_bytes = universe_solar_memory(U->set.letters, n, w, cap);
    E->heavy = E->est_seconds > U->set.heavy_seconds || E->est_seconds < 0.0;

    uv_fmt_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);
    uv_fmt_u64(E->to_compute, tc, sizeof tc);
    uv_fmt_u64(cap, cp, sizeof cp);
    if (E->p_singular > 0.0) uv_fmt_sci(log10(E->p_singular), 2, er, sizeof er);
    else uv_fmt_sci(lps, 2, er, sizeof er);
    fmt_amount(E->rounds_total, wk, sizeof wk);
    if (tiny) snprintf(rt, sizeof rt, "a small job: not measured");
    else if (rate > 0.0) {
        char r1[48];
        fmt_amount(rate, r1, sizeof r1);
        if (model && draft && !busy)
            snprintf(rt, sizeof rt, "about %s rounds/s on the %s by a cost model (a row not applied yet: nothing is "
                     "measured)", r1, device_name(E->device));
        else if (model)
            snprintf(rt, sizeof rt, "about %s rounds/s on the %s by a cost model: other jobs are running; measured once "
                     "they finish", r1, device_name(E->device));
        else if (E->device == BATCH_GPU && measured != chains) {
            char c1[32], c2[32];
            uv_fmt_u64(chains, c1, sizeof c1);
            uv_fmt_u64(measured, c2, sizeof c2);
            snprintf(rt, sizeof rt, "%s%s rounds/s on the GPU for %s chain%s, scaled from %s measured%s", E->rate_bound ? "at least " : "",
                     r1, c1, chains == 1 ? "" : "s", c2, E->rate_bound ? " (a bound)" : "");
        } else if (E->device == BATCH_GPU && E->rate_bound) {
            /* (leftovers) the benchmark's fit never separated the rounds from the fixed cost of a call */
            char c1[32];
            uv_fmt_u64(chains, c1, sizeof c1);
            snprintf(rt, sizeof rt, "at least %s rounds/s on the GPU with %s chain%s: a bound, the fixed cost of each call "
                     "hid the time per round", r1, c1, chains == 1 ? "" : "s");
        } else if (E->device == BATCH_GPU) {
            char c1[32];
            uv_fmt_u64(chains, c1, sizeof c1);
            snprintf(rt, sizeof rt, "%s rounds/s measured on the GPU with %s chain%s", r1, c1, chains == 1 ? "" : "s");
        } else
            snprintf(rt, sizeof rt, "%s rounds/s measured on the %s", r1, device_name(E->device));
    } else snprintf(rt, sizeof rt, "throughput unmeasured");
    {
        char t1[40];
        fmt_seconds(E->est_seconds, t1, sizeof t1);
        snprintf(tt, sizeof tt, "%s%s", E->rate_bound ? "up to " : "", t1);   /* a bound: "up to 25.2 s" */
    }
    fmt_bytes(E->mem_bytes, mb, sizeof mb);
    {
        /* expected rounds before a block: the uncapped 1/P, and what the cap makes of it */
        const double inv = E->p_singular > 0.0 ? 1.0 / E->p_singular : 0.0;
        const double l10 = E->p_singular > 0.0 ? -log10(E->p_singular) : -lps;
        char ex[64];
        if (l10 < 6.0) uv_fmt_u64((uint64_t)floor(inv + 0.5), ex, sizeof ex);
        else uv_fmt_sci(l10, 1, ex, sizeof ex);
        if (inv > 0.0 && inv < (double)cap)
            snprintf(eb, sizeof eb, "\xE2\x89\x88 %s rounds before a block", ex);
        else
            snprintf(eb, sizeof eb, "\xE2\x89\x88 %s rounds before a block, far beyond the limit", ex);
    }
    {
        char irrline[200], capline[200];
        if (g->k == 1) snprintf(irrline, sizeof irrline, "%s: 1 solar system (the integers mod %u, SPEC 1.2)", g->name, g->p);
        else if (g->irr_exact_valid && g->irr_exact < 1000000000000000ull)
            snprintf(irrline, sizeof irrline, "%s: %s irreducible polynomial%s (exact)", g->name, cnt,
                     g->irr_exact == 1 ? "" : "s");
        else snprintf(irrline, sizeof irrline, "%s: %s irreducible polynomials (log10 N = %.4f)", g->name, cnt, g->irr_log10);
        if (!(E->p_singular > 0.0) || 1.0 / E->p_singular >= (double)cap)
            snprintf(capline, sizeof capline, "chains run to the limit of %s planets unless a ring closes first", cp);
        else
            snprintf(capline, sizeof capline, "rings and long chains run up to the limit of %s planets (the work counts half "
                     "of the chains at the limit)", cp);
        if (E->identical && n_systems > 1) {
            char ns[32];
            uv_fmt_u64(n_systems, ns, sizeof ns);
            uv_fmt_u64(n_systems, tc, sizeof tc);
            snprintf(idl, sizeof idl, "\nAll %s solar systems run the identical chain (the row lies in GF(%u), SPEC 2.6): one "
                     "chain is computed.", ns, g->p);
        }
        snprintf(E->text, sizeof E->text,
                 "%s\n"
                 "%s %s solar system%s; planet limit %s per chain (%u\xC3\x97%u, rule %s)\n"
                 "P(random circulant singular) = %s \xE2\x86\x92 expected %s; %s\n"
                 "Work up to about %s rounds (%s)\n"
                 "Estimated time %s (estimate); memory per opened solar system up to %s%s",
                 irrline, E->sampled ? "Deterministic sample of" : "Computing all", tc, n_systems == 1 ? "" : "s", cp,
                 n, n, chain_rule_name(U->set.rule), er, eb, capline, wk, rt, tt, mb, idl);
    }
    return false;
}

/* ================================================================================================
 * jobs: bookkeeping
 * ============================================================================================== */

static void job_free(ujob *J)
{
    if (!J) return;
    if (J->G) uv_gal_job_free(J->G);
    if (J->S) uv_sol_job_free(J->S);
    free(J);
}

static void job_append(universe *U, ujob *J)
{
    ujob **pp = &U->jobs->head;
    while (*pp) pp = &(*pp)->next;
    J->next = NULL;
    *pp = J;
}

static ujob *galaxy_job(const universe *U, uint32_t gi)
{
    ujob *J;
    for (J = U->jobs->head; J; J = J->next)
        if (J->kind == UJ_GALAXY && J->gi == gi) return J;
    return NULL;
}

bool uv_job_pending(const universe *U, uint32_t gi, uint32_t si)
{
    const ujob *J;
    if (!U || !U->jobs) return false;
    for (J = U->jobs->head; J; J = J->next)
        if (J->kind != UJ_GALAXY && J->gi == gi && J->si == si) return true;
    return false;
}

static void jobs_cancel_wait_all(universe *U)
{
    ujob *J = U->jobs->head;
    for (; J; J = J->next) gfx_atomic_store_int(&J->cancel, 1);
    J = U->jobs->head;
    while (J) {
        ujob *nx = J->next;
        if (J->task) {
            gfx_task_wait(J->task);
            gfx_task_release(J->task);
        }
        job_free(J);
        J = nx;
    }
    U->jobs->head = NULL;
    for (J = U->jobs->orphans; J; J = J->next) gfx_atomic_store_int(&J->cancel, 1);
    J = U->jobs->orphans;
    while (J) {
        ujob *nx = J->next;
        if (J->task) {
            gfx_task_wait(J->task);
            gfx_task_release(J->task);
        }
        job_free(J);
        J = nx;
    }
    U->jobs->orphans = NULL;
}

/* cancel every job and let it stop on its own (universe_poll frees it): the main thread does not wait. Jobs never
   touch galaxy or solar structs (their inputs are copies), so the galaxies may be reset right away. */
static void jobs_cancel_detach_all(universe *U)
{
    ujob *J = U->jobs->head, *last = NULL;
    for (; J; J = J->next) {
        gfx_atomic_store_int(&J->orphaned, 1);   /* before the cancel: a job that sees the cancel also sees this */
        gfx_atomic_store_int(&J->cancel, 1);
        last = J;
    }
    if (last) {
        last->next = U->jobs->orphans;
        U->jobs->orphans = U->jobs->head;
        U->jobs->head = NULL;
    }
}

/* free the detached jobs whose tasks have stopped */
static void jobs_reap_orphans(universe *U)
{
    ujob **pp = &U->jobs->orphans;
    while (*pp) {
        ujob *J = *pp;
        if (J->task && !gfx_task_done(J->task)) {
            pp = &J->next;
            continue;
        }
        *pp = J->next;
        if (J->task) gfx_task_release(J->task);
        J->task = NULL;
        job_free(J);
    }
}

static int job_start(universe *U, ujob *J, gfx_task_fn fn)
{
    gfx_atomic_inc_u32(&g_job_epoch);           /* a throughput measurement running now is spoiled (bench_rate) */
    J->t0 = gfx_now();
    J->task = gfx_task_submit(U->pool, fn, J);
    if (!J->task) return GFX_ERR_NOMEM;
    job_append(U, J);
    return GFX_OK;
}

/* ================================================================================================
 * jobs: submission
 * ============================================================================================== */

int universe_open_galaxy(universe *U, uint32_t gi)
{
    galaxy *g;
    ugal_job *G;
    ujob *J;
    uint32_t i, missing = 0;
    galaxy_state prev;
    int rc;
    if (!U || !U->jobs || !U->g || gi >= U->ng) return GFX_ERR_ARG;
    g = &U->g[gi];
    if (g->hidden) return GFX_ERR_RANGE;                      /* the row does not fit (SPEC 2.5): nothing may fold */
    g->visited = true;
    if (galaxy_job(U, gi)) return GFX_OK;                     /* already running */
    universe_restore_listing(U, gi);                          /* a released listing comes back without computing */
    if (g->solars && g->state == GS_COMPLETE) return GFX_OK;  /* nothing left to do */

    G = (ugal_job *)calloc(1, sizeof *G);
    J = (ujob *)calloc(1, sizeof *J);
    if (!G || !J) {
        free(G);
        free(J);
        return GFX_ERR_NOMEM;
    }
    J->G = G;
    J->kind = UJ_GALAXY;
    J->gi = gi;
    J->si = UINT32_MAX;
    J->gen = U->jobs->gp[gi].gen;
    G->p = g->p;
    G->k = g->k;
    G->n = uv_matrix_n(U);
    G->set = U->set;
    G->rc = GFX_OK;
    /* SPEC 2.6: literal numbers below p are constants of GF(p): every chain of the galaxy is the same */
    G->identical = U->set.map == MAP_DIRECT && g->k > 1 && U->row.max_sym < (uint64_t)g->p;
    if (!uv_symbols_copy_n(&G->sym, &U->sym, U->row.m)) {     /* the literal row: the first row.m symbols */
        job_free(J);
        return GFX_ERR_NOMEM;
    }
    if (g->solars && g->n_solar) {
        /* resume: summarise the solar systems that have no summary yet */
        for (i = 0; i < g->n_solar; i++)
            if (!g->solars[i].summary_valid) missing++;
        if (missing == 0) {
            job_free(J);
            g->state = GS_COMPLETE;
            return GFX_OK;
        }
        G->do_list = false;
        G->count = missing;
        G->irrs = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)missing * (g->k + 1u));
        G->solar_index = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)missing);
        G->res = (mgfe_batch_result *)calloc(missing, sizeof(mgfe_batch_result));
        if (!G->irrs || !G->solar_index || !G->res) {
            job_free(J);
            return GFX_ERR_NOMEM;
        }
        missing = 0;
        for (i = 0; i < g->n_solar; i++)
            if (!g->solars[i].summary_valid) {
                memcpy(G->irrs + (size_t)missing * (g->k + 1u), g->solars[i].irr, sizeof(uint32_t) * (g->k + 1u));
                G->solar_index[missing++] = i;
            }
        J->list_installed = true;
    } else {
        G->do_list = true;
    }
    prev = g->state;
    g->state = G->do_list ? GS_LISTING : GS_COMPUTING;
    rc = job_start(U, J, uv_galaxy_task);
    if (rc != GFX_OK) {
        g->state = prev;
        job_free(J);
        return rc;
    }
    g->progress = 0;
    g->cancel = 0;
    g->error[0] = '\0';
    return GFX_OK;
}

static uint32_t solar_layout_seed(const galaxy *g, const solar *s)
{
    uint64_t h = 0xCBF29CE484222325ull;
    uint32_t i;
    h = gfx_hash_mix(h, g->seed);
    for (i = 0; i <= g->k; i++) h = gfx_hash_mix(h, s->irr[i]);
    return uv_hash32((uint32_t)(h ^ (h >> 32))) | 1u;
}

int universe_open_solar(universe *U, uint32_t gi, uint32_t si)
{
    galaxy *g;
    solar *s;
    usol_job *S;
    ujob *J;
    int rc;
    if (!U || !U->jobs || !U->g || gi >= U->ng) return GFX_ERR_ARG;
    g = &U->g[gi];
    if (g->hidden) return GFX_ERR_RANGE;                      /* the row does not fit (SPEC 2.5) */
    if (!universe_galaxy_listed(g) || si >= g->n_solar) return GFX_ERR_ARG;
    s = &g->solars[si];
    if (uv_job_pending(U, gi, si)) return GFX_OK;
    /* complete = a chain that was not cancelled, with its streams (a cancel keeps the planets only) */
    if (s->state == SS_READY && s->chain.count && s->chain.status != CH_CANCELLED && s->xs[XS_ROW].text) return GFX_OK;

    S = (usol_job *)calloc(1, sizeof *S);
    J = (ujob *)calloc(1, sizeof *J);
    if (!S || !J) {
        free(S);
        free(J);
        return GFX_ERR_NOMEM;
    }
    J->S = S;
    J->kind = UJ_SOLAR;
    J->gi = gi;
    J->si = si;
    J->gen = U->jobs->gp[gi].gen;
    S->p = g->p;
    S->k = g->k;
    S->n = uv_matrix_n(U);
    memset(S->irr, 0, sizeof S->irr);
    memcpy(S->irr, s->irr, sizeof(uint32_t) * (g->k + 1u));     /* the pool holds k + 1 coefficients */
    S->set = U->set;
    S->D = U->D;
    S->tilt[0] = g->tilt[0];
    S->tilt[1] = g->tilt[1];
    S->layout_seed = solar_layout_seed(g, s);
    S->expect_planets = s->summary_valid ? summary_planets(&s->summary) : 0;
    S->rc = GFX_OK;
    if (!uv_symbols_copy_n(&S->sym, &U->sym, U->row.m)) {     /* the literal row: the first row.m symbols */
        job_free(J);
        return GFX_ERR_NOMEM;
    }
    rc = job_start(U, J, uv_solar_task);
    if (rc != GFX_OK) {
        job_free(J);
        return rc;
    }
    if (s->state == SS_READY) uv_solar_free_heavy(s);         /* a cancelled partial chain is recomputed */
    s->state = SS_COMPUTING;
    s->progress = 0;
    s->cancel = 0;
    s->error[0] = '\0';
    g->list_version++;
    return GFX_OK;
}

static int chain_deep_copy(chain_t *dst, const chain_t *src)
{
    const size_t rl = (size_t)src->n * (src->F ? src->F->w : 1u);
    *dst = *src;
    dst->rows = NULL;
    dst->flags = NULL;
    dst->capacity = src->count;
    if (src->count) {
        dst->rows = (gf_limb *)malloc(sizeof(gf_limb) * rl * src->count);
        dst->flags = (uint8_t *)malloc(src->count);
        if (!dst->rows || !dst->flags) {
            free(dst->rows);
            free(dst->flags);
            dst->rows = NULL;
            dst->flags = NULL;
            return GFX_ERR_NOMEM;
        }
        memcpy(dst->rows, src->rows, sizeof(gf_limb) * rl * src->count);
        memcpy(dst->flags, src->flags, src->count);
    }
    dst->F = NULL;
    return GFX_OK;
}

int universe_extend_backward(universe *U, uint32_t gi, uint32_t si, uint32_t max_back)
{
    galaxy *g;
    solar *s;
    usol_job *S;
    ujob *J;
    int rc;
    if (!U || !U->jobs || !U->g || gi >= U->ng) return GFX_ERR_ARG;
    g = &U->g[gi];
    if (!g->solars || si >= g->n_solar) return GFX_ERR_ARG;
    s = &g->solars[si];
    if (s->state != SS_READY || !s->chain.count) return GFX_ERR_ARG;
    if (s->chain.rule != RULE_INV && s->chain.rule != RULE_INV_STRICT) return GFX_ERR_UNSUPPORTED;
    if (s->chain.status != CH_BLOCKED && s->chain.status != CH_CAPPED) return GFX_ERR_UNSUPPORTED;
    if (s->chain.back_root_found) return GFX_OK;
    if (uv_job_pending(U, gi, si)) return GFX_OK;
    if (max_back == 0) max_back = uv_planet_cap(&U->set, g->p, g->k);

    S = (usol_job *)calloc(1, sizeof *S);
    J = (ujob *)calloc(1, sizeof *J);
    if (!S || !J) {
        free(S);
        free(J);
        return GFX_ERR_NOMEM;
    }
    J->S = S;
    J->kind = UJ_EXTEND;
    J->gi = gi;
    J->si = si;
    J->gen = U->jobs->gp[gi].gen;
    S->extend = true;
    S->p = g->p;
    S->k = g->k;
    S->n = s->chain.n;
    memset(S->irr, 0, sizeof S->irr);
    memcpy(S->irr, s->irr, sizeof(uint32_t) * (g->k + 1u));     /* the pool holds k + 1 coefficients */
    S->set = U->set;
    S->D = U->D;
    S->tilt[0] = g->tilt[0];
    S->tilt[1] = g->tilt[1];
    S->layout_seed = solar_layout_seed(g, s);
    S->max_back = max_back;
    S->sinfo_in = s->sinfo;
    S->rc = GFX_OK;
    rc = chain_deep_copy(&S->chain_in, &s->chain);
    if (rc != GFX_OK) {
        job_free(J);
        return rc;
    }
    rc = job_start(U, J, uv_solar_task);
    if (rc != GFX_OK) {
        job_free(J);
        return rc;
    }
    s->cancel = 0;
    return GFX_OK;
}

void universe_cancel(universe *U, uint32_t gi)
{
    ujob *J;
    if (!U || !U->jobs) return;
    for (J = U->jobs->head; J; J = J->next) {
        if (gi != UINT32_MAX && J->gi != gi) continue;
        gfx_atomic_store_int(&J->cancel, 1);
    }
    if (gi == UINT32_MAX) lay_drop(U);                    /* and a layout switch being placed (the HUD's Cancel) */
}

/* ================================================================================================
 * jobs: installation (main thread, universe_poll)
 * ============================================================================================== */

/* stars along the galaxy's spiral arms (renderer formula, see the header comment) */
static double gauss_of(uint32_t h)
{
    const double u1 = fmax(uv_u01(uv_hash32(h ^ 0x9E3779B9u)), 1e-7), u2 = uv_u01(uv_hash32(h ^ 0x7F4A7C15u));
    return sqrt(-2.0 * log(u1)) * cos(UV_TAU * u2);
}

static void layout_stars(const galaxy *g, solar *s, uint32_t n)
{
    double U[3], V[3], N[3];
    const double phi0 = uv_u01(uv_hash32(g->seed ^ 0x1b873593u)) * UV_TAU;
    const double wind = 1.7 + 1.3 * uv_u01(uv_hash32(g->seed ^ 0xcc9e2d51u));
    const uint32_t arms = g->arms ? g->arms : 1u;
    const double R = (double)g->radius;
    uint32_t i;
    uv_disk_axes(g->tilt, U, V, N);
    for (i = 0; i < n; i++) {
        const uint32_t j = i % arms, rank = i / arms;
        const uint32_t per = (n - j + arms - 1u) / arms;
        const uint32_t h = uv_hash32(g->seed ^ uv_hash32(i * 0x9E3779B1u + 0x632BE5ABu));
        double u, rho, phi, hgt, x, y;
        int t;
        u = ((double)rank + 0.5) / (double)(per ? per : 1u);
        rho = n == 1 ? 0.30 : 0.10 + 0.82 * pow(u, 0.75);
        rho *= 1.0 + 0.05 * gauss_of(h ^ 0x51u);
        if (rho < 0.04) rho = 0.04;
        if (rho > 0.97) rho = 0.97;
        phi = phi0 + wind * log(rho) + UV_TAU * (double)j / (double)arms + gauss_of(h ^ 0x52u) * (0.30 / (double)arms);
        hgt = gauss_of(h ^ 0x53u) * 0.012;
        x = rho * cos(phi);
        y = rho * sin(phi);
        for (t = 0; t < 3; t++) s[i].local_pos[t] = (float)(R * (x * U[t] + y * V[t] + hgt * N[t]));
    }
}

static void install_listing(universe *U, ujob *J, galaxy *g)
{
    ugal_job *G = J->G;
    solar *s;
    uint32_t *pool;
    uint32_t i;
    J->list_installed = true;
    if (!G->count) return;
    s = (solar *)calloc(G->count, sizeof(solar));
    pool = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)G->count * (G->k + 1u));   /* the job keeps its own G->irrs */
    if (!s || !pool) {
        free(s);
        free(pool);
        {
            char nc[32];
            uv_fmt_u64(G->count, nc, sizeof nc);
            snprintf(g->error, sizeof g->error, "out of memory for %s solar systems", nc);
        }
        gfx_atomic_store_int(&J->cancel, 1);
        return;
    }
    memcpy(pool, G->irrs, sizeof(uint32_t) * (size_t)G->count * (G->k + 1u));
    for (i = 0; i < G->count; i++) {
        solar *x = &s[i];
        x->index = i;
        x->irr = pool + (size_t)i * (G->k + 1u);
        if (G->set.numfmt != U->set.numfmt && G->p == 2 && G->k >= 2)
            /* the number format changed while the job listed: its labels are in the format it was given */
            poly_label_fmt(G->p, G->k, x->irr, U->set.numfmt, x->label, sizeof x->label);
        else
            memcpy(x->label, G->items[i].label, sizeof x->label);
        memcpy(x->form, G->items[i].form, sizeof x->form);
        x->weight = G->items[i].weight;
        x->primitive = G->items[i].primitive;
        x->primitive_known = G->items[i].primitive_known;
        x->state = SS_LISTED;
    }
    layout_stars(g, s, G->count);
    for (i = 0; i < G->count; i++) star_update(g, &s[i]);
    free_galaxy_data(g);
    g->solars = s;
    g->irr_pool = pool;
    g->n_solar = G->count;
    g->sampled = G->sampled;
    g->state = GS_LISTED;                 /* GS_COMPUTING once the job starts its batch (universe_poll) */
    galaxy_recount(g);
    g->list_version++;
}

static void install_summaries(galaxy *g, ujob *J, uint32_t upto)
{
    ugal_job *G = J->G;
    uint32_t i;
    bool any = false;
    if (!g->solars) {
        J->installed = upto;
        return;
    }
    for (i = J->installed; i < upto && i < G->count; i++) {
        const uint32_t si = G->solar_index ? G->solar_index[i] : i;
        const mgfe_batch_result *r = &G->res[i];
        solar *s;
        if (si >= g->n_solar) continue;
        if (r->status == (uint32_t)CH_CANCELLED || r->status == (uint32_t)CH_EMPTY || r->status == (uint32_t)CH_RUNNING)
            continue;
        s = &g->solars[si];
        s->summary = *r;
        s->summary_valid = true;
        if (s->state == SS_LISTED) s->state = SS_SUMMARY;
        star_update(g, s);
        any = true;
    }
    if (upto > J->installed) J->installed = upto;
    if (any) {
        galaxy_recount(g);
        g->list_version++;
    }
}

static void install_galaxy_final(universe *U, ujob *J, galaxy *g)
{
    ugal_job *G = J->G;
    ugal_priv *P = &U->jobs->gp[J->gi];
    uint32_t i;
    bool all = true;
    if (G->do_list && !J->list_installed && gfx_atomic_load_int(&G->listed)) install_listing(U, J, g);
    if (J->list_installed) install_summaries(g, J, gfx_atomic_load_u32(&G->published));
    if (G->sinfo_valid) {
        P->sinfo = G->sinfo;
        P->sinfo_valid = true;
        P->n = G->n;
    }
    g->device_used = G->used;
    g->compute_seconds += G->seconds;
    g->list_seconds += G->list_seconds;
    g->batch_seconds += G->batch_seconds;
    if (G->count && G->rc == GFX_OK) g->identical = G->identical;   /* one chain was computed for every solar system (SPEC 2.6) */
    if (g->solars)
        for (i = 0; i < g->n_solar; i++)
            if (!g->solars[i].summary_valid) all = false;
    if (!g->solars) {
        if (G->rc == GFX_ERR_CANCELLED || gfx_atomic_load_int(&J->cancel)) {
            g->state = GS_IDLE;
            snprintf(g->error, sizeof g->error, "cancelled while listing");
        } else {
            g->state = GS_ERROR;
            if (!g->error[0])
                snprintf(g->error, sizeof g->error, "%s", G->error[0] ? G->error : gfx_err_str(G->rc != GFX_OK ? G->rc : GFX_ERR_ARG));
        }
    } else if (G->rc == GFX_OK && all) {
        g->state = GS_COMPLETE;
    } else {
        g->state = GS_PARTIAL;
        if (G->rc == GFX_ERR_CANCELLED || gfx_atomic_load_int(&J->cancel)) {
            if (!g->error[0]) {
                char d1[32], d2[32];
                uv_fmt_u64(g->summaries_done, d1, sizeof d1);
                uv_fmt_u64(g->n_solar, d2, sizeof d2);
                snprintf(g->error, sizeof g->error, "cancelled: %s of %s solar system%s summarised", d1, d2, g->n_solar == 1 ? "" : "s");
            }
        } else if (G->rc != GFX_OK) {
            snprintf(g->error, sizeof g->error, "%s", G->error[0] ? G->error : gfx_err_str(G->rc));
        }
    }
    g->progress = g->summaries_done;
    g->list_version++;
}

static void install_solar(universe *U, ujob *J, galaxy *g, solar *s)
{
    usol_job *S = J->S;
    int k;
    (void)U;
    if (S->rc != GFX_OK && !(S->cancelled && S->chain.count)) {
        if (J->kind == UJ_EXTEND && s->state == SS_READY) {
            /* the old data stays; report the failure */
            snprintf(s->error, sizeof s->error, "backward walk: %s", S->error[0] ? S->error : gfx_err_str(S->rc));
        } else {
            uv_solar_free_heavy(s);
            s->state = (S->rc == GFX_ERR_CANCELLED) ? (s->summary_valid ? SS_SUMMARY : SS_LISTED) : SS_ERROR;
            snprintf(s->error, sizeof s->error, "%s", S->error[0] ? S->error : gfx_err_str(S->rc));
            s->vis_version++;
        }
        star_update(g, s);
        g->list_version++;
        return;
    }
    if (J->kind == UJ_EXTEND && S->cancelled && s->state == SS_READY && S->chain.count >= s->chain.count) {
        /* a cancelled backward walk keeps the planets it found; the streams, words and insights of the forward part
         * stay valid once their planet indices are shifted by the planets prepended */
        const uint32_t nb = S->chain.count - s->chain.count;
        size_t i;
        for (k = 0; k < XS_COUNT; k++)
            if (s->xs[k].text) s->xs[k].first_planet += nb;
        for (i = 0; i < s->ins.n; i++)
            if (s->ins.v[i].planet != UINT32_MAX) s->ins.v[i].planet += nb;
        chain_free(&s->chain);
        free(s->pv);
        if (s->field_ready) gf_free(&s->F);
        s->F = S->F;                       /* the same field (same p, k, IRR): the streams keep pointing at s->F */
        s->field_ready = S->field_ready;
        memset(&S->F, 0, sizeof S->F);
        S->field_ready = false;
        s->chain = S->chain;
        s->chain.F = &s->F;
        memset(&S->chain, 0, sizeof S->chain);
        s->pv = S->pv;
        S->pv = NULL;
        s->orbit_extent = S->orbit_extent;
        s->vis_version++;
        {
            char bt[32];
            uv_fmt_u64(s->chain.back_rounds, bt, sizeof bt);
            snprintf(s->error, sizeof s->error, "backward walk cancelled after %s planet%s before P_0", bt,
                     s->chain.back_rounds == 1 ? "" : "s");
        }
        star_update(g, s);
        g->list_version++;
        return;
    }
    uv_solar_free_heavy(s);
    s->F = S->F;
    s->field_ready = S->field_ready;
    memset(&S->F, 0, sizeof S->F);
    S->field_ready = false;
    s->sinfo = S->sinfo;
    s->chain = S->chain;
    s->chain.F = &s->F;
    memset(&S->chain, 0, sizeof S->chain);
    s->stats = (dict_stats *)calloc(XS_COUNT, sizeof *s->stats);   /* NULL on failure: the panels show no statistics */
    for (k = 0; k < XS_COUNT; k++) {
        s->xs[k] = S->xs[k];
        if (S->xs_built[k]) s->xs[k].F = &s->F;
        memset(&S->xs[k], 0, sizeof S->xs[k]);
        s->hits[k] = S->hits[k];
        memset(&S->hits[k], 0, sizeof S->hits[k]);
        if (s->stats) s->stats[k] = S->stats[k];
    }
    s->ins = S->ins;
    memset(&S->ins, 0, sizeof S->ins);
    s->pv = S->pv;
    S->pv = NULL;
    s->orbit_extent = S->orbit_extent;
    s->vis_version++;
    s->state = SS_READY;
    s->progress = s->chain.count;
    if (S->cancelled && s->chain.status != CH_CANCELLED && s->chain.status != CH_RUNNING)
        /* the chain itself finished (blocked, ring or capped): only the streams / words were cut off */
        snprintf(s->error, sizeof s->error, "streams and words not computed (cancelled) \xE2\x80\x94 open it again to finish");
    else if (S->cancelled)
        {
            char nc[32];
            uv_fmt_u64(s->chain.count, nc, sizeof nc);
            snprintf(s->error, sizeof s->error, "cancelled after %s planet%s (partial chain)", nc, s->chain.count == 1 ? "" : "s");
        }
    else s->error[0] = '\0';
    /* a full chain also gives the summary when the batch has not delivered it (same semantics) */
    if (!s->summary_valid && !S->extend && !S->cancelled && s->chain.count &&
        (s->chain.status == CH_LOOP || s->chain.status == CH_BLOCKED || s->chain.status == CH_BLOCKED_ZERO ||
         s->chain.status == CH_CAPPED)) {
        mgfe_batch_result r;
        memset(&r, 0, sizeof r);
        r.status = (uint32_t)s->chain.status;
        r.rounds = s->chain.rounds;
        r.loop_len = s->chain.loop_len;
        r.zero_events = s->chain.zero_events;
        r.final_hash = batch_hash_row(&s->F, s->chain.n, chain_row(&s->chain, s->chain.count - 1u));
        s->summary = r;
        s->summary_valid = true;
        galaxy_recount(g);
    }
    star_update(g, s);
    g->list_version++;
}

void universe_poll(universe *U)
{
    ujob **pp;
    if (!U || !U->jobs) return;
    if (U->jobs->orphans) jobs_reap_orphans(U);
    if (U->jobs->lay || U->jobs->lay_dead) lay_poll(U);
    pp = &U->jobs->head;
    while (*pp) {
        ujob *J = *pp;
        const bool valid = J->gi < U->ng && U->jobs->gp[J->gi].gen == J->gen;
        galaxy *g = valid ? &U->g[J->gi] : NULL;
        bool done;
        if (g && g->cancel) gfx_atomic_store_int(&J->cancel, 1);
        done = gfx_task_done(J->task);
        if (J->kind == UJ_GALAXY) {
            ugal_job *G = J->G;
            if (g) {
                if (G->do_list && !J->list_installed && gfx_atomic_load_int(&G->listed)) install_listing(U, J, g);
                if (g->state == GS_LISTED && J->list_installed && gfx_atomic_load_u32(&J->phase) >= UPH_START) g->state = GS_COMPUTING;
                if (J->list_installed) install_summaries(g, J, gfx_atomic_load_u32(&G->published));
                g->progress = gfx_atomic_load_u32(&G->chunk_base) + gfx_atomic_load_u32(&G->chunk_progress);
                if (done) install_galaxy_final(U, J, g);
            }
        } else {
            solar *s = (g && g->solars && J->si < g->n_solar) ? &g->solars[J->si] : NULL;
            if (s) {
                if (s->cancel) gfx_atomic_store_int(&J->cancel, 1);
                if (J->kind == UJ_SOLAR && s->state == SS_COMPUTING) s->progress = gfx_atomic_load_u32(&J->progress);
                if (done) install_solar(U, J, g, s);
            }
        }
        if (done) {
            *pp = J->next;
            gfx_task_release(J->task);
            J->task = NULL;
            job_free(J);
            continue;
        }
        pp = &J->next;
    }
    /* cancel requests are consumed once no job of the galaxy is left */
    {
        uint32_t i;
        for (i = 0; i < U->ng; i++) {
            galaxy *g = &U->g[i];
            if (g->cancel) {
                const ujob *J;
                bool any = false;
                for (J = U->jobs->head; J && !any; J = J->next) any = J->gi == i;
                if (!any) g->cancel = 0;
            }
        }
    }
}

static const char *phase_name(uint32_t ph)
{
    switch (ph) {
    case UPH_QUEUED: return "queued";
    case UPH_LISTING: return "listing solar systems";
    case UPH_START: return "start row";
    case UPH_BATCH: return "chain summaries";
    case UPH_FIELD: return "field";
    case UPH_CHAIN: return "chain";
    case UPH_BACKWARD: return "walking back to the root";
    case UPH_STREAMS: return "streams";
    case UPH_WORDS: return "words and statistics";
    case UPH_INSIGHTS: return "insights";
    case UPH_VISUALS: return "planet visuals";
    default: return "finishing";
    }
}

bool universe_busy(const universe *U, float *progress01, char *what, size_t cap)
{
    const ujob *J, *best = NULL;
    const ulay_task *T;
    uint32_t count = 0;
    double f = 0.0;
    char buf[256], a[32], b[32];
    if (progress01) *progress01 = 0.0f;
    if (what && cap) what[0] = '\0';
    if (!U || !U->jobs) return false;
    T = U->jobs->lay;
    if (!U->jobs->head) {
        uint32_t done;
        if (!T) return false;
        /* only a galaxy-layout switch is being placed (layout review) */
        done = gfx_atomic_load_u32(&T->progress);
        if (done > T->ng) done = T->ng;
        uv_fmt_u64(done, a, sizeof a);
        uv_fmt_u64(T->ng, b, sizeof b);
        snprintf(buf, sizeof buf, "Galaxy layout: placing the %s, %s / %s galaxies",
                 T->L == LAYOUT_WHEEL ? "colour wheel" : "clusters", a, b);
        if (what && cap) snprintf(what, cap, "%s", buf);
        if (progress01) *progress01 = T->ng ? (float)((double)done / (double)T->ng) : 0.0f;
        return true;
    }
    for (J = U->jobs->head; J; J = J->next) {
        count++;
        if (!best || (J->kind == UJ_GALAXY && best->kind != UJ_GALAXY)) best = J;
    }
    J = best;
    buf[0] = '\0';
    if (J->gi < U->ng) {
        const galaxy *g = &U->g[J->gi];
        const uint32_t ph = gfx_atomic_load_u32(&J->phase);
        if (J->kind == UJ_GALAXY) {
            const ugal_job *G = J->G;
            const uint32_t tj = gfx_atomic_load_u32(&J->total);     /* set by the job once the list is final */
            const uint32_t total = tj ? tj : 1u;
            uint32_t done = gfx_atomic_load_u32(&G->chunk_base) + gfx_atomic_load_u32(&G->chunk_progress);
            if (done > total) done = total;
            if (ph == UPH_LISTING && G && gfx_atomic_load_u32(&G->list_total) > 0) {
                /* listing progress (a sampled huge field takes seconds per IRR): "listing 23 / 64 solar systems" */
                const uint32_t lt = gfx_atomic_load_u32(&G->list_total);
                uint32_t lg = gfx_atomic_load_u32(&G->list_got);
                if (lg > lt) lg = lt;
                uv_fmt_u64(lg, a, sizeof a);
                uv_fmt_u64(lt, b, sizeof b);
                snprintf(buf, sizeof buf, "%s: listing the solar systems, %s / %s found", g->name, a, b);
                f = (double)lg / (double)lt;
            } else if (ph <= UPH_START) {
                snprintf(buf, sizeof buf, "%s: %s", g->name, phase_name(ph));
                f = 0.0;
            } else {
                uv_fmt_u64(done, a, sizeof a);
                uv_fmt_u64(total, b, sizeof b);
                snprintf(buf, sizeof buf, "%s: %s / %s solar systems summarised", g->name, a, b);
                f = (double)done / (double)total;
            }
        } else {
            const solar *s = (g->solars && J->si < g->n_solar) ? &g->solars[J->si] : NULL;
            const uint32_t pr = gfx_atomic_load_u32(&J->progress);
            const uint32_t exp = J->S->expect_planets ? J->S->expect_planets
                                                      : uv_planet_cap(&U->set, g->p, g->k);
            const char *lab = s ? s->label : "?";
            if (ph == UPH_BACKWARD) {
                snprintf(buf, sizeof buf, "%s %s: %s", g->name, lab, phase_name(ph));
                f = 0.35;
            } else if (ph == UPH_CHAIN) {
                uv_fmt_u64(pr, a, sizeof a);
                snprintf(buf, sizeof buf, "%s %s: %s, %s planets", g->name, lab, phase_name(ph), a);
                f = 0.70 * fmin(1.0, (double)pr / (double)(exp ? exp : 1u));
            } else if (ph == UPH_STREAMS || ph == UPH_WORDS) {
                const uint32_t sub = gfx_atomic_load_u32(&J->sub);
                snprintf(buf, sizeof buf, "%s %s: %s (%s)", g->name, lab, phase_name(ph), xs_name((xs_kind)(sub < XS_COUNT ? sub : 0)));
                f = (ph == UPH_STREAMS ? 0.70 : 0.78) + 0.06 * (double)(sub < XS_COUNT ? sub : 0);
            } else if (ph == UPH_VISUALS) {
                const uint32_t tj = gfx_atomic_load_u32(&J->total);
                const uint32_t tot = tj ? tj : 1u;
                snprintf(buf, sizeof buf, "%s %s: %s", g->name, lab, phase_name(ph));
                f = 0.95 + 0.05 * fmin(1.0, (double)gfx_atomic_load_u32(&J->vprogress) / (double)tot);
            } else {
                snprintf(buf, sizeof buf, "%s %s: %s", g->name, lab, phase_name(ph));
                f = ph >= UPH_INSIGHTS ? 0.94 : 0.0;
            }
        }
    } else {
        snprintf(buf, sizeof buf, "finishing");
    }
    if (count > 1) {
        size_t l = strlen(buf);
        snprintf(buf + l, sizeof buf - l, " (+%u more job%s)", count - 1u, count == 2 ? "" : "s");
    }
    if (T) {
        size_t l = strlen(buf);
        snprintf(buf + l, sizeof buf - l, " \xC2\xB7 placing the %s", T->L == LAYOUT_WHEEL ? "colour wheel" : "clusters");
    }
    if (what && cap) snprintf(what, cap, "%s", buf);
    if (progress01) *progress01 = (float)fmin(1.0, fmax(0.0, f));
    return true;
}

void universe_trim(universe *U, uint32_t keep_gi, uint32_t keep_si)
{
    uint32_t gi, si;
    if (!U || !U->g) return;
    for (gi = 0; gi < U->ng; gi++) {
        galaxy *g = &U->g[gi];
        bool any = false;
        if (!g->solars) continue;
        for (si = 0; si < g->n_solar; si++) {
            solar *s = &g->solars[si];
            if (gi == keep_gi && si == keep_si) continue;
            if (s->state != SS_READY && !s->pv && !s->field_ready && !s->chain.rows) continue;
            if (s->state == SS_COMPUTING || uv_job_pending(U, gi, si)) continue;   /* a job owns its own data */
            uv_solar_free_heavy(s);
            s->state = s->summary_valid ? SS_SUMMARY : SS_LISTED;
            s->vis_version++;
            s->progress = 0;
            star_update(g, s);
            any = true;
        }
        if (any) g->list_version++;
    }
}

/* ================================================================================================
 * released listings (polish-c, crit-perf-06): a galaxy's solars array costs about 2.2 KB per listed solar system
 * (GF(89^2): 3,916 of them); the listings of galaxies not opened lately shrink to 32 bytes per solar system plus the
 * IRR pool and are rebuilt without computing when the galaxy is opened again
 * ============================================================================================== */

/* struct uv_listing_record: defined with the small helpers at the top (universe_set_row clears its summary bit) */

static uint32_t g_open_clock;             /* universe_restore_listing / universe_open_galaxy order */

static bool galaxy_releasable(const universe *U, uint32_t gi)
{
    const galaxy *g = &U->g[gi];
    uint32_t si;
    if (!g->solars || !g->n_solar || !g->irr_pool || galaxy_job(U, gi)) return false;
    if (g->state == GS_LISTING || g->state == GS_LISTED || g->state == GS_COMPUTING) return false;
    for (si = 0; si < g->n_solar; si++) {
        const solar *s = &g->solars[si];
        if (s->state == SS_READY || s->state == SS_COMPUTING || s->pv || s->field_ready || s->chain.rows) return false;
        if (uv_job_pending(U, gi, si)) return false;
    }
    return true;
}

static bool release_listing(galaxy *g)
{
    struct uv_listing_record *r = (struct uv_listing_record *)malloc(sizeof *r * (size_t)g->n_solar);
    uint32_t i;
    if (!r) return false;
    for (i = 0; i < g->n_solar; i++) {
        const solar *s = &g->solars[i];
        r[i].summary = s->summary;
        r[i].weight = s->weight;
        r[i].flags = (uint8_t)((s->summary_valid ? 1u : 0u) | (s->primitive ? 2u : 0u) | (s->primitive_known ? 4u : 0u));
        uv_solar_free_heavy(&g->solars[i]);
    }
    free(g->solars);
    free(g->released);
    g->solars = NULL;
    g->released = r;
    g->n_released = g->n_solar;
    g->n_solar = 0;                       /* the counts (n_loops ..., summaries_done) and the state stay */
    g->list_version++;
    return true;
}

bool universe_restore_listing(universe *U, uint32_t gi)
{
    galaxy *g;
    solar *s;
    uint32_t i, k1;
    if (!U || !U->g || gi >= U->ng) return false;
    g = &U->g[gi];
    g->open_stamp = ++g_open_clock;
    if (g->solars) return true;
    if (!g->released || !g->n_released || !g->irr_pool) return false;
    k1 = g->k + 1u;
    s = (solar *)calloc(g->n_released, sizeof(solar));
    if (!s) return false;
    for (i = 0; i < g->n_released; i++) {
        solar *x = &s[i];
        const struct uv_listing_record *r = &g->released[i];
        x->index = i;
        x->irr = g->irr_pool + (size_t)i * k1;
        if (g->k == 1) {
            snprintf(x->label, sizeof x->label, "x");
            snprintf(x->form, sizeof x->form, "x");
        } else {
            /* exactly the listing's texts (gal_list): the label in the current number format, the form cut at a term */
            poly_label_fmt(g->p, g->k, x->irr, U->set.numfmt, x->label, sizeof x->label);
            uv_form_text(g->p, g->k, x->irr, x->form, sizeof x->form);
        }
        x->weight = r->weight;
        x->primitive = (r->flags & 2u) != 0;
        x->primitive_known = (r->flags & 4u) != 0;
        x->summary = r->summary;
        x->summary_valid = (r->flags & 1u) != 0;
        x->state = x->summary_valid ? SS_SUMMARY : SS_LISTED;
    }
    layout_stars(g, s, g->n_released);
    for (i = 0; i < g->n_released; i++) star_update(g, &s[i]);
    g->solars = s;
    g->n_solar = g->n_released;
    free(g->released);
    g->released = NULL;
    g->n_released = 0;
    galaxy_recount(g);
    g->list_version++;
    return true;
}

uint32_t universe_release_listings(universe *U, uint32_t keep_gi, uint32_t keep_recent, uint32_t budget)
{
    uint64_t listed = 0;
    uint32_t gi, released = 0;
    if (!U || !U->g) return 0;
    for (gi = 0; gi < U->ng; gi++)
        if (gi != keep_gi && U->g[gi].solars) listed += U->g[gi].n_solar;
    while (listed > budget) {
        /* the least recently opened releasable galaxy, never one of the keep_recent most recent ones */
        uint32_t best = UINT32_MAX, newer;
        for (gi = 0; gi < U->ng; gi++) {
            if (gi == keep_gi || !galaxy_releasable(U, gi)) continue;
            if (best == UINT32_MAX || U->g[gi].open_stamp < U->g[best].open_stamp) best = gi;
        }
        if (best == UINT32_MAX) break;
        newer = 0;
        for (gi = 0; gi < U->ng; gi++)
            if (gi != best && U->g[gi].solars && U->g[gi].open_stamp > U->g[best].open_stamp) newer++;
        if (newer < keep_recent) break;
        listed -= U->g[best].n_solar;
        if (!release_listing(&U->g[best])) break;
        released++;
    }
    return released;
}

/* ================================================================================================
 * positions
 * ============================================================================================== */

void universe_galaxy_pos(const universe *U, uint32_t gi, double out[3])
{
    out[0] = out[1] = out[2] = 0.0;
    if (!U || !U->g || gi >= U->ng) return;
    memcpy(out, U->g[gi].pos, sizeof(double) * 3);
}

void universe_solar_pos(const universe *U, uint32_t gi, uint32_t si, double out[3])
{
    const galaxy *g;
    int i;
    universe_galaxy_pos(U, gi, out);
    if (!U || !U->g || gi >= U->ng) return;
    g = &U->g[gi];
    if (!g->solars || si >= g->n_solar) return;
    for (i = 0; i < 3; i++) out[i] += (double)g->solars[si].local_pos[i];
}

void universe_planet_pos(const universe *U, uint32_t gi, uint32_t si, uint32_t planet, double out[3])
{
    const solar *s;
    int i;
    universe_solar_pos(U, gi, si, out);
    if (!U || !U->g || gi >= U->ng || !U->g[gi].solars || si >= U->g[gi].n_solar) return;
    s = &U->g[gi].solars[si];
    if (s->state != SS_READY || !s->pv || planet >= s->chain.count) return;
    for (i = 0; i < 3; i++) out[i] += (double)s->pv[planet].pos[i];
}
