/* app.h - application state shared by the app modules.
 *   main.c / app_core.c / app_script.c : main loop, views, camera, picking, selection, jobs, music, script mode
 *                                        (owner: app-core engineer, who may ADD fields at the end of `app`)
 *   app_panels*.c                      : every panel, dialog and overlay (owner: app-panels engineer; keeps its
 *                                        own widget state in static variables, never adds fields here)
 * docs/APP.md describes the experience; docs/SPEC.md section 10 the meaning of every colour. */
#ifndef APP_H
#define APP_H

#include "platform.h"
#include "camera.h"
#include "render.h"
#include "ui.h"
#include "synth.h"
#include "universe.h"
#include "gpu.h"

typedef enum { APP_TITLE = 0, APP_EXPLORE = 1 } app_mode;
typedef enum { TAB_OVERVIEW = 0, TAB_STREAMS, TAB_WORDS, TAB_PLANET, TAB_MATH, TAB_EXPORT, TAB_COUNT } inspector_tab;

typedef struct app {
    /* ---- subsystems ---- */
    ui_ctx     *ui;
    render_ctx *R;
    synth      *S;
    camera      cam;
    gfx_pool   *pool;
    dict       *D;                 /* built dictionary or NULL */
    uint32_t    dict_words_en, dict_words_de;
    mgfe_gpu_info gpu;
    bool        gpu_ok;
    bool        audio_ok;

    /* ---- input text and settings (title screen and Settings panel edit these) ---- */
    char   input[2048];
    universe_settings set;         /* encoding, size mode, map, rule, letters, caps, device ... */

    /* ---- universe ---- */
    app_mode mode;
    bool     have_universe;
    universe U;

    /* ---- view and selection ---- */
    view_level level;              /* VIEW_UNIVERSE / VIEW_GALAXY / VIEW_SOLAR */
    uint32_t   gi, si;             /* focused galaxy / solar system */
    pick_kind  hover_kind;  uint32_t hover_gi, hover_si, hover_planet;
    pick_kind  sel_kind;    uint32_t sel_gi, sel_si, sel_planet;

    /* ---- word hit selection (Words tab) ---- */
    int        word_stream;        /* xs_kind of the selected hit, -1 none */
    int32_t    word_hit;           /* index into solar.hits[word_stream], -1 none */
    uint32_t  *word_planets;       /* planets spanned by the selected hit (app owns the array) */
    uint32_t   n_word_planets, word_planets_cap;

    /* ---- panels / dialogs ---- */
    inspector_tab tab;
    bool   show_help, show_search, show_settings, show_add_field, show_notes, show_left_panel, show_inspector;
    bool   est_modal;              /* heavy-galaxy confirmation open */
    uint32_t est_gi;
    galaxy_estimate est;
    char   status_line[256];       /* bottom status text */

    /* ---- render options ---- */
    float  exposure, planet_scale;
    bool   show_orbits, show_filaments, show_labels;

    /* ---- frame ---- */
    int    width, height;
    float  dpi;
    double time, dt;
    bool   hidden;                 /* offscreen/script mode */
    bool   quit;
    uint64_t frame;
    /* app-core may append fields below this line */

    /* ---- app-core (appended): readable by the panels, written by main.c / app_core.c / app_script.c ---- */
    plat_input in;                 /* input of this frame: the platform state plus keys simulated by a script */
    float    fps;                  /* frames per second, smoothed over real time */
    double   near_dist;            /* distance to the nearest object of interest (sets the camera speed) */
    int      exit_code;            /* process exit code (0 after a script 'quit') */
    int      size_w, size_h;       /* render size forced by the script command 'size' (0 = window size) */
    char     shot_path[520];       /* screenshot queued for the end of this frame: "" none, "*" automatic name */
    struct app_core   *core;       /* private state of app_core.c (flights, picking, job watches) */
    struct app_script *script;     /* script runner of app_script.c, NULL without --script */
    double   explode_time;         /* A->time of the last explosion (the HUD and panels reveal after it), 0 = none */
    int      open_device_once;     /* estimate dialog "Use CPU / GPU": the device of the next app_open_galaxy only
                                      (batch_device; -1 = the setting), so one click does not switch every later field */
    bool     est_measuring;        /* the open estimate dialog's throughput is being measured (its est.rate_model was a
                                      cost model made while jobs ran; app_frame refreshes est when the task is done) */
    /* ---- the row editor and the seed panel (design B4, B5): A->input and A->set's enc / nmode / fixed_n / map are
       the DRAFT; the applied row is A->U.input with A->U.set's. Readable by the panels. ---- */
    bool     seed_open;            /* the seed panel's body is unfolded (chevron, script show/hide seed; default true) */
    bool     seed_notes[3];        /* its facts unfolded at the universe, galaxy, solar-or-planet level (default 1 1 0) */
    double   row_edit_time;        /* A->time of the last edit of the row field (0 = none): the 0.7 s debounce */
    bool     est_in_place;         /* the estimate dialog recomputes the galaxy in place (app_recompute_galaxy) */
    char     row_note[240];        /* what the last app_apply_row did at the place ("; recomputing GF(97^2) ...") */
} app;

/* ---- the row editor (design B5; app_core.c) ---- */
typedef enum { ROWD_NONE = 0, ROWD_INVALID, ROWD_WAITING, ROWD_PENDING } row_draft_class;
typedef struct {
    uint64_t key;                  /* text, settings, applied row, visibility, place, heavy threshold, bench generation */
    int      rc;                   /* GFX_OK or GFX_ERR_PARSE (why): also a text of only white space */
    bool     pending;              /* the draft differs from the applied row (text or enc / nmode / fixed_n / map) */
    enc_kind requested, kind;      /* ENC_AUTO (or the kind asked for) and the resolved kind */
    map_kind map;                  /* the draft's mapping */
    enc_row  row;                  /* n, m_in, m, capped, padded, max_sym, max_at */
    uint64_t v[MAT_MAX_N];         /* the row zero padded to n (the first n symbols; research mappings: the first ones) */
    uint64_t tail[4];              /* the first symbols after the cap (ignored) */
    uint32_t n_tail;
    uint32_t n_skipped, skipped_cp[3], n_pairs, n_invalid;
    char     note[160];            /* symbols.note */
    uint32_t fits, hidden;         /* galaxies that would hold it / not (universe_count_fitting; 0 without a universe) */
    bool     open_hidden;          /* the open galaxy (level >= galaxy) would be hidden */
    double   galaxy_s, solar_s;    /* universe_estimate_row of the open galaxy for the draft (-1: nothing open) */
    bool     heavy;                /* galaxy level: galaxy_s above heavy_seconds; solar / planet level: solar_s */
    row_structure structure;       /* Direct only, else ROW_PLAIN */
    uint64_t lambda;
    uint32_t period;
    row_draft_class cls;           /* none / invalid / waiting (Enter or Apply) / pending (applies after 0.7 s) */
    char     why[200];             /* invalid: the reason (M28-M30); waiting: M2-M5 */
} app_row_info;
const app_row_info *app_row_preview(app *A);   /* the draft in A->input / A->set; cached by key; never blocks */
/* apply the draft live (Enter, Apply, script 'row'): no explosion, the place is kept (a hidden open galaxy: back to the
 * universe); a heavy galaxy recompute opens the estimate dialog. False: nothing changed, *why (may be NULL). Without a
 * universe it explodes one. */
bool app_apply_row(app *A, char *why, size_t cap);
/* the automatic apply (the debounce, the field losing the focus, a combo change): only a PENDING draft; a recompute that
 * turns out heavy starts nothing and opens no dialog (a Compute button waits) */
bool app_apply_row_auto(app *A);
void app_revert_row(app *A);                   /* the draft back to the applied row */
bool app_row_pending(const app *A);
void app_row_edited(app *A);                   /* the row field changed: (re)start the debounce */
void app_focus_row(app *A);                    /* the row field takes the keyboard focus (R, F2) */
void app_set_number_format(app *A, int fmt);   /* GFX_NUMFMT_DEC / HEX / POLY: applies at once (Planet tab, Settings) */
/* test tooling (script 'type'): one code point per frame into the typed text of A->in (an ASCII letter or digit also
 * presses its key in that frame) */
void app_text_inject(app *A, const char *utf8);
bool app_text_pending(const app *A);
/* rebuild for a new field range or new sampling (Extend, Settings Apply): the draft when it can be applied, else the
 * applied row (the draft stays a draft); the fields the user added survive a new range; the explosion plays */
void app_rebuild(app *A);
/* (re)compute galaxy gi in place: no flight, no change of level or selection. ASK: heavy -> the estimate dialog
 * (est_in_place); QUIET: heavy -> nothing starts (status, Compute buttons); CONFIRMED: start. A hidden gi: a toast. */
enum { AC_RECOMPUTE_ASK = 0, AC_RECOMPUTE_QUIET = 1, AC_RECOMPUTE_CONFIRMED = 2 };
void app_recompute_galaxy(app *A, uint32_t gi, int mode);
/* why galaxy gi cannot hold the applied row: "it holds the numbers 0 to 255; your row's largest is 300" ("" visible) */
void app_hidden_reason(const app *A, uint32_t gi, char *buf, size_t cap);

/* ---- actions (implemented in app_core.c; the panels call these) ---- */
/* create/recreate the universe from A->input + A->set (the explosion plays); false with a status line and nothing
 * changed when the text cannot be applied (no symbols, only white space, a parse error) */
bool app_explode(app *A);
void app_add_field(app *A, uint32_t p, uint32_t k);         /* add GF(p^k) and fly to it (a hidden one: a toast only) */
void app_select_galaxy(app *A, uint32_t gi);                /* select (no flight) */
void app_open_galaxy(app *A, uint32_t gi, bool confirmed);  /* estimate -> modal if heavy and !confirmed -> open + fly */
void app_estimate_status(app *A);                           /* (leftovers) status line of the estimate dialog (A->est) */
void app_select_solar(app *A, uint32_t gi, uint32_t si);
void app_open_solar(app *A, uint32_t gi, uint32_t si);      /* compute + fly in */
void app_select_planet(app *A, uint32_t planet, bool fly);  /* in the focused solar system */
void app_fly_to_selection(app *A);
void app_go_up(app *A);                                     /* planet -> solar -> galaxy -> universe */
void app_go_home(app *A);                                   /* universe overview */
void app_set_word_hit(app *A, int stream, int32_t hit);     /* -1 clears; computes word_planets, flies to them */
void app_extend_backward(app *A);                           /* root search for the focused solar system */
void app_screenshot(app *A, const char *path);              /* NULL: auto name next to the exe */
/* galaxy layout (SPEC 10): sets A->set.layout (the next explosion keeps it) and re-places the galaxies of the universe
 * without blocking (universe_request_layout: nothing is recomputed, no job cancelled): cached positions of L are
 * swapped in at once, otherwise a pool task places the galaxies (2-3 ms for the default universe, 0.8 s / 2.5 s for
 * clusters / wheel with a million galaxies; toast and progress bar after 0.15 s, Cancel in the progress bar stops it) and
 * app_frame installs
 * them. While one is being placed, another request is ignored (a toast says so). At install time the camera flies to
 * the new overview at the universe level; inside a galaxy, solar system or at a planet it moves with the focused galaxy
 * (that galaxy, its stars and planets keep their place on screen). Toast "Galaxy layout: clusters" / "Galaxy layout:
 * colour wheel". Hotkey L, script 'layout', --layout, Settings. */
void app_set_layout(app *A, galaxy_layout L);
bool app_layout_pending(const app *A, galaxy_layout *target);   /* a switch is being placed (its target) */
const solar  *app_focused_solar(const app *A);              /* NULL unless level == VIEW_SOLAR and READY */
const galaxy *app_focused_galaxy(const app *A);

/* ---- panels (implemented in app_panels*.c; app_core calls them every frame in this order) ---- */
void panels_title(app *A);        /* title screen: input, options, numerology card, Explode */
void panels_hud(app *A);          /* breadcrumbs, status/progress bar, audio + view toggles, GPU/CPU badge, FPS */
void panels_left(app *A);         /* universe: galaxy browser; galaxy: solar system list + galaxy insights */
void panels_inspector(app *A);    /* tabs: Overview, Streams, Words, Planet, Math, Export */
void panels_search(app *A);       /* Ctrl+F search popup */
void panels_settings(app *A);     /* settings + add field + load word list */
void panels_modals(app *A);       /* heavy-galaxy estimate dialog, add-field dialog */
void panels_help(app *A);         /* H: controls, colour legend (SPEC 10), research notes with status labels */
void panels_labels(app *A);       /* draws render_labels() world labels (before the panels) */

/* ---- app-core internals (appended; used by main.c, app_core.c, app_script.c - the panels need none of these) ---- */
bool app_core_create(app *A);                     /* private state + default view; after the subsystems exist */
void app_core_destroy(app *A);                    /* universe, word planets, private state (before the subsystems) */
void app_frame(app *A);                           /* one frame: poll, camera, scene, panels, input, present */
bool app_busy(const app *A);                      /* jobs running or opens pending (script 'wait') */
void app_camera_place(app *A, const double pos[3], double yaw, double pitch);   /* radians; stops flights */
void app_key_inject(app *A, int vk, bool ctrl, bool shift, bool alt);          /* pressed in the next frame */
void app_mouse_inject(app *A, int x, int y, bool dbl);  /* test tooling: move there next frame, left click after */
void app_mouse_hold(app *A, int x, int y, bool on);     /* test tooling: keep the pointer there (hover), on = false ends */
bool app_find_galaxy(const app *A, const char *name_or_index, uint32_t *gi);
bool app_find_solar(const app *A, uint32_t gi, const char *label_or_index, uint32_t *si);
void app_open_solar_label(app *A, uint32_t gi, const char *label);  /* opens the galaxy first, resolves later */
/* scripted runs measure the estimate's throughput in place (frame-exact tours); on = the interactive task path (tests) */
void app_set_async_estimate(app *A, bool on);
bool app_estimate_waiting(const app *A);          /* a galaxy open waits for its estimate's throughput measurement */
/* test tooling (script 'framestat'): the real frame durations since the last call (count, longest, mean, frames over
 * 50 ms) as one line; resets them */
void app_framestat(app *A, char *buf, size_t cap);
void app_framelog(app *A, uint32_t frames);       /* test tooling (script 'framelog'): print the next n frame durations */
/* "enc" auto|ascii|utf8|utf16|numbers|hex|a1z26|a0z25|pythagorean|chaldean|runes (aliases bytes, utf-8, utf-16, num),
 * "n" 2..16|len, "map" direct|spread|pack|auto, "rule" inv|strict|frob|invfrob, "letters" mod26|a1|runes, "layout"
 * clusters|wheel, "numfmt" dec|hex|poly: 0 = set, -1 = unknown key, -2 = bad value (app_script.c); only the settings
 * struct changes (app_set_layout switches a universe, app_set_number_format relabels one) */
int  app_set_option(universe_settings *set, const char *key, const char *value);
int  app_script_create(app *A, const char *text); /* app_script.c: "@file" reads the commands from a file */
void app_script_step(app *A);                     /* once per frame, after ui_end_frame */
bool app_script_waiting(const app *A);            /* a 'wait' is in progress */
void app_script_destroy(app *A);

#endif
