/* universe_jobs.c - the work of the universe that runs on the gfx_pool (universe_internal.h has the ownership
 * rules): listing + batch summaries of a galaxy, the full computation of one solar system, the backward walk, and
 * the planet visuals and layout (SPEC 10). Nothing here touches a galaxy/solar struct; results go into the job.
 * Owner: universe.
 *
 * GALAXY JOB
 *   listing   k = 1: the one solar system "x" (SPEC 1.2). N_p(k) <= enum_limit: poly_iter (code order). Otherwise a
 *             deterministic sample: poly_sampler(seed = settings.sample_seed), duplicates dropped, sorted by code.
 *             Labels (poly_label_fmt in the job's copy of settings.numfmt; "x" for k = 1), forms (poly_format, cut at
 *             a term for huge k), weight, primitive
 *             (only when q - 1 < 2^64, i.e. cheap to factor).
 *   start     enc_start_row in the field of the first IRR; its base-p digits serve every chain (SPEC 2.3).
 *   batch     batch_run with the settings' device (BATCH_AUTO decided once for the whole galaxy). GPU: one batch.
 *             CPU: chunks of max(8 x cores, count / 12) chains, each published as soon as it is done so stars light
 *             up while the galaxy computes.
 *
 * SOLAR JOB: gf_init -> enc_start_row (settings.map) -> chain_run (symmetry detection; cap = planet_cap, or
 *   poly_planet_cap for GF_POLY fields) -> the three streams (settings.letters; MICRO limited to 16M values, runes to
 *   4M, to keep memory bounded; values kept only when cheap) -> dict_search + insight_stream_stats (seed =
 *   settings.sample_seed + stream index, so `mgfe_cli words ... --seed S --shuffles N` reproduces the numbers) ->
 *   insight_solar -> planet visuals. A cancel keeps the planets computed so far (visuals only). A job detached by a
 *   row change (ujob.orphaned, universe_set_row) stops at its next cancel check - the word search reads the flag every
 *   64 KB of text and the statistics between shuffles - and skips its insights and visuals (nothing of it is installed).
 *   EXTEND JOB: a copy of the installed chain -> chain_extend_backward -> streams, words, insights, visuals again.
 *
 * IDENTICAL CHAINS (SPEC 2.6): with the Direct mapping and every row symbol below p, every entry of the start is a
 *   constant of GF(p) inside GF(p^k); the round never leaves GF(p), whose arithmetic does not depend on the IRR, and a
 *   constant has the same limbs under every IRR. So every solar system of the galaxy runs the identical chain: the
 *   galaxy job (ugal_job.identical) runs chain 0 on the CPU and copies its result to every solar system.
 *
 * PLANET VISUALS (SPEC 10; all values normalised to [0, 1] first)
 *   position  ring (CH_LOOP): planets in chain order on a closed torus coil around the star (major radius Rm, tube
 *             radius 0.3 Rm, W = round(sqrt(0.7 L / 0.3)) windings so the spacing along the coil equals the spacing
 *             between windings, both 0.2 units); fewer than 400 planets: one circle of radius max(0.5, 0.2 L / 2 pi).
 *             Blocked / capped / cancelled: an open spiral from the start outward to the last (dead) planet, arc
 *             spacing 0.2, at least 1.25 turns. Up to 20,000 planets it is logarithmic (dr/dtheta = max(k r, 0.2 / 2 pi),
 *             k = 0.09: each turn 1.76 times as wide as the one inside it, starting at 0.3 of the outer radius), so a
 *             blocked chain of a few hundred planets makes about two widening turns and never looks like nested
 *             closed orbits; k is lowered (bisection) to keep the outer radius within 3x (up to 1,000 planets, falling
 *             to 1x at 20,000) of the Archimedean layout of longer chains: radius 0.5 outward, turns 0.2 apart at the
 *             start and up to 0.6 at the end (dr/dtheta = b (1 + 2 u^3), u = i / (L - 1)), a dense disc.
 *             Orbital plane = the galaxy disk turned by a hashed angle and inclined by up to +-0.35 rad.
 *             Hence orbit_extent grows with sqrt(count) (200,000 planets: ~34 for a ring, ~50 for a spiral).
 *   radius    t = ln(ord det) / ln(q - 1) when the multiplicative order is known (gf_mult_order), else
 *             (canonical det mod 997) / 996; the dead planet (det 0) t = 0.5. radius = rmax (0.35 + 0.65 t) with
 *             rmax = min(0.24 dmin, 0.06), dmin = smallest distance between two planets (spatial hash), so every
 *             two planets are at least 4 planet radii apart.
 *   colour    hue = circular mean of the top-row angles 2 pi v / q (huge q: v / q from the two most significant
 *             base-p digits); saturation 0.25 + 0.65 R (R = mean resultant length: concentrated values are vivid);
 *             value 0.55 + 0.45 (nonzero entries / n); linear RGB. Dead planet: near black.
 *   MICRO     atmo = the quantile (mid-rank, 0..1) of the planet's MICRO diversity among the planets of its solar system
 *             (atmo_quantiles); diversity = distinct minors (at most the circulant's classes of tied minors,
 *             insight_micro_classes: 8 for n = 4 in characteristic 2; with both signs in odd characteristic), ties
 *             broken by the circular spread of the minors (1 - mean resultant length of 2 pi m / q); z = zero minors;
 *             s0 <= s1 <= s2 <= s3 = the four smallest distinct values of (canonical minor mod 64) (padded with the
 *             last); band[0..3] = uniform hash of (z, s0..s3) (SPEC 10: they SEED the band pattern); seed = 32-bit fold
 *             of the hash chain of all minors. Computed while the budget of 4e8 minor-limb units lasts
 *             (VIS_DETAIL_READY), else neutral values.
 *   flags     PL_* from the chain, VIS_RING_FEATURE on PL_ZERO_INV, VIS_MOON on PL_START | PL_SYMCOPY | PL_ROOT,
 *             VIS_DETAIL_READY when the MICRO parameters were computed.
 */
#include "universe_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UV_STREAM_MAX_VALUES  (16u << 20)
#define UV_RUNES_MAX_VALUES   (4u << 20)
#define UV_KEEP_DET_BYTES     (32u << 20)
#define UV_KEEP_ROW_BYTES     (4u << 20)
#define UV_KEEP_MICRO_BYTES   (16u << 20)
#define UV_SPACING            0.2
#define UV_RING_CIRCLE_MAX    400u    /* rings with fewer planets lie on one circle, longer ones on a torus coil */
#define UV_LOG_SPIRAL_MAX     20000u  /* open chains up to this many planets lie on a logarithmic spiral */
#define UV_LOG_SPIRAL_K       0.09    /* its growth: dr/dtheta = k r, each turn e^(2 pi k) = 1.76 times as wide */
#define UV_DETAIL_BUDGET      4.0e8
#define UV_PARALLEL_UNITS     2.0e6
#define UV_FORM_TMP           4096

/* ================================================================================================
 * job objects
 * ============================================================================================== */

void uv_gal_job_free(ugal_job *G)
{
    if (!G) return;
    enc_free(&G->sym);
    free(G->irrs);
    free(G->solar_index);
    free(G->items);
    free(G->res);
    free(G);
}

void uv_sol_job_free(usol_job *S)
{
    int k;
    if (!S) return;
    enc_free(&S->sym);
    chain_free(&S->chain_in);
    chain_free(&S->chain);
    for (k = 0; k < XS_COUNT; k++) {
        xstream_free(&S->xs[k]);
        dict_hits_free(&S->hits[k]);
    }
    insights_free(&S->ins);
    free(S->pv);
    gf_free(&S->F);
    free(S);
}

static bool job_cancelled(ujob *J) { return gfx_atomic_load_int(&J->cancel) != 0; }

/* ================================================================================================
 * galaxy job: listing
 * ============================================================================================== */

/* code order: compare from the leading coefficient down (all monic of the same degree) */
static int poly_cmp(const uint32_t *a, const uint32_t *b, uint32_t k)
{
    uint32_t i = k + 1u;
    while (i-- > 0) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

static void merge_sort_idx(uint32_t *idx, uint32_t *tmp, uint32_t n, const uint32_t *irrs, uint32_t k)
{
    uint32_t width, i;
    const uint32_t k1 = k + 1u;
    for (width = 1; width < n; width *= 2u) {
        for (i = 0; i < n; i += 2u * width) {
            uint32_t a = i, am = i + width < n ? i + width : n, b = am, bm = i + 2u * width < n ? i + 2u * width : n, o = i;
            while (a < am && b < bm) {
                if (poly_cmp(irrs + (size_t)idx[b] * k1, irrs + (size_t)idx[a] * k1, k) < 0) tmp[o++] = idx[b++];
                else tmp[o++] = idx[a++];
            }
            while (a < am) tmp[o++] = idx[a++];
            while (b < bm) tmp[o++] = idx[b++];
        }
        memcpy(idx, tmp, sizeof(uint32_t) * n);
        if (width > UINT32_MAX / 2u) break;
    }
}

static uint64_t poly_hash(const uint32_t *f, uint32_t k1)
{
    uint64_t h = 0xCBF29CE484222325ull;
    uint32_t i;
    for (i = 0; i < k1; i++) h = gfx_hash_mix(h, f[i]);
    return h;
}

/* poly_format for any k: cut at a term boundary when it does not fit (also universe_restore_listing) */
void uv_form_text(uint32_t p, uint32_t k, const uint32_t *f, char *dst, size_t cap)
{
    char *tmp = (char *)malloc(UV_FORM_TMP);
    size_t len, cut;
    if (!tmp) {
        poly_format(p, k, f, dst, cap);
        return;
    }
    poly_format(p, k, f, tmp, UV_FORM_TMP);
    len = strlen(tmp);
    if (len < cap) {
        memcpy(dst, tmp, len + 1u);
        free(tmp);
        return;
    }
    cut = cap - 8u;
    while (cut > 0 && !(tmp[cut] == ' ' && tmp[cut + 1] == '+')) cut--;
    if (cut == 0) cut = cap - 8u;
    memcpy(dst, tmp, cut);
    memcpy(dst + cut, " + ...", 7);
    free(tmp);
}

/* Rabin tests of a batch of sampler candidates (parallel; a cancel empties the rest of the batch) */
typedef struct {
    uint32_t p, k;
    const uint32_t *cand;      /* n x (k + 1) */
    uint8_t *ok;
    volatile const int *cancel;
} irr_batch;

static void irr_batch_test(void *arg, uint32_t i, uint32_t worker)
{
    irr_batch *T = (irr_batch *)arg;
    (void)worker;
    if (gfx_atomic_load_int(T->cancel)) {
        T->ok[i] = 0;
        return;
    }
    T->ok[i] = poly_is_irreducible(T->p, T->k, T->cand + (size_t)i * (T->k + 1u)) ? 1u : 0u;
}

static int gal_list(ujob *J, ugal_job *G)
{
    const uint32_t p = G->p, k = G->k, k1 = k + 1u;
    uint64_t exact = 0, q = 0;
    double lg = 0.0;
    uint32_t count, got = 0, i;
    bool fits = true, cheap_prim;

    if (k == 1) count = 1;
    else {
        fits = poly_count_irreducible(p, k, &exact, &lg);
        if (fits && exact <= G->set.enum_limit) count = (uint32_t)exact;
        else {
            G->sampled = true;
            count = G->set.sample_count ? G->set.sample_count : 64u;
            if (fits && exact < count) count = (uint32_t)exact;
        }
    }
    if (count == 0) {
        snprintf(G->error, sizeof G->error, "no irreducible polynomial of degree %u over GF(%u)", k, p);
        return GFX_ERR_REDUCIBLE;
    }
    gfx_atomic_store_u32(&G->list_total, count);
    gfx_atomic_store_u32(&G->list_got, 0);
    G->irrs = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)count * k1);
    G->items = (ulist_item *)calloc(count, sizeof(ulist_item));
    G->res = (mgfe_batch_result *)calloc(count, sizeof(mgfe_batch_result));
    if (!G->irrs || !G->items || !G->res) {
        {
            char nc[32];
            uv_fmt_u64(count, nc, sizeof nc);
            snprintf(G->error, sizeof G->error, "out of memory listing %s solar systems", nc);
        }
        return GFX_ERR_NOMEM;
    }
    if (k == 1) {
        G->irrs[0] = 0;
        G->irrs[1] = 1;
        got = 1;
    } else if (!G->sampled) {
        poly_iter it;
        poly_iter_init(&it, p, k);
        while (got < count && poly_iter_next(&it, G->irrs + (size_t)got * k1)) {
            got++;
            if ((got & 63u) == 0) {
                gfx_atomic_store_u32(&G->list_got, got);
                if (job_cancelled(J)) return GFX_ERR_CANCELLED;
            }
        }
    } else {
        /* deterministic sample without duplicates (open-addressing set of polynomial hashes). The candidates of the
         * sampler's sequence are generated in batches and Rabin-tested in parallel (a private pool when the tests are
         * expensive); the irreducible ones are taken in sequence order, so the sample is exactly the one of successive
         * poly_sampler_next calls (mgfe_cli galaxy --sample N --seed S). A cancel is seen after every batch. */
        poly_sampler sp;
        uint32_t hs = 64, *slot, *idx, *tmp, *sorted, *cand, B, threads = 1, j;
        uint8_t *ok;
        uint64_t tries = 0, max_tries = (uint64_t)count * 64u + 1024u, since = 0;
        const uint64_t budget = 1000000ull + 10000ull * k;   /* candidates per accepted IRR (poly_sampler_next's guard) */
        gfx_pool *tp = NULL;
        bool stop = false;
        irr_batch TB;
        while (hs < 4u * count) hs *= 2u;
        if ((double)k * (double)k * (double)k * log2((double)p) >= 2.0e4) {        /* expensive tests: use the cores */
            threads = gfx_cpu_count();
            if (threads > 32u) threads = 32u;
            if (threads > 1u) tp = gfx_pool_create(threads - 1u);
            if (!tp) threads = 1;
        }
        B = threads > 1u ? 4u * threads : 16u;
        slot = (uint32_t *)calloc(hs, sizeof(uint32_t));
        cand = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)B * k1);
        ok = (uint8_t *)malloc(B);
        if (!slot || !cand || !ok) {
            gfx_pool_destroy(tp);
            free(slot);
            free(cand);
            free(ok);
            return GFX_ERR_NOMEM;
        }
        poly_sampler_init(&sp, p, k, G->set.sample_seed);
        TB.p = p;
        TB.k = k;
        TB.cand = cand;
        TB.ok = ok;
        TB.cancel = &J->cancel;
        while (!stop && got < count && tries < max_tries) {
            uint32_t nb = 0;
            while (nb < B && poly_sampler_candidate(&sp, cand + (size_t)nb * k1)) nb++;
            if (nb == 0) break;                                   /* candidate space exhausted */
            gfx_parallel_for(tp, nb, irr_batch_test, &TB);
            if (job_cancelled(J)) {
                gfx_pool_destroy(tp);
                free(slot);
                free(cand);
                free(ok);
                return GFX_ERR_CANCELLED;
            }
            for (j = 0; j < nb && got < count && tries < max_tries; j++) {
                uint32_t *f = G->irrs + (size_t)got * k1, h;
                bool dup = false;
                if (++since > budget) { stop = true; break; }
                if (!ok[j]) continue;
                since = 0;
                memcpy(f, cand + (size_t)j * k1, sizeof(uint32_t) * k1);
                tries++;
                h = (uint32_t)poly_hash(f, k1) & (hs - 1u);
                while (slot[h]) {
                    if (poly_cmp(G->irrs + (size_t)(slot[h] - 1u) * k1, f, k) == 0) {
                        dup = true;
                        break;
                    }
                    h = (h + 1u) & (hs - 1u);
                }
                if (dup) continue;
                slot[h] = got + 1u;
                got++;
            }
            gfx_atomic_store_u32(&G->list_got, got);
            if (nb < B) break;                                    /* the space ran out inside this batch */
        }
        gfx_pool_destroy(tp);
        free(cand);
        free(ok);
        free(slot);
        /* code order */
        idx = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(got ? got : 1u));
        tmp = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(got ? got : 1u));
        sorted = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(got ? got : 1u) * k1);
        if (!idx || !tmp || !sorted) {
            free(idx);
            free(tmp);
            free(sorted);
            return GFX_ERR_NOMEM;
        }
        for (i = 0; i < got; i++) idx[i] = i;
        merge_sort_idx(idx, tmp, got, G->irrs, k);
        for (i = 0; i < got; i++) memcpy(sorted + (size_t)i * k1, G->irrs + (size_t)idx[i] * k1, sizeof(uint32_t) * k1);
        memcpy(G->irrs, sorted, sizeof(uint32_t) * (size_t)got * k1);
        free(idx);
        free(tmp);
        free(sorted);
    }
    if (got == 0) {
        snprintf(G->error, sizeof G->error, "no irreducible polynomial of degree %u over GF(%u) was found", k, p);
        return GFX_ERR_REDUCIBLE;
    }
    G->count = got;
    cheap_prim = k >= 2 && (gfx_ipow_u64(p, k, &q) || (p == 2 && k == 64));
    for (i = 0; i < got; i++) {
        const uint32_t *f = G->irrs + (size_t)i * k1;
        ulist_item *it = &G->items[i];
        if (k == 1) {
            snprintf(it->label, sizeof it->label, "x");
            snprintf(it->form, sizeof it->form, "x");
        } else {
            poly_label_fmt(p, k, f, G->set.numfmt, it->label, sizeof it->label);   /* the job's own copy of the format */
            uv_form_text(p, k, f, it->form, sizeof it->form);
        }
        it->weight = poly_weight(k, f);
        if (cheap_prim) {
            bool known = false;
            it->primitive = poly_is_primitive(p, k, f, &known);
            it->primitive_known = known;
            if (!known) it->primitive = false;
        }
        if ((i & 63u) == 63u && job_cancelled(J)) return GFX_ERR_CANCELLED;
    }
    return GFX_OK;
}

/* ================================================================================================
 * galaxy job: start digits and batch
 * ============================================================================================== */

static int gal_start(ugal_job *G, uint32_t *digits)
{
    gf_field F;
    gf_limb *row;
    uint32_t i;
    int rc;
    memset(&F, 0, sizeof F);
    rc = gf_init(&F, G->p, G->k, G->irrs);
    if (rc != GFX_OK) {
        snprintf(G->error, sizeof G->error, "field GF(%u^%u): %s", G->p, G->k, gfx_err_str(rc));
        gf_free(&F);
        return rc;
    }
    row = (gf_limb *)malloc(sizeof(gf_limb) * (size_t)G->n * F.w);
    if (!row) {
        gf_free(&F);
        return GFX_ERR_NOMEM;
    }
    rc = enc_start_row(&F, &G->sym, G->n, G->set.map, row, &G->sinfo);
    if (rc == GFX_OK) {
        for (i = 0; i < G->n; i++) gf_to_digits(&F, row + (size_t)i * F.w, digits + (size_t)i * G->k);
        G->sinfo_valid = true;
    } else {
        snprintf(G->error, sizeof G->error, "start row: %s", G->sinfo.note[0] ? G->sinfo.note : gfx_err_str(rc));
    }
    free(row);
    gf_free(&F);
    return rc;
}

static int gal_batch(ujob *J, ugal_job *G, const uint32_t *digits)
{
    const uint32_t k1 = G->k + 1u;
    mgfe_batch_desc d;
    batch_device dev, used = BATCH_CPU;
    uint32_t start, chunk, cpus = gfx_cpu_count();
    int rc = GFX_OK;
    memset(&d, 0, sizeof d);
    d.abi_version = MGFE_GPU_ABI_VERSION;
    d.p = G->p;
    d.k = G->k;
    d.n = G->n;
    d.rule = (uint32_t)G->set.rule;
    d.max_planets = uv_planet_cap(&G->set, G->p, G->k);
    d.count = G->count;
    d.irrs = G->irrs;
    d.start_digits = digits;
    if (G->identical && G->count > 1) {
        /* SPEC 2.6: every entry of the start is a constant of GF(p) (Direct, every symbol < p). The round never leaves
         * GF(p), GF(p) arithmetic does not depend on the IRR, and a constant has the same limbs under every IRR of the
         * galaxy: every chain is the same, element for element, final hash included. One chain on the CPU, copied. */
        mgfe_batch_desc one = d;
        uint32_t i;
        one.count = 1;
        gfx_atomic_store_u32(&G->chunk_progress, 0);
        rc = batch_run(&one, G->res, BATCH_CPU, &J->cancel, &G->chunk_progress, &used);
        G->used = BATCH_CPU;
        if (rc == GFX_OK && !job_cancelled(J))
            for (i = 1; i < G->count; i++) G->res[i] = G->res[0];
        else if (rc == GFX_OK)
            rc = GFX_ERR_CANCELLED;
        gfx_atomic_store_u32(&G->published, rc == GFX_OK ? G->count : 0u);   /* all at once, or nothing */
        gfx_atomic_store_u32(&G->chunk_progress, 0);
        gfx_atomic_store_u32(&G->chunk_base, rc == GFX_OK ? G->count : 0u);
        return rc;
    }
    dev = G->set.device;
    if (dev == BATCH_AUTO) dev = batch_auto_device(&d);
    if (dev == BATCH_GPU) {
        gfx_atomic_store_u32(&G->chunk_progress, 0);
        rc = batch_run(&d, G->res, BATCH_GPU, &J->cancel, &G->chunk_progress, &used);   /* CPU fallback inside */
        G->used = used;
        gfx_atomic_store_u32(&G->published, G->count);
        gfx_atomic_store_u32(&G->chunk_progress, 0);
        gfx_atomic_store_u32(&G->chunk_base, G->count);
        return rc;
    }
    G->used = BATCH_CPU;
    chunk = (G->count + 11u) / 12u;
    if (chunk < 8u * cpus) chunk = 8u * cpus;
    for (start = 0; start < G->count; start += chunk) {
        mgfe_batch_desc sub = d;
        sub.count = G->count - start < chunk ? G->count - start : chunk;
        sub.irrs = G->irrs + (size_t)start * k1;
        gfx_atomic_store_u32(&G->chunk_progress, 0);
        rc = batch_run(&sub, G->res + start, BATCH_CPU, &J->cancel, &G->chunk_progress, &used);
        gfx_atomic_store_u32(&G->published, start + sub.count);
        gfx_atomic_store_u32(&G->chunk_progress, 0);
        gfx_atomic_store_u32(&G->chunk_base, start + sub.count);
        if (rc != GFX_OK) break;
        if (job_cancelled(J)) {
            rc = GFX_ERR_CANCELLED;
            break;
        }
    }
    return rc;
}

void uv_galaxy_task(void *arg)
{
    ujob *J = (ujob *)arg;
    ugal_job *G = J->G;
    const double t0 = gfx_now();
    uint32_t *digits = NULL;
    int rc = GFX_OK;

    if (G->do_list) {
        gfx_atomic_store_u32(&J->phase, UPH_LISTING);
        rc = gal_list(J, G);
        G->list_seconds = gfx_now() - t0;
        if (rc != GFX_OK) goto done;
        gfx_atomic_store_int(&G->listed, 1);   /* items, irrs and count are final from here on */
    }
    if (G->count == 0) goto done;
    gfx_atomic_store_u32(&J->total, G->count);
    if (job_cancelled(J)) {
        rc = GFX_ERR_CANCELLED;
        goto done;
    }
    gfx_atomic_store_u32(&J->phase, UPH_START);
    digits = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)G->n * G->k);
    if (!digits) {
        rc = GFX_ERR_NOMEM;
        goto done;
    }
    rc = gal_start(G, digits);
    if (rc != GFX_OK) goto done;
    gfx_atomic_store_u32(&J->phase, UPH_BATCH);
    {
        const double tb = gfx_now();
        rc = gal_batch(J, G, digits);
        G->batch_seconds = gfx_now() - tb;
    }
    if (rc != GFX_OK && rc != GFX_ERR_CANCELLED && !G->error[0])
        snprintf(G->error, sizeof G->error, "batch: %s", gfx_err_str(rc));
done:
    G->rc = rc;
    G->seconds = gfx_now() - t0;
    free(digits);
    gfx_atomic_store_u32(&J->phase, UPH_DONE);
}

/* ================================================================================================
 * solar job
 * ============================================================================================== */

uint64_t universe_stream_max_values(letter_mode lm)
{
    return lm == LET_RUNES29 ? UV_RUNES_MAX_VALUES : UV_STREAM_MAX_VALUES;
}

static int build_streams(ujob *J, usol_job *S)
{
    const chain_t *C = &S->chain;
    const uint32_t w = S->F.w, n = C->n, m2 = mat_minor2_count(n);
    int k, rc = GFX_OK;
    for (k = 0; k < XS_COUNT; k++) {
        const uint32_t per = k == XS_ROW ? n : (k == XS_DET ? 1u : m2);
        const uint64_t maxv = universe_stream_max_values(S->set.letters);
        uint32_t planets = C->count;
        uint64_t bytes;
        bool keep;
        if ((uint64_t)planets * per > maxv) planets = (uint32_t)(maxv / per ? maxv / per : 1u);
        bytes = (uint64_t)planets * per * w * sizeof(gf_limb);
        keep = k == XS_DET ? bytes <= UV_KEEP_DET_BYTES : (k == XS_ROW ? bytes <= UV_KEEP_ROW_BYTES : bytes <= UV_KEEP_MICRO_BYTES);
        gfx_atomic_store_u32(&J->sub, (uint32_t)k);
        rc = xstream_build(&S->xs[k], C, (xs_kind)k, S->set.letters, 0, planets == C->count ? 0 : planets, keep, &J->cancel);
        if (rc == GFX_ERR_NOMEM && keep) {
            /* without the values the letters still fit */
            rc = xstream_build(&S->xs[k], C, (xs_kind)k, S->set.letters, 0, planets == C->count ? 0 : planets, false,
                               &J->cancel);
        }
        if (rc != GFX_OK) {
            xstream_free(&S->xs[k]);
            return rc;
        }
        S->xs_built[k] = true;
    }
    return rc;
}

static int search_words(ujob *J, usol_job *S)
{
    int k, rc;
    for (k = 0; k < XS_COUNT; k++) {
        const xstream *X = &S->xs[k];
        gfx_atomic_store_u32(&J->sub, (uint32_t)k);
        if (job_cancelled(J)) return GFX_ERR_CANCELLED;
        /* the cancel flag is read every 64 KB of text and between shuffles: a job detached by a row change stops here
           within milliseconds instead of finishing the statistics of a 16M-letter stream (DESIGN F10) */
        rc = dict_search_ex(S->D, X->text, X->text_len, X->cyclic, S->set.min_word_len, S->set.lang_mask, &S->hits[k],
                            &J->cancel);
        if (rc != GFX_OK) return rc;
        insight_keep_rune_aligned(X, &S->hits[k]);       /* runes29: a word may not cut a rune (SPEC 7.4) */
        if (job_cancelled(J)) return GFX_ERR_CANCELLED;
        insight_stream_stats_ex(X, S->D, S->set.min_word_len, S->set.lang_mask, &S->hits[k], S->set.shuffles,
                                S->set.sample_seed + (uint64_t)k, &S->stats[k], &J->cancel);
        if (S->stats[k].cancelled || job_cancelled(J)) return GFX_ERR_CANCELLED;
    }
    return GFX_OK;
}

void uv_solar_task(void *arg)
{
    ujob *J = (ujob *)arg;
    usol_job *S = J->S;
    const double t0 = gfx_now();
    int rc;

    gfx_atomic_store_u32(&J->phase, UPH_FIELD);
    rc = gf_init(&S->F, S->p, S->k, S->irr);
    if (rc != GFX_OK) {
        snprintf(S->error, sizeof S->error, "field: %s", gfx_err_str(rc));
        goto done;
    }
    S->field_ready = true;
    if (!S->extend) {
        const uint32_t cap = S->F.kind == GF_POLY ? (S->set.poly_planet_cap ? S->set.poly_planet_cap : 5000u)
                                                  : (S->set.planet_cap ? S->set.planet_cap : 200000u);
        gf_limb *row = (gf_limb *)malloc(sizeof(gf_limb) * (size_t)S->n * S->F.w);
        if (!row) {
            rc = GFX_ERR_NOMEM;
            goto done;
        }
        rc = enc_start_row(&S->F, &S->sym, S->n, S->set.map, row, &S->sinfo);
        if (rc != GFX_OK) {
            snprintf(S->error, sizeof S->error, "start row: %s", S->sinfo.note[0] ? S->sinfo.note : gfx_err_str(rc));
            free(row);
            goto done;
        }
        gfx_atomic_store_u32(&J->phase, UPH_CHAIN);
        chain_init(&S->chain);
        rc = chain_run(&S->chain, &S->F, S->n, row, S->set.rule, cap, true, &J->cancel, &J->progress);
        free(row);
    } else {
        S->chain = S->chain_in;
        memset(&S->chain_in, 0, sizeof S->chain_in);
        S->chain.F = &S->F;
        S->sinfo = S->sinfo_in;
        gfx_atomic_store_u32(&J->phase, UPH_BACKWARD);
        rc = chain_extend_backward(&S->chain, S->max_back, &J->cancel);
        gfx_atomic_store_u32(&J->progress, S->chain.count);
    }
    if (rc == GFX_ERR_CANCELLED || S->chain.status == CH_CANCELLED || job_cancelled(J)) {
        S->cancelled = true;
        rc = GFX_OK;
    }
    if (rc != GFX_OK) {
        snprintf(S->error, sizeof S->error, "%s: %s", S->extend ? "backward walk" : "chain", gfx_err_str(rc));
        goto done;
    }
    if (!S->chain.count) {
        rc = S->cancelled ? GFX_ERR_CANCELLED : GFX_ERR_ARG;
        snprintf(S->error, sizeof S->error, "%s", S->cancelled ? "cancelled" : "empty chain");
        goto done;
    }
    if (!S->cancelled) {
        int r2;
        gfx_atomic_store_u32(&J->phase, UPH_STREAMS);
        r2 = build_streams(J, S);
        if (r2 == GFX_ERR_CANCELLED) S->cancelled = true;
        if (r2 == GFX_OK && S->D) {
            gfx_atomic_store_u32(&J->phase, UPH_WORDS);
            r2 = search_words(J, S);
            if (r2 == GFX_OK) S->words_done = true;
            else if (r2 == GFX_ERR_CANCELLED) S->cancelled = true;
        }
        if (!S->cancelled && !gfx_atomic_load_int(&J->orphaned)) {   /* an orphan's insights go to nobody */
            const bool all = S->xs_built[XS_ROW] && S->xs_built[XS_DET] && S->xs_built[XS_MICRO];
            gfx_atomic_store_u32(&J->phase, UPH_INSIGHTS);
            insight_solar(&S->chain, &S->sinfo, all ? S->xs : NULL, S->D, (all && S->words_done) ? S->hits : NULL,
                          (all && S->words_done) ? S->stats : NULL, &S->ins);
        }
    }
    if (S->cancelled && !S->extend) {
        /* a cancelled solar system keeps its planets only; opening it again computes everything */
        int k;
        for (k = 0; k < XS_COUNT; k++) {
            xstream_free(&S->xs[k]);
            dict_hits_free(&S->hits[k]);
            memset(&S->stats[k], 0, sizeof S->stats[k]);
            S->xs_built[k] = false;
        }
        S->words_done = false;
        insights_free(&S->ins);
    }
    gfx_atomic_store_u32(&J->total, S->chain.count);
    gfx_atomic_store_u32(&J->progress, S->chain.count);
    gfx_atomic_store_u32(&J->vprogress, 0);
    if (gfx_atomic_load_int(&J->orphaned)) {
        /* detached by a row change (jobs_cancel_detach_all): nothing of this job is installed, so the visuals would be
           built for nobody (DESIGN F10) */
        rc = GFX_ERR_CANCELLED;
        goto done;
    }
    gfx_atomic_store_u32(&J->phase, UPH_VISUALS);
    /* the visuals always run after a user's cancel of a job that stays installed: they are what shows the planets
       computed so far */
    rc = uv_planet_visuals(&S->F, &S->chain, S->xs_built[XS_DET] ? &S->xs[XS_DET] : NULL, S->tilt, S->layout_seed,
                           &S->pv, &S->orbit_extent, NULL, &J->vprogress);
    if (rc != GFX_OK) snprintf(S->error, sizeof S->error, "planet visuals: %s", gfx_err_str(rc));
done:
    S->rc = rc;
    S->seconds = gfx_now() - t0;
    gfx_atomic_store_u32(&J->phase, UPH_DONE);
}

/* ================================================================================================
 * planet visuals and layout
 * ============================================================================================== */

typedef struct {
    double A[3], B[3], N[3];
} plane3;

static void solar_plane(const float tilt[2], uint32_t seed, plane3 *P)
{
    double U[3], V[3], N[3], B0[3];
    const double psi = uv_u01(uv_hash32(seed ^ 0xA511E9B3u)) * UV_TAU;
    const double inc = (uv_u01(uv_hash32(seed ^ 0x63D83595u)) - 0.5) * 0.7;
    int i;
    uv_disk_axes(tilt, U, V, N);
    for (i = 0; i < 3; i++) {
        P->A[i] = cos(psi) * U[i] + sin(psi) * V[i];
        B0[i] = -sin(psi) * U[i] + cos(psi) * V[i];
    }
    for (i = 0; i < 3; i++) {
        P->B[i] = cos(inc) * B0[i] + sin(inc) * N[i];
        P->N[i] = -sin(inc) * B0[i] + cos(inc) * N[i];
    }
}

static void put(planet_vis *v, const plane3 *P, double x, double y, double z)
{
    int i;
    for (i = 0; i < 3; i++) v->pos[i] = (float)(x * P->A[i] + y * P->B[i] + z * P->N[i]);
}

/* the open spiral of a long chain (Archimedean: arc step 0.2, turns 0.2 apart at the start and up to 0.6 at the end,
 * at least 1.25 turns). pv == NULL: only the radius of the last planet (*rend). Returns the design spacing. */
static double spiral_arch(uint32_t L, planet_vis *pv, const plane3 *P, double *rend)
{
    const double s = UV_SPACING, r0 = 0.5, turns = 1.25;
    double seff = s, b = s / UV_TAU, r = r0, th = 0.0;
    const double need = r0 * UV_TAU * turns + b * (UV_TAU * turns) * (UV_TAU * turns) / 2.0;
    uint32_t i;
    if (L > 1 && (double)(L - 1u) * s < need) seff = need / (double)(L - 1u);
    b = fmax(s, fmin(seff, 4.0 * s)) / UV_TAU;
    for (i = 0; i < L; i++) {
        const double u = L > 1 ? (double)i / (double)(L - 1u) : 0.0, bu = b * (1.0 + 2.0 * u * u * u);
        if (pv) put(&pv[i], P, r * cos(th), r * sin(th), 0.0);
        if (i + 1u < L) {
            /* the next planet one arc step seff further: d(theta) = seff / |d(position)/d(theta)| */
            const double dth = seff / sqrt(r * r + bu * bu);
            th += dth;
            r += bu * dth;
        }
    }
    if (rend) *rend = r;
    return fmin(seff, UV_TAU * b);
}

/* the open spiral of a short or medium chain: logarithmic, dr/dtheta = max(k r, 0.2 / 2 pi), arc step 0.2 (longer
 * when a tiny chain needs it for 1.25 turns). It starts at about 0.3 of its outer radius (at least 0.5), clear of the
 * star, its selection ring and its label, so "#0 start" stays labelled. pv == NULL: only the end radius. Returns the
 * design spacing. */
static double spiral_log(uint32_t L, double k, planet_vis *pv, const plane3 *P, double *rend)
{
    const double s = UV_SPACING, b0 = UV_SPACING / UV_TAU;
    /* the outer radius is about r0 + (L - 1) s k (the arc length of a logarithmic spiral), so r0 = 0.43 (L - 1) s k
       puts the start at 0.3 of it */
    const double r0 = fmax(0.5, 0.43 * (double)(L > 1 ? L - 1u : 0u) * s * k);
    double seff = s, r = r0, th = 0.0;
    uint32_t i;
    {
        /* arc length of the first 1.25 turns (fine steps) */
        double rr = r0, tt = 0.0, len = 0.0;
        const double dt = 0.01;
        while (tt < 1.25 * UV_TAU) {
            const double bu = fmax(k * rr, b0);
            len += sqrt(rr * rr + bu * bu) * dt;
            rr += bu * dt;
            tt += dt;
        }
        if (L > 1 && (double)(L - 1u) * s < len) seff = len / (double)(L - 1u);
    }
    for (i = 0; i < L; i++) {
        const double bu = fmax(k * r, b0);
        if (pv) put(&pv[i], P, r * cos(th), r * sin(th), 0.0);
        if (i + 1u < L) {
            const double dth = seff / sqrt(r * r + bu * bu);
            th += dth;
            r += bu * dth;
        }
    }
    if (rend) *rend = r;
    return fmin(seff, UV_TAU * fmax(k * r0, b0));
}

/* positions in chain order; returns the design spacing (cell size for the distance check) */
static double layout_planets(const chain_t *C, planet_vis *pv, const float tilt[2], uint32_t seed)
{
    const uint32_t L = C->count;
    const double s = UV_SPACING;
    plane3 P;
    uint32_t i;
    solar_plane(tilt, seed, &P);
    if (C->status == CH_LOOP) {
        if (L < UV_RING_CIRCLE_MAX) {
            /* one closed circle: a small ring reads as a ring at a glance (a coil of 17 windings looked like a cloud) */
            const double Rc = fmax(0.5, (double)L * s / UV_TAU);
            for (i = 0; i < L; i++) {
                const double th = UV_TAU * (double)i / (double)L;
                put(&pv[i], &P, Rc * cos(th), Rc * sin(th), 0.0);
            }
            return L > 1 ? UV_TAU * Rc / (double)L : s;
        } else {
            const double alpha = 0.3;
            double W = floor(sqrt((double)L * (1.0 - alpha) / alpha) + 0.5), Rm, rm;
            if (W < 3.0) W = 3.0;
            Rm = s * W / (UV_TAU * (1.0 - alpha));
            rm = alpha * Rm;
            for (i = 0; i < L; i++) {
                const double t = (double)i / (double)L, th = UV_TAU * t, ph = UV_TAU * W * t;
                const double R = Rm + rm * cos(ph);
                put(&pv[i], &P, R * cos(th), R * sin(th), rm * sin(ph));
            }
            return fmin(UV_TAU * (Rm - rm) / W, UV_TAU * W * rm / (double)L);
        }
    } else {
        /* open spiral from the start outward to the last (dead) planet (SPEC 3.6). Up to UV_LOG_SPIRAL_MAX planets it
         * is logarithmic: each turn is about 1.76 times as wide as the one inside it (k = 0.09), like a nautilus
         * shell, so the open end reads at a glance - an Archimedean spiral of 8 nearly equal turns (0x171, 364
         * planets) looked like nested closed orbits. Its outer radius is held within f(L) times that of the
         * Archimedean layout (f = 3 up to 1,000 planets, falling to 1 at UV_LOG_SPIRAL_MAX) by lowering k, so long
         * chains keep their size. Longer chains: Archimedean, a dense disc in which the end is the outermost point. */
        double ra = 0.0, rl = 0.0, k = UV_LOG_SPIRAL_K;
        if (L < 2u || L > UV_LOG_SPIRAL_MAX) return spiral_arch(L, pv, &P, NULL);
        spiral_arch(L, NULL, &P, &ra);
        spiral_log(L, k, NULL, &P, &rl);
        {
            const double f = L <= 1000u ? 3.0
                           : 3.0 - 2.0 * log((double)L / 1000.0) / log((double)UV_LOG_SPIRAL_MAX / 1000.0);
            const double cap = f * ra;
            if (rl > cap) {
                /* the largest k (bisection) whose spiral ends within the cap */
                double lo = 0.0, hi = k;
                int it;
                for (it = 0; it < 40; it++) {
                    const double mid = 0.5 * (lo + hi);
                    spiral_log(L, mid, NULL, &P, &rl);
                    if (rl > cap) hi = mid;
                    else lo = mid;
                }
                k = lo;
            }
        }
        return spiral_log(L, k, pv, &P, NULL);
    }
}

/* smallest distance between two planets, as a lower bound: exact when below h (spatial hash with cells of size h) */
static double min_distance(const planet_vis *pv, uint32_t L, double h)
{
    uint32_t hs = 16, i, *head, *next;
    int32_t *cell;
    double best = h;
    if (L < 2 || !(h > 0.0)) return h > 0.0 ? h : 1.0;
    while (hs < 2u * L && hs < (1u << 30)) hs *= 2u;
    head = (uint32_t *)malloc(sizeof(uint32_t) * hs);
    next = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)L);
    cell = (int32_t *)malloc(sizeof(int32_t) * 3u * (size_t)L);
    if (!head || !next || !cell) {
        free(head);
        free(next);
        free(cell);
        return 0.25 * h;      /* conservative */
    }
    for (i = 0; i < hs; i++) head[i] = UINT32_MAX;
    for (i = 0; i < L; i++) {
        uint32_t key, c;
        for (c = 0; c < 3; c++) cell[3u * i + c] = (int32_t)floor((double)pv[i].pos[c] / h);
        key = uv_hash32((uint32_t)cell[3u * i] * 0x8da6b343u ^ (uint32_t)cell[3u * i + 1] * 0xd8163841u ^
                        (uint32_t)cell[3u * i + 2] * 0xcb1ab31fu) & (hs - 1u);
        next[i] = head[key];
        head[key] = i;
    }
    for (i = 0; i < L; i++) {
        int dx, dy, dz;
        for (dx = -1; dx <= 1; dx++)
            for (dy = -1; dy <= 1; dy++)
                for (dz = -1; dz <= 1; dz++) {
                    const int32_t cx = cell[3u * i] + dx, cy = cell[3u * i + 1] + dy, cz = cell[3u * i + 2] + dz;
                    const uint32_t key = uv_hash32((uint32_t)cx * 0x8da6b343u ^ (uint32_t)cy * 0xd8163841u ^
                                                   (uint32_t)cz * 0xcb1ab31fu) & (hs - 1u);
                    uint32_t j;
                    for (j = head[key]; j != UINT32_MAX; j = next[j]) {
                        double d2 = 0.0;
                        int c;
                        if (j <= i || cell[3u * j] != cx || cell[3u * j + 1] != cy || cell[3u * j + 2] != cz) continue;
                        for (c = 0; c < 3; c++) {
                            const double e = (double)pv[i].pos[c] - (double)pv[j].pos[c];
                            d2 += e * e;
                        }
                        if (d2 < best * best) best = sqrt(d2);
                    }
                }
    }
    free(head);
    free(next);
    free(cell);
    return best;
}

typedef struct {
    const gf_field *F;
    const chain_t *C;
    const xstream *D;          /* DET stream with values, or NULL */
    planet_vis *pv;
    float *tval;
    double *akey;              /* MICRO diversity of each planet: distinct minors + their circular spread (< 1) */
    uint32_t n, w, m2, L, detail_limit, block;
    uint32_t max_distinct;     /* most distinct minors a circulant can have (classes, with sign in odd characteristic) */
    double lq;                 /* ln(q - 1) > 0, or < 0 when unknown */
    bool qm1_one;              /* q - 1 == 1 (GF(2)) */
    gf_limb *scr;              /* per worker */
    size_t scr_per;
    uint64_t *h64;             /* per worker: m2 */
    uint32_t *r32;             /* per worker: m2 */
    volatile uint32_t *progress;
} vis_ctx;

static double elem_fraction(const gf_field *F, const gf_limb *a)
{
    if (F->kind != GF_POLY) return F->q ? (double)a[0] / (double)F->q : 0.0;
    if (F->q) {
        uint64_t v = 0;
        if (gf_to_u64(F, a, &v)) return (double)v / (double)F->q;
    }
    /* q >= 2^64: the two most significant base-p digits (GF_POLY limbs are the coefficients) */
    return ((double)a[F->k - 1u] + (double)a[F->k - 2u] / (double)F->p) / (double)F->p;
}

static int cmp_u64(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static int cmp_u32(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static void sort_u64(uint64_t *v, uint32_t n)
{
    uint32_t i, j;
    if (n > 48u) {
        qsort(v, n, sizeof *v, cmp_u64);
        return;
    }
    for (i = 1; i < n; i++) {
        const uint64_t x = v[i];
        for (j = i; j > 0 && v[j - 1] > x; j--) v[j] = v[j - 1];
        v[j] = x;
    }
}

static void sort_u32(uint32_t *v, uint32_t n)
{
    uint32_t i, j;
    if (n > 48u) {
        qsort(v, n, sizeof *v, cmp_u32);
        return;
    }
    for (i = 1; i < n; i++) {
        const uint32_t x = v[i];
        for (j = i; j > 0 && v[j - 1] > x; j--) v[j] = v[j - 1];
        v[j] = x;
    }
}

static void vis_planet(vis_ctx *X, uint32_t i, uint32_t worker)
{
    const gf_field *F = X->F;
    const uint32_t n = X->n, w = X->w, m2 = X->m2;
    const gf_limb *row = chain_row(X->C, i);
    const uint8_t f = X->C->flags[i];
    gf_limb *minors = X->scr + (size_t)worker * X->scr_per;
    gf_limb *cscr = minors + (size_t)m2 * w;
    gf_limb *det = cscr + CIRC_SCRATCH_LIMBS(n, w);
    uint64_t *hs = X->h64 + (size_t)worker * m2;
    uint32_t *rs = X->r32 + (size_t)worker * m2;
    planet_vis *P = &X->pv[i];
    const gf_limb *dv = NULL;
    double sc = 0.0, ss = 0.0, t;
    uint32_t j, nz = 0, flags = f;

    /* colour: circular mean of the top-row angles */
    for (j = 0; j < n; j++) {
        const gf_limb *a = row + (size_t)j * w;
        const double fr = elem_fraction(F, a);
        if (!gf_is_zero(F, a)) nz++;
        sc += cos(UV_TAU * fr);
        ss += sin(UV_TAU * fr);
    }
    if (f & PL_DEAD) {
        P->color[0] = P->color[1] = P->color[2] = 0.02f;
    } else {
        const double R = sqrt(sc * sc + ss * ss) / (double)n;
        double hue = atan2(ss, sc) / UV_TAU;
        if (hue < 0.0) hue += 1.0;
        uv_hsv_to_linear(hue, 0.25 + 0.65 * R, 0.55 + 0.45 * (double)nz / (double)n, P->color);
    }

    /* size: multiplicative order of the determinant relative to q - 1 */
    if (X->D && X->D->values && i >= X->D->first_planet && i - X->D->first_planet < X->D->planets)
        dv = X->D->values + (size_t)(i - X->D->first_planet) * w;
    else {
        if (!circ_det(F, n, row, det, cscr)) gf_set_zero(F, det);
        dv = det;
    }
    if (gf_is_zero(F, dv)) t = 0.5;
    else if (X->qm1_one) t = 1.0;
    else {
        const uint64_t ord = X->lq > 0.0 ? gf_mult_order(F, dv) : 0;
        if (ord) t = log((double)ord) / X->lq;
        else t = (double)gf_canon_mod(F, dv, 997u) / 996.0;
    }
    if (!(t >= 0.0)) t = 0.0;
    if (t > 1.0) t = 1.0;
    X->tval[i] = (float)t;

    if (f & PL_ZERO_INV) flags |= VIS_RING_FEATURE;
    if (f & (PL_START | PL_SYMCOPY | PL_ROOT)) flags |= VIS_MOON;

    if (i < X->detail_limit) {
        uint32_t z = 0, distinct = 0, nd = 0, s4[4];
        uint64_t h = 0xCBF29CE484222325ull;
        double mc = 0.0, ms = 0.0;
        circ_minors2(F, n, row, minors);
        for (j = 0; j < m2; j++) {
            const gf_limb *m = minors + (size_t)j * w;
            const double fr = elem_fraction(F, m);
            if (gf_is_zero(F, m)) z++;
            hs[j] = w == 1 ? (uint64_t)m[0] : gf_hash(F, m);
            rs[j] = gf_canon_mod(F, m, 64u);
            h = gfx_hash_mix(h, hs[j]);
            mc += cos(UV_TAU * fr);
            ms += sin(UV_TAU * fr);
        }
        sort_u64(hs, m2);
        for (j = 0; j < m2; j++)
            if (j == 0 || hs[j] != hs[j - 1]) distinct++;
        sort_u32(rs, m2);
        for (j = 0; j < m2 && nd < 4u; j++)
            if (j == 0 || rs[j] != rs[j - 1]) s4[nd++] = rs[j];
        while (nd < 4u) {
            s4[nd] = nd ? s4[nd - 1] : 0u;
            nd++;
        }
        /* diversity relative to the most distinct values a circulant's minors can take (its classes of tied minors,
         * SPEC 4.3: 8 for n = 4 in characteristic 2): distinct / C(n,2)^2 never exceeded 10/36 and barely moved. The
         * key for the atmosphere: the distinct count, ties broken by the circular spread of the minor values
         * (1 - mean resultant length of the angles 2 pi m / q, in [0, 1)); uv_planet_visuals turns it into a
         * quantile within the solar system (7 or 8 distinct minors on every planet of 0x1F3: one shade otherwise) */
        P->atmo = (float)fmin(1.0, (double)distinct / (double)(X->max_distinct ? X->max_distinct : m2));
        X->akey[i] = (double)distinct + 0.999 * fmin(1.0, fmax(0.0, 1.0 - sqrt(mc * mc + ms * ms) / (double)m2));
        {
            /* the band pattern is SEEDED by the zero count and the four smallest values mod 64 (SPEC 10): a hash of
             * them, uniform on [0, 1), so the giant / rocky / ice-cap thresholds of the shader split the worlds evenly
             * (the raw smallest values mod 64 were all near 0: no banded giant in a whole 4x4 chain) */
            uint32_t hb = uv_hash32(z * 0x9E3779B1u ^ 0x7F4A7C15u);
            for (j = 0; j < 4; j++) hb = uv_hash32(hb ^ (s4[j] * 0x85EBCA77u + j * 0xC2B2AE3Du));
            for (j = 0; j < 4; j++) {
                hb = uv_hash32(hb + 0x632BE5ABu * (j + 1u));
                P->band[j] = (float)uv_u01(hb);
            }
        }
        P->seed = (uint32_t)(h ^ (h >> 32));
        flags |= VIS_DETAIL_READY;
    } else {
        uint64_t h = 0xCBF29CE484222325ull;
        for (j = 0; j < n; j++) h = gfx_hash_mix(h, gf_hash(F, row + (size_t)j * w));
        P->atmo = 0.0f;
        P->band[0] = P->band[1] = P->band[2] = P->band[3] = 0.5f;
        P->seed = (uint32_t)(h ^ (h >> 32));
    }
    P->flags = flags;
}

static int cmp_f64(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

/* atmo = the planet's MICRO diversity key as a mid-rank quantile among the planets of its solar system with MICRO
 * detail (SPEC 10): equal keys share one value, the least diverse planet gets 0, the most diverse 1, a solar system
 * whose planets all tie gets 0.5. Deterministic (the keys depend only on each planet's minors). Without memory for
 * the sorted copy the provisional atmo (distinct / most possible) stays. */
static void atmo_quantiles(vis_ctx *X)
{
    const uint32_t nd = X->detail_limit < X->L ? X->detail_limit : X->L;
    double *sk;
    uint32_t i;
    if (nd == 0) return;
    sk = (double *)malloc(sizeof(double) * (size_t)nd);
    if (!sk) return;
    memcpy(sk, X->akey, sizeof(double) * (size_t)nd);
    qsort(sk, nd, sizeof(double), cmp_f64);
    for (i = 0; i < nd; i++) {
        const double k = X->akey[i];
        uint32_t lo = 0, hi = nd, a, b;
        while (lo < hi) {                                  /* first sorted key >= k */
            const uint32_t mid = lo + (hi - lo) / 2u;
            if (sk[mid] < k) lo = mid + 1u;
            else hi = mid;
        }
        a = lo;
        hi = nd;
        while (lo < hi) {                                  /* first sorted key > k (searched from a) */
            const uint32_t mid = lo + (hi - lo) / 2u;
            if (sk[mid] <= k) lo = mid + 1u;
            else hi = mid;
        }
        b = lo > a ? lo : a + 1u;                          /* k is one of the sorted keys: b > a */
        X->pv[i].atmo = nd > 1u ? (float)(((double)a + (double)(b - 1u)) * 0.5 / (double)(nd - 1u)) : 0.5f;
    }
    free(sk);
}

static void vis_block(void *arg, uint32_t b, uint32_t worker)
{
    vis_ctx *X = (vis_ctx *)arg;
    const uint32_t a = b * X->block, e = a + X->block < X->L ? a + X->block : X->L;
    uint32_t i;
    for (i = a; i < e; i++) vis_planet(X, i, worker);
    if (X->progress) gfx_atomic_add_u32(X->progress, e - a);
}

int uv_planet_visuals(const gf_field *F, const chain_t *C, const xstream *det_stream, const float tilt[2],
                      uint32_t layout_seed, planet_vis **out_pv, float *orbit_extent, volatile const int *cancel,
                      volatile uint32_t *progress)
{
    const uint32_t L = C ? C->count : 0;
    vis_ctx X;
    planet_vis *pv;
    gfx_pool *pool = NULL;
    uint32_t threads = 1, i, nblocks;
    double units, spacing, dmin, rmax, ext = 0.0;
    (void)cancel;
    *out_pv = NULL;
    *orbit_extent = 0.0f;
    if (!F || !C || L == 0) return GFX_ERR_ARG;
    memset(&X, 0, sizeof X);
    pv = (planet_vis *)calloc(L, sizeof(planet_vis));
    X.tval = (float *)malloc(sizeof(float) * (size_t)L);
    if (!pv || !X.tval) {
        free(pv);
        free(X.tval);
        return GFX_ERR_NOMEM;
    }
    spacing = layout_planets(C, pv, tilt, layout_seed);

    X.F = F;
    X.C = C;
    X.D = det_stream;
    X.pv = pv;
    X.n = C->n;
    X.w = F->w;
    X.m2 = mat_minor2_count(C->n);
    X.L = L;
    X.progress = progress;
    X.qm1_one = F->q == 2;
    X.lq = (F->q > 2) ? log((double)(F->q - 1u)) : -1.0;
    {
        /* classes of tied minors (insight.h): in characteristic 2 a class has one value, otherwise up to two (m, -m) */
        uint16_t *cls = (uint16_t *)malloc(sizeof(uint16_t) * X.m2);
        uint8_t *neg = (uint8_t *)malloc(X.m2);
        uint32_t *rep = (uint32_t *)malloc(sizeof(uint32_t) * 2u * X.m2);
        uint32_t K = (cls && neg && rep) ? insight_micro_classes(X.n, cls, neg, rep) : 0u, c;
        X.max_distinct = K;
        if (K && F->p != 2) {
            X.max_distinct = 0;
            for (c = 0; c < 2u * K; c++)
                if (rep[c] != UINT32_MAX) X.max_distinct++;
        }
        free(cls);
        free(neg);
        free(rep);
    }
    units = (double)X.m2 * (X.w == 1 ? 1.0 : (double)X.w * (double)X.w);
    X.detail_limit = units * L <= UV_DETAIL_BUDGET ? L : (uint32_t)(UV_DETAIL_BUDGET / units);
    if (units * L >= UV_PARALLEL_UNITS && L >= 4096u) {
        threads = gfx_cpu_count();
        if (threads > 32u) threads = 32u;
        if (threads > 1u) pool = gfx_pool_create(threads - 1u);
        if (!pool) threads = 1;
    }
    X.scr_per = (size_t)X.m2 * X.w + CIRC_SCRATCH_LIMBS(X.n, X.w) + X.w;
    X.scr = (gf_limb *)malloc(sizeof(gf_limb) * X.scr_per * (threads + 1u));
    X.h64 = (uint64_t *)malloc(sizeof(uint64_t) * (size_t)X.m2 * (threads + 1u));
    X.r32 = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)X.m2 * (threads + 1u));
    X.akey = (double *)malloc(sizeof(double) * (size_t)L);
    if (!X.scr || !X.h64 || !X.r32 || !X.akey) {
        gfx_pool_destroy(pool);
        free(X.scr);
        free(X.h64);
        free(X.r32);
        free(X.akey);
        free(X.tval);
        free(pv);
        return GFX_ERR_NOMEM;
    }
    X.block = 256u;
    nblocks = (L + X.block - 1u) / X.block;
    gfx_parallel_for(pool, nblocks, vis_block, &X);
    gfx_pool_destroy(pool);
    atmo_quantiles(&X);

    dmin = min_distance(pv, L, spacing);
    rmax = fmin(0.24 * dmin, 0.06);
    if (!(rmax > 0.0)) rmax = 1e-4;
    for (i = 0; i < L; i++) {
        double e = 0.0;
        int c;
        pv[i].radius = (float)(rmax * (0.35 + 0.65 * (double)X.tval[i]));
        for (c = 0; c < 3; c++) e += (double)pv[i].pos[c] * (double)pv[i].pos[c];
        e = sqrt(e) + (double)pv[i].radius;
        if (e > ext) ext = e;
    }
    free(X.scr);
    free(X.h64);
    free(X.r32);
    free(X.akey);
    free(X.tval);
    *out_pv = pv;
    *orbit_extent = (float)ext;
    return GFX_OK;
}
