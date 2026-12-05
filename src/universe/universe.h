/* universe.h - the data model behind the 3D universe: galaxies (fields), solar systems (IRRs), planets (chain
 * matrices), their layout and visual attributes, and the background jobs that compute them. SPEC 8 and 10.
 *
 * THREADING MODEL
 *  - The main thread owns the universe struct. Rendering and UI read it on the main thread only.
 *  - Heavy work (IRR enumeration/sampling, batch chain summaries, full chains + streams + dictionary search +
 *    insights + planet visuals) runs as tasks on the gfx_pool. A task never writes into galaxy/solar structs
 *    that the main thread reads; it fills a private result object. universe_poll() (main thread, once per
 *    frame) installs finished results and bumps version counters so the renderer re-uploads GPU buffers.
 *  - Progress and cancel flags are the only shared fields (volatile, accessed with gfx_atomic_*).
 */
#ifndef UNIVERSE_H
#define UNIVERSE_H

#include "gf.h"
#include "poly.h"
#include "chain.h"
#include "encode.h"
#include "extrap.h"
#include "dict.h"
#include "insight.h"
#include "batch.h"
#include "threads.h"
#include "numerology.h"

/* ---------------- settings ---------------- */
/* Galaxy layout (SPEC 10; universe.c has the details). CLUSTERS (the default): the fields of one characteristic p
 * form a cluster, GF(2^k) at the centre, the clusters of larger primes further out (distance grows with the prime
 * index of p). WHEEL: each p is a ray from the centre at distance log q; the prime fields form a ring (colour wheel). */
typedef enum { LAYOUT_CLUSTERS = 0, LAYOUT_WHEEL = 1, LAYOUT_COUNT } galaxy_layout;

typedef struct {
    enc_kind   enc;             /* default ENC_AUTO (numbers for digits and separators, else UTF-8 bytes; SPEC 2.1) */
    size_mode  nmode;           /* default SIZE_STRING_LENGTH: n = clamp(symbols, 2, 16) (SPEC 2.2) */
    uint32_t   fixed_n;         /* default 4 (used when nmode is SIZE_FIXED) */
    map_kind   map;             /* default MAP_DIRECT: literal rows, the fit rule (SPEC 2.5); spread / pack / auto are
                                   research mappings (SPEC 2.3) */
    chain_rule rule;            /* default RULE_INV */
    letter_mode letters;        /* default LET_MOD26 */
    uint32_t   planet_cap;      /* default 200000 (single-limb fields) */
    uint32_t   poly_planet_cap; /* default 5000 (GF_POLY fields: large elements) */
    uint32_t   enum_limit;      /* enumerate all IRRs when N_p(k) <= this, else sample (default 4096) */
    uint32_t   sample_count;    /* solar systems sampled in huge galaxies (default 64) */
    uint64_t   sample_seed;     /* default 3301 */
    uint32_t   min_word_len;    /* default 4 */
    uint8_t    lang_mask;       /* default LANGMASK_ALL */
    uint32_t   shuffles;        /* shuffle baseline count (default 8) */
    batch_device device;        /* default BATCH_AUTO */
    uint64_t   max_q;           /* default universe: every prime power q <= max_q (default 65536) */
    double     heavy_seconds;   /* estimated time above which opening a galaxy asks first (default 3.0) */
    galaxy_layout layout;       /* default LAYOUT_CLUSTERS; universe_set_layout / universe_request_layout switch it */
    /* number format of math values (GFX_NUMFMT_DEC default, HEX, POLY; gfx_common.h). Jobs copy the settings when they
       are submitted, so a listing labels its solar systems with the format it was given; install_listing relabels when
       it differs from U->set.numfmt at install. universe_set_numfmt changes it. */
    int        numfmt;
} universe_settings;
void universe_settings_default(universe_settings *s);

/* COORDINATES: one universe frame, units are arbitrary "light units".
 *   galaxy centre  : galaxy.pos (double, universe frame)
 *   star (solar)   : galaxy.pos + solar.local_pos   (local_pos = offset in universe axes, tilt already applied)
 *   planet         : star + planet_vis.pos          (offset in universe axes)
 * Typical scales: universe radius ~1e5, galaxy radius 40..2000, solar orbit extent 0.5..40,
 * planet radius 0.001..0.05. The renderer is camera-relative and handles any scale. */

/* ---------------- planets ---------------- */
/* Visual attributes of one planet (SPEC 10). Positions are relative to the solar system's star. */
typedef struct {
    float pos[3];
    float radius;
    float color[3];          /* linear RGB base colour from the ROW stream */
    float atmo;              /* 0..1 MICRO diversity as a quantile within the solar system (SPEC 10) */
    float band[4];           /* 0..1 surface pattern parameters from MICRO */
    uint32_t seed;           /* procedural surface seed (hash of the MICRO values) */
    uint32_t flags;          /* PL_* from chain.h plus VIS_* below */
} planet_vis;
#define VIS_RING_FEATURE  0x0100u  /* draw a ring (zero-inversion event) */
#define VIS_MOON          0x0200u  /* draw a moon (symmetric copy / start / root) */
#define VIS_WORD_HIT      0x0400u  /* contributes to the selected word hit (glow) */
#define VIS_DETAIL_READY  0x0800u  /* MICRO-derived params computed */

/* ---------------- solar systems ---------------- */
typedef enum { SS_LISTED = 0, SS_SUMMARY, SS_COMPUTING, SS_READY, SS_ERROR } solar_state;

typedef struct solar {
    uint32_t index;                    /* within its galaxy */
    /* the k + 1 coefficients of the IRR, constant first (in the galaxy's irr_pool; a fixed GF_MAX_K + 1 array made every
       listed solar system 516 bytes larger, crit-perf-06) */
    const uint32_t *irr;
    char     label[48];                /* poly_label */
    char     form[160];                /* poly_format (truncated for huge k) */
    uint32_t weight;
    bool     primitive, primitive_known;
    solar_state state;
    bool     summary_valid;
    mgfe_batch_result summary;         /* from the batch run */

    /* full data: valid when state == SS_READY */
    gf_field   F;
    bool       field_ready;
    start_info sinfo;
    chain_t    chain;
    xstream    xs[XS_COUNT];
    dict_hits  hits[XS_COUNT];
    /* XS_COUNT entries, allocated when the solar system is installed (SS_READY), else NULL: 2.2 KB that every listed
       solar system of an enumerated galaxy carried for nothing (crit-perf-06) */
    dict_stats *stats;
    insights   ins;
    planet_vis *pv;                    /* chain.count entries */
    uint32_t   vis_version;            /* incremented whenever pv changes (renderer re-uploads) */
    char       error[128];

    /* layout inside the galaxy (galaxy-local coordinates) */
    float local_pos[3];
    float star_radius;
    float star_color[3];
    float orbit_extent;                /* radius of the planet layout around the star */

    volatile int      cancel;
    volatile uint32_t progress;        /* planets computed so far while SS_COMPUTING */
} solar;

/* ---------------- galaxies ---------------- */
typedef enum { GS_IDLE = 0, GS_LISTING, GS_LISTED, GS_COMPUTING, GS_PARTIAL, GS_COMPLETE, GS_ERROR } galaxy_state;

typedef struct galaxy {
    uint32_t index;
    uint32_t p, k;
    uint64_t q;                        /* 0 if >= 2^64 */
    double   log2q;
    char     name[48];                 /* "GF(2^8)", "GF(3301^40)", "GF(65537)" */
    double   irr_log10;
    uint64_t irr_exact;
    bool     irr_exact_valid;
    bool     custom;                   /* added by the user */
    galaxy_state state;
    bool     sampled;                  /* solar systems are a deterministic sample */
    uint32_t n_solar;
    solar   *solars;                   /* n_solar entries once GS_LISTED */
    uint32_t *irr_pool;                /* n_solar x (k + 1) IRR coefficients (solar.irr points into it) */
    /* a released listing (universe_release_listings): solars is NULL and n_solar 0, while the counts, the state and
       one compact record per solar system (n_released) stay; universe_restore_listing rebuilds it without computing */
    struct uv_listing_record *released;
    uint32_t n_released;
    uint32_t open_stamp;               /* order of the last open (the least recent listing is released first) */
    uint32_t summaries_done;
    uint32_t n_loops, n_blocked, n_capped, n_other;
    uint64_t planets_total;            /* sum over summarised solar systems of their planet counts */
    batch_device device_used;
    double   compute_seconds;
    double   list_seconds, batch_seconds;   /* parts of compute_seconds: listing the IRRs, the batch of chain summaries */
    uint32_t list_version;             /* bumps when solars/summaries change */

    /* layout (universe coordinates; doubles for precision) */
    double   pos[3];
    float    radius;
    float    color[3];
    uint32_t arms;
    float    tilt[2];                  /* disk orientation (radians) */
    uint32_t seed;
    uint32_t sub_of[8];                /* galaxy indices of proper subfields GF(p^d), d | k, d < k (filaments) */
    uint32_t n_sub_of;

    volatile int      cancel;
    volatile uint32_t progress;        /* solar systems finished in the current job */
    char     error[128];

    /* the applied row (SPEC 2.5, 2.6) */
    bool     hidden;                   /* the applied row does not fit (enc_row_fits): not drawn, listed, searched, picked or
                                          opened; universe_open_galaxy / universe_open_solar return GFX_ERR_RANGE */
    bool     identical;                /* the last galaxy job computed one chain for every solar system (SPEC 2.6) */
    uint32_t n_fixed;                  /* summarised rings of length 1 (fixed points); a subset of n_loops */
    bool     visited;                  /* opened at least once since the universe was built: set by universe_open_galaxy,
                                          kept by universe_set_row, cleared by universe_create / universe_reconfigure */
} galaxy;

/* the solar systems are listed and no listing runs, so they can be opened: GS_IDLE with a kept listing counts (the
   state universe_set_row leaves: listed, every summary missing) */
static inline bool universe_galaxy_listed(const galaxy *g) { return g && g->solars && g->n_solar && g->state != GS_LISTING; }

/* ---------------- universe ---------------- */
typedef struct universe_jobs universe_jobs;   /* private job bookkeeping (universe.c) */

typedef struct universe {
    char    *input;                    /* the original text, exactly as entered */
    symbols  sym;                      /* encoded symbols (settings.enc) */
    numerology_values numer;
    universe_settings set;
    galaxy  *g;
    uint32_t ng, g_cap;
    const dict *D;                     /* shared, built dictionary (read-only; may be NULL) */
    gfx_pool   *pool;
    universe_jobs *jobs;
    uint32_t version;                  /* bumps on any structural change */
    double   radius;                   /* universe extent (for the camera) */
    uint32_t layout_version;           /* bumps whenever a layout switch moves the galaxies (set.layout = the layout) */
    /* the last layout switch (universe_set_layout, or one installed by universe_poll / universe_request_layout):
       layout_task_ms = time spent placing the galaxies (0 for a copy of cached positions), layout_main_ms = time on
       the calling thread (synchronous switch: everything; asynchronous: the snapshot plus the install), layout_rc =
       the outcome of the last asynchronous switch (GFX_OK, GFX_ERR_CANCELLED or an error: positions unchanged) */
    double   layout_task_ms, layout_main_ms;
    int      layout_rc;
    /* extents of the active layout, computed with the positions (no pass over the galaxies to read them; layout
       review): over the default galaxies (not the added ones) the largest |pos| + radius of those with k >= 2
       (layout_core_extent, 0 if none) and of all (layout_default_extent), and the largest radius (layout_default_rmax) */
    double   layout_core_extent, layout_default_extent, layout_default_rmax;

    /* the applied row (SPEC 2.2, 2.5): sym keeps every parsed symbol (for display), row the shape (n, the symbols used,
       the cap, the largest symbol); jobs receive the first row.m symbols */
    enc_row  row;
    uint32_t n_visible;                /* galaxies with hidden == false */
    uint32_t vis_version;              /* bumps whenever a hidden flag changes or a galaxy is added */
    uint32_t row_version;              /* bumps on every applied row (universe_create, universe_reconfigure, universe_set_row) */
    uint32_t explode_gen;              /* process-unique, changes only in universe_create and universe_reconfigure (the
                                          renderer replays the explosion when it changes) */
} universe;

/* Create the default universe for `input`: one galaxy per prime power q <= set->max_q, laid out in 3D.
 * Cheap: nothing is computed. D may be NULL (no word search). */
int  universe_create(universe *U, const char *input, const universe_settings *set, const dict *D, gfx_pool *pool);
void universe_destroy(universe *U);      /* cancels and waits for jobs */
/* Add GF(p^k) (e.g. 3301^40). Returns the galaxy index (>= 0) or a negative gfx_err.
 * Rejects non-prime p, k outside 1..GF_MAX_K and duplicates (returns the existing index). */
int  universe_add_field(universe *U, uint32_t p, uint32_t k);
/* Re-encode with new settings (keeps galaxies, drops computed results; a different set->layout re-places them on the
 * calling thread, universe_set_layout - the app passes the active layout and asks for another with
 * universe_request_layout). A pending layout switch goes on (the galaxies it places are the same), unless set->layout
 * asks for a switch here, which replaces it. */
int  universe_reconfigure(universe *U, const char *input, const universe_settings *set);

/* ---- the applied row (SPEC 2.2, 2.5, 2.6) ---- */
/* Live row change (a row editor, script 'row', Settings): parse `input` with set->enc / nmode / fixed_n / map and take
 * the other settings of `set` (rule, letters, planet caps, words, shuffles, device, heavy_seconds, sampling, numfmt: a
 * different numfmt relabels as universe_set_numfmt does); set == NULL keeps U->set. set->max_q and set->layout are
 * ignored (kept). Keeps every galaxy, its position, its index, its `visited` bit and its listing (solar systems,
 * labels, forms and the star layout do not depend on the row), always: new sampling settings (enum_limit,
 * sample_count, sample_seed) apply to galaxies listed from now on (relisting every galaxy is an explicit rebuild,
 * universe_reconfigure). Drops every summary and computed solar system (a listed galaxy becomes GS_IDLE with its listing:
 * universe_galaxy_listed); cancels every job without waiting (they become orphans, marked `orphaned`: they stop their
 * tail work and nothing of theirs is installed); recomputes the hidden flags. No explosion (explode_gen kept), no layout
 * change, U->version unchanged; row_version bumps. Returns GFX_OK; GFX_ERR_PARSE (no symbols, number too large: nothing
 * changed, the reason in why); GFX_ERR_NOMEM (nothing changed). Main thread, any time (also while jobs or a layout task
 * run). */
int      universe_set_row(universe *U, const char *input, const universe_settings *set, char *why, size_t why_cap);
/* galaxies that would hold a row with this largest symbol under mapping mk (enc_row_fits), added fields included; O(ng) */
uint32_t universe_count_fitting(const universe *U, uint64_t max_sym, map_kind mk);
/* why galaxy gi is hidden: "it holds the numbers 0 to 255; the row's largest is 300" (Spread, k >= 2: "with the spread
 * mapping it needs every symbol below 97; the row's largest is 300"); math values as plain digits. "" when visible. */
void     universe_hidden_text(const universe *U, uint32_t gi, char *buf, size_t cap);
/* U->set.numfmt = fmt (GFX_NUMFMT_*), then relabel the listed solar systems of p = 2 galaxies with k >= 2 (only their
 * labels differ between the formats); released listings pick the format up in universe_restore_listing. Main thread. */
void     universe_set_numfmt(universe *U, int fmt);
/* Over the visible galaxies (added fields included): ext[0] = the largest |pos| + radius of the visible DEFAULT
 * galaxies with k >= 2 (0 if none), ext[1] = that of every visible galaxy, ext[2] = the largest visible radius;
 * *n_core_vis / *n_core_all = the visible / all default galaxies with k >= 2 (may be NULL). Cached: recomputed in one
 * O(ng) pass only when vis_version, layout_version or ng changed since (5-15 ms at max_q 2^24), O(1) otherwise;
 * universe_set_row fills the cache in its own pass over the galaxies. Main thread. */
void     universe_visible_extent(universe *U, double ext[3], uint32_t *n_core_vis, uint32_t *n_core_all);
/* P_0 of galaxy gi for the applied row under U->set.map, which does not depend on the IRR inside one galaxy (the start
 * digits are the same under every IRR): enc_start_row in the field of its first listed IRR, or (not listed) of the
 * first irreducible in code order. *F and *row (n * F->w limbs) are allocated: free with gf_free and free. info may be
 * NULL. Main thread, a few ms at most (table fields up to 2^20 build their tables). GFX_ERR_RANGE for a hidden galaxy. */
int      universe_galaxy_start(const universe *U, uint32_t gi, gf_field *F, gf_limb **row, start_info *info);
/* a job that may still read the shared dictionary or use the cores is running: universe_busy's jobs, or orphans that
 * have not stopped yet (universe_busy ignores orphans on purpose: they are not shown as progress). The word-list loader
 * waits for false. */
bool     universe_jobs_alive(const universe *U);

/* ---- galaxy layout (SPEC 10) ---- */
const char *universe_layout_name(galaxy_layout L);       /* "clusters" / "wheel" */
/* Re-place every galaxy in layout L, on the calling thread: the default ones, then the added ones in the order they
 * were added (each as universe_add_field would have placed it in L). Only galaxy.pos and universe.radius change (and
 * layout_version bumps): nothing is recomputed, no job is touched; solar systems and planets are offsets from their
 * galaxy, so they move with it. Deterministic: L -> other -> L gives bit-identical positions. Always places the
 * galaxies (never uses the cached positions; universe_create, universe_reconfigure and universe_layout_check use it)
 * and cancels a pending asynchronous switch. The positions of the layout left behind are cached for
 * universe_request_layout. GFX_OK, or an error with nothing changed. Cost: 2-3 ms for the default universe; it grows
 * with max_q (layout review: about 0.8 s / 2.5 s for clusters / wheel at max_q 2^24, 1,078,555 galaxies). */
int  universe_set_layout(universe *U, galaxy_layout L);
/* The same switch without blocking (the app's L key and Settings; layout review). Returns (>= 0):
 *   UL_SAME       L is the active layout and nothing is pending: nothing changed
 *   UL_INSTALLED  switched now: the positions of L were cached (computed by an earlier switch and no field added
 *                 since), so this was a copy (layout_version bumped, as universe_set_layout)
 *   UL_STARTED    a pool task places the galaxies from a snapshot; universe_poll installs them when it is done (only if
 *                 no field was added meanwhile; otherwise it starts again with the new field), and layout_version bumps
 *                 then. Until then the universe stays in its layout and works as usual.
 *   UL_PENDING    a switch is already being placed: this request is ignored (one switch at a time)
 * or a negative gfx_err (nothing changed). universe_cancel(U, UINT32_MAX) and universe_destroy cancel a pending
 * switch; universe_add_field restarts it (with the new field); universe_set_layout cancels it. */
enum { UL_SAME = 0, UL_INSTALLED = 1, UL_STARTED = 2, UL_PENDING = 3 };
int  universe_request_layout(universe *U, galaxy_layout L);
/* a switch being placed: its target layout, the fraction of the galaxies placed so far and the galaxy count */
bool universe_layout_pending(const universe *U, galaxy_layout *target, float *progress01, uint32_t *galaxies);
/* Self-check of the active layout (script 'layoutcheck'): every galaxy pair (brute force), the documented clearance
 * (universe.c header comment), non-finite positions, the bounding radius, and the round trip to the other layout and
 * back (bit-identical positions). The round trip uses universe_set_layout twice (layout_version bumps by 2). */
typedef struct {
    galaxy_layout layout;
    uint32_t n;                        /* galaxies */
    uint64_t pairs;                    /* pairs checked */
    double   min_gap;                  /* min over pairs of distance - (r_a + r_b) */
    uint32_t min_a, min_b;             /* that pair */
    uint64_t closer;                   /* pairs closer than the documented clearance of the layout */
    double   worst_short;              /* the largest shortfall (clearance - distance) among them, 0 if none */
    uint32_t nonfinite;                /* galaxies with a non-finite position */
    double   bound;                    /* max over galaxies of |pos| + radius */
    double   radius;                   /* universe.radius (equals bound) */
    bool     roundtrip_ok;             /* positions and radius after L -> other -> L are bit-identical */
    uint32_t roundtrip_diff;           /* galaxies whose position differs */
    double   ms_other, ms_back;        /* time of the two switches */
    int      rc;                       /* GFX_OK, or the error of a switch */
} universe_layout_report;
int  universe_layout_check(universe *U, universe_layout_report *out);

/* ---- estimates (SPEC 8.4) ---- */
/* (leftovers) where an estimate's throughput comes from */
typedef enum {
    EST_RATE_NONE = 0,   /* none (est_seconds < 0) */
    EST_RATE_SMALL,      /* a small job: the cost model, nothing measured */
    EST_RATE_MODEL,      /* the cost model while other jobs run (rate_model) */
    EST_RATE_MEASURED,   /* measured for this estimate */
    EST_RATE_CACHED,     /* measured earlier in the session (same field, matrix size, device; GPU: chain count) */
    EST_RATE_SCALED      /* GPU: measured earlier with more chains (rate_chains), scaled down to this count */
} est_rate_source;
const char *est_rate_source_name(est_rate_source s);   /* "small-job model", "measured", ... */

typedef struct {
    double   irr_log10;  uint64_t irr_exact;  bool irr_exact_valid;
    uint32_t to_compute;          /* solar systems that opening will summarise */
    bool     sampled;
    uint32_t planet_cap;
    double   p_singular;          /* probability a random n x n circulant is singular (0 if unknown) */
    double   expected_rounds;     /* rough mean rounds before a block, capped by the planet cap */
    double   rounds_total;        /* to_compute * expected_rounds */
    double   rounds_per_sec;      /* measured (batch_benchmark, cached per field size and device) */
    bool     rate_model;          /* rounds_per_sec is a cost model, not a measurement: jobs were running (a measurement
                                     then would share the cores / GPU with them); universe_estimate_prepare measures
                                     once they finish (polish-a, crit-perf-02) */
    est_rate_source rate_source;  /* (leftovers) */
    bool     rate_bound;          /* (leftovers) GPU: the benchmark could not tell the time per round from the fixed
                                     cost of a call, so rounds_per_sec is a lower bound and est_seconds an upper one */
    uint32_t rate_chains;         /* (leftovers) GPU: the chain count rounds_per_sec was measured with */
    double   fixed_seconds;       /* (leftovers) GPU: the fixed cost of one batch call, part of est_seconds */
    double   est_seconds;
    double   mem_bytes;           /* for one opened solar system at the planet cap */
    batch_device device;
    bool     heavy;               /* est_seconds > set.heavy_seconds: ask before running */
    bool     identical;           /* every solar system runs the identical chain (Direct, k > 1, every row symbol < p;
                                     SPEC 2.6): to_compute = 1 */
    double   solar_seconds;       /* one chain of the galaxy on one thread to the planet limit, by the cost model (the
                                     time to recompute one opened solar system's chain) */
    char     text[1024];          /* multi-line human summary */
} galaxy_estimate;
void universe_estimate(universe *U, uint32_t gi, galaxy_estimate *E);
/* The estimate of a row that is not applied yet (a draft): the matrix size n and largest symbol row_max of that row,
 * under U->set otherwise. Never measures (a cached idle rate or the cost model, flagged rate_model) and never reads the
 * summaries: to_compute = every listed solar system (or the listing size when not listed), 1 when the row would run
 * identical chains (U->set.map Direct, k > 1, row_max < p). Main thread; never blocks. */
void universe_estimate_row(universe *U, uint32_t gi, uint32_t n, uint64_t row_max, galaxy_estimate *E);
/* a counter that bumps whenever a throughput measurement is cached (a key part of a cached draft classification) */
uint32_t universe_bench_generation(void);
/* (label polish; additive) the estimate's throughput benchmark off the main thread. Returns true while a measurement
 * for galaxy gi runs as a task (it starts one when universe_estimate would measure now: the work is not obviously tiny,
 * no rate is cached and no job runs); call it again every frame. False: universe_estimate(gi) will not measure
 * (instant; while jobs run it uses a cost model and sets rate_model). */
bool universe_estimate_prepare(universe *U, uint32_t gi);

/* ---- asynchronous work ---- */
/* List the galaxy's solar systems (enumerate or sample) and then run batch summaries for all of them (a listed galaxy
 * summarises the solar systems that have no summary). Sets galaxy.visited. GFX_ERR_RANGE for a hidden galaxy. When
 * the row runs identical chains (Direct, k > 1, every row symbol < p, SPEC 2.6) one chain is computed and copied. */
int  universe_open_galaxy(universe *U, uint32_t gi);
/* Full computation for one solar system: chain (with symmetry detection), streams, dictionary search,
 * statistics, insights, planet visuals and layout. Requires the galaxy to be listed (universe_galaxy_listed: GS_LISTED
 * or later, or GS_IDLE with a kept listing). GFX_ERR_RANGE for a hidden galaxy. */
int  universe_open_solar(universe *U, uint32_t gi, uint32_t si);
/* Walk the solar system's chain backwards to its root (blocked/capped chains only), then refresh visuals. */
int  universe_extend_backward(universe *U, uint32_t gi, uint32_t si, uint32_t max_back);
/* cancels the galaxy job and its solar jobs; UINT32_MAX: every job and a pending layout switch */
void universe_cancel(universe *U, uint32_t gi);
/* main thread, once per frame: installs finished jobs and a finished layout switch */
void universe_poll(universe *U);
/* a job runs or a layout switch is being placed: the HUD's progress text and fraction */
bool universe_busy(const universe *U, float *progress01, char *what, size_t cap);
/* Release heavy per-solar data of solar systems not used recently (keeps summaries). */
void universe_trim(universe *U, uint32_t keep_gi, uint32_t keep_si);
/* (polish-c, crit-perf-06) Keep the galaxy listings bounded: while the galaxies other than keep_gi list more than
 * `budget` solar systems, release the listing of the least recently opened idle galaxy (no job, no opened solar
 * system), never one of the keep_recent most recently opened. A released galaxy keeps its counts, its state and 32 bytes
 * per solar system (summary, weight, primitivity) plus its IRR coefficients. Returns the number of listings released. */
uint32_t universe_release_listings(universe *U, uint32_t keep_gi, uint32_t keep_recent, uint32_t budget);
/* Rebuild a released listing (labels, forms, star layout and summaries; nothing is computed) and mark the galaxy as
 * opened now. True when the galaxy is listed afterwards. universe_open_galaxy calls it too. */
bool universe_restore_listing(universe *U, uint32_t gi);

/* ---- queries ---- */
/* world position of a galaxy / solar system star / planet (doubles) */
void universe_galaxy_pos(const universe *U, uint32_t gi, double out[3]);
void universe_solar_pos(const universe *U, uint32_t gi, uint32_t si, double out[3]);
void universe_planet_pos(const universe *U, uint32_t gi, uint32_t si, uint32_t planet, double out[3]);
/* galaxy-level suggestions (counts of rings/blocks, longest ring, notable solar systems, numerology) */
void universe_galaxy_insights(const universe *U, uint32_t gi, insights *out);

typedef enum { SR_GALAXY = 0, SR_SOLAR, SR_PLANET, SR_WORD } search_kind;
typedef struct {
    search_kind kind;
    uint32_t gi, si, planet;
    char text[160];
} search_result;
/* Search: "GF(2^8)", "2^8", "256", "3301", IRR labels/forms ("0x11B", "283", "x^3+2x+1": a code matches in decimal and
 * in 0x hex whatever the number format), "planet 46", determinant values ("det 35"), and dictionary words found in
 * opened solar systems. universe_search_ex with hidden != NULL drops the results that name a hidden galaxy (galaxy,
 * solar, planet, word, det) and counts them in *hidden; with NULL nothing is dropped (= universe_search, so name
 * lookups still find a hidden galaxy and can say that it is hidden). */
size_t universe_search(const universe *U, const char *query, search_result *out, size_t max);
size_t universe_search_ex(const universe *U, const char *query, search_result *out, size_t max, uint32_t *hidden);

/* (polish-a) the three streams of an opened solar system stop after this many values (whole planets) to keep memory
 * bounded: 16,777,216, or 4,194,304 for runes29 letters (about 1.6 letters and a 9-byte source index per value);
 * 'mgfe_cli words ... --max-values N' applies the same bound */
uint64_t universe_stream_max_values(letter_mode lm);
/* (polish-a) bytes of one opened solar system of `planets` planets (n x n, w limbs per element: 1 for prime and table
 * fields, k otherwise) - the memory line of the estimate and the Settings guard, calibrated against measured private
 * bytes (64 MB at 200,000 planets, 458 MB at 2M, 4.16 GB at 20M for 4x4 GF(2^8) / GF(2^16)) */
double universe_solar_memory(letter_mode letters, uint32_t n, uint32_t w, uint32_t planets);

/* ---- export ---- */
/* Text report of one solar system: identity, chain status, planets (rows, det), the three streams in
 * letters, word hits with traceability and statistics, insights. */
int universe_export_solar(const universe *U, uint32_t gi, uint32_t si, const char *path);
/* CSV with one line per planet: index, flags, row (canonical integers), det, letters */
int universe_export_planets_csv(const universe *U, uint32_t gi, uint32_t si, const char *path);

#endif
