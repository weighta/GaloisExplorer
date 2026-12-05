/* render.h - the 3D universe renderer (OpenGL 4.3+ core). Draws galaxies, solar systems and planets from the
 * universe data model with level of detail, picking, labels and screenshots. SPEC 10 defines what every
 * visual property means; the renderer must not invent data.
 *
 * Frame protocol (all on the main thread with the GL context current):
 *   render_begin(R, w, h)      allocate/resize internal targets (HDR scene + final LDR target)
 *   render_scene(R, &view)     3D scene into the HDR target, tone-mapped into the final target, which stays bound
 *   ... UI draws into the bound final target ...
 *   render_present(R)          blit the final target to the window (skip in hidden/offscreen mode if desired)
 *   render_save_png(R, path)   any time after render_scene: writes the final target (scene + UI) to a PNG
 */
#ifndef RENDER_H
#define RENDER_H

#include "camera.h"
#include "universe.h"

typedef struct render_ctx render_ctx;

typedef enum { VIEW_UNIVERSE = 0, VIEW_GALAXY = 1, VIEW_SOLAR = 2 } view_level;
typedef enum { PICK_NONE = 0, PICK_GALAXY, PICK_SOLAR, PICK_PLANET } pick_kind;

typedef struct {
    const universe *U;
    const camera   *cam;
    int      width, height;
    double   time;                   /* seconds, for animation */
    view_level level;
    uint32_t gi, si;                 /* focused galaxy (level >= GALAXY) and solar system (level == SOLAR) */
    pick_kind hover_kind;  uint32_t hover_gi, hover_si, hover_planet;
    pick_kind sel_kind;    uint32_t sel_gi, sel_si, sel_planet;
    const uint32_t *word_planets;    /* planets spanned by the selected word hit, in order (drawn as a glowing path) */
    uint32_t n_word_planets;
    bool  show_orbits;               /* orbit curves of the focused solar system */
    bool  show_filaments;            /* subfield filaments between galaxies */
    bool  show_labels;
    float exposure;                  /* tone-mapping exposure, default 1 */
    float planet_scale;              /* user multiplier for planet radii, default 1 */
} render_view;

render_ctx *render_create(void);     /* GL context must be current; compiles shaders, creates static buffers */
void render_destroy(render_ctx *R);

void render_begin(render_ctx *R, int width, int height);
void render_scene(render_ctx *R, const render_view *V);
void render_present(render_ctx *R);

typedef struct { pick_kind kind; uint32_t gi, si, planet; double world[3]; } pick_result;
/* Object under pixel (px, py) (top-left origin) for the given view (GPU id buffer). Waits for the GPU (clicks). */
pick_result render_pick(render_ctx *R, const render_view *V, int px, int py);
/* (polish-c, crit-perf-07) The same without waiting, for hover: render_pick_request draws the id box and starts its
 * copy into a buffer (false if a request is still pending, or nothing can be picked there); render_pick_poll returns 1
 * and the result once the GPU has finished, 0 while it has not, -1 when the result was dropped (the view's level, galaxy
 * or solar system, or the galaxy layout (universe.layout_version), changed meanwhile). One request at a time. */
bool render_pick_request(render_ctx *R, const render_view *V, int px, int py);
int  render_pick_poll(render_ctx *R, const render_view *V, pick_result *out);

/* World-anchored labels produced by the last render_scene (galaxy names, IRR labels, planet indices near the
 * camera). The app draws them with the UI font. Sorted by importance, already de-cluttered. */
typedef struct { float x, y; float alpha; uint32_t color; int big; char text[64]; } render_label;
size_t render_labels(const render_ctx *R, const render_label **out);

int  render_save_png(render_ctx *R, const char *path);   /* 0 on success; standard PNG, no external libs */
/* (polish-c, crit-perf-08) render_save_png in two steps, so that the PNG encoding (0.1 s at 1080p, up to 0.9 s at 4K)
 * can run off the main thread: render_capture copies the final target into a malloc'ed top-down RGB buffer (free() it;
 * returns 0 or render_save_png's error codes); render_png_encode writes such a buffer to a PNG file from any thread. */
int  render_capture(render_ctx *R, uint8_t **rgb, int *w, int *h);
int  render_png_encode(const char *path, const uint8_t *rgb, int w, int h);

typedef struct {
    uint32_t galaxies_drawn, solars_drawn, planets_drawn, planets_detailed;
    double   cpu_ms;
} render_stats;
void render_get_stats(const render_ctx *R, render_stats *out);
/* Drop cached GPU data of a solar system (si = UINT32_MAX: the whole galaxy). */
void render_forget(render_ctx *R, uint32_t gi, uint32_t si);

/* ---- label placement aids (added by the integration pass; additive) ---- */
/* Exact text width in px of a label as the app will draw it (big = the larger font); *line_h receives the line
 * height. Without it both are estimated from the string length, which lets wide labels overlap. */
typedef float (*render_measure_fn)(void *user, const char *utf8, int big, float *line_h);
void render_set_label_measure(render_ctx *R, render_measure_fn fn, void *user);
/* Screen rectangles {x, y, w, h} (px, top-left origin) no label may touch, e.g. the UI panels drawn over the
 * scene; kept for the following render_scene calls until replaced (n = 0 clears, at most 32 are used). */
void render_set_label_avoid(render_ctx *R, const float (*rects)[4], int n);

#endif
