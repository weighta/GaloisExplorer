/* universe_internal.h - private declarations shared by the universe sources (owner: universe).
 *   universe.c         settings, create/destroy, layout of the galaxies, add_field, reconfigure, estimates,
 *                      job submission, poll/install, busy, cancel, trim, positions
 *   universe_jobs.c    the work done on the gfx_pool: listing + batch summaries of a galaxy, the full computation
 *                      of a solar system (chain, streams, words, statistics, insights) and the planet visuals/layout
 *   universe_report.c  galaxy insights, search, text and CSV exports
 *
 * Ownership rule (universe.h threading model): a job reads only its own inputs (copied on the main thread when it
 * is submitted) and writes only its own result object. The main thread installs results in universe_poll(). The
 * shared words are the job's cancel / progress / phase fields (gfx_atomic_*); universe_poll mirrors them into the
 * galaxy / solar structs once per frame. Jobs keep their own gf_field, so freeing or trimming installed data never
 * races with a job. */
#ifndef UNIVERSE_INTERNAL_H
#define UNIVERSE_INTERNAL_H

#include "universe.h"
#include "mat.h"

#define UV_PI 3.14159265358979323846
#define UV_TAU 6.28318530717958647692
#define UV_GOLDEN_ANGLE 2.39996322972865332223   /* pi (3 - sqrt 5) */
#define UV_PHI_CONJ 0.61803398874989484820       /* golden ratio - 1 */

/* job kinds */
enum { UJ_GALAXY = 1, UJ_SOLAR = 2, UJ_EXTEND = 3 };

/* phases (job->phase), for universe_busy */
enum {
    UPH_QUEUED = 0,
    UPH_LISTING,      /* galaxy: enumerating / sampling IRRs */
    UPH_START,        /* galaxy: start digits */
    UPH_BATCH,        /* galaxy: batch summaries */
    UPH_FIELD,        /* solar: building the field */
    UPH_CHAIN,        /* solar: chain_run */
    UPH_BACKWARD,     /* extend: chain_extend_backward */
    UPH_STREAMS,      /* solar: xstream_build */
    UPH_WORDS,        /* solar: dict_search + statistics */
    UPH_INSIGHTS,
    UPH_VISUALS,      /* solar: planet visuals and layout */
    UPH_DONE
};

/* one listed solar system (output of the listing phase) */
typedef struct {
    char     label[48];
    char     form[160];
    uint32_t weight;
    bool     primitive, primitive_known;
} ulist_item;

/* galaxy job: list (optional) + batch summaries */
typedef struct {
    /* inputs (copied on the main thread) */
    uint32_t p, k, n;
    universe_settings set;
    symbols  sym;                 /* deep copy of the first U->row.m symbols (the literal row: Direct uses at most n) */
    bool     do_list;             /* false: resume, irrs / solar_index given */
    bool     identical;           /* every chain is the same (Direct, k > 1, every row symbol < p; SPEC 2.6): the batch
                                     runs chain 0 on the CPU and copies its result */
    uint32_t count;               /* chains */
    uint32_t *irrs;               /* count * (k+1) coefficients */
    uint32_t *solar_index;        /* resume: solar index of chain i (NULL: identity) */
    /* listing output (complete once `listed` is set) */
    ulist_item *items;
    bool     sampled;
    volatile int listed;
    volatile uint32_t list_got, list_total;   /* listing progress: IRRs found so far / wanted (universe_busy) */
    /* start (built in the job from the first IRR) */
    start_info sinfo;
    bool     sinfo_valid;
    /* batch output: res[0 .. published) are final */
    mgfe_batch_result *res;
    volatile uint32_t published;
    volatile uint32_t chunk_base;     /* chains of the chunks before the running one */
    volatile uint32_t chunk_progress; /* finished chains of the running chunk (batch_run progress) */
    batch_device used;
    double   seconds;
    double   list_seconds, batch_seconds;   /* parts of seconds: the listing, the batch (the estimate's work) */
    int      rc;
    char     error[128];
} ugal_job;

/* solar job: full computation (UJ_SOLAR) or backward extension (UJ_EXTEND) */
typedef struct {
    /* inputs */
    uint32_t p, k, n;
    uint32_t irr[GF_MAX_K + 1];
    universe_settings set;
    symbols  sym;                 /* deep copy of the first U->row.m symbols (UJ_SOLAR) */
    const dict *D;                /* shared, read-only */
    float    tilt[2];             /* galaxy disk orientation (planet plane) */
    uint32_t layout_seed;         /* per solar system */
    uint32_t expect_planets;      /* from the summary (progress), 0 = unknown */
    uint32_t max_back;            /* UJ_EXTEND */
    chain_t  chain_in;            /* UJ_EXTEND: deep copy of the installed chain (F set by the job) */
    start_info sinfo_in;          /* UJ_EXTEND */
    bool     extend;
    /* outputs */
    gf_field F;
    bool     field_ready;
    start_info sinfo;
    chain_t  chain;
    xstream  xs[XS_COUNT];
    bool     xs_built[XS_COUNT];
    dict_hits hits[XS_COUNT];
    dict_stats stats[XS_COUNT];
    bool     words_done;          /* hits + stats valid for all streams */
    insights ins;
    planet_vis *pv;
    float    orbit_extent;
    bool     cancelled;
    int      rc;
    char     error[128];
    double   seconds;
} usol_job;

typedef struct ujob {
    int      kind;
    uint32_t gi, si;
    uint32_t gen;                 /* galaxy generation at submission (reconfigure invalidates) */
    gfx_task *task;
    volatile int cancel;
    /* detached by universe_set_row / universe_reconfigure (jobs_cancel_detach_all): nothing of the job is installed, so
       it skips its tail work (insights, planet visuals) once its cancel check stops it */
    volatile int orphaned;
    volatile uint32_t progress;   /* solar: planets processed */
    volatile uint32_t phase;
    volatile uint32_t sub;        /* solar: stream index of the running phase */
    volatile uint32_t total;      /* work items of the running phase (galaxy: chains; solar visuals: planets) */
    volatile uint32_t vprogress;  /* solar: planets whose visuals are done (progress stays the chain count) */
    double   t0;
    ugal_job *G;
    usol_job *S;
    /* main thread only */
    bool     list_installed;
    uint32_t installed;           /* galaxy: results installed so far */
    struct ujob *next;
} ujob;

typedef struct {
    uint32_t gen;
    bool     sinfo_valid;         /* start of the last galaxy job (for insights) */
    start_info sinfo;
    uint32_t n;
    /* cache of universe_galaxy_insights: groups of equal ring lengths, valid for list_version eq_ver */
    bool     eq_valid;
    uint32_t eq_ver, n_eq;
    uint32_t eq_len[3], eq_cnt[3], eq_si[3][4];
} ugal_priv;

/* a cluster of the CLUSTERS layout (universe.c): the galaxies of one characteristic p */
typedef struct {
    uint32_t p;
    double   idx;                 /* walk index (prime index, or its extrapolation beyond the sieve) */
    double   c[3];                /* centre */
    double   bound;               /* radius of a sphere holding every member galaxy */
} ucluster;

/* an asynchronous galaxy-layout switch (universe.c, universe_request_layout): a pool task placing every galaxy in the
   requested layout from a snapshot of what the layout reads (p, k, radius, custom of each galaxy; the sieve) */
typedef struct ulay_task ulay_task;
/* what a placement reads of one galaxy (layout review): universe_jobs.lg keeps one per galaxy (written when the galaxy
   is created or added, never changed), so a switch's snapshot is one sequential copy instead of a pass over the
   galaxy structs (13.7 ms for 1,078,555 galaxies) */
typedef struct { uint32_t p, k; float radius; uint32_t custom; } ulgal;

struct universe_jobs {
    ujob     *head;
    /* (polish-c, crit-perf-08) jobs of an earlier configuration, cancelled by universe_reconfigure without waiting for
       them on the main thread (that took ~100 ms): freed by universe_poll once their tasks have stopped, waited for
       by universe_destroy; nothing of theirs is installed and the job queries (galaxy_job, uv_job_pending,
       universe_busy) do not see them */
    ujob     *orphans;
    bool      own_pool;
    ugal_priv *gp;                /* g_cap entries */
    uint32_t *primes;             /* sieve up to sieve_limit (the walk index of p = its index here: SPEC 10 layouts) */
    uint32_t  nprimes;
    uint32_t  sieve_limit;
    uint32_t  n_default;          /* galaxies of the default universe: U->g[0 .. n_default), the added ones follow */
    /* the clusters of the CLUSTERS layout (the default ones sorted by p, then one per added characteristic in the order
       they were added); kept up to date while set.layout is LAYOUT_CLUSTERS, rebuilt by every switch to it that
       places the galaxies (a switch back to cached positions keeps it: no field was added since it was built) */
    ucluster *cl;
    uint32_t  ncl, clcap;
    int       parse_rc;           /* enc_parse result of the input */
    void     *bench;              /* universe_estimate_prepare: the running throughput measurement (universe.c) */
    /* galaxy layout switches (layout review): `lay` is the task placing the requested layout (NULL = none pending);
       `lay_dead` the cancelled ones still running (universe_poll frees them once stopped, universe_destroy waits for
       them). `lay_gen` bumps whenever a field is added. alt_pos holds the positions of the layout that is not shown
       (alt_layout) and alt_radius its universe radius, valid while alt_valid and alt_gen == lay_gen: a switch back to it
       is a copy. `placed`: the galaxies have positions (the first universe_set_layout of universe_create succeeded). */
    ulay_task *lay, *lay_dead;
    ulgal    *lg;                 /* g_cap entries: the layout inputs of galaxy i (U->g[i].p, k, radius, custom) */
    uint32_t  lay_gen;
    double  (*alt_pos)[3];
    uint32_t  alt_ng, alt_gen;
    double    alt_radius, alt_ext[3];     /* its universe radius and extents (universe.layout_core_extent ...) */
    galaxy_layout alt_layout;
    bool      alt_valid, placed;
    /* universe_visible_extent's cache, valid for (vx_vis, vx_lay, vx_ng) = (vis_version, layout_version, ng) */
    bool      vx_valid;
    uint32_t  vx_vis, vx_lay, vx_ng, vx_core_vis, vx_core_all;
    double    vx_ext[3];
};

/* ---- shared helpers (universe.c) ---- */
uint32_t uv_hash32(uint32_t x);                                 /* the shaders' hash1 */
double   uv_u01(uint32_t h);                                    /* the shaders' u01 */
void     uv_disk_axes(const float tilt[2], double U[3], double V[3], double N[3]);
void     uv_hsv_to_linear(double h, double s, double v, float out[3]);
uint32_t uv_planet_cap(const universe_settings *set, uint32_t p, uint32_t k);
uint32_t uv_matrix_n(const universe *U);                       /* U->row.n */
bool     uv_symbols_copy(symbols *dst, const symbols *src);
/* a deep copy of the first m symbols of src (m <= src->m): what a job of the applied row receives (U->row.m) */
bool     uv_symbols_copy_n(symbols *dst, const symbols *src, uint32_t m);
void     uv_solar_free_heavy(solar *s);
uint32_t uv_solar_planets(const solar *s);                     /* planet count from data or summary, 0 if none */
int      uv_solar_outcome(const solar *s);                      /* chain_status or -1 if not computed */
void     uv_fmt_u64(uint64_t v, char *buf, size_t n);           /* 1,380 */
void     uv_fmt_sci(double log10v, int decimals, char *buf, size_t n);   /* 10^x as "1.39 x 10^139" (superscript, UTF-8) */
void     uv_fmt_count(double log10v, uint64_t exact, bool exact_valid, char *buf, size_t n);  /* 4,080 or 1.39 x 10^139 */
/* an element in the number format fmt (GFX_NUMFMT_*): HEX with p = 2 and q <= 256 two hex digits ("E8"), else
 * gf_format(fmt) (DEC: the canonical integer) */
void     uv_elem_text(const gf_field *F, const gf_limb *a, int fmt, char *buf, size_t n);
bool     uv_job_pending(const universe *U, uint32_t gi, uint32_t si);  /* a solar/extend job for (gi, si) */
/* poly_format cut at a term boundary when it does not fit cap (the listing's form texts) */
void     uv_form_text(uint32_t p, uint32_t k, const uint32_t *f, char *dst, size_t cap);

/* ---- jobs (universe_jobs.c) ---- */
void uv_galaxy_task(void *arg);     /* gfx_task_fn, arg = ujob* (kind UJ_GALAXY) */
void uv_solar_task(void *arg);      /* gfx_task_fn, arg = ujob* (UJ_SOLAR / UJ_EXTEND) */
void uv_gal_job_free(ugal_job *G);
void uv_sol_job_free(usol_job *S);
/* planet visuals + layout for a chain (SPEC 10); used by the solar task. Returns GFX_OK or an error. */
int  uv_planet_visuals(const gf_field *F, const chain_t *C, const xstream *det_stream, const float tilt[2],
                       uint32_t layout_seed, planet_vis **out_pv, float *orbit_extent, volatile const int *cancel,
                       volatile uint32_t *progress);

#endif
