/* app_core.c - frame loop, views, camera flights, picking, selection, job watches, music and toasts of the
 * Multi-Galois Field Explorer (app.h; docs/APP.md sections 1, 2 and 5). Owner: app-core.
 *
 * FRAME (app_frame)
 *   time (real seconds, or exactly 1/60 s per frame in hidden script runs so animations and flights are
 *   reproducible) -> input copy (+ keys simulated by the script) -> universe_poll + job watches (music, toasts,
 *   re-framing, pending opens) -> ui_begin_frame (CPU only: decides from this frame's pointer what is under the
 *   mouse and who owns a new press) -> camera_update with ui_wants_*, the app's own flights, the camera kept
 *   outside planets and the star, near_dist for the next frame -> render_scene -> hover pick (at most every 40 ms,
 *   only when the mouse or the view moved, never while the UI wants the mouse; asynchronous: the result of a request
 *   arrives a frame or so later, so the frame never waits for the GPU) -> panels (title screen:
 *   panels_title only; otherwise labels, hud, left, inspector, search, settings, modals, help) -> keyboard and mouse
 *   actions (after the panels, so a key the UI consumed this frame - Esc in a field or dialog - is not reused) ->
 *   ui_end_frame -> queued screenshot -> script step -> render_present (skipped in hidden mode) -> plat_swap.
 *   The scene is drawn before the panels so the world labels of render_labels() belong to this frame's camera.
 *   No heap allocation per frame: fixed arrays for the job watches; the planet distance scan is throttled.
 *
 * CAMERA
 *   Flights are done here (not with camera_fly_to) so that a galaxy or a solar system is approached from above
 *   its disk / orbit plane instead of edge-on: the distance to the target follows the geometric profile
 *   d0^(1-e) d1^e (a steady zoom over many orders of magnitude), the direction from the target swings from where
 *   the camera is to the approach direction in the second part of the flight, and the view turns toward the
 *   target in the first 60 %. Movement keys, a look/orbit drag or an orbit zoom cancel a flight.
 *   Distances: galaxy 2.2 x radius (37 degrees off its disk normal), solar system 2.5 x orbit_extent (35 degrees
 *   off the orbit normal, measured from the planet layout), planet 8 x its radius (on the lit side, never inside
 *   or next to another planet). The overview depends on the galaxy layout (overview_dist): CLUSTERS frames the core
 *   of extension-field clusters (1.45 x its radius, slightly above), the WHEEL the whole disk of rays (2.15 x its
 *   radius, 55 degrees above it). A layout switch (app_set_layout) never blocks a frame: cached positions are swapped
 *   in at once, otherwise a pool task places the galaxies and universe_poll installs them a few frames later (seconds
 *   in a universe of a million galaxies, with a toast and the progress bar). At install time the camera flies to the
 *   new overview at the universe level, and otherwise moves, with a flight's target, with the focused galaxy, so that
 *   galaxy, its stars and its planets keep their place on screen (the other galaxies move).
 *   Backspace from a galaxy to the universe pulls back 10 galaxy radii (at least 3,000 units) along the view axis, or
 *   turned toward the overview direction when that spot lies next to another galaxy (pullback_dir).
 *   near_dist = distance to the nearest galaxy surface (at least 5 % of its radius), star of the focused galaxy,
 *   central star or planet surface; after every move the camera is pushed out of a planet or the central star.
 *
 * SELECTION: left click selects (galaxy / star / planet), double-click opens (galaxy, solar system) or flies to a
 *   planet; the selection is the orbit target of the right-drag (camera.has_target).
 *
 * JOB WATCHES: opening a galaxy or a solar system registers a watch; after universe_poll a finished solar system
 *   plays ring / blocked (+ discovery for a notable word insight), shows up to 3 NOTABLE / STRIKING insights as
 *   toasts and re-frames the view to its orbit extent; a finished galaxy shows its summary. Memory: when more than
 *   8 solar systems or 2,000,000 planets are loaded, universe_trim keeps only the focused one (render_forget for
 *   the released ones); when the galaxies other than the focused one list more than 16,384 solar systems, the
 *   listings of those not opened lately are released (universe_release_listings, rebuilt without computing on the
 *   next open). F12 screenshots are encoded on a pool task (shots_poll toasts when they are written). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#include "app.h"
#include "app_panels_int.h"           /* pn_count / pn_secs: numbers formatted exactly as the panels show them */

#define AC_PI          3.14159265358979323846
#define AC_PITCH_LIM   (AC_PI * 0.5 - 2e-3)
#define AC_MAX_WATCH   64
#define AC_PICK_DT     0.040
#define AC_TRIM_SOLARS 8u
#define AC_TRIM_PLANETS 2000000ull

enum { W_OPEN = 1, W_EXTEND = 2 };

typedef struct {
    uint32_t gi, si;
    int      kind;
    uint32_t vis0, listver0, back0;
    char     err0[40];
} solar_watch;

typedef struct { uint32_t gi; galaxy_state last; } galaxy_watch;

typedef struct {
    bool   active;
    double t, dur;
    double target[3];
    double d0, d1;
    double dir0[3], dir1[3];     /* unit vectors from the target to the camera (start / end) */
    double f0[3];                /* view direction at the start */
    double lift_n[3], lift_amp;  /* arc over the solar system: + lift_n * lift_amp * sin(pi e) (0 = straight path) */
    bool   free_view;            /* end with the target at the centre of the free view below the seed panel, not of the
                                    window (a solar system: the panel covered its start planet at 1280 x 720) */
} app_flight;

struct app_core {
    double   last_real;          /* plat_time() of the previous frame */
    render_view view;            /* the view of this frame (picking uses the same one) */
    bool     view_valid;
    /* hover picking */
    double   pick_t;
    int      pick_mx, pick_my;
    uint32_t pick_key;
    double   pick_cam[4];
    /* camera */
    app_flight fl;
    bool     reframe_solar;      /* frame the focused solar system again when its computation finishes */
    /* planet distance scan (throttled) */
    struct {
        bool valid;
        uint32_t gi, si, vis, count;
        const planet_vis *pv;
        float scale;
        double pos[3], near_d, min_star;
        uint32_t nearest;
        uint64_t frame;
    } ps;
    /* orbit normal of a solar system (cache) */
    struct { bool valid; uint32_t gi, si, vis, count; const planet_vis *pv; double n[3]; } on;
    /* job watches */
    solar_watch  sw[AC_MAX_WATCH];
    int          nsw;
    galaxy_watch gw[AC_MAX_WATCH];
    int          ngw;
    /* a solar system to open once its galaxy is listed */
    bool     pend_active, pend_by_index;
    uint32_t pend_gi, pend_si;
    char     pend_label[96];
    /* keys simulated for the next frame */
    int      sim_vk[8];
    int      nsim;
    bool     sim_ctrl, sim_shift, sim_alt;
    /* simulated mouse (test tooling): stage 3 = move there, 2 = left press (double click if sim_dbl), 1 = release there */
    int      sim_mx, sim_my, sim_mouse;
    bool     sim_dbl;
    /* a pointer held at a pixel (test tooling, app_mouse_hold): hover picking also works in hidden runs */
    bool     sim_hold;
    int      hold_mx, hold_my;
    /* toasts: the tag of the solar system on screen (0 none); a change fades the toasts of the others */
    uint32_t ctx_tag;
    /* the explosion's summary toast waits for the reveal of the HUD (APP.md 1.2: nothing pops in on frame one) */
    char     pend_toast[240];
    int      pend_toast_kind;
    /* the audio device as last seen (audio_watch, leftovers): plat_audio_state, its opens and last error */
    int      audio_state, audio_err;
    uint32_t audio_opens;
    /* a galaxy whose open waits for the estimate's throughput measurement (universe_estimate_prepare, a task) */
    bool     est_wait;
    uint32_t est_wait_gi;
    bool     async_est;          /* script 'set asyncest 1': scripted runs take the interactive task path too */
    /* F12 screenshots being encoded on the pool (crit-perf-08: 0.1-0.9 s on the main thread before) */
    struct shot_job *shots[4];
    /* L was down in the previous frame: the layout switch reacts to the press, not to the keyboard's auto-repeat */
    bool     l_down_prev;
    /* a galaxy-layout switch placed by a pool task (universe_request_layout, layout review): its target, when it was
       asked for (real time), the layout_version then, and whether the "placing" toast is up; lay_focus: the focused
       galaxy's position just before this frame's universe_poll (an install there moves the camera with it) */
    bool     lay_wait, lay_toasted, lay_focus_ok;
    galaxy_layout lay_target;
    double   lay_t0;
    uint32_t lay_ver0, lay_focus_gi;
    double   lay_focus[3];
    /* frame-time statistics for the script command 'framestat' (real time between frame starts); 'framelog n' prints
       the next n frame durations */
    uint64_t fs_n, fs_over, fs_max_frame;
    double   fs_max, fs_sum;
    uint32_t framelog_left;
    /* the row editor (design B5): the selected planet's round kept over a row change (solar_finished places it in the
       new chain), an estimate wait for an in-place recompute, text typed by a script ('type': one code point per frame),
       the cached draft preview */
    bool     row_keep_planet;
    int64_t  row_round;
    bool     est_wait_in_place;
    int      est_wait_mode;      /* AC_RECOMPUTE_ASK or _QUIET: how the in-place recompute continues after the measurement */
    uint32_t sim_text[64];
    int      nsim_text;
    app_row_info rp;
    bool     rp_valid;
};

#define AC_ROW_DEBOUNCE   0.7      /* s without a keystroke before a pending draft applies by itself (design F) */
#define AC_ROW_TAG        6u       /* toast tag of "Row applied" (even: never a solar tag) */
#define AC_AUDIO_TAG      10u      /* toast tag of the audio device's state (connected / lost / none): a new one replaces it */
#define AC_VIS_CORE_SHARE 0.25     /* the overview keeps the core view while a quarter of its extension fields hold the row */

/* one screenshot: captured on the main thread, encoded and written by a pool task */
typedef struct shot_job {
    gfx_task *task;
    uint8_t  *rgb;
    int       w, h, rc;
    char      path[600];
} shot_job;

/* ============================================================================================ helpers === */
static double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
static double v3_dot(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static double v3_len(const double a[3]) { return sqrt(v3_dot(a, a)); }
static void   v3_sub(double o[3], const double a[3], const double b[3])
{
    o[0] = a[0] - b[0];
    o[1] = a[1] - b[1];
    o[2] = a[2] - b[2];
}
static double v3_dist(const double a[3], const double b[3])
{
    double d[3];
    v3_sub(d, a, b);
    return v3_len(d);
}
static void v3_cross(double o[3], const double a[3], const double b[3])
{
    double t[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
    memcpy(o, t, sizeof t);
}
static bool v3_normalize(double a[3])
{
    double l = v3_len(a);
    if (!(l > 1e-300) || !isfinite(l)) return false;
    a[0] /= l;
    a[1] /= l;
    a[2] /= l;
    return true;
}
static void v3_any_perp(const double n[3], double out[3])
{
    double a[3] = { 0.0, 1.0, 0.0 };
    if (fabs(n[1]) > 0.9) { a[0] = 1.0; a[1] = 0.0; }
    v3_cross(out, n, a);
    if (!v3_normalize(out)) { out[0] = 1.0; out[1] = 0.0; out[2] = 0.0; }
}
/* spherical interpolation of unit vectors (opposite vectors turn about an arbitrary perpendicular axis) */
static void v3_slerp(const double a[3], const double b[3], double t, double out[3])
{
    double d = clampd(v3_dot(a, b), -1.0, 1.0);
    if (d > 0.9999) {
        for (int i = 0; i < 3; i++) out[i] = a[i] + (b[i] - a[i]) * t;
        if (!v3_normalize(out)) memcpy(out, a, 3 * sizeof(double));
        return;
    }
    if (d < -0.9999) {
        double p[3], th = t * AC_PI;
        v3_any_perp(a, p);
        for (int i = 0; i < 3; i++) out[i] = a[i] * cos(th) + p[i] * sin(th);
        return;
    }
    double th = acos(d), s = sin(th), wa = sin((1.0 - t) * th) / s, wb = sin(t * th) / s;
    for (int i = 0; i < 3; i++) out[i] = a[i] * wa + b[i] * wb;
    if (!v3_normalize(out)) memcpy(out, b, 3 * sizeof(double));
}
static double ease3(double s)
{
    if (s <= 0.0) return 0.0;
    if (s >= 1.0) return 1.0;
    if (s < 0.5) return 4.0 * s * s * s;
    double t = -2.0 * s + 2.0;
    return 1.0 - t * t * t * 0.5;
}
/* yaw/pitch that look along f (camera.c convention: forward = (-sin y cos p, sin p, -cos y cos p)) */
static void dir_angles(const double f[3], double cur_yaw, double *yaw, double *pitch)
{
    double h = sqrt(f[0] * f[0] + f[2] * f[2]);
    *yaw = h > 1e-9 ? atan2(-f[0], -f[2]) : cur_yaw;
    *pitch = clampd(atan2(f[1], h), -AC_PITCH_LIM, AC_PITCH_LIM);
}

static void fmt_u64(uint64_t v, char *buf, size_t n)
{
    char d[32], t[48];
    int nd = snprintf(d, sizeof d, "%llu", (unsigned long long)v), o = 0;
    for (int i = 0; i < nd; i++) {
        if (i > 0 && (nd - i) % 3 == 0) t[o++] = ',';
        t[o++] = d[i];
    }
    t[o] = '\0';
    snprintf(buf, n, "%s", t);
}

static bool have_u(const app *A) { return A && A->have_universe && A->U.g && A->U.ng > 0; }
static galaxy *gal(app *A, uint32_t gi) { return have_u(A) && gi < A->U.ng ? &A->U.g[gi] : NULL; }
static const galaxy *gal_c(const app *A, uint32_t gi) { return have_u(A) && gi < A->U.ng ? &A->U.g[gi] : NULL; }
static solar *sol(app *A, uint32_t gi, uint32_t si)
{
    galaxy *g = gal(A, gi);
    return (g && g->solars && si < g->n_solar) ? &g->solars[si] : NULL;
}
static float pscale(const app *A) { return (A->planet_scale > 0.0f && isfinite(A->planet_scale)) ? A->planet_scale : 1.0f; }
static bool solar_ready(const solar *s) { return s && s->state == SS_READY && s->pv && s->chain.count > 0; }

/* ---- messages: status line, toasts, and stdout/stderr in script mode ---- */
enum { MSG_INFO = 0, MSG_GOOD, MSG_WARN, MSG_ERROR, MSG_GOLD };
static uint32_t msg_color(int kind)
{
    switch (kind) {
    case MSG_GOOD: return UI_COL_GOOD;
    case MSG_WARN: return UI_COL_WARN;
    case MSG_ERROR: return UI_COL_BAD;
    case MSG_GOLD: return UI_COL_GOLD;
    default: return UI_COL_ACCENT;
    }
}
static void vmsg(app *A, int kind, bool toast, uint32_t tag, const char *fmt, va_list ap)
{
    char buf[400];
    vsnprintf(buf, sizeof buf, fmt, ap);
    snprintf(A->status_line, sizeof A->status_line, "%s", buf);
    if (toast && A->ui) ui_toast_tagged(A->ui, buf, msg_color(kind), kind >= MSG_WARN ? 6.0f : 5.0f, tag);
    if (A->script || A->hidden) {
        FILE *f = kind == MSG_ERROR ? stderr : stdout;
        fprintf(f, "[app] %s%s\n", kind == MSG_ERROR ? "error: " : "", buf);
        fflush(f);
    }
}
static void toast(app *A, int kind, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vmsg(A, kind, true, 0, fmt, ap);
    va_end(ap);
}
/* a toast that belongs to one view - a solar system (solar_tag) or the overview (AC_UNIVERSE_TAG); 0 = untagged - and
   fades when the view leaves it */
static void toast_tag(app *A, int kind, uint32_t tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vmsg(A, kind, true, tag, fmt, ap);
    va_end(ap);
}
static void status(app *A, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vmsg(A, MSG_INFO, false, 0, fmt, ap);
    va_end(ap);
}
static void trace(app *A, const char *fmt, ...)       /* stdout only, script / hidden runs */
{
    if (!(A->script || A->hidden)) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("[app] ", stdout);
    vfprintf(stdout, fmt, ap);
    fputc('\n', stdout);
    fflush(stdout);
    va_end(ap);
}

static void music(app *A, synth_event_kind k, float strength)
{
    if (A->S) synth_event(A->S, k, strength);
}

/* the audio device as the audio thread reports it (plat_audio_state; the thread opens it, retries every 2 s while there
   is none and reopens one that went away): every change goes to the status line - a toast for a device lost or connected
   again - and, in script runs, to stdout (leftovers) */
static void audio_watch(app *A)
{
    struct app_core *C = A->core;
    uint32_t opens = 0;
    int err = 0, st;
    if (!A->audio_ok || !C) return;
    st = plat_audio_state(&opens, &err);
    if (st == C->audio_state && opens == C->audio_opens && err == C->audio_err) return;
    /* the three device toasts share one tag: a new state replaces the old one ("connected" and "lost" never stand
       together; the Music button shows the state as well) */
    if (st == PLAT_AUDIO_PLAYING && opens != C->audio_opens) {
        const bool muted = A->S && synth_muted(A->S);
        if (opens > 1 || C->audio_err != 0) {
            if (A->ui) ui_toast_expire_tag(A->ui, AC_AUDIO_TAG);
            toast_tag(A, MSG_GOOD, AC_AUDIO_TAG, "Audio device connected: the music %s", muted ? "is muted (M plays it)" : "fades in");
        } else
            trace(A, "audio: playing (open %u)", opens);
    } else if (st == PLAT_AUDIO_WAITING && err != 0 && err != C->audio_err) {
        if (err == PLAT_AUDIO_ERR_LOST || opens == 0) {
            if (A->ui) ui_toast_expire_tag(A->ui, AC_AUDIO_TAG);
            if (err == PLAT_AUDIO_ERR_LOST)
                toast_tag(A, MSG_WARN, AC_AUDIO_TAG, "Audio device lost: the music starts again when one is connected");
            else
                toast_tag(A, MSG_WARN, AC_AUDIO_TAG, "No audio device: the music starts when one is connected");
        } else
            trace(A, "audio: still no device (error %d)", err);
    }
    trace(A, "audio: state %s, opens %u, last error %d (frame %llu, real %.2f s)", st == PLAT_AUDIO_PLAYING ? "playing" :
          st == PLAT_AUDIO_WAITING ? "waiting for a device" : "off", opens, err, (unsigned long long)A->frame, plat_time());
    C->audio_state = st;
    C->audio_opens = opens;
    C->audio_err = err;
}

/* mood from the numerology of the input (interpretive): root 36 + 2 x digital root, scale = Pythagorean root mod 5 */
static void music_mood(app *A, float intensity)
{
    if (!A->S || !have_u(A)) return;
    const numerology_values *N = &A->U.numer;
    int root = 36 + 2 * (int)numerology_digital_root(N->simple);
    int scale = (int)(N->root_pyth % 5u);
    synth_set_mood(A->S, root, scale, intensity);
}

/* FNV-1a of a text (the music seed of a row) */
static uint64_t text_hash(const char *s)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) h = (h ^ *p) * 0x100000001B3ull;
    return h;
}

/* the music seed of a solar system: its own (p, k, IRR) mixed with the applied row (design F23: a row change keeps the
   solar system's character and still changes it) */
static uint64_t solar_seed(const app *A, const galaxy *g, const solar *s)
{
    uint64_t h = 0x9E3779B97F4A7C15ull ^ ((uint64_t)g->p << 20) ^ g->k;
    for (uint32_t i = 0; i <= g->k && i <= GF_MAX_K && s->irr; i++) h = (h ^ s->irr[i]) * 0x100000001B3ull;
    return h ^ (text_hash(A->U.input) * 0x9E3779B97F4A7C15ull);
}

/* the applied row's encoding as the UI names it: "auto: numbers", "UTF-16 units", ... */
static void enc_text(const app *A, char *buf, size_t n)
{
    if (A->U.sym.requested == ENC_AUTO) snprintf(buf, n, "auto: %s", enc_label(A->U.sym.kind));
    else snprintf(buf, n, "%s", enc_label(A->U.sym.kind));
}

/* ======================================================================================= geometry === */
static void galaxy_normal(const galaxy *g, double n[3])
{
    /* render.c disk convention: U = (cos t1, 0, -sin t1), V = (cos t0 sin t1, -sin t0, cos t0 cos t1), N = V x U */
    double t0 = isfinite(g->tilt[0]) ? (double)g->tilt[0] : 0.0, t1 = isfinite(g->tilt[1]) ? (double)g->tilt[1] : 0.0;
    n[0] = sin(t0) * sin(t1);
    n[1] = cos(t0);
    n[2] = sin(t0) * cos(t1);
}

/* normal of the planet layout (sum of cross products of positions along the chain), cached */
static bool solar_normal(app *A, uint32_t gi, uint32_t si, double n[3])
{
    struct app_core *C = A->core;
    const solar *s = sol(A, gi, si);
    if (!solar_ready(s) || s->chain.count < 3) return false;
    if (C->on.valid && C->on.gi == gi && C->on.si == si && C->on.vis == s->vis_version && C->on.pv == s->pv &&
        C->on.count == s->chain.count) {
        memcpy(n, C->on.n, sizeof C->on.n);
        return true;
    }
    uint32_t cnt = s->chain.count, step = cnt / 1024u;
    if (step < 1u) step = 1u;
    double acc[3] = { 0.0, 0.0, 0.0 };
    for (uint32_t i = 0; i + step < cnt; i += step) {
        double a[3] = { s->pv[i].pos[0], s->pv[i].pos[1], s->pv[i].pos[2] };
        double b[3] = { s->pv[i + step].pos[0], s->pv[i + step].pos[1], s->pv[i + step].pos[2] };
        double c[3];
        v3_cross(c, a, b);
        for (int k = 0; k < 3; k++) acc[k] += c[k];
    }
    if (!v3_normalize(acc)) return false;
    C->on.valid = true;
    C->on.gi = gi;
    C->on.si = si;
    C->on.vis = s->vis_version;
    C->on.pv = s->pv;
    C->on.count = cnt;
    memcpy(C->on.n, acc, sizeof acc);
    memcpy(n, acc, sizeof acc);
    return true;
}

/* direction (unit, from the centre) that looks at a disk with normal n from the camera's side,
 * kn : kp = normal : in-plane share */
static void approach_dir(const double cam_off[3], const double n[3], double kn, double kp, double out[3])
{
    double dn = v3_dot(cam_off, n), side = dn >= 0.0 ? 1.0 : -1.0, ip[3];
    for (int i = 0; i < 3; i++) ip[i] = cam_off[i] - dn * n[i];
    if (!v3_normalize(ip)) v3_any_perp(n, ip);
    for (int i = 0; i < 3; i++) out[i] = kn * side * n[i] + kp * ip[i];
    if (!v3_normalize(out)) memcpy(out, n, 3 * sizeof(double));
}

static uint32_t planets_of_summary(const solar *s)
{
    if (!s->summary_valid) return 0;
    switch ((chain_status)s->summary.status) {
    case CH_LOOP: return s->summary.loop_len;
    case CH_BLOCKED: case CH_BLOCKED_ZERO: case CH_CAPPED:
        return s->summary.rounds == UINT32_MAX ? UINT32_MAX : s->summary.rounds + 1u;
    default: return 0;
    }
}

/* the distance that frames a solar system: 2.5 x orbit_extent (estimated from the summary before it is computed:
 * the layout of universe_jobs.c puts planets 0.2 apart on a coil / spiral, extent ~ 0.09 / 0.115 sqrt(count)) */
static double solar_frame_dist(const solar *s)
{
    if (solar_ready(s) && s->orbit_extent > 0.0f && isfinite(s->orbit_extent)) return 2.5 * (double)s->orbit_extent;
    uint32_t n = planets_of_summary(s);
    double ext = 3.0;
    if (n) {
        if (s->summary.status == (uint32_t)CH_LOOP && n < 400u) ext = fmax(0.5, 0.2 * (double)n / (2.0 * AC_PI));  /* circle */
        else ext = 0.5 + (s->summary.status == (uint32_t)CH_LOOP ? 0.09 : 0.115) * sqrt((double)n);
    }
    return 2.5 * ext;
}

/* central star radius as the renderer draws it (render.c sun_radius) */
static double sun_radius(const app *A, const solar *s)
{
    double ext = (s->orbit_extent > 0.0f && isfinite(s->orbit_extent)) ? (double)s->orbit_extent : 1.0;
    double r = 0.045 * ext;
    const struct app_core *C = A->core;
    if (solar_ready(s) && C->ps.valid && C->ps.pv == s->pv && C->ps.min_star > 0.0 && C->ps.min_star < 1e30)
        r = fmin(r, 0.3 * C->ps.min_star);
    return r > 1e-6 ? r : 1e-6;
}

/* ========================================================================================= flights === */
/* an active flight to the same target gets a new end distance / approach direction without restarting: the
 * current distance stays continuous (d0 is solved from ln d = (1-e) ln d0 + e ln d1 at the current e), the
 * direction is only replaced while the swing has not started yet. False when there is nothing to retarget. */
static bool retarget(app *A, const double target[3], double dist, const double *dir1)
{
    app_flight *F = &A->core->fl;
    if (!F->active || !(dist > 0.0) || !isfinite(dist)) return false;
    double tol = 1e-9 * fmax(1.0, v3_len(target));
    if (v3_dist(F->target, target) > tol) return false;
    double s = F->dur > 0.0 ? F->t / F->dur : 1.0;
    double e = ease3(s);
    if (e > 0.9) return false;                                /* nearly there: a short new flight is smoother */
    double d_now = F->d0 * pow(F->d1 / F->d0, e);
    double ln_d0 = (log(d_now) - e * log(dist)) / (1.0 - e);
    if (!isfinite(ln_d0)) return false;
    F->d0 = exp(ln_d0);
    F->d1 = dist;
    if (dir1 && s < 0.3) {
        double d[3] = { dir1[0], dir1[1], dir1[2] };
        if (v3_normalize(d)) memcpy(F->dir1, d, sizeof d);
    }
    return true;
}

/* camera position of the flight at time fraction s, without the lift */
static void flight_base_pos(const app_flight *F, double s, double out[3])
{
    const double e = ease3(s), d = F->d0 * pow(F->d1 / F->d0, e);   /* geometric: a steady zoom */
    double dir[3];
    v3_slerp(F->dir0, F->dir1, ease3(clampd((s - 0.3) / 0.7, 0.0, 1.0)), dir);
    for (int i = 0; i < 3; i++) out[i] = F->target[i] + dir[i] * d;
}

static bool solar_normal(app *A, uint32_t gi, uint32_t si, double n[3]);

/* Inside a solar system the straight path from one planet to another can cross the central star (planet 2 -> 700
 * of a 1,380-planet ring: 94 % of a frame white, the camera pressed against the star). When the path comes nearer to
 * the star than the clearance (3 star radii, or most of the hole inside the innermost orbit), it is lifted along the
 * orbit normal on the camera's side: + n A sin(pi e), zero at both ends, A at least a third of the hop. */
static void flight_plan_lift(app *A, app_flight *F)
{
    struct app_core *C = A->core;
    F->lift_amp = 0.0;
    if (A->level != VIEW_SOLAR) return;
    const solar *s = sol(A, A->gi, A->si);
    if (!solar_ready(s)) return;
    double star[3], n[3], p[3], end[3];
    universe_solar_pos(&A->U, A->gi, A->si, star);
    double clear = 3.0 * sun_radius(A, s);
    if (C->ps.valid && C->ps.pv == s->pv && C->ps.min_star > 0.0 && C->ps.min_star < 1e30)
        clear = fmax(clear, 0.75 * C->ps.min_star);
    if (v3_dist(F->target, star) < 1.2 * clear) return;     /* the star itself (or something next to it) is the target */
    double dmin = 1e300, smin = 0.5;
    for (int i = 1; i < 48; i++) {
        const double t = (double)i / 48.0;
        flight_base_pos(F, t, p);
        const double d = v3_dist(p, star);
        if (d < dmin) { dmin = d; smin = t; }
    }
    if (dmin >= clear) return;
    if (!solar_normal(A, A->gi, A->si, n)) galaxy_normal(gal(A, A->gi), n);
    {
        double rel[3], side;
        v3_sub(rel, A->cam.pos, star);
        side = v3_dot(rel, n);
        if (fabs(side) < 1e-9 * fmax(1.0, v3_len(rel))) side = v3_dot(F->dir1, n);   /* in the plane: the approach side */
        if (side < 0.0) for (int i = 0; i < 3; i++) n[i] = -n[i];
    }
    flight_base_pos(F, 1.0, end);
    {
        const double chord = v3_dist(A->cam.pos, end), se = sin(AC_PI * ease3(smin));
        const double need = 1.25 * (clear - dmin) / fmax(se, 0.3);
        F->lift_amp = fmax(0.35 * chord, need);
        memcpy(F->lift_n, n, sizeof F->lift_n);
    }
}

static void fly(app *A, const double target[3], double dist, const double *dir1, double dur)
{
    struct app_core *C = A->core;
    app_flight *F = &C->fl;
    if (!(dur > 0.0) && retarget(A, target, dist, dir1)) return;
    double off[3];
    v3_sub(off, A->cam.pos, target);
    double d0 = v3_len(off), dir0[3];
    if (d0 > 1e-12 && isfinite(d0)) {
        for (int i = 0; i < 3; i++) dir0[i] = off[i] / d0;
    } else {
        double f[3];
        camera_forward(&A->cam, f);
        for (int i = 0; i < 3; i++) dir0[i] = -f[i];
        d0 = dist > 0.0 ? dist : 1.0;
    }
    if (!(dist > 0.0) || !isfinite(dist)) dist = d0;
    memcpy(F->target, target, sizeof F->target);
    memcpy(F->dir0, dir0, sizeof dir0);
    if (dir1) memcpy(F->dir1, dir1, sizeof F->dir1);
    else memcpy(F->dir1, dir0, sizeof dir0);
    if (!v3_normalize(F->dir1)) memcpy(F->dir1, dir0, sizeof dir0);
    F->d0 = d0;
    F->d1 = dist;
    F->free_view = false;                                     /* fly_solar asks for it after this call */
    camera_forward(&A->cam, F->f0);
    flight_plan_lift(A, F);
    if (!(dur > 0.0)) {
        double ang = acos(clampd(v3_dot(F->dir0, F->dir1), -1.0, 1.0));
        dur = clampd(0.8 + 0.1 * fabs(log(d0 / dist)) + 0.3 * ang, 0.6, 2.2);
        if (F->lift_amp > 0.0) dur = fmin(dur + 0.4, 2.6);   /* the arc over the system is longer */
    }
    F->dur = dur;
    F->t = 0.0;
    F->active = true;
    A->cam.flying = false;
}

/* (UX-3) the screen offset (px, + right / + down) from the window centre to the centre of the part of the free view that
 * the panels leave uncovered: between the left panel and the inspector, from below the seed panel down to the toast band
 * (the bottom of panels_hud's toast area, above the progress bar). The seed panel's rectangle is last frame's; drawn at
 * another level (the frame a solar system opens in), it is limited to its solar-level cap (35 % of the view, B4.8).
 * *zoom (may be NULL): the factor for the framing distance when the seed panel leaves much less height than the free
 * view has (1 .. 1.3; 1280 x 720 with a tall seed). False when there is too little room to bother. */
static bool free_view_offset(const app *A, double *ox, double *oy, double *zoom)
{
    pn_layout L;
    float fx0, fx1, r[4];
    int lv = -1;
    double y0, y1;
    *ox = *oy = 0.0;
    if (zoom) *zoom = 1.0;
    if (!A->ui || A->width <= 0 || A->height <= 0) return false;
    /* the revealed layout: a solar system opened during the explosion reveal is framed for the places the side panels
       slide to (the flight's distance is fixed when it starts), as the seed panel's rectangle is its resting one */
    pn_layout_revealed(A, &L);
    pn_free_view(A, &L, &fx0, &fx1);
    y0 = L.top;
    if (pn_seed_rect(r, &lv) && r[2] > 0.0f) {
        double bottom = (double)r[1] + (double)r[3];
        if (lv != (int)VIEW_SOLAR) {
            const double cap = fmin((double)(L.bottom - L.top) - 140.0 * L.s, 0.35 * (double)(L.bottom - L.top));
            bottom = fmin(bottom, (double)L.top + cap);
        }
        y0 = bottom + L.m;
    }
    y1 = (double)L.bottom - (double)L.row_h - 2.0 * (double)L.pad - 10.0 * (double)L.s;
    if (y1 - y0 < 0.3 * L.H || fx1 - fx0 < 0.3f * L.W) return false;
    *ox = 0.5 * ((double)fx0 + (double)fx1) - 0.5 * L.W;
    *oy = 0.5 * (y0 + y1) - 0.5 * L.H;
    if (zoom) *zoom = clampd(0.75 * (y1 - (double)L.top) / (y1 - y0), 1.0, 1.3);
    return true;
}

static void flight_step(app *A, double dt)
{
    app_flight *F = &A->core->fl;
    F->t += dt;
    double s = F->dur > 0.0 ? F->t / F->dur : 1.0;
    if (s > 1.0) s = 1.0;
    double look[3], f[3];
    const double turn = ease3(fmin(1.0, s / (F->lift_amp > 0.0 ? 0.4 : 0.6)));
    flight_base_pos(F, s, A->cam.pos);
    if (F->lift_amp > 0.0) {
        const double h = F->lift_amp * sin(AC_PI * ease3(s));
        for (int i = 0; i < 3; i++) A->cam.pos[i] += F->lift_n[i] * h;
    }
    /* the view turns toward the target (during an arc it keeps the ring in view instead of empty space) */
    v3_sub(look, F->target, A->cam.pos);
    if (!v3_normalize(look)) camera_forward(&A->cam, look);
    v3_slerp(F->f0, look, turn, f);
    dir_angles(f, A->cam.yaw, &A->cam.yaw, &A->cam.pitch);
    if (F->free_view) {
        /* (UX-3) turned away from the target by the angles that put it at the centre of the uncovered free view: looking
           up moves it down on screen, a smaller yaw moves it left (camera.c: yaw + turns left); computed every frame from
           the panels as they are now, so the frame a solar system opens in (galaxy-level seed panel) is corrected while
           the flight runs. The position, the distance and the orbit target stay */
        double ox, oy;
        if (free_view_offset(A, &ox, &oy, NULL)) {
            const double fov = A->cam.fov_y > 1e-3 && A->cam.fov_y < 3.0 ? A->cam.fov_y : AC_PI / 3.0;
            const double fpx = 0.5 * (double)A->height / tan(0.5 * fov);
            A->cam.pitch = clampd(A->cam.pitch + turn * atan(oy / fpx), -AC_PITCH_LIM, AC_PITCH_LIM);
            A->cam.yaw += turn * atan(ox / fpx) / fmax(cos(A->cam.pitch), 0.3);
        }
    }
    if (s >= 1.0) F->active = false;
}

static void fly_galaxy(app *A, uint32_t gi, double factor)
{
    const galaxy *g = gal(A, gi);
    if (!g) return;
    double c[3], off[3], n[3], dir[3];
    universe_galaxy_pos(&A->U, gi, c);
    v3_sub(off, A->cam.pos, c);
    galaxy_normal(g, n);
    approach_dir(off, n, 0.8, 0.6, dir);
    double r = (g->radius > 0.0f && isfinite(g->radius)) ? (double)g->radius : 100.0;
    fly(A, c, factor * r, dir, 0.0);
}

static void fly_solar(app *A, uint32_t gi, uint32_t si)
{
    const galaxy *g = gal(A, gi);
    const solar *s = sol(A, gi, si);
    if (!g || !s) return;
    double c[3], off[3], n[3], dir[3];
    universe_solar_pos(&A->U, gi, si, c);
    if (!solar_normal(A, gi, si, n)) galaxy_normal(g, n);
    v3_sub(off, A->cam.pos, c);
    approach_dir(off, n, 0.82, 0.57, dir);
    {
        /* (UX-3) the star at the centre of the free view the panels leave uncovered (flight_step), from a little further
           away when the seed panel leaves much less height than the view has */
        double ox, oy, zoom = 1.0;
        (void)free_view_offset(A, &ox, &oy, &zoom);
        fly(A, c, solar_frame_dist(s) * zoom, dir, 0.0);
    }
    A->core->fl.free_view = true;
}

/* is `dest` (world) clear of every planet except `skip` (2 radii) and of the central star? */
static bool clear_of_planets(const app *A, const solar *s, const double star[3], const double dest[3], uint32_t skip)
{
    double rel[3];
    v3_sub(rel, dest, star);
    if (v3_len(rel) < 1.5 * sun_radius(A, s)) return false;
    float sc = pscale(A);
    for (uint32_t i = 0; i < s->chain.count; i++) {
        if (i == skip) continue;
        double dx = rel[0] - s->pv[i].pos[0], dy = rel[1] - s->pv[i].pos[1], dz = rel[2] - s->pv[i].pos[2];
        double r = 2.0 * (double)(s->pv[i].radius * sc);
        if (dx * dx + dy * dy + dz * dz < r * r) return false;
    }
    return true;
}

/* close-up of a planet: 8 radii away on the lit side, turned so the terminator shows */
static void fly_planet(app *A, uint32_t planet)
{
    const solar *s = sol(A, A->gi, A->si);
    const galaxy *g = gal(A, A->gi);
    if (!g || !solar_ready(s) || planet >= s->chain.count) return;
    double star[3], p[3], n[3], toS[3], side[3], dir[3] = { 0.0, 1.0, 0.0 };
    universe_solar_pos(&A->U, A->gi, A->si, star);
    universe_planet_pos(&A->U, A->gi, A->si, planet, p);
    if (!solar_normal(A, A->gi, A->si, n)) galaxy_normal(g, n);
    /* the camera rises on the +Y side of the orbit plane: planets spin about (roughly) +Y in the renderer, so the
       close-up shows the day side and the northern hemisphere instead of a polar cap seen from below */
    if (n[1] < 0.0) for (int i = 0; i < 3; i++) n[i] = -n[i];
    v3_sub(toS, star, p);
    if (!v3_normalize(toS)) v3_any_perp(n, toS);
    v3_cross(side, n, toS);
    if (!v3_normalize(side)) v3_any_perp(toS, side);
    double r = (double)(s->pv[planet].radius * pscale(A));
    if (!(r > 0.0) || !isfinite(r)) r = 0.01;
    double dist = 8.0 * r;
    for (int attempt = 0; attempt < 12; attempt++) {
        double ang = 0.75 + 0.55 * attempt, dest[3];
        for (int i = 0; i < 3; i++) dir[i] = toS[i] * cos(ang) + side[i] * sin(ang) + n[i] * 0.3;
        v3_normalize(dir);
        for (int i = 0; i < 3; i++) dest[i] = p[i] + dir[i] * dist;
        if (clear_of_planets(A, s, star, dest, planet)) break;
        if (attempt == 11) dist = 4.0 * r;                  /* crowded: come closer instead */
    }
    fly(A, p, dist, dir, 0.0);
}

/* distance of the universe overview, per galaxy layout (SPEC 10; universe.c):
 *  CLUSTERS (default): it frames the core where the extension fields GF(p^k), k >= 2, form their clusters (p < 256
 *    for q <= 65,536: within about 10,400 units of the centre), so galaxies, clusters, filaments and labels are
 *    visible; the ~6,500 prime fields GF(p) further out surround it as a backdrop (the whole ball, 2.05 x U.radius,
 *    shows every galaxy as a 1-2 px dot). Added fields are left out: they join the cluster of their p (GF(3301^40):
 *    about 26,900 units out) or start one at the edge. At about half this distance the core fills the view.
 *  WHEEL: every characteristic is a ray from the centre, distance = log q, in a thick disk (the prime fields form the
 *    rim, the extension fields of p < 256 the spokes): the whole wheel, out to the farthest extension field (GF(2^16)
 *    reaches the rim), seen from 55 degrees above the disk. Added fields are left out: giants such as GF(3301^40) sit a
 *    few rim radii further out on their rays. */
static double overview_dist(const app *A)
{
    /* rc = the farthest default galaxy (the wheel) or default extension field (clusters), |pos| + radius; rmax = the
       largest default galaxy: computed with the positions (universe.layout_*_extent), so this costs no pass over the
       galaxies (a million galaxies took 11-13 ms in the frame that installs a layout switch; layout review) */
    const bool wheel = A->U.set.layout == LAYOUT_WHEEL;
    const double R = (A->U.radius > 0.0 && isfinite(A->U.radius)) ? A->U.radius : 1000.0;
    const double rc = wheel ? A->U.layout_default_extent : A->U.layout_core_extent, rmax = A->U.layout_default_rmax;
    /* (design F3) a row hides the galaxies that cannot hold it: the overview frames what is visible. CLUSTERS while at
       least a quarter of the default extension fields are visible: the visible core; otherwise (or the WHEEL) every
       visible galaxy. All or none visible: as before. The extents come from one cached O(ng) pass. */
    if (have_u(A) && A->U.n_visible > 0 && A->U.n_visible < A->U.ng) {
        double ext[3];
        uint32_t cv = 0, ca = 0;
        universe_visible_extent((universe *)&A->U, ext, &cv, &ca);    /* main thread; the cache is the only change */
        if (!wheel && ca > 0 && (double)cv >= AC_VIS_CORE_SHARE * (double)ca && ext[0] > 0.0)
            return clampd(1.45 * ext[0], fmin(6.0 * ext[2], 2.05 * R), 2.05 * R);
        if (ext[1] > 0.0) {
            if (wheel) return clampd(2.15 * ext[1], fmin(6.0 * ext[2], 2.3 * R), 2.3 * R);
            return clampd(2.05 * ext[1], fmin(6.0 * ext[2], 2.05 * R), 2.05 * R);
        }
    }
    if (!(rc > 0.0)) return 2.05 * R;                         /* clusters of prime fields only (a tiny max_q) */
    if (wheel) return clampd(2.15 * rc, fmin(6.0 * rmax, 2.3 * R), 2.3 * R);
    return clampd(1.45 * rc, fmin(6.0 * rmax, 2.05 * R), 2.05 * R);
}

/* direction of the overview camera from the centre: clusters slightly above the core, the wheel 55 degrees above the
 * disk of rays */
static void overview_dir(const app *A, double dir[3])
{
    dir[0] = 0.0;
    dir[1] = A->U.set.layout == LAYOUT_WHEEL ? 1.43 : 0.42;
    dir[2] = 1.0;
    v3_normalize(dir);
}

static void fly_overview(app *A, double dur)
{
    static const double origin[3] = { 0.0, 0.0, 0.0 };
    double dir[3];
    overview_dir(A, dir);
    fly(A, origin, overview_dist(A), dir, dur);
}

/* frame a word hit: the planets it spans, seen from the lit side */
static void fly_word(app *A)
{
    const solar *s = sol(A, A->gi, A->si);
    if (!solar_ready(s) || !A->n_word_planets) return;
    double star[3], c[3] = { 0.0, 0.0, 0.0 }, n[3];
    universe_solar_pos(&A->U, A->gi, A->si, star);
    uint32_t m = 0;
    double rmax = 0.0;
    for (uint32_t i = 0; i < A->n_word_planets; i++) {
        uint32_t pi = A->word_planets[i];
        if (pi >= s->chain.count) continue;
        for (int k = 0; k < 3; k++) c[k] += star[k] + (double)s->pv[pi].pos[k];
        rmax = fmax(rmax, (double)(s->pv[pi].radius * pscale(A)));
        m++;
    }
    if (!m) return;
    for (int k = 0; k < 3; k++) c[k] /= (double)m;
    double ext = 0.0;
    for (uint32_t i = 0; i < A->n_word_planets; i++) {
        uint32_t pi = A->word_planets[i];
        if (pi >= s->chain.count) continue;
        double p[3];
        for (int k = 0; k < 3; k++) p[k] = star[k] + (double)s->pv[pi].pos[k];
        ext = fmax(ext, v3_dist(p, c));
    }
    if (m == 1) { fly_planet(A, A->word_planets[0]); return; }
    double dist = fmax(8.0 * rmax, (ext + rmax) / sin(A->cam.fov_y > 0.1 ? A->cam.fov_y * 0.5 : 0.5) * 1.3);
    double off[3], dir[3], ip[3];
    if (!solar_normal(A, A->gi, A->si, n)) galaxy_normal(gal(A, A->gi), n);
    if (n[1] < 0.0) for (int k = 0; k < 3; k++) n[k] = -n[k];     /* above the orbit plane, as fly_planet */
    /* from the star's side (the planets show their day side), 45 degrees above the orbit plane; when the hit's
       planets surround the star, from where the camera already is */
    v3_sub(off, star, c);
    double dn = v3_dot(off, n);
    for (int k = 0; k < 3; k++) ip[k] = off[k] - dn * n[k];
    if (v3_len(ip) > 0.5 * ext && v3_normalize(ip)) {
        for (int k = 0; k < 3; k++) dir[k] = 0.7 * n[k] + 0.7 * ip[k];
        if (!v3_normalize(dir)) memcpy(dir, n, sizeof dir);
    } else {
        v3_sub(off, A->cam.pos, c);
        approach_dir(off, n, 0.7, 0.7, dir);
    }
    fly(A, c, dist, dir, 0.0);
}

/* ===================================================================================== selection pos === */
static bool selection_pos(const app *A, double out[3])
{
    if (!have_u(A)) return false;
    switch (A->sel_kind) {
    case PICK_GALAXY:
        if (A->sel_gi >= A->U.ng) return false;
        universe_galaxy_pos(&A->U, A->sel_gi, out);
        return true;
    case PICK_SOLAR: {
        const galaxy *g = gal_c(A, A->sel_gi);
        if (!g || !g->solars || A->sel_si >= g->n_solar) return false;
        universe_solar_pos(&A->U, A->sel_gi, A->sel_si, out);
        return true;
    }
    case PICK_PLANET: {
        const galaxy *g = gal_c(A, A->sel_gi);
        if (!g || !g->solars || A->sel_si >= g->n_solar) return false;
        const solar *s = &g->solars[A->sel_si];
        if (!solar_ready(s) || A->sel_planet >= s->chain.count) return false;
        universe_planet_pos(&A->U, A->sel_gi, A->sel_si, A->sel_planet, out);
        return true;
    }
    default: return false;
    }
}

/* orbit target: the selection, else the focused star (solar level) or galaxy centre (galaxy level) */
static bool orbit_target(const app *A, double out[3])
{
    if (selection_pos(A, out)) return true;
    if (!have_u(A) || A->gi >= A->U.ng) return false;
    if (A->level == VIEW_SOLAR) {
        const galaxy *g = &A->U.g[A->gi];
        if (!g->solars || A->si >= g->n_solar) return false;
        universe_solar_pos(&A->U, A->gi, A->si, out);
        return true;
    }
    if (A->level == VIEW_GALAXY) {
        universe_galaxy_pos(&A->U, A->gi, out);
        return true;
    }
    return false;
}

/* ====================================================================================== word hits === */
static void clear_word_hit(app *A)
{
    A->word_stream = -1;
    A->word_hit = -1;
    A->n_word_planets = 0;
}

/* the Streams / Words / Planet / Math / Export tabs describe an open solar system: leaving it shows the overview (and
   a planet round kept over a row change is dropped, design F22) */
static void leave_solar(app *A)
{
    clear_word_hit(A);
    A->tab = TAB_OVERVIEW;
    if (A->core) A->core->row_keep_planet = false;
}

static bool word_planets_reserve(app *A, uint32_t n)
{
    if (n <= A->word_planets_cap && A->word_planets) return true;
    uint32_t cap = n < 64u ? 64u : n;
    uint32_t *p = (uint32_t *)realloc(A->word_planets, (size_t)cap * sizeof(uint32_t));
    if (!p) return false;
    A->word_planets = p;
    A->word_planets_cap = cap;
    return true;
}

/* ===================================================================================== render cache === */
static void forget_solar(app *A, uint32_t gi, uint32_t si)
{
    if (A->R) render_forget(A->R, gi, si);
    struct app_core *C = A->core;
    if (C->ps.gi == gi && (si == UINT32_MAX || C->ps.si == si)) C->ps.valid = false;
    if (C->on.gi == gi && (si == UINT32_MAX || C->on.si == si)) C->on.valid = false;
}

static void forget_all(app *A)
{
    if (!have_u(A)) return;
    for (uint32_t gi = 0; gi < A->U.ng; gi++)
        if (A->U.g[gi].solars) forget_solar(A, gi, UINT32_MAX);
    A->core->ps.valid = false;
    A->core->on.valid = false;
}

/* keep memory bounded: more than 8 loaded solar systems or 2,000,000 planets -> keep only the focused one; and the
   galaxy listings (about 2.2 KB per listed solar system) of galaxies not opened lately are released once the others
   list more than AC_LISTING_BUDGET solar systems (crit-perf-06: 25 enumerated galaxies held 241 MB); they come back
   without computing when opened again (universe_restore_listing) */
#define AC_LISTING_BUDGET  16384u
#define AC_LISTING_RECENT  3u
static void maybe_trim_solars(app *A);
static void maybe_trim(app *A)
{
    if (!have_u(A)) return;
    maybe_trim_solars(A);
    {
        const uint32_t keep = A->level >= VIEW_GALAXY ? A->gi : UINT32_MAX;
        const uint32_t n = universe_release_listings(&A->U, keep, AC_LISTING_RECENT, AC_LISTING_BUDGET);
        if (n) trace(A, "memory: released the listings of %u galax%s not opened lately (opening one rebuilds it)", n,
                     n == 1 ? "y" : "ies");
    }
}

static void maybe_trim_solars(app *A)
{
    uint32_t ready = 0;
    uint64_t planets = 0;
    for (uint32_t gi = 0; gi < A->U.ng; gi++) {
        const galaxy *g = &A->U.g[gi];
        if (!g->solars) continue;
        for (uint32_t si = 0; si < g->n_solar; si++)
            if (g->solars[si].state == SS_READY) {
                ready++;
                planets += g->solars[si].chain.count;
            }
    }
    if (ready <= AC_TRIM_SOLARS && planets <= AC_TRIM_PLANETS) return;
    uint32_t kg = A->level == VIEW_SOLAR ? A->gi : UINT32_MAX, ks = A->level == VIEW_SOLAR ? A->si : UINT32_MAX;
    for (uint32_t gi = 0; gi < A->U.ng; gi++) {
        const galaxy *g = &A->U.g[gi];
        if (!g->solars) continue;
        for (uint32_t si = 0; si < g->n_solar; si++)
            if (g->solars[si].state == SS_READY && !(gi == kg && si == ks)) forget_solar(A, gi, si);
    }
    universe_trim(&A->U, kg, ks);
    char pl[32];
    fmt_u64(planets, pl, sizeof pl);
    trace(A, "memory: %u solar systems / %s planets loaded - released all but the focused one", ready, pl);
}

/* ===================================================================================== job watches === */
static void watch_solar(app *A, uint32_t gi, uint32_t si, int kind)
{
    struct app_core *C = A->core;
    const solar *s = sol(A, gi, si);
    const galaxy *g = gal(A, gi);
    if (!s || !g) return;
    for (int i = 0; i < C->nsw; i++)
        if (C->sw[i].gi == gi && C->sw[i].si == si && C->sw[i].kind == kind) return;
    if (C->nsw == AC_MAX_WATCH) {
        memmove(&C->sw[0], &C->sw[1], sizeof(solar_watch) * (AC_MAX_WATCH - 1));
        C->nsw--;
    }
    solar_watch *w = &C->sw[C->nsw++];
    memset(w, 0, sizeof *w);
    w->gi = gi;
    w->si = si;
    w->kind = kind;
    w->vis0 = s->vis_version;
    w->listver0 = g->list_version;
    w->back0 = s->chain.back_rounds;
    snprintf(w->err0, sizeof w->err0, "%s", s->error);
}

static bool galaxy_active(galaxy_state st) { return st == GS_LISTING || st == GS_LISTED || st == GS_COMPUTING; }

static void watch_galaxy(app *A, uint32_t gi)
{
    struct app_core *C = A->core;
    const galaxy *g = gal(A, gi);
    if (!g || !galaxy_active(g->state)) return;
    for (int i = 0; i < C->ngw; i++)
        if (C->gw[i].gi == gi) { C->gw[i].last = g->state; return; }
    if (C->ngw == AC_MAX_WATCH) {
        memmove(&C->gw[0], &C->gw[1], sizeof(galaxy_watch) * (AC_MAX_WATCH - 1));
        C->ngw--;
    }
    C->gw[C->ngw].gi = gi;
    C->gw[C->ngw].last = g->state;
    C->ngw++;
}

static void outcome_text(const solar *s, char *buf, size_t n)
{
    char a[32], b[32];
    buf[0] = '\0';
    if (solar_ready(s)) {
        const chain_t *c = &s->chain;
        switch (c->status) {
        case CH_LOOP:
            fmt_u64(c->loop_len, a, sizeof a);
            if (c->loop_len == 1) snprintf(buf, n, "fixed point (P_1 = P_0)");   /* a ring of 1 planet (SPEC 3.2) */
            else snprintf(buf, n, "ring of %s planets", a);
            break;
        case CH_BLOCKED: fmt_u64(c->rounds, a, sizeof a); snprintf(buf, n, "blocked after %s round%s", a, c->rounds == 1 ? "" : "s"); break;
        case CH_BLOCKED_ZERO:
            fmt_u64(c->rounds, a, sizeof a);
            snprintf(buf, n, "blocked (strict) after %s round%s", a, c->rounds == 1 ? "" : "s");
            break;
        case CH_CAPPED: fmt_u64(c->count, a, sizeof a); snprintf(buf, n, "unterminated within %s planets", a); break;
        case CH_CANCELLED: fmt_u64(c->count, a, sizeof a); snprintf(buf, n, "cancelled after %s planets", a); break;
        default: snprintf(buf, n, "%s", chain_status_name(c->status)); break;
        }
        size_t l = strlen(buf);
        if (c->sym.found && l < n) snprintf(buf + l, n - l, " \xC2\xB7 symmetric copy at round %u", c->sym.round);
        l = strlen(buf);
        if (c->back_rounds && l < n) {
            fmt_u64(c->back_rounds, b, sizeof b);
            snprintf(buf + l, n - l, " \xC2\xB7 %s planets before P0 (%s)", b, c->back_root_found ? "root found" : "no root yet");
        }
    } else if (s->summary_valid) {
        const mgfe_batch_result *r = &s->summary;
        switch ((chain_status)r->status) {
        case CH_LOOP:
            fmt_u64(r->loop_len, a, sizeof a);
            if (r->loop_len == 1) snprintf(buf, n, "fixed point (P_1 = P_0)");
            else snprintf(buf, n, "ring of %s planets", a);
            break;
        case CH_BLOCKED: fmt_u64(r->rounds, a, sizeof a); snprintf(buf, n, "blocked after %s round%s", a, r->rounds == 1 ? "" : "s"); break;
        case CH_BLOCKED_ZERO:
            fmt_u64(r->rounds, a, sizeof a);
            snprintf(buf, n, "blocked (strict) after %s round%s", a, r->rounds == 1 ? "" : "s");
            break;
        case CH_CAPPED: fmt_u64((uint64_t)r->rounds + 1u, a, sizeof a); snprintf(buf, n, "unterminated within %s planets", a); break;
        default: snprintf(buf, n, "not finished"); break;
        }
    } else {
        snprintf(buf, n, "not computed");
    }
}

/* the first sentence of an insight: toasts stay short (one or two lines), the Overview tab has the full text */
static void first_sentence(const char *s, char *out, size_t n)
{
    size_t i = 0, o = 0;
    if (!n) return;
    for (; s && s[i] && o + 1 < n; i++) {
        out[o++] = s[i];
        if (s[i] == '.' && s[i + 1] == ' ' && s[i + 2] >= 'A' && s[i + 2] <= 'Z' && i > 12) break;
    }
    out[o] = '\0';
}

/* a solar system's name in messages: as the stars, the list and the breadcrumb show it (odd p: the polynomial when it is
 * short, not a bare code such as 34 that reads like a count; a prime field's one system: x (prime field)) */
static const char *sname(const galaxy *g, const solar *s)
{
    static char buf[96];
    pn_solar_name(g, s, buf, sizeof buf);
    return buf;
}

/* the toast tag of a solar system: its toasts fade out when the view leaves it (ui_toast_expire) */
static uint32_t solar_tag(uint32_t gi, uint32_t si) { return ((gi * 0x9E3779B1u) ^ (si * 0x85EBCA77u + 0x27D4EB2Fu)) | 1u; }

/* the toast tag of the universe overview (even, so never a solar tag): the explosion's summary repeats the status line
 * of the overview and fades once the view flies into a galaxy (it covered the galaxy and the ring at 1280x720) */
#define AC_UNIVERSE_TAG 2u
/* the toast tag of the galaxy-layout confirmation (even, not the overview's): a new switch replaces the last toast */
#define AC_LAYOUT_TAG 4u

/* an insight worth a toast: not the degenerate DET "blocks of 1" (a constant or geometric determinant stream,
 * e.g. every chain of a prime field), which is true but says nothing */
static bool toast_worthy(const insight *it)
{
    if (it->kind == INSK_DET_BLOCKS && strstr(it->text, "in blocks of 1:")) return false;
    return true;
}

static void solar_finished(app *A, uint32_t gi, uint32_t si)
{
    struct app_core *C = A->core;
    galaxy *g = gal(A, gi);
    solar *s = sol(A, gi, si);
    if (!g || !s) return;
    bool focused = A->level == VIEW_SOLAR && A->gi == gi && A->si == si;
    if (s->state == SS_READY) {
        char oc[200];
        outcome_text(s, oc, sizeof oc);
        status(A, "%s %s: %s", g->name, sname(g, s), oc);
        switch (s->chain.status) {
        case CH_LOOP: music(A, SYN_EV_RING, 0.6f); break;
        case CH_BLOCKED: case CH_BLOCKED_ZERO: music(A, SYN_EV_BLOCKED, 0.6f); break;
        default: break;
        }
        /* the best insight (STRIKING, else NOTABLE) as ONE toast, named after its solar system and only while that
           system is on screen (all insights are in the Overview tab); discovery chime for a notable word */
        int shown = 0;
        bool discovery = false;
        for (int lv = (int)INS_STRIKING; lv >= (int)INS_NOTABLE && focused; lv--)
            for (size_t i = 0; i < s->ins.n && shown < 1; i++) {
                const insight *it = &s->ins.v[i];
                char head[256], msg[300];
                if ((int)it->level != lv || !toast_worthy(it)) continue;
                first_sentence(it->text, head, sizeof head);
                if (it->kind == INSK_STATS && strstr(head, "somewhat more hits than chance"))
                    snprintf(msg, sizeof msg, "%s %s: %s (about 1 stream in 20 gets this by chance alone)", g->name, sname(g, s), head);
                else
                    snprintf(msg, sizeof msg, "%s %s: %s", g->name, sname(g, s), head);
                if (A->ui) ui_toast_tagged(A->ui, msg, lv == (int)INS_STRIKING ? UI_COL_GOLD : UI_COL_ACCENT, 6.0f, solar_tag(gi, si));
                shown++;
            }
        for (size_t i = 0; i < s->ins.n; i++)
            if (s->ins.v[i].kind == INSK_WORDS && s->ins.v[i].level >= INS_NOTABLE) discovery = true;
        if (discovery) music(A, SYN_EV_DISCOVERY, 0.8f);
        if (A->script || A->hidden) {
            for (size_t i = 0; i < s->ins.n; i++)
                trace(A, "  insight [%s] %s", s->ins.v[i].level == INS_STRIKING ? "striking" :
                                          s->ins.v[i].level == INS_NOTABLE ? "notable" : "info", s->ins.v[i].text);
        }
        if (focused && C->row_keep_planet && s->chain.count) {
            /* (design F22) a row change at a planet keeps its ROUND r: planet start + r when the new chain has it; a ring
               wraps (P_r = P_(r mod L), the same matrix); a blocked or capped chain shows the nearest end */
            const int64_t r = C->row_round, cnt = (int64_t)s->chain.count, st0 = (int64_t)s->chain.start_index;
            int64_t idx = st0 + r;
            char ra[32], pa[32], la[32];
            C->row_keep_planet = false;
            if (idx < 0 || idx >= cnt) {
                if (s->chain.status == CH_LOOP && s->chain.loop_len > 0) {
                    const int64_t L = (int64_t)s->chain.loop_len, m = ((r % L) + L) % L;
                    idx = st0 + m < cnt ? st0 + m : st0;
                    fmt_u64((uint64_t)L, la, sizeof la);
                    status(A, "The new chain is a ring of %s planet%s: round %lld is planet %lld (%lld mod %lld).", la,
                           L == 1 ? "" : "s", (long long)r, (long long)m, (long long)r, (long long)L);
                } else {
                    const int64_t end = idx < 0 ? 0 : cnt - 1;
                    fmt_u64((uint64_t)cnt, la, sizeof la);
                    snprintf(ra, sizeof ra, "%lld", (long long)r);
                    snprintf(pa, sizeof pa, "%lld", (long long)(end - st0));
                    if (r < 0)
                        status(A, "Planet %s (before the start) is not in the new chain: showing planet %s.", ra, pa);
                    else
                        status(A, "Planet %s is beyond the new chain (%s planet%s, %s): showing planet %s.", ra, la,
                               cnt == 1 ? "" : "s", pn_status_word((int)s->chain.status), pa);
                    idx = end;
                }
            }
            A->sel_kind = PICK_PLANET;
            A->sel_gi = gi;
            A->sel_si = si;
            A->sel_planet = (uint32_t)idx;
            if (C->reframe_solar) fly_planet(A, (uint32_t)idx);
            C->reframe_solar = false;
        }
        if (focused && C->reframe_solar) fly_solar(A, gi, si);
        C->reframe_solar = false;
        maybe_trim(A);
    } else if (s->state == SS_ERROR) {
        toast(A, MSG_ERROR, "%s %s: %s", g->name, sname(g, s), s->error[0] ? s->error : "computation failed");
        if (focused) { C->reframe_solar = false; C->row_keep_planet = false; }
    } else {
        status(A, "%s %s: %s", g->name, sname(g, s), s->error[0] ? s->error : "cancelled");
        if (focused) { C->reframe_solar = false; C->row_keep_planet = false; }
    }
}

static void extend_finished(app *A, const solar_watch *w)
{
    galaxy *g = gal(A, w->gi);
    solar *s = sol(A, w->gi, w->si);
    if (!g || !s) return;
    if (s->error[0] && strncmp(s->error, "backward walk:", 14) == 0) {
        toast(A, MSG_ERROR, "%s %s: %s", g->name, sname(g, s), s->error);
        return;
    }
    char a[32];
    fmt_u64(s->chain.back_rounds, a, sizeof a);
    if (s->chain.back_root_found)
        toast_tag(A, MSG_GOOD, solar_tag(w->gi, w->si), "%s %s: the root is %s round%s before P0 (planet -%s)", g->name,
                  s->label, a, s->chain.back_rounds == 1 ? "" : "s", a);
    else
        toast_tag(A, MSG_WARN, solar_tag(w->gi, w->si), "%s %s: walked back %s round%s without reaching the root", g->name,
                  s->label, a, s->chain.back_rounds == 1 ? "" : "s");
    if (A->level == VIEW_SOLAR && A->gi == w->gi && A->si == w->si) {
        /* planets were prepended (indices shift) and laid out again: the word hits were rebuilt, the selection stays
           on its matrix, and the view frames the longer chain (unless the user took over the camera) */
        struct app_core *C = A->core;
        clear_word_hit(A);
        if (A->sel_kind == PICK_PLANET && s->chain.back_rounds >= w->back0) {
            uint32_t sh = s->chain.back_rounds - w->back0;
            if (A->sel_planet + sh < s->chain.count) A->sel_planet += sh;
        }
        C->ps.valid = false;
        C->on.valid = false;
        if (C->reframe_solar) {
            if (A->sel_kind == PICK_PLANET) fly_planet(A, A->sel_planet);
            else fly_solar(A, w->gi, w->si);
        }
        C->reframe_solar = false;
    }
    maybe_trim(A);
}

static void galaxy_finished(app *A, uint32_t gi)
{
    galaxy *g = gal(A, gi);
    if (!g) return;
    char n[32], d[32], a[32], b[32], x[32], cpt[48] = "", oth[48] = "";
    fmt_u64(g->n_solar, n, sizeof n);
    fmt_u64(g->summaries_done, d, sizeof d);
    fmt_u64(g->n_loops, a, sizeof a);
    fmt_u64(g->n_blocked, b, sizeof b);
    if (g->n_capped) { fmt_u64(g->n_capped, x, sizeof x); snprintf(cpt, sizeof cpt, " \xC2\xB7 %s capped", x); }
    if (g->n_other) { fmt_u64(g->n_other, x, sizeof x); snprintf(oth, sizeof oth, " \xC2\xB7 %s other", x); }
    const char *dev = g->device_used == BATCH_GPU ? "GPU" : "CPU";
    const char *sys = g->n_solar == 1 ? "solar system" : "solar systems";
    char secs[32], rings[96], idn[64] = "";
    /* rings: "64 fixed points" when every ring is one (SPEC 3.2), "60 rings (4 fixed points)" for some */
    if (g->n_loops && g->n_fixed == g->n_loops) snprintf(rings, sizeof rings, "%s fixed point%s", a, g->n_loops == 1 ? "" : "s");
    else if (g->n_fixed) {
        fmt_u64(g->n_fixed, x, sizeof x);
        snprintf(rings, sizeof rings, "%s ring%s (%s fixed point%s)", a, g->n_loops == 1 ? "" : "s", x, g->n_fixed == 1 ? "" : "s");
    } else snprintf(rings, sizeof rings, "%s ring%s", a, g->n_loops == 1 ? "" : "s");
    if (g->identical && g->n_solar > 1) snprintf(idn, sizeof idn, " \xC2\xB7 identical chains (one computed, SPEC 2.6)");
    pn_secs(g->compute_seconds, secs, sizeof secs);       /* "3 ms" / "0.78 s", as the left panel */
    trace(A, "%s: job %.3f s = listing %.3f s + start + batch %.3f s on the %s", g->name, g->compute_seconds,
          g->list_seconds, g->batch_seconds, dev);
    switch (g->state) {
    case GS_COMPLETE:
        /* the status line carries the summary (a toast repeated it word for word and covered the view) */
        if (g->sampled) {
            char tot[64];
            pn_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, tot, sizeof tot);
            status(A, "%s: sampled %s of %s solar systems \xC2\xB7 %s \xC2\xB7 %s blocked%s%s%s \xC2\xB7 %s on the %s",
                   g->name, n, tot, rings, b, cpt, oth, idn, secs, dev);
        } else {
            status(A, "%s: %s %s \xC2\xB7 %s \xC2\xB7 %s blocked%s%s%s \xC2\xB7 %s on the %s",
                   g->name, n, sys, rings, b, cpt, oth, idn, secs, dev);
        }
        break;
    case GS_PARTIAL:
        toast(A, MSG_WARN, "%s: %s of %s %s summarised (%s, %s blocked)%s%s", g->name, d, n, sys, rings, b,
              g->error[0] ? " - " : "", g->error);
        break;
    case GS_ERROR:
        toast(A, MSG_ERROR, "%s: %s", g->name, g->error[0] ? g->error : "listing failed");
        break;
    default:
        status(A, "%s: %s", g->name, g->error[0] ? g->error : "stopped");
        break;
    }
    maybe_trim(A);                                         /* a new listing may push the others over the budget */
}

static void process_watches(app *A)
{
    struct app_core *C = A->core;
    for (int i = 0; i < C->ngw;) {
        galaxy_watch *w = &C->gw[i];
        const galaxy *g = gal(A, w->gi);
        bool done = !g;
        if (g && !galaxy_active(g->state)) {
            done = true;
            galaxy_finished(A, w->gi);
        } else if (g) {
            w->last = g->state;
        }
        if (done) C->gw[i] = C->gw[--C->ngw];
        else i++;
    }
    for (int i = 0; i < C->nsw;) {
        solar_watch *w = &C->sw[i];
        const galaxy *g = gal(A, w->gi);
        const solar *s = sol(A, w->gi, w->si);
        bool done = !s;
        if (s && w->kind == W_OPEN && s->state != SS_COMPUTING) {
            solar_watch cp = *w;
            C->sw[i] = C->sw[--C->nsw];
            solar_finished(A, cp.gi, cp.si);
            continue;
        }
        if (s && w->kind == W_EXTEND &&
            (s->vis_version != w->vis0 || s->state != SS_READY ||
             (g->list_version != w->listver0 && strncmp(s->error, w->err0, sizeof w->err0 - 1) != 0))) {
            solar_watch cp = *w;
            C->sw[i] = C->sw[--C->nsw];
            extend_finished(A, &cp);
            continue;
        }
        if (done) C->sw[i] = C->sw[--C->nsw];
        else i++;
    }
}

/* a solar system requested before its galaxy was listed */
static void process_pending(app *A)
{
    struct app_core *C = A->core;
    if (!C->pend_active) return;
    galaxy *g = gal(A, C->pend_gi);
    if (!g) { C->pend_active = false; return; }
    if (universe_galaxy_listed(g)) {                          /* GS_IDLE with a kept listing (after a row change) counts */
        C->pend_active = false;
        if (C->pend_by_index) {
            if (C->pend_si < g->n_solar) app_open_solar(A, C->pend_gi, C->pend_si);
            else toast(A, MSG_ERROR, "%s has no solar system %u (it has %u)", g->name, C->pend_si, g->n_solar);
        } else {
            uint32_t si;
            if (app_find_solar(A, C->pend_gi, C->pend_label, &si)) app_open_solar(A, C->pend_gi, si);
            else toast(A, MSG_ERROR, "%s: no solar system \"%s\"", g->name, C->pend_label);
        }
        return;
    }
    if (g->state == GS_ERROR || (g->state == GS_IDLE && !(A->est_modal && A->est_gi == C->pend_gi) &&
                                 !(C->est_wait && C->est_wait_gi == C->pend_gi))) {
        C->pend_active = false;                               /* listing failed, cancelled or the modal was declined */
        status(A, "%s: the solar system was not opened (%s)", g->name, g->error[0] ? g->error : "galaxy not opened");
    }
}

/* ===================================================================================== camera guard === */
/* nearest planet surface from the camera (throttled full scan) */
static double planet_scan(app *A, const solar *s, const double spos[3], bool *scanned)
{
    struct app_core *C = A->core;
    float sc = pscale(A);
    bool same = C->ps.valid && C->ps.gi == A->gi && C->ps.si == A->si && C->ps.pv == s->pv &&
                C->ps.count == s->chain.count && C->ps.vis == s->vis_version && C->ps.scale == sc;
    *scanned = false;
    if (same) {
        double moved = v3_dist(A->cam.pos, C->ps.pos);
        if (moved < 0.1 * C->ps.near_d && A->frame - C->ps.frame < 120u) return C->ps.near_d - moved;
    }
    double rel[3];
    v3_sub(rel, A->cam.pos, spos);
    double best = 1e30, mind2 = 1e300;
    uint32_t bi = UINT32_MAX;
    for (uint32_t i = 0; i < s->chain.count; i++) {
        const float *p = s->pv[i].pos;
        double dx = rel[0] - p[0], dy = rel[1] - p[1], dz = rel[2] - p[2], d2 = dx * dx + dy * dy + dz * dz;
        double r = (double)(s->pv[i].radius * sc), lim = best + r;
        if (d2 < lim * lim) {
            double d = sqrt(d2) - r;
            if (d < best) { best = d; bi = i; }
        }
        if (!same) {
            double s2 = (double)p[0] * p[0] + (double)p[1] * p[1] + (double)p[2] * p[2];
            if (s2 < mind2) mind2 = s2;
        }
    }
    if (!same) C->ps.min_star = sqrt(mind2);
    C->ps.valid = true;
    C->ps.gi = A->gi;
    C->ps.si = A->si;
    C->ps.pv = s->pv;
    C->ps.count = s->chain.count;
    C->ps.vis = s->vis_version;
    C->ps.scale = sc;
    memcpy(C->ps.pos, A->cam.pos, sizeof C->ps.pos);
    C->ps.near_d = best;
    C->ps.nearest = bi;
    C->ps.frame = A->frame;
    *scanned = true;
    return best;
}

/* near_dist for the next frame, and keep the camera outside planets and the central star */
static void camera_guard(app *A)
{
    struct app_core *C = A->core;
    const universe *U = &A->U;
    const double *cp = A->cam.pos;
    double best = 1e30;
    for (uint32_t i = 0; i < U->ng; i++) {
        const galaxy *g = &U->g[i];
        if (g->hidden) continue;                              /* not drawn: it never slows the camera down */
        double r = (double)g->radius, d = v3_dist(cp, g->pos) - r, fl = 0.05 * r;
        if (d < fl) d = fl;
        if (d < best) best = d;
    }
    if (A->level >= VIEW_GALAXY && A->gi < U->ng) {
        const galaxy *g = &U->g[A->gi];
        if (g->solars) {
            double fl = 2e-5 * (double)g->radius;
            for (uint32_t si = 0; si < g->n_solar; si++) {
                const solar *s = &g->solars[si];
                double p[3] = { g->pos[0] + s->local_pos[0], g->pos[1] + s->local_pos[1], g->pos[2] + s->local_pos[2] };
                double d = v3_dist(cp, p) - (double)s->star_radius;
                if (d < fl) d = fl;
                if (d < best) best = d;
            }
        }
    }
    if (A->level == VIEW_SOLAR) {
        solar *s = sol(A, A->gi, A->si);
        if (s) {
            double spos[3];
            universe_solar_pos(U, A->gi, A->si, spos);
            if (solar_ready(s)) {
                bool scanned = false;
                double pn = planet_scan(A, s, spos, &scanned);
                if (scanned && C->ps.nearest < s->chain.count) {
                    uint32_t k = C->ps.nearest;
                    double r = (double)(s->pv[k].radius * pscale(A));
                    if (pn < 0.1 * r) {                        /* inside or touching: push out to 1.1 r */
                        double c[3] = { spos[0] + s->pv[k].pos[0], spos[1] + s->pv[k].pos[1], spos[2] + s->pv[k].pos[2] };
                        double dir[3];
                        v3_sub(dir, A->cam.pos, c);
                        if (!v3_normalize(dir)) { dir[0] = 0.0; dir[1] = 1.0; dir[2] = 0.0; }
                        for (int i = 0; i < 3; i++) A->cam.pos[i] = c[i] + dir[i] * 1.1 * r;
                        memcpy(C->ps.pos, A->cam.pos, sizeof C->ps.pos);
                        pn = 0.1 * r;
                        C->ps.near_d = pn;
                    }
                }
                if (pn < best) best = pn;
            }
            double sr = sun_radius(A, s), ds = v3_dist(A->cam.pos, spos);
            if (ds < 1.15 * sr) {
                double dir[3];
                v3_sub(dir, A->cam.pos, spos);
                if (!v3_normalize(dir)) { dir[0] = 0.0; dir[1] = 1.0; dir[2] = 0.0; }
                for (int i = 0; i < 3; i++) A->cam.pos[i] = spos[i] + dir[i] * 1.15 * sr;
                ds = 1.15 * sr;
                C->ps.valid = false;
            }
            double dss = ds - sr;
            if (dss < 1e-6) dss = 1e-6;
            if (dss < best) best = dss;
        }
    }
    A->near_dist = clampd(best, 1e-6, 1e9);
    A->cam.near_dist = A->near_dist;
}

/* any camera input from the user (cancels the app's flight) */
static bool user_camera_input(const app *A, bool ui_mouse, bool ui_kb)
{
    const plat_input *in = &A->in;
    if (!ui_kb && !in->ctrl && !in->alt) {
        static const int keys[] = { PK_W, PK_A, PK_S, PK_D, PK_Q, PK_E, PK_UP, PK_DOWN, PK_LEFT, PK_RIGHT };
        for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
            if (in->down[keys[i]]) return true;
    }
    if (in->mbtn[1] && (in->dx != 0 || in->dy != 0) && !ui_mouse) return true;
    if (in->wheel != 0.0f && !ui_mouse && A->cam.has_target) return true;
    return false;
}

static void title_camera(app *A)
{
    /* the renderer's decorative galaxy sits at (-9000, 4200, -40000): aimed so it shows in the free upper-left
       area beside the title, with a slow drift of the starfield */
    memset(A->cam.pos, 0, sizeof A->cam.pos);
    A->cam.yaw = -0.29 + 0.03 * sin(0.031 * A->time);
    A->cam.pitch = -0.205 + 0.02 * sin(0.023 * A->time + 1.0);
    A->cam.has_target = false;
    A->cam.flying = false;
    A->core->fl.active = false;
}

/* ==================================================================================== render view === */
static void fill_view(app *A, render_view *v)
{
    memset(v, 0, sizeof *v);
    bool explore = A->mode == APP_EXPLORE && have_u(A);
    v->U = explore ? &A->U : NULL;
    v->cam = &A->cam;
    v->width = A->width;
    v->height = A->height;
    v->time = A->time;
    v->level = explore ? A->level : VIEW_UNIVERSE;
    v->gi = A->gi;
    v->si = A->si;
    v->hover_kind = explore ? A->hover_kind : PICK_NONE;
    v->hover_gi = A->hover_gi;
    v->hover_si = A->hover_si;
    v->hover_planet = A->hover_planet;
    v->sel_kind = explore ? A->sel_kind : PICK_NONE;
    v->sel_gi = A->sel_gi;
    v->sel_si = A->sel_si;
    v->sel_planet = A->sel_planet;
    if (explore && A->level == VIEW_SOLAR && A->word_stream >= 0 && A->n_word_planets && A->word_planets) {
        v->word_planets = A->word_planets;
        v->n_word_planets = A->n_word_planets;
    }
    v->show_orbits = A->show_orbits;
    v->show_filaments = A->show_filaments;
    v->show_labels = A->show_labels;
    v->exposure = A->exposure > 0.0f ? A->exposure : 1.0f;
    v->planet_scale = pscale(A);
}

static void set_hover(app *A, const pick_result *r)
{
    /* a galaxy that cannot hold the row (and its stars and planets) is never hovered: it fades out for 0.25 s and is
       pickable meanwhile */
    if (r->kind != PICK_NONE && have_u(A) && r->gi < A->U.ng && A->U.g[r->gi].hidden) {
        A->hover_kind = PICK_NONE;
        return;
    }
    A->hover_kind = r->kind;
    A->hover_gi = r->gi;
    A->hover_si = r->si;
    A->hover_planet = r->planet;
}

static void hover_pick(app *A, double now)
{
    struct app_core *C = A->core;
    /* hover picks are asynchronous (crit-perf-07): a request draws the id box, its result arrives a frame or so later
       once the GPU has finished, so the frame never waits for the GPU (up to 30 ms while CPU jobs kept every core busy).
       Clicks still pick synchronously (pick_click). */
    {
        pick_result r;
        const int got = render_pick_poll(A->R, &C->view, &r);
        if (got > 0 && !(ui_wants_mouse(A->ui) || !A->in.focused)) set_hover(A, &r);
        else if (got < 0) C->pick_t = 0.0;                /* dropped (the view changed): ask again at once */
    }
    if (!C->view_valid || !C->view.U || (A->hidden && !C->sim_hold)) { A->hover_kind = PICK_NONE; return; }
    if (ui_wants_mouse(A->ui) || !A->in.focused) { A->hover_kind = PICK_NONE; return; }
    uint32_t key = (uint32_t)A->level * 0x9E3779B1u ^ A->gi * 0x85EBCA77u ^ A->si * 0xC2B2AE3Du;
    bool cam_moved = C->pick_cam[0] != A->cam.pos[0] || C->pick_cam[1] != A->cam.pos[1] ||
                     C->pick_cam[2] != A->cam.pos[2] || C->pick_cam[3] != A->cam.yaw + 3.0 * A->cam.pitch;
    bool moved = A->in.mx != C->pick_mx || A->in.my != C->pick_my || key != C->pick_key || cam_moved;
    if (!moved || now - C->pick_t < AC_PICK_DT) return;
    if (!render_pick_request(A->R, &C->view, A->in.mx, A->in.my)) {
        /* a request is still pending (or nothing can be picked here): try again next frame; outside the view the
           hover ends at once */
        if (A->in.mx < 0 || A->in.my < 0 || A->in.mx >= A->width || A->in.my >= A->height) A->hover_kind = PICK_NONE;
        return;
    }
    C->pick_t = now;
    C->pick_mx = A->in.mx;
    C->pick_my = A->in.my;
    C->pick_key = key;
    C->pick_cam[0] = A->cam.pos[0];
    C->pick_cam[1] = A->cam.pos[1];
    C->pick_cam[2] = A->cam.pos[2];
    C->pick_cam[3] = A->cam.yaw + 3.0 * A->cam.pitch;
}

/* ========================================================================================= actions === */
static void sync_live_settings(app *A)
{
    /* settings that only affect jobs started from now on (the rest needs a new explosion) */
    A->U.set.device = A->set.device;
    if (A->set.heavy_seconds > 0.0) A->U.set.heavy_seconds = A->set.heavy_seconds;
    if (A->set.sample_count > 0) A->U.set.sample_count = A->set.sample_count;
    if (A->set.enum_limit > 0) A->U.set.enum_limit = A->set.enum_limit;
    A->U.D = A->D;
}

static void reset_view_state(app *A)
{
    struct app_core *C = A->core;
    A->level = VIEW_UNIVERSE;
    A->gi = 0;
    A->si = 0;
    A->hover_kind = PICK_NONE;
    A->sel_kind = PICK_NONE;
    A->sel_gi = A->sel_si = A->sel_planet = 0;
    clear_word_hit(A);
    A->est_modal = false;
    A->est_in_place = false;
    A->row_edit_time = 0.0;
    C->nsw = 0;
    C->ngw = 0;
    C->pend_active = false;
    C->est_wait = false;
    C->est_wait_in_place = false;
    C->reframe_solar = false;
    C->row_keep_planet = false;
    C->ps.valid = false;
    C->on.valid = false;
}

static void layout_watch(app *A, galaxy_layout target, double t0, uint32_t ver0);

/* the universe from `text` with the settings `set` (app_explode, app_rebuild): the same field range reconfigures it
 * (galaxies and added fields kept, the explosion replays: universe_reconfigure sets a new explode_gen); another range
 * builds a new one, and the fields the user added are added again right after universe_create, before a layout request
 * (one the larger range contains already is simply found; design F18) */
static bool explode_with(app *A, const char *text, const universe_settings *set)
{
    struct app_core *C = A->core;
    const double t_explode = plat_time();
    int rc;
    if (A->ui) ui_toast_expire(A->ui, 0, true);               /* a new universe: every old toast is stale */
    C->ctx_tag = 0;
    if (A->have_universe && A->U.set.max_q == set->max_q) {
        /* the galaxies keep their places: another layout in the settings is asked for below, without blocking
           (universe_reconfigure would place it on this thread: seconds in a large universe) */
        universe_settings s = *set;
        s.layout = A->U.set.layout;
        forget_all(A);
        rc = universe_reconfigure(&A->U, text, &s);
        A->U.D = A->D;
    } else {
        uint32_t kp[64], kk[64], nk = 0, i;
        if (A->have_universe) {
            for (i = 0; i < A->U.ng && nk < 64u; i++)
                if (A->U.g[i].custom) { kp[nk] = A->U.g[i].p; kk[nk] = A->U.g[i].k; nk++; }
            forget_all(A);
            universe_destroy(&A->U);
            A->have_universe = false;
        }
        rc = universe_create(&A->U, text, set, A->D, A->pool);
        if (rc == GFX_OK) {
            A->have_universe = true;
            for (i = 0; i < nk; i++) (void)universe_add_field(&A->U, kp[i], kk[i]);
            if (nk) trace(A, "explode: %u added field%s kept over the new field range", nk, nk == 1 ? "" : "s");
        }
    }
    if (rc != GFX_OK || !have_u(A)) {
        toast(A, MSG_ERROR, "Could not create the universe: %s", gfx_err_str(rc));
        return false;
    }
    reset_view_state(A);
    A->mode = APP_EXPLORE;
    A->show_left_panel = true;
    A->explode_time = A->time > 0.0 ? A->time : 1e-6;      /* the HUD and panels slide in after the explosion */
    trace(A, "explode: %u galaxies (max_q %llu, layout %s) ready in %.1f ms", A->U.ng, (unsigned long long)A->U.set.max_q,
          universe_layout_name(A->U.set.layout), (plat_time() - t_explode) * 1000.0);

    /* the layout of the settings, when the kept galaxies are in the other one: cached positions are swapped in now, else
       a pool task places them and the wave of the explosion goes on from their new places once they are installed;
       a switch still pending from before goes on (the galaxies are the same) */
    C->lay_wait = false;
    C->lay_focus_ok = false;
    {
        galaxy_layout pend;
        if (universe_layout_pending(&A->U, &pend, NULL, NULL)) {
            layout_watch(A, pend, plat_time(), A->U.layout_version);
            A->set.layout = pend;
        } else if (A->set.layout != A->U.set.layout) {
            const double t0 = plat_time();
            const uint32_t ver0 = A->U.layout_version;
            const int r2 = universe_request_layout(&A->U, A->set.layout);
            if (r2 == UL_STARTED) layout_watch(A, A->set.layout, t0, ver0);
            else if (r2 != UL_INSTALLED) A->set.layout = A->U.set.layout;
        }
    }

    /* explosion: start near the centre and pull back to the overview while the galaxies fade in */
    double dir[3] = { 0.0, 0.42, 1.0 }, D = overview_dist(A), f[3];
    v3_normalize(dir);
    for (int i = 0; i < 3; i++) {
        A->cam.pos[i] = dir[i] * 0.2 * D;
        f[i] = -dir[i];
    }
    dir_angles(f, 0.0, &A->cam.yaw, &A->cam.pitch);
    A->cam.flying = false;
    A->cam.speed = 1.0;
    fly_overview(A, 2.1);
    C->pick_t = 0.0;

    char ng[32], sy[32], vis[32], et[64];
    fmt_u64(A->U.ng, ng, sizeof ng);
    fmt_u64(A->U.sym.m, sy, sizeof sy);
    fmt_u64(A->U.n_visible, vis, sizeof vis);
    enc_text(A, et, sizeof et);
    {
        const uint32_t n = A->U.row.n;
        /* the summary is the status line at once and a toast once the HUD has slid in (app_frame); the galaxies that
           hold the row when some cannot (M48, design F19) */
        if (A->U.sym.m == 0) {
            snprintf(C->pend_toast, sizeof C->pend_toast, "%s galaxies \xC2\xB7 your row gave no symbols (%s)%s%s", ng, et,
                     A->U.sym.note[0] ? ": " : "", A->U.sym.note);
            C->pend_toast_kind = MSG_WARN;
        } else if (A->U.n_visible < A->U.ng) {
            snprintf(C->pend_toast, sizeof C->pend_toast, "%s of %s galaxies hold your row \xC2\xB7 your row as %s %s \xC2\xB7 %s "
                     "\xC2\xB7 %u\xC3\x97%u matrices", vis, ng, sy, enc_unit(A->U.sym.kind, A->U.sym.m != 1), et, n, n);
            C->pend_toast_kind = A->U.n_visible ? MSG_INFO : MSG_WARN;
        } else {
            snprintf(C->pend_toast, sizeof C->pend_toast, "%s galaxies \xC2\xB7 your row as %s %s \xC2\xB7 %s \xC2\xB7 %u\xC3\x97%u matrices",
                     ng, sy, enc_unit(A->U.sym.kind, A->U.sym.m != 1), et, n, n);
            C->pend_toast_kind = MSG_INFO;
        }
    }
    status(A, "%s", C->pend_toast);
    {
        char t[200];
        snprintf(t, sizeof t, "Multi-Galois Field Explorer \xE2\x80\x94 %.150s", A->U.input ? A->U.input : "");
        if (!A->hidden) plat_set_title(t);
    }
    if (A->S) synth_reseed(A->S, text_hash(A->U.input));
    music_mood(A, 0.4f);
    music(A, SYN_EV_ENTER_GALAXY, 0.5f);
    trace(A, "music mood (interpretive numerology): simple sum %llu -> digital root %u -> root MIDI %u; Pythagorean "
          "root %u -> scale %u", (unsigned long long)A->U.numer.simple, numerology_digital_root(A->U.numer.simple),
          36u + 2u * numerology_digital_root(A->U.numer.simple), A->U.numer.root_pyth, A->U.numer.root_pyth % 5u);
    return true;
}

bool app_explode(app *A)
{
    if (!A || !A->core) return false;
    A->input[sizeof A->input - 1] = '\0';
    {
        /* (design F2) a text that cannot be applied (no symbols, only white space, a parse error) never builds a
           universe: the status line says why, nothing changes */
        const app_row_info *P = app_row_preview(A);
        if (P->rc != GFX_OK) {
            status(A, "Cannot explode: %s", P->why);
            return false;
        }
    }
    return explode_with(A, A->input, &A->set);
}

void app_rebuild(app *A)
{
    if (!A || !A->core) return;
    if (!have_u(A)) { (void)app_explode(A); return; }
    if (app_row_preview(A)->rc == GFX_OK) { (void)explode_with(A, A->input, &A->set); return; }
    {
        /* (F2, F7) the draft cannot be applied: rebuild on the applied row (its text and enc / nmode / fixed_n / map);
           the draft stays in the row field */
        static char text[2048];
        universe_settings s = A->set;
        snprintf(text, sizeof text, "%s", A->U.input ? A->U.input : "");
        s.enc = A->U.set.enc;
        s.nmode = A->U.set.nmode;
        s.fixed_n = A->U.set.fixed_n;
        s.map = A->U.set.map;
        (void)explode_with(A, text, &s);
    }
}

void app_add_field(app *A, uint32_t p, uint32_t k)
{
    if (!A || !A->core) return;
    if (!have_u(A)) { toast(A, MSG_WARN, "Explode a string first, then add fields"); return; }
    int r = universe_add_field(&A->U, p, k);
    if (r < 0) {
        if (r == GFX_ERR_NOT_PRIME) toast(A, MSG_ERROR, "GF(%u^%u): %u is not prime", p, k, p);
        else if (r == GFX_ERR_RANGE) toast(A, MSG_ERROR, "GF(%u^%u): k must be 1..%u and 2 <= p < 2^32", p, k, GF_MAX_K);
        else toast(A, MSG_ERROR, "GF(%u^%u): %s", p, k, gfx_err_str(r));
        return;
    }
    uint32_t gi = (uint32_t)r;
    const galaxy *g = &A->U.g[gi];
    char cnt[64];
    if (g->hidden) {
        /* (design B3.2, M20) it is added (a later row may fit it) but cannot hold this one: no selection, no flight */
        char why[200];
        app_hidden_reason(A, gi, why, sizeof why);
        toast_tag(A, MSG_WARN, A->core->ctx_tag, "%s added, but hidden: %s.", g->name, why);
        return;
    }
    pn_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);
    /* bound to the view it was made in (the overview: it faded only after 5 s, over the new galaxy's solar systems) */
    toast_tag(A, MSG_GOOD, A->core->ctx_tag, "%s added \xC2\xB7 %s solar system%s", g->name, cnt,
              (g->irr_exact_valid && g->irr_exact == 1) ? "" : "s");
    A->level = VIEW_UNIVERSE;
    leave_solar(A);
    A->sel_kind = PICK_GALAXY;
    A->sel_gi = gi;
    fly_galaxy(A, gi, 4.0);
    music(A, SYN_EV_SELECT, 0.5f);
}

static const char *layout_title(galaxy_layout L) { return L == LAYOUT_WHEEL ? "colour wheel" : "clusters"; }

/* the focused galaxy's position before a layout switch is installed (the camera then moves with it) */
static void layout_capture_focus(app *A)
{
    struct app_core *C = A->core;
    C->lay_focus_ok = A->level != VIEW_UNIVERSE && A->gi < A->U.ng;
    C->lay_focus_gi = A->gi;
    if (C->lay_focus_ok) universe_galaxy_pos(&A->U, A->gi, C->lay_focus);
}

/* A layout switch has just been installed (a swap of cached positions in app_set_layout, or a task's result in
 * universe_poll; layout review). At the universe level the camera flies to the new overview. In a galaxy, a solar
 * system or at a planet the camera, a flight's target and the planet scan move with the focused galaxy: stars and
 * planets are offsets from their galaxy, so the galaxy, its stars and its planets keep their place on screen (the other
 * galaxies move), and a flight ends where it would have ended, relative to the galaxy. */
static void layout_installed(app *A, double latency_ms)
{
    struct app_core *C = A->core;
    const galaxy_layout L = A->U.set.layout;
    const bool inside = C->lay_focus_ok && A->level != VIEW_UNIVERSE && A->gi == C->lay_focus_gi && A->gi < A->U.ng;
    const double t_cam = plat_time();
    char ng[32];
    A->set.layout = L;
    if (inside) {
        double after[3], d[3];
        universe_galaxy_pos(&A->U, A->gi, after);
        v3_sub(d, after, C->lay_focus);
        for (int i = 0; i < 3; i++) {
            A->cam.pos[i] += d[i];
            A->cam.target[i] += d[i];
            C->ps.pos[i] += d[i];                             /* the planet scan's camera position: still valid */
            if (C->fl.active) C->fl.target[i] += d[i];
        }
    } else {
        fly_overview(A, 2.0);                                 /* the universe level: a smooth flight to the new overview */
    }
    C->lay_focus_ok = false;
    /* hover picks were made against the old positions: pick again at once; a galaxy hovered at the universe level is
       somewhere else now */
    C->pick_t = 0.0;
    C->pick_cam[0] = NAN;
    if (A->hover_kind == PICK_GALAXY && !(inside && A->hover_gi == A->gi)) A->hover_kind = PICK_NONE;
    if (A->ui) ui_toast_expire_tag(A->ui, AC_LAYOUT_TAG);     /* "placing ..." makes way */
    toast_tag(A, MSG_INFO, AC_LAYOUT_TAG, "Galaxy layout: %s", layout_title(L));
    fmt_u64(A->U.ng, ng, sizeof ng);
    if (A->U.layout_task_ms > 0.0)
        trace(A, "layout %s: %s galaxies placed in %.2f ms on a worker, %.2f ms on the main thread (snapshot + install) "
              "+ %.2f ms camera, installed %.1f ms after the request (universe radius %.0f)", universe_layout_name(L), ng,
              A->U.layout_task_ms, A->U.layout_main_ms, (plat_time() - t_cam) * 1000.0, latency_ms, A->U.radius);
    else
        trace(A, "layout %s: %s galaxies, cached positions swapped in %.2f ms on the main thread + %.2f ms camera "
              "(universe radius %.0f)", universe_layout_name(L), ng, A->U.layout_main_ms, (plat_time() - t_cam) * 1000.0,
              A->U.radius);
}

/* after universe_poll while a switch is pending: installed, cancelled (the progress bar's Cancel) or failed; a switch
 * that takes longer than 0.15 s gets a toast (the progress bar shows how far it is) */
static void layout_poll(app *A, double now)
{
    struct app_core *C = A->core;
    galaxy_layout pend;
    uint32_t n = 0;
    if (universe_layout_pending(&A->U, &pend, NULL, &n)) {
        if (!C->lay_toasted && now - C->lay_t0 > 0.15) {
            char ng[32];
            fmt_u64(n, ng, sizeof ng);
            C->lay_toasted = true;
            if (A->ui) ui_toast_expire_tag(A->ui, AC_LAYOUT_TAG);
            toast_tag(A, MSG_INFO, AC_LAYOUT_TAG, "Galaxy layout: placing %s galaxies for the %s\xE2\x80\xA6 (the progress bar "
                      "shows how far; you can go on exploring)", ng, layout_title(pend));
        }
        return;
    }
    C->lay_wait = false;
    if (A->U.layout_version != C->lay_ver0 && A->U.set.layout == C->lay_target) {
        layout_installed(A, (now - C->lay_t0) * 1000.0);
        return;
    }
    /* the galaxies stay where they are */
    A->set.layout = A->U.set.layout;
    C->lay_focus_ok = false;
    if (A->ui) ui_toast_expire_tag(A->ui, AC_LAYOUT_TAG);
    if (A->U.layout_rc == GFX_ERR_CANCELLED)
        toast_tag(A, MSG_INFO, AC_LAYOUT_TAG, "Galaxy layout: placing the %s was cancelled \xC2\xB7 still %s",
                  layout_title(C->lay_target), layout_title(A->U.set.layout));
    else
        toast(A, MSG_ERROR, "Galaxy layout: the %s could not be placed (%s)", layout_title(C->lay_target),
              gfx_err_str(A->U.layout_rc));
    trace(A, "layout %s: not installed (%s) after %.1f ms", universe_layout_name(C->lay_target),
          gfx_err_str(A->U.layout_rc), (now - C->lay_t0) * 1000.0);
}

/* wait for a switch started in the universe (app_explode, app_set_layout): the app installs it in layout_poll */
static void layout_watch(app *A, galaxy_layout target, double t0, uint32_t ver0)
{
    struct app_core *C = A->core;
    C->lay_wait = true;
    C->lay_toasted = false;
    C->lay_target = target;
    C->lay_t0 = t0;
    C->lay_ver0 = ver0;
}

void app_set_layout(app *A, galaxy_layout L)
{
    if (!A || !A->core || (unsigned)L >= (unsigned)LAYOUT_COUNT) return;
    struct app_core *C = A->core;
    const char *name = layout_title(L);
    if (!have_u(A)) { A->set.layout = L; status(A, "Galaxy layout: %s", name); return; }
    {
        galaxy_layout pend;
        float pr = 0.0f;
        if (universe_layout_pending(&A->U, &pend, &pr, NULL)) {
            /* one switch at a time: the galaxies are being placed (the progress bar shows it; its Cancel stops it) */
            if (A->ui) ui_toast_expire_tag(A->ui, AC_LAYOUT_TAG);
            toast_tag(A, MSG_INFO, AC_LAYOUT_TAG, "Galaxy layout: still placing the %s (%.0f %%) \xC2\xB7 Cancel in the "
                      "progress bar stops it", layout_title(pend), (double)pr * 100.0);
            C->lay_toasted = true;
            return;
        }
    }
    A->set.layout = L;                                        /* the next explosion (and Apply in Settings) keeps it */
    if (A->ui) ui_toast_expire_tag(A->ui, AC_LAYOUT_TAG);     /* the toast of an earlier switch makes way */
    if (A->U.set.layout == L) { toast_tag(A, MSG_INFO, AC_LAYOUT_TAG, "Galaxy layout: %s", name); return; }
    /* positions only, never on this thread: no chain is recomputed and no job is touched; cached positions of L (an
       earlier switch, no field added since) are swapped in at once, otherwise a pool task places the galaxies and
       layout_poll installs them */
    layout_capture_focus(A);
    const double t0 = plat_time();
    const uint32_t ver0 = A->U.layout_version;
    const int rc = universe_request_layout(&A->U, L);
    if (rc == UL_INSTALLED) {
        layout_installed(A, (plat_time() - t0) * 1000.0);
        return;
    }
    if (rc == UL_STARTED) {
        char ng[32];
        layout_watch(A, L, t0, ver0);
        fmt_u64(A->U.ng, ng, sizeof ng);
        trace(A, "layout %s: placing %s galaxies on a worker (%.2f ms on the main thread for the request)",
              universe_layout_name(L), ng, (plat_time() - t0) * 1000.0);
        return;
    }
    C->lay_focus_ok = false;
    A->set.layout = A->U.set.layout;
    toast(A, MSG_ERROR, "Galaxy layout: %s (%s)", name, rc < 0 ? gfx_err_str(rc) : "busy");
}

bool app_layout_pending(const app *A, galaxy_layout *target)
{
    return A && A->core && have_u(A) && universe_layout_pending(&A->U, target, NULL, NULL);
}

void app_framestat(app *A, char *buf, size_t cap)
{
    if (!A || !A->core || !buf || !cap) return;
    struct app_core *C = A->core;
    snprintf(buf, cap, "%llu frames since the last report: longest %.1f ms (frame %llu), mean %.1f ms, %llu longer than 50 ms",
             (unsigned long long)C->fs_n, C->fs_max * 1000.0, (unsigned long long)C->fs_max_frame,
             C->fs_n ? C->fs_sum / (double)C->fs_n * 1000.0 : 0.0, (unsigned long long)C->fs_over);
    C->fs_n = C->fs_over = C->fs_max_frame = 0;
    C->fs_max = C->fs_sum = 0.0;
}

void app_framelog(app *A, uint32_t frames)
{
    if (A && A->core) A->core->framelog_left = frames;
}

void app_select_galaxy(app *A, uint32_t gi)
{
    if (!A || !gal(A, gi) || A->U.g[gi].hidden) return;     /* a hidden galaxy is never selected (design B3.2) */
    A->sel_kind = PICK_GALAXY;
    A->sel_gi = gi;
    A->sel_si = 0;
    A->sel_planet = 0;
    music(A, SYN_EV_SELECT, 0.4f);
}

static void enter_galaxy(app *A, uint32_t gi)
{
    struct app_core *C = A->core;
    bool changed = A->level != VIEW_GALAXY || A->gi != gi;
    if (A->gi != gi || A->level == VIEW_SOLAR) leave_solar(A);
    A->level = VIEW_GALAXY;
    A->gi = gi;
    /* the galaxy itself is the context, not a selection (a selection ring around the whole disk would only
       clutter the view); right-drag orbits its centre (orbit_target) */
    if (!(A->sel_kind == PICK_SOLAR && A->sel_gi == gi)) A->sel_kind = PICK_NONE;
    A->show_left_panel = true;
    C->reframe_solar = false;
    fly_galaxy(A, gi, 2.2);
    if (changed) {
        music(A, SYN_EV_ENTER_GALAXY, 0.7f);
        music_mood(A, 0.45f);
        const galaxy *g = gal(A, gi);
        if (g && (g->state == GS_COMPLETE || g->state == GS_PARTIAL) && g->solars) {
            char n[32], a[32], b[32];
            fmt_u64(g->n_solar, n, sizeof n);
            fmt_u64(g->n_loops, a, sizeof a);
            fmt_u64(g->n_blocked, b, sizeof b);
            status(A, "%s: %s solar system%s \xC2\xB7 %s %s \xC2\xB7 %s blocked \xC2\xB7 double-click a star (or a row) to open it",
                   g->name, n, g->n_solar == 1 ? "" : "s", a,
                   (g->n_loops && g->n_fixed == g->n_loops) ? (g->n_loops == 1 ? "fixed point" : "fixed points")
                                                           : (g->n_loops == 1 ? "ring" : "rings"), b);
        }
    }
}

/* the status line of the open estimate dialog, from A->est (leftovers review: "Sample fewer" and the measurement that
   replaces a cost model changed the dialog but left the status line with the first estimate) */
void app_estimate_status(app *A)
{
    const galaxy *g;
    char et[64];
    if (!A || !A->core || A->est_gi >= A->U.ng) return;
    g = gal(A, A->est_gi);
    if (!g) return;
    pn_duration(A->est.est_seconds, et, sizeof et);     /* "%.3g s" printed 1.35e+03 s (leftovers) */
    status(A, "%s: estimated %s%s%s on the %s - confirm to compute", g->name, A->est.rate_bound ? "up to " : "", et,
           A->est.rate_model ? " (cost model)" : "", A->est.device == BATCH_GPU ? "GPU" : "CPU");
}

void app_open_galaxy(app *A, uint32_t gi, bool confirmed)
{
    if (!A || !A->core) return;
    galaxy *g = gal(A, gi);
    if (!g) return;
    if (g->hidden) {
        /* (design B3.2, M21) it cannot hold the row: never opened, nothing folds by accident */
        char why[200];
        app_hidden_reason(A, gi, why, sizeof why);
        toast(A, MSG_WARN, "%s is hidden: %s.", g->name, why);
        return;
    }
    A->est_in_place = false;                                  /* this open's dialog (if any) is not a recompute */
    A->core->est_wait_in_place = false;
    sync_live_settings(A);
    universe_restore_listing(&A->U, gi);                   /* a released listing (maybe_trim) comes back, nothing computed */
    bool needs_work = g->state == GS_IDLE || g->state == GS_PARTIAL || g->state == GS_ERROR;
    A->core->est_wait = false;
    if (!confirmed && needs_work) {
        /* the estimate's throughput benchmark runs as a task, so the first open of a large field does not freeze the
           frame (~0.1 s, up to 0.5 s); the open continues when it is done (app_frame). Scripted runs measure in place
           so that tours stay frame-exact. */
        if ((!A->script || A->core->async_est) && universe_estimate_prepare(&A->U, gi)) {
            A->core->est_wait = true;
            A->core->est_wait_gi = gi;
            A->sel_kind = PICK_GALAXY;
            A->sel_gi = gi;
            status(A, "%s: measuring the throughput for the time estimate\xE2\x80\xA6", g->name);
            return;
        }
        universe_estimate(&A->U, gi, &A->est);
        g = gal(A, gi);
        trace(A, "estimate for %s (%s, heavy above %.3g s):\n%s", g->name, A->est.heavy ? "heavy" : "light",
              A->U.set.heavy_seconds, A->est.text);
        if (A->est.heavy) {
            A->est_modal = true;
            A->est_gi = gi;
            A->sel_kind = PICK_GALAXY;
            A->sel_gi = gi;
            app_estimate_status(A);
            music(A, SYN_EV_WARNING, 0.4f);
            return;
        }
    }
    if (A->est_modal && A->est_gi == gi) A->est_modal = false;
    if (needs_work) {
        int rc;
        /* "Use CPU" / "Use GPU" of the estimate dialog apply to this galaxy only: the job copies the settings when it
           is submitted, so the universe's device goes back to the setting right after */
        if (A->open_device_once >= 0 && A->open_device_once <= (int)BATCH_AUTO) A->U.set.device = (batch_device)A->open_device_once;
        rc = universe_open_galaxy(&A->U, gi);
        A->U.set.device = A->set.device;
        A->open_device_once = -1;
        g = gal(A, gi);
        if (rc != GFX_OK) {
            toast(A, MSG_ERROR, "%s: %s", g->name, gfx_err_str(rc));
            return;
        }
        watch_galaxy(A, gi);
        char cnt[64];
        if (g->solars && g->n_solar) {
            const uint32_t rest = g->n_solar - (g->summaries_done < g->n_solar ? g->summaries_done : g->n_solar);
            fmt_u64(rest, cnt, sizeof cnt);
            status(A, "%s: summarising the remaining %s solar system%s", g->name, cnt, rest == 1 ? "" : "s");
        } else if (g->k == 1) {
            status(A, "%s: computing its one solar system (the integers mod %u)", g->name, g->p);
        } else if (g->irr_exact_valid && g->irr_exact == 1) {
            status(A, "%s: listing its one solar system and computing its chain", g->name);
        } else if (g->irr_exact_valid && g->irr_exact <= A->U.set.enum_limit) {
            fmt_u64(g->irr_exact, cnt, sizeof cnt);
            status(A, "%s: listing all %s solar systems and computing their chains", g->name, cnt);
        } else {
            fmt_u64(A->U.set.sample_count, cnt, sizeof cnt);
            status(A, "%s: listing a deterministic sample of %s solar systems and computing their chains", g->name, cnt);
        }
    }
    enter_galaxy(A, gi);
}

void app_select_solar(app *A, uint32_t gi, uint32_t si)
{
    if (!A || !sol(A, gi, si)) return;
    A->sel_kind = PICK_SOLAR;
    A->sel_gi = gi;
    A->sel_si = si;
    A->sel_planet = 0;
    music(A, SYN_EV_SELECT, 0.4f);
}

void app_open_solar(app *A, uint32_t gi, uint32_t si)
{
    if (!A || !A->core) return;
    struct app_core *C = A->core;
    galaxy *g = gal(A, gi);
    if (!g) return;
    if (g->hidden) { app_open_galaxy(A, gi, false); return; }   /* refused there, with the reason */
    if (!universe_galaxy_listed(g)) {
        /* not listed yet: open the galaxy first, the solar system follows when the list arrives (a galaxy listed
           before a row change - GS_IDLE with its listing kept - opens its solar systems at once) */
        C->pend_active = true;
        C->pend_by_index = true;
        C->pend_gi = gi;
        C->pend_si = si;
        C->pend_label[0] = '\0';
        app_open_galaxy(A, gi, false);
        return;
    }
    if (si >= g->n_solar) return;
    sync_live_settings(A);
    int rc = universe_open_solar(&A->U, gi, si);
    g = gal(A, gi);
    solar *s = sol(A, gi, si);
    if (rc != GFX_OK || !s) {
        toast(A, MSG_ERROR, "%s %s: %s", g->name, s ? s->label : "?", gfx_err_str(rc));
        return;
    }
    if (s->state == SS_COMPUTING) watch_solar(A, gi, si, W_OPEN);
    bool changed = A->level != VIEW_SOLAR || A->gi != gi || A->si != si;
    if (changed) clear_word_hit(A);
    A->level = VIEW_SOLAR;
    A->gi = gi;
    A->si = si;
    A->sel_kind = PICK_SOLAR;
    A->sel_gi = gi;
    A->sel_si = si;
    A->sel_planet = 0;
    A->show_inspector = true;
    if (changed) A->tab = TAB_OVERVIEW;
    C->ps.valid = false;
    fly_solar(A, gi, si);
    C->reframe_solar = s->state != SS_READY;
    if (s->state == SS_READY) {
        char oc[200];
        outcome_text(s, oc, sizeof oc);
        status(A, "%s %s: %s", g->name, sname(g, s), oc);
    } else {
        status(A, "%s %s: computing the chain, streams and words", g->name, sname(g, s));
    }
    if (changed) {
        music(A, SYN_EV_ENTER_SOLAR, 0.7f);
        music_mood(A, 0.5f);
        if (A->S) synth_reseed(A->S, solar_seed(A, g, s));
    }
}

void app_set_async_estimate(app *A, bool on)
{
    if (A && A->core) A->core->async_est = on;
}

bool app_estimate_waiting(const app *A) { return A && A->core && A->core->est_wait; }

void app_open_solar_label(app *A, uint32_t gi, const char *label)
{
    if (!A || !A->core || !label) return;
    struct app_core *C = A->core;
    galaxy *g = gal(A, gi);
    if (!g) return;
    if (g->hidden) { app_open_galaxy(A, gi, false); return; }   /* refused there, with the reason */
    if (universe_galaxy_listed(g)) {
        uint32_t si;
        if (app_find_solar(A, gi, label, &si)) app_open_solar(A, gi, si);
        else toast(A, MSG_ERROR, "%s: no solar system \"%s\"", g->name, label);
        return;
    }
    C->pend_active = true;
    C->pend_by_index = false;
    C->pend_gi = gi;
    snprintf(C->pend_label, sizeof C->pend_label, "%s", label);
    app_open_galaxy(A, gi, false);
}

static void select_planet_ex(app *A, uint32_t planet, bool fly_there, bool switch_tab)
{
    const solar *s = app_focused_solar(A);
    if (!s) { status(A, "No computed solar system is open"); return; }
    if (planet >= s->chain.count) {
        char a[32];
        fmt_u64(s->chain.count, a, sizeof a);
        status(A, "Planet %u does not exist (the chain has %s planet%s)", planet, a, s->chain.count == 1 ? "" : "s");
        return;
    }
    A->sel_kind = PICK_PLANET;
    A->sel_gi = A->gi;
    A->sel_si = A->si;
    A->sel_planet = planet;
    if (switch_tab) {
        A->tab = TAB_PLANET;
        A->show_inspector = true;
    }
    if (fly_there) {
        fly_planet(A, planet);
        /* the user flies on: the solar system's insight toast has had its moment (the Overview tab keeps it) and would
           sit over the planet now framed (a word hit's second planet at 1920x1080); errors and other untagged toasts stay */
        if (A->ui) ui_toast_expire(A->ui, 0u, false);
    }
    A->core->reframe_solar = false;
    music(A, SYN_EV_SELECT, 0.35f);
}

void app_select_planet(app *A, uint32_t planet, bool fly_there)
{
    if (!A || !A->core) return;
    select_planet_ex(A, planet, fly_there, true);
}

void app_fly_to_selection(app *A)
{
    if (!A || !A->core || !have_u(A)) return;
    switch (A->sel_kind) {
    case PICK_GALAXY:
        if (A->level != VIEW_UNIVERSE && A->sel_gi == A->gi) fly_galaxy(A, A->gi, 2.2);
        else app_open_galaxy(A, A->sel_gi, false);
        break;
    case PICK_SOLAR:
        if (A->level == VIEW_SOLAR && A->sel_gi == A->gi && A->sel_si == A->si) fly_solar(A, A->gi, A->si);
        else app_open_solar(A, A->sel_gi, A->sel_si);
        break;
    case PICK_PLANET:
        if (A->level == VIEW_SOLAR && A->sel_gi == A->gi && A->sel_si == A->si) fly_planet(A, A->sel_planet);
        break;
    default:
        if (A->level == VIEW_SOLAR) fly_solar(A, A->gi, A->si);
        else if (A->level == VIEW_GALAXY) fly_galaxy(A, A->gi, 2.2);
        break;
    }
}

/* how clear a camera spot is: min over the listed galaxies of distance / (3 x radius) (>= 1: every one of them is at
 * least 2 of its radii away from its surface) */
static double pullback_score(const universe *U, const uint32_t *near, uint32_t nn, const double c[3], const double dir[3],
                             double dist)
{
    double p[3], s = 1e30;
    for (int i = 0; i < 3; i++) p[i] = c[i] + dir[i] * dist;
    for (uint32_t j = 0; j < nn; j++) {
        const galaxy *h = &U->g[near[j]];
        const double r = (double)h->radius > 1.0 ? (double)h->radius : 1.0, v = v3_dist(p, h->pos) / (3.0 * r);
        if (v < s) s = v;
    }
    return s;
}

/* Galaxy -> universe (Backspace) pulls back to *dist from the galaxy at c along the current view axis. In a dense
 * region that spot can lie next to another galaxy (clusters, layout review: back from a solar system of GF(2^8) the
 * camera stopped 290 units from the surface of GF(13^3), which filled a quarter of the frame). Then the direction turns
 * toward the overview direction in eighths, at that distance and then at twice it, until every other galaxy is at
 * least 2 of its radii away from the camera; failing that, the clearest of those spots. Returns false (fly as before)
 * when the current direction is clear or nothing clearer is found, true with the direction in dir and *dist set.
 * One pass over the galaxies (those that can come that close to a candidate), then 17 candidates against them. */
static bool pullback_dir(const app *A, uint32_t gi, const double c[3], double dir[3], double *dist)
{
    const universe *U = &A->U;
    const double D = *dist;
    double cur[3], ov[3], best[3], best_d = D, best_s, s;
    uint32_t *near, nn = 0;
    bool found = false;
    v3_sub(cur, A->cam.pos, c);
    if (!v3_normalize(cur)) return false;
    memcpy(best, cur, sizeof best);
    near = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)U->ng);
    if (!near) return false;
    for (uint32_t i = 0; i < U->ng; i++) {
        const galaxy *h = &U->g[i];
        if (i != gi && v3_dist(h->pos, c) < 2.0 * D + 3.0 * (double)h->radius) near[nn++] = i;
    }
    best_s = pullback_score(U, near, nn, c, cur, D);
    if (best_s < 1.0) {
        overview_dir(A, ov);
        for (int m = 1; m <= 2 && best_s < 1.0; m++)
            for (int k = (m == 1 ? 1 : 0); k <= 8; k++) {
                double d3[3];
                v3_slerp(cur, ov, (double)k / 8.0, d3);
                s = pullback_score(U, near, nn, c, d3, D * (double)m);
                if (s > best_s) {
                    best_s = s;
                    memcpy(best, d3, sizeof best);
                    best_d = D * (double)m;
                    found = true;
                }
                if (s >= 1.0) break;
            }
    }
    free(near);
    if (!found) return false;
    memcpy(dir, best, sizeof best);
    *dist = best_d;
    return true;
}

void app_go_up(app *A)
{
    if (!A || !A->core || !have_u(A)) return;
    struct app_core *C = A->core;
    C->reframe_solar = false;
    if (A->level == VIEW_SOLAR) {
        if (A->sel_kind == PICK_PLANET) {                     /* planet -> solar system */
            A->sel_kind = PICK_SOLAR;
            A->sel_gi = A->gi;
            A->sel_si = A->si;
            fly_solar(A, A->gi, A->si);
            return;
        }
        A->level = VIEW_GALAXY;                               /* solar system -> galaxy */
        A->sel_kind = PICK_SOLAR;
        A->sel_gi = A->gi;
        A->sel_si = A->si;
        leave_solar(A);
        fly_galaxy(A, A->gi, 2.2);
        music_mood(A, 0.45f);
        return;
    }
    if (A->level == VIEW_GALAXY) {                            /* galaxy -> universe: pull back from it */
        const galaxy *g = gal(A, A->gi);
        A->level = VIEW_UNIVERSE;
        A->sel_kind = PICK_GALAXY;
        A->sel_gi = A->gi;
        if (g) {
            double c[3], dir[3], D = fmax(10.0 * (double)g->radius, 3000.0);
            universe_galaxy_pos(&A->U, A->gi, c);
            if (pullback_dir(A, A->gi, c, dir, &D)) {
                C->fl.active = false;                         /* a new flight along that direction, not a retarget */
                fly(A, c, D, dir, 0.0);
            } else {
                fly(A, c, D, NULL, 0.0);
            }
        }
        music_mood(A, 0.4f);
        return;
    }
    A->sel_kind = PICK_NONE;                                  /* universe: drop the selection */
}

void app_go_home(app *A)
{
    if (!A || !A->core || !have_u(A)) return;
    A->level = VIEW_UNIVERSE;
    A->sel_kind = PICK_NONE;
    leave_solar(A);
    A->core->reframe_solar = false;
    A->core->est_wait = false;                                /* a galaxy open waiting for its estimate is dropped */
    fly_overview(A, 2.0);
    music_mood(A, 0.4f);
    {
        char ng[32], vis[32];
        fmt_u64(A->U.ng, ng, sizeof ng);
        fmt_u64(A->U.n_visible, vis, sizeof vis);
        if (A->U.n_visible < A->U.ng)          /* M48: the galaxies that hold the row (design F19) */
            status(A, "Universe overview \xC2\xB7 %s of %s galaxies hold your row \xC2\xB7 double-click a galaxy (or pick it in the "
                   "list) to open it", vis, ng);
        else
            status(A, "Universe overview \xC2\xB7 %s galaxies \xC2\xB7 double-click a galaxy (or pick it in the list) to open it", ng);
    }
}

void app_set_word_hit(app *A, int stream, int32_t hit)
{
    if (!A || !A->core) return;
    if (stream < 0 || hit < 0) { clear_word_hit(A); return; }
    const solar *s = app_focused_solar(A);
    if (!s) { toast(A, MSG_ERROR, "no computed solar system is open"); return; }
    if (stream >= (int)XS_COUNT || (size_t)hit >= s->hits[stream].n) {
        toast(A, MSG_ERROR, "no word hit %d in stream %d (it has %u)", (int)hit, stream,
              stream < (int)XS_COUNT ? (unsigned)s->hits[stream].n : 0u);
        return;
    }
    const xstream *X = &s->xs[stream];
    const dict_hit *h = &s->hits[stream].v[hit];
    if (!X->text || !X->text_len) { toast(A, MSG_ERROR, "stream %d has no letters", stream); return; }
    if (!word_planets_reserve(A, (uint32_t)h->len + 1u)) { toast(A, MSG_ERROR, "out of memory"); return; }
    uint32_t n = 0;
    for (uint32_t j = 0; j < h->len; j++) {
        uint64_t pos = h->pos + j;
        if (pos >= X->text_len) {
            if (!X->cyclic) break;
            pos %= X->text_len;
        }
        uint32_t planet = 0, slot = 0;
        xstream_locate(X, pos, &planet, &slot);
        bool dup = false;
        for (uint32_t k = 0; k < n; k++)
            if (A->word_planets[k] == planet) { dup = true; break; }
        if (!dup && planet < s->chain.count) A->word_planets[n++] = planet;
    }
    A->word_stream = stream;
    A->word_hit = hit;
    A->n_word_planets = n;
    if (n) {
        select_planet_ex(A, A->word_planets[0], false, false);
        fly_word(A);
        if (A->ui) ui_toast_expire(A->ui, 0u, false);          /* as select_planet_ex: the flight frames the hit */
    }
    {
        const dict *D = A->U.D ? A->U.D : A->D;
        const char *word = D ? dict_word(D, h->id) : NULL;
        if (n == 1)
            status(A, "%s: \"%s\" at letter %llu on planet %u", xs_name((xs_kind)stream), word ? word : "?",
                   (unsigned long long)h->pos, A->word_planets[0]);
        else if (n > 1)
            status(A, "%s: \"%s\" at letter %llu spans planets %u..%u", xs_name((xs_kind)stream), word ? word : "?",
                   (unsigned long long)h->pos, A->word_planets[0], A->word_planets[n - 1]);
    }
    music(A, SYN_EV_SELECT, 0.5f);
}

void app_extend_backward(app *A)
{
    if (!A || !A->core) return;
    const solar *s = app_focused_solar(A);
    const galaxy *g = gal(A, A->gi);
    if (!s || !g) { toast(A, MSG_ERROR, "open a computed solar system first"); return; }
    int rc = universe_extend_backward(&A->U, A->gi, A->si, 0);
    if (rc == GFX_ERR_UNSUPPORTED) {
        if (s->chain.status == CH_LOOP) toast(A, MSG_WARN, "%s %s is a ring: loops have no root (SPEC 3.3)", g->name, sname(g, s));
        else toast(A, MSG_WARN, "%s %s: the backward walk needs a blocked or capped chain of the inverse rule", g->name, sname(g, s));
        return;
    }
    if (rc != GFX_OK) { toast(A, MSG_ERROR, "%s %s: %s", g->name, sname(g, s), gfx_err_str(rc)); return; }
    if (s->chain.back_root_found) { status(A, "%s %s: the root is already known", g->name, sname(g, s)); return; }
    watch_solar(A, A->gi, A->si, W_EXTEND);
    A->core->reframe_solar = true;                            /* cleared when the user moves the camera */
    status(A, "%s %s: walking back to the root ...", g->name, sname(g, s));
}

void app_screenshot(app *A, const char *path)
{
    if (!A) return;
    snprintf(A->shot_path, sizeof A->shot_path, "%s", (path && path[0]) ? path : "*");
}

static void shot_task(void *arg)
{
    shot_job *J = (shot_job *)arg;
    J->rc = render_png_encode(J->path, J->rgb, J->w, J->h);
}

static void do_screenshot(app *A)
{
    char path[600];
    if (strcmp(A->shot_path, "*") == 0) {
        time_t t = time(NULL);
        struct tm *lt = localtime(&t);
        char stamp[32] = "00000000_000000";
        if (lt) strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", lt);
        const char *dir = gfx_exe_dir();
        snprintf(path, sizeof path, "%smgfe_%s.png", dir ? dir : "", stamp);
        for (int k = 2; k < 100; k++) {
            FILE *f = fopen(path, "rb");
            if (!f) break;
            fclose(f);
            snprintf(path, sizeof path, "%smgfe_%s_%d.png", dir ? dir : "", stamp, k);
        }
    } else {
        snprintf(path, sizeof path, "%s", A->shot_path);
    }
    A->shot_path[0] = '\0';
    {
        /* the readback stays here (the frame just drawn); the PNG encoding (0.1 s at 1080p, up to 0.9 s at 4K) runs as
           a pool task, and the toast comes when it is written (shots_poll). Without a free slot or a pool: in place. */
        struct app_core *C = A->core;
        int slot = -1;
        for (int i = 0; i < 4 && C; i++) if (!C->shots[i]) { slot = i; break; }
        if (slot >= 0 && A->pool) {
            shot_job *J = (shot_job *)calloc(1, sizeof *J);
            if (J && render_capture(A->R, &J->rgb, &J->w, &J->h) == 0) {
                snprintf(J->path, sizeof J->path, "%s", path);
                J->task = gfx_task_submit(A->pool, shot_task, J);
                if (J->task) {
                    C->shots[slot] = J;
                    return;
                }
            }
            if (J) free(J->rgb);
            free(J);
        }
    }
    int rc = render_save_png(A->R, path);
    if (rc == 0) toast(A, MSG_GOOD, "Screenshot saved: %s", path);
    else toast(A, MSG_ERROR, "Screenshot failed (%d): %s", rc, path);
}

/* finished screenshot tasks: their toasts (wait = true: every pending one, at shutdown) */
static void shots_poll(app *A, bool wait)
{
    struct app_core *C = A ? A->core : NULL;
    if (!C) return;
    for (int i = 0; i < 4; i++) {
        shot_job *J = C->shots[i];
        if (!J) continue;
        if (!wait && !gfx_task_done(J->task)) continue;
        gfx_task_wait(J->task);
        gfx_task_release(J->task);
        if (!wait) {
            if (J->rc == 0) toast(A, MSG_GOOD, "Screenshot saved: %s", J->path);
            else toast(A, MSG_ERROR, "Screenshot failed (%d): %s", J->rc, J->path);
        }
        free(J->rgb);
        free(J);
        C->shots[i] = NULL;
    }
}

const solar *app_focused_solar(const app *A)
{
    if (!A || A->level != VIEW_SOLAR) return NULL;
    const galaxy *g = gal_c(A, A->gi);
    if (!g || !g->solars || A->si >= g->n_solar) return NULL;
    const solar *s = &g->solars[A->si];
    return s->state == SS_READY ? s : NULL;
}

const galaxy *app_focused_galaxy(const app *A)
{
    if (!A || A->level < VIEW_GALAXY) return NULL;
    return gal_c(A, A->gi);
}

/* ================================================================================ lookups (script) === */
static void squash(const char *s, char *out, size_t n)
{
    size_t o = 0;
    for (; s && *s && o + 1 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (isspace(c)) continue;
        out[o++] = (char)tolower(c);
    }
    out[o] = '\0';
}

static bool all_digits(const char *s)
{
    if (!s || !*s) return false;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s)) return false;
    return true;
}

bool app_find_galaxy(const app *A, const char *name, uint32_t *gi)
{
    if (!have_u(A) || !name || !gi) return false;
    char key[128], nm[64];
    squash(name, key, sizeof key);
    if (!key[0]) return false;
    for (uint32_t i = 0; i < A->U.ng; i++) {
        squash(A->U.g[i].name, nm, sizeof nm);
        if (strcmp(nm, key) == 0) { *gi = i; return true; }
    }
    if (all_digits(key)) {
        unsigned long long v = strtoull(key, NULL, 10);
        if (v < A->U.ng) { *gi = (uint32_t)v; return true; }
        return false;
    }
    search_result res[16];
    size_t n = universe_search(&A->U, name, res, 16);
    for (size_t i = 0; i < n; i++)
        if (res[i].kind == SR_GALAXY && res[i].gi < A->U.ng) { *gi = res[i].gi; return true; }
    return false;
}

bool app_find_solar(const app *A, uint32_t gi, const char *label, uint32_t *si)
{
    const galaxy *g = gal_c(A, gi);
    if (!g || !g->solars || !label || !si) return false;
    char key[160], t[160];
    squash(label, key, sizeof key);
    if (!key[0]) return false;
    for (uint32_t i = 0; i < g->n_solar; i++) {
        squash(g->solars[i].label, t, sizeof t);
        if (strcmp(t, key) == 0) { *si = i; return true; }
    }
    for (uint32_t i = 0; i < g->n_solar; i++) {
        squash(g->solars[i].form, t, sizeof t);
        if (strcmp(t, key) == 0) { *si = i; return true; }
    }
    {
        uint32_t f[GF_MAX_K + 1], k = 0;
        memset(f, 0, sizeof f);
        if (poly_parse(g->p, label, f, &k) == GFX_OK && k == g->k) {
            for (uint32_t i = 0; i < g->n_solar; i++)
                if (memcmp(g->solars[i].irr, f, sizeof(uint32_t) * (k + 1u)) == 0) { *si = i; return true; }
        }
    }
    if (all_digits(key)) {
        unsigned long long v = strtoull(key, NULL, 10);
        if (v < g->n_solar) { *si = (uint32_t)v; return true; }
    }
    return false;
}

/* ================================================================================ script helpers === */
bool app_busy(const app *A)
{
    if (!A || !A->core) return false;
    if (A->core->pend_active || A->core->est_wait || A->est_measuring) return true;
    return have_u(A) && universe_busy(&A->U, NULL, NULL, 0);
}

void app_camera_place(app *A, const double pos[3], double yaw, double pitch)
{
    if (!A || !A->core) return;
    A->core->fl.active = false;
    A->core->reframe_solar = false;
    A->cam.flying = false;
    memcpy(A->cam.pos, pos, sizeof A->cam.pos);
    A->cam.yaw = yaw;
    A->cam.pitch = clampd(pitch, -AC_PITCH_LIM, AC_PITCH_LIM);
}

void app_key_inject(app *A, int vk, bool ctrl, bool shift, bool alt)
{
    if (!A || !A->core || vk <= 0 || vk > 255) return;
    struct app_core *C = A->core;
    if (C->nsim < (int)(sizeof C->sim_vk / sizeof C->sim_vk[0])) C->sim_vk[C->nsim++] = vk;
    C->sim_ctrl |= ctrl;
    C->sim_shift |= shift;
    C->sim_alt |= alt;
}

void app_mouse_inject(app *A, int x, int y, bool dbl)
{
    if (!A || !A->core) return;
    A->core->sim_mx = x;
    A->core->sim_my = y;
    A->core->sim_dbl = dbl;
    A->core->sim_mouse = 3;
}

void app_mouse_hold(app *A, int x, int y, bool on)
{
    if (!A || !A->core) return;
    A->core->sim_hold = on;
    A->core->hold_mx = x;
    A->core->hold_my = y;
    A->core->pick_t = 0.0;                                   /* pick at once */
}

/* ======================================================================================== row editor === */
/* The row field at the top left (app_panels_seed.c) edits A->input and A->set's enc / nmode / fixed_n / map: the draft.
 * The applied row is A->U.input with A->U.set's. app_row_preview classifies the draft (design B5.1, B5.5):
 *   none     the draft is the applied row
 *   invalid  no symbols, only white space, a number too large, no ASCII character: never applied (the field is red)
 *   waiting  valid, but applying it would move the user (the open galaxy cannot hold it, or none can) or start heavy
 *            work (the open galaxy's recompute, or the open solar chain, above heavy_seconds): Enter or Apply applies
 *   pending  valid and harmless: applies by itself 0.7 s after the last keystroke (app_row_frame), or on Enter / Apply
 * app_apply_row changes the row live (universe_set_row: no explosion, the galaxies, their positions and listings stay),
 * keeps the place (galaxy, solar system, the planet's round) and recomputes what is open; a galaxy that cannot hold the
 * new row sends the user back to the universe overview. */

static bool text_blank(const char *s)
{
    for (; s && *s; s++)
        if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') return false;
    return true;
}

bool app_row_pending(const app *A)
{
    const universe_settings *u, *d;
    if (!have_u(A)) return false;
    u = &A->U.set;
    d = &A->set;
    if (strcmp(A->input, A->U.input ? A->U.input : "") != 0) return true;
    if (d->enc != u->enc || d->nmode != u->nmode || d->map != u->map) return true;
    return d->nmode == SIZE_FIXED && d->fixed_n != u->fixed_n;
}

void app_hidden_reason(const app *A, uint32_t gi, char *buf, size_t cap)
{
    const galaxy *g;
    if (!buf || !cap) return;
    buf[0] = '\0';
    if (!have_u(A) || gi >= A->U.ng) return;
    g = &A->U.g[gi];
    if (!g->hidden) return;
    if (A->U.set.map == MAP_SPREAD && g->k >= 2)
        snprintf(buf, cap, "with the spread mapping it needs every number below %u; your row's largest is %llu", g->p,
                 (unsigned long long)A->U.row.max_sym);
    else
        snprintf(buf, cap, "it holds the numbers 0 to %llu; your row's largest is %llu", (unsigned long long)(g->q - 1u),
                 (unsigned long long)A->U.row.max_sym);
}

const app_row_info *app_row_preview(app *A)
{
    struct app_core *C = A->core;
    app_row_info *P = &C->rp;
    const bool hu = have_u(A);
    const double hs = A->set.heavy_seconds > 0.0 ? A->set.heavy_seconds : 3.0;
    uint64_t key = text_hash(A->input), hb;
    symbols sym;
    uint32_t i;
    key = gfx_hash_mix(key, (uint64_t)A->set.enc * 7u + (uint64_t)A->set.nmode * 131u + (uint64_t)A->set.fixed_n * 977u +
                                (uint64_t)A->set.map * 7919u);
    if (hu) {
        key = gfx_hash_mix(key, ((uint64_t)A->U.row_version << 32) ^ A->U.vis_version ^ ((uint64_t)A->U.explode_gen << 20));
        key = gfx_hash_mix(key, (uint64_t)A->U.ng ^ ((uint64_t)A->U.set.enc << 40) ^ ((uint64_t)A->U.set.map << 44) ^
                                    ((uint64_t)A->U.set.nmode << 48) ^ ((uint64_t)A->U.set.fixed_n << 52));
        key = gfx_hash_mix(key, (uint64_t)A->level * 0x9E37u ^ ((uint64_t)A->gi << 8) ^ ((uint64_t)A->si << 36));
    } else {
        key = gfx_hash_mix(key, 0x5A5A5A5Au);
    }
    memcpy(&hb, &hs, sizeof hb);
    key = gfx_hash_mix(key, hb);
    key = gfx_hash_mix(key, universe_bench_generation());     /* a rate measured later re-classes the draft (F1) */
    if (C->rp_valid && P->key == key) return P;

    memset(P, 0, sizeof *P);
    memset(&sym, 0, sizeof sym);
    P->key = key;
    P->galaxy_s = P->solar_s = -1.0;
    P->map = A->set.map;
    P->requested = A->set.enc;
    P->kind = A->set.enc == ENC_AUTO ? enc_resolve_auto(A->input) : A->set.enc;
    P->pending = app_row_pending(A);
    if (text_blank(A->input)) {
        /* (F24) a text of only white space is invalid under every encoding: " " never becomes the UTF-8 row [32] */
        P->rc = GFX_ERR_PARSE;
        snprintf(P->why, sizeof P->why, "Type at least one number or character.");
    } else {
        const int rc = enc_parse(A->input, A->set.enc, &sym);
        P->kind = sym.kind;
        P->requested = A->set.enc;
        snprintf(P->note, sizeof P->note, "%s", sym.note);
        P->n_skipped = sym.n_skipped;
        memcpy(P->skipped_cp, sym.skipped_cp, sizeof P->skipped_cp);
        P->n_pairs = sym.n_pairs;
        P->n_invalid = sym.n_invalid;
        if (rc == GFX_OK && sym.m > 0) P->rc = GFX_OK;
        else {
            P->rc = GFX_ERR_PARSE;
            if (strstr(sym.note, "too large")) snprintf(P->why, sizeof P->why, "Number too large: at most 18446744073709551614.");
            else if (strstr(sym.note, "no ASCII"))
                snprintf(P->why, sizeof P->why, "No ASCII characters in the text: choose UTF-8 or UTF-16 to keep them.");
            else if (rc != GFX_OK && sym.note[0])
                snprintf(P->why, sizeof P->why, "Cannot read the text as %s: %s.", enc_label(P->kind), sym.note);
            else snprintf(P->why, sizeof P->why, "Type at least one number or character.");
            if (rc != GFX_OK) { free(sym.v); sym.v = NULL; sym.m = 0; }
        }
    }
    enc_row_shape(&sym, A->set.nmode, A->set.fixed_n, A->set.map, &P->row);   /* n >= 2 also for no symbols */
    for (i = 0; i < P->row.n && i < MAT_MAX_N; i++) P->v[i] = (i < P->row.m && i < sym.m) ? sym.v[i] : 0u;
    if (P->row.capped)
        for (i = P->row.m; i < sym.m && P->n_tail < 4u; i++) P->tail[P->n_tail++] = sym.v[i];
    P->structure = ROW_PLAIN;
    if (P->rc == GFX_OK && A->set.map == MAP_DIRECT)
        P->structure = enc_row_structure(P->v, P->row.m < P->row.n ? P->row.m : P->row.n, P->row.n, &P->lambda, &P->period);
    enc_free(&sym);

    if (hu && P->rc == GFX_OK) {
        /* the applied row's largest symbol and mapping: the hidden flags already count it (n_visible: no pass over the
           galaxies, which costs ~6 ms at max_q 2^24 in the frame after every apply); otherwise one O(ng) pass
           (microseconds by default) */
        if (P->row.max_sym == A->U.row.max_sym && A->set.map == A->U.set.map) P->fits = A->U.n_visible;
        else P->fits = universe_count_fitting(&A->U, P->row.max_sym, A->set.map);
        P->hidden = A->U.ng - P->fits;
        if (A->level >= VIEW_GALAXY && A->gi < A->U.ng) {
            const galaxy *g = &A->U.g[A->gi];
            P->open_hidden = !enc_row_fits(P->row.max_sym, g->p, g->k, g->q, A->set.map);
            if (!P->open_hidden && P->pending) {
                /* the recompute the draft would start, counting every listed solar system (never the old row's
                   summaries, F1), never measuring; under the draft's mapping (the identical-chain shortcut) */
                galaxy_estimate E;
                const map_kind keep = A->U.set.map;
                A->U.set.map = A->set.map;
                universe_estimate_row(&A->U, A->gi, P->row.n, P->row.max_sym, &E);
                A->U.set.map = keep;
                P->galaxy_s = E.est_seconds;
                P->solar_s = E.solar_seconds;
                if (A->level == VIEW_GALAXY) P->heavy = E.est_seconds < 0.0 || E.est_seconds > hs;
                else P->heavy = E.solar_seconds > hs;
            }
        }
    }
    if (!P->pending) P->cls = ROWD_NONE;
    else if (P->rc != GFX_OK) P->cls = ROWD_INVALID;
    else if (hu && (P->open_hidden || P->fits == 0 || P->heavy)) {
        const galaxy *g = A->level >= VIEW_GALAXY && A->gi < A->U.ng ? &A->U.g[A->gi] : NULL;
        char t[64];
        P->cls = ROWD_WAITING;
        if (P->open_hidden && g) {
            if (A->set.map == MAP_SPREAD && g->k >= 2)
                snprintf(P->why, sizeof P->why, "%s needs every number below %u with the spread mapping; this row has %llu: applying "
                         "it returns to the universe.", g->name, g->p, (unsigned long long)P->row.max_sym);
            else
                snprintf(P->why, sizeof P->why, "%s holds the numbers 0 to %llu; this row has %llu: applying it returns to the "
                         "universe.", g->name, (unsigned long long)(g->q - 1u), (unsigned long long)P->row.max_sym);
        } else if (P->fits == 0) {
            snprintf(P->why, sizeof P->why, "No galaxy can hold %llu yet: once applied, this panel offers a larger universe.",
                     (unsigned long long)P->row.max_sym);
        } else if (g && A->level == VIEW_GALAXY) {
            pn_duration(P->galaxy_s, t, sizeof t);
            snprintf(P->why, sizeof P->why, "Recomputing %s for this row takes about %s: applying it asks first.", g->name, t);
        } else {
            pn_duration(P->solar_s, t, sizeof t);
            snprintf(P->why, sizeof P->why, "Recomputing this solar system takes about %s: applying it starts that (it can be "
                     "cancelled).", t);
        }
    } else P->cls = ROWD_PENDING;
    C->rp_valid = true;
    return P;
}

void app_row_edited(app *A)
{
    if (A) A->row_edit_time = A->time > 0.0 ? A->time : 1e-6;
}

void app_revert_row(app *A)
{
    if (!A || !have_u(A)) return;
    snprintf(A->input, sizeof A->input, "%s", A->U.input ? A->U.input : "");
    A->set.enc = A->U.set.enc;
    A->set.nmode = A->U.set.nmode;
    A->set.fixed_n = A->U.set.fixed_n;
    A->set.map = A->U.set.map;
    A->row_edit_time = 0.0;
}

void app_focus_row(app *A)
{
    if (!A || !A->ui || A->mode != APP_EXPLORE) return;
    /* asked for the row during the explosion reveal: end the reveal, so the panels (the row field among them) are in
       place at once - the seed panel is still above the window for the first 0.8 s, and typing (with its 0.7 s
       auto-apply) went into a field nobody could see. explode_time only drives the reveal (pn_reveal). */
    if (pn_reveal(A) < 1.0f) A->explode_time = A->time - 1.5;
    ui_focus_request(A->ui, "row");
}

void app_set_number_format(app *A, int fmt)
{
    static const char *const NAMES[3] = { "decimal", "hex", "polynomial" };
    if (!A) return;
    if (fmt < GFX_NUMFMT_DEC || fmt > GFX_NUMFMT_POLY) fmt = GFX_NUMFMT_DEC;
    A->set.numfmt = fmt;
    if (have_u(A)) universe_set_numfmt(&A->U, fmt);           /* relabels the listed p = 2 solar systems */
    pn_numfmt = fmt;
    if (A->ui) ui_toast_expire_tag(A->ui, 8u);
    toast_tag(A, MSG_INFO, 8u, "Numbers: %s", NAMES[fmt]);
}

void app_text_inject(app *A, const char *utf8)
{
    struct app_core *C;
    const unsigned char *p = (const unsigned char *)(utf8 ? utf8 : "");
    if (!A || !A->core) return;
    C = A->core;
    while (*p && C->nsim_text < (int)(sizeof C->sim_text / sizeof C->sim_text[0])) {
        uint32_t cp = *p++;
        int extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
        if (extra) cp &= 0x3Fu >> extra;
        while (extra-- > 0 && (*p & 0xC0) == 0x80) cp = (cp << 6) | (*p++ & 0x3Fu);
        C->sim_text[C->nsim_text++] = cp;
    }
}

bool app_text_pending(const app *A) { return A && A->core && A->core->nsim_text > 0; }

/* the universe level after the open galaxy stopped holding the row: the overview of the visible galaxies (F3, F22) */
static void exit_to_universe(app *A)
{
    struct app_core *C = A->core;
    leave_solar(A);
    A->level = VIEW_UNIVERSE;
    A->sel_kind = PICK_NONE;
    C->reframe_solar = false;
    C->fl.active = false;                                     /* a new flight, not a retarget */
    fly_overview(A, 2.0);
    music_mood(A, 0.4f);
}

void app_recompute_galaxy(app *A, uint32_t gi, int mode)
{
    struct app_core *C;
    galaxy *g;
    int rc;
    if (!A || !A->core) return;
    C = A->core;
    g = gal(A, gi);
    if (!g) return;
    if (g->hidden) {
        char why[200];
        app_hidden_reason(A, gi, why, sizeof why);
        toast(A, MSG_WARN, "%s is hidden: %s.", g->name, why);
        return;
    }
    sync_live_settings(A);
    universe_restore_listing(&A->U, gi);
    g = gal(A, gi);
    C->est_wait = false;
    C->est_wait_in_place = false;
    if (mode != AC_RECOMPUTE_CONFIRMED) {
        char et[64];
        if ((!A->script || C->async_est) && universe_estimate_prepare(&A->U, gi)) {
            /* the throughput benchmark runs as a task (no frame freezes, also for an automatic apply: measuring a new
               matrix size on the main thread took ~90 ms); app_frame continues with this recompute in the same mode */
            C->est_wait = true;
            C->est_wait_gi = gi;
            C->est_wait_in_place = true;
            C->est_wait_mode = mode;
            status(A, "%s: measuring the throughput for the time estimate\xE2\x80\xA6", g->name);
            snprintf(A->row_note, sizeof A->row_note, "; %s waits for the throughput measurement of its estimate", g->name);
            return;
        }
        /* after universe_set_row every summary is missing: it counts every listed solar system (one when identical);
           detached jobs still running count as busy, so nothing is measured on a loaded machine (R12) */
        universe_estimate(&A->U, gi, &A->est);
        g = gal(A, gi);
        trace(A, "estimate for recomputing %s (%s, heavy above %.3g s):\n%s", g->name, A->est.heavy ? "heavy" : "light",
              A->U.set.heavy_seconds, A->est.text);
        if (A->est.heavy) {
            pn_duration(A->est.est_seconds, et, sizeof et);
            if (mode == AC_RECOMPUTE_ASK) {
                A->est_modal = true;
                A->est_gi = gi;
                A->est_in_place = true;
                app_estimate_status(A);
                music(A, SYN_EV_WARNING, 0.4f);
                snprintf(A->row_note, sizeof A->row_note, "; %s is heavy (about %s): the estimate dialog is open", g->name, et);
                return;
            }
            /* QUIET (a row applied by itself): nothing starts and no dialog opens; the Compute buttons wait (M39) */
            toast(A, MSG_WARN, "%s: not computed for this row (about %s): Compute in the left panel.", g->name, et);
            snprintf(A->row_note, sizeof A->row_note, "; %s not recomputed (heavy, about %s): Compute in the left panel",
                     g->name, et);
            return;
        }
    }
    if (A->est_modal && A->est_gi == gi) { A->est_modal = false; A->est_in_place = false; }
    if (A->open_device_once >= 0 && A->open_device_once <= (int)BATCH_AUTO) A->U.set.device = (batch_device)A->open_device_once;
    rc = universe_open_galaxy(&A->U, gi);
    A->U.set.device = A->set.device;
    A->open_device_once = -1;
    g = gal(A, gi);
    if (rc != GFX_OK) {
        toast(A, MSG_ERROR, "%s: %s", g->name, gfx_err_str(rc));
        return;
    }
    watch_galaxy(A, gi);
    status(A, "Recomputing %s for the new row\xE2\x80\xA6", g->name);
    snprintf(A->row_note, sizeof A->row_note, "; recomputing %s", g->name);
}

static bool apply_row(app *A, bool explicit_apply, char *why, size_t cap)
{
    struct app_core *C = A->core;
    char wbuf[200];
    const app_row_info *P;
    view_level level;
    uint32_t gi, si;
    bool keep_planet = false, recomputing = false, went_up = false;
    int64_t round = 0;
    double d0 = 0.0, t0 = plat_time();
    universe_settings s;
    int rc;
    if (!why || !cap) { why = wbuf; cap = sizeof wbuf; }
    why[0] = '\0';
    A->row_note[0] = '\0';
    if (!have_u(A)) {
        const bool ok = app_explode(A);
        if (!ok) snprintf(why, cap, "%s", C->rp.why);
        return ok;
    }
    P = app_row_preview(A);
    if (P->rc != GFX_OK) { snprintf(why, cap, "%s", P->why); return false; }
    if (!explicit_apply && P->cls != ROWD_PENDING) return false;   /* automatic: only a harmless draft */
    /* the place */
    level = A->level;
    gi = A->gi;
    si = A->si;
    if (level == VIEW_SOLAR && A->sel_kind == PICK_PLANET && A->sel_gi == gi && A->sel_si == si) {
        const solar *so = sol(A, gi, si);
        if (solar_ready(so)) { keep_planet = true; round = (int64_t)A->sel_planet - (int64_t)so->chain.start_index; }
    } else if (level == VIEW_SOLAR && C->row_keep_planet && A->sel_kind == PICK_SOLAR && A->sel_gi == gi && A->sel_si == si) {
        /* (F22) the previous apply is still recomputing this solar system: its round is still to be placed, so it carries
           over to this row (the selection was demoted to the solar system meanwhile) */
        keep_planet = true;
        round = C->row_round;
    }
    if (level == VIEW_UNIVERSE) d0 = overview_dist(A);
    forget_all(A);
    s = A->set;
    rc = universe_set_row(&A->U, A->input, &s, why, cap);
    if (rc != GFX_OK) {
        if (!why[0]) snprintf(why, cap, "%s", gfx_err_str(rc));
        return false;
    }
    sync_live_settings(A);
    /* what belonged to the old row: its jobs' watches and its context toasts (the insights of the old chain, the old
       explosion summary); untagged toasts (errors) stay */
    if (A->ui) ui_toast_expire(A->ui, AC_ROW_TAG, false);
    C->nsw = C->ngw = 0;
    C->pend_active = false;
    C->est_wait = false;
    C->est_wait_in_place = false;
    A->est_modal = false;
    A->est_in_place = false;
    A->est_measuring = false;
    clear_word_hit(A);
    A->row_edit_time = 0.0;
    C->row_keep_planet = false;
    C->ps.valid = C->on.valid = false;
    C->pick_t = 0.0;
    if (A->hover_kind != PICK_NONE && A->hover_gi < A->U.ng && A->U.g[A->hover_gi].hidden) A->hover_kind = PICK_NONE;
    if (A->sel_kind != PICK_NONE && A->sel_gi < A->U.ng && A->U.g[A->sel_gi].hidden) A->sel_kind = PICK_NONE;
    if (A->sel_kind == PICK_PLANET) A->sel_kind = PICK_SOLAR;   /* the planets of the old chain are gone */
    /* the place (design B5.4 step 6) */
    if (level == VIEW_UNIVERSE) {
        const double d1 = overview_dist(A);
        if (d0 > 0.0 && fabs(d1 - d0) > 0.2 * d0) fly_overview(A, 2.0);   /* the framing changed (core / whole view, F3) */
    } else if (gi < A->U.ng && A->U.g[gi].hidden) {
        const galaxy *g = &A->U.g[gi];
        char hw[200];
        app_hidden_reason(A, gi, hw, sizeof hw);
        exit_to_universe(A);
        went_up = true;
        /* posted after the level change and tagged with the overview, so the next frame's context rule keeps it (F4) */
        if (A->ui) ui_toast_expire(A->ui, AC_UNIVERSE_TAG, false);
        C->ctx_tag = AC_UNIVERSE_TAG;
        toast_tag(A, MSG_WARN, AC_UNIVERSE_TAG, "%s cannot hold the new row (%s): back to the universe.", g->name, hw);
        snprintf(A->row_note, sizeof A->row_note, "; up: %s cannot hold the row", g->name);
    } else if (level == VIEW_GALAXY) {
        app_recompute_galaxy(A, gi, explicit_apply ? AC_RECOMPUTE_ASK : AC_RECOMPUTE_QUIET);
        recomputing = A->U.g[gi].state != GS_IDLE;
    } else {
        const galaxy *g = &A->U.g[gi];
        char nm[96];
        int r2 = GFX_ERR_ARG;
        if (g->solars && si < g->n_solar) r2 = universe_open_solar(&A->U, gi, si);
        if (r2 == GFX_OK) {
            watch_solar(A, gi, si, W_OPEN);
            C->reframe_solar = true;                          /* cancelled by any camera input of the user */
            if (keep_planet) {
                A->sel_kind = PICK_SOLAR;
                A->sel_gi = gi;
                A->sel_si = si;
                C->row_keep_planet = true;
                C->row_round = round;
            }
        }
        app_recompute_galaxy(A, gi, AC_RECOMPUTE_QUIET);      /* the galaxy's summaries, quietly */
        recomputing = true;
        g = &A->U.g[gi];
        pn_solar_name(g, g->solars && si < g->n_solar ? &g->solars[si] : NULL, nm, sizeof nm);
        if (r2 == GFX_OK) {
            status(A, "Recomputing %s %s for the new row\xE2\x80\xA6", g->name, nm);
            snprintf(A->row_note, sizeof A->row_note, "; recomputing %s %s", g->name, nm);
        } else {
            snprintf(A->row_note, sizeof A->row_note, "; %s %s: %s", g->name, nm, gfx_err_str(r2));
        }
    }
    /* feedback (M36): the status line and a toast that a new apply replaces and a change of level drops */
    {
        char vis[32], ng[32], m[32], msg[300];
        const uint32_t n = A->U.row.n;
        fmt_u64(A->U.n_visible, vis, sizeof vis);
        fmt_u64(A->U.ng, ng, sizeof ng);
        fmt_u64(A->U.row.m_in, m, sizeof m);
        snprintf(msg, sizeof msg, "Row applied: %s %s \xE2\x86\x92 %u\xC3\x97%u \xC2\xB7 %s of %s galaxies hold it.", m,
                 enc_unit(A->U.sym.kind, A->U.row.m_in != 1), n, n, vis, ng);
        if (!went_up) {
            /* what the recompute said (M41 "Recomputing ...", the estimate dialog, M39) stays on the status line next to
               M36; the toast (which also writes the status line) carries M36 alone */
            char rec[256];
            const bool had = level != VIEW_UNIVERSE && A->status_line[0];
            snprintf(rec, sizeof rec, "%s", A->status_line);
            if (A->ui) ui_toast_expire_tag(A->ui, AC_ROW_TAG);
            toast_tag(A, MSG_INFO, AC_ROW_TAG, "%s", msg);
            if (had && recomputing && strncmp(rec, "Recomputing", 11) == 0) status(A, "%s \xC2\xB7 %s", msg, rec);
            else if (had) status(A, "%s", rec);
        } else {
            trace(A, "%s", msg);
        }
    }
    {
        char t[200];
        snprintf(t, sizeof t, "Multi-Galois Field Explorer \xE2\x80\x94 %.150s", A->U.input ? A->U.input : "");
        if (!A->hidden) plat_set_title(t);
    }
    if (A->S) {
        /* (F23) the overview and a galaxy take the row's seed; a solar system keeps its own, mixed with the row */
        const galaxy *g = A->level == VIEW_SOLAR && A->gi < A->U.ng ? &A->U.g[A->gi] : NULL;
        if (g && g->solars && A->si < g->n_solar) synth_reseed(A->S, solar_seed(A, g, &g->solars[A->si]));
        else synth_reseed(A->S, text_hash(A->U.input));
    }
    music_mood(A, 0.4f);
    trace(A, "row applied in %.2f ms (%s, %u of %u galaxies hold it)", (plat_time() - t0) * 1000.0,
          explicit_apply ? "explicit" : "automatic", A->U.n_visible, A->U.ng);
    return true;
}

bool app_apply_row(app *A, char *why, size_t cap)
{
    if (!A || !A->core) return false;
    return apply_row(A, true, why, cap);
}

bool app_apply_row_auto(app *A)
{
    if (!A || !A->core || !have_u(A)) return false;
    return apply_row(A, false, NULL, 0);
}

/* the debounce (design B5.1): AC_ROW_DEBOUNCE after the last keystroke a PENDING draft applies by itself; a waiting or
   invalid one stays as it is (Enter / Apply / Revert) */
static void app_row_frame(app *A)
{
    if (!(A->row_edit_time > 0.0) || !have_u(A) || A->mode != APP_EXPLORE) return;
    if (A->time - A->row_edit_time < AC_ROW_DEBOUNCE) return;
    A->row_edit_time = 0.0;
    if (app_row_preview(A)->cls == ROWD_PENDING) (void)app_apply_row_auto(A);
}

/* ===================================================================================== input actions === */
static void step_planet(app *A, int delta)
{
    const solar *s = app_focused_solar(A);
    if (!s || !s->chain.count) return;
    uint32_t n = s->chain.count, cur;
    if (A->sel_kind == PICK_PLANET && A->sel_gi == A->gi && A->sel_si == A->si && A->sel_planet < n) {
        bool ring = s->chain.status == CH_LOOP;
        if (delta < 0) {
            if (A->sel_planet == 0) { if (!ring) return; cur = n - 1u; }
            else cur = A->sel_planet - 1u;
        } else {
            if (A->sel_planet + 1u >= n) { if (!ring) return; cur = 0; }
            else cur = A->sel_planet + 1u;
        }
    } else {
        cur = s->chain.start_index < n ? s->chain.start_index : 0u;
    }
    app_select_planet(A, cur, true);
}

static bool close_top_dialog(app *A)
{
    if (A->est_modal) { A->est_modal = false; A->est_in_place = false; return true; }
    if (A->show_help) { A->show_help = false; return true; }
    if (A->show_search) { A->show_search = false; return true; }
    if (A->show_add_field) { A->show_add_field = false; return true; }
    if (A->show_settings) { A->show_settings = false; return true; }
    return false;
}

static void click(app *A, bool dbl)
{
    struct app_core *C = A->core;
    if (!C->view_valid || !C->view.U) return;
    pick_result r = render_pick(A->R, &C->view, A->in.mx, A->in.my);
    if (r.kind != PICK_NONE && r.gi < A->U.ng && A->U.g[r.gi].hidden) r.kind = PICK_NONE;   /* fading out: ignored */
    set_hover(A, &r);
    switch (r.kind) {
    case PICK_GALAXY:
        if (dbl) app_open_galaxy(A, r.gi, false);
        else app_select_galaxy(A, r.gi);
        break;
    case PICK_SOLAR:
        if (dbl) app_open_solar(A, r.gi, r.si);
        else app_select_solar(A, r.gi, r.si);
        break;
    case PICK_PLANET:
        app_select_planet(A, r.planet, dbl);
        break;
    default: break;
    }
}

static void handle_input(app *A, bool dialogs_before)
{
    const plat_input *in = &A->in;
    bool kb = ui_wants_keyboard(A->ui), ms = ui_wants_mouse(A->ui);
    /* L switches the galaxy layout once per press (a held key auto-repeats 'pressed' and would flip it back and forth) */
    const bool key_l = in->pressed[PK_L] && !A->core->l_down_prev;
    A->core->l_down_prev = in->down[PK_L];
    /* function keys never type text: they work everywhere */
    if (in->pressed[PK_F11] && !in->ctrl && !in->alt) {
        if (A->hidden) trace(A, "F11 ignored in hidden mode");
        else plat_toggle_fullscreen();
    }
    if (in->pressed[PK_F12] && !in->ctrl && !in->alt) app_screenshot(A, NULL);
    if (A->mode != APP_EXPLORE || !have_u(A)) return;

    /* the help overlay is a modal (so ui_wants_keyboard is true while it is open), but it has no text field: H closes
       it again and Ctrl+F swaps it for the search, as the help text promises; L switches the galaxy layout (the
       legend's position rows follow it) */
    if (kb && A->show_help && !A->est_modal && !A->show_search && !A->show_settings && !A->show_add_field &&
        !ui_text_focused(A->ui) && !in->alt) {
        if (!in->ctrl && in->pressed[PK_H]) A->show_help = false;
        else if (in->ctrl && in->pressed[PK_F]) { A->show_help = false; A->show_search = true; }
        else if (!in->ctrl && key_l)
            app_set_layout(A, A->U.set.layout == LAYOUT_WHEEL ? LAYOUT_CLUSTERS : LAYOUT_WHEEL);
    }

    if (!kb && !in->alt) {
        if (in->ctrl) {
            if (in->pressed[PK_F]) A->show_search = !A->show_search;
        } else {
            if (in->pressed[PK_ESCAPE]) {
                if (dialogs_before) close_top_dialog(A);
                else app_go_up(A);
            } else if (in->pressed[PK_BACKSPACE]) {
                app_go_up(A);
            }
            if (in->pressed[PK_F]) app_fly_to_selection(A);
            /* R or F2: the row field at the top left takes the focus (design B5.2); while it has it every single-key
               action here and the camera keys are off (ui_wants_keyboard), so typing never flies */
            if ((in->pressed[PK_R] || in->pressed[PK_F2]) && !dialogs_before) app_focus_row(A);
            if (in->pressed[PK_HOME]) app_go_home(A);
            if (in->pressed[PK_PAGEUP]) step_planet(A, -1);
            if (in->pressed[PK_PAGEDOWN]) step_planet(A, +1);
            if (in->pressed[PK_H]) A->show_help = !A->show_help;
            if (key_l) app_set_layout(A, A->U.set.layout == LAYOUT_WHEEL ? LAYOUT_CLUSTERS : LAYOUT_WHEEL);
            if (in->pressed[PK_M] && A->S) {
                bool m = !synth_muted(A->S);
                synth_set_muted(A->S, m);
                if (A->audio_ok && !plat_audio_running())
                    status(A, m ? "Music muted (M) - no audio device yet" : "Music on (M) - it starts when an audio device is connected");
                else
                    status(A, m ? "Music muted (M)" : "Music on (M)");
            }
        }
    }
    if (!ms) {                                                /* (a hidden window receives no real clicks) */
        if (in->mdouble[0]) click(A, true);
        else if (in->mpressed[0]) click(A, false);
    }
}

/* ======================================================================================= the frame === */
void app_frame(app *A)
{
    struct app_core *C = A->core;
    double now = plat_time();
    double real_dt = C->last_real > 0.0 ? now - C->last_real : 1.0 / 60.0;
    C->last_real = now;
    bool vclock = A->hidden && A->script;                     /* reproducible scripted runs: 60 frames = 1 s */
    double dt = vclock ? 1.0 / 60.0 : real_dt;
    if (!(dt >= 0.0)) dt = 0.0;
    if (dt > 0.25) dt = 0.25;
    A->dt = dt;
    A->time += dt;
    A->frame++;
    if (real_dt > 1e-6) {
        float f = (float)(1.0 / real_dt);
        A->fps = A->fps > 0.0f ? A->fps * 0.92f + f * 0.08f : f;
    }
    if (A->frame > 1) {                                       /* 'framestat': the real duration of the previous frame */
        C->fs_n++;
        C->fs_sum += real_dt;
        if (real_dt > C->fs_max) { C->fs_max = real_dt; C->fs_max_frame = A->frame - 1; }
        if (real_dt > 0.050) C->fs_over++;
        if (C->framelog_left) {
            C->framelog_left--;
            trace(A, "frame %llu took %.1f ms", (unsigned long long)(A->frame - 1), real_dt * 1000.0);
        }
    }

    /* input of this frame (+ simulated keys) */
    A->in = *plat_input_state();
    for (int i = 0; i < C->nsim; i++) {
        A->in.pressed[C->sim_vk[i]] = true;
        A->in.down[C->sim_vk[i]] = true;
    }
    if (C->nsim) {
        if (C->sim_ctrl) { A->in.ctrl = true; A->in.down[PK_CTRL] = true; }
        if (C->sim_shift) { A->in.shift = true; A->in.down[PK_SHIFT] = true; }
        if (C->sim_alt) { A->in.alt = true; A->in.down[PK_ALT] = true; }
    }
    C->nsim = 0;
    C->sim_ctrl = C->sim_shift = C->sim_alt = false;
    if (C->nsim_text > 0) {
        /* script 'type': one code point per frame into the typed text; an ASCII letter or digit also presses its key in
           that frame (a real keystroke: the focus rule must keep it from the camera and the single-key actions) */
        const uint32_t cp = C->sim_text[0];
        if (A->in.ntext < (int)(sizeof A->in.text / sizeof A->in.text[0])) A->in.text[A->in.ntext++] = cp;
        if ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9')) {
            const int vk = (cp >= 'a' && cp <= 'z') ? (int)(cp - 'a' + 'A') : (int)cp;
            A->in.pressed[vk] = true;
            A->in.down[vk] = true;
        }
        memmove(&C->sim_text[0], &C->sim_text[1], sizeof(uint32_t) * (size_t)(C->nsim_text - 1));
        C->nsim_text--;
    }
    bool sim_click_frame = false;
    if (C->sim_mouse > 0) {
        /* 3 = move there, 2 = left press, 1 = release there: a UI button clicks on its release over it (leftovers: the
           release came at the real pointer, so a scripted 'click' never pressed a button, and a held pointer moved the
           press itself to the hold position) */
        A->in.mx = C->sim_mx;
        A->in.my = C->sim_my;
        A->in.focused = true;
        if (C->sim_mouse == 2) {
            A->in.mpressed[0] = true;
            A->in.mbtn[0] = true;
            A->in.mdouble[0] = C->sim_dbl;
        } else if (C->sim_mouse == 1) {
            A->in.mreleased[0] = true;
            A->in.mbtn[0] = false;
        }
        C->sim_mouse--;
        sim_click_frame = true;
    }
    if (C->sim_hold) {
        if (!sim_click_frame) {
            A->in.mx = C->hold_mx;
            A->in.my = C->hold_my;
        }
        A->in.focused = true;
    }

    int w = 0, h = 0;
    plat_get_size(&w, &h);
    if (A->size_w > 0 && A->size_h > 0) { w = A->size_w; h = A->size_h; }
    A->width = w;
    A->height = h;
    A->dpi = plat_dpi_scale();
    audio_watch(A);

    /* jobs (and a galaxy-layout switch: universe_poll installs it; the camera moves with the focused galaxy) */
    if (have_u(A)) {
        if (C->lay_wait) layout_capture_focus(A);
        universe_poll(&A->U);
        if (C->lay_wait) layout_poll(A, now);
        process_watches(A);
        process_pending(A);
        if (C->est_wait && !universe_estimate_prepare(&A->U, C->est_wait_gi)) {
            const bool in_place = C->est_wait_in_place;
            C->est_wait = false;
            C->est_wait_in_place = false;
            /* the rate is cached now: the estimate is instant (an in-place recompute after a row change continues as one) */
            if (in_place) app_recompute_galaxy(A, C->est_wait_gi, C->est_wait_mode == AC_RECOMPUTE_QUIET ? AC_RECOMPUTE_QUIET
                                                                                                         : AC_RECOMPUTE_ASK);
            else app_open_galaxy(A, C->est_wait_gi, false);
        }
        /* an open estimate dialog made while jobs ran shows a cost model (a measurement then would have shared the
           cores / GPU with them): once they are done - the orphans of a row change included (universe_jobs_alive,
           design R12) - the throughput is measured (a task) and the dialog refreshed */
        A->est_measuring = false;
        if (A->est_modal && A->est.rate_model && A->est_gi < A->U.ng && !universe_jobs_alive(&A->U)) {
            if ((!A->script || C->async_est) && universe_estimate_prepare(&A->U, A->est_gi)) A->est_measuring = true;
            else {
                universe_estimate(&A->U, A->est_gi, &A->est);
                app_estimate_status(A);                      /* the status line follows the dialog (leftovers) */
            }
        }
    }
    if (w <= 0 || h <= 0) {                                   /* minimised */
        C->view_valid = false;
        if (A->script) app_script_step(A);
        gfx_sleep_ms(15);
        return;
    }

    /* UI frame first (CPU only until ui_end_frame): it decides from THIS frame's pointer which region is under the
       mouse and who owns a new press, so ui_wants_mouse is exact for camera_update */
    ui_begin_frame(A->ui, w, h, &A->in, dt);

    /* camera */
    bool explore = A->mode == APP_EXPLORE && have_u(A);
    if (explore) {
        bool ui_mouse = ui_wants_mouse(A->ui), ui_kb = ui_wants_keyboard(A->ui);
        if (C->fl.active && user_camera_input(A, ui_mouse, ui_kb)) {
            C->fl.active = false;
            C->reframe_solar = false;
        }
        if (!C->fl.active && user_camera_input(A, ui_mouse, ui_kb)) C->reframe_solar = false;
        A->cam.has_target = orbit_target(A, A->cam.target);
        camera_update(&A->cam, &A->in, dt, ui_mouse, ui_kb);
        if (C->fl.active) flight_step(A, dt);
        camera_guard(A);
    } else {
        title_camera(A);
    }

    /* toasts of a solar system fade when the view leaves it, the overview's when the view leaves the universe level */
    if (explore) {
        const uint32_t tag = A->level == VIEW_SOLAR ? solar_tag(A->gi, A->si) : A->level == VIEW_UNIVERSE ? AC_UNIVERSE_TAG : 0u;
        if (tag != C->ctx_tag) {
            ui_toast_expire(A->ui, tag, false);
            C->ctx_tag = tag;
        }
        /* the explosion's summary toast arrives with the HUD (pn_reveal), not on the first frame; once the view has
           moved on to a galaxy it would be out of context (the status line said it already) */
        if (C->pend_toast[0] && A->level != VIEW_UNIVERSE) C->pend_toast[0] = '\0';
        if (C->pend_toast[0] && pn_reveal(A) >= 0.999f) {
            ui_toast_tagged(A->ui, C->pend_toast, msg_color(C->pend_toast_kind), C->pend_toast_kind >= MSG_WARN ? 6.0f : 5.0f,
                            AC_UNIVERSE_TAG);
            C->pend_toast[0] = '\0';
        }
    }
    /* scene: world labels stay out of the panels, the toasts, the status line and the hover card of the previous
       frame (they are drawn under the glass) */
    {
        float rects[32][4];
        int nr = explore ? ui_covered_rects(A->ui, rects, 24) : 0;
        if (explore) {
            float card[4];
            nr += ui_toast_rects(A->ui, rects + nr, 32 - nr - 2);
            if (nr < 32) {                                    /* the status line along the bottom edge */
                const float sh = roundf(30.0f * (A->dpi > 0.25f ? A->dpi : 1.0f));
                rects[nr][0] = 0.0f;
                rects[nr][1] = (float)h - sh;
                rects[nr][2] = (float)w;
                rects[nr][3] = sh;
                nr++;
            }
            if (nr < 32 && pn_hover_card_rect(card)) memcpy(rects[nr++], card, sizeof card);
        }
        render_set_label_avoid(A->R, (const float (*)[4])rects, nr);
    }
    render_begin(A->R, w, h);
    fill_view(A, &C->view);
    C->view_valid = true;
    render_scene(A->R, &C->view);
    if (explore) hover_pick(A, now);
    else A->hover_kind = PICK_NONE;

    /* panels (world labels of this frame's scene first), then the app's keys and clicks (the UI has had its say) */
    bool dialogs_before = A->est_modal || A->show_help || A->show_search || A->show_settings || A->show_add_field;
    if (A->mode == APP_TITLE) {
        panels_title(A);
    } else {
        panels_labels(A);
        panels_hud(A);
        panels_left(A);
        panels_inspector(A);
        panels_search(A);
        panels_settings(A);
        panels_modals(A);
        panels_help(A);
    }
    handle_input(A, dialogs_before);
    app_row_frame(A);                                         /* the row editor's debounce (design B5.1) */
    ui_end_frame(A->ui);

    shots_poll(A, false);
    if (A->shot_path[0]) do_screenshot(A);
    if (A->script) app_script_step(A);
    if (!A->hidden) render_present(A->R);
    plat_swap();
}

/* ================================================================================== create/destroy === */
/* world label size in the fonts panels_labels draws with (render_set_label_measure) */
static float label_measure(void *user, const char *utf8, int big, float *line_h)
{
    ui_ctx *ui = (ui_ctx *)user;
    const int font = big ? UI_FONT_UI : UI_FONT_LABEL;
    if (line_h) *line_h = ui_font_height(ui, font);
    return ui_text_width(ui, font, utf8);
}

bool app_core_create(app *A)
{
    if (!A) return false;
    A->core = (struct app_core *)calloc(1, sizeof(struct app_core));
    if (!A->core) return false;
    if (A->R && A->ui) render_set_label_measure(A->R, label_measure, A->ui);
    /* the UI is drawn after render_scene (and render_pick), which leave the defaults of end_3d_state behind: the UI
       need not read the GL state back (crit-perf-07: those glGet* waits took 10-48 ms per frame during CPU jobs) */
    if (A->R && A->ui) ui_set_gl_defaults(A->ui, true);
    A->mode = APP_TITLE;
    A->level = VIEW_UNIVERSE;
    A->tab = TAB_OVERVIEW;
    A->word_stream = -1;
    A->word_hit = -1;
    A->exposure = 1.0f;
    A->planet_scale = 1.0f;
    A->show_orbits = true;
    A->show_filaments = true;
    A->show_labels = true;
    A->show_left_panel = true;
    A->show_inspector = true;
    A->hover_kind = PICK_NONE;
    A->sel_kind = PICK_NONE;
    A->near_dist = 1.0;
    A->open_device_once = -1;
    A->seed_open = true;                                      /* the seed panel (design B4.4) */
    A->seed_notes[0] = A->seed_notes[1] = true;
    A->seed_notes[2] = false;                                 /* folded in a solar system / at a planet (F14) */
    pn_numfmt = A->set.numfmt;
    snprintf(A->status_line, sizeof A->status_line, "Enter a string and press Explode");
    title_camera(A);
    return true;
}

void app_core_destroy(app *A)
{
    if (!A) return;
    shots_poll(A, true);                                      /* screenshots still being written */
    if (A->have_universe) {
        if (A->core) forget_all(A);
        universe_destroy(&A->U);                              /* cancels and waits for the jobs */
        A->have_universe = false;
    }
    free(A->word_planets);
    A->word_planets = NULL;
    A->word_planets_cap = A->n_word_planets = 0;
    free(A->core);
    A->core = NULL;
}
