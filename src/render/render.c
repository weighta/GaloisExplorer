/* render.c - the MGFE 3D universe renderer (render.h), OpenGL 4.5+ core profile. Owner: render.
 * GLSL sources: render_shaders.c. PNG writer: render_png.c. Private declarations: render_internal.h.
 *
 * FRAME (render_scene)
 *   HDR pass: RGBA16F colour + DEPTH_COMPONENT32F, reverse-Z (glClipControl(LOWER_LEFT, ZERO_TO_ONE), clear depth 0,
 *   GL_GREATER) with camera_proj(near = RN_NEAR):
 *     1. sky dome      procedural starfield (3 layers, colour temperature, very subtle twinkle, slight parallax)
 *                      + extremely faint dust along a band; exactly black elsewhere
 *     2. galaxies      ONE instanced draw for all galaxies: per instance a quad in the galaxy's disk plane
 *                      (procedural spiral) + a camera-facing bulge sprite; additive. Tiny galaxies become
 *                      flux-conserving blobs (no popping), edge-on disks are boosted, custom galaxies get a halo.
 *                      Subfield filaments: anti-aliased additive lines between galaxy centres (show_filaments).
 *     3. galaxy level  decorative particle disk of the focused galaxy (positions generated in the vertex shader
 *                      from the galaxy seed, following the same spiral as the billboard) + solar-system stars as
 *                      sprites coloured by outcome, sized by star_radius, lighting up when summaries arrive.
 *     4. solar level   central star (sphere impostor + corona), ALL planets in ONE instanced draw of sphere
 *                      impostors (LOD: < 1.5 px point, < 40 px lit sphere + atmosphere rim + ring + moon,
 *                      >= 40 px procedural surface; dead planets black with glowing cracks), faint orbit curve in
 *                      chain order (closed for loops), glows of the dead planet and word hits, gold word path.
 *   Post: bloom (13-tap downsample chain, Karis average on the first level, tent upsample) and ACES-fit tone
 *   mapping with exposure and dithering into the final RGBA8 target; screen-space hover/selection rings on top.
 *   On return the final target is bound for drawing (viewport = full size) and the GL state is reset to defaults
 *   (clip control -1..1, depth test/blend/scissor/cull off, depth func LESS, clear depth 1, program 0, VAO 0),
 *   so the UI can draw on top.
 *
 * PRECISION (relative-to-eye / relative-to-centre)
 *   Galaxy centres: camera-relative offsets computed in double on the CPU every frame (6,600 x 16 bytes).
 *   Stars and planets are uploaded once in their local frames (galaxy-local / star-local floats); per draw the
 *   CPU computes the camera position in that frame rounded to float (origin_local) and the exact camera-relative
 *   position of that rounded point (origin_rel, in double); shaders compute (p - origin_local) + origin_rel, which
 *   is exact for objects near the camera. The central star uses a direct double-precision offset.
 *
 * DATA UPLOADS (no per-frame heap allocation; arrays only grow)
 *   - galaxy static attributes (disk basis from tilt, radius, arms, colour, seed, flags): when a galaxy's flags
 *     change or universe.version changes; per-frame camera-relative centres + appear fade.
 *   - solar stars of the focused galaxy: when the galaxy, its list_version or any solar status changes.
 *   - planets: once per (galaxy, solar, pv, count, vis_version) into one SSBO (64 bytes per planet), LRU of 3,
 *     progressively: at most RN_UPLOAD_PER_FRAME planets per frame, the drawn prefix growing meanwhile (one upload of
 *     20M planets froze a frame for a second), converted straight into a persistently mapped staging ring (allocated
 *     at start-up, RN_UP_RING fenced regions) and copied on the GPU, so the driver never grows its own staging
 *     memory mid-frame (30+ ms stalls). A uniform grid over the planet positions (CPU, built afterwards in steps of
 *     RN_GRID_PER_FRAME) serves labels and the planets_detailed statistic; labels wait for it.
 *
 * GALAXY DISK CONVENTION (for universe.c): disk axes from galaxy.tilt = {t0, t1} (radians)
 *     U = ( cos t1, 0, -sin t1 ),  V = ( cos t0 sin t1, -sin t0, cos t0 cos t1 ),  normal N = V x U
 *   i.e. the XZ plane tilted by t0 about X, then turned by t1 about Y. Spiral arm j of the billboard and of the
 *   particle disk is centred on phi = phi0 + wind * ln(rho) + 2 pi j / arms (rho in galaxy radii, phi = atan2(v, u),
 *   phi0/wind from the seed: see galaxy_shape in render_shaders.c).
 *
 * PICKING: render_pick draws the pickable objects of the current level into an R32UI + DEPTH32F target with the
 *   same transforms (universe: galaxies; galaxy: its stars, other galaxies as background; solar: planets, the
 *   central star, the other stars), restricted by a scissor box around the cursor, reads that box back and returns
 *   the id nearest to the cursor. Small objects are inflated to a minimum radius of RN_PICK_RADIUS px (x dpi);
 *   inflated fragments sit in a depth tier below every real surface and are ordered by screen distance, so a real
 *   hit wins, else the object nearest to the cursor. Ids: kind << 30 | index. pick_result.world = centre of the
 *   picked object in double precision (PICK_NONE: a point on the cursor ray at the focus distance). The final
 *   target stays bound afterwards, so picking can happen between render_scene and the UI. render_pick waits for the
 *   GPU (clicks); render_pick_request / render_pick_poll copy the box into a pixel-pack buffer behind a fence and
 *   return the result once it has signalled (hover: no frame waits for the GPU).
 *   render_save_png = render_capture (readback) + render_png_encode (any thread: F12 encodes on a pool task).
 *
 * LABELS: (x, y) = top-left corner of the label text in pixels (top-left origin), placed beside the object (right,
 *   else left, above, below), never overlapping each other or the selection/hover rings; big = 1 for the focused
 *   solar system and selected objects (draw with a larger font). Width/height are estimated from the string length
 *   and plat_dpi_scale() (UI_FONT_LABEL ~14 px, big ~17 px). Planet labels hidden behind nearer planets or the star
 *   are dropped. alpha multiplies the colour's alpha.
 *
 * ANIMATION: view.time drives twinkle, rotation and pulses (pass seconds, e.g. plat_time()). A universe seen for
 *   the first time (new universe pointer or new universe.explode_gen) plays the "explosion": galaxies fade in
 *   from the centre outwards over ~1.6 s; galaxies added later (custom fields) fade in individually. A live row
 *   change (universe_set_row) keeps explode_gen: no replay. A galaxy that cannot hold the applied row (galaxy.hidden,
 *   SPEC 2.5) fades out over RN_VIS_FADE (0.25 s), and back in when a later row fits it; at 0 it is neither drawn nor
 *   pickable (its frame alpha multiplies the gain the shader kills at 0) and its filaments go when the fade ends.
 *
 * GALAXY LAYOUT (SPEC 10: clusters or colour wheel; a switch is installed by universe_poll or app_set_layout):
 *   everything here that depends on where the galaxies are is derived from galaxy.pos every frame (camera-relative
 *   centres, filaments, labels, picking, the stars and planets of the focused galaxy), so a switch shows in the frame
 *   it is installed. universe.layout_version tells the two things that remember positions: an explosion still under
 *   way re-times its wave for the galaxies not yet shown, and an asynchronous hover pick drawn before the switch is
 *   dropped. Galaxy names use the wheel-tuned scoring only in the wheel layout (add_galaxy_cands).
 *
 * CACHES: planet buffers are keyed by (gi, si, pv pointer, chain.count, vis_version). Call render_forget() when
 *   universe_trim() releases a solar system's data or a galaxy's solars array is rebuilt.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include "gl.h"
#include "platform.h"
#include "render.h"
#include "ui.h"
#include "render_internal.h"

/* ========================================================================================= constants === */
#define RN_PI             3.14159265358979323846
#define RN_NEAR           1e-7       /* near plane in world units: reverse-Z float depth keeps relative precision */
#define RN_BLOOM_MAX      6
#define RN_BLOOM_K        0.07f      /* bloom amount ("subtle") */
#define RN_PICK_RADIUS    6.0f       /* px (x dpi): minimum clickable radius */
#define RN_PICK_BOX       8          /* px: readback half size around the cursor */
#define RN_MAX_CAND       512        /* label candidates kept per frame */
#define RN_MAX_LABELS     64
#define RN_PLANET_SLOTS   3          /* planet buffers cached (LRU) */
#define RN_UPLOAD_PER_FRAME 131072u  /* planets converted and uploaded per frame (about 5 ms; 200,000 take 2 frames) */
#define RN_GRID_PER_FRAME   524288u  /* planets per frame and pass of the label grid (a few ms) */
#define RN_STAGING_BYTES  (1u << 20)
#define RN_UP_RING        2          /* planet upload staging: persistently mapped ring of 2 frame regions + fences */
#define RN_PARTICLES      120000
#define RN_RING           3          /* per-frame galaxy data: persistently mapped ring of 3 regions + fences */
#define RN_GAL_PRESIZE    8192u      /* galaxy arrays sized at start-up: every GF(q), q <= 65,536 (6,617) + custom fields */
#define RN_APPEAR_SPREAD  1.2        /* s: explosion stagger from the centre to the edge */
#define RN_APPEAR_FADE    0.45       /* s: fade-in of one galaxy */
#define RN_DETAIL_PX      40.0       /* procedural-surface LOD threshold (planets_detailed) */
#define RN_LABEL_PLANET_PX 5.0       /* planets get a label from this projected radius */
#define RN_MAX_OCC        32         /* planets/stars that can hide planet labels */
#define RN_MAX_AVOID      32         /* UI rectangles labels stay out of */
#define RN_VIS_FADE       0.25       /* s: a galaxy that stops (or starts) holding the row fades out (in) */

/* the 3D scene keeps its colours when the UI switches to the console theme (design B8.7): render-local pins of the
   values the UI tokens had (selection ring and selected labels, galaxy labels and the hovered planet, planet labels) */
#define RN_COL_SELECT     UI_RGBA(120, 190, 255, 255)
#define RN_COL_LABEL      UI_RGBA(222, 228, 240, 255)
#define RN_COL_LABEL_DIM  UI_RGBA(140, 150, 170, 255)

#define ID_KIND(id)  ((uint32_t)(id) >> 30)
#define ID_INDEX(id) ((uint32_t)(id) & 0x3FFFFFFFu)

/* ======================================================================================= GPU layouts === */
typedef struct { float u_r[4], v_arms[4], col[4]; uint32_t info[4]; } gpu_galaxy;      /* std430, 64 bytes */
typedef struct { float pos_size[4], col[4], extra[4]; uint32_t info[4]; } gpu_star;    /* 64 bytes */
typedef struct { float pos_r[4], col_atmo[4], band[4]; uint32_t info[4]; } gpu_planet; /* 64 bytes */
_Static_assert(sizeof(gpu_galaxy) == 64, "gpu_galaxy layout");
_Static_assert(sizeof(gpu_star) == 64, "gpu_star layout");
_Static_assert(sizeof(gpu_planet) == 64, "gpu_planet layout");

typedef struct {                 /* std140 FrameUBO (render_shaders.c) */
    float viewproj[16], view[16];
    float fwd[4], right[4], up[4], vp[4], misc[4], campos[4], pick[4];
} frame_block;
_Static_assert(sizeof(frame_block) == 240, "frame block layout");

/* ========================================================================================== programs === */
typedef struct { GLuint id; GLint loc[12]; } prog_t;

enum { UBG_GAIN, UBG_NEB };
enum { UGA_FOCUS, UGA_FOCUS_GAIN, UGA_GAIN, UGA_SKIP };
enum { UPT_GAL_REL, UPT_U, UPT_V, UPT_R, UPT_ARMS, UPT_SEED, UPT_COL, UPT_GAIN };
enum { UST_ORIGIN_LOCAL, UST_ORIGIN_REL, UST_SKIP, UST_GAIN, UST_DENS, UST_FADE };
enum { USU_C, USU_R, USU_COL, USU_MODE, USU_ID, USU_GAIN };
enum { UPL_ORIGIN_LOCAL, UPL_ORIGIN_REL, UPL_STAR_REL, UPL_SCALE, UPL_POINT_FLOOR, UPL_LIGHT };
enum { UGL_ORIGIN_LOCAL, UGL_ORIGIN_REL, UGL_SCALE, UGL_KIND };
enum { ULN_ORIGIN_LOCAL, ULN_ORIGIN_REL, ULN_MODE, ULN_COUNT, ULN_WIDTH, ULN_COLOR, ULN_COLOR2 };
enum { UBD_TEXEL, UBD_KARIS };
enum { UBU_TEXEL, UBU_RADIUS };
enum { UTM_BLOOM_K };
enum { URG_RING, URG_COL };

static const char *const UN_BG[] = { "u_gain", "u_neb", NULL };
static const char *const UN_GAL[] = { "u_focus", "u_focus_gain", "u_gain", "u_skip", NULL };
static const char *const UN_PT[] = { "u_gal_rel", "u_U", "u_V", "u_R", "u_arms", "u_seed", "u_col", "u_gain", NULL };
static const char *const UN_ST[] = { "u_origin_local", "u_origin_rel", "u_skip", "u_gain", "u_dens", "u_fade", NULL };
static const char *const UN_SUN[] = { "u_c", "u_r", "u_col", "u_mode", "u_id", "u_gain", NULL };
static const char *const UN_PL[] = { "u_origin_local", "u_origin_rel", "u_star_rel", "u_scale", "u_point_floor",
                                     "u_light", NULL };
static const char *const UN_GL[] = { "u_origin_local", "u_origin_rel", "u_scale", "u_kind", NULL };
static const char *const UN_LN[] = { "u_origin_local", "u_origin_rel", "u_mode", "u_count", "u_width", "u_color",
                                     "u_color2", NULL };
static const char *const UN_BD[] = { "u_texel", "u_karis", NULL };
static const char *const UN_BU[] = { "u_texel", "u_radius", NULL };
static const char *const UN_TM[] = { "u_bloom_k", NULL };
static const char *const UN_RG[] = { "u_ring", "u_rcol", NULL };
static const char *const UN_NONE[] = { NULL };
static const char *const *const UNIFORM_NAMES[RS_COUNT] = {
    UN_BG, UN_GAL, UN_PT, UN_ST, UN_SUN, UN_PL, UN_GL, UN_LN, UN_BD, UN_BU, UN_TM, UN_RG, UN_NONE
};

/* ===================================================================================== planet caches === */
typedef struct {
    bool     used;
    uint32_t gi, si;
    const planet_vis *pv;            /* identity only (compared, never dereferenced from the cache) */
    uint32_t count, vis_version;
    GLuint   buf;                    /* gpu_planet[count], SSBO binding 3 */
    size_t   buf_bytes;
    GLuint   hl_buf;                 /* highlight entries (index | kind << 30), SSBO binding 4 */
    uint32_t n_hl, hl_cap;
    uint32_t dead, start;            /* planet indices, UINT32_MAX if none */
    float    max_r, min_dist;        /* largest planet radius, smallest distance from the star */
    float    gmin[3], gcell;         /* uniform grid over planet positions (star-local) */
    int      gdim[3];
    uint32_t *cell_start;            /* ncells + 1 */
    float    *cell_maxr;             /* ncells */
    uint32_t *items;                 /* count planet indices sorted by cell */
    size_t   cells_cap, items_cap;
    uint64_t last_use;
    /* progressive upload (crit-perf-08): at most RN_UPLOAD_PER_FRAME planets per frame go to the GPU, the drawn prefix
       grows meanwhile (20M planets froze one frame for a second); the grid and the highlight list follow the last one */
    uint32_t ndraw;                  /* planets uploaded and drawable (count once complete) */
    bool     grid_ready;             /* grid and highlight list built: the upload is complete */
    float    ub_min[3], ub_max[3];   /* bounds of the planets uploaded so far */
    int      gphase;                 /* grid build: 0 not started, 1 counting, 2 placing, 3 done */
    uint32_t gnext;                  /* next planet of the current grid pass */
    uint32_t up_nhl;                 /* highlighted planets seen so far */
    uint64_t up_frame;               /* frame of the last upload step (one step per frame) */
} planet_cache;

/* ===================================================================================== label support === */
enum { LK_GALAXY = 1, LK_SOLAR, LK_PLANET };
typedef struct {
    float    score, sx, sy, rpx, alpha;
    uint32_t color;
    uint8_t  kind, big;
    uint32_t a, b, c;                /* galaxy, solar, planet */
} label_cand;

/* ========================================================================================== context === */
struct render_ctx {
    int w, h;
    /* targets */
    GLuint fbo_hdr, tex_hdr, tex_depth;
    GLuint fbo_final, tex_final;
    GLuint fbo_bloom[RN_BLOOM_MAX], tex_bloom[RN_BLOOM_MAX];
    int    bw[RN_BLOOM_MAX], bh[RN_BLOOM_MAX], nbloom;
    GLuint fbo_pick, tex_pick, tex_pick_depth;
    int    pick_w, pick_h;
    /* programs and shared objects */
    prog_t prog[RS_COUNT], pick[RS_COUNT];
    GLuint vao, ubo, dummy;
    /* per-frame camera */
    frame_block fb;
    double cam[3], fwd[3], right[3], up[3];
    double focal, tanh_half;
    float  time;
    float  dpi;
    /* galaxies */
    GLuint      gal_static_buf, gal_frame_buf;
    uint8_t    *gal_map;             /* persistent mapping of gal_frame_buf (NULL: glNamedBufferSubData fallback) */
    size_t      gal_region;          /* bytes per ring region */
    uint32_t    gal_slot;            /* region written this frame */
    GLsync      gal_fence[RN_RING];  /* GPU finished reading a region */
    uint32_t    gal_cap, gal_n;
    gpu_galaxy *gal_static;
    float      *gal_frame;           /* 4 floats per galaxy: camera-relative centre, fade */
    uint8_t    *gal_flags;
    float      *appear_t;
    float      *vis_a;               /* per galaxy 0..1: holds the applied row (1) or not (0), fading over RN_VIS_FADE */
    const universe *last_U;
    uint32_t    explode_gen;         /* universe.explode_gen seen: a new one replays the explosion */
    uint32_t    known_ng, static_version;
    bool        static_valid;
    /* visibility of the galaxies (universe.vis_version): the version last seen, when it changed (R->time) and the one
       whose fades have ended (filaments are rebuilt for it, so they go and come when a fade ends) */
    uint32_t    vis_seen, vis_settled;
    float       vis_change_t, vis_t_prev;
    bool        vis_valid;
    /* the explosion (galaxies 0 .. explode_n appear from the centre outwards from explode_t0 on) and the universe's
       layout_version its appear times were computed for: a layout switch during it re-times them for the new places */
    float       explode_t0;
    uint32_t    explode_n, layout_ver;
    GLuint      pair_buf;
    uint32_t    n_pairs, pair_cap, pairs_version, pairs_ng, pairs_vis;
    bool        pairs_valid;
    GLuint      deco_static_buf, deco_frame_buf;
    /* stars of the focused galaxy */
    GLuint      star_buf;
    uint32_t    star_cap, star_n, star_gi, star_listver;
    gpu_star   *stars;
    uint8_t    *star_code;
    float      *star_lit;
    const universe *star_U;
    const solar *star_solars;
    bool        star_valid;
    float       star_max_r;
    uint32_t    star_cnt[5];         /* stars per outcome (0 grey .. 4 other): label ranking by rarity */
    uint32_t    star_best_ring, star_quick_block;   /* longest ring / quickest block (UINT32_MAX: none) */
    /* planets */
    planet_cache pc[RN_PLANET_SLOTS];
    uint64_t    frame_no;
    void       *staging;             /* RN_STAGING_BYTES (uploads without the staging ring) */
    GLuint      up_buf;              /* planet upload ring: RN_UP_RING regions of RN_UPLOAD_PER_FRAME planets, */
    uint8_t    *up_map;              /*   persistently mapped (NULL: SubData through `staging` instead) */
    GLsync      up_fence[RN_UP_RING];/* the GPU finished copying out of a region */
    int         up_slot;
    uint32_t   *scratch;
    size_t      scratch_cap;
    /* word path */
    GLuint      word_buf;
    uint32_t    word_cap, n_word;
    uint64_t    word_hash;
    const planet_cache *word_pc;
    /* labels */
    label_cand  cand[RN_MAX_CAND];
    int         ncand;
    render_label labels[RN_MAX_LABELS];
    size_t      nlabels;
    float       lrect[RN_MAX_LABELS][4];
    float       resv[4][4];          /* screen areas kept free of labels (selection / hover rings) */
    int         nresv;
    struct { double c[3], r, ang; uint32_t pi; } occ[RN_MAX_OCC];   /* camera-relative occluders, r / distance */
    int         nocc;
    const solar *lab_S;              /* solar system of the planet candidates (this frame) */
    double      lab_spos[3];
    render_measure_fn lab_measure;   /* exact label widths (render_set_label_measure), NULL: estimate */
    void       *lab_measure_user;
    float       avoid[RN_MAX_AVOID][4];   /* screen areas covered by the UI (render_set_label_avoid) */
    int         navoid;
    /* asynchronous hover picks (render_pick_request / render_pick_poll): the id box goes to a pixel-pack buffer and
       is read once its fence has signalled, so a hover pick never waits for the GPU (crit-perf-07) */
    GLuint      pick_pbo;
    GLsync      pick_fence;
    struct { int x0, y0, bw, bh, px, gy, level; uint32_t gi, si, layout_ver; } pick_q;
    /* stats */
    render_stats stats;
};

/* =========================================================================================== helpers === */
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float smooth01(float a, float b, float x)
{
    float t = clampf((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
static float fin(float v, float dflt) { return isfinite(v) ? v : dflt; }

static float srgb_to_linear(int v)
{
    double c = v / 255.0;
    return (float)(c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4));
}

/* out = a * b, column-major 4x4 */
static void mat4_mul(float out[16], const float a[16], const float b[16])
{
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++) s += a[k * 4 + r] * b[c * 4 + k];
            out[c * 4 + r] = s;
        }
}

static void *grow(void *p, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap && p) return p;
    size_t c = *cap ? *cap : 64;
    while (c < need) c *= 2;
    void *np = realloc(p, c * elem);
    if (!np) return NULL;
    *cap = c;
    return np;
}

/* project a camera-relative point (double) to pixels (top-left origin); false if behind the camera */
static bool project_rel(const render_ctx *R, const double d[3], float *sx, float *sy, double *depth)
{
    double z = d[0] * R->fwd[0] + d[1] * R->fwd[1] + d[2] * R->fwd[2];
    if (depth) *depth = z;
    if (!(z > 0.0)) return false;
    double x = d[0] * R->right[0] + d[1] * R->right[1] + d[2] * R->right[2];
    double y = d[0] * R->up[0] + d[1] * R->up[1] + d[2] * R->up[2];
    *sx = (float)(R->w * 0.5 + x / z * R->focal);
    *sy = (float)(R->h * 0.5 - y / z * R->focal);
    return true;
}

static bool project_world(const render_ctx *R, const double p[3], float *sx, float *sy, double *dist)
{
    double d[3] = { p[0] - R->cam[0], p[1] - R->cam[1], p[2] - R->cam[2] };
    if (dist) *dist = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    return project_rel(R, d, sx, sy, NULL);
}

/* galaxy disk axes from tilt (see the header comment) */
static void disk_axes(const galaxy *g, double U[3], double V[3])
{
    double t0 = isfinite(g->tilt[0]) ? g->tilt[0] : 0.0, t1 = isfinite(g->tilt[1]) ? g->tilt[1] : 0.0;
    U[0] = cos(t1);            U[1] = 0.0;      U[2] = -sin(t1);
    V[0] = cos(t0) * sin(t1);  V[1] = -sin(t0); V[2] = cos(t0) * cos(t1);
}

static float galaxy_radius(const galaxy *g)
{
    return (g->radius > 0.0f && isfinite(g->radius)) ? g->radius : 100.0f;
}

static void solar_world(const galaxy *g, const solar *s, double out[3])
{
    for (int i = 0; i < 3; i++) out[i] = g->pos[i] + (double)fin(s->local_pos[i], 0.0f);
}

/* outcome of a solar system: 0 not computed, 1 ring, 2 blocked, 3 capped, 4 other (cancelled/empty) */
static int solar_outcome(const solar *s)
{
    int st = -1;
    /* a chain cancelled part-way keeps the batch summary's outcome */
    if (s->state == SS_READY && !(s->chain.status == CH_CANCELLED && s->summary_valid)) st = (int)s->chain.status;
    else if (s->summary_valid) st = (int)s->summary.status;
    switch (st) {
    case CH_LOOP: return 1;
    case CH_BLOCKED: case CH_BLOCKED_ZERO: return 2;
    case CH_CAPPED: return 3;
    case -1: return 0;
    default: return 4;
    }
}

static void outcome_color(int oc, float out[3])
{
    static const int C[5][3] = { { 140, 150, 170 }, { 150, 210, 255 }, { 255, 140, 90 }, { 190, 150, 255 },
                                 { 140, 150, 170 } };
    int k = (oc >= 0 && oc < 5) ? oc : 0;
    for (int i = 0; i < 3; i++) out[i] = srgb_to_linear(C[k][i]);
}

static uint32_t outcome_ui_color(int oc)
{
    switch (oc) {
    case 1: return UI_COL_RING;
    case 2: return UI_COL_BLOCKED;
    case 3: return UI_COL_CAPPED;
    default: return RN_COL_LABEL_DIM;
    }
}

/* camera position in a local frame rounded to float, and the exact camera-relative position of that point */
static void rtc_origin(const render_ctx *R, const double origin_world[3], float local[3], float rel[3])
{
    for (int i = 0; i < 3; i++) {
        local[i] = (float)(R->cam[i] - origin_world[i]);
        rel[i] = (float)((origin_world[i] + (double)local[i]) - R->cam[i]);
    }
}

/* ==================================================================================== GL state utils === */
enum { BL_NONE, BL_ADD, BL_PREMUL, BL_ALPHA };
static void set_blend(int mode)
{
    if (mode == BL_NONE) { glDisable(GL_BLEND); return; }
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    if (mode == BL_ADD) glBlendFunc(GL_ONE, GL_ONE);
    else if (mode == BL_PREMUL) glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    else glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

static void set_depth(bool test, bool write, GLenum func)
{
    if (test) { glEnable(GL_DEPTH_TEST); glDepthFunc(func); } else glDisable(GL_DEPTH_TEST);
    glDepthMask(write ? GL_TRUE : GL_FALSE);
}

static void bind_ssbo(GLuint binding, GLuint buf)
{
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, buf);
}

/* shared state at the start of a 3D pass */
static void begin_3d_state(render_ctx *R)
{
    glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glDisable(GL_MULTISAMPLE);
    glEnable(GL_PROGRAM_POINT_SIZE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(R->vao);
    for (GLuint b = 1; b <= 6; b++) bind_ssbo(b, R->dummy);     /* every block backed by a buffer */
}

/* defaults for whoever draws next (the UI) */
static void end_3d_state(void)
{
    glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glClearDepth(1.0);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_PROGRAM_POINT_SIZE);
    glEnable(GL_MULTISAMPLE);
    glUseProgram(0);
    glBindVertexArray(0);
}

/* ====================================================================================== shader build === */
static GLuint compile_stage(GLenum stage, int which, int pick)
{
    char head[128];
    snprintf(head, sizeof head, "#version 430 core\n#define PICK %d\n#define %s 1\n", pick,
             stage == GL_VERTEX_SHADER ? "VERTEX" : "FRAGMENT");
    const GLchar *src[5] = { head, "#line 1 1\n", rs_common_glsl, "#line 1 2\n", rs_sources[which].body };
    GLuint s = glCreateShader(stage);
    glShaderSource(s, 5, src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[8192];
        glGetShaderInfoLog(s, (GLsizei)sizeof log, NULL, log);
        fprintf(stderr, "[render] %s shader '%s' (pick %d) failed to compile (source 1 = common, 2 = body):\n%s\n",
                stage == GL_VERTEX_SHADER ? "vertex" : "fragment", rs_sources[which].name, pick, log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static bool build_program(prog_t *p, int which, int pick)
{
    memset(p, 0, sizeof *p);
    for (int i = 0; i < 12; i++) p->loc[i] = -1;
    GLuint vs = compile_stage(GL_VERTEX_SHADER, which, pick);
    GLuint fs = vs ? compile_stage(GL_FRAGMENT_SHADER, which, pick) : 0;
    if (!vs || !fs) { if (vs) glDeleteShader(vs); return false; }
    GLuint id = glCreateProgram();
    glAttachShader(id, vs);
    glAttachShader(id, fs);
    glLinkProgram(id);
    glDetachShader(id, vs);
    glDetachShader(id, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(id, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(id, (GLsizei)sizeof log, NULL, log);
        fprintf(stderr, "[render] program '%s' (pick %d) failed to link:\n%s\n", rs_sources[which].name, pick, log);
        glDeleteProgram(id);
        return false;
    }
    p->id = id;
    const char *const *names = UNIFORM_NAMES[which];
    for (int i = 0; names[i] && i < 12; i++) p->loc[i] = glGetUniformLocation(id, names[i]);
    return true;
}

/* =========================================================================================== targets === */
static GLuint make_tex(GLenum fmt, int w, int h, GLenum filter)
{
    GLuint t = 0;
    glCreateTextures(GL_TEXTURE_2D, 1, &t);
    glTextureStorage2D(t, 1, fmt, w, h);
    glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, (GLint)filter);
    glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, (GLint)filter);
    glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

static GLuint make_fbo(GLuint color, GLuint depth)
{
    GLuint f = 0;
    glCreateFramebuffers(1, &f);
    glNamedFramebufferTexture(f, GL_COLOR_ATTACHMENT0, color, 0);
    if (depth) glNamedFramebufferTexture(f, GL_DEPTH_ATTACHMENT, depth, 0);
    glNamedFramebufferDrawBuffer(f, GL_COLOR_ATTACHMENT0);
    glNamedFramebufferReadBuffer(f, GL_COLOR_ATTACHMENT0);
    if (glCheckNamedFramebufferStatus(f, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "[render] framebuffer incomplete\n");
        glDeleteFramebuffers(1, &f);
        return 0;
    }
    return f;
}

static void del_fbo(GLuint *f) { if (*f) glDeleteFramebuffers(1, f); *f = 0; }
static void del_tex(GLuint *t) { if (*t) glDeleteTextures(1, t); *t = 0; }
static void del_buf(GLuint *b) { if (*b) glDeleteBuffers(1, b); *b = 0; }

static void targets_free(render_ctx *R)
{
    del_fbo(&R->fbo_hdr); del_tex(&R->tex_hdr); del_tex(&R->tex_depth);
    del_fbo(&R->fbo_final); del_tex(&R->tex_final);
    for (int i = 0; i < RN_BLOOM_MAX; i++) { del_fbo(&R->fbo_bloom[i]); del_tex(&R->tex_bloom[i]); }
    R->nbloom = 0;
    del_fbo(&R->fbo_pick); del_tex(&R->tex_pick); del_tex(&R->tex_pick_depth);
    R->pick_w = R->pick_h = 0;
    R->w = R->h = 0;
}

static bool targets_make(render_ctx *R, int w, int h)
{
    R->tex_hdr = make_tex(GL_RGBA16F, w, h, GL_LINEAR);
    R->tex_depth = make_tex(GL_DEPTH_COMPONENT32F, w, h, GL_NEAREST);
    R->fbo_hdr = make_fbo(R->tex_hdr, R->tex_depth);
    R->tex_final = make_tex(GL_RGBA8, w, h, GL_LINEAR);
    R->fbo_final = make_fbo(R->tex_final, 0);
    int bw = w, bh = h;
    R->nbloom = 0;
    for (int i = 0; i < RN_BLOOM_MAX; i++) {
        bw = (bw + 1) / 2;
        bh = (bh + 1) / 2;
        if (bw < 4 || bh < 4) break;
        R->tex_bloom[i] = make_tex(GL_R11F_G11F_B10F, bw, bh, GL_LINEAR);
        R->fbo_bloom[i] = make_fbo(R->tex_bloom[i], 0);
        R->bw[i] = bw;
        R->bh[i] = bh;
        if (!R->fbo_bloom[i]) return false;
        R->nbloom++;
    }
    R->w = w;
    R->h = h;
    return R->fbo_hdr && R->fbo_final;
}

static bool pick_target(render_ctx *R, int w, int h)
{
    if (R->fbo_pick && R->pick_w == w && R->pick_h == h) return true;
    del_fbo(&R->fbo_pick); del_tex(&R->tex_pick); del_tex(&R->tex_pick_depth);
    R->tex_pick = make_tex(GL_R32UI, w, h, GL_NEAREST);
    R->tex_pick_depth = make_tex(GL_DEPTH_COMPONENT32F, w, h, GL_NEAREST);
    R->fbo_pick = make_fbo(R->tex_pick, R->tex_pick_depth);
    R->pick_w = w;
    R->pick_h = h;
    return R->fbo_pick != 0;
}

/* ===================================================================================== create/destroy === */
static bool gl_ok_for_renderer(void)
{
    if (!gl_version_at_least(4, 5)) {
        fprintf(stderr, "[render] OpenGL 4.5 or newer is required (clip control, direct state access)\n");
        return false;
    }
    if (!glClipControl || !glCreateBuffers || !glNamedBufferData || !glNamedBufferSubData || !glCreateTextures ||
        !glTextureStorage2D || !glCreateFramebuffers || !glNamedFramebufferTexture || !glBindTextureUnit ||
        !glProgramUniform1f || !glGetTextureImage || !glClearNamedFramebufferfv || !glClearNamedFramebufferuiv ||
        !glCreateVertexArrays || !glCheckNamedFramebufferStatus) {
        fprintf(stderr, "[render] missing OpenGL 4.5 entry points: %s\n", gl_missing());
        return false;
    }
    return true;
}

/* the planet upload ring (crit-perf-08): glNamedBufferSubData of 1 MB blocks stalled 30+ ms at a time on the first
 * big solar systems while the driver grew its own staging memory; planets are converted straight into a persistently
 * mapped region instead and copied on the GPU. Allocated once at start-up (16 MB of system memory); each region is
 * fenced after its copy. A GL debug context reports each large copy as NVIDIA hint #131154 ("pixel transfer is
 * synchronized with 3D rendering"): the copy runs in the 3D queue (about 1 ms of GPU time); the CPU never waits. */
static void up_ring_create(render_ctx *R)
{
    const GLbitfield fl = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const size_t bytes = (size_t)RN_UPLOAD_PER_FRAME * sizeof(gpu_planet) * RN_UP_RING;
    if (!glNamedBufferStorage || !glMapNamedBufferRange || !glCopyNamedBufferSubData || !glFenceSync) return;
    glCreateBuffers(1, &R->up_buf);
    if (!R->up_buf) return;
    glNamedBufferStorage(R->up_buf, (GLsizeiptr)bytes, NULL, fl | GL_CLIENT_STORAGE_BIT);
    R->up_map = (uint8_t *)glMapNamedBufferRange(R->up_buf, 0, (GLsizeiptr)bytes, fl);
    if (!R->up_map) del_buf(&R->up_buf);                  /* fallback: SubData through R->staging */
}

static void up_ring_free(render_ctx *R)
{
    for (int i = 0; i < RN_UP_RING; i++)
        if (R->up_fence[i]) { glDeleteSync(R->up_fence[i]); R->up_fence[i] = 0; }
    if (R->up_map && R->up_buf) glUnmapNamedBuffer(R->up_buf);
    R->up_map = NULL;
    del_buf(&R->up_buf);
}

static bool gal_reserve(render_ctx *R, uint32_t n);

render_ctx *render_create(void)
{
    if (!gl_ok_for_renderer()) return NULL;
    render_ctx *R = (render_ctx *)calloc(1, sizeof *R);
    if (!R) return NULL;
    R->staging = malloc(RN_STAGING_BYTES);
    if (!R->staging) { free(R); return NULL; }
    up_ring_create(R);
    bool ok = true;
    for (int i = 0; i < RS_COUNT && ok; i++) {
        ok = build_program(&R->prog[i], i, 0);
        if (ok && rs_sources[i].pickable) ok = build_program(&R->pick[i], i, 1);
    }
    if (!ok) { render_destroy(R); return NULL; }
    glCreateVertexArrays(1, &R->vao);
    glCreateBuffers(1, &R->ubo);
    glNamedBufferData(R->ubo, sizeof(frame_block), NULL, GL_DYNAMIC_DRAW);
    glCreateBuffers(1, &R->dummy);
    {
        static const float zero[16] = { 0 };
        glNamedBufferData(R->dummy, sizeof zero, zero, GL_STATIC_DRAW);
    }
    /* decorative galaxy for the title screen (no universe): one static entry + one frame entry */
    glCreateBuffers(1, &R->deco_static_buf);
    glCreateBuffers(1, &R->deco_frame_buf);
    {
        gpu_galaxy e;
        memset(&e, 0, sizeof e);
        double t0 = 1.05, t1 = 0.6;
        e.u_r[0] = (float)cos(t1); e.u_r[1] = 0.0f; e.u_r[2] = (float)-sin(t1); e.u_r[3] = 2600.0f;
        e.v_arms[0] = (float)(cos(t0) * sin(t1)); e.v_arms[1] = (float)-sin(t0);
        e.v_arms[2] = (float)(cos(t0) * cos(t1)); e.v_arms[3] = 2.0f;
        e.col[0] = 0.55f; e.col[1] = 0.62f; e.col[2] = 1.0f;
        e.info[0] = 0x9E3779B9u; e.info[1] = 0; e.info[2] = 0;
        glNamedBufferData(R->deco_static_buf, sizeof e, &e, GL_STATIC_DRAW);
        glNamedBufferData(R->deco_frame_buf, 16, NULL, GL_DYNAMIC_DRAW);
    }
    R->star_gi = UINT32_MAX;
    for (int i = 0; i < RN_PLANET_SLOTS; i++) { R->pc[i].dead = UINT32_MAX; R->pc[i].start = UINT32_MAX; }
    R->dpi = 1.0f;
    /* (crit-perf-08) the galaxy arrays and buffers for a whole universe now, not in the first frame after the
       explosion (creating and mapping the ring there took ~15 ms); a larger universe still grows them */
    (void)gal_reserve(R, RN_GAL_PRESIZE);
    return R;
}

static void gal_ring_free(render_ctx *R);

static void planet_cache_free(planet_cache *e)
{
    del_buf(&e->buf);
    del_buf(&e->hl_buf);
    free(e->cell_start); free(e->cell_maxr); free(e->items);
    memset(e, 0, sizeof *e);
    e->dead = e->start = UINT32_MAX;
}

void render_destroy(render_ctx *R)
{
    if (!R) return;
    targets_free(R);
    if (R->pick_fence) glDeleteSync(R->pick_fence);
    del_buf(&R->pick_pbo);
    for (int i = 0; i < RS_COUNT; i++) {
        if (R->prog[i].id) glDeleteProgram(R->prog[i].id);
        if (R->pick[i].id) glDeleteProgram(R->pick[i].id);
    }
    if (R->vao) glDeleteVertexArrays(1, &R->vao);
    del_buf(&R->ubo); del_buf(&R->dummy);
    gal_ring_free(R);
    up_ring_free(R);
    del_buf(&R->gal_static_buf); del_buf(&R->pair_buf);
    del_buf(&R->deco_static_buf); del_buf(&R->deco_frame_buf);
    del_buf(&R->star_buf); del_buf(&R->word_buf);
    for (int i = 0; i < RN_PLANET_SLOTS; i++) planet_cache_free(&R->pc[i]);
    free(R->gal_static); free(R->gal_frame); free(R->gal_flags); free(R->appear_t); free(R->vis_a);
    free(R->stars); free(R->star_code); free(R->star_lit);
    free(R->staging); free(R->scratch);
    free(R);
}

void render_begin(render_ctx *R, int width, int height)
{
    if (!R) return;
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (R->fbo_hdr && R->w == width && R->h == height) return;
    targets_free(R);
    if (!targets_make(R, width, height)) {
        fprintf(stderr, "[render] could not create %dx%d render targets\n", width, height);
        targets_free(R);
    }
}

/* ====================================================================================== frame setup === */
static void frame_setup(render_ctx *R, const render_view *V, float pick_px)
{
    const camera *c = V->cam;
    int w = R->w, h = R->h;
    float view[16], proj[16];
    camera_view_rot(c, view);
    camera_proj(c, (float)w / (float)h, RN_NEAR, proj);
    frame_block *F = &R->fb;
    mat4_mul(F->viewproj, proj, view);
    memcpy(F->view, view, sizeof view);
    camera_forward(c, R->fwd);
    camera_right(c, R->right);
    camera_up(c, R->up);
    double fov = (c->fov_y > 1e-6 && c->fov_y < RN_PI - 1e-6) ? c->fov_y : RN_PI / 3.0;
    R->tanh_half = tan(fov * 0.5);
    R->focal = 0.5 * (double)h / R->tanh_half;
    memcpy(R->cam, c->pos, sizeof R->cam);
    R->time = (float)V->time;
    R->dpi = plat_dpi_scale();
    if (!(R->dpi > 0.25f && R->dpi < 8.0f)) R->dpi = 1.0f;
    float exposure = (V->exposure > 0.0f && isfinite(V->exposure)) ? V->exposure : 1.0f;
    float pscale = (V->planet_scale > 0.0f && isfinite(V->planet_scale)) ? V->planet_scale : 1.0f;
    for (int i = 0; i < 3; i++) {
        F->fwd[i] = (float)R->fwd[i];
        F->right[i] = (float)R->right[i];
        F->up[i] = (float)R->up[i];
        F->campos[i] = (float)c->pos[i];
    }
    F->fwd[3] = (float)RN_NEAR;
    F->right[3] = (float)R->focal;
    F->up[3] = (float)w / (float)h;
    F->campos[3] = 0.0f;
    F->vp[0] = (float)w; F->vp[1] = (float)h; F->vp[2] = 1.0f / (float)w; F->vp[3] = 1.0f / (float)h;
    F->misc[0] = R->time; F->misc[1] = exposure; F->misc[2] = pscale; F->misc[3] = (float)R->tanh_half;
    F->pick[0] = pick_px; F->pick[1] = pick_px > 0.0f ? 1.0f : 0.0f; F->pick[2] = F->pick[3] = 0.0f;
    glNamedBufferSubData(R->ubo, 0, sizeof *F, F);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, R->ubo);
}

static float view_planet_scale(const render_view *V)
{
    return (V->planet_scale > 0.0f && isfinite(V->planet_scale)) ? V->planet_scale : 1.0f;
}

/* ========================================================================================= galaxies === */
static void gal_ring_free(render_ctx *R)
{
    for (int i = 0; i < RN_RING; i++)
        if (R->gal_fence[i]) { glDeleteSync(R->gal_fence[i]); R->gal_fence[i] = 0; }
    if (R->gal_map && R->gal_frame_buf) glUnmapNamedBuffer(R->gal_frame_buf);
    R->gal_map = NULL;
    del_buf(&R->gal_frame_buf);
}

/* fence the ring region written this frame (after the last draw that reads it) */
static void gal_ring_fence(render_ctx *R)
{
    if (!R->gal_map || !R->gal_n) return;
    if (R->gal_fence[R->gal_slot]) glDeleteSync(R->gal_fence[R->gal_slot]);
    R->gal_fence[R->gal_slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

static void bind_gal_frame(render_ctx *R)
{
    if (R->gal_map)
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 2, R->gal_frame_buf, (GLintptr)(R->gal_slot * R->gal_region),
                          (GLsizeiptr)((size_t)(R->gal_n ? R->gal_n : 1) * 16));
    else
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, R->gal_frame_buf);
}

static bool gal_reserve(render_ctx *R, uint32_t n)
{
    if (n <= R->gal_cap && R->gal_static) return true;
    uint32_t cap = R->gal_cap ? R->gal_cap : 1024;
    while (cap < n) cap *= 2;
    gpu_galaxy *s = (gpu_galaxy *)realloc(R->gal_static, (size_t)cap * sizeof *s);
    if (s) R->gal_static = s;
    float *f = (float *)realloc(R->gal_frame, (size_t)cap * 4 * sizeof *f);
    if (f) R->gal_frame = f;
    uint8_t *fl = (uint8_t *)realloc(R->gal_flags, cap);
    if (fl) R->gal_flags = fl;
    float *ap = (float *)realloc(R->appear_t, (size_t)cap * sizeof *ap);
    if (ap) R->appear_t = ap;
    float *va = (float *)realloc(R->vis_a, (size_t)cap * sizeof *va);
    if (va) R->vis_a = va;
    if (!s || !f || !fl || !ap || !va) return false;
    del_buf(&R->gal_static_buf);
    gal_ring_free(R);
    glCreateBuffers(1, &R->gal_static_buf);
    glNamedBufferData(R->gal_static_buf, (GLsizeiptr)cap * (GLsizeiptr)sizeof(gpu_galaxy), NULL, GL_DYNAMIC_DRAW);
    /* per-frame data: a persistently mapped ring, so streaming 100 KB a frame never makes the driver stage or
       stall; each region is fenced after the draws that read it */
    GLint align = 256;
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &align);
    if (align < 16) align = 16;
    R->gal_region = ((size_t)cap * 16 + (size_t)align - 1) / (size_t)align * (size_t)align;
    glCreateBuffers(1, &R->gal_frame_buf);
    const GLbitfield fl_map = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    glNamedBufferStorage(R->gal_frame_buf, (GLsizeiptr)(R->gal_region * RN_RING), NULL, fl_map);
    R->gal_map = (uint8_t *)glMapNamedBufferRange(R->gal_frame_buf, 0, (GLsizeiptr)(R->gal_region * RN_RING), fl_map);
    if (!R->gal_map) {                                     /* fallback: plain buffer updated with SubData */
        del_buf(&R->gal_frame_buf);
        glCreateBuffers(1, &R->gal_frame_buf);
        glNamedBufferData(R->gal_frame_buf, (GLsizeiptr)R->gal_region, NULL, GL_STREAM_DRAW);
    }
    R->gal_slot = 0;
    R->gal_cap = cap;
    R->static_valid = false;
    return true;
}

/* bit 0 custom (an added field), bit 1 computed, bit 4 visited (opened since the universe was built: a row change resets
   every summary but keeps the labels and dashed rings of the galaxies the user explored, design F20) */
#define RN_GF_VISITED 16u
static uint8_t galaxy_flags(const galaxy *g)
{
    bool computed = g->summaries_done > 0 || g->state == GS_PARTIAL || g->state == GS_COMPLETE;
    return (uint8_t)((g->custom ? 1u : 0u) | (computed ? 2u : 0u) | (g->visited ? RN_GF_VISITED : 0u));
}

static void galaxy_static_fill(gpu_galaxy *e, const galaxy *g, uint32_t index, uint8_t flags)
{
    double U[3], V[3];
    disk_axes(g, U, V);
    uint32_t arms = g->arms < 1 ? 1 : (g->arms > 8 ? 8 : g->arms);
    for (int i = 0; i < 3; i++) {
        e->u_r[i] = (float)U[i];
        e->v_arms[i] = (float)V[i];
        e->col[i] = clampf(fin(g->color[i], 0.5f), 0.0f, 4.0f);
    }
    e->u_r[3] = galaxy_radius(g);
    e->v_arms[3] = (float)arms;
    e->col[3] = 0.0f;
    e->info[0] = g->seed ? g->seed : (index * 2654435761u + 1u);
    e->info[1] = flags;
    e->info[2] = index;
    e->info[3] = 0;
}

/* per frame: camera-relative centres, appear animation, static re-upload when flags change.
 * Returns the number of galaxies (0 without a universe). Counts galaxies_drawn. */
static uint32_t galaxies_update(render_ctx *R, const render_view *V)
{
    const universe *U = V->U;
    uint32_t ng = (U && U->g) ? U->ng : 0;
    if (!ng) { R->gal_n = 0; return 0; }
    if (!gal_reserve(R, ng)) return 0;

    /* a new universe plays the explosion: galaxies fade in from the centre outwards. It is keyed on explode_gen, which
       only universe_create / universe_reconfigure change: a live row change (universe_set_row) keeps it (no replay) */
    bool fresh = U != R->last_U || U->explode_gen != R->explode_gen || ng < R->known_ng;
    if (fresh) { R->known_ng = 0; R->static_valid = false; R->pairs_valid = false; R->vis_valid = false; }
    if (R->known_ng < ng) {
        double rad = (U->radius > 0.0 && isfinite(U->radius)) ? U->radius : 1.0;
        if (R->known_ng == 0) {
            R->explode_t0 = R->time;
            R->explode_n = ng;
            R->layout_ver = U->layout_version;
        }
        for (uint32_t i = R->known_ng; i < ng; i++) {
            const double *p = U->g[i].pos;
            double rr = sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            R->appear_t[i] = (R->known_ng == 0) ? R->time + (float)(RN_APPEAR_SPREAD * clampd(rr / rad, 0.0, 1.0))
                                                : R->time;
            R->gal_flags[i] = 0xFF;
            /* a galaxy seen for the first time starts at its visibility: a hidden one never appears in the wave, and a
               field added while it cannot hold the row never flashes (design F28) */
            R->vis_a[i] = U->g[i].hidden ? 0.0f : 1.0f;
        }
        R->known_ng = ng;
        R->static_valid = false;
        R->pairs_valid = false;
    }
    /* visibility: every galaxy moves toward 1 (holds the row) or 0 (hidden) over RN_VIS_FADE; the settled version (all
       fades ended) keys the filaments */
    {
        float dt = R->vis_valid ? R->time - R->vis_t_prev : 0.0f;
        if (!(dt >= 0.0f) || dt > 0.25f) dt = 0.25f;
        if (!R->vis_valid) {
            R->vis_valid = true;
            R->vis_seen = R->vis_settled = U->vis_version;
            R->vis_change_t = R->time;
        } else if (U->vis_version != R->vis_seen) {
            R->vis_seen = U->vis_version;
            R->vis_change_t = R->time;
        }
        R->vis_t_prev = R->time;
        if (R->vis_settled != R->vis_seen && R->time - R->vis_change_t >= (float)RN_VIS_FADE) R->vis_settled = R->vis_seen;
        {
            const float step = dt / (float)RN_VIS_FADE;
            for (uint32_t i = 0; i < ng; i++) {
                const float target = U->g[i].hidden ? 0.0f : 1.0f;
                float v = R->vis_a[i];
                if (v == target) continue;
                v = v < target ? fminf(target, v + step) : fmaxf(target, v - step);
                R->vis_a[i] = v;
            }
        }
    }
    if (R->layout_ver != U->layout_version) {
        /* the galaxies moved (a layout switch): an explosion still under way goes on from their new places - the wave
           keeps its start time and reaches each galaxy not yet shown at its new distance from the centre (at the
           earliest now). A galaxy that has started to fade in keeps its time: it stays visible (layout review: all
           galaxies were re-timed, and 1,506 that were at least half visible vanished and faded in again) */
        R->layout_ver = U->layout_version;
        if (R->time < R->explode_t0 + (float)(RN_APPEAR_SPREAD + RN_APPEAR_FADE)) {
            double rad = (U->radius > 0.0 && isfinite(U->radius)) ? U->radius : 1.0;
            for (uint32_t i = 0; i < R->explode_n && i < ng; i++) {
                const double *p = U->g[i].pos;
                double rr;
                float t;
                if (!(R->appear_t[i] > R->time)) continue;
                rr = sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
                t = R->explode_t0 + (float)(RN_APPEAR_SPREAD * clampd(rr / rad, 0.0, 1.0));
                R->appear_t[i] = t > R->time ? t : R->time;
            }
        }
    }
    R->last_U = U;
    R->explode_gen = U->explode_gen;

    bool dirty = !R->static_valid || R->static_version != U->version || R->gal_n != ng;
    uint32_t drawn = 0, lo = UINT32_MAX, hi = 0;
    for (uint32_t i = 0; i < ng; i++) {
        const galaxy *g = &U->g[i];
        float *f = &R->gal_frame[(size_t)i * 4];
        double d[3] = { g->pos[0] - R->cam[0], g->pos[1] - R->cam[1], g->pos[2] - R->cam[2] };
        f[0] = (float)d[0];
        f[1] = (float)d[1];
        f[2] = (float)d[2];
        float a = (R->time - R->appear_t[i]) / (float)RN_APPEAR_FADE;
        f[3] = a <= 0.0f ? 0.0f : (a >= 1.0f ? 1.0f : a * a * (3.0f - 2.0f * a));
        f[3] *= R->vis_a[i];                               /* hidden galaxies: 0 kills them in the draw and pick passes */
        uint8_t fl = galaxy_flags(g);
        if (fl != R->gal_flags[i]) {
            R->gal_flags[i] = fl;
            if (i < lo) lo = i;
            hi = i;
        }
        if (f[3] > 0.0f) {
            double z = d[0] * R->fwd[0] + d[1] * R->fwd[1] + d[2] * R->fwd[2];
            double rr = galaxy_radius(g) * 1.3;
            if (z > -rr) drawn++;
        }
    }
    if (dirty) {
        for (uint32_t i = 0; i < ng; i++) galaxy_static_fill(&R->gal_static[i], &U->g[i], i, R->gal_flags[i]);
        glNamedBufferSubData(R->gal_static_buf, 0, (GLsizeiptr)ng * (GLsizeiptr)sizeof(gpu_galaxy), R->gal_static);
        R->static_valid = true;
        R->static_version = U->version;
    } else if (lo <= hi) {
        /* only the entries whose flags changed (a row change resets every summary: at max_q 2^24 a full upload is 69 MB) */
        for (uint32_t i = lo; i <= hi; i++) galaxy_static_fill(&R->gal_static[i], &U->g[i], i, R->gal_flags[i]);
        glNamedBufferSubData(R->gal_static_buf, (GLintptr)((size_t)lo * sizeof(gpu_galaxy)),
                             (GLsizeiptr)((size_t)(hi - lo + 1u) * sizeof(gpu_galaxy)), &R->gal_static[lo]);
    }
    R->gal_n = ng;
    if (R->gal_map) {
        R->gal_slot = (R->gal_slot + 1) % RN_RING;
        GLsync f = R->gal_fence[R->gal_slot];
        if (f) {                                           /* normally already signalled (2 frames old) */
            glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
            glDeleteSync(f);
            R->gal_fence[R->gal_slot] = 0;
        }
        memcpy(R->gal_map + R->gal_slot * R->gal_region, R->gal_frame, (size_t)ng * 16);
    } else {
        glNamedBufferSubData(R->gal_frame_buf, 0, (GLsizeiptr)ng * 16, R->gal_frame);
    }
    R->stats.galaxies_drawn = drawn;
    return ng;
}

/* a filament with a hidden end (a galaxy that cannot hold the row) is not built; the pairs follow the SETTLED
   visibility (vis_settled), so they go and come when the 0.25 s fade ends - during the fade the line's colour at the
   fading end already follows the galaxy's alpha (the line shader multiplies by it) */
static bool pair_shown(const universe *U, uint32_t a, uint32_t b) { return !U->g[a].hidden && !U->g[b].hidden; }

static void filaments_update(render_ctx *R, const universe *U, uint32_t ng)
{
    if (R->pairs_valid && R->pairs_version == U->version && R->pairs_ng == ng && R->pairs_vis == R->vis_settled) return;
    uint32_t n = 0;
    for (uint32_t i = 0; i < ng; i++) {
        uint32_t k = U->g[i].n_sub_of < 8 ? U->g[i].n_sub_of : 8;
        for (uint32_t j = 0; j < k; j++)
            if (U->g[i].sub_of[j] < ng && U->g[i].sub_of[j] != i && pair_shown(U, U->g[i].sub_of[j], i)) n++;
    }
    size_t need = (size_t)n * 2;
    size_t cap = R->scratch_cap;
    uint32_t *s = (uint32_t *)grow(R->scratch, &cap, need ? need : 1, sizeof(uint32_t));
    if (!s) return;
    R->scratch = s;
    R->scratch_cap = cap;
    uint32_t m = 0;
    for (uint32_t i = 0; i < ng; i++) {
        uint32_t k = U->g[i].n_sub_of < 8 ? U->g[i].n_sub_of : 8;
        for (uint32_t j = 0; j < k; j++) {
            uint32_t a = U->g[i].sub_of[j];
            if (a < ng && a != i && pair_shown(U, a, i)) { s[m * 2] = a; s[m * 2 + 1] = i; m++; }
        }
    }
    if (n > R->pair_cap || !R->pair_buf) {
        del_buf(&R->pair_buf);
        R->pair_cap = n > 256 ? n : 256;
        glCreateBuffers(1, &R->pair_buf);
        glNamedBufferData(R->pair_buf, (GLsizeiptr)R->pair_cap * 8, NULL, GL_STATIC_DRAW);
    }
    if (n) glNamedBufferSubData(R->pair_buf, 0, (GLsizeiptr)n * 8, s);
    R->n_pairs = n;
    R->pairs_valid = true;
    R->pairs_version = U->version;
    R->pairs_ng = ng;
    R->pairs_vis = R->vis_settled;
}

static void draw_galaxies(render_ctx *R, uint32_t ng, int focus, float focus_gain, float other_gain, int skip,
                          bool pick)
{
    const prog_t *p = pick ? &R->pick[RS_GALAXY] : &R->prog[RS_GALAXY];
    glUseProgram(p->id);
    glProgramUniform1i(p->id, p->loc[UGA_FOCUS], focus);
    glProgramUniform1f(p->id, p->loc[UGA_FOCUS_GAIN], focus_gain);
    glProgramUniform1f(p->id, p->loc[UGA_GAIN], other_gain);
    glProgramUniform1i(p->id, p->loc[UGA_SKIP], skip);
    bind_ssbo(1, R->gal_static_buf);
    bind_gal_frame(R);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 12, (GLsizei)ng);
}

/* title screen: one faint galaxy far away */
static void draw_deco_galaxy(render_ctx *R)
{
    static const double pos[3] = { -9000.0, 4200.0, -40000.0 };
    float f[4];
    for (int i = 0; i < 3; i++) f[i] = (float)(pos[i] - R->cam[i]);
    f[3] = 0.55f;
    glNamedBufferSubData(R->deco_frame_buf, 0, sizeof f, f);
    const prog_t *p = &R->prog[RS_GALAXY];
    glUseProgram(p->id);
    glProgramUniform1i(p->id, p->loc[UGA_FOCUS], -1);
    glProgramUniform1f(p->id, p->loc[UGA_FOCUS_GAIN], 1.0f);
    glProgramUniform1f(p->id, p->loc[UGA_GAIN], 1.0f);
    glProgramUniform1i(p->id, p->loc[UGA_SKIP], -1);
    bind_ssbo(1, R->deco_static_buf);
    bind_ssbo(2, R->deco_frame_buf);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 12, 1);
}

static void draw_filaments(render_ctx *R, const universe *U, uint32_t ng)
{
    filaments_update(R, U, ng);
    if (!R->n_pairs) return;
    const prog_t *p = &R->prog[RS_LINE];
    glUseProgram(p->id);
    glProgramUniform1i(p->id, p->loc[ULN_MODE], 2);
    glProgramUniform1f(p->id, p->loc[ULN_WIDTH], 1.0f);
    double rad = (U->radius > 0.0 && isfinite(U->radius)) ? U->radius : 1e5;
    /* rgb = intensity, a = distance falloff (fainter far away) */
    glProgramUniform4f(p->id, p->loc[ULN_COLOR], 0.16f, 0.16f, 0.18f, (float)(1.0 / (1.5 * rad)));
    bind_ssbo(1, R->gal_static_buf);
    bind_gal_frame(R);
    bind_ssbo(6, R->pair_buf);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(R->n_pairs * 6));
}

/* ========================================================================================= particles === */
static void draw_particles(render_ctx *R, const galaxy *g, float gain)
{
    double U[3], V[3];
    disk_axes(g, U, V);
    const prog_t *p = &R->prog[RS_PARTICLES];
    glUseProgram(p->id);
    glProgramUniform3f(p->id, p->loc[UPT_GAL_REL], (float)(g->pos[0] - R->cam[0]), (float)(g->pos[1] - R->cam[1]),
                       (float)(g->pos[2] - R->cam[2]));
    glProgramUniform3f(p->id, p->loc[UPT_U], (float)U[0], (float)U[1], (float)U[2]);
    glProgramUniform3f(p->id, p->loc[UPT_V], (float)V[0], (float)V[1], (float)V[2]);
    glProgramUniform1f(p->id, p->loc[UPT_R], galaxy_radius(g));
    uint32_t arms = g->arms < 1 ? 1 : (g->arms > 8 ? 8 : g->arms);
    glProgramUniform1f(p->id, p->loc[UPT_ARMS], (float)arms);
    glProgramUniform1ui(p->id, p->loc[UPT_SEED], g->seed ? g->seed : (g->index * 2654435761u + 1u));
    glProgramUniform3f(p->id, p->loc[UPT_COL], clampf(fin(g->color[0], 0.5f), 0.0f, 4.0f),
                       clampf(fin(g->color[1], 0.5f), 0.0f, 4.0f), clampf(fin(g->color[2], 0.5f), 0.0f, 4.0f));
    glProgramUniform1f(p->id, p->loc[UPT_GAIN], gain);
    glDrawArrays(GL_POINTS, 0, RN_PARTICLES);
}

/* ============================================================================================= stars === */
static bool stars_reserve(render_ctx *R, uint32_t n)
{
    if (n <= R->star_cap && R->stars) return true;
    uint32_t cap = R->star_cap ? R->star_cap : 256;
    while (cap < n) cap *= 2;
    gpu_star *s = (gpu_star *)realloc(R->stars, (size_t)cap * sizeof *s);
    if (s) R->stars = s;
    uint8_t *c = (uint8_t *)realloc(R->star_code, cap);
    if (c) R->star_code = c;
    float *l = (float *)realloc(R->star_lit, (size_t)cap * sizeof *l);
    if (l) R->star_lit = l;
    if (!s || !c || !l) return false;
    del_buf(&R->star_buf);
    glCreateBuffers(1, &R->star_buf);
    glNamedBufferData(R->star_buf, (GLsizeiptr)cap * (GLsizeiptr)sizeof(gpu_star), NULL, GL_DYNAMIC_DRAW);
    R->star_cap = cap;
    R->star_valid = false;
    return true;
}

/* state code of a solar for change detection: outcome | computing bit */
static uint8_t solar_code(const solar *s)
{
    return (uint8_t)(solar_outcome(s) | (s->state == SS_COMPUTING ? 8 : 0));
}

static float star_world_radius(const galaxy *g, const solar *s)
{
    float r = s->star_radius;
    return (r > 0.0f && isfinite(r)) ? r : galaxy_radius(g) * 0.002f;
}

static uint32_t stars_update(render_ctx *R, const universe *U, uint32_t gi)
{
    const galaxy *g = &U->g[gi];
    uint32_t n = g->solars ? g->n_solar : 0;
    if (!n) { R->star_n = 0; return 0; }
    if (!stars_reserve(R, n)) return 0;
    bool newgal = !R->star_valid || R->star_U != U || R->star_gi != gi || R->star_solars != g->solars ||
                  R->star_n != n;
    bool rebuild = newgal || R->star_listver != g->list_version;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t code = solar_code(&g->solars[i]);
        if (newgal) {
            R->star_code[i] = code;
            R->star_lit[i] = -1e9f;
        } else if (code != R->star_code[i]) {
            if ((R->star_code[i] & 7) == 0 && (code & 7) != 0) R->star_lit[i] = R->time;   /* just computed */
            R->star_code[i] = code;
            rebuild = true;
        }
    }
    if (rebuild) {
        float maxr = 0.0f;
        uint32_t best_len = 0, quick = UINT32_MAX;
        memset(R->star_cnt, 0, sizeof R->star_cnt);
        R->star_best_ring = R->star_quick_block = UINT32_MAX;
        for (uint32_t i = 0; i < n; i++) {
            const solar *s = &g->solars[i];
            float r = star_world_radius(g, s);
            int oc = solar_outcome(s);
            if (r > maxr) maxr = r;
            R->star_cnt[oc >= 0 && oc < 5 ? oc : 4]++;
            if (s->summary_valid) {          /* the extremes the galaxy insights name (universe_report.c) */
                if (s->summary.status == (uint32_t)CH_LOOP && s->summary.loop_len > best_len) {
                    best_len = s->summary.loop_len;
                    R->star_best_ring = i;
                } else if ((s->summary.status == (uint32_t)CH_BLOCKED || s->summary.status == (uint32_t)CH_BLOCKED_ZERO) &&
                           s->summary.rounds < quick) {
                    quick = s->summary.rounds;
                    R->star_quick_block = i;
                }
            }
        }
        bool all = newgal || maxr != R->star_max_r;           /* sizes are relative to the largest star */
        R->star_max_r = maxr;
        uint32_t lo = n, hi = 0;                               /* upload only the entries that changed */
        for (uint32_t i = 0; i < n; i++) {
            const solar *s = &g->solars[i];
            gpu_star old = R->stars[i];
            gpu_star *e = &R->stars[i];
            int oc = R->star_code[i] & 7;
            float col[3];
            outcome_color(oc, col);
            for (int k = 0; k < 3; k++) {
                e->pos_size[k] = fin(s->local_pos[k], 0.0f);
                e->col[k] = col[k];
            }
            float r = star_world_radius(g, s);
            e->pos_size[3] = r;
            e->col[3] = 0.0f;
            e->extra[0] = maxr > 0.0f ? clampf(r / maxr, 0.0f, 1.0f) : 0.5f;
            e->extra[1] = R->star_lit[i];
            e->extra[2] = (R->star_code[i] & 8) ? 2.0f : (oc != 0 ? 1.0f : 0.0f);
            e->extra[3] = 0.0f;
            e->info[0] = i; e->info[1] = (uint32_t)oc; e->info[2] = 0; e->info[3] = 0;
            if (all || memcmp(&old, e, sizeof old) != 0) {
                if (i < lo) lo = i;
                if (i + 1 > hi) hi = i + 1;
            }
        }
        if (all) { lo = 0; hi = n; }
        if (hi > lo)
            glNamedBufferSubData(R->star_buf, (GLintptr)lo * (GLintptr)sizeof(gpu_star),
                                 (GLsizeiptr)(hi - lo) * (GLsizeiptr)sizeof(gpu_star), R->stars + lo);
    }
    R->star_valid = true;
    R->star_U = U;
    R->star_gi = gi;
    R->star_solars = g->solars;
    R->star_n = n;
    R->star_listver = g->list_version;
    return n;
}

/* 0 for a galaxy of a few dozen solar systems .. 1 from about 1,000 on (halo size and gain of the star sprites) */
static float star_density(uint32_t n)
{
    if (n <= 64u) return 0.0f;
    return clampf((float)(log2((double)n / 64.0) / log2(1000.0 / 64.0)), 0.0f, 1.0f);
}

/* fade: stars nearer to the camera than this (world units) fade out, 0 = none */
static void draw_stars(render_ctx *R, const galaxy *g, uint32_t n, int skip, float gain, float fade, bool pick)
{
    if (!n) return;
    const prog_t *p = pick ? &R->pick[RS_STARS] : &R->prog[RS_STARS];
    float ol[3], orl[3];
    rtc_origin(R, g->pos, ol, orl);
    glUseProgram(p->id);
    glProgramUniform3f(p->id, p->loc[UST_ORIGIN_LOCAL], ol[0], ol[1], ol[2]);
    glProgramUniform3f(p->id, p->loc[UST_ORIGIN_REL], orl[0], orl[1], orl[2]);
    glProgramUniform1i(p->id, p->loc[UST_SKIP], skip);
    glProgramUniform1f(p->id, p->loc[UST_GAIN], gain);
    glProgramUniform1f(p->id, p->loc[UST_DENS], star_density(n));
    glProgramUniform1f(p->id, p->loc[UST_FADE], fade);
    bind_ssbo(5, R->star_buf);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)n);
}

/* =========================================================================================== planets === */
static bool scratch_reserve(render_ctx *R, size_t n)
{
    size_t cap = R->scratch_cap;
    uint32_t *s = (uint32_t *)grow(R->scratch, &cap, n ? n : 1, sizeof(uint32_t));
    if (!s) return false;
    R->scratch = s;
    R->scratch_cap = cap;
    return true;
}

/* uniform grid over the planet positions: about 6 planets per cell, at most 64 cells per axis. Built in steps of at most
 * RN_GRID_PER_FRAME planets per pass (crit-perf-08: one counting sort over 20M planets took ~0.4 s in one frame):
 * grid_begin sizes it, then the count pass (planets per cell, largest radius per cell), the prefix sums and the
 * placement pass (cell_start doubles as the insertion cursor and is shifted back at the end). */
static uint32_t grid_cell(const planet_cache *e, const planet_vis *p)
{
    int ci[3];
    for (int k = 0; k < 3; k++) {
        int v = (int)((fin(p->pos[k], 0.0f) - e->gmin[k]) / e->gcell);
        ci[k] = v < 0 ? 0 : (v >= e->gdim[k] ? e->gdim[k] - 1 : v);
    }
    return (uint32_t)((ci[2] * e->gdim[1] + ci[1]) * e->gdim[0] + ci[0]);
}

static bool grid_begin(planet_cache *e, uint32_t n, const float bmin[3], const float bmax[3])
{
    float ext[3], maxext = 0.0f;
    for (int i = 0; i < 3; i++) {
        ext[i] = bmax[i] - bmin[i];
        if (!(ext[i] > 1e-9f)) ext[i] = 1e-9f;
        if (ext[i] > maxext) maxext = ext[i];
    }
    double vol = (double)ext[0] * ext[1] * ext[2];
    double cell = cbrt(vol / (n / 6.0 + 1.0));
    if (cell < maxext / 64.0) cell = maxext / 64.0;
    if (!(cell > 0.0)) cell = 1.0;
    size_t ncells = 1;
    for (int i = 0; i < 3; i++) {
        int d = (int)ceil(ext[i] / cell);
        e->gdim[i] = d < 1 ? 1 : (d > 64 ? 64 : d);
        ncells *= (size_t)e->gdim[i];
        e->gmin[i] = bmin[i];
    }
    e->gcell = (float)cell;
    size_t cap = e->cells_cap;
    uint32_t *cs = (uint32_t *)grow(e->cell_start, &cap, ncells + 1, sizeof(uint32_t));
    if (!cs) return false;
    e->cell_start = cs;
    size_t cap2 = e->cells_cap;
    float *cm = (float *)grow(e->cell_maxr, &cap2, ncells + 1, sizeof(float));
    if (!cm) return false;
    e->cell_maxr = cm;
    e->cells_cap = cap < cap2 ? cap : cap2;
    size_t icap = e->items_cap;
    uint32_t *it = (uint32_t *)grow(e->items, &icap, n, sizeof(uint32_t));
    if (!it) return false;
    e->items = it;
    e->items_cap = icap;
    memset(cs, 0, (ncells + 1) * sizeof(uint32_t));
    for (size_t c = 0; c < ncells; c++) cm[c] = 0.0f;
    e->gphase = 1;
    e->gnext = 0;
    return true;
}

/* one frame's share of the grid; true when it is complete */
static bool grid_step(planet_cache *e, const planet_vis *pv, uint32_t n)
{
    const size_t ncells = (size_t)e->gdim[0] * (size_t)e->gdim[1] * (size_t)e->gdim[2];
    uint32_t *cs = e->cell_start;
    uint32_t todo = n - e->gnext;
    if (todo > RN_GRID_PER_FRAME) todo = RN_GRID_PER_FRAME;
    if (e->gphase == 1) {                                          /* count */
        for (uint32_t i = e->gnext; i < e->gnext + todo; i++) {
            const uint32_t c = grid_cell(e, &pv[i]);
            const float r = fin(pv[i].radius, 0.0f);
            cs[c + 1]++;
            if (r > e->cell_maxr[c]) e->cell_maxr[c] = r;
        }
        e->gnext += todo;
        if (e->gnext < n) return false;
        for (size_t c = 0; c < ncells; c++) cs[c + 1] += cs[c];   /* prefix sums: cs[c] = first slot of cell c */
        e->gphase = 2;
        e->gnext = 0;
        return false;
    }
    if (e->gphase == 2) {                                          /* place; cs[c] is the insertion cursor */
        for (uint32_t i = e->gnext; i < e->gnext + todo; i++) e->items[cs[grid_cell(e, &pv[i])]++] = i;
        e->gnext += todo;
        if (e->gnext < n) return false;
        for (size_t c = ncells; c > 0; c--) cs[c] = cs[c - 1];      /* back to the first slot of each cell */
        cs[0] = 0;
        e->gphase = 3;
    }
    return e->gphase == 3;
}

/* start the upload of a solar system's planets into cache e (buffer sized, accumulators reset) */
static bool planets_upload_begin(render_ctx *R, planet_cache *e, uint32_t n)
{
    size_t bytes = (size_t)n * sizeof(gpu_planet);
    (void)R;
    if (!e->buf || e->buf_bytes != bytes) {
        del_buf(&e->buf);
        glCreateBuffers(1, &e->buf);
        glNamedBufferData(e->buf, (GLsizeiptr)bytes, NULL, GL_STATIC_DRAW);
        e->buf_bytes = bytes;
    }
    e->ndraw = 0;
    e->grid_ready = false;
    e->max_r = 0.0f;
    e->min_dist = FLT_MAX;
    e->dead = e->start = UINT32_MAX;
    e->n_hl = 0;
    e->up_nhl = 0;
    e->up_frame = UINT64_MAX;
    e->gphase = 0;
    e->gnext = 0;
    for (int c = 0; c < 3; c++) { e->ub_min[c] = FLT_MAX; e->ub_max[c] = -FLT_MAX; e->gdim[c] = 0; }
    return e->buf != 0;
}

/* one frame's share of the upload (at most RN_UPLOAD_PER_FRAME planets); after the last planet the highlight list and
   the grid. False on failure (out of memory). */
static bool planets_upload_step(render_ctx *R, planet_cache *e, const solar *s)
{
    const uint32_t n = e->count;
    gpu_planet *st = (gpu_planet *)R->staging;
    uint32_t per = RN_STAGING_BYTES / (uint32_t)sizeof(gpu_planet);
    uint32_t todo = n - e->ndraw;
    if (todo > RN_UPLOAD_PER_FRAME) todo = RN_UPLOAD_PER_FRAME;
    const size_t region = (size_t)RN_UPLOAD_PER_FRAME * sizeof(gpu_planet);
    if (R->up_map && todo) {                                       /* the ring: one region, one GPU copy */
        R->up_slot = (R->up_slot + 1) % RN_UP_RING;
        GLsync f = R->up_fence[R->up_slot];
        if (f) {                                                   /* normally signalled long ago */
            glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
            glDeleteSync(f);
            R->up_fence[R->up_slot] = 0;
        }
        st = (gpu_planet *)(R->up_map + (size_t)R->up_slot * region);
        per = RN_UPLOAD_PER_FRAME;
    }
    for (uint32_t base = e->ndraw; base < e->ndraw + todo; base += per) {
        uint32_t cnt = e->ndraw + todo - base < per ? e->ndraw + todo - base : per;
        for (uint32_t k = 0; k < cnt; k++) {
            uint32_t i = base + k;
            const planet_vis *p = &s->pv[i];
            gpu_planet *g = &st[k];
            float d2 = 0.0f;
            for (int c = 0; c < 3; c++) {
                float v = fin(p->pos[c], 0.0f);
                g->pos_r[c] = v;
                d2 += v * v;
                if (v < e->ub_min[c]) e->ub_min[c] = v;
                if (v > e->ub_max[c]) e->ub_max[c] = v;
                g->col_atmo[c] = clampf(fin(p->color[c], 0.5f), 0.0f, 4.0f);
            }
            float r = fin(p->radius, 0.0f);
            r = r < 0.0f ? 0.0f : r;
            g->pos_r[3] = r;
            g->col_atmo[3] = clampf(fin(p->atmo, 0.0f), 0.0f, 1.0f);
            for (int c = 0; c < 4; c++) g->band[c] = clampf(fin(p->band[c], 0.5f), 0.0f, 1.0f);
            g->info[0] = p->seed;
            g->info[1] = p->flags;
            g->info[2] = i;
            g->info[3] = 0;
            if (r > e->max_r) e->max_r = r;
            float dist = sqrtf(d2);
            if (dist < e->min_dist) e->min_dist = dist;
            if ((p->flags & PL_DEAD) && e->dead == UINT32_MAX) e->dead = i;
            if ((p->flags & PL_START) && e->start == UINT32_MAX) e->start = i;
            if (p->flags & (PL_DEAD | VIS_WORD_HIT)) e->up_nhl++;
        }
        if (R->up_map)
            glCopyNamedBufferSubData(R->up_buf, e->buf, (GLintptr)((size_t)R->up_slot * region),
                                     (GLintptr)base * (GLintptr)sizeof(gpu_planet),
                                     (GLsizeiptr)cnt * (GLsizeiptr)sizeof(gpu_planet));
        else
            glNamedBufferSubData(e->buf, (GLintptr)base * (GLintptr)sizeof(gpu_planet),
                                 (GLsizeiptr)cnt * (GLsizeiptr)sizeof(gpu_planet), st);
    }
    if (R->up_map && todo) R->up_fence[R->up_slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    e->ndraw += todo;
    if (e->ndraw < n) return true;
    if (e->gphase != 0) {                                          /* the grid, a share per frame */
        if (grid_step(e, s->pv, n)) e->grid_ready = true;
        return true;
    }

    /* every planet is on the GPU: the highlight list (dead planets red, word-hit planets gold), then the label grid */
    uint32_t nhl = e->up_nhl;
    if (nhl > 65536) nhl = 65536;
    if (nhl > e->hl_cap || !e->hl_buf) {
        del_buf(&e->hl_buf);
        e->hl_cap = nhl > 64 ? nhl : 64;
        glCreateBuffers(1, &e->hl_buf);
        glNamedBufferData(e->hl_buf, (GLsizeiptr)e->hl_cap * 4, NULL, GL_STATIC_DRAW);
    }
    if (nhl && scratch_reserve(R, nhl)) {
        uint32_t m = 0;
        for (uint32_t i = 0; i < n && m < nhl; i++) {
            uint32_t f = s->pv[i].flags;
            if (f & PL_DEAD) R->scratch[m++] = i;
            else if (f & VIS_WORD_HIT) R->scratch[m++] = i | (1u << 30);
        }
        glNamedBufferSubData(e->hl_buf, 0, (GLsizeiptr)m * 4, R->scratch);
        nhl = m;
    }
    e->n_hl = nhl;
    if (!grid_begin(e, n, e->ub_min, e->ub_max)) return false;
    return true;
}

static planet_cache *planets_get(render_ctx *R, const universe *U, uint32_t gi, uint32_t si)
{
    const solar *s = &U->g[gi].solars[si];
    uint32_t n = s->chain.count;
    if (s->state != SS_READY || !s->pv || n == 0) return NULL;
    planet_cache *e = NULL, *lru = NULL, *freeslot = NULL;
    for (int k = 0; k < RN_PLANET_SLOTS; k++) {
        planet_cache *c = &R->pc[k];
        if (c->used && c->gi == gi && c->si == si) { e = c; break; }
        if (!c->used) { if (!freeslot) freeslot = c; }
        else if (!lru || c->last_use < lru->last_use) lru = c;
    }
    if (!(e && e->pv == s->pv && e->count == n && e->vis_version == s->vis_version)) {
        if (!e) e = freeslot ? freeslot : lru;
        if (!e) return NULL;
        if (e == R->word_pc) R->word_pc = NULL;
        if (!planets_upload_begin(R, e, n)) {
            planet_cache_free(e);
            return NULL;
        }
        e->used = true;
        e->gi = gi;
        e->si = si;
        e->pv = s->pv;
        e->count = n;
        e->vis_version = s->vis_version;
    }
    if (!e->grid_ready && e->up_frame != R->frame_no) {          /* the next share of a progressive upload */
        e->up_frame = R->frame_no;
        if (!planets_upload_step(R, e, s)) {
            planet_cache_free(e);
            return NULL;
        }
    }
    e->last_use = R->frame_no;
    return e->ndraw ? e : NULL;
}

/* word path indices (validated) -> R->word_buf; re-uploaded only when they change */
static uint32_t word_update(render_ctx *R, const render_view *V, const planet_cache *e)
{
    if (!e || !V->word_planets || V->n_word_planets == 0) { R->n_word = 0; return 0; }
    uint32_t n = V->n_word_planets > 65536 ? 65536 : V->n_word_planets;
    uint64_t h = 1469598103934665603ull ^ (uint64_t)n ^ ((uint64_t)e->ndraw << 32);
    for (uint32_t i = 0; i < n; i++) h = (h ^ V->word_planets[i]) * 1099511628211ull;
    if (h == R->word_hash && R->word_pc == e) return R->n_word;
    if (!scratch_reserve(R, n)) return 0;
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; i++)
        if (V->word_planets[i] < e->ndraw) R->scratch[m++] = V->word_planets[i];
    if (m > R->word_cap || !R->word_buf) {
        del_buf(&R->word_buf);
        R->word_cap = m > 256 ? m : 256;
        glCreateBuffers(1, &R->word_buf);
        glNamedBufferData(R->word_buf, (GLsizeiptr)R->word_cap * 4, NULL, GL_DYNAMIC_DRAW);
    }
    if (m) glNamedBufferSubData(R->word_buf, 0, (GLsizeiptr)m * 4, R->scratch);
    R->n_word = m;
    R->word_hash = h;
    R->word_pc = e;
    return m;
}

/* central star radius: a fraction of the orbit, never reaching the innermost planet */
static float sun_radius(const solar *s, const planet_cache *e)
{
    float ext = (s->orbit_extent > 0.0f && isfinite(s->orbit_extent)) ? s->orbit_extent : 0.0f;
    if (e && !(ext > 0.0f)) {
        for (int i = 0; i < 3; i++) {
            float a = fabsf(e->gmin[i]), b = fabsf(e->gmin[i] + e->gcell * (float)e->gdim[i]);
            ext = fmaxf(ext, fmaxf(a, b));
        }
    }
    if (!(ext > 0.0f)) ext = 1.0f;
    float r = 0.045f * ext;
    if (e && e->min_dist < FLT_MAX && e->min_dist > 0.0f) r = fminf(r, 0.3f * e->min_dist);
    return r > 1e-6f ? r : 1e-6f;
}

static void sun_color(const solar *s, float out[3])
{
    float m = fmaxf(s->star_color[0], fmaxf(s->star_color[1], s->star_color[2]));
    if (m > 1e-3f && isfinite(m)) {
        for (int i = 0; i < 3; i++) out[i] = clampf(s->star_color[i], 0.0f, 4.0f);
    } else {
        outcome_color(solar_outcome(s), out);
    }
}

static void draw_sun(render_ctx *R, const double spos[3], float r, const float col[3], int mode, float gain,
                     uint32_t id, bool pick)
{
    const prog_t *p = pick ? &R->pick[RS_SUN] : &R->prog[RS_SUN];
    glUseProgram(p->id);
    glProgramUniform3f(p->id, p->loc[USU_C], (float)(spos[0] - R->cam[0]), (float)(spos[1] - R->cam[1]),
                       (float)(spos[2] - R->cam[2]));
    glProgramUniform1f(p->id, p->loc[USU_R], r);
    glProgramUniform3f(p->id, p->loc[USU_COL], col[0], col[1], col[2]);
    glProgramUniform1i(p->id, p->loc[USU_MODE], mode);
    glProgramUniform1ui(p->id, p->loc[USU_ID], id);
    glProgramUniform1f(p->id, p->loc[USU_GAIN], gain);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void planet_uniforms(render_ctx *R, const prog_t *p, const double spos[3], float scale, const float light[3])
{
    float ol[3], orl[3];
    rtc_origin(R, spos, ol, orl);
    glUseProgram(p->id);
    glProgramUniform3f(p->id, p->loc[UPL_ORIGIN_LOCAL], ol[0], ol[1], ol[2]);
    glProgramUniform3f(p->id, p->loc[UPL_ORIGIN_REL], orl[0], orl[1], orl[2]);
    glProgramUniform3f(p->id, p->loc[UPL_STAR_REL], (float)(spos[0] - R->cam[0]), (float)(spos[1] - R->cam[1]),
                       (float)(spos[2] - R->cam[2]));
    glProgramUniform1f(p->id, p->loc[UPL_SCALE], scale);
    glProgramUniform1f(p->id, p->loc[UPL_POINT_FLOOR], 0.34f);
    glProgramUniform3f(p->id, p->loc[UPL_LIGHT], light[0], light[1], light[2]);
}

static void draw_planets(render_ctx *R, const planet_cache *e, const double spos[3], float scale,
                         const float light[3], bool pick)
{
    const prog_t *p = pick ? &R->pick[RS_PLANET] : &R->prog[RS_PLANET];
    planet_uniforms(R, p, spos, scale, light);
    bind_ssbo(3, e->buf);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)e->ndraw);     /* the uploaded prefix while loading */
}

static void line_origin(render_ctx *R, const prog_t *p, const double spos[3])
{
    float ol[3], orl[3];
    rtc_origin(R, spos, ol, orl);
    glProgramUniform3f(p->id, p->loc[ULN_ORIGIN_LOCAL], ol[0], ol[1], ol[2]);
    glProgramUniform3f(p->id, p->loc[ULN_ORIGIN_REL], orl[0], orl[1], orl[2]);
}

static void draw_orbit(render_ctx *R, const planet_cache *e, const solar *s, const double spos[3])
{
    if (e->ndraw < 2) return;
    bool loop = s->chain.status == CH_LOOP;
    /* while the planets are still uploading, the curve runs along the uploaded prefix (the ring closes at the end) */
    uint32_t nseg = (loop && e->ndraw == e->count) ? e->count : e->ndraw - 1;
    const prog_t *p = &R->prog[RS_LINE];
    glUseProgram(p->id);
    line_origin(R, p, spos);
    glProgramUniform1i(p->id, p->loc[ULN_MODE], 0);
    glProgramUniform1i(p->id, p->loc[ULN_COUNT], (GLint)e->count);
    glProgramUniform1f(p->id, p->loc[ULN_WIDTH], 1.0f);
    float c0[3], c1[3];
    outcome_color(1, c0);
    if (loop) memcpy(c1, c0, sizeof c1);
    else if (s->chain.status == CH_CAPPED) outcome_color(3, c1);
    else outcome_color(2, c1);
    /* a ring: a continuous, brighter guide loop; an open chain: start colour -> end colour with flow pulses running
       from the start toward the dead (or last) planet */
    const float k0 = loop ? 0.42f : 0.24f, k1 = loop ? 0.42f : 0.42f;
    glProgramUniform4f(p->id, p->loc[ULN_COLOR], c0[0] * k0, c0[1] * k0, c0[2] * k0, loop ? 0.25f : 0.6f);
    glProgramUniform4f(p->id, p->loc[ULN_COLOR2], c1[0] * k1, c1[1] * k1, c1[2] * k1, 0.0f);
    bind_ssbo(3, e->buf);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(nseg * 6));
}

static void draw_glows(render_ctx *R, const planet_cache *e, uint32_t n_word, const double spos[3], float scale)
{
    const prog_t *p = &R->prog[RS_GLOW];
    float ol[3], orl[3];
    rtc_origin(R, spos, ol, orl);
    glUseProgram(p->id);
    glProgramUniform3f(p->id, p->loc[UGL_ORIGIN_LOCAL], ol[0], ol[1], ol[2]);
    glProgramUniform3f(p->id, p->loc[UGL_ORIGIN_REL], orl[0], orl[1], orl[2]);
    glProgramUniform1f(p->id, p->loc[UGL_SCALE], scale);
    bind_ssbo(3, e->buf);
    if (e->n_hl) {
        glProgramUniform1i(p->id, p->loc[UGL_KIND], -1);
        bind_ssbo(4, e->hl_buf);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)e->n_hl);
    }
    if (n_word) {
        glProgramUniform1i(p->id, p->loc[UGL_KIND], 1);
        bind_ssbo(4, R->word_buf);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)n_word);
    }
}

static void draw_word_path(render_ctx *R, const planet_cache *e, uint32_t n_word, const double spos[3])
{
    if (n_word < 2) return;
    const prog_t *p = &R->prog[RS_LINE];
    glUseProgram(p->id);
    line_origin(R, p, spos);
    glProgramUniform1i(p->id, p->loc[ULN_MODE], 1);
    bind_ssbo(3, e->buf);
    bind_ssbo(4, R->word_buf);
    /* soft wide glow, visible through planets (the path is a highlight), then the crisp depth-tested core */
    glDisable(GL_DEPTH_TEST);
    glProgramUniform1f(p->id, p->loc[ULN_WIDTH], 8.0f);
    glProgramUniform4f(p->id, p->loc[ULN_COLOR], 0.34f, 0.22f, 0.06f, 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)((n_word - 1) * 6));
    glEnable(GL_DEPTH_TEST);
    glProgramUniform1f(p->id, p->loc[ULN_WIDTH], 1.8f);
    glProgramUniform4f(p->id, p->loc[ULN_COLOR], 2.4f, 1.6f, 0.45f, 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)((n_word - 1) * 6));
}

/* ============================================================================================ post === */
static void fullscreen(void) { glDrawArrays(GL_TRIANGLES, 0, 3); }

static void run_bloom(render_ctx *R)
{
    if (R->nbloom < 1) return;
    set_depth(false, false, GL_ALWAYS);
    set_blend(BL_NONE);
    const prog_t *pd = &R->prog[RS_BLOOM_DOWN];
    glUseProgram(pd->id);
    GLuint src = R->tex_hdr;
    int sw = R->w, sh = R->h;
    for (int i = 0; i < R->nbloom; i++) {
        glBindFramebuffer(GL_FRAMEBUFFER, R->fbo_bloom[i]);
        glViewport(0, 0, R->bw[i], R->bh[i]);
        glBindTextureUnit(0, src);
        glProgramUniform2f(pd->id, pd->loc[UBD_TEXEL], 1.0f / (float)sw, 1.0f / (float)sh);
        glProgramUniform1i(pd->id, pd->loc[UBD_KARIS], i == 0 ? 1 : 0);
        fullscreen();
        src = R->tex_bloom[i];
        sw = R->bw[i];
        sh = R->bh[i];
    }
    const prog_t *pu = &R->prog[RS_BLOOM_UP];
    glUseProgram(pu->id);
    set_blend(BL_ADD);
    for (int i = R->nbloom - 1; i > 0; i--) {
        glBindFramebuffer(GL_FRAMEBUFFER, R->fbo_bloom[i - 1]);
        glViewport(0, 0, R->bw[i - 1], R->bh[i - 1]);
        glBindTextureUnit(0, R->tex_bloom[i]);
        glProgramUniform2f(pu->id, pu->loc[UBU_TEXEL], 1.0f / (float)R->bw[i], 1.0f / (float)R->bh[i]);
        glProgramUniform1f(pu->id, pu->loc[UBU_RADIUS], 1.0f);
        fullscreen();
    }
    set_blend(BL_NONE);
}

static void run_tonemap(render_ctx *R)
{
    glBindFramebuffer(GL_FRAMEBUFFER, R->fbo_final);
    glViewport(0, 0, R->w, R->h);
    set_depth(false, false, GL_ALWAYS);
    set_blend(BL_NONE);
    const prog_t *p = &R->prog[RS_TONEMAP];
    glUseProgram(p->id);
    glBindTextureUnit(0, R->tex_hdr);
    glBindTextureUnit(1, R->nbloom ? R->tex_bloom[0] : R->tex_hdr);
    glProgramUniform1f(p->id, p->loc[UTM_BLOOM_K], R->nbloom ? RN_BLOOM_K / (float)R->nbloom : 0.0f);
    fullscreen();
}

/* ========================================================================================= overlays === */
/* centre (px), radius (px) of an object for rings and labels */
static bool object_screen(render_ctx *R, const render_view *V, pick_kind kind, uint32_t gi, uint32_t si,
                          uint32_t pi, float *sx, float *sy, float *rpx)
{
    const universe *U = V->U;
    if (!U || !U->g || gi >= U->ng) return false;
    const galaxy *g = &U->g[gi];
    double p[3], dist = 0.0, rw = 0.0, minpx = 0.0;
    if (kind == PICK_GALAXY) {
        memcpy(p, g->pos, sizeof p);
        rw = galaxy_radius(g);
        minpx = 4.0;
    } else if (kind == PICK_SOLAR || kind == PICK_PLANET) {
        if (!g->solars || si >= g->n_solar) return false;
        const solar *s = &g->solars[si];
        solar_world(g, s, p);
        if (kind == PICK_SOLAR) {
            rw = (V->level == VIEW_SOLAR && si == V->si) ? sun_radius(s, NULL) * 1.6 : star_world_radius(g, s);
            minpx = 6.0;
        } else {
            if (s->state != SS_READY || !s->pv || pi >= s->chain.count) return false;
            for (int i = 0; i < 3; i++) p[i] += (double)fin(s->pv[pi].pos[i], 0.0f);
            rw = (double)fin(s->pv[pi].radius, 0.0f) * view_planet_scale(V);
            minpx = 4.0;
        }
    } else {
        return false;
    }
    if (!project_world(R, p, sx, sy, &dist)) return false;
    double r = dist > 0.0 ? rw * R->focal / dist : 0.0;
    *rpx = (float)(r > minpx ? r : minpx);
    return true;
}

static void draw_ring(render_ctx *R, float x, float y, float radius, int style, uint32_t rgba)
{
    const prog_t *p = &R->prog[RS_RING];
    glProgramUniform4f(p->id, p->loc[URG_RING], x, y, radius, (float)style);
    glProgramUniform4f(p->id, p->loc[URG_COL], (float)((rgba >> 16) & 255u) / 255.0f,
                       (float)((rgba >> 8) & 255u) / 255.0f, (float)(rgba & 255u) / 255.0f,
                       (float)(rgba >> 24) / 255.0f);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void reserve_rect(render_ctx *R, float x, float y, float r)
{
    if (R->nresv >= 4) return;
    float *q = R->resv[R->nresv++];
    q[0] = x - r; q[1] = y - r; q[2] = 2.0f * r; q[3] = 2.0f * r;
}

static void draw_overlays(render_ctx *R, const render_view *V, const planet_cache *pc)
{
    R->nresv = 0;
    set_depth(false, false, GL_ALWAYS);
    set_blend(BL_ALPHA);
    glUseProgram(R->prog[RS_RING].id);
    float x, y, r;
    /* end of a blocked chain: marker around the dead planet (cold grey: the dead planet is black, SPEC 10, and must
       not share the orange-red of a blocked star) */
    if (V->level == VIEW_SOLAR && pc && pc->dead != UINT32_MAX &&
        object_screen(R, V, PICK_PLANET, V->gi, V->si, pc->dead, &x, &y, &r) && r < 30.0f)
        draw_ring(R, x, y, r * 1.5f + 5.0f, 2, UI_RGBA(205, 210, 222, 190));
    /* overview: a thin dashed ring marks every galaxy you have computed */
    if (V->level == VIEW_UNIVERSE && V->U && R->gal_flags) {
        for (uint32_t i = 0; i < V->U->ng && i < R->gal_n; i++) {
            if (!(R->gal_flags[i] & (2u | RN_GF_VISITED)) || R->gal_frame[(size_t)i * 4 + 3] < 0.5f) continue;
            if (V->sel_kind == PICK_GALAXY && V->sel_gi == i) continue;
            if (object_screen(R, V, PICK_GALAXY, i, 0, 0, &x, &y, &r) && r < 400.0f)
                draw_ring(R, x, y, r * 1.15f + 6.0f, 3, UI_RGBA(150, 205, 255, 120));
        }
    }
    if (V->hover_kind != PICK_NONE &&
        !(V->hover_kind == V->sel_kind && V->hover_gi == V->sel_gi && V->hover_si == V->sel_si &&
          V->hover_planet == V->sel_planet) &&
        object_screen(R, V, V->hover_kind, V->hover_gi, V->hover_si, V->hover_planet, &x, &y, &r)) {
        draw_ring(R, x, y, r * 1.25f + 5.0f, 0, UI_RGBA(222, 228, 240, 200));
        reserve_rect(R, x, y, r * 1.25f + 7.0f);
    }
    if (V->sel_kind != PICK_NONE &&
        object_screen(R, V, V->sel_kind, V->sel_gi, V->sel_si, V->sel_planet, &x, &y, &r)) {
        draw_ring(R, x, y, r * 1.3f + 7.0f, 1, RN_COL_SELECT);
        reserve_rect(R, x, y, r * 1.3f + 16.0f);
    }
    set_blend(BL_NONE);
}

/* =========================================================================================== labels === */
static void cand_push(render_ctx *R, const label_cand *c)
{
    label_cand *h = R->cand;
    int i;
    if (R->ncand < RN_MAX_CAND) {
        i = R->ncand++;
        h[i] = *c;
        while (i > 0) {                                  /* min-heap by score: sift up */
            int p = (i - 1) / 2;
            if (h[p].score <= h[i].score) break;
            label_cand t = h[p]; h[p] = h[i]; h[i] = t;
            i = p;
        }
        return;
    }
    if (c->score <= h[0].score) return;
    h[0] = *c;
    i = 0;
    for (;;) {                                           /* sift down */
        int l = 2 * i + 1, r = l + 1, m = i;
        if (l < R->ncand && h[l].score < h[m].score) m = l;
        if (r < R->ncand && h[r].score < h[m].score) m = r;
        if (m == i) break;
        label_cand t = h[m]; h[m] = h[i]; h[i] = t;
        i = m;
    }
}

static int cand_cmp(const void *a, const void *b)
{
    float x = ((const label_cand *)a)->score, y = ((const label_cand *)b)->score;
    return x < y ? 1 : (x > y ? -1 : 0);
}

static bool is_selected(const render_view *V, pick_kind k, uint32_t gi, uint32_t si, uint32_t pi)
{
    if (V->sel_kind != k || V->sel_gi != gi) return false;
    if (k == PICK_GALAXY) return true;
    if (V->sel_si != si) return false;
    return k == PICK_SOLAR || V->sel_planet == pi;
}

static bool is_hovered(const render_view *V, pick_kind k, uint32_t gi, uint32_t si, uint32_t pi)
{
    if (V->hover_kind != k || V->hover_gi != gi) return false;
    if (k == PICK_GALAXY) return true;
    if (V->hover_si != si) return false;
    return k == PICK_SOLAR || V->hover_planet == pi;
}

/* galaxy names: the label scoring of the polish-a pass was tuned for the WHEEL layout (extension fields first, see
   below). The CLUSTERS layout keeps the plain scoring it had before (projected size, added fields x 2): compared in
   screenshots of its overview, the wheel tuning named a few more small extension fields but left the brightest nearby
   galaxies (prime fields such as GF(353) and GF(401)) without a name, and from half the overview distance on both name
   the same galaxies. RN_CLUSTER_LABEL_TUNE 1 applies the wheel tuning to clusters too. */
#ifndef RN_CLUSTER_LABEL_TUNE
#define RN_CLUSTER_LABEL_TUNE 0
#endif
static void add_galaxy_cands(render_ctx *R, const render_view *V, uint32_t ng, uint32_t focus)
{
    const universe *U = V->U;
    const bool tuned = U->set.layout == LAYOUT_WHEEL || RN_CLUSTER_LABEL_TUNE;
    for (uint32_t i = 0; i < ng; i++) {
        const float *f = &R->gal_frame[(size_t)i * 4];
        if (f[3] < 0.5f) continue;
        const galaxy *g = &U->g[i];
        double d[3] = { f[0], f[1], f[2] };
        float sx, sy;
        if (!project_rel(R, d, &sx, &sy, NULL)) continue;
        if (sx < -50.0f || sy < -50.0f || sx > R->w + 50.0f || sy > R->h + 50.0f) continue;
        double dist = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        float rpx = (float)(galaxy_radius(g) * R->focal / (dist > 1e-9 ? dist : 1e-9));
        bool sel = is_selected(V, PICK_GALAXY, i, 0, 0), hov = is_hovered(V, PICK_GALAXY, i, 0, 0);
        /* galaxies you computed (and fields you added) are where you have been: always labelled in the overview,
           whatever their size (GF(2^8) lost against the fields of q near 65,536) */
        bool visited = (R->gal_flags[i] & (2u | RN_GF_VISITED)) != 0 || g->custom;
        if (i == focus && V->level != VIEW_UNIVERSE) continue;
        /* WHEEL layout: the extension fields (the spokes) are named from a smaller size on than the prime fields of the
           rim, so the overview names the spokes and not only the rim nearest to the camera */
        if (tuned ? rpx < (g->k >= 2 ? 3.0f : 9.0f) : rpx < 7.0f) {
            if (!sel && !hov && !visited) continue;
        }
        label_cand c;
        memset(&c, 0, sizeof c);
        c.kind = LK_GALAXY;
        c.a = i;
        c.sx = sx; c.sy = sy; c.rpx = rpx * 0.75f;
        /* WHEEL layout: the extension fields (the spokes, the fields with several solar systems) are named before the
           prime fields of the rim, which are nearer to the overview camera but far more numerous */
        c.score = rpx * (g->custom ? 2.0f : 1.0f) * (tuned && g->k >= 2 ? 3.0f : 1.0f);
        c.alpha = 0.55f + 0.45f * smooth01(7.0f, 16.0f, rpx);
        c.color = g->custom ? UI_COL_GOLD : RN_COL_LABEL;
        if (visited && V->level == VIEW_UNIVERSE) {
            c.score += 1e8f;                          /* special: bypasses the per-level budget */
            c.alpha = 1.0f;
            if (!g->custom) c.color = UI_RGBA(170, 215, 255, 255);
        }
        if (hov) { c.score += 1e8f; c.alpha = 1.0f; }
        if (sel) { c.score += 1e9f; c.alpha = 1.0f; c.color = RN_COL_SELECT; c.big = 1; }
        cand_push(R, &c);
    }
}

static void add_star_cands(render_ctx *R, const render_view *V, uint32_t gi, int skip, bool marked_only)
{
    const galaxy *g = &V->U->g[gi];
    uint32_t n = g->solars ? g->n_solar : 0;
    /* star names only once the galaxy is resolved (projected radius about 250 px): on a 60 px blob they are clutter */
    bool resolved = true;
    if (!marked_only) {
        double dg[3] = { g->pos[0] - R->cam[0], g->pos[1] - R->cam[1], g->pos[2] - R->cam[2] };
        double dd = sqrt(dg[0] * dg[0] + dg[1] * dg[1] + dg[2] * dg[2]);
        resolved = galaxy_radius(g) * R->focal / (dd > 1e-9 ? dd : 1e-9) >= 250.0 * R->dpi;
    }
    for (uint32_t i = 0; i < n; i++) {
        if ((int)i == skip) continue;
        const solar *s = &g->solars[i];
        double p[3], dist;
        float sx, sy;
        bool sel = is_selected(V, PICK_SOLAR, gi, i, 0), hov = is_hovered(V, PICK_SOLAR, gi, i, 0);
        if ((marked_only || !resolved) && !sel && !hov) continue;
        solar_world(g, s, p);
        if (!project_world(R, p, &sx, &sy, &dist)) continue;
        if (sx < -20.0f || sy < -20.0f || sx > R->w + 20.0f || sy > R->h + 20.0f) continue;
        float rw = star_world_radius(g, s);
        float sn = R->star_max_r > 0.0f ? rw / R->star_max_r : 0.5f;
        float core = fmaxf((float)(rw * R->focal / (dist > 1e-12 ? dist : 1e-12)), 1.0f + 1.2f * sn);
        int oc = solar_outcome(s);
        label_cand c;
        memset(&c, 0, sizeof c);
        c.kind = LK_SOLAR;
        c.a = gi; c.b = i;
        c.sx = sx; c.sy = sy; c.rpx = core * 2.0f;
        /* interest first: the longest ring and the quickest block (the galaxy insights name them), then the rarer
           outcomes of this galaxy (a lone ring among 4,080 stars), then nearness; the star size no longer decides
           (capped chains have the largest stars, so every label was violet) */
        {
            const uint32_t cnt = R->star_cnt[oc >= 0 && oc < 5 ? oc : 4];
            const float rarity = n ? 1.0f - (float)cnt / (float)n : 0.0f;
            const float near = (float)(1.0 / (1.0 + dist / (galaxy_radius(g) * 0.05)));
            if (n > 32u) {
                /* a dense galaxy: names spread over the whole disk (a stable per-star jitter instead of nearness, which
                   packed every name into the corner nearest to the camera) */
                uint32_t hh = (i + 1u) * 0x9E3779B1u;
                hh ^= hh >> 15;
                hh *= 0x85EBCA77u;
                hh ^= hh >> 13;
                c.score = 2.0f * near + 8.0f * (float)(hh & 0xFFFFu) / 65536.0f + (oc ? 20.0f * rarity + 2.0f : 0.0f);
            } else {
                c.score = near * 10.0f + 0.2f * core + (oc ? 20.0f * rarity + 2.0f : 0.0f);
            }
            if (i == R->star_best_ring || i == R->star_quick_block) c.score += 1e7f;
        }
        c.alpha = oc ? 0.95f : 0.6f;
        c.color = outcome_ui_color(oc);
        if (hov) { c.score += 1e8f; c.alpha = 1.0f; }
        if (sel) { c.score += 1e9f; c.alpha = 1.0f; c.big = 1; }
        cand_push(R, &c);
    }
}

/* remember a large on-screen sphere that can hide the labels of planets behind it; when the list is full the
 * smallest (by angular size) is replaced */
static void occ_add(render_ctx *R, const double c[3], double r, double dist, uint32_t pi)
{
    double ang = dist > 0.0 ? r / dist : 0.0;
    int slot = -1;
    if (R->nocc < RN_MAX_OCC) slot = R->nocc++;
    else {
        for (int q = 0; q < RN_MAX_OCC; q++)
            if (slot < 0 || R->occ[q].ang < R->occ[slot].ang) slot = q;
        if (R->occ[slot].ang >= ang) return;
    }
    memcpy(R->occ[slot].c, c, 3 * sizeof(double));
    R->occ[slot].r = r;
    R->occ[slot].ang = ang;
    R->occ[slot].pi = pi;
}

/* planets near the camera from the grid; also counts planets_detailed */
static void add_planet_cands(render_ctx *R, const render_view *V, const planet_cache *e, const solar *s,
                             const double spos[3], bool want_labels)
{
    double cl[3];
    if (!e->grid_ready || !(e->gcell > 0.0f)) return;          /* still uploading: no grid yet */
    for (int i = 0; i < 3; i++) cl[i] = R->cam[i] - spos[i];
    float scale = view_planet_scale(V);
    double thr = RN_LABEL_PLANET_PX < RN_DETAIL_PX ? RN_LABEL_PLANET_PX : RN_DETAIL_PX;
    double reach = (double)e->max_r * scale * R->focal / thr;          /* farther planets are smaller than thr */
    int lo[3], hi[3];
    for (int k = 0; k < 3; k++) {
        lo[k] = (int)floor((cl[k] - reach - e->gmin[k]) / e->gcell);
        hi[k] = (int)floor((cl[k] + reach - e->gmin[k]) / e->gcell);
        if (hi[k] < 0 || lo[k] >= e->gdim[k]) return;
        lo[k] = lo[k] < 0 ? 0 : lo[k];
        hi[k] = hi[k] >= e->gdim[k] ? e->gdim[k] - 1 : hi[k];
    }
    uint32_t detailed = 0;
    for (int z = lo[2]; z <= hi[2]; z++)
        for (int y = lo[1]; y <= hi[1]; y++)
            for (int x = lo[0]; x <= hi[0]; x++) {
                uint32_t c = (uint32_t)((z * e->gdim[1] + y) * e->gdim[0] + x);
                uint32_t b = e->cell_start[c], end = e->cell_start[c + 1];
                if (b == end) continue;
                /* skip cells whose largest planet is too small at the cell's distance */
                double bx[3] = { e->gmin[0] + x * e->gcell, e->gmin[1] + y * e->gcell, e->gmin[2] + z * e->gcell };
                double dd = 0.0;
                for (int k = 0; k < 3; k++) {
                    double v = cl[k] < bx[k] ? bx[k] - cl[k] : (cl[k] > bx[k] + e->gcell ? cl[k] - bx[k] - e->gcell : 0.0);
                    dd += v * v;
                }
                double cr = (double)e->cell_maxr[c] * scale * R->focal / thr;
                if (dd > cr * cr) continue;
                for (uint32_t k = b; k < end; k++) {
                    uint32_t pi = e->items[k];
                    const planet_vis *pv = &s->pv[pi];
                    double d[3] = { pv->pos[0] - cl[0], pv->pos[1] - cl[1], pv->pos[2] - cl[2] };
                    double dist = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                    double rpx = (double)pv->radius * scale * R->focal / (dist > 1e-30 ? dist : 1e-30);
                    if (rpx < thr) continue;
                    float sx, sy;
                    if (!project_rel(R, d, &sx, &sy, NULL)) continue;
                    float m = (float)rpx;
                    if (sx < -m || sy < -m || sx > R->w + m || sy > R->h + m) continue;
                    if (rpx >= RN_DETAIL_PX) detailed++;
                    if (rpx >= 16.0) occ_add(R, d, (double)pv->radius * scale, dist, pi);   /* may hide labels */
                    if (!want_labels || rpx < RN_LABEL_PLANET_PX) continue;
                    label_cand lc;
                    memset(&lc, 0, sizeof lc);
                    lc.kind = LK_PLANET;
                    lc.a = V->gi; lc.b = V->si; lc.c = pi;
                    lc.sx = sx; lc.sy = sy; lc.rpx = (float)rpx;
                    lc.score = (float)rpx;
                    lc.alpha = 0.55f + 0.45f * smooth01((float)RN_LABEL_PLANET_PX, 12.0f, (float)rpx);
                    lc.color = RN_COL_LABEL_DIM;
                    if (pv->flags & PL_DEAD) { lc.color = UI_COL_BAD; lc.score += 1e6f; }
                    else if (pv->flags & VIS_WORD_HIT) { lc.color = UI_COL_GOLD; lc.score += 1e5f; }
                    else if (pv->flags & PL_START) { lc.color = UI_COL_GOOD; lc.score += 1e5f; }
                    cand_push(R, &lc);
                }
            }
    R->stats.planets_detailed = detailed;
}

/* special planets that are labelled whenever on screen: start, dead, selected, hovered */
static void add_planet_special(render_ctx *R, const render_view *V, const planet_cache *e, const solar *s,
                               const double spos[3], uint32_t pi, float score, uint32_t color)
{
    if (pi == UINT32_MAX || pi >= e->ndraw) return;
    const planet_vis *pv = &s->pv[pi];
    double p[3] = { spos[0] + pv->pos[0], spos[1] + pv->pos[1], spos[2] + pv->pos[2] };
    double dist;
    float sx, sy;
    if (!project_world(R, p, &sx, &sy, &dist)) return;
    if (sx < 0.0f || sy < 0.0f || sx > (float)R->w || sy > (float)R->h) return;
    label_cand c;
    memset(&c, 0, sizeof c);
    c.kind = LK_PLANET;
    c.a = V->gi; c.b = V->si; c.c = pi;
    c.sx = sx; c.sy = sy;
    c.rpx = (float)fmax((double)pv->radius * view_planet_scale(V) * R->focal / (dist > 1e-30 ? dist : 1e-30), 3.0);
    c.score = score;
    c.alpha = 1.0f;
    c.color = color;
    cand_push(R, &c);
}

/* the name of a star: in the hex number format p = 2 keeps its hex code (0x11B); otherwise the polynomial when it is
 * short (a bare decimal code such as 283 or 34 reads like a count next to "ring 380"), else the code with a 'c' prefix;
 * a prime field's one system is "x (prime field)" (the app's pn_solar_name follows the same rule) */
static void solar_name(const universe *U, const galaxy *g, const solar *s, char *out, size_t cap)
{
    if (g->k == 1) { snprintf(out, cap, "x (prime field)"); return; }
    if ((g->p == 2 && U->set.numfmt == GFX_NUMFMT_HEX) || !(s->label[0] >= '0' && s->label[0] <= '9')) {
        snprintf(out, cap, "%s", s->label);
        return;
    }
    {
        char t[96];
        size_t o = 0;
        for (const char *q = s->form; *q && o + 1 < sizeof t; q++)
            if (*q != ' ') t[o++] = *q;
        t[o] = '\0';
        if (o > 0 && o <= 22 && !strstr(s->form, "...")) snprintf(out, cap, "%s", t);
        else snprintf(out, cap, "c%s", s->label);
    }
}

static void label_text(const render_view *V, const label_cand *c, char *out, size_t cap)
{
    const universe *U = V->U;
    const galaxy *g = &U->g[c->a];
    if (c->kind == LK_GALAXY) { snprintf(out, cap, "%s", g->name); return; }
    const solar *s = &g->solars[c->b];
    if (c->kind == LK_SOLAR) { solar_name(U, g, s, out, cap); return; }
    long long idx = (long long)c->c - (long long)s->chain.start_index;
    uint32_t f = s->pv[c->c].flags;
    if (f & PL_DEAD) snprintf(out, cap, "#%lld dead", idx);
    else if (f & PL_ROOT) snprintf(out, cap, "#%lld root", idx);
    else if ((f & PL_START) && s->chain.status == CH_LOOP && s->chain.loop_len == 1)
        snprintf(out, cap, "#%lld start \xC2\xB7 P_1 = P_0", idx);       /* a fixed point (SPEC 3.2) */
    else if (f & PL_START) snprintf(out, cap, "#%lld start", idx);
    else snprintf(out, cap, "#%lld", idx);
}

/* is a planet candidate hidden behind a nearer planet or the star? */
static bool planet_label_hidden(const render_ctx *R, const label_cand *c)
{
    if (!R->lab_S || !R->lab_S->pv || c->c >= R->lab_S->chain.count) return false;
    const planet_vis *pv = &R->lab_S->pv[c->c];
    double p[3];
    for (int i = 0; i < 3; i++) p[i] = R->lab_spos[i] + (double)pv->pos[i] - R->cam[i];
    double dist = sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    if (!(dist > 0.0)) return false;
    double dir[3] = { p[0] / dist, p[1] / dist, p[2] / dist };
    for (int k = 0; k < R->nocc; k++) {
        if (R->occ[k].pi == c->c) continue;
        const double *o = R->occ[k].c;
        double t = o[0] * dir[0] + o[1] * dir[1] + o[2] * dir[2];
        if (t <= 0.0 || t >= dist) continue;
        double h2 = (o[0] * o[0] + o[1] * o[1] + o[2] * o[2]) - t * t;
        if (h2 < R->occ[k].r * R->occ[k].r) return true;
    }
    return false;
}

static bool rect_free(const render_ctx *R, size_t n, const float r[4], bool ignore_reserved)
{
    if (r[0] < 2.0f || r[1] < 2.0f || r[0] + r[2] > (float)R->w - 2.0f || r[1] + r[3] > (float)R->h - 2.0f)
        return false;
    for (int i = 0; i < R->navoid; i++) {                /* UI panels drawn over the scene (render_set_label_avoid) */
        const float *q = R->avoid[i];
        if (r[0] < q[0] + q[2] + 4.0f && q[0] < r[0] + r[2] + 4.0f && r[1] < q[1] + q[3] + 2.0f && q[1] < r[1] + r[3] + 2.0f)
            return false;
    }
    for (int i = 0; i < R->nresv && !ignore_reserved; i++) {
        const float *q = R->resv[i];
        if (r[0] < q[0] + q[2] && q[0] < r[0] + r[2] && r[1] < q[1] + q[3] && q[1] < r[1] + r[3]) return false;
    }
    for (size_t i = 0; i < n; i++) {
        const float *q = R->lrect[i];
        if (r[0] < q[0] + q[2] + 3.0f && q[0] < r[0] + r[2] + 3.0f && r[1] < q[1] + q[3] + 2.0f &&
            q[1] < r[1] + r[3] + 2.0f)
            return false;
    }
    return true;
}

static void build_labels(render_ctx *R, const render_view *V)
{
    R->nlabels = 0;
    if (R->ncand <= 0) return;
    qsort(R->cand, (size_t)R->ncand, sizeof(label_cand), cand_cmp);
    /* per-kind budgets keep each level calm; selected / hovered / special objects (score >= 1e8) bypass them */
    static const int CAP[4] = { 0, 36, 14, 20 };       /* stars: 14 named, chosen by interest (add_star_cands) */
    int used[4] = { 0, 0, 0, 0 };
    /* star names share the budget among the outcomes present (GF(2^16): rings, blocked and capped, not 14 violet
       capped names) and keep apart in a dense galaxy, so they spread over the disk instead of one crowded corner */
    int used_oc[5] = { 0, 0, 0, 0, 0 }, quota = CAP[LK_SOLAR], nanch = 0;
    float anch[16][2];
    const bool dense = R->star_n > 32u;
    {
        int classes = 0;
        for (int o = 0; o < 5; o++) classes += R->star_cnt[o] ? 1 : 0;
        if (classes > 1) quota = (CAP[LK_SOLAR] + classes - 1) / classes;
    }
    for (int i = 0; i < R->ncand && R->nlabels < RN_MAX_LABELS; i++) {
        const label_cand *c = &R->cand[i];
        bool dup = false;                                 /* the same object may come from two candidate lists */
        int oc = 4;
        for (int j = 0; j < i && !dup; j++)
            dup = R->cand[j].kind == c->kind && R->cand[j].a == c->a && R->cand[j].b == c->b && R->cand[j].c == c->c;
        if (dup) continue;
        bool special = c->score >= 1e8f;
        if (!special && used[c->kind & 3] >= CAP[c->kind & 3]) continue;
        if (c->kind == LK_SOLAR && V->U && c->a < V->U->ng && V->U->g[c->a].solars && c->b < V->U->g[c->a].n_solar) {
            oc = solar_outcome(&V->U->g[c->a].solars[c->b]);
            if (oc < 0 || oc > 4) oc = 4;
            if (!special && c->score < 1e7f) {            /* the longest ring / quickest block are always named */
                bool near = false;
                if (used_oc[oc] >= quota) continue;
                for (int q = 0; q < nanch && dense && !near; q++) {
                    const float dx = c->sx - anch[q][0], dy = c->sy - anch[q][1];
                    near = dx * dx + dy * dy < (90.0f * R->dpi) * (90.0f * R->dpi);
                }
                if (near) continue;
            }
        }
        if (c->kind == LK_PLANET && planet_label_hidden(R, c)) continue;
        render_label *L = &R->labels[R->nlabels];
        label_text(V, c, L->text, sizeof L->text);
        size_t len = strlen(L->text);
        if (!len) continue;
        float cw = (c->big ? 8.4f : 7.2f) * R->dpi, lh = (c->big ? 19.0f : 16.0f) * R->dpi;
        float w = (float)len * cw, off = fmaxf(c->rpx, 3.0f) + 5.0f * R->dpi;
        if (R->lab_measure) {                             /* exact size in the app's font (+1 px text shadow) */
            float mh = 0.0f, mw = R->lab_measure(R->lab_measure_user, L->text, c->big, &mh);
            if (mw > 0.0f && isfinite(mw)) w = ceilf(mw) + 1.0f;
            if (mh > 0.0f && isfinite(mh)) lh = ceilf(mh) + 1.0f;
        }
        /* selected / hovered objects: just outside their ring (same radius as draw_overlays) */
        bool marked = false;
        {
            static const pick_kind PK[4] = { PICK_NONE, PICK_GALAXY, PICK_SOLAR, PICK_PLANET };
            pick_kind k = PK[c->kind & 3];
            float ox, oy, orp;
            if (is_selected(V, k, c->a, c->b, c->c) && object_screen(R, V, k, c->a, c->b, c->c, &ox, &oy, &orp)) {
                off = orp * 1.3f + 7.0f + 12.0f * R->dpi;     /* past the ring's outer ticks */
                marked = true;
            } else if (is_hovered(V, k, c->a, c->b, c->c) && object_screen(R, V, k, c->a, c->b, c->c, &ox, &oy, &orp)) {
                off = orp * 1.25f + 5.0f + 6.0f * R->dpi;
                marked = true;
            }
        }
        float cand_pos[4][2] = {
            { c->sx + off, c->sy - lh * 0.5f },          /* right */
            { c->sx - off - w, c->sy - lh * 0.5f },      /* left */
            { c->sx - w * 0.5f, c->sy - off - lh },      /* above */
            { c->sx - w * 0.5f, c->sy + off },           /* below */
        };
        int placed = -1;
        float rect[4];
        for (int k = 0; k < 4 && placed < 0; k++) {
            rect[0] = cand_pos[k][0]; rect[1] = cand_pos[k][1]; rect[2] = w; rect[3] = lh;
            if (rect_free(R, R->nlabels, rect, marked)) placed = k;
        }
        if (placed < 0) continue;
        used[c->kind & 3]++;
        if (c->kind == LK_SOLAR) {
            used_oc[oc]++;
            if (nanch < 16) { anch[nanch][0] = c->sx; anch[nanch][1] = c->sy; nanch++; }
        }
        memcpy(R->lrect[R->nlabels], rect, sizeof rect);
        L->x = floorf(rect[0] + 0.5f);
        L->y = floorf(rect[1] + 0.5f);
        L->alpha = clampf(c->alpha, 0.0f, 1.0f);
        L->color = c->color;
        L->big = c->big;
        R->nlabels++;
    }
}

/* ========================================================================================= the scene === */
void render_scene(render_ctx *R, const render_view *V)
{
    if (!R || !V || !V->cam) return;
    double t_start = plat_time();
    if (!R->fbo_hdr) render_begin(R, V->width > 0 ? V->width : 1280, V->height > 0 ? V->height : 720);
    if (!R->fbo_hdr) return;
    R->frame_no++;
    memset(&R->stats, 0, sizeof R->stats);
    R->ncand = 0;
    R->nlabels = 0;

    begin_3d_state(R);
    frame_setup(R, V, 0.0f);

    const universe *U = V->U;
    uint32_t ng = galaxies_update(R, V);
    int level = (int)V->level;
    uint32_t gi = V->gi, si = V->si;
    if (level >= VIEW_GALAXY && (!ng || gi >= ng)) level = VIEW_UNIVERSE;
    const galaxy *G = level >= VIEW_GALAXY ? &U->g[gi] : NULL;
    if (level == VIEW_SOLAR && (!G->solars || si >= G->n_solar)) level = VIEW_GALAXY;
    const solar *S = level == VIEW_SOLAR ? &G->solars[si] : NULL;
    float pscale = view_planet_scale(V);

    /* ---- HDR scene ---- */
    glBindFramebuffer(GL_FRAMEBUFFER, R->fbo_hdr);
    glViewport(0, 0, R->w, R->h);
    glDepthMask(GL_TRUE);
    static const float zero4[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    static const float zero1 = 0.0f;
    glClearNamedFramebufferfv(R->fbo_hdr, GL_COLOR, 0, zero4);
    glClearNamedFramebufferfv(R->fbo_hdr, GL_DEPTH, 0, &zero1);

    /* 1. sky */
    set_depth(false, false, GL_ALWAYS);
    set_blend(BL_NONE);
    {
        const prog_t *p = &R->prog[RS_BACKGROUND];
        glUseProgram(p->id);
        glProgramUniform1f(p->id, p->loc[UBG_GAIN], 1.0f);
        glProgramUniform1f(p->id, p->loc[UBG_NEB], 0.03f);
        fullscreen();
    }

    /* 2. galaxies + filaments */
    set_depth(true, false, GL_GREATER);
    set_blend(BL_ADD);
    /* the focused galaxy's billboard steps back as its particle disk takes over; the rest of the universe is
       dimmed at deeper levels so the focus stays on the galaxy / solar system */
    float focus_gain = 1.0f, other_gain = 1.0f;
    if (G) {
        double d[3] = { G->pos[0] - R->cam[0], G->pos[1] - R->cam[1], G->pos[2] - R->cam[2] };
        double dr = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) / galaxy_radius(G);
        focus_gain = level == VIEW_SOLAR ? 0.3f : 0.5f + 0.5f * smooth01(1.2f, 6.0f, (float)dr);
        other_gain = level == VIEW_SOLAR ? 0.32f : 0.5f;
    }
    if (ng) draw_galaxies(R, ng, G ? (int)gi : -1, focus_gain, other_gain, -1, false);
    else draw_deco_galaxy(R);
    if (ng && V->show_filaments && level == VIEW_UNIVERSE) draw_filaments(R, U, ng);

    /* 3. galaxy level: particle disk + solar-system stars (in the solar view the other stars are drawn after the
       planets, dimmed and depth-tested, so the neighbours of a dense galaxy cannot wash out the orbit) */
    uint32_t nstars = 0;
    if (G) {
        draw_particles(R, G, level == VIEW_SOLAR ? 0.5f : 1.0f);
        nstars = stars_update(R, U, gi);
        if (!S) draw_stars(R, G, nstars, -1, 1.0f, 0.0f, false);
        R->stats.solars_drawn = S && nstars ? nstars - 1 : nstars;
    }

    /* 4. solar level */
    planet_cache *pc = NULL;
    uint32_t n_word = 0;
    double spos[3] = { 0.0, 0.0, 0.0 };
    if (S) {
        solar_world(G, S, spos);
        pc = planets_get(R, U, gi, si);
        float scol[3], light[3];
        sun_color(S, scol);
        float m = fmaxf(scol[0], fmaxf(scol[1], scol[2]));
        for (int i = 0; i < 3; i++) light[i] = 0.75f + 0.25f * scol[i] / (m > 0.0f ? m : 1.0f);
        float sr = sun_radius(S, pc);
        /* corona first (additive, at the star's centre plane), then the opaque core: the core's anti-aliased rim
           blends over the corona instead of cutting a dark ring into it */
        set_blend(BL_ADD);
        set_depth(true, false, GL_GREATER);
        draw_sun(R, spos, sr, scol, 1, 1.7f, 0, false);
        set_depth(true, true, GL_GREATER);
        set_blend(BL_PREMUL);
        draw_sun(R, spos, sr, scol, 0, 2.6f, 0, false);
        if (pc) {
            draw_planets(R, pc, spos, pscale, light, false);
            R->stats.planets_drawn = pc->ndraw;
            n_word = word_update(R, V, pc);
        }
        /* the galaxy's other stars: a quarter of their galaxy-view light, faded out within 3 orbit extents of the
           camera, depth-tested against the star and the planets (0x1002B in GF(2^16) sat under 4,079 bright halos) */
        set_blend(BL_ADD);
        set_depth(true, false, GL_GREATER);
        {
            float ext = (S->orbit_extent > 0.0f && isfinite(S->orbit_extent)) ? S->orbit_extent : 1.0f;
            draw_stars(R, G, nstars, (int)si, 0.25f, 3.0f * ext, false);
        }
        if (pc) {
            set_blend(BL_ADD);
            set_depth(true, false, GL_GREATER);
            if (V->show_orbits) draw_orbit(R, pc, S, spos);
            set_depth(true, false, GL_GEQUAL);
            draw_glows(R, pc, n_word, spos, pscale);
            set_depth(true, false, GL_GREATER);
            draw_word_path(R, pc, n_word, spos);
        }
    }

    /* ---- post ---- */
    run_bloom(R);
    run_tonemap(R);
    draw_overlays(R, V, pc);

    /* ---- labels (and the planets_detailed statistic) ---- */
    if (level == VIEW_UNIVERSE && ng && V->show_labels) add_galaxy_cands(R, V, ng, UINT32_MAX);
    if (G && V->show_labels) add_star_cands(R, V, gi, S ? (int)si : -1, level == VIEW_SOLAR);
    R->nocc = 0;
    R->lab_S = NULL;
    if (S && V->show_labels) {                            /* the solar system's label at its star */
        label_cand c;
        memset(&c, 0, sizeof c);
        double dist;
        if (project_world(R, spos, &c.sx, &c.sy, &dist)) {
            c.kind = LK_SOLAR; c.a = gi; c.b = si; c.big = 1;
            c.rpx = (float)fmax(sun_radius(S, pc) * R->focal / (dist > 1e-30 ? dist : 1e-30), 6.0);
            c.score = 5e8f;
            c.alpha = 0.95f;
            c.color = outcome_ui_color(solar_outcome(S));
            cand_push(R, &c);
        }
    }
    if (S && pc) {
        R->lab_S = S;
        memcpy(R->lab_spos, spos, sizeof spos);
        {                                                 /* the star hides planets behind it */
            double c[3] = { spos[0] - R->cam[0], spos[1] - R->cam[1], spos[2] - R->cam[2] };
            occ_add(R, c, sun_radius(S, pc), sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]), UINT32_MAX);
        }
        add_planet_cands(R, V, pc, S, spos, V->show_labels);
        if (V->show_labels) {
            bool sel_word = false;
            add_planet_special(R, V, pc, S, spos, pc->dead, 4e8f, UI_COL_BAD);
            add_planet_special(R, V, pc, S, spos, pc->start, 3e8f, UI_COL_GOOD);
            /* every planet of the selected word hit is labelled in gold (SPEC 10: gold = contributes to the hit) */
            if (V->n_word_planets && V->word_planets) {
                const uint32_t nw = V->n_word_planets < 24u ? V->n_word_planets : 24u;
                for (uint32_t w = 0; w < nw; w++) {
                    add_planet_special(R, V, pc, S, spos, V->word_planets[w], 2e8f - (float)w, UI_COL_GOLD);
                    if (V->sel_kind == PICK_PLANET && V->word_planets[w] == V->sel_planet) sel_word = true;
                }
            }
            if (V->hover_kind == PICK_PLANET && V->hover_gi == gi && V->hover_si == si)
                add_planet_special(R, V, pc, S, spos, V->hover_planet, 1e8f, RN_COL_LABEL);
            /* the selection keeps its blue ring; its label is gold when it belongs to the word hit */
            if (V->sel_kind == PICK_PLANET && V->sel_gi == gi && V->sel_si == si)
                add_planet_special(R, V, pc, S, spos, V->sel_planet, 1e9f, sel_word ? UI_COL_GOLD : RN_COL_SELECT);
        }
    }
    if (V->show_labels) build_labels(R, V);
    else R->nlabels = 0;

    /* ---- leave the final target bound for the UI ---- */
    gal_ring_fence(R);
    end_3d_state();
    glBindFramebuffer(GL_FRAMEBUFFER, R->fbo_final);
    glViewport(0, 0, R->w, R->h);
    R->stats.cpu_ms = (plat_time() - t_start) * 1000.0;
}

void render_present(render_ctx *R)
{
    if (!R || !R->tex_final) return;
    int ww = 0, wh = 0;
    plat_get_size(&ww, &wh);
    if (ww <= 0 || wh <= 0) { ww = R->w; wh = R->h; }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, ww, wh);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glUseProgram(R->prog[RS_PRESENT].id);
    glBindVertexArray(R->vao);
    glBindTextureUnit(0, R->tex_final);
    fullscreen();
    glUseProgram(0);
    glBindVertexArray(0);
}

/* ========================================================================================== picking === */
#define RN_PICK_IDS ((2 * 64 + 1) * (2 * 64 + 1))         /* the largest id box (RN_PICK_BOX at dpi 8) */

typedef struct { int x0, y0, bw, bh, px, gy, level; uint32_t gi, si; } pick_box;

/* Draw the id buffer of the box around (px, py) into fbo_pick (left bound, scissor on). False when nothing can be
   picked there (the state is then untouched). */
static bool pick_draw(render_ctx *R, const render_view *V, int px, int py, pick_box *q)
{
    if (!R || !V || !V->cam) return false;
    if (!R->fbo_hdr) render_begin(R, V->width > 0 ? V->width : 1280, V->height > 0 ? V->height : 720);
    if (!R->fbo_hdr || px < 0 || py < 0 || px >= R->w || py >= R->h) return false;
    if (!pick_target(R, R->w, R->h)) return false;

    begin_3d_state(R);
    float dpi = plat_dpi_scale();
    if (!(dpi > 0.25f && dpi < 8.0f)) dpi = 1.0f;
    frame_setup(R, V, RN_PICK_RADIUS * dpi);
    const universe *U = V->U;
    uint32_t ng = galaxies_update(R, V);
    int level = (int)V->level;
    uint32_t gi = V->gi, si = V->si;
    if (level >= VIEW_GALAXY && (!ng || gi >= ng)) level = VIEW_UNIVERSE;
    const galaxy *G = level >= VIEW_GALAXY ? &U->g[gi] : NULL;
    if (level == VIEW_SOLAR && (!G->solars || si >= G->n_solar)) level = VIEW_GALAXY;
    const solar *S = level == VIEW_SOLAR ? &G->solars[si] : NULL;

    int box = (int)ceilf(RN_PICK_BOX * dpi);
    int gy = R->h - 1 - py;                                /* GL rows start at the bottom */
    int x0 = px - box, y0 = gy - box, x1 = px + box, y1 = gy + box;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= R->w) x1 = R->w - 1;
    if (y1 >= R->h) y1 = R->h - 1;
    q->x0 = x0; q->y0 = y0; q->bw = x1 - x0 + 1; q->bh = y1 - y0 + 1;
    q->px = px; q->gy = gy; q->level = level; q->gi = gi; q->si = si;

    glBindFramebuffer(GL_FRAMEBUFFER, R->fbo_pick);
    glViewport(0, 0, R->w, R->h);
    glEnable(GL_SCISSOR_TEST);
    glScissor(x0, y0, q->bw, q->bh);
    glDepthMask(GL_TRUE);
    static const GLuint zero_u[4] = { 0, 0, 0, 0 };
    static const float zero1 = 0.0f;
    glClearNamedFramebufferuiv(R->fbo_pick, GL_COLOR, 0, zero_u);
    glClearNamedFramebufferfv(R->fbo_pick, GL_DEPTH, 0, &zero1);
    set_blend(BL_NONE);
    set_depth(true, true, GL_GREATER);

    if (ng && level != VIEW_SOLAR) draw_galaxies(R, ng, -1, 1.0f, 1.0f, G ? (int)gi : -1, true);
    if (G) {
        uint32_t n = stars_update(R, U, gi);
        draw_stars(R, G, n, S ? (int)si : -1, 1.0f, 0.0f, true);
    }
    if (S) {
        double spos[3];
        solar_world(G, S, spos);
        planet_cache *pc = planets_get(R, U, gi, si);
        float col[3] = { 1.0f, 1.0f, 1.0f };
        draw_sun(R, spos, sun_radius(S, pc), col, 0, 1.0f, (2u << 30) | si, true);
        if (pc) draw_planets(R, pc, spos, view_planet_scale(V), col, true);
    }
    return true;
}

/* back to the state the UI expects after a pick (end_3d_state, final target bound) */
static void pick_end(render_ctx *R)
{
    glDisable(GL_SCISSOR_TEST);
    gal_ring_fence(R);
    end_3d_state();
    if (R->fbo_final) {                                    /* keep the final target bound for the UI */
        glBindFramebuffer(GL_FRAMEBUFFER, R->fbo_final);
        glViewport(0, 0, R->w, R->h);
    }
}

/* the id nearest to the cursor, checked against the current data (an asynchronous result may arrive after the
   solar systems or planets changed) */
static void pick_resolve(const render_view *V, const pick_box *q, const GLuint *ids, pick_result *res)
{
    const universe *U = V->U;
    const uint32_t ng = U ? U->ng : 0u;
    const galaxy *G = (q->level >= VIEW_GALAXY && U && q->gi < ng) ? &U->g[q->gi] : NULL;
    const solar *S = (q->level == VIEW_SOLAR && G && G->solars && q->si < G->n_solar) ? &G->solars[q->si] : NULL;
    uint32_t best = 0;
    int best_d = 1 << 30;
    for (int y = 0; y < q->bh; y++)
        for (int x = 0; x < q->bw; x++) {
            uint32_t id = ids[y * q->bw + x];
            if (!id) continue;
            int dx = q->x0 + x - q->px, dy = q->y0 + y - q->gy, d2 = dx * dx + dy * dy;
            if (d2 < best_d) { best_d = d2; best = id; }
        }
    if (!best) return;
    uint32_t kind = ID_KIND(best), idx = ID_INDEX(best);
    if (kind == 1 && U && idx < ng) {
        res->kind = PICK_GALAXY;
        res->gi = idx;
        memcpy(res->world, U->g[idx].pos, sizeof res->world);
    } else if (kind == 2 && G && G->solars && idx < G->n_solar) {
        res->kind = PICK_SOLAR;
        res->gi = q->gi;
        res->si = idx;
        solar_world(G, &G->solars[idx], res->world);
    } else if (kind == 3 && S && S->pv && idx < S->chain.count) {
        res->kind = PICK_PLANET;
        res->gi = q->gi;
        res->si = q->si;
        res->planet = idx;
        solar_world(G, S, res->world);
        for (int i = 0; i < 3; i++) res->world[i] += (double)fin(S->pv[idx].pos[i], 0.0f);
    }
}

pick_result render_pick(render_ctx *R, const render_view *V, int px, int py)
{
    pick_result res;
    pick_box q;
    memset(&res, 0, sizeof res);
    res.kind = PICK_NONE;
    if (!R) return res;
    render_stats saved_stats = R->stats;                   /* picking must not disturb the scene statistics */
    if (!pick_draw(R, V, px, py, &q)) return res;

    /* read the box back (this waits for the GPU) and take the id nearest to the cursor */
    GLuint ids[RN_PICK_IDS];
    if ((size_t)q.bw * (size_t)q.bh <= sizeof ids / sizeof ids[0]) {
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(q.x0, q.y0, q.bw, q.bh, GL_RED_INTEGER, GL_UNSIGNED_INT, ids);
        pick_resolve(V, &q, ids, &res);
    }
    if (res.kind == PICK_NONE) {                           /* a point along the ray, at the focus distance */
        const universe *U = V->U;
        const galaxy *G = q.level >= VIEW_GALAXY ? &U->g[q.gi] : NULL;
        const solar *S = (q.level == VIEW_SOLAR && G) ? &G->solars[q.si] : NULL;
        double org[3], dir[3], dist = 1.0;
        camera_ray(V->cam, px, py, R->w, R->h, org, dir);
        if (S) { double p[3]; solar_world(G, S, p); dist = sqrt((p[0] - org[0]) * (p[0] - org[0]) + (p[1] - org[1]) * (p[1] - org[1]) + (p[2] - org[2]) * (p[2] - org[2])); }
        else if (G) dist = sqrt((G->pos[0] - org[0]) * (G->pos[0] - org[0]) + (G->pos[1] - org[1]) * (G->pos[1] - org[1]) + (G->pos[2] - org[2]) * (G->pos[2] - org[2]));
        else if (U) dist = U->radius > 0.0 ? U->radius : 1.0;
        for (int i = 0; i < 3; i++) res.world[i] = org[i] + dir[i] * dist;
    }
    pick_end(R);
    R->stats = saved_stats;
    return res;
}

bool render_pick_request(render_ctx *R, const render_view *V, int px, int py)
{
    pick_box q;
    if (!R || R->pick_fence) return false;                 /* one request at a time */
    if (!R->pick_pbo) {
        glCreateBuffers(1, &R->pick_pbo);
        if (!R->pick_pbo) return false;
        glNamedBufferData(R->pick_pbo, (GLsizeiptr)(sizeof(GLuint) * RN_PICK_IDS), NULL, GL_STREAM_READ);
    }
    render_stats saved_stats = R->stats;
    if (!pick_draw(R, V, px, py, &q)) return false;
    if ((size_t)q.bw * (size_t)q.bh > RN_PICK_IDS) {
        pick_end(R);
        R->stats = saved_stats;
        return false;
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, R->pick_pbo);
    glReadPixels(q.x0, q.y0, q.bw, q.bh, GL_RED_INTEGER, GL_UNSIGNED_INT, (void *)0);   /* into the buffer: no wait */
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    R->pick_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();                                             /* the fence must reach the GPU to ever signal */
    R->pick_q.x0 = q.x0; R->pick_q.y0 = q.y0; R->pick_q.bw = q.bw; R->pick_q.bh = q.bh;
    R->pick_q.px = q.px; R->pick_q.gy = q.gy; R->pick_q.level = q.level; R->pick_q.gi = q.gi; R->pick_q.si = q.si;
    R->pick_q.layout_ver = V->U ? V->U->layout_version : 0u;
    pick_end(R);
    R->stats = saved_stats;
    return true;
}

int render_pick_poll(render_ctx *R, const render_view *V, pick_result *out)
{
    GLenum st;
    pick_box q;
    if (!R || !R->pick_fence) return 0;
    st = glClientWaitSync(R->pick_fence, 0, 0);            /* only asks: never waits */
    if (st != GL_ALREADY_SIGNALED && st != GL_CONDITION_SATISFIED) return st == GL_WAIT_FAILED ? -1 : 0;
    glDeleteSync(R->pick_fence);
    R->pick_fence = 0;
    q.x0 = R->pick_q.x0; q.y0 = R->pick_q.y0; q.bw = R->pick_q.bw; q.bh = R->pick_q.bh;
    q.px = R->pick_q.px; q.gy = R->pick_q.gy; q.level = R->pick_q.level; q.gi = R->pick_q.gi; q.si = R->pick_q.si;
    if (!V || !out || (int)V->level != q.level || (q.level >= VIEW_GALAXY && V->gi != q.gi) ||
        (q.level == VIEW_SOLAR && V->si != q.si) || (V->U ? V->U->layout_version : 0u) != R->pick_q.layout_ver)
        return -1;                                         /* the view or the galaxy layout changed meanwhile: stale */
    {
        GLuint ids[RN_PICK_IDS];
        memset(out, 0, sizeof *out);
        out->kind = PICK_NONE;
        glGetNamedBufferSubData(R->pick_pbo, 0, (GLsizeiptr)(sizeof(GLuint) * (size_t)q.bw * (size_t)q.bh), ids);
        pick_resolve(V, &q, ids, out);
    }
    return 1;
}

/* ===================================================================================== misc public === */
void render_set_label_measure(render_ctx *R, render_measure_fn fn, void *user)
{
    if (!R) return;
    R->lab_measure = fn;
    R->lab_measure_user = user;
}

void render_set_label_avoid(render_ctx *R, const float (*rects)[4], int n)
{
    if (!R) return;
    R->navoid = 0;
    for (int i = 0; rects && i < n && R->navoid < RN_MAX_AVOID; i++) {
        const float *q = rects[i];
        if (!(q[2] > 0.0f) || !(q[3] > 0.0f) || !isfinite(q[0]) || !isfinite(q[1])) continue;
        memcpy(R->avoid[R->navoid++], q, 4 * sizeof(float));
    }
}

size_t render_labels(const render_ctx *R, const render_label **out)
{
    if (out) *out = R ? R->labels : NULL;
    return R ? R->nlabels : 0;
}

int render_capture(render_ctx *R, uint8_t **out_rgb, int *out_w, int *out_h)
{
    if (out_rgb) *out_rgb = NULL;
    if (!R || !R->tex_final || !out_rgb || R->w <= 0 || R->h <= 0) return -1;
    size_t n = (size_t)R->w * (size_t)R->h * 4;
    uint8_t *rgba = (uint8_t *)malloc(n);
    uint8_t *rgb = (uint8_t *)malloc((size_t)R->w * (size_t)R->h * 3);
    if (!rgba || !rgb) { free(rgba); free(rgb); return -2; }
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glGetTextureImage(R->tex_final, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)n, rgba);
    for (int y = 0; y < R->h; y++) {                        /* GL rows are bottom-up; PNG rows top-down */
        const uint8_t *s = rgba + (size_t)(R->h - 1 - y) * (size_t)R->w * 4;
        uint8_t *d = rgb + (size_t)y * (size_t)R->w * 3;
        for (int x = 0; x < R->w; x++) {
            d[x * 3 + 0] = s[x * 4 + 0];
            d[x * 3 + 1] = s[x * 4 + 1];
            d[x * 3 + 2] = s[x * 4 + 2];
        }
    }
    free(rgba);
    render_png_prepare();                                   /* render_png_encode may run on another thread */
    *out_rgb = rgb;
    if (out_w) *out_w = R->w;
    if (out_h) *out_h = R->h;
    return 0;
}

int render_png_encode(const char *path, const uint8_t *rgb, int w, int h)
{
    if (!path || !rgb || w <= 0 || h <= 0) return -1;
    return render_png_write_rgb(path, rgb, w, h, (size_t)w * 3);
}

int render_save_png(render_ctx *R, const char *path)
{
    uint8_t *rgb = NULL;
    int w = 0, h = 0, rc;
    if (!path) return -1;
    rc = render_capture(R, &rgb, &w, &h);
    if (rc != 0) return rc;
    rc = render_png_encode(path, rgb, w, h);
    free(rgb);
    return rc;
}

void render_get_stats(const render_ctx *R, render_stats *out)
{
    if (!out) return;
    if (!R) { memset(out, 0, sizeof *out); return; }
    *out = R->stats;
}

void render_forget(render_ctx *R, uint32_t gi, uint32_t si)
{
    if (!R) return;
    for (int i = 0; i < RN_PLANET_SLOTS; i++) {
        planet_cache *e = &R->pc[i];
        if (e->used && e->gi == gi && (si == UINT32_MAX || e->si == si)) {
            if (R->word_pc == e) { R->word_pc = NULL; R->word_hash = 0; }
            planet_cache_free(e);
        }
    }
    if (R->star_gi == gi && si == UINT32_MAX) R->star_valid = false;
}
