/* ui.c - immediate-mode user interface of MGFE (implements ui.h). OpenGL 4.3 core, no third-party code.
 *
 * HOW IT WORKS
 *  - Every widget call lays itself out in the current panel, handles input and appends quads (4 vertices) to the
 *    current draw layer. ui_end_frame copies all quads into one streaming vertex buffer (persistently mapped
 *    ring of 3 frames when GL 4.4 is available, an orphaned buffer otherwise) and draws them with one shader:
 *        mode 0  text      coverage from the R8 glyph atlas (fonts rasterised by font_gdi.c at start-up)
 *        mode 1  fill      signed distance to a rounded box (rects, rounded rects, circles, capsule lines), 1 px AA
 *        mode 2  stroke    inner stroke of a rounded box (outlines, rings)
 *        mode 3  shadow    soft falloff around a rounded box (drop shadows, focus glow)
 *    Colours are straight RGBA (UI_RGBA); the shader premultiplies; blending is premultiplied alpha.
 *  - Layers, drawn in this order: BASE (free drawing outside panels, e.g. world labels) < PANEL (panels in call
 *    order) < MODAL (dimmer + modal panel) < POPUP (combo lists) < TOAST < TOOLTIP (also ui_overlay_begin drawing;
 *    toasts move under the MODAL layer while a dialog is open). Each layer keeps a list of
 *    scissor commands; one glDrawElementsBaseVertex per scissor change.
 *  - Input routing: the panel rectangles of the PREVIOUS frame decide which region is under the mouse, so a widget
 *    reacts only when its panel is the topmost one at the pointer; a modal blocks everything below it; an open
 *    combo popup takes the click that closes it. A button press that starts outside the UI belongs to the app
 *    until all buttons are released (the camera keeps its drag even when the pointer crosses a panel).
 *  - IDs: hash(panel id, label). When the same label repeats inside a panel the n-th occurrence (call order) gets
 *    a distinct id. Text after "##" is hashed but not displayed ("Fly there##46"); for ui_input_text the visible
 *    part of `id` is the placeholder shown while the field is empty.
 *  - Units: all API coordinates and sizes are physical pixels, origin top-left (pass sizes multiplied by the dpi
 *    scale). Fonts and internal metrics (padding, row height, radii) are scaled by the dpi given to ui_create.
 *  - No per-frame heap allocation: vertex/command arrays, the state store and scratch buffers only grow (rarely).
 *
 * CONVENTIONS NOT SPELLED OUT IN ui.h
 *  - ui_draw_text(x, y): y is the TOP of the line box (baseline = y + ascent); '\n' starts a new line
 *    ui_font_height() further down. Text is snapped to whole pixels (crisp 1:1 atlas texels). Kerning-free.
 *  - UI_FONT_TITLE carries +0.12 em letter spacing (APP.md: "thin, wide letter-spacing").
 *  - Panels: h <= 0 = height follows the content (measured; background drawn at ui_panel_end). A titled panel
 *    collapses with its chevron button or a double-click on the title bar (ui_panel_begin then returns false).
 *  - Modal: ui_modal_begin returns false when the user pressed Esc (treat as Cancel; do not call ui_modal_end).
 *    h <= 0 = auto height. Esc goes to the innermost owner: focused text field, open combo list, then the modal.
 *  - ui_wants_keyboard: a field has focus, a combo list or a modal is open, or the UI consumed a key (Esc) this
 *    frame. ui_wants_mouse: pointer over a panel/popup, a modal is shown, or a press that began on the UI is held.
 *  - Text fields: UI_INPUT_AUTOFOCUS takes the focus when the field first appears and whenever text is typed
 *    while no field has the focus (type-to-focus). Tab / Shift+Tab cycle through the fields of the frame.
 *    Double-click selects a word; drag selects; Ctrl+Left/Right/Backspace/Delete work on words.
 *  - ui_list: row_h <= 0 = default row height, height <= 0 = fill the rest of the panel. The row callback
 *    receives the full row rectangle and should only use ui_draw_* (it runs inside the list's scissor).
 *  - Toasts: seconds <= 0 = 4 s; at most 8 (the oldest is dropped).
 *  - MGFE_UI_ORPHAN=1 in the environment forces the GL 4.3 orphaned-buffer path (diagnostics).
 *
 * GL STATE: ui_end_frame changes and then restores the program, VAO, GL_ARRAY_BUFFER binding, active texture
 * unit and unit-0 texture/sampler, viewport, scissor box and test, blend enable/func/equation, depth test, cull
 * face, stencil test and GL_FRAMEBUFFER_SRGB. It assumes fill polygon mode, full colour write mask, no logic op,
 * no rasterizer discard and no enabled user clip distances. ui_create/ui_destroy need the context current and
 * restore the bindings they touch (incl. the pixel-unpack state). Owner: ui. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include "ui.h"
#include "ui_font.h"
#include "gl.h"

/* ============================================================================================== constants === */
#define UI_MAX_PANELS     8       /* nesting depth incl. the implicit root (a panel inside a modal, ...) */
#define UI_MAX_CLIP      32
#define UI_MAX_REGIONS  128
#define UI_MAX_COLS      16
#define UI_MAX_TOASTS     8
#define UI_MAX_FOCUS    128
#define UI_IDSET       8192       /* power of two */
#define UI_STORE_MIN   2048       /* power of two */
#define UI_RING           3       /* frames in flight for the persistent vertex buffer */
#define UI_BG_QUADS       6       /* quads reserved for a deferred panel background (auto height) */
#define UI_TOOLTIP_DELAY  0.4

/* tooltips (and ui_overlay_begin drawing, e.g. the app's hover card) sit at the very top, just above the toasts */
enum { L_BASE = 0, L_PANEL, L_MODAL, L_POPUP, L_TOAST, L_TOOLTIP, L_COUNT, L_SCRATCH = L_COUNT };
enum { M_TEXT = 0, M_FILL = 1, M_STROKE = 2, M_SHADOW = 3 };
enum { OWNER_NONE = 0, OWNER_UI, OWNER_APP };
enum { ESC_NONE = 0, ESC_FIELD, ESC_POPUP, ESC_MODAL };
enum { B_HOVER = 1, B_PRESS = 2, B_CLICK = 4, B_HELD = 8, B_DOUBLE = 16, B_RELEASE = 32 };

#define ID_ROOT    0x524F4F54u    /* region of free drawing / widgets outside any panel */
#define ID_BLOCKED 0x0B10C4EDu    /* "hovered region" while a modal blocks everything under the pointer */

/* ---- style (APP.md section 3, design B8): the console theme - opaque black, white text and 1 px white frames, square corners,
 *      no gradients, sheens, shadows or glows; "pressed" and "current" are inverse video (white fill, black text) ---- */
#define C_TEXT         UI_COL_TEXT
#define C_DIM          UI_COL_DIM
#define C_ACCENT       UI_COL_ACCENT
#define C_PANEL_TOP    UI_COL_PANEL
#define C_PANEL_BOT    UI_COL_PANEL
#define C_BORDER       UI_COL_LINE                  /* panel, dialog, popup, tooltip and toast frames           */
#define C_BORDER_FIELD UI_COL_LINE_DIM              /* idle frames of fields, buttons, combos, lists            */
#define C_BORDER_HOT   UI_RGBA(255, 255, 255, 255)  /* hovered widget frame                                     */
#define C_RULE         UI_COL_RULE                  /* heading rules, separators                                */
#define C_FIELD_TOP    UI_RGBA(0, 0, 0, 255)
#define C_FIELD_BOT    UI_RGBA(0, 0, 0, 255)
#define C_HOVER        UI_COL_HOVER_BG
#define C_SEL          UI_COL_SEL_BG
#define C_ZEBRA        UI_RGBA(14, 14, 14, 255)
#define C_SCROLL       UI_RGBA(120, 120, 120, 255)
#define C_SCROLL_HOT   UI_RGBA(255, 255, 255, 255)
#define C_DIMMER       UI_RGBA(0, 0, 0, 170)
#define C_POPUP_TOP    UI_RGBA(0, 0, 0, 255)
#define C_POPUP_BOT    UI_RGBA(0, 0, 0, 255)
#define C_INK          UI_COL_INK                   /* black text / marks on white (inverse) fills              */
#define C_DISABLED     UI_COL_DISABLED
#define C_DIS_FRAME    UI_RGBA(48, 48, 48, 255)

/* ================================================================================================= types === */
typedef struct { float x, y, w, h; } rectf;
typedef struct { int x0, y0, x1, y1; } irect;

typedef struct {
    float    x, y;        /* screen px */
    float    u, v;        /* atlas uv (text) or local coordinates relative to the shape centre (shapes) */
    uint32_t col;         /* UI_RGBA, straight alpha */
    float    p[4];        /* shapes: half width, half height, corner radius, stroke width / shadow softness */
    float    mode;
} ui_vtx;

typedef struct { irect clip; uint32_t first, count; } ui_cmd;        /* quads [first, first+count) */

typedef struct {
    ui_vtx  *v;   uint32_t nq, capq;     /* 4 vertices per quad */
    ui_cmd  *cmd; uint32_t ncmd, capcmd;
} ui_layer;

typedef struct { uint32_t id; rectf r; int layer; } ui_region;

typedef struct {                          /* persistent per-id state (panels, lists, collapsing headers) */
    uint32_t key, frame;
    double   d;
    float    f[4];
    int32_t  i[4];
} ui_store;

typedef struct {
    float x0, x1;                         /* content columns span */
    float y;                              /* top of the next row */
    float y_start;                        /* top of the first row (unscrolled) */
    float bottom;                         /* lowest item edge so far */
    int   cols;
    float spec[UI_MAX_COLS];
    bool  spec_null;
    float spec_h;                         /* fixed row height, 0 = natural height of each widget */
    bool  in_row;
    int   col;
    float row_y, row_h;
    float cx[UI_MAX_COLS], cw[UI_MAX_COLS];
} ui_layout;

typedef struct {
    uint32_t  id;                         /* region id */
    uint32_t  seed;                       /* id seed of the widgets inside */
    ui_store *st;
    uint32_t  flags;
    int       layer, prev_layer;
    uint32_t  prev_region;
    int       clip_base;
    rectf     r, view;
    float     scroll, content_prev;
    bool      has_title, scrollbar, auto_h, modal;
    float     title_h;
    uint32_t  bg_first;                   /* auto height: reserved background quads */
    ui_layout lay;
    float     footer_h;                   /* ui_modal_begin_footer: pinned band at the bottom (0 = none) */
    bool      in_footer;                  /* ui_modal_footer was called: the layout is the footer's */
    float     content_final;              /* scrolling content height measured when the footer began */
} ui_panel;

typedef struct {
    uint32_t id;                          /* field the state belongs to */
    int      cur, anc;                    /* caret and selection anchor (byte offsets) */
    float    scroll;                      /* horizontal scroll in px */
    double   blink_t0;
    bool     select_all_on_init;
    bool     word_sel;                    /* the current mouse press was a double click (word selection) */
} ui_edit;

typedef struct {
    char     text[256];
    uint32_t color;
    uint32_t tag;                         /* ui_toast_tagged: 0 = untagged */
    double   t0;
    float    dur, y;
    bool     placed;
} ui_toast_item;

typedef struct {
    float pad, sx, sy, row_h, title_h, radius, radius_s, border, sb_w, thumb_min, check, list_row_h,
          big_h, prog_h, wheel, tip_max_w, toast_w, shadow;
} ui_metrics;

typedef struct { uint32_t id, frame; } ui_idslot;

struct ui_ctx {
    float      dpi;
    ui_fontset fs;
    float      inv_aw, inv_ah;
    ui_metrics m;

    /* ---- GL ---- */
    GLuint   prog, vao, vbo, ibo, tex;
    GLint    loc_screen, loc_flip;
    bool     persistent;
    uint8_t *mapped;
    size_t   vbo_region;                  /* bytes per ring region (or the whole buffer when orphaning) */
    int      region;
    GLsync   fence[UI_RING];
    uint32_t ibo_quads;
    bool     gl_ok;
    bool     gl_defaults;                 /* ui_set_gl_defaults: no state read-back around the draw */

    /* ---- frame ---- */
    bool       in_frame;
    int        W, H;
    const plat_input *in;
    plat_input in_none;
    double     time, dt;
    uint32_t   frame;
    float      mx, my;

    /* ---- drawing ---- */
    ui_layer layer[L_COUNT + 1];          /* + scratch layer for deferred panel backgrounds */
    int      cur_layer;
    irect    clip;                        /* current clip (intersection of the stack) */
    irect    clip_stack[UI_MAX_CLIP];
    int      nclip;
    irect    screen;

    /* ---- regions / panels ---- */
    ui_region reg_prev[UI_MAX_REGIONS], reg_cur[UI_MAX_REGIONS];
    int       nreg_prev, nreg_cur;
    uint32_t  hover_region, cur_region;
    bool      over_ui;
    bool      modal_prev, modal_cur;
    uint32_t  modal_id_prev, modal_id_cur;
    double    modal_t0;
    float     pending_footer;             /* ui_modal_begin_footer -> panel_begin_ex */
    ui_panel  pstack[UI_MAX_PANELS];
    int       np;

    /* ---- interaction ---- */
    ui_idslot idset[UI_IDSET];
    uint32_t  idset_n;
    uint32_t  active;
    bool      active_seen;
    bool      press_used;
    int       owner;
    float     drag_x, drag_y;             /* grab offset of the current drag */
    uint32_t  last_id;
    rectf     last_r;
    bool      last_hovered, last_clicked;
    uint32_t  wheel_owner_prev, wheel_owner_cur;
    bool      wheel_used;
    int       esc_target;
    bool      esc_used;
    int       cursor_want, cursor_set;

    /* ---- keyboard focus ---- */
    uint32_t  focus;
    bool      focus_seen, focus_claimed;
    uint32_t  focus_order[UI_MAX_FOCUS], focus_prev[UI_MAX_FOCUS];
    int       nfocus, nfocus_prev;
    int       tab_req;
    ui_edit   ed;
    char      focus_req[32];              /* ui_focus_request: the label part after "##" of the field to focus ("" none) */
    int       focus_req_frames;           /* ui_begin_frame calls left for it */

    /* ---- combo popup ---- */
    uint32_t  popup_id;
    bool      popup_seen;
    rectf     popup_r_prev, popup_r_cur, popup_anchor_prev, popup_anchor_cur;
    float     popup_scroll;

    /* ---- tooltip ---- */
    uint32_t  tip_id, tip_cur;
    double    tip_t0;
    bool      tip_have;
    char      tip_text[1024];

    /* ---- toasts ---- */
    ui_toast_item toasts[UI_MAX_TOASTS];
    int       ntoasts;
    rectf     toast_area;                 /* w <= 0: the window (reset by ui_begin_frame) */
    int       toast_style;                /* UI_TOAST_CARDS / UI_TOAST_TICKER (reset by ui_begin_frame) */
    float     toast_rects[UI_MAX_TOASTS][4];   /* where the toasts were drawn last (ui_toast_rects) */
    int       ntoast_rects;
    int       overlay_depth, overlay_layer, overlay_clip;   /* ui_overlay_begin / ui_overlay_end */

    /* ---- persistent state + scratch ---- */
    ui_store *store;
    uint32_t  store_cap, store_n;
    ui_store  store_dummy;
    char     *fmt;   size_t fmt_cap;      /* printf scratch */
    char     *clipb; size_t clipb_cap;    /* clipboard scratch */
    uint32_t  allocs;                     /* heap (re)allocations after ui_create (diagnostics) */
    uint32_t  draws, quads_drawn;         /* last frame (diagnostics) */
};

/* ================================================================================================ helpers === */
static inline float minf(float a, float b) { return a < b ? a : b; }
static inline float maxf(float a, float b) { return a > b ? a : b; }
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline int   mini(int a, int b) { return a < b ? a : b; }
static inline int   maxi(int a, int b) { return a > b ? a : b; }

static inline bool pt_in(float x, float y, rectf r) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
static inline rectf rect(float x, float y, float w, float h) { rectf r = { x, y, w, h }; return r; }

static inline uint32_t col_alpha(uint32_t c, float a01)          /* replace alpha */
{
    int a = (int)(clampf(a01, 0.0f, 1.0f) * 255.0f + 0.5f);
    return (c & 0x00FFFFFFu) | ((uint32_t)a << 24);
}
static inline uint32_t col_scale_alpha(uint32_t c, float f)      /* multiply alpha */
{
    float a = (float)(c >> 24) * clampf(f, 0.0f, 1.0f);
    return (c & 0x00FFFFFFu) | ((uint32_t)(a + 0.5f) << 24);
}
static inline uint32_t col_mix(uint32_t a, uint32_t b, float t) /* linear mix of straight RGBA */
{
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        float x = (float)((a >> s) & 0xFF), y = (float)((b >> s) & 0xFF);
        r |= (uint32_t)(x + (y - x) * t + 0.5f) << s;
    }
    return r;
}

/* ---- hashing ---- */
static inline uint32_t hash_mix(uint32_t x)
{
    x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
    return x;
}
static uint32_t hash_str(uint32_t seed, const char *s)
{
    uint32_t h = 2166136261u ^ hash_mix(seed);
    if (s) for (; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
    h = hash_mix(h);
    return h ? h : 1u;
}
static inline uint32_t hash_u32(uint32_t seed, uint32_t v)
{
    uint32_t h = hash_mix(seed ^ hash_mix(v + 0x9E3779B9u));
    return h ? h : 1u;
}

/* visible part of a label: everything before "##" */
static const char *label_end(const char *s)
{
    if (!s) return NULL;
    const char *p = strstr(s, "##");
    return p ? p : s + strlen(s);
}

/* ---- UTF-8 ---- */
static const char *utf8_decode(const char *s, const char *e, uint32_t *cp)
{
    const unsigned char *p = (const unsigned char *)s;
    unsigned c = p[0];
    if (c < 0x80) { *cp = c; return s + 1; }
    int n;
    uint32_t v, min;
    if ((c & 0xE0) == 0xC0)      { n = 1; v = c & 0x1F; min = 0x80; }
    else if ((c & 0xF0) == 0xE0) { n = 2; v = c & 0x0F; min = 0x800; }
    else if ((c & 0xF8) == 0xF0) { n = 3; v = c & 0x07; min = 0x10000; }
    else { *cp = 0xFFFD; return s + 1; }
    if (e - s < n + 1) { *cp = 0xFFFD; return s + 1; }
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xC0) != 0x80) { *cp = 0xFFFD; return s + 1; }
        v = (v << 6) | (p[i] & 0x3F);
    }
    if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) v = 0xFFFD;
    *cp = v;
    return s + n + 1;
}

static int utf8_encode(uint32_t cp, char out[4])
{
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp > 0x10FFFF) { cp = 0xFFFD; return utf8_encode(cp, out); }
    out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* ---- printf into the growable scratch buffer (grows rarely; never shrinks) ---- */
static const char *vfmt(ui_ctx *U, const char *fmt, va_list ap)
{
    if (!fmt) return "";
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(U->fmt, U->fmt_cap, fmt, ap2);
    va_end(ap2);
    if (n < 0) { U->fmt[0] = 0; return U->fmt; }
    if ((size_t)n >= U->fmt_cap) {
        size_t cap = U->fmt_cap;
        while (cap <= (size_t)n) cap *= 2;
        char *p = (char *)realloc(U->fmt, cap);
        if (p) {
            U->fmt = p;
            U->fmt_cap = cap;
            U->allocs++;
            vsnprintf(U->fmt, U->fmt_cap, fmt, ap);
        }
    }
    return U->fmt;
}

/* ========================================================================================= state store === */
static bool store_alloc(ui_ctx *U, uint32_t cap)
{
    ui_store *old = U->store;
    uint32_t old_cap = U->store_cap;
    ui_store *s = (ui_store *)calloc(cap, sizeof(ui_store));
    if (!s) return false;
    U->store = s;
    U->store_cap = cap;
    U->store_n = 0;
    if (old) {
        for (uint32_t i = 0; i < old_cap; i++) {
            const ui_store *e = &old[i];
            if (!e->key || U->frame - e->frame > 3600u) continue;         /* drop state unused for ~1 min */
            uint32_t j = hash_mix(e->key) & (cap - 1);
            while (s[j].key) j = (j + 1) & (cap - 1);
            s[j] = *e;
            U->store_n++;
        }
        free(old);
        U->allocs++;
    }
    return true;
}

/* Never grows inside a frame (pointers stay valid until the next ui_begin_frame). */
static ui_store *store_get(ui_ctx *U, uint32_t key, bool *created)
{
    if (!key) key = 1;
    uint32_t mask = U->store_cap - 1, i = hash_mix(key) & mask;
    for (;;) {
        ui_store *s = &U->store[i];
        if (s->key == key) { s->frame = U->frame; if (created) *created = false; return s; }
        if (!s->key) {
            if ((U->store_n + 1) * 10u > U->store_cap * 9u) {           /* full: state is not kept */
                memset(&U->store_dummy, 0, sizeof U->store_dummy);
                U->store_dummy.key = key;
                if (created) *created = true;
                return &U->store_dummy;
            }
            memset(s, 0, sizeof *s);
            s->key = key;
            s->frame = U->frame;
            U->store_n++;
            if (created) *created = true;
            return s;
        }
        i = (i + 1) & mask;
    }
}

static void store_maintain(ui_ctx *U)          /* begin of frame only */
{
    if (U->store_n * 10u <= U->store_cap * 6u) return;
    uint32_t cap = U->store_cap;
    store_alloc(U, cap);                         /* evict stale entries */
    if (U->store_n * 10u > cap * 5u) store_alloc(U, cap * 2);
}

/* ============================================================================================ widget ids === */
static bool idset_insert(ui_ctx *U, uint32_t id)
{
    if (U->idset_n * 4u >= UI_IDSET * 3u) return true;                 /* full: skip de-duplication */
    uint32_t i = hash_mix(id) & (UI_IDSET - 1);
    for (;;) {
        ui_idslot *s = &U->idset[i];
        if (s->frame != U->frame) { s->id = id; s->frame = U->frame; U->idset_n++; return true; }
        if (s->id == id) return false;
        i = (i + 1) & (UI_IDSET - 1);
    }
}

static inline ui_panel *cur_panel(ui_ctx *U) { return &U->pstack[U->np - 1]; }

/* hash(panel, label); the n-th repetition of a label inside the panel this frame gets the n-th variant */
static uint32_t make_id(ui_ctx *U, const char *label)
{
    uint32_t base = hash_str(cur_panel(U)->seed, label ? label : "");
    uint32_t id = base;
    for (uint32_t k = 1; !idset_insert(U, id) && k < 4096; k++) id = hash_u32(base, k);
    return id;
}

/* ================================================================================================ drawing === */
static inline bool irect_eq(irect a, irect b) { return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1; }

static bool grow(void **p, uint32_t *cap, size_t elem, uint32_t need, ui_ctx *U)
{
    if (need <= *cap) return true;
    uint32_t c = *cap ? *cap : 256;
    while (c < need) c *= 2;
    void *q = realloc(*p, (size_t)c * elem);
    if (!q) return false;
    *p = q;
    *cap = c;
    U->allocs++;
    return true;
}

/* Next quad of the current layer under the current clip; NULL when out of memory. */
static ui_vtx *quad_alloc(ui_ctx *U)
{
    ui_layer *L = &U->layer[U->cur_layer];
    if (L->nq >= L->capq) {
        uint32_t capv = L->capq;
        void *p = L->v;
        if (!grow(&p, &capv, sizeof(ui_vtx) * 4, L->nq + 1, U)) return NULL;
        L->v = (ui_vtx *)p;
        L->capq = capv;
    }
    if (L->ncmd == 0 || !irect_eq(L->cmd[L->ncmd - 1].clip, U->clip)) {
        void *p = L->cmd;
        if (!grow(&p, &L->capcmd, sizeof(ui_cmd), L->ncmd + 1, U)) return NULL;
        L->cmd = (ui_cmd *)p;
        L->cmd[L->ncmd].clip = U->clip;
        L->cmd[L->ncmd].first = L->nq;
        L->cmd[L->ncmd].count = 0;
        L->ncmd++;
    }
    L->cmd[L->ncmd - 1].count++;
    return &L->v[(size_t)(L->nq++) * 4];
}

static inline void vset(ui_vtx *v, float x, float y, float u, float w, uint32_t c, float p0, float p1, float p2,
                        float p3, float mode)
{
    v->x = x; v->y = y; v->u = u; v->v = w; v->col = c;
    v->p[0] = p0; v->p[1] = p1; v->p[2] = p2; v->p[3] = p3; v->mode = mode;
}

static inline bool culled(const ui_ctx *U, float x0, float y0, float x1, float y1)
{
    return x1 <= (float)U->clip.x0 || x0 >= (float)U->clip.x1 || y1 <= (float)U->clip.y0 || y0 >= (float)U->clip.y1;
}

/* Rounded box shape (mode M_FILL / M_STROKE / M_SHADOW) with one colour per corner (top-left, top-right,
 * bottom-right, bottom-left). param = stroke width (M_STROKE) or softness (M_SHADOW). */
static void shape_box4(ui_ctx *U, float x, float y, float w, float h, float r, uint32_t c_tl, uint32_t c_tr,
                       uint32_t c_br, uint32_t c_bl, int mode, float param)
{
    if (!(w > 0.0f) || !(h > 0.0f)) return;
    if (((c_tl | c_tr | c_br | c_bl) >> 24) == 0) return;          /* fully transparent */
    float hw = w * 0.5f, hh = h * 0.5f;
    r = clampf(r, 0.0f, minf(hw, hh));
    float m = mode == M_SHADOW ? param + 1.0f : 1.0f;                /* room for the anti-aliased edge */
    float x0 = x - m, y0 = y - m, x1 = x + w + m, y1 = y + h + m;
    if (culled(U, x0, y0, x1, y1)) return;
    ui_vtx *v = quad_alloc(U);
    if (!v) return;
    float md = (float)mode;
    vset(&v[0], x0, y0, -hw - m, -hh - m, c_tl, hw, hh, r, param, md);
    vset(&v[1], x1, y0,  hw + m, -hh - m, c_tr, hw, hh, r, param, md);
    vset(&v[2], x1, y1,  hw + m,  hh + m, c_br, hw, hh, r, param, md);
    vset(&v[3], x0, y1, -hw - m,  hh + m, c_bl, hw, hh, r, param, md);
}

/* vertical gradient c_top -> c_bot */
static inline void shape_box(ui_ctx *U, float x, float y, float w, float h, float r, uint32_t c_top, uint32_t c_bot,
                             int mode, float param)
{
    shape_box4(U, x, y, w, h, r, c_top, c_top, c_bot, c_bot, mode, param);
}

static inline void fill_rect(ui_ctx *U, rectf r, uint32_t c) { shape_box(U, r.x, r.y, r.w, r.h, 0, c, c, M_FILL, 0); }
static inline void fill_round(ui_ctx *U, rectf r, float rad, uint32_t c) { shape_box(U, r.x, r.y, r.w, r.h, rad, c, c, M_FILL, 0); }
static inline void stroke_round(ui_ctx *U, rectf r, float rad, float t, uint32_t c) { shape_box(U, r.x, r.y, r.w, r.h, rad, c, c, M_STROKE, t); }

/* Anti-aliased line with round caps (a capsule); thinner than 1 px fades instead of shrinking. */
static void shape_line(ui_ctx *U, float x0, float y0, float x1, float y1, float t, uint32_t col)
{
    float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
    if (!(t > 0.0f)) return;
    if (t < 1.0f) { col = col_scale_alpha(col, t); t = 1.0f; }
    float hw = t * 0.5f;
    if (len < 1e-4f) { shape_box(U, x0 - hw, y0 - hw, t, t, hw, col, col, M_FILL, 0); return; }
    float ux = dx / len, uy = dy / len, nx = -uy, ny = ux;
    float hl = len * 0.5f + hw, m = 1.0f;
    float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    float ex = hl + m, ey = hw + m;
    float px[4], py[4];
    const float su[4] = { -1, 1, 1, -1 }, sv[4] = { -1, -1, 1, 1 };
    float bx0 = 1e30f, by0 = 1e30f, bx1 = -1e30f, by1 = -1e30f;
    for (int i = 0; i < 4; i++) {
        px[i] = cx + ux * ex * su[i] + nx * ey * sv[i];
        py[i] = cy + uy * ex * su[i] + ny * ey * sv[i];
        bx0 = minf(bx0, px[i]); by0 = minf(by0, py[i]); bx1 = maxf(bx1, px[i]); by1 = maxf(by1, py[i]);
    }
    if (culled(U, bx0, by0, bx1, by1)) return;
    ui_vtx *v = quad_alloc(U);
    if (!v) return;
    for (int i = 0; i < 4; i++) vset(&v[i], px[i], py[i], ex * su[i], ey * sv[i], col, hl, hw, hw, 0, M_FILL);
}

/* ---- text ---- */
static inline const ui_font *font_of(const ui_ctx *U, int font)
{
    if (font < 0 || font >= UI_FONT_TOTAL) font = UI_FONT_UI;
    return &U->fs.f[font];
}

/* '\t' = four spaces; other control characters ('\r' from CRLF text, ...) are invisible and take no room */
static inline float glyph_adv(const ui_font *f, uint32_t cp)
{
    if (cp < 0x20u || cp == 0x7Fu) return cp == '\t' ? ui_font_glyph(f, ' ')->adv * 4.0f : 0.0f;
    return ui_font_glyph(f, cp)->adv;
}

/* width of [s, e) up to the first newline */
static float line_width(const ui_font *f, const char *s, const char *e)
{
    float w = 0.0f;
    bool any = false;
    while (s < e && *s != '\n') {
        uint32_t cp;
        s = utf8_decode(s, e, &cp);
        w += glyph_adv(f, cp);
        any = true;
    }
    return any ? w - f->tracking : 0.0f;
}

/* Draw one line [s, e) (stops at '\n') with the line box top at y. Returns the advance width. */
static float draw_line(ui_ctx *U, const ui_font *f, float x, float y, uint32_t col, const char *s, const char *e)
{
    float x0 = roundf(x), pen = x0;
    float base = roundf(y) + f->ascent;
    bool visible = (col >> 24) != 0 && !culled(U, x0 - f->em, base - f->ascent - f->em, 1e30f, base + f->descent + f->em);
    bool any = false;
    while (s < e && *s != '\n') {
        uint32_t cp;
        s = utf8_decode(s, e, &cp);
        if (cp < 0x20u || cp == 0x7Fu) {                              /* tab: 4 spaces; other controls: nothing */
            pen += glyph_adv(f, cp);
            if (cp == '\t') any = true;
            continue;
        }
        const ui_glyph *g = ui_font_glyph(f, cp);
        if (visible && g->w) {
            float gx0 = pen + g->ox, gy0 = base + g->oy, gx1 = gx0 + g->w, gy1 = gy0 + g->h;
            if (gx0 >= (float)U->clip.x1) visible = false;               /* rest of the line is clipped */
            else if (!culled(U, gx0, gy0, gx1, gy1)) {
                ui_vtx *v = quad_alloc(U);
                if (v) {
                    float u0 = g->ax * U->inv_aw, v0 = g->ay * U->inv_ah;
                    float u1 = (g->ax + g->w) * U->inv_aw, v1 = (g->ay + g->h) * U->inv_ah;
                    vset(&v[0], gx0, gy0, u0, v0, col, 0, 0, 0, 0, M_TEXT);
                    vset(&v[1], gx1, gy0, u1, v0, col, 0, 0, 0, 0, M_TEXT);
                    vset(&v[2], gx1, gy1, u1, v1, col, 0, 0, 0, 0, M_TEXT);
                    vset(&v[3], gx0, gy1, u0, v1, col, 0, 0, 0, 0, M_TEXT);
                }
            }
        }
        pen += g->adv;
        any = true;
    }
    return any ? pen - x0 - f->tracking : 0.0f;
}

/* Byte position in [s, e) where the text plus an ellipsis fits into max_w; e when everything fits. */
static const char *fit_end(const ui_font *f, const char *s, const char *e, float max_w, bool *cut)
{
    *cut = false;
    if (line_width(f, s, e) <= max_w) return e;
    *cut = true;
    float ell = glyph_adv(f, 0x2026), w = 0.0f;
    const char *p = s;
    while (p < e) {
        uint32_t cp;
        const char *n = utf8_decode(p, e, &cp);
        float a = glyph_adv(f, cp);
        if (w + a + ell > max_w) break;
        w += a;
        p = n;
    }
    return p;
}

static const char ELLIPSIS[] = "\xE2\x80\xA6";     /* U+2026 */

/* One line, truncated with an ellipsis to max_w. align: 0 left, 1 centre, 2 right. */
static void draw_text_fit(ui_ctx *U, const ui_font *f, float x, float y, float max_w, int align, uint32_t col,
                          const char *s, const char *e)
{
    bool cut;
    const char *end = fit_end(f, s, e, max_w, &cut);
    float w = line_width(f, s, end) + (cut ? glyph_adv(f, 0x2026) : 0.0f);
    if (align == 1) x += (max_w - w) * 0.5f;
    else if (align == 2) x += max_w - w;
    float adv = draw_line(U, f, x, y, col, s, end);
    if (cut) draw_line(U, f, roundf(x) + adv + (adv > 0 ? f->tracking : 0), y, col, ELLIPSIS, ELLIPSIS + 3);
}

/* Word wrap [s, e) into lines of at most max_w px (breaks at spaces, long words are split). Calls
 * emit(line, start, end) per line (NULL: only count). Returns the number of lines; *max_line = widest line. */
typedef void (*line_fn)(ui_ctx *U, void *ctx, int line, const char *s, const char *e);
static int wrap_text(ui_ctx *U, const ui_font *f, const char *s, const char *e, float max_w, line_fn emit,
                     void *ctx, float *max_line)
{
    int lines = 0;
    float widest = 0.0f;
    if (max_w < f->em) max_w = f->em;
    const char *ls = s;
    for (;;) {
        const char *p = ls, *brk = NULL, *le = e, *next = NULL;    /* next == NULL: this is the last line */
        float w = 0.0f;
        while (p < e) {
            if (*p == '\n') { le = p; next = p + 1; break; }
            uint32_t cp;
            const char *n = utf8_decode(p, e, &cp);
            float a = glyph_adv(f, cp);
            if (cp == ' ') brk = p;
            if (w + a - f->tracking > max_w && p > ls) {
                if (brk && brk > ls) { le = brk; next = brk + 1; }
                else { le = p; next = p; }
                break;
            }
            w += a;
            p = n;
        }
        float lw = line_width(f, ls, le);
        if (lw > widest) widest = lw;
        if (emit) emit(U, ctx, lines, ls, le);
        lines++;
        if (!next) break;
        ls = next;
    }
    if (max_line) *max_line = widest;
    return lines;
}

typedef struct { const ui_font *f; float x, y; uint32_t col; } text_ctx;
static void emit_line(ui_ctx *U, void *ctx, int line, const char *s, const char *e)
{
    text_ctx *t = (text_ctx *)ctx;
    draw_line(U, t->f, t->x, t->y + (float)line * t->f->line_h, t->col, s, e);
}

/* ---- clipping ---- */
static void clip_set_current(ui_ctx *U)
{
    U->clip = U->nclip ? U->clip_stack[U->nclip - 1] : U->screen;
}

static void clip_push(ui_ctx *U, rectf r, bool intersect)
{
    irect c;
    c.x0 = (int)floorf(r.x); c.y0 = (int)floorf(r.y);
    c.x1 = (int)ceilf(r.x + r.w); c.y1 = (int)ceilf(r.y + r.h);
    irect p = intersect ? U->clip : U->screen;
    c.x0 = maxi(c.x0, p.x0); c.y0 = maxi(c.y0, p.y0);
    c.x1 = mini(c.x1, p.x1); c.y1 = mini(c.y1, p.y1);
    if (c.x1 < c.x0) c.x1 = c.x0;
    if (c.y1 < c.y0) c.y1 = c.y0;
    if (U->nclip < UI_MAX_CLIP) U->clip_stack[U->nclip++] = c;
    clip_set_current(U);
}

static void clip_pop_to(ui_ctx *U, int depth)
{
    if (depth < 0) depth = 0;
    if (U->nclip > depth) U->nclip = depth;
    clip_set_current(U);
}

static inline bool clip_contains(const ui_ctx *U, float x, float y)
{
    return x >= (float)U->clip.x0 && y >= (float)U->clip.y0 && x < (float)U->clip.x1 && y < (float)U->clip.y1;
}

/* ============================================================================================ interaction === */
/* The pointer is over r, inside the current clip, and the current region is the topmost one under it. */
static bool mouse_over(const ui_ctx *U, rectf r)
{
    if (U->owner == OWNER_APP) return false;
    if (U->hover_region != U->cur_region) return false;
    if (!pt_in(U->mx, U->my, r)) return false;
    return clip_contains(U, U->mx, U->my);
}

static void set_last(ui_ctx *U, uint32_t id, rectf r, bool hovered, bool clicked)
{
    U->last_id = id;
    U->last_r = r;
    U->last_hovered = hovered;
    U->last_clicked = clicked;
    if (hovered) U->tip_cur = id;
}

/* Standard press/release behaviour of an interactive rectangle (left button). */
static int behavior(ui_ctx *U, uint32_t id, rectf r, bool enabled)
{
    const plat_input *in = U->in;
    int res = 0;
    bool over = enabled && mouse_over(U, r);
    if (over && (U->active == 0 || U->active == id)) res |= B_HOVER;
    if (U->active == id) U->active_seen = true;
    if ((res & B_HOVER) && in->mpressed[0] && !U->press_used) {
        U->active = id;
        U->active_seen = true;
        U->press_used = true;
        res |= B_PRESS;
        if (in->mdouble[0]) res |= B_DOUBLE;
    }
    if (U->active == id) {
        res |= B_HELD;
        if (in->mreleased[0] || !in->mbtn[0]) {
            if (over) res |= B_CLICK;
            res |= B_RELEASE;
            U->active = 0;
        }
    }
    set_last(U, id, r, (res & B_HOVER) != 0, (res & B_CLICK) != 0);
    return res;
}

/* Vertical scrollbar in `track`; *scroll in [0, total - view]. Returns true while it is dragged. */
static bool scrollbar(ui_ctx *U, uint32_t id, rectf track, double *scroll, double view, double total)
{
    double max_scroll = total - view;
    if (max_scroll <= 0.0 || track.h <= 4.0f) return false;
    float th = maxf(U->m.thumb_min, (float)((double)track.h * view / total));
    if (th > track.h) th = track.h;
    float range = track.h - th;
    float ty = track.y + (float)(*scroll / max_scroll) * range;
    float grab = roundf(4.0f * U->dpi);
    int b = behavior(U, id, rect(track.x - grab, track.y, track.w + 2.0f * grab, track.h), true);
    if (b & B_PRESS) U->drag_y = (U->my >= ty && U->my < ty + th) ? U->my - ty : th * 0.5f;
    if ((b & B_HELD) && range > 0.0f) {
        double t = ((double)U->my - U->drag_y - track.y) / range;
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
        *scroll = t * max_scroll;
        ty = track.y + (float)t * range;
    }
    bool hot = (b & (B_HOVER | B_HELD)) != 0;
    fill_rect(U, rect(track.x, ty, track.w, th), hot ? C_SCROLL_HOT : C_SCROLL);   /* square thumb, no track fill */
    return (b & B_HELD) != 0;
}

/* ================================================================================================ regions === */
static void region_add(ui_ctx *U, uint32_t id, rectf r, int layer)
{
    if (U->nreg_cur < UI_MAX_REGIONS) {
        ui_region *g = &U->reg_cur[U->nreg_cur++];
        g->id = id;
        g->r = r;
        g->layer = layer;
    }
    if (pt_in(U->mx, U->my, r)) U->over_ui = true;
}

/* Topmost region under the pointer: popups, then modals (which block everything below), then panels. */
static uint32_t region_pick(const ui_ctx *U, const ui_region *regs, int n, bool modal)
{
    for (int layer = L_POPUP; layer >= L_BASE; layer--) {
        if (modal && layer < L_MODAL) return ID_BLOCKED;
        for (int i = n - 1; i >= 0; i--)
            if (regs[i].layer == layer && pt_in(U->mx, U->my, regs[i].r)) return regs[i].id;
    }
    return ID_ROOT;
}

/* ================================================================================================ layout === */
static void layout_init(ui_layout *L, float x0, float x1, float y)
{
    memset(L, 0, sizeof *L);
    L->x0 = x0;
    L->x1 = x1 > x0 ? x1 : x0;
    L->y = L->y_start = L->bottom = y;
    L->cols = 1;
    L->spec_null = true;
}

static void layout_start_row(ui_ctx *U, ui_layout *L)
{
    int n = L->cols;
    float sx = U->m.sx;
    float avail = maxf(0.0f, L->x1 - L->x0 - (float)(n - 1) * sx);
    float fixed = 0.0f, frac = 0.0f;
    int nzero = 0;
    if (!L->spec_null)
        for (int i = 0; i < n; i++) {
            float v = L->spec[i];
            if (v > 0.0f) fixed += v; else if (v < 0.0f) frac += -v; else nzero++;
        }
    float rest = maxf(0.0f, avail - fixed);
    float x = L->x0;
    for (int i = 0; i < n; i++) {
        float w;
        if (L->spec_null) w = avail / (float)n;
        else {
            float v = L->spec[i];
            if (v > 0.0f) w = v;
            else if (v < 0.0f) w = rest * (-v) / maxf(frac, 1.0f);                  /* fraction of the rest */
            else w = frac >= 1.0f ? 0.0f : rest * (1.0f - frac) / (float)nzero;     /* 0: equal share of the remainder */
        }
        float a = roundf(x), b = roundf(x + w);
        L->cx[i] = a;
        L->cw[i] = maxf(0.0f, b - a);
        x += w + sx;
    }
    L->row_y = L->y;
    L->row_h = 0.0f;
    L->col = 0;
    L->in_row = true;
}

static void layout_finish_row(ui_ctx *U, ui_layout *L)
{
    if (!L->in_row) return;
    L->bottom = maxf(L->bottom, L->row_y + L->row_h);
    L->y = L->row_y + L->row_h + U->m.sy;
    L->in_row = false;
}

static float layout_next_w(ui_ctx *U)
{
    ui_layout *L = &cur_panel(U)->lay;
    if (!L->in_row) layout_start_row(U, L);
    return L->cw[L->col];
}

/* Next cell of the current row (a new row starts automatically). Height = the row's fixed height or `natural`. */
static rectf layout_cell(ui_ctx *U, float natural)
{
    ui_layout *L = &cur_panel(U)->lay;
    if (!L->in_row) layout_start_row(U, L);
    int c = L->col;
    float h = L->spec_h > 0.0f ? L->spec_h : natural;
    rectf r = rect(L->cx[c], L->row_y, L->cw[c], h);
    if (h > L->row_h) L->row_h = h;
    L->col++;
    if (L->col >= L->cols) layout_finish_row(U, L);
    return r;
}

void ui_layout_row(ui_ctx *U, int columns, const float *widths, float height)
{
    if (!U || !U->in_frame) return;
    ui_layout *L = &cur_panel(U)->lay;
    layout_finish_row(U, L);
    if (columns < 1) columns = 1;
    if (columns > UI_MAX_COLS) columns = UI_MAX_COLS;
    L->cols = columns;
    L->spec_null = widths == NULL;
    if (widths) memcpy(L->spec, widths, sizeof(float) * (size_t)columns);
    L->spec_h = height > 0.0f ? roundf(height) : 0.0f;
}

void ui_spacing(ui_ctx *U, float px)
{
    if (!U || !U->in_frame) return;
    ui_layout *L = &cur_panel(U)->lay;
    layout_finish_row(U, L);
    L->y += roundf(px);
    L->bottom = maxf(L->bottom, L->y - U->m.sy);
}

void ui_separator(ui_ctx *U)
{
    if (!U || !U->in_frame) return;
    ui_layout *L = &cur_panel(U)->lay;
    layout_finish_row(U, L);
    float t = U->m.border;
    fill_rect(U, rect(L->x0, L->y, L->x1 - L->x0, t), C_RULE);
    L->bottom = maxf(L->bottom, L->y + t);
    L->y += t + U->m.sy;
}

void ui_reserve(ui_ctx *U, float height, float *x, float *y, float *w)
{
    if (!U || !U->in_frame) { if (x) *x = 0; if (y) *y = 0; if (w) *w = 0; return; }
    rectf r = layout_cell(U, maxf(0.0f, roundf(height)));
    uint32_t id = make_id(U, "##reserve");
    behavior(U, id, r, true);                       /* ui_last_hovered / ui_last_clicked work on the area */
    if (x) *x = r.x;
    if (y) *y = r.y;
    if (w) *w = r.w;
}

/* ============================================================================================ frame === */
void ui_begin_frame(ui_ctx *U, int width, int height, const plat_input *in, double dt)
{
    if (!U) return;
    U->in_frame = true;
    U->frame++;
    U->W = width > 0 ? width : 1;
    U->H = height > 0 ? height : 1;
    U->in = in ? in : &U->in_none;
    if (!(dt >= 0.0)) dt = 0.0;
    if (dt > 0.25) dt = 0.25;
    U->dt = dt;
    U->time += dt;
    U->mx = (float)U->in->mx;
    U->my = (float)U->in->my;
    U->screen.x0 = 0; U->screen.y0 = 0; U->screen.x1 = U->W; U->screen.y1 = U->H;

    store_maintain(U);
    for (int i = 0; i <= L_COUNT; i++) { U->layer[i].nq = 0; U->layer[i].ncmd = 0; }
    U->cur_layer = L_BASE;
    U->nclip = 0;
    clip_set_current(U);

    /* regions of the last frame decide what is under the pointer */
    memcpy(U->reg_prev, U->reg_cur, sizeof(ui_region) * (size_t)U->nreg_cur);
    U->nreg_prev = U->nreg_cur;
    U->nreg_cur = 0;
    U->modal_prev = U->modal_cur;
    U->modal_id_prev = U->modal_id_cur;
    U->modal_cur = false;
    U->modal_id_cur = 0;
    U->hover_region = region_pick(U, U->reg_prev, U->nreg_prev, U->modal_prev);
    U->over_ui = U->hover_region != ID_ROOT;
    U->cur_region = ID_ROOT;

    /* who owns a button press: the UI if it started over the UI, else the app until all buttons are up */
    const plat_input *I = U->in;
    bool any_press = I->mpressed[0] || I->mpressed[1] || I->mpressed[2];
    if (any_press && U->owner == OWNER_NONE)
        U->owner = (U->over_ui || U->popup_id || U->modal_prev) ? OWNER_UI : OWNER_APP;
    U->press_used = false;
    U->active_seen = false;

    /* an open combo popup closes on a click outside it; that click is swallowed */
    U->popup_seen = false;
    if (U->popup_id && (I->mpressed[0] || I->mpressed[1]) && !pt_in(U->mx, U->my, U->popup_r_prev) &&
        !pt_in(U->mx, U->my, U->popup_anchor_prev)) {
        U->popup_id = 0;
        U->press_used = true;
    }
    U->popup_r_cur = rect(0, 0, 0, 0);
    U->popup_anchor_cur = rect(0, 0, 0, 0);

    /* Escape goes to the innermost owner: focused text field, open popup, then the modal */
    U->esc_target = ESC_NONE;
    U->esc_used = false;
    if (I->pressed[PK_ESCAPE])
        U->esc_target = U->focus ? ESC_FIELD : U->popup_id ? ESC_POPUP : U->modal_prev ? ESC_MODAL : ESC_NONE;
    if (U->esc_target == ESC_POPUP) { U->popup_id = 0; U->esc_used = true; }

    memcpy(U->focus_prev, U->focus_order, sizeof(uint32_t) * (size_t)U->nfocus);
    U->nfocus_prev = U->nfocus;
    U->nfocus = 0;
    U->focus_seen = false;
    U->focus_claimed = false;
    U->tab_req = 0;
    /* ui_focus_request: honoured by the matching field drawn in one of the next frames, then dropped */
    if (U->focus_req_frames > 0 && --U->focus_req_frames == 0) U->focus_req[0] = '\0';

    U->wheel_used = false;
    U->wheel_owner_cur = 0;
    U->tip_cur = 0;
    U->tip_have = false;
    U->toast_area = rect(0, 0, 0, 0);
    U->toast_style = UI_TOAST_CARDS;
    U->overlay_depth = 0;
    U->cursor_want = 0;
    U->last_id = 0;
    U->last_r = rect(0, 0, 0, 0);
    U->last_hovered = U->last_clicked = false;
    U->idset_n = 0;

    /* implicit root "panel": widgets and free drawing outside any panel */
    U->np = 1;
    ui_panel *R = &U->pstack[0];
    memset(R, 0, sizeof *R);
    R->id = ID_ROOT;
    R->seed = ID_ROOT;
    R->layer = L_BASE;
    R->r = rect(0, 0, (float)U->W, (float)U->H);
    R->view = R->r;
    layout_init(&R->lay, 0.0f, (float)U->W, 0.0f);
}

bool ui_wants_mouse(const ui_ctx *U)
{
    if (!U) return false;
    if (U->owner == OWNER_APP) return false;
    if (U->owner == OWNER_UI) return true;
    return U->over_ui || U->modal_prev || U->modal_cur || U->popup_id != 0;
}

/* Also true for the rest of a frame in which the UI consumed keys: a field that just lost its focus to Esc, a
 * popup or modal just closed with Esc - so the app does not act on the same key press (e.g. "up one level"). */
bool ui_wants_keyboard(const ui_ctx *U)
{
    return U && (U->focus != 0 || U->popup_id != 0 || U->modal_prev || U->modal_cur || U->focus_seen || U->esc_used ||
                 U->focus_req[0] != '\0');
}

void ui_focus_request(ui_ctx *U, const char *suffix)
{
    if (!U || !suffix || !suffix[0]) return;
    snprintf(U->focus_req, sizeof U->focus_req, "%s", suffix);
    U->focus_req_frames = 3;                  /* the next two frames (counted down at ui_begin_frame) */
}

void ui_focus_clear(ui_ctx *U)
{
    if (!U) return;
    U->focus = 0;
    U->ed.id = 0;
    U->focus_req[0] = '\0';
    U->focus_req_frames = 0;
}

bool ui_text_focused(const ui_ctx *U)
{
    return U && (U->focus != 0 || U->focus_seen);
}

int ui_covered_rects(const ui_ctx *U, float (*out)[4], int max)
{
    if (!U || !out || max <= 0) return 0;
    const ui_region *src = U->in_frame ? U->reg_prev : U->reg_cur;
    int n = U->in_frame ? U->nreg_prev : U->nreg_cur, k = 0;
    for (int i = 0; i < n && k < max; i++) {
        if (src[i].id == ID_ROOT || !(src[i].r.w > 0.0f) || !(src[i].r.h > 0.0f)) continue;
        out[k][0] = src[i].r.x;
        out[k][1] = src[i].r.y;
        out[k][2] = src[i].r.w;
        out[k][3] = src[i].r.h;
        k++;
    }
    return k;
}

void ui_set_toast_area(ui_ctx *U, float x, float y, float w, float h)
{
    if (!U) return;
    U->toast_area = rect(roundf(x), roundf(y), roundf(w), roundf(h));
}

void ui_set_toast_style(ui_ctx *U, int style)
{
    if (U) U->toast_style = style == UI_TOAST_TICKER ? UI_TOAST_TICKER : UI_TOAST_CARDS;
}

int ui_toast_rects(const ui_ctx *U, float (*out)[4], int max)
{
    int k = 0;
    if (!U || !out) return 0;
    for (int i = 0; i < U->ntoast_rects && k < max; i++, k++) memcpy(out[k], U->toast_rects[i], sizeof out[k]);
    return k;
}

void ui_toast_expire(ui_ctx *U, uint32_t keep_tag, bool untagged_too)
{
    if (!U) return;
    for (int i = 0; i < U->ntoasts; i++) {
        ui_toast_item *t = &U->toasts[i];
        const bool drop = t->tag ? t->tag != keep_tag || keep_tag == 0 : untagged_too;
        if (!drop) continue;
        /* fade out quickly from now on (the regular 0.6 s fade), never longer than it would have lived */
        {
            const double left = (double)t->dur - (U->time - t->t0);
            if (left > 0.35) t->dur = (float)(U->time - t->t0 + 0.35);
        }
    }
}

void ui_toast_expire_tag(ui_ctx *U, uint32_t tag)
{
    if (!U || !tag) return;
    for (int i = 0; i < U->ntoasts; i++) {
        ui_toast_item *t = &U->toasts[i];
        if (t->tag != tag) continue;
        {
            const double left = (double)t->dur - (U->time - t->t0);
            if (left > 0.35) t->dur = (float)(U->time - t->t0 + 0.35);
        }
    }
}

void ui_overlay_begin(ui_ctx *U)
{
    if (!U || !U->in_frame || U->overlay_depth) return;
    U->overlay_layer = U->cur_layer;
    U->overlay_clip = U->nclip;
    U->overlay_depth = 1;
    U->cur_layer = L_TOOLTIP;
    clip_push(U, rect(0, 0, (float)U->W, (float)U->H), false);
}

void ui_overlay_end(ui_ctx *U)
{
    if (!U || !U->overlay_depth) return;
    clip_pop_to(U, U->overlay_clip);
    U->cur_layer = U->overlay_layer;
    U->overlay_depth = 0;
}

/* ================================================================================================ panels === */
/* Console background: an opaque black rectangle, a 1 px white frame and a 1 px rule under the title
 * (<= UI_BG_QUADS quads). Dialogs (modal) get an inverse title bar: white, drawn by panel_begin_ex with the title. */
static void panel_background(ui_ctx *U, rectf r, bool has_title, float th, bool popup)
{
    fill_rect(U, r, popup ? C_POPUP_TOP : C_PANEL_TOP);
    stroke_round(U, r, 0.0f, U->m.border, C_BORDER);
    if (has_title && !popup && r.h > th + 1.0f)
        fill_rect(U, rect(r.x + 1.0f, r.y + th - U->m.border, r.w - 2.0f, U->m.border), C_RULE);
}

/* Small square title-bar button: kind 0 close (x), 1 collapse (chevron up / down); inverse on a white title bar. */
static void title_button_draw(ui_ctx *U, rectf r, int b, int kind, bool collapsed, bool inverse)
{
    bool hot = (b & (B_HOVER | B_HELD)) != 0;
    if (hot) fill_rect(U, r, inverse ? UI_RGBA(200, 200, 200, 255) : ((b & B_HELD) ? C_SEL : C_HOVER));
    uint32_t c = inverse ? C_INK : hot ? C_TEXT : C_DIM;
    float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f, k = roundf(4.0f * U->dpi), t = maxf(1.0f, 1.3f * U->dpi);
    if (kind == 0) {
        shape_line(U, cx - k, cy - k, cx + k, cy + k, t, c);
        shape_line(U, cx - k, cy + k, cx + k, cy - k, t, c);
    } else {
        float d = collapsed ? 1.0f : -1.0f, h = k * 0.55f;
        shape_line(U, cx - k, cy - d * h, cx, cy + d * h, t, c);
        shape_line(U, cx, cy + d * h, cx + k, cy - d * h, t, c);
    }
}

static void panel_pop(ui_ctx *U, ui_panel *P)
{
    clip_pop_to(U, P->clip_base);
    U->cur_layer = P->prev_layer;
    U->cur_region = P->prev_region;
    U->np--;
}

static bool panel_begin_ex(ui_ctx *U, uint32_t pid, float *px, float *py, float w, float h, const char *title,
                           uint32_t flags, bool *open, int layer, bool modal)
{
    if (U->np >= UI_MAX_PANELS) return false;
    const float s = U->dpi, pad = U->m.pad;
    ui_store *st = store_get(U, pid ^ 0x50414E4Cu, NULL);
    bool has_title = !(flags & UI_PANEL_NO_TITLE) && title != NULL;
    float th = has_title ? U->m.title_h : 0.0f;
    bool collapsed = has_title && !modal && st->i[0] != 0;
    float x = roundf(px ? *px : 0.0f), y = roundf(py ? *py : 0.0f);
    w = roundf(maxf(w, 2.0f * pad + 24.0f * s));
    bool auto_h = !(h > 0.0f);
    float max_h = maxf(th + 2.0f * pad, (float)U->H - y - pad);
    float content_prev = st->f[0];
    if (auto_h) h = clampf(th + content_prev + 2.0f * pad, th + 2.0f * pad, max_h);
    h = roundf(h);

    ui_panel *P = &U->pstack[U->np++];
    memset(P, 0, sizeof *P);
    P->id = pid;
    P->seed = pid;
    P->st = st;
    P->flags = flags;
    P->layer = layer;
    P->modal = modal;
    P->prev_layer = U->cur_layer;
    P->prev_region = U->cur_region;
    P->clip_base = U->nclip;
    P->has_title = has_title;
    P->title_h = th;
    P->auto_h = auto_h;
    P->content_prev = content_prev;
    U->cur_layer = layer;
    U->cur_region = pid;
    clip_push(U, rect(0, 0, (float)U->W, (float)U->H), false);

    /* ---- title bar input first: buttons, then the drag area ---- */
    int b_close = 0, b_coll = 0;
    rectf r_close = rect(0, 0, 0, 0), r_coll = rect(0, 0, 0, 0);
    if (has_title) {
        float bs = roundf(22.0f * s), by = y + roundf((th - bs) * 0.5f), bx = x + w - roundf(6.0f * s) - bs;
        if (flags & UI_PANEL_CLOSABLE) {
            r_close = rect(bx, by, bs, bs);
            b_close = behavior(U, hash_u32(pid, 0x434C4F53u), r_close, true);
            bx -= bs + roundf(2.0f * s);
            if (b_close & B_CLICK) {
                if (open) *open = false;
                panel_pop(U, P);
                return false;
            }
        }
        if (!modal) {
            r_coll = rect(bx, by, bs, bs);
            b_coll = behavior(U, hash_u32(pid, 0x434F4C4Cu), r_coll, true);
            if (b_coll & B_CLICK) { collapsed = !collapsed; st->i[0] = collapsed; }
        }
        int bt = behavior(U, hash_u32(pid, 0x5449544Cu), rect(x, y, w, th), true);
        if ((bt & B_DOUBLE) && !modal) { collapsed = !collapsed; st->i[0] = collapsed; }
        if (flags & UI_PANEL_MOVABLE) {
            if (bt & B_PRESS) { U->drag_x = U->mx - x; U->drag_y = U->my - y; }
            if (bt & B_HELD) {
                float grip = roundf(48.0f * s);
                x = roundf(clampf(U->mx - U->drag_x, grip - w, (float)U->W - grip));
                y = roundf(clampf(U->my - U->drag_y, 0.0f, maxf(0.0f, (float)U->H - th)));
                if (px) *px = x;
                if (py) *py = y;
                U->cursor_want = 3;
                if (auto_h) max_h = maxf(th + 2.0f * pad, (float)U->H - y - pad);
            }
        }
        r_close.x = x + w - roundf(6.0f * s) - bs;                    /* follow a move this frame */
        r_close.y = r_coll.y = y + roundf((th - bs) * 0.5f);
        r_coll.x = (flags & UI_PANEL_CLOSABLE) ? r_close.x - bs - roundf(2.0f * s) : r_close.x;
    }
    if (collapsed) h = th;
    rectf r = rect(x, y, w, h);
    P->r = r;

    /* ---- background (deferred to ui_panel_end when the height follows the content) ---- */
    if (!(flags & UI_PANEL_NO_BG)) {
        if (auto_h && !collapsed) {
            ui_layer *L = &U->layer[U->cur_layer];
            P->bg_first = L->nq;
            for (int i = 0; i < UI_BG_QUADS; i++) {
                ui_vtx *v = quad_alloc(U);
                if (v) memset(v, 0, 4 * sizeof(ui_vtx));
            }
        } else {
            panel_background(U, r, has_title, th, modal);          /* dialogs are opaque */
        }
    }
    if (has_title) {
        const ui_font *f = font_of(U, UI_FONT_LABEL);
        float tx = x + pad, ty = y + roundf((th - f->line_h) * 0.5f);
        /* the title ends before the leftmost title-bar button (collapse; close on closable modals) */
        float right = !modal ? r_coll.x - roundf(4.0f * s)
                    : (flags & UI_PANEL_CLOSABLE) ? r_close.x - roundf(4.0f * s) : x + w - pad;
        const char *te = label_end(title);
        /* a dialog's title bar is inverse video (console cue): a white bar with black text */
        if (modal) fill_rect(U, rect(x, y, w, th), C_TEXT);
        draw_text_fit(U, f, tx, ty, maxf(0.0f, right - tx), 0, modal ? C_INK : C_TEXT, title, te);
        if (flags & UI_PANEL_CLOSABLE) title_button_draw(U, r_close, b_close, 0, false, modal);
        if (!modal) title_button_draw(U, r_coll, b_coll, 1, collapsed, false);
    }
    if (collapsed) {
        region_add(U, pid, r, layer);
        panel_pop(U, P);
        return false;
    }

    /* ---- content area, scrolling (above a pinned footer band, ui_modal_begin_footer) ---- */
    float view_y = y + th, view_h = (auto_h ? max_h : h) - th;
    {
        const float foot = U->pending_footer;
        U->pending_footer = 0.0f;
        if (foot > 0.0f && !auto_h && view_h - foot > 3.0f * U->m.row_h) {
            P->footer_h = roundf(foot);
            view_h -= P->footer_h;
        }
    }
    P->view = rect(x, view_y, w, view_h);
    bool can_scroll = (flags & UI_PANEL_SCROLL) != 0;
    float total_prev = content_prev + 2.0f * pad;
    P->scrollbar = can_scroll && total_prev > view_h + 0.5f;
    double scroll = st->d;
    double max_scroll = P->scrollbar ? (double)(total_prev - view_h) : 0.0;
    if (can_scroll) {
        bool hov = U->hover_region == pid && pt_in(U->mx, U->my, P->view) && U->owner != OWNER_APP;
        if (hov) U->wheel_owner_cur = pid;
        if (hov && U->wheel_owner_prev == pid && !U->wheel_used && U->in->wheel != 0.0f) {
            scroll -= (double)U->in->wheel * U->m.wheel;
            U->wheel_used = true;
        }
    }
    if (scroll > max_scroll) scroll = max_scroll;
    if (scroll < 0.0) scroll = 0.0;
    scroll = floor(scroll + 0.5);
    st->d = scroll;
    P->scroll = (float)scroll;
    clip_push(U, rect(x + 1.0f, view_y, w - 2.0f, view_h - 1.0f), true);
    float x1 = x + w - pad - (P->scrollbar ? U->m.sb_w + roundf(4.0f * s) : 0.0f);
    layout_init(&P->lay, x + pad, x1, view_y + pad - P->scroll);
    return true;
}

bool ui_panel_begin(ui_ctx *U, const char *id, float *x, float *y, float w, float h, const char *title,
                    uint32_t flags, bool *open)
{
    if (!U || !U->in_frame) return false;
    if (open && !*open) return false;
    int layer = cur_panel(U)->layer > L_PANEL ? cur_panel(U)->layer : L_PANEL;   /* a panel inside a modal stays above it */
    return panel_begin_ex(U, hash_str(0x9A3E1D27u, id ? id : ""), x, y, w, h, title, flags, open, layer, false);
}

void ui_panel_end(ui_ctx *U)
{
    if (!U || !U->in_frame || U->np <= 1) return;
    ui_panel *P = cur_panel(U);
    ui_layout *L = &P->lay;
    const float s = U->dpi, pad = U->m.pad;
    layout_finish_row(U, L);
    float content = P->in_footer ? P->content_final : maxf(0.0f, roundf(L->bottom - L->y_start));
    P->st->f[0] = content;
    rectf r = P->r;
    if (P->auto_h) {
        float max_h = maxf(P->title_h + 2.0f * pad, (float)U->H - r.y - pad);
        r.h = roundf(clampf(P->title_h + content + 2.0f * pad, P->title_h + 2.0f * pad, max_h));
        P->r = r;
        if (!(P->flags & UI_PANEL_NO_BG)) {
            /* draw the background into the scratch layer, then copy it into the slots reserved at begin */
            ui_layer *S = &U->layer[L_SCRATCH], *D = &U->layer[U->cur_layer];
            int saved_layer = U->cur_layer;
            irect saved_clip = U->clip;
            S->nq = 0;
            S->ncmd = 0;
            U->cur_layer = L_SCRATCH;
            U->clip = U->screen;
            panel_background(U, r, P->has_title, P->title_h, P->modal);
            U->cur_layer = saved_layer;
            U->clip = saved_clip;
            uint32_t n = S->nq < UI_BG_QUADS ? S->nq : UI_BG_QUADS;
            if (P->bg_first + UI_BG_QUADS <= D->nq) {
                memcpy(&D->v[(size_t)P->bg_first * 4], S->v, (size_t)n * 4 * sizeof(ui_vtx));
                memset(&D->v[(size_t)(P->bg_first + n) * 4], 0, (size_t)(UI_BG_QUADS - n) * 4 * sizeof(ui_vtx));
            }
        }
    }
    clip_pop_to(U, P->clip_base + 1);                         /* the panel's full-screen clip */
    if (P->scrollbar) {
        float m3 = roundf(3.0f * s);
        rectf track = rect(r.x + r.w - U->m.sb_w - m3, P->view.y + m3, U->m.sb_w, minf(P->view.h, r.h - P->title_h) - 2.0f * m3);
        double sc = P->st->d;
        scrollbar(U, hash_u32(P->id, 0x5343524Cu), track, &sc, (double)minf(P->view.h, r.h - P->title_h),
                  (double)(content + 2.0f * pad));
        P->st->d = sc;
    }
    /* a press on the panel background belongs to the UI (no picking through panels); held until release */
    uint32_t bg = hash_u32(P->id, 0x42474E44u);
    if (U->active == bg) {
        U->active_seen = true;
        if (!U->in->mbtn[0]) U->active = 0;
    } else if (U->hover_region == P->id && pt_in(U->mx, U->my, r) && U->in->mpressed[0] && !U->press_used &&
               U->owner != OWNER_APP) {
        U->active = bg;
        U->active_seen = true;
        U->press_used = true;
    }
    region_add(U, P->id, r, P->layer);
    panel_pop(U, P);
}

/* =============================================================================================== widgets === */
static inline float text_y(const ui_font *f, rectf r) { return r.y + roundf((r.h - f->line_h) * 0.5f); }

/* non-interactive item: hover/click flags for ui_last_*, an id for the tooltip timer */
static void passive_item(ui_ctx *U, rectf r)
{
    uint32_t id = make_id(U, "##item");
    bool hov = mouse_over(U, r) && U->active == 0;
    set_last(U, id, r, hov, hov && U->in->mpressed[0] && !U->press_used);
}

static void text_block(ui_ctx *U, int font, uint32_t color, const char *txt)
{
    const ui_font *f = font_of(U, font);
    const char *e = txt + strlen(txt);
    ui_layout *L = &cur_panel(U)->lay;
    float w = layout_next_w(U);
    int lines = wrap_text(U, f, txt, e, w, NULL, NULL, NULL);
    float h = (float)lines * f->line_h, dy = 0.0f;
    if (lines == 1 && L->cols > 1) {
        /* a single line in a multi-column row shares the baseline of the widget labels (centred in the row
         * height), whatever its font: "Determinant | 0x5C" or "Format | [combo]" line up */
        const ui_font *fu = font_of(U, UI_FONT_UI);
        float rh = L->spec_h > 0.0f ? L->spec_h : U->m.row_h;
        float base = roundf((rh - fu->line_h) * 0.5f) + fu->ascent;
        dy = maxf(0.0f, base - f->ascent);
        h = maxf(rh, dy + f->line_h);
    }
    rectf r = layout_cell(U, h);
    if (!culled(U, r.x, r.y, r.x + r.w, r.y + r.h)) {
        text_ctx t = { f, r.x, r.y + dy, color };
        wrap_text(U, f, txt, e, r.w, emit_line, &t, NULL);
    }
    passive_item(U, r);
}

void ui_text(ui_ctx *U, const char *fmt, ...)
{
    if (!U || !U->in_frame) return;
    va_list ap;
    va_start(ap, fmt);
    const char *s = vfmt(U, fmt, ap);
    va_end(ap);
    text_block(U, UI_FONT_UI, C_TEXT, s);
}

void ui_text_ex(ui_ctx *U, int font, uint32_t color, const char *fmt, ...)
{
    if (!U || !U->in_frame) return;
    va_list ap;
    va_start(ap, fmt);
    const char *s = vfmt(U, fmt, ap);
    va_end(ap);
    text_block(U, font, color, s);
}

void ui_heading(ui_ctx *U, const char *fmt, ...)
{
    if (!U || !U->in_frame) return;
    va_list ap;
    va_start(ap, fmt);
    const char *s = vfmt(U, fmt, ap);
    va_end(ap);
    ui_layout *L = &cur_panel(U)->lay;
    if (!L->in_row && L->bottom > L->y_start + 0.5f) L->y += roundf(4.0f * U->dpi);   /* air above a section */
    const ui_font *f = font_of(U, UI_FONT_LABEL);
    rectf r = layout_cell(U, f->line_h + roundf(4.0f * U->dpi));
    const char *e = s + strlen(s);
    float tw = minf(line_width(f, s, e), r.w);
    draw_text_fit(U, f, r.x, r.y, r.w, 0, C_TEXT, s, e);
    /* a solid 1 px rule after the heading, to the right edge */
    float lx = r.x + tw + roundf(10.0f * U->dpi), ly = r.y + roundf(f->ascent * 0.62f);
    if (lx + 8.0f < r.x + r.w) fill_rect(U, rect(lx, ly, r.x + r.w - lx, U->m.border), C_RULE);
    passive_item(U, r);
}

/* ---- buttons ---- */
bool ui_button_ex(ui_ctx *U, const char *label, uint32_t color, bool enabled)
{
    if (!U || !U->in_frame) return false;
    if (!label) label = "";
    uint32_t id = make_id(U, label);
    rectf r = layout_cell(U, U->m.row_h);
    int b = behavior(U, id, r, enabled);
    bool hov = (b & B_HOVER) != 0, held = (b & B_HELD) && hov;
    uint32_t tc;
    /* console button: black with a grey frame; hovered: dark fill and a white frame; held: inverse video. The colour
       argument tints the label only (ACCENT white, DIM grey, WARN / GOOD / BAD their colour) */
    if (!enabled) {
        fill_rect(U, r, C_PANEL_TOP);
        stroke_round(U, r, 0.0f, U->m.border, C_DIS_FRAME);
        tc = C_DISABLED;
    } else if (held) {
        fill_rect(U, r, C_TEXT);
        tc = C_INK;
    } else {
        fill_rect(U, r, hov ? C_HOVER : C_PANEL_TOP);
        stroke_round(U, r, 0.0f, U->m.border, hov ? C_BORDER_HOT : C_BORDER_FIELD);
        tc = color | 0xFF000000u;
    }
    const ui_font *f = font_of(U, UI_FONT_UI);
    float px = roundf(8.0f * U->dpi);
    {
        /* a short label in a narrow button (a 26 px chevron) gives up side padding before it is cut to an ellipsis */
        const float lw = line_width(f, label, label_end(label));
        if (lw > r.w - 2.0f * px && lw <= r.w - 2.0f * roundf(2.0f * U->dpi)) px = floorf((r.w - lw) * 0.5f);
    }
    draw_text_fit(U, f, r.x + px, text_y(f, r), r.w - 2.0f * px, 1, tc, label, label_end(label));
    return enabled && (b & B_CLICK) != 0;
}

bool ui_button(ui_ctx *U, const char *label) { return ui_button_ex(U, label, C_ACCENT, true); }

/* ---- checkbox, radio ---- */
static void toggle_label(ui_ctx *U, rectf r, float box, const char *label)
{
    const ui_font *f = font_of(U, UI_FONT_UI);
    float lx = r.x + box + roundf(8.0f * U->dpi);
    draw_text_fit(U, f, lx, text_y(f, r), r.x + r.w - lx, 0, C_TEXT, label, label_end(label));
}

bool ui_checkbox(ui_ctx *U, const char *label, bool *v)
{
    if (!U || !U->in_frame) return false;
    if (!label) label = "";
    uint32_t id = make_id(U, label);
    rectf r = layout_cell(U, U->m.row_h);
    int b = behavior(U, id, r, true);
    bool changed = false;
    if ((b & B_CLICK) && v) { *v = !*v; changed = true; }
    bool on = v && *v, hov = (b & B_HOVER) != 0;
    float s = U->m.check;
    rectf box = rect(r.x, r.y + roundf((r.h - s) * 0.5f), s, s);
    /* a 1 px white square; checked: an 8 px white square inside; hovered: the label area darkens */
    if (hov) fill_rect(U, r, C_HOVER);
    fill_rect(U, box, C_FIELD_TOP);
    stroke_round(U, box, 0.0f, U->m.border, C_BORDER_HOT);
    if (on) {
        float d = roundf(8.0f * U->dpi);
        fill_rect(U, rect(box.x + roundf((s - d) * 0.5f), box.y + roundf((s - d) * 0.5f), d, d), C_TEXT);
    }
    toggle_label(U, r, s, label);
    return changed;
}

bool ui_radio(ui_ctx *U, const char *label, int *v, int value)
{
    if (!U || !U->in_frame) return false;
    if (!label) label = "";
    uint32_t id = make_id(U, label);
    rectf r = layout_cell(U, U->m.row_h);
    int b = behavior(U, id, r, true);
    bool changed = false;
    if ((b & B_CLICK) && v && *v != value) { *v = value; changed = true; }
    bool on = v && *v == value, hov = (b & B_HOVER) != 0;
    float s = U->m.check;
    rectf box = rect(r.x, r.y + roundf((r.h - s) * 0.5f), s, s);
    /* a 1 px white circle; checked: a 6 px white dot */
    if (hov) fill_rect(U, r, C_HOVER);
    fill_round(U, box, s * 0.5f, C_FIELD_TOP);
    stroke_round(U, box, s * 0.5f, U->m.border, C_BORDER_HOT);
    if (on) {
        float d = roundf(3.0f * U->dpi);
        fill_round(U, rect(box.x + s * 0.5f - d, box.y + s * 0.5f - d, 2.0f * d, 2.0f * d), d, C_TEXT);
    }
    toggle_label(U, r, s, label);
    return changed;
}

/* ---- sliders ---- */
static bool slider_impl(ui_ctx *U, const char *label, double *val, double lo, double hi, bool is_int, const char *fmt)
{
    if (!label) label = "";
    uint32_t id = make_id(U, label);
    rectf r = layout_cell(U, U->m.row_h);
    const ui_font *f = font_of(U, UI_FONT_UI);
    const float s = U->dpi;
    const char *le = label_end(label);
    float lw = 0.0f;
    if (le > label) lw = roundf(r.w * 0.34f);                       /* fixed label column: rows line up */
    char a[64], b[64], cur[64];
    const char *fm = fmt ? fmt : "%.2f";
    if (is_int) {
        snprintf(a, sizeof a, "%d", (int)lo);
        snprintf(b, sizeof b, "%d", (int)hi);
        snprintf(cur, sizeof cur, "%d", (int)*val);
    } else {
        snprintf(a, sizeof a, fm, lo);
        snprintf(b, sizeof b, fm, hi);
        snprintf(cur, sizeof cur, fm, *val);
    }
    float vw = maxf(maxf(line_width(f, a, a + strlen(a)), line_width(f, b, b + strlen(b))),
                    line_width(f, cur, cur + strlen(cur))) + roundf(10.0f * s);
    vw = minf(vw, roundf(r.w * 0.35f));
    rectf area = rect(r.x + lw, r.y, maxf(0.0f, r.w - lw - vw), r.h);
    float kr = roundf(7.0f * s);
    float tx0 = area.x + kr, tx1 = area.x + area.w - kr;
    int bh = behavior(U, id, area, true);
    bool changed = false;
    if ((bh & B_HELD) && tx1 > tx0) {
        double t = ((double)U->mx - tx0) / (double)(tx1 - tx0);
        t = t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
        double nv = lo + t * (hi - lo);
        if (is_int) nv = floor(nv + 0.5);
        if (nv != *val) { *val = nv; changed = true; }
        if (is_int) snprintf(cur, sizeof cur, "%d", (int)*val);
        else snprintf(cur, sizeof cur, fm, *val);
    }
    double t = hi > lo ? (*val - lo) / (hi - lo) : 0.0;
    t = t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
    bool hot = (bh & (B_HOVER | B_HELD)) != 0;
    float cy = r.y + roundf(r.h * 0.5f), t1 = U->m.border, t2 = maxf(2.0f, roundf(2.0f * s));
    float kx = roundf(tx0 + (float)t * (tx1 - tx0));
    /* console slider: a 1 px grey track, a 2 px white filled part and an 8 x 14 white knob (no shadow) */
    fill_rect(U, rect(tx0, cy - roundf(t1 * 0.5f), tx1 - tx0, t1), C_BORDER_FIELD);
    fill_rect(U, rect(tx0, cy - roundf(t2 * 0.5f), kx - tx0, t2), C_TEXT);
    {
        const float kw = roundf(8.0f * s), kh = roundf(14.0f * s);
        rectf kn = rect(kx - roundf(kw * 0.5f), cy - roundf(kh * 0.5f), kw, kh);
        if (hot) fill_rect(U, rect(kn.x - 1.0f, kn.y - 1.0f, kn.w + 2.0f, kn.h + 2.0f), C_HOVER);
        fill_rect(U, kn, C_TEXT);
        if (hot) stroke_round(U, rect(kn.x - 1.0f, kn.y - 1.0f, kn.w + 2.0f, kn.h + 2.0f), 0.0f, U->m.border, C_BORDER_HOT);
    }
    if (lw > 0.0f)
        draw_text_fit(U, f, r.x, text_y(f, r), lw - roundf(8.0f * s), 0, col_mix(C_TEXT, C_DIM, 0.35f), label, le);
    draw_text_fit(U, f, r.x + r.w - vw, text_y(f, r), vw, 2, C_TEXT, cur, cur + strlen(cur));
    set_last(U, id, r, (bh & B_HOVER) != 0, (bh & B_CLICK) != 0);
    return changed;
}

bool ui_slider_float(ui_ctx *U, const char *label, float *v, float lo, float hi, const char *fmt)
{
    if (!U || !U->in_frame || !v) return false;
    double d = *v;
    bool c = slider_impl(U, label, &d, lo, hi, false, fmt);
    if (c) *v = (float)d;
    return c;
}

bool ui_slider_int(ui_ctx *U, const char *label, int *v, int lo, int hi)
{
    if (!U || !U->in_frame || !v) return false;
    double d = *v;
    bool c = slider_impl(U, label, &d, lo, hi, true, NULL);
    if (c) *v = (int)d;
    return c;
}

/* ---- combo box with a popup list drawn above everything ---- */
static void chevron_down(ui_ctx *U, float cx, float cy, float k, uint32_t c)
{
    float t = maxf(1.0f, 1.4f * U->dpi), h = k * 0.55f;
    shape_line(U, cx - k, cy - h, cx, cy + h, t, c);
    shape_line(U, cx, cy + h, cx + k, cy - h, t, c);
}

bool ui_combo(ui_ctx *U, const char *label, int *current, const char *const *items, int count)
{
    if (!U || !U->in_frame) return false;
    if (!label) label = "";
    uint32_t id = make_id(U, label);
    rectf r = layout_cell(U, U->m.row_h);
    const ui_font *f = font_of(U, UI_FONT_UI);
    const float s = U->dpi;
    const char *le = label_end(label);
    float lw = 0.0f;
    if (le > label) lw = roundf(r.w * 0.34f);                       /* fixed label column: rows line up */
    rectf box = rect(r.x + lw, r.y, r.w - lw, r.h);
    int b = behavior(U, id, box, true);
    if (U->popup_id == id && (U->modal_prev || U->modal_cur) && cur_panel(U)->layer < L_MODAL)
        U->popup_id = 0;                                            /* a modal covers this combo: close its list */
    bool open = U->popup_id == id;
    if (b & B_PRESS) {
        open = !open;
        U->popup_id = open ? id : 0;
        U->popup_scroll = -1.0f;                                    /* first frame: centre the current item */
    }
    bool hov = (b & B_HOVER) != 0;
    /* as a text field: black with a grey frame, white when hovered or open; a white chevron */
    fill_rect(U, box, hov ? C_HOVER : C_FIELD_TOP);
    stroke_round(U, box, 0.0f, U->m.border, (open || hov) ? C_BORDER_HOT : C_BORDER_FIELD);
    if (lw > 0.0f)
        draw_text_fit(U, f, r.x, text_y(f, r), lw - roundf(8.0f * s), 0, col_mix(C_TEXT, C_DIM, 0.35f), label, le);
    int cur = current ? *current : -1;
    float pad = roundf(9.0f * s), chev = roundf(4.0f * s);
    if (cur >= 0 && cur < count && items && items[cur])
        draw_text_fit(U, f, box.x + pad, text_y(f, box), box.w - 2 * pad - 3 * chev, 0, C_TEXT, items[cur],
                      items[cur] + strlen(items[cur]));
    chevron_down(U, box.x + box.w - pad - chev, box.y + roundf(box.h * 0.5f), chev, C_TEXT);
    bool changed = false;
    if (open && count > 0 && items) {
        U->popup_seen = true;
        U->popup_anchor_cur = box;
        float ih = roundf(f->line_h + 8.0f * s), ip = roundf(4.0f * s);
        int vis = count < 12 ? count : 12;
        float pw = box.w;
        for (int i = 0; i < count; i++)
            if (items[i]) pw = maxf(pw, line_width(f, items[i], items[i] + strlen(items[i])) + 2 * pad + 2 * ip + U->m.sb_w);
        float ph = (float)vis * ih + 2 * ip;
        float py = box.y + box.h + roundf(3.0f * s);
        if (py + ph > (float)U->H - 4.0f && box.y - ph - 3.0f * s >= 4.0f) py = box.y - ph - roundf(3.0f * s);
        float px = clampf(box.x, 4.0f, maxf(4.0f, (float)U->W - pw - 4.0f));
        rectf pr = rect(roundf(px), roundf(py), roundf(pw), roundf(ph));
        U->popup_r_cur = pr;
        /* switch to the popup layer with its own clip and region */
        int saved_layer = U->cur_layer, saved_clip = U->nclip;
        uint32_t saved_region = U->cur_region;
        uint32_t pid = hash_u32(id, 0x504F5055u);
        U->cur_layer = L_POPUP;
        U->cur_region = pid;
        clip_push(U, rect(0, 0, (float)U->W, (float)U->H), false);
        panel_background(U, pr, false, 0.0f, true);
        rectf inner = rect(pr.x + ip, pr.y + ip, pr.w - 2 * ip, pr.h - 2 * ip);
        double total = (double)count * ih, view = inner.h, maxs = total - view > 0 ? total - view : 0;
        double sc = U->popup_scroll;
        if (sc < 0.0) sc = (double)cur * ih - (view - ih) * 0.5;
        if (mouse_over(U, pr) && U->in->wheel != 0.0f && !U->wheel_used) {
            sc -= (double)U->in->wheel * 3.0 * ih;
            U->wheel_used = true;
        }
        if (sc > maxs) sc = maxs;
        if (sc < 0.0) sc = 0.0;
        bool sb = maxs > 0.0;
        float iw = inner.w - (sb ? U->m.sb_w + roundf(3.0f * s) : 0.0f);
        if (sb) scrollbar(U, hash_u32(id, 0x53425250u), rect(pr.x + pr.w - U->m.sb_w - ip, inner.y, U->m.sb_w, inner.h),
                          &sc, view, total);
        clip_push(U, inner, true);
        int first = (int)(sc / ih);
        for (int i = first; i < count && (float)((double)i * ih - sc) < inner.h; i++) {
            rectf ir = rect(inner.x, inner.y + (float)((double)i * ih - sc), iw, ih);
            int bi = behavior(U, hash_u32(id, (uint32_t)i), ir, true);
            bool ihov = (bi & B_HOVER) != 0, sel = i == cur;
            /* the current item in inverse video, a hovered one darkened */
            if (sel) fill_rect(U, ir, C_TEXT);
            else if (ihov) fill_rect(U, ir, C_HOVER);
            if (items[i])
                draw_text_fit(U, f, ir.x + pad, text_y(f, ir), ir.w - 2 * pad, 0, sel ? C_INK : C_TEXT, items[i],
                              items[i] + strlen(items[i]));
            if (bi & B_CLICK) {
                if (current && *current != i) { *current = i; changed = true; }
                U->popup_id = 0;
            }
        }
        U->popup_scroll = (float)sc;
        region_add(U, pid, pr, L_POPUP);
        clip_pop_to(U, saved_clip);
        U->cur_layer = saved_layer;
        U->cur_region = saved_region;
    }
    set_last(U, id, box, hov, changed);
    return changed;
}

/* ---- single-line text input ---- */
static inline int cp_prev(const char *b, int i)
{
    if (i <= 0) return 0;
    i--;
    while (i > 0 && ((unsigned char)b[i] & 0xC0) == 0x80) i--;
    return i;
}
static inline int cp_next(const char *b, int len, int i)
{
    if (i >= len) return len;
    i++;
    while (i < len && ((unsigned char)b[i] & 0xC0) == 0x80) i++;
    return i;
}
static int char_class(unsigned char c)        /* 0 blank, 1 punctuation, 2 word (incl. any non-ASCII byte) */
{
    if (c == ' ' || c == '\t') return 0;
    if (c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') return 2;
    return 1;
}
static int word_left(const char *b, int i)
{
    while (i > 0 && char_class((unsigned char)b[i - 1]) == 0) i--;
    if (i > 0) {
        int k = char_class((unsigned char)b[i - 1]);
        while (i > 0 && char_class((unsigned char)b[i - 1]) == k) i--;
    }
    return i;
}
static int word_right(const char *b, int len, int i)
{
    if (i < len) {
        int k = char_class((unsigned char)b[i]);
        if (k != 0) while (i < len && char_class((unsigned char)b[i]) == k) i++;
    }
    while (i < len && char_class((unsigned char)b[i]) == 0) i++;
    return i;
}
/* the run of same-class characters at pos (a word, a run of punctuation or of blanks), no trailing blanks */
static void word_bounds(const char *b, int len, int pos, int *start, int *end)
{
    if (len <= 0) { *start = *end = 0; return; }
    int p = pos < len ? pos : len - 1;
    int k = char_class((unsigned char)b[p]);
    int a = p, e = p;
    while (a > 0 && char_class((unsigned char)b[a - 1]) == k) a--;
    while (e < len && char_class((unsigned char)b[e]) == k) e++;
    *start = a;
    *end = e;
}

static float prefix_w(const ui_font *f, const char *s, int n)
{
    float w = 0.0f;
    const char *p = s, *e = s + n;
    while (p < e) {
        uint32_t cp;
        p = utf8_decode(p, e, &cp);
        w += glyph_adv(f, cp);
    }
    return w;
}

static int text_hit(const ui_font *f, const char *s, int len, float x)  /* x relative to the text start */
{
    float pen = 0.0f;
    int i = 0;
    while (i < len) {
        uint32_t cp;
        const char *n = utf8_decode(s + i, s + len, &cp);
        float a = glyph_adv(f, cp);
        if (x < pen + a * 0.5f) return i;
        pen += a;
        i = (int)(n - s);
    }
    return len;
}

static bool numeric_ok(uint32_t c)
{
    return (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == 'e' || c == 'E';
}

static void ed_delete(char *buf, int *len, int from, int to)
{
    if (to <= from) return;
    memmove(buf + from, buf + to, (size_t)(*len - to) + 1);
    *len -= to - from;
}

/* Replace the selection by s[0..n) (cut at a code-point boundary to fit cap). Returns true if anything changed. */
static bool ed_insert(ui_edit *E, char *buf, size_t cap, int *len, const char *s, size_t n)
{
    bool changed = false;
    int lo = E->cur < E->anc ? E->cur : E->anc, hi = E->cur < E->anc ? E->anc : E->cur;
    if (hi > lo) { ed_delete(buf, len, lo, hi); changed = true; }
    E->cur = E->anc = lo;
    size_t room = cap - 1 - (size_t)*len;
    if (n > room) {
        n = room;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;   /* do not split a UTF-8 sequence */
    }
    if (n == 0) return changed;
    memmove(buf + E->cur + n, buf + E->cur, (size_t)(*len - E->cur) + 1);
    memcpy(buf + E->cur, s, n);
    *len += (int)n;
    E->cur += (int)n;
    E->anc = E->cur;
    return true;
}

static void focus_field(ui_ctx *U, uint32_t id, int len, bool select_all)
{
    U->focus = id;
    U->ed.id = id;
    U->ed.cur = len;
    U->ed.anc = select_all ? 0 : len;
    U->ed.scroll = 0.0f;
    U->ed.blink_t0 = U->time;
    U->ed.select_all_on_init = false;
}

/* Keyboard editing of the focused field. Returns true when the text changed; *enter = Enter pressed. */
static bool input_keys(ui_ctx *U, char *buf, size_t cap, int *plen, uint32_t flags, bool *enter)
{
    const plat_input *in = U->in;
    ui_edit *E = &U->ed;
    int len = *plen;
    bool changed = false, moved = false;
    bool ctrl = in->ctrl && !in->alt, shift = in->shift;          /* AltGr (Ctrl+Alt) types characters */
    int lo = E->cur < E->anc ? E->cur : E->anc, hi = E->cur < E->anc ? E->anc : E->cur;
    if (ctrl && in->pressed[PK_A]) { E->anc = 0; E->cur = len; moved = true; }
    if (ctrl && (in->pressed[PK_C] || in->pressed[PK_X]) && hi > lo) {
        size_t n = (size_t)(hi - lo);
        if (n >= U->clipb_cap) {
            n = U->clipb_cap - 1;
            while (n > 0 && ((unsigned char)buf[lo + n] & 0xC0) == 0x80) n--;
        }
        memcpy(U->clipb, buf + lo, n);
        U->clipb[n] = 0;
        plat_clipboard_set(U->clipb);
        if (in->pressed[PK_X]) { ed_delete(buf, &len, lo, hi); E->cur = E->anc = lo; changed = true; }
    }
    if (ctrl && in->pressed[PK_V] && plat_clipboard_get(U->clipb, U->clipb_cap)) {
        /* single line: line breaks and tabs become spaces, other control characters are dropped */
        size_t o = 0;
        for (size_t i = 0; U->clipb[i]; i++) {
            unsigned char c = (unsigned char)U->clipb[i];
            if (c == '\r' && U->clipb[i + 1] == '\n') continue;
            if (c == '\r' || c == '\n' || c == '\t') c = ' ';
            else if (c < 0x20 || c == 0x7F) continue;
            if ((flags & UI_INPUT_NUMERIC) && !numeric_ok(c)) continue;
            U->clipb[o++] = (char)c;
        }
        U->clipb[o] = 0;
        if (ed_insert(E, buf, cap, &len, U->clipb, o)) changed = true;
    }
    lo = E->cur < E->anc ? E->cur : E->anc;
    hi = E->cur < E->anc ? E->anc : E->cur;
    if (in->pressed[PK_LEFT]) {
        if (hi > lo && !shift) E->cur = lo;
        else E->cur = ctrl ? word_left(buf, E->cur) : cp_prev(buf, E->cur);
        if (!shift) E->anc = E->cur;
        moved = true;
    }
    if (in->pressed[PK_RIGHT]) {
        if (hi > lo && !shift) E->cur = hi;
        else E->cur = ctrl ? word_right(buf, len, E->cur) : cp_next(buf, len, E->cur);
        if (!shift) E->anc = E->cur;
        moved = true;
    }
    if (in->pressed[PK_HOME] || in->pressed[PK_UP]) { E->cur = 0; if (!shift) E->anc = 0; moved = true; }
    if (in->pressed[PK_END] || in->pressed[PK_DOWN]) { E->cur = len; if (!shift) E->anc = len; moved = true; }
    if (in->pressed[PK_BACKSPACE]) {
        lo = E->cur < E->anc ? E->cur : E->anc;
        hi = E->cur < E->anc ? E->anc : E->cur;
        if (hi > lo) { ed_delete(buf, &len, lo, hi); E->cur = E->anc = lo; changed = true; }
        else if (E->cur > 0) {
            int from = ctrl ? word_left(buf, E->cur) : cp_prev(buf, E->cur);
            ed_delete(buf, &len, from, E->cur);
            E->cur = E->anc = from;
            changed = true;
        }
    }
    if (in->pressed[PK_DELETE]) {
        lo = E->cur < E->anc ? E->cur : E->anc;
        hi = E->cur < E->anc ? E->anc : E->cur;
        if (hi > lo) { ed_delete(buf, &len, lo, hi); E->cur = E->anc = lo; changed = true; }
        else if (E->cur < len) {
            int to = ctrl ? word_right(buf, len, E->cur) : cp_next(buf, len, E->cur);
            ed_delete(buf, &len, E->cur, to);
            changed = true;
        }
    }
    for (int i = 0; i < in->ntext && i < 32; i++) {
        uint32_t c = in->text[i];
        if (c < 0x20 || c == 0x7F) continue;
        if ((flags & UI_INPUT_NUMERIC) && !numeric_ok(c)) continue;
        char u8[4];
        int n = utf8_encode(c, u8);
        if (ed_insert(E, buf, cap, &len, u8, (size_t)n)) changed = true;
    }
    if (in->pressed[PK_ENTER]) *enter = true;
    if (in->pressed[PK_TAB]) U->tab_req = shift ? -1 : 1;
    if (changed || moved) E->blink_t0 = U->time;
    *plen = len;
    return changed;
}

bool ui_input_text(ui_ctx *U, const char *id, char *buf, size_t cap, uint32_t flags)
{
    uint32_t ev = 0;
    bool changed = ui_input_text_ev(U, id, buf, cap, flags, &ev);
    return (flags & UI_INPUT_ENTER_RETURNS) ? (ev & UI_EV_ENTER) != 0 : changed;
}

bool ui_input_text_ev(ui_ctx *U, const char *id, char *buf, size_t cap, uint32_t flags, uint32_t *events)
{
    if (events) *events = 0;
    if (!U || !U->in_frame || !buf || cap == 0) return false;
    if (!id) id = "";
    const plat_input *in = U->in;
    const float s = U->dpi;
    uint32_t wid = make_id(U, id);
    bool big = (flags & UI_INPUT_BIG) != 0;
    const ui_font *f = font_of(U, big ? UI_FONT_BIG : (flags & UI_INPUT_MONO) ? UI_FONT_MONO : UI_FONT_UI);
    rectf r = layout_cell(U, big ? U->m.big_h : U->m.row_h);
    float padx = big ? roundf(16.0f * s) : roundf(8.0f * s);
    rectf inner = rect(r.x + padx, r.y, maxf(0.0f, r.w - 2.0f * padx), r.h);
    buf[cap - 1] = 0;
    int len = (int)strlen(buf);
    ui_edit *E = &U->ed;
    /* the focus of the previous frame (per field): BLUR = had it then, not now, and not given up by Esc */
    ui_store *fst = store_get(U, wid ^ 0x46435553u, NULL);
    const bool was_focused = fst->i[0] != 0;
    bool esc_now = false;

    if (U->nfocus < UI_MAX_FOCUS) U->focus_order[U->nfocus++] = wid;
    if (U->focus_req[0]) {                                                  /* ui_focus_request: "label##suffix" */
        const char *le = label_end(id);
        if (le[0] == '#' && le[1] == '#' && strcmp(le + 2, U->focus_req) == 0) {
            focus_field(U, wid, len, false);                                /* caret at the end */
            U->focus_claimed = true;
            U->focus_req[0] = '\0';
            U->focus_req_frames = 0;
        }
    }
    if ((flags & UI_INPUT_AUTOFOCUS) && U->focus == 0 && !(U->modal_prev && cur_panel(U)->layer < L_MODAL)) {
        bool seen = false;
        for (int i = 0; i < U->nfocus_prev; i++) if (U->focus_prev[i] == wid) { seen = true; break; }
        if (!seen || in->ntext > 0) focus_field(U, wid, len, false);       /* first appearance, or type-to-focus */
    }

    int b = behavior(U, wid, r, true);
    if (b & (B_HOVER | B_HELD)) U->cursor_want = 1;
    float scroll_now = (U->focus == wid && E->id == wid) ? E->scroll : 0.0f;
    if (b & B_PRESS) {
        U->focus_claimed = true;
        if (U->focus != wid || E->id != wid) { focus_field(U, wid, len, false); scroll_now = 0.0f; }
        int pos = text_hit(f, buf, len, U->mx - (inner.x - scroll_now));
        E->cur = pos;
        if (!in->shift) E->anc = pos;
        E->word_sel = (b & B_DOUBLE) != 0;
        if (E->word_sel) word_bounds(buf, len, pos, &E->anc, &E->cur);    /* double-click selects a word */
        E->blink_t0 = U->time;
    } else if ((b & B_HELD) && U->focus == wid && E->id == wid && !E->word_sel) {
        E->cur = text_hit(f, buf, len, U->mx - (inner.x - scroll_now));     /* drag-select (scrolls via the caret) */
    }
    if (b & B_RELEASE) E->word_sel = false;
    bool focused = U->focus == wid;
    bool changed = false, enter = false;
    if (focused) {
        U->focus_seen = true;
        if (E->id != wid) focus_field(U, wid, len, E->select_all_on_init);
        if (E->cur > len) E->cur = len;
        if (E->anc > len) E->anc = len;
        while (E->cur > 0 && ((unsigned char)buf[E->cur] & 0xC0) == 0x80) E->cur--;
        while (E->anc > 0 && ((unsigned char)buf[E->anc] & 0xC0) == 0x80) E->anc--;
        changed = input_keys(U, buf, cap, &len, flags, &enter);
        if (U->esc_target == ESC_FIELD && !U->esc_used) { U->esc_used = true; U->focus = 0; esc_now = true; }
        /* keep the caret visible */
        float caret_w = maxf(1.0f, roundf(s));
        float cx = prefix_w(f, buf, E->cur), total = prefix_w(f, buf, len);
        float vis = maxf(1.0f, inner.w - caret_w);
        if (cx - E->scroll > vis) E->scroll = cx - vis;
        if (cx - E->scroll < 0.0f) E->scroll = cx;
        if (E->scroll > maxf(0.0f, total - vis)) E->scroll = maxf(0.0f, total - vis);
        if (E->scroll < 0.0f) E->scroll = 0.0f;
        E->scroll = roundf(E->scroll);
        focused = U->focus == wid;
    }

    /* ---- events ---- */
    {
        uint32_t ev = 0;
        if (changed) ev |= UI_EV_CHANGED;
        if (enter) ev |= UI_EV_ENTER;
        if (esc_now) ev |= UI_EV_ESCAPE;
        if (focused && !was_focused) ev |= UI_EV_FOCUS;
        if (!focused && was_focused && !esc_now) ev |= UI_EV_BLUR;
        if (focused) ev |= UI_EV_FOCUSED;
        fst->i[0] = focused ? 1 : 0;
        if (events) *events = ev;
    }

    /* ---- draw: black, a grey frame (white when hovered, 2 px white when focused); a draft frame in the warning or
       error colour; selection grey; caret a 2 px white bar ---- */
    bool hov = (b & B_HOVER) != 0;
    const uint32_t draft = (flags & UI_INPUT_BAD) ? UI_COL_BAD : (flags & UI_INPUT_WARN) ? UI_COL_WARN : 0u;
    fill_rect(U, r, C_FIELD_TOP);
    stroke_round(U, r, 0.0f, focused ? 2.0f * U->m.border : U->m.border,
                 draft ? draft : (focused || hov) ? C_BORDER_HOT : C_BORDER_FIELD);
    int saved = U->nclip;
    clip_push(U, rect(inner.x - 1.0f, r.y + 1.0f, inner.w + 2.0f, r.h - 2.0f), true);
    float tx = inner.x - (focused ? E->scroll : 0.0f), ty = text_y(f, r);
    if (len == 0) {
        const char *pe = label_end(id);
        if (pe > id) draw_line(U, f, inner.x, ty, C_DIM, id, pe);
    }
    if (focused && E->cur != E->anc) {
        int lo = E->cur < E->anc ? E->cur : E->anc, hi = E->cur < E->anc ? E->anc : E->cur;
        float x0 = roundf(tx + prefix_w(f, buf, lo)), x1 = roundf(tx + prefix_w(f, buf, hi));
        fill_rect(U, rect(x0, ty, x1 - x0, f->line_h), UI_COL_TEXT_SEL);
    }
    draw_line(U, f, tx, ty, C_TEXT, buf, buf + len);
    if (focused && fmod(U->time - E->blink_t0, 1.06) < 0.62) {
        float cx = roundf(tx + prefix_w(f, buf, E->cur));
        float inset = roundf(f->line_h * 0.08f);
        fill_rect(U, rect(cx, ty + inset, maxf(2.0f, roundf(2.0f * s)), f->line_h - 2.0f * inset), C_TEXT);
    }
    clip_pop_to(U, saved);
    set_last(U, wid, r, hov, (b & B_CLICK) != 0);
    return changed;
}

/* ---- tabs ---- */
bool ui_tabs(ui_ctx *U, const char *id, const char *const *names, int count, int *current)
{
    if (!U || !U->in_frame || count <= 0 || !names) return false;
    uint32_t base = make_id(U, id ? id : "##tabs");
    const ui_font *f = font_of(U, UI_FONT_UI);
    const float s = U->dpi;
    rectf r = layout_cell(U, U->m.row_h + roundf(4.0f * s));
    float pad = roundf(8.0f * s), total = 0.0f;
    float w[64];
    int n = count < 64 ? count : 64;
    for (int i = 0; i < n; i++) {
        const char *nm = names[i] ? names[i] : "";
        w[i] = line_width(f, nm, label_end(nm)) + 2.0f * pad;
        total += w[i];
    }
    float k = total > r.w ? r.w / total : 1.0f;                     /* shrink every tab when they do not fit */
    fill_rect(U, rect(r.x, r.y + r.h - U->m.border, r.w, U->m.border), C_BORDER);   /* 1 px white line under the row */
    bool changed = false;
    float x = r.x;
    uint32_t hover_id = 0;
    for (int i = 0; i < n; i++) {
        float tw = roundf(w[i] * k);
        if (i == n - 1 && k < 1.0f) tw = r.x + r.w - x;
        rectf tr = rect(x, r.y, tw, r.h);
        uint32_t tid = hash_u32(base, (uint32_t)i);
        int b = behavior(U, tid, tr, true);
        bool sel = current && *current == i, hov = (b & B_HOVER) != 0;
        if (hov) hover_id = tid;
        if ((b & B_PRESS) && current && *current != i) { *current = i; changed = true; sel = true; }
        if (sel) fill_rect(U, rect(tr.x, tr.y, tr.w, tr.h), C_TEXT);                      /* current: inverse video */
        else if (hov) fill_rect(U, rect(tr.x, tr.y, tr.w, tr.h - U->m.border), C_HOVER);
        const char *nm = names[i] ? names[i] : "";
        draw_text_fit(U, f, tr.x + roundf(4.0f * s), text_y(f, tr) - roundf(1.0f * s), tr.w - roundf(8.0f * s), 1,
                      sel ? C_INK : hov ? C_TEXT : C_DIM, nm, label_end(nm));
        x += tw;
    }
    set_last(U, hover_id ? hover_id : base, r, hover_id != 0, changed);
    return changed;
}

/* ---- collapsing header ---- */
bool ui_collapsing(ui_ctx *U, const char *label, bool default_open)
{
    if (!U || !U->in_frame) return false;
    if (!label) label = "";
    uint32_t id = make_id(U, label);
    bool created;
    ui_store *st = store_get(U, id ^ 0x434F4C50u, &created);
    if (created) st->i[0] = default_open ? 1 : 0;
    rectf r = layout_cell(U, U->m.row_h);
    int b = behavior(U, id, r, true);
    if (b & B_CLICK) st->i[0] = !st->i[0];
    bool open = st->i[0] != 0, hov = (b & B_HOVER) != 0;
    const float s = U->dpi;
    if (hov) fill_rect(U, r, C_HOVER);                               /* no fill otherwise (console) */
    float cx = r.x + roundf(12.0f * s), cy = r.y + roundf(r.h * 0.5f), k = roundf(4.0f * s), t = maxf(1.0f, 1.4f * s);
    uint32_t cc = C_TEXT;
    if (open) chevron_down(U, cx, cy, k, cc);
    else {
        float h = k * 0.55f;
        shape_line(U, cx - h, cy - k, cx + h, cy, t, cc);
        shape_line(U, cx + h, cy, cx - h, cy + k, t, cc);
    }
    const ui_font *f = font_of(U, UI_FONT_LABEL);
    float lx = r.x + roundf(24.0f * s);
    draw_text_fit(U, f, lx, text_y(f, r), r.x + r.w - lx - roundf(6.0f * s), 0, C_TEXT, label, label_end(label));
    return open;
}

/* ---- progress bar (v01 < 0: indeterminate) ---- */
void ui_progress(ui_ctx *U, float v01, const char *text)
{
    if (!U || !U->in_frame) return;
    const float s = U->dpi;
    rectf r = layout_cell(U, U->m.prog_h);
    /* a black track with a 1 px white frame and a white fill; the text in inverse video: black over the filled part,
       white over the rest (two draws, each clipped to its part) */
    rectf fillr = rect(r.x, r.y, 0.0f, r.h);
    fill_rect(U, r, C_FIELD_TOP);
    if (v01 >= 0.0f) {
        fillr.w = roundf(r.w * clampf(v01, 0.0f, 1.0f));
    } else {
        float seg = roundf(r.w * 0.25f);
        float t = (float)fmod(U->time * 0.6, 1.0);
        fillr.x = roundf(r.x - seg + (r.w + seg) * t);
        fillr.w = seg;
        if (fillr.x < r.x) { fillr.w -= r.x - fillr.x; fillr.x = r.x; }
        if (fillr.x + fillr.w > r.x + r.w) fillr.w = r.x + r.w - fillr.x;
    }
    if (fillr.w > 0.5f) fill_rect(U, fillr, C_TEXT);
    stroke_round(U, r, 0.0f, U->m.border, C_BORDER);
    if (text && text[0]) {
        const ui_font *f = font_of(U, UI_FONT_SMALL);
        float ty = text_y(f, r);
        const char *e = text + strlen(text);
        int saved = U->nclip;
        if (fillr.w > 0.5f) {
            clip_push(U, fillr, true);
            draw_text_fit(U, f, r.x + roundf(8.0f * s), ty, r.w - roundf(16.0f * s), 1, C_INK, text, e);
            clip_pop_to(U, saved);
        }
        clip_push(U, rect(r.x, r.y, maxf(0.0f, fillr.x - r.x), r.h), true);
        draw_text_fit(U, f, r.x + roundf(8.0f * s), ty, r.w - roundf(16.0f * s), 1, C_TEXT, text, e);
        clip_pop_to(U, saved);
        clip_push(U, rect(fillr.x + fillr.w, r.y, maxf(0.0f, r.x + r.w - fillr.x - fillr.w), r.h), true);
        draw_text_fit(U, f, r.x + roundf(8.0f * s), ty, r.w - roundf(16.0f * s), 1, C_TEXT, text, e);
        clip_pop_to(U, saved);
    }
    passive_item(U, r);
}

/* ---- virtualised list ---- */
int ui_list(ui_ctx *U, const char *id, uint32_t rows, float row_h, float height, uint32_t selected,
            ui_row_fn draw, void *user)
{
    return ui_list_ex(U, id, rows, row_h, height, selected, draw, user, 0u);
}

int ui_list_ex(ui_ctx *U, const char *id, uint32_t rows, float row_h, float height, uint32_t selected,
               ui_row_fn draw, void *user, uint32_t flags)
{
    if (!U || !U->in_frame) return -1;
    const float s = U->dpi;
    uint32_t lid = hash_str(cur_panel(U)->seed ^ 0x4C495354u, id ? id : "");
    ui_store *st = store_get(U, lid, NULL);
    row_h = row_h > 0.0f ? maxf(1.0f, roundf(row_h)) : U->m.list_row_h;
    if (!(height > 0.0f)) {                                          /* fill the rest of the panel */
        ui_panel *P = cur_panel(U);
        ui_layout *L = &P->lay;
        float top = L->in_row ? L->row_y : L->y;
        height = maxf(3.0f * row_h, P->view.y + P->view.h - U->m.pad - top);
    }
    rectf r = layout_cell(U, roundf(height));
    double view = r.h, total = (double)rows * row_h, maxs = total > view ? total - view : 0.0;
    double sc = st->d;
    if (st->i[0]) {                                                   /* ui_list_scroll_to: centre if not visible */
        double top = (double)(uint32_t)st->i[1] * row_h;
        if (top < sc || top + row_h > sc + view) sc = top - (view - row_h) * 0.5;
        st->i[0] = 0;
    }
    bool hov_list = mouse_over(U, r);
    if (hov_list) U->wheel_owner_cur = lid;
    if (hov_list && U->wheel_owner_prev == lid && !U->wheel_used && U->in->wheel != 0.0f) {
        sc -= (double)U->in->wheel * 3.0 * row_h;
        U->wheel_used = true;
    }
    bool sb = maxs > 0.0;
    float sbw = sb ? U->m.sb_w + roundf(4.0f * s) : 0.0f;
    if (sc > maxs) sc = maxs;
    if (sc < 0.0) sc = 0.0;
    fill_rect(U, r, C_FIELD_TOP);
    stroke_round(U, r, 0.0f, U->m.border, C_BORDER_FIELD);
    /* scrollbar before the rows, so that a press on it is not taken as a row click; drawn on top later */
    bool dragging = false;
    rectf track = rect(r.x + r.w - U->m.sb_w - roundf(2.0f * s), r.y + roundf(2.0f * s), U->m.sb_w, r.h - roundf(4.0f * s));
    uint32_t sbid = hash_u32(lid, 0x53424152u);
    if (sb) {
        /* interaction only: draw into the scratch layer, the visible bar is drawn after the rows */
        int saved_layer = U->cur_layer;
        U->cur_layer = L_SCRATCH;
        dragging = scrollbar(U, sbid, track, &sc, view, total);
        U->cur_layer = saved_layer;
    }
    st->d = sc;
    int clicked = -1;
    uint32_t hover_row = UINT32_MAX;
    int saved = U->nclip;
    clip_push(U, rect(r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 2.0f), true);
    if (rows > 0) {
        uint32_t first = (uint32_t)(sc / row_h);
        float y = r.y + (float)((double)first * row_h - sc);
        float rw = r.w - sbw;
        for (uint32_t row = first; row < rows && y < r.y + r.h; row++, y += row_h) {
            rectf rr = rect(r.x, y, rw, row_h);
            bool hov = !dragging && hov_list && U->active == 0 && pt_in(U->mx, U->my, rr);
            if (hov) {
                hover_row = row;
                if (U->in->mpressed[0] && !U->press_used) {
                    clicked = (int)row;
                    U->press_used = true;
                    U->active = lid;                                  /* hold the pointer until release */
                    U->active_seen = true;
                }
            }
            bool sel = row == selected;
            if ((row & 1) && !(flags & UI_LIST_NO_ZEBRA)) fill_rect(U, rr, C_ZEBRA);
            if (hov && !sel) fill_rect(U, rr, C_HOVER);
            if (sel) {
                fill_rect(U, rr, C_SEL);
                fill_rect(U, rect(rr.x + 1.0f, rr.y, maxf(2.0f, roundf(2.0f * s)), rr.h), C_TEXT);
            }
            if (draw) draw(user, U, row, rr.x, rr.y, rr.w, rr.h, hov, sel);
        }
    }
    clip_pop_to(U, saved);
    if (sb) {                                                         /* visible scrollbar (no second input pass) */
        double max_scroll = total - view;
        float th = maxf(U->m.thumb_min, (float)((double)track.h * view / total));
        if (th > track.h) th = track.h;
        float ty = track.y + (float)(sc / max_scroll) * (track.h - th);
        bool hot = U->active == sbid || (mouse_over(U, rect(track.x - roundf(4.0f * s), track.y, track.w + roundf(8.0f * s), track.h)) && U->active == 0);
        fill_rect(U, rect(track.x, ty, track.w, th), hot ? C_SCROLL_HOT : C_SCROLL);
    }
    if (U->active == lid) {
        U->active_seen = true;
        if (!U->in->mbtn[0]) U->active = 0;
    }
    uint32_t tip = hover_row != UINT32_MAX ? hash_u32(lid, hover_row) : lid;
    set_last(U, tip, r, hov_list, clicked >= 0);
    return clicked;
}

void ui_list_scroll_to(ui_ctx *U, const char *id, uint32_t row)
{
    if (!U || !U->in_frame) return;
    uint32_t lid = hash_str(cur_panel(U)->seed ^ 0x4C495354u, id ? id : "");
    ui_store *st = store_get(U, lid, NULL);
    st->i[0] = 1;
    st->i[1] = (int32_t)row;
}

/* ---- tooltip, last-widget queries ---- */
void ui_tooltip(ui_ctx *U, const char *fmt, ...)
{
    if (!U || !U->in_frame || !U->last_hovered || !U->last_id) return;
    if (U->tip_id != U->last_id || U->time - U->tip_t0 < UI_TOOLTIP_DELAY) return;
    if (U->in->mbtn[0] || U->in->mbtn[1] || U->in->mbtn[2]) return;
    va_list ap;
    va_start(ap, fmt);
    const char *s = vfmt(U, fmt, ap);
    va_end(ap);
    size_t n = strlen(s);
    if (n >= sizeof U->tip_text) {
        n = sizeof U->tip_text - 1;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    }
    memcpy(U->tip_text, s, n);
    U->tip_text[n] = 0;
    U->tip_have = n > 0;
}

bool ui_last_hovered(const ui_ctx *U) { return U && U->last_hovered; }
bool ui_last_clicked(const ui_ctx *U) { return U && U->last_clicked; }

/* ================================================================================================ overlays === */
bool ui_modal_begin(ui_ctx *U, const char *id, const char *title, float w, float h)
{
    if (!U || !U->in_frame) return false;
    if (U->esc_target == ESC_MODAL && !U->esc_used) { U->esc_used = true; return false; }   /* dismissed */
    uint32_t mid = hash_str(0x4D4F4441u, id ? id : "");
    if (U->modal_id_prev != mid && !U->modal_cur) U->modal_t0 = U->time;               /* appears: fade in */
    U->modal_cur = true;
    U->modal_id_cur = mid;
    float fade = clampf((float)((U->time - U->modal_t0) / 0.15), 0.0f, 1.0f);
    /* dim everything below */
    int saved_layer = U->cur_layer, saved_clip = U->nclip;
    U->cur_layer = L_MODAL;
    clip_push(U, rect(0, 0, (float)U->W, (float)U->H), false);
    fill_rect(U, rect(0, 0, (float)U->W, (float)U->H), col_scale_alpha(C_DIMMER, 0.35f + 0.65f * fade));
    clip_pop_to(U, saved_clip);
    U->cur_layer = saved_layer;
    /* centred panel; an automatic height uses the height measured last frame */
    ui_store *st = store_get(U, mid ^ 0x50414E4Cu, NULL);
    float hh = h > 0.0f ? h : U->m.title_h + st->f[0] + 2.0f * U->m.pad;
    w = minf(w, (float)U->W - 2.0f * U->m.pad);
    float x = roundf(((float)U->W - w) * 0.5f), y = roundf(maxf(U->m.pad, ((float)U->H - hh) * 0.5f));
    if (h > 0.0f) h = minf(h, (float)U->H - 2.0f * U->m.pad);
    return panel_begin_ex(U, mid, &x, &y, w, h, title ? title : "", UI_PANEL_SCROLL, NULL, L_MODAL, true);
}

void ui_modal_end(ui_ctx *U) { ui_panel_end(U); }

bool ui_modal_begin_footer(ui_ctx *U, const char *id, const char *title, float w, float h, float footer_h)
{
    if (!U || !U->in_frame) return false;
    U->pending_footer = h > 0.0f && footer_h > 0.0f ? footer_h : 0.0f;
    bool r = ui_modal_begin(U, id, title, w, h);
    U->pending_footer = 0.0f;                                        /* consumed by panel_begin_ex (or dismissed) */
    return r;
}

void ui_modal_footer(ui_ctx *U)
{
    if (!U || !U->in_frame || U->np <= 1) return;
    ui_panel *P = cur_panel(U);
    if (!(P->footer_h > 0.0f) || P->in_footer) return;
    ui_layout *L = &P->lay;
    const float pad = U->m.pad;
    layout_finish_row(U, L);
    P->content_final = maxf(0.0f, roundf(L->bottom - L->y_start));
    P->in_footer = true;
    clip_pop_to(U, P->clip_base + 1);                                /* leave the scrolling content clip */
    {
        const float fy = P->r.y + P->r.h - P->footer_h;
        fill_rect(U, rect(P->r.x + 1.0f, fy, P->r.w - 2.0f, U->m.border), C_RULE);
        clip_push(U, rect(P->r.x + 1.0f, fy, P->r.w - 2.0f, P->footer_h - 1.0f), true);
        layout_init(L, P->r.x + pad, P->r.x + P->r.w - pad, fy + roundf((P->footer_h - U->m.row_h) * 0.5f));
    }
}

void ui_toast(ui_ctx *U, const char *utf8, uint32_t color, float seconds) { ui_toast_tagged(U, utf8, color, seconds, 0); }

void ui_toast_tagged(ui_ctx *U, const char *utf8, uint32_t color, float seconds, uint32_t tag)
{
    if (!U || !utf8) return;
    if (U->ntoasts == UI_MAX_TOASTS) {                               /* drop the oldest */
        memmove(&U->toasts[0], &U->toasts[1], sizeof(ui_toast_item) * (UI_MAX_TOASTS - 1));
        U->ntoasts--;
    }
    ui_toast_item *t = &U->toasts[U->ntoasts++];
    t->tag = tag;
    size_t n = strlen(utf8);
    if (n >= sizeof t->text) {
        n = sizeof t->text - 1;
        while (n > 0 && ((unsigned char)utf8[n] & 0xC0) == 0x80) n--;
    }
    memcpy(t->text, utf8, n);
    t->text[n] = 0;
    t->color = color ? color : C_ACCENT;
    t->t0 = U->time;
    t->dur = seconds > 0.0f ? seconds : 4.0f;
    t->y = 0.0f;
    t->placed = false;
}

static void draw_tooltip(ui_ctx *U)
{
    const ui_font *f = font_of(U, UI_FONT_SMALL);
    const float s = U->dpi;
    const char *e = U->tip_text + strlen(U->tip_text);
    float pad = roundf(8.0f * s), widest;
    int lines = wrap_text(U, f, U->tip_text, e, U->m.tip_max_w, NULL, NULL, &widest);
    float w = roundf(widest + 2.0f * pad), h = roundf((float)lines * f->line_h + 2.0f * roundf(6.0f * s));
    float x = U->mx + roundf(14.0f * s), y = U->my + roundf(20.0f * s);
    if (x + w > (float)U->W - 4.0f) x = maxf(4.0f, U->mx - w - roundf(6.0f * s));
    if (y + h > (float)U->H - 4.0f) y = maxf(4.0f, U->my - h - roundf(8.0f * s));
    x = roundf(x);
    y = roundf(y);
    float fade = clampf((float)((U->time - U->tip_t0 - UI_TOOLTIP_DELAY) / 0.12), 0.0f, 1.0f);
    int saved_layer = U->cur_layer, saved_clip = U->nclip;
    U->cur_layer = L_TOOLTIP;
    clip_push(U, rect(0, 0, (float)U->W, (float)U->H), false);
    rectf r = rect(x, y, w, h);
    fill_rect(U, r, col_scale_alpha(C_POPUP_TOP, fade));
    stroke_round(U, r, 0.0f, U->m.border, col_scale_alpha(C_BORDER, fade));
    text_ctx t = { f, x + pad, y + roundf(6.0f * s), col_scale_alpha(C_TEXT, fade) };
    wrap_text(U, f, U->tip_text, e, U->m.tip_max_w, emit_line, &t, NULL);
    clip_pop_to(U, saved_clip);
    U->cur_layer = saved_layer;
}

static void draw_toasts(ui_ctx *U)
{
    /* expire */
    int k = 0;
    for (int i = 0; i < U->ntoasts; i++)
        if (U->time - U->toasts[i].t0 < (double)U->toasts[i].dur) U->toasts[k++] = U->toasts[i];
    U->ntoasts = k;
    U->ntoast_rects = 0;
    if (!k) return;
    const ui_font *f = font_of(U, UI_FONT_UI);
    const float s = U->dpi, margin = roundf(16.0f * s), gap = roundf(8.0f * s), padx = roundf(14.0f * s),
                pady = roundf(9.0f * s), strip = roundf(3.0f * s);
    int saved_layer = U->cur_layer, saved_clip = U->nclip;
    /* above every panel, but under an open dialog (its dimmer covers them): a toast never hides a dialog's buttons */
    U->cur_layer = U->modal_cur ? L_PANEL : L_TOAST;
    /* the area set by ui_set_toast_area this frame (e.g. the free view between side panels), else the window;
       toasts slide in from its right edge and never draw over what lies beside it */
    rectf area = rect(0, 0, (float)U->W, (float)U->H);
    {
        const rectf a = U->toast_area;
        if (a.w >= roundf(240.0f * s) && a.h >= roundf(60.0f * s) && a.x >= 0.0f && a.y >= 0.0f &&
            a.x + a.w <= (float)U->W + 0.5f && a.y + a.h <= (float)U->H + 0.5f)
            area = a;
    }
    clip_push(U, rect(area.x, 0, area.w, (float)U->H), false);
    if (U->toast_style == UI_TOAST_TICKER) {
        /* a narrow free view: one line per toast at the bottom of the area, newest at the bottom, stacking upward, at
           most two; the text is cut with an ellipsis (the full text is in the status line / the panels) */
        const float lh = f->line_h, tpad = roundf(5.0f * s), tw = area.w - 2.0f * roundf(8.0f * s);
        const float rh = roundf(lh + 2.0f * tpad);
        float y = area.y + area.h - roundf(4.0f * s) - rh;
        int shown = 0;
        for (int i = U->ntoasts - 1; i >= 0 && shown < 2; i--, shown++) {
            ui_toast_item *t = &U->toasts[i];
            const char *e = t->text + strlen(t->text);
            double age = U->time - t->t0;
            float in = clampf((float)(age / 0.25), 0.0f, 1.0f);
            float out = clampf((float)(((double)t->dur - age) / 0.6), 0.0f, 1.0f);
            float a = minf(in, out);
            rectf r = rect(roundf(area.x + roundf(8.0f * s)), roundf(y), roundf(tw), rh);
            if (r.y < area.y) break;                             /* no room above the area's top: it waits */
            t->placed = false;                                   /* cards slide in again if the view widens */
            fill_rect(U, r, col_scale_alpha(UI_COL_PANEL, a));
            stroke_round(U, r, 0.0f, U->m.border, col_scale_alpha(C_BORDER, a));
            fill_rect(U, rect(r.x, r.y, strip, r.h), col_scale_alpha(t->color | 0xFF000000u, a));
            draw_text_fit(U, f, r.x + strip + roundf(8.0f * s), r.y + tpad, r.w - strip - roundf(14.0f * s), 0,
                          col_scale_alpha(C_TEXT, a), t->text, e);
            if (U->ntoast_rects < UI_MAX_TOASTS) {
                float *q = U->toast_rects[U->ntoast_rects++];
                q[0] = r.x; q[1] = r.y; q[2] = r.w; q[3] = r.h;
            }
            y -= rh + roundf(4.0f * s);
        }
        clip_pop_to(U, saved_clip);
        U->cur_layer = saved_layer;
        return;
    }
    const float right = area.x + area.w - margin;
    float bottom = area.y + area.h - margin;
    for (int i = U->ntoasts - 1; i >= 0; i--) {                     /* newest at the bottom, stacking upward */
        ui_toast_item *t = &U->toasts[i];
        const char *e = t->text + strlen(t->text);
        float widest;
        float maxw = minf(U->m.toast_w, area.w - 2.0f * margin) - 2.0f * padx - strip;
        int lines = wrap_text(U, f, t->text, e, maxw, NULL, NULL, &widest);
        float w = roundf(widest + 2.0f * padx + strip), h = roundf((float)lines * f->line_h + 2.0f * pady);
        float target = bottom - h;
        /* a card whose top would cross the area's top is not drawn: it and the older ones wait (they still expire on
           time), so cards never climb over what lies above the area (the seed panel) */
        if (target < area.y) { t->placed = false; break; }
        if (!t->placed) { t->y = target; t->placed = true; }
        else t->y += (target - t->y) * minf(1.0f, (float)U->dt * 14.0f);   /* slide when older ones expire */
        bottom = target - gap;
        double age = U->time - t->t0;
        float in = clampf((float)(age / 0.25), 0.0f, 1.0f);
        float out = clampf((float)(((double)t->dur - age) / 0.6), 0.0f, 1.0f);
        float ease = 1.0f - (1.0f - in) * (1.0f - in) * (1.0f - in);
        float a = minf(in, out);
        float x = roundf(right - w + (1.0f - ease) * (w + margin));
        rectf r = rect(x, roundf(t->y), w, h);
        if (U->ntoast_rects < UI_MAX_TOASTS) {                       /* final place (ui_toast_rects: labels avoid it) */
            float *q = U->toast_rects[U->ntoast_rects++];
            q[0] = right - w; q[1] = roundf(target); q[2] = w; q[3] = h;
        }
        /* console card: black, a 1 px white frame, a 3 px strip in the toast's colour (info: white) */
        fill_rect(U, r, col_scale_alpha(UI_COL_PANEL, a));
        stroke_round(U, r, 0.0f, U->m.border, col_scale_alpha(C_BORDER, a));
        fill_rect(U, rect(r.x, r.y, strip, r.h), col_scale_alpha(t->color | 0xFF000000u, a));
        text_ctx tc = { f, r.x + strip + padx, r.y + pady, col_scale_alpha(C_TEXT, a) };
        wrap_text(U, f, t->text, e, maxw, emit_line, &tc, NULL);
    }
    clip_pop_to(U, saved_clip);
    U->cur_layer = saved_layer;
}

/* ============================================================================================ free drawing === */
void ui_draw_rect(ui_ctx *U, float x, float y, float w, float h, uint32_t color)
{
    if (U) shape_box(U, x, y, w, h, 0.0f, color, color, M_FILL, 0.0f);
}

void ui_draw_rect_round(ui_ctx *U, float x, float y, float w, float h, float radius, uint32_t color)
{
    if (U) shape_box(U, x, y, w, h, radius, color, color, M_FILL, 0.0f);
}

void ui_draw_rect_outline(ui_ctx *U, float x, float y, float w, float h, float thickness, uint32_t color)
{
    if (U) shape_box(U, x, y, w, h, 0.0f, color, color, M_STROKE, maxf(thickness, 0.0f));
}

void ui_draw_line(ui_ctx *U, float x0, float y0, float x1, float y1, float thickness, uint32_t color)
{
    if (U) shape_line(U, x0, y0, x1, y1, thickness, color);
}

void ui_draw_circle(ui_ctx *U, float cx, float cy, float r, uint32_t color, bool filled)
{
    if (!U || !(r > 0.0f)) return;
    shape_box(U, cx - r, cy - r, 2.0f * r, 2.0f * r, r, color, color, filled ? M_FILL : M_STROKE, maxf(1.0f, roundf(U->dpi)));
}

/* (x, y) = top-left of the first line box; '\n' starts a new line (ui_font_height apart). */
void ui_draw_text(ui_ctx *U, int font, float x, float y, uint32_t color, const char *utf8)
{
    if (!U || !utf8) return;
    const ui_font *f = font_of(U, font);
    const char *s = utf8, *e = utf8 + strlen(utf8);
    for (;;) {
        draw_line(U, f, x, y, color, s, e);
        const char *nl = memchr(s, '\n', (size_t)(e - s));
        if (!nl) break;
        s = nl + 1;
        y += f->line_h;
    }
}

/* Text with a dark drop shadow, readable over bright scenery (world labels). */
void ui_draw_text_shadow(ui_ctx *U, int font, float x, float y, uint32_t color, const char *utf8)
{
    if (!U || !utf8) return;
    float o = maxf(1.0f, roundf(U->dpi));
    float a = (float)(color >> 24) / 255.0f;
    ui_draw_text(U, font, x + o, y + o, UI_RGBA(0, 0, 0, (int)(200.0f * a)), utf8);
    ui_draw_text(U, font, x, y + o, UI_RGBA(0, 0, 0, (int)(90.0f * a)), utf8);
    ui_draw_text(U, font, x, y, color, utf8);
}

float ui_text_width(ui_ctx *U, int font, const char *utf8)
{
    if (!U || !utf8) return 0.0f;
    const ui_font *f = font_of(U, font);
    const char *s = utf8, *e = utf8 + strlen(utf8);
    float w = 0.0f;
    for (;;) {
        w = maxf(w, line_width(f, s, e));
        const char *nl = memchr(s, '\n', (size_t)(e - s));
        if (!nl) break;
        s = nl + 1;
    }
    return w;
}

float ui_font_height(ui_ctx *U, int font) { return U ? font_of(U, font)->line_h : 0.0f; }

/* ============================================================================================= end frame === */
static void render(ui_ctx *U);

void ui_end_frame(ui_ctx *U)
{
    if (!U || !U->in_frame) return;
    while (U->np > 1) ui_panel_end(U);                              /* forgive a missing ui_panel_end */
    const plat_input *I = U->in;

    /* keyboard focus: lost when its field disappeared or a press landed elsewhere; Tab moves it */
    if (U->focus && !U->focus_seen) U->focus = 0;
    if (U->focus && I->mpressed[0] && !U->focus_claimed) U->focus = 0;
    if (U->tab_req && U->nfocus > 0) {
        int i = -1;
        for (int k = 0; k < U->nfocus; k++) if (U->focus_order[k] == U->focus) { i = k; break; }
        int j = i < 0 ? 0 : (i + U->tab_req + U->nfocus) % U->nfocus;
        U->focus = U->focus_order[j];
        U->ed.id = 0;
        U->ed.select_all_on_init = true;
    }
    if (U->active && !U->active_seen) U->active = 0;
    if (U->popup_id && !U->popup_seen) U->popup_id = 0;
    U->popup_r_prev = U->popup_r_cur;
    U->popup_anchor_prev = U->popup_anchor_cur;

    /* tooltip timer: restarts whenever the hovered item changes */
    if (U->tip_cur != U->tip_id) { U->tip_id = U->tip_cur; U->tip_t0 = U->time; }
    if (U->tip_have) draw_tooltip(U);
    draw_toasts(U);

    if (!I->mbtn[0] && !I->mbtn[1] && !I->mbtn[2]) U->owner = OWNER_NONE;
    U->wheel_owner_prev = U->wheel_owner_cur;
    U->over_ui = region_pick(U, U->reg_cur, U->nreg_cur, U->modal_cur) != ID_ROOT;
    if (U->cursor_want != U->cursor_set) {
        plat_set_cursor(U->cursor_want);
        U->cursor_set = U->cursor_want;
    }
    render(U);
    U->in_frame = false;
}

/* ==================================================================================================== GL === */
static const char *const UI_VS =
    "#version 430 core\n"
    "layout(location = 0) in vec2 a_pos;\n"
    "layout(location = 1) in vec2 a_uv;\n"
    "layout(location = 2) in vec4 a_col;\n"
    "layout(location = 3) in vec4 a_par;\n"
    "layout(location = 4) in float a_mode;\n"
    "uniform vec2 u_screen;\n"
    "uniform float u_flip;\n"
    "out vec2 v_uv;\n"
    "out vec4 v_col;\n"
    "out vec4 v_par;\n"
    "flat out int v_mode;\n"
    "void main() {\n"
    "    vec2 ndc = vec2(a_pos.x / u_screen.x * 2.0 - 1.0, (1.0 - a_pos.y / u_screen.y * 2.0) * u_flip);\n"
    "    gl_Position = vec4(ndc, 0.5, 1.0);\n"
    "    v_uv = a_uv;\n"
    "    v_col = a_col.zyxw;\n"              /* UI_RGBA 0xAARRGGBB is stored as the bytes B G R A */
    "    v_par = a_par;\n"
    "    v_mode = int(a_mode + 0.5);\n"
    "}\n";

static const char *const UI_FS =
    "#version 430 core\n"
    "in vec2 v_uv;\n"
    "in vec4 v_col;\n"
    "in vec4 v_par;\n"
    "flat in int v_mode;\n"
    "layout(binding = 0) uniform sampler2D u_atlas;\n"
    "out vec4 o_col;\n"
    /* signed distance from p to a box of half size b with corner radius r (negative inside) */
    "float sd_box(vec2 p, vec2 b, float r) {\n"
    "    vec2 q = abs(p) - b + vec2(r);\n"
    "    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;\n"
    "}\n"
    "void main() {\n"
    "    float a;\n"
    "    if (v_mode == 0) {\n"
    "        a = texture(u_atlas, v_uv).r;\n"                                    /* glyph coverage */
    "    } else {\n"
    "        float d = sd_box(v_uv, v_par.xy, v_par.z);\n"
    "        if (v_mode == 1) a = clamp(0.5 - d, 0.0, 1.0);\n"                    /* fill, 1 px AA */
    "        else if (v_mode == 2) a = clamp(0.5 - d, 0.0, 1.0) - clamp(0.5 - d - v_par.w, 0.0, 1.0);\n"  /* inner stroke */
    "        else { float s = max(v_par.w, 1.0); a = 1.0 - smoothstep(-s, s, d); }\n"  /* soft shadow / glow */
    "    }\n"
    "    float alpha = v_col.a * a;\n"
    "    o_col = vec4(v_col.rgb * alpha, alpha);\n"                                /* premultiplied */
    "}\n";

static GLuint compile_shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    if (!s) return 0;
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, (GLsizei)sizeof log, NULL, log);
        fprintf(stderr, "[ui] shader compile failed:\n%s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

/* Index buffer of quads (0 1 2, 0 2 3); our VAO must be bound (the element binding is VAO state). */
static bool ibo_ensure(ui_ctx *U, uint32_t quads)
{
    if (quads <= U->ibo_quads) return true;
    uint32_t n = U->ibo_quads ? U->ibo_quads : 16384u;
    while (n < quads) n *= 2;
    uint32_t *idx = (uint32_t *)malloc((size_t)n * 6u * sizeof(uint32_t));
    if (!idx) return false;
    for (uint32_t q = 0; q < n; q++) {
        uint32_t v = q * 4u, *o = idx + (size_t)q * 6u;
        o[0] = v; o[1] = v + 1; o[2] = v + 2; o[3] = v; o[4] = v + 2; o[5] = v + 3;
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, U->ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)((size_t)n * 6u * sizeof(uint32_t)), idx, GL_STATIC_DRAW);
    free(idx);
    if (U->ibo_quads) U->allocs++;
    U->ibo_quads = n;
    return true;
}

/* Streaming vertex buffer with room for `bytes` per frame: a persistently mapped ring of UI_RING regions
 * (GL 4.4) or one buffer orphaned every frame. Binds GL_ARRAY_BUFFER (callers restore it). */
static bool vbo_ensure(ui_ctx *U, size_t bytes)
{
    if (U->vbo && bytes <= U->vbo_region) return true;
    size_t want = U->vbo_region ? U->vbo_region : ((size_t)1 << 20);
    while (want < bytes) want *= 2;
    for (int i = 0; i < UI_RING; i++)
        if (U->fence[i]) { glDeleteSync(U->fence[i]); U->fence[i] = NULL; }
    if (U->vbo) {
        glDeleteBuffers(1, &U->vbo);                                 /* also unmaps; in-flight draws keep it alive */
        U->vbo = 0;
        U->mapped = NULL;
        U->allocs++;
    }
    glGenBuffers(1, &U->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, U->vbo);
    if (U->persistent) {
        const GLbitfield fl = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        glBufferStorage(GL_ARRAY_BUFFER, (GLsizeiptr)(want * UI_RING), NULL, fl);
        U->mapped = (uint8_t *)glMapBufferRange(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(want * UI_RING), fl);
        if (!U->mapped) {                                            /* fall back to orphaning */
            glDeleteBuffers(1, &U->vbo);
            glGenBuffers(1, &U->vbo);
            glBindBuffer(GL_ARRAY_BUFFER, U->vbo);
            U->persistent = false;
        }
    }
    if (!U->persistent) glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)want, NULL, GL_STREAM_DRAW);
    U->vbo_region = want;
    U->region = 0;
    return U->vbo != 0;
}

static bool gl_init(ui_ctx *U)
{
    U->persistent = glBufferStorage && glMapBufferRange && glFenceSync && glClientWaitSync && glDeleteSync &&
                    gl_version_at_least(4, 4);
    const char *orphan = getenv("MGFE_UI_ORPHAN");                   /* =1 forces the GL 4.3 orphaning path */
    if (orphan && orphan[0] == '1') U->persistent = false;
    GLuint vs = compile_shader(GL_VERTEX_SHADER, UI_VS), fs = compile_shader(GL_FRAGMENT_SHADER, UI_FS);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    U->prog = glCreateProgram();
    glAttachShader(U->prog, vs);
    glAttachShader(U->prog, fs);
    glLinkProgram(U->prog);
    glDetachShader(U->prog, vs);
    glDetachShader(U->prog, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(U->prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(U->prog, (GLsizei)sizeof log, NULL, log);
        fprintf(stderr, "[ui] shader link failed:\n%s\n", log);
        return false;
    }
    U->loc_screen = glGetUniformLocation(U->prog, "u_screen");
    U->loc_flip = glGetUniformLocation(U->prog, "u_flip");

    /* bindings touched below are restored at the end */
    GLint prev_vao = 0, prev_abuf = 0, prev_tex = 0, prev_pbo = 0, align = 4, row = 0, skip_px = 0, skip_rows = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_abuf);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &prev_pbo);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skip_px);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skip_rows);

    glGenVertexArrays(1, &U->vao);
    glBindVertexArray(U->vao);
    for (GLuint a = 0; a < 5; a++) {
        glEnableVertexAttribArray(a);
        glVertexAttribBinding(a, 0);
    }
    glVertexAttribFormat(0, 2, GL_FLOAT, GL_FALSE, (GLuint)offsetof(ui_vtx, x));
    glVertexAttribFormat(1, 2, GL_FLOAT, GL_FALSE, (GLuint)offsetof(ui_vtx, u));
    glVertexAttribFormat(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, (GLuint)offsetof(ui_vtx, col));
    glVertexAttribFormat(3, 4, GL_FLOAT, GL_FALSE, (GLuint)offsetof(ui_vtx, p));
    glVertexAttribFormat(4, 1, GL_FLOAT, GL_FALSE, (GLuint)offsetof(ui_vtx, mode));
    glGenBuffers(1, &U->ibo);
    bool okb = ibo_ensure(U, 16384u) && vbo_ensure(U, (size_t)1 << 20);

    glGenTextures(1, &U->tex);
    glBindTexture(GL_TEXTURE_2D, U->tex);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, U->fs.aw, U->fs.ah, 0, GL_RED, GL_UNSIGNED_BYTE, U->fs.atlas);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    U->inv_aw = 1.0f / (float)U->fs.aw;
    U->inv_ah = 1.0f / (float)U->fs.ah;

    glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, skip_px);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, skip_rows);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)prev_pbo);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    glBindVertexArray((GLuint)prev_vao);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev_abuf);
    return okb;
}

typedef struct {
    GLint prog, vao, abuf, atex, tex0, samp0, vp[4], sc[4], bsrc_rgb, bdst_rgb, bsrc_a, bdst_a, beq_rgb, beq_a;
    GLboolean blend, depth, scissor, cull, stencil, srgb;
} gl_saved;

static void gl_save(gl_saved *S)
{
    glGetIntegerv(GL_CURRENT_PROGRAM, &S->prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &S->vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &S->abuf);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &S->atex);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &S->tex0);
    glGetIntegerv(GL_SAMPLER_BINDING, &S->samp0);
    glGetIntegerv(GL_VIEWPORT, S->vp);
    glGetIntegerv(GL_SCISSOR_BOX, S->sc);
    glGetIntegerv(GL_BLEND_SRC_RGB, &S->bsrc_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &S->bdst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &S->bsrc_a);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &S->bdst_a);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &S->beq_rgb);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &S->beq_a);
    S->blend = glIsEnabled(GL_BLEND);
    S->depth = glIsEnabled(GL_DEPTH_TEST);
    S->scissor = glIsEnabled(GL_SCISSOR_TEST);
    S->cull = glIsEnabled(GL_CULL_FACE);
    S->stencil = glIsEnabled(GL_STENCIL_TEST);
    S->srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
}

/* the state the host promised (ui_set_gl_defaults): what render() restores without reading anything back */
static void gl_defaults(const ui_ctx *U, gl_saved *S)
{
    memset(S, 0, sizeof *S);
    S->atex = GL_TEXTURE0;
    S->vp[2] = S->sc[2] = U->W;
    S->vp[3] = S->sc[3] = U->H;
    S->bsrc_rgb = S->bsrc_a = GL_ONE;
    S->bdst_rgb = S->bdst_a = GL_ZERO;
    S->beq_rgb = S->beq_a = GL_FUNC_ADD;
}

void ui_set_gl_defaults(ui_ctx *U, bool host_leaves_defaults)
{
    if (U) U->gl_defaults = host_leaves_defaults;
}

static void gl_enable(GLenum cap, GLboolean on) { if (on) glEnable(cap); else glDisable(cap); }

static void gl_restore(const gl_saved *S)
{
    glUseProgram((GLuint)S->prog);
    glBindVertexArray((GLuint)S->vao);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)S->abuf);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, (GLuint)S->tex0);
    glBindSampler(0, (GLuint)S->samp0);
    glActiveTexture((GLenum)S->atex);
    glViewport(S->vp[0], S->vp[1], S->vp[2], S->vp[3]);
    glScissor(S->sc[0], S->sc[1], S->sc[2], S->sc[3]);
    glBlendFuncSeparate((GLenum)S->bsrc_rgb, (GLenum)S->bdst_rgb, (GLenum)S->bsrc_a, (GLenum)S->bdst_a);
    glBlendEquationSeparate((GLenum)S->beq_rgb, (GLenum)S->beq_a);
    gl_enable(GL_BLEND, S->blend);
    gl_enable(GL_DEPTH_TEST, S->depth);
    gl_enable(GL_SCISSOR_TEST, S->scissor);
    gl_enable(GL_CULL_FACE, S->cull);
    gl_enable(GL_STENCIL_TEST, S->stencil);
    gl_enable(GL_FRAMEBUFFER_SRGB, S->srgb);
}

static void render(ui_ctx *U)
{
    U->draws = 0;
    U->quads_drawn = 0;
    if (!U->gl_ok) return;
    uint32_t total = 0, maxcmd = 0;
    for (int l = 0; l < L_COUNT; l++) {
        total += U->layer[l].nq;
        for (uint32_t c = 0; c < U->layer[l].ncmd; c++)
            if (U->layer[l].cmd[c].count > maxcmd) maxcmd = U->layer[l].cmd[c].count;
    }
    if (!total) return;
    size_t bytes = (size_t)total * 4u * sizeof(ui_vtx);
    gl_saved S;
    if (U->gl_defaults) gl_defaults(U, &S);
    else gl_save(&S);
    glBindVertexArray(U->vao);
    if (!ibo_ensure(U, maxcmd) || !vbo_ensure(U, bytes)) { gl_restore(&S); return; }

    /* upload all layers back to back */
    size_t base = 0;
    if (U->persistent) {
        U->region = (U->region + 1) % UI_RING;
        if (U->fence[U->region]) {                                   /* that region was drawn UI_RING frames ago */
            glClientWaitSync(U->fence[U->region], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
            glDeleteSync(U->fence[U->region]);
            U->fence[U->region] = NULL;
        }
        base = (size_t)U->region * U->vbo_region;
        uint8_t *dst = U->mapped + base;
        for (int l = 0; l < L_COUNT; l++) {
            size_t n = (size_t)U->layer[l].nq * 4u * sizeof(ui_vtx);
            if (n) { memcpy(dst, U->layer[l].v, n); dst += n; }
        }
    } else {
        glBindBuffer(GL_ARRAY_BUFFER, U->vbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)U->vbo_region, NULL, GL_STREAM_DRAW);   /* orphan */
        size_t off = 0;
        for (int l = 0; l < L_COUNT; l++) {
            size_t n = (size_t)U->layer[l].nq * 4u * sizeof(ui_vtx);
            if (n) { glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)off, (GLsizeiptr)n, U->layer[l].v); off += n; }
        }
    }

    /* state */
    float flip = 1.0f;
    if (glClipControl && !U->gl_defaults) {               /* the defaults promise the lower-left origin */
        GLint origin = 0;
        glGetIntegerv(GL_CLIP_ORIGIN, &origin);
        if (origin == GL_UPPER_LEFT) flip = -1.0f;
    }
    glViewport(0, 0, U->W, U->H);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glEnable(GL_SCISSOR_TEST);
    glUseProgram(U->prog);
    glUniform2f(U->loc_screen, (float)U->W, (float)U->H);
    glUniform1f(U->loc_flip, flip);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, U->tex);
    glBindSampler(0, 0);
    glBindVertexBuffer(0, U->vbo, (GLintptr)base, (GLsizei)sizeof(ui_vtx));

    uint32_t qbase = 0;
    for (int l = 0; l < L_COUNT; l++) {
        const ui_layer *L = &U->layer[l];
        for (uint32_t c = 0; c < L->ncmd; c++) {
            const ui_cmd *C = &L->cmd[c];
            int w = C->clip.x1 - C->clip.x0, h = C->clip.y1 - C->clip.y0;
            if (!C->count || w <= 0 || h <= 0) continue;
            glScissor(C->clip.x0, flip > 0.0f ? U->H - C->clip.y1 : C->clip.y0, w, h);
            glDrawElementsBaseVertex(GL_TRIANGLES, (GLsizei)(C->count * 6u), GL_UNSIGNED_INT, (const void *)0,
                                     (GLint)((qbase + C->first) * 4u));
            U->draws++;
        }
        qbase += L->nq;
    }
    U->quads_drawn = total;
    if (U->persistent) U->fence[U->region] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    gl_restore(&S);
}

/* ============================================================================================ lifetime === */
static void metrics_init(ui_ctx *U)
{
    const float s = U->dpi;
    const ui_font *fu = &U->fs.f[UI_FONT_UI], *fl = &U->fs.f[UI_FONT_LABEL], *fb = &U->fs.f[UI_FONT_BIG];
    ui_metrics *m = &U->m;
    m->pad = roundf(10.0f * s);
    m->sx = roundf(8.0f * s);
    m->sy = roundf(6.0f * s);
    m->row_h = maxf(roundf(26.0f * s), fu->line_h + roundf(7.0f * s));
    m->title_h = maxf(roundf(32.0f * s), fl->line_h + roundf(12.0f * s));
    m->radius = 0.0f;                    /* console theme: square corners, no shadows */
    m->radius_s = 0.0f;
    m->border = maxf(1.0f, roundf(s));   /* 1 px at 96 dpi, 2 px at 144 dpi */
    m->sb_w = roundf(6.0f * s);
    m->thumb_min = roundf(24.0f * s);
    m->check = roundf(14.0f * s);
    m->list_row_h = fu->line_h + roundf(4.0f * s);
    m->big_h = fb->line_h + roundf(24.0f * s);
    m->prog_h = maxf(roundf(20.0f * s), U->fs.f[UI_FONT_SMALL].line_h + roundf(4.0f * s));
    m->wheel = roundf(3.0f * m->list_row_h);
    m->tip_max_w = roundf(380.0f * s);
    m->toast_w = roundf(440.0f * s);
    m->shadow = 0.0f;
}

ui_ctx *ui_create(float dpi_scale)
{
    ui_ctx *U = (ui_ctx *)calloc(1, sizeof *U);
    if (!U) return NULL;
    U->dpi = (dpi_scale > 0.25f && dpi_scale < 8.0f) ? dpi_scale : 1.0f;
    GLint max_tex = 4096;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
    if (!ui_fonts_build(&U->fs, U->dpi, (int)max_tex)) {
        fprintf(stderr, "[ui] font rasterisation failed\n");
        free(U);
        return NULL;
    }
    metrics_init(U);
    U->fmt_cap = 4096;
    U->fmt = (char *)malloc(U->fmt_cap);
    U->clipb_cap = 65536;
    U->clipb = (char *)malloc(U->clipb_cap);
    static const uint32_t initial[L_COUNT + 1] = { 2048, 16384, 2048, 1024, 512, 512, 64 };   /* ... toast, tooltip, scratch */
    bool ok = U->fmt && U->clipb && store_alloc(U, UI_STORE_MIN);
    for (int i = 0; i <= L_COUNT && ok; i++) {
        void *v = NULL, *c = NULL;
        uint32_t capq = 0, capc = 0;
        ok = grow(&v, &capq, sizeof(ui_vtx) * 4, initial[i], U) && grow(&c, &capc, sizeof(ui_cmd), 64, U);
        U->layer[i].v = (ui_vtx *)v;
        U->layer[i].capq = capq;
        U->layer[i].cmd = (ui_cmd *)c;
        U->layer[i].capcmd = capc;
    }
    if (ok) ok = gl_init(U);
    if (!ok) {
        ui_destroy(U);
        return NULL;
    }
    U->gl_ok = true;
    free(U->fs.atlas);                                               /* the texture holds it now */
    U->fs.atlas = NULL;
    U->allocs = 0;
    return U;
}

void ui_destroy(ui_ctx *U)
{
    if (!U) return;
    for (int i = 0; i < UI_RING; i++) if (U->fence[i]) glDeleteSync(U->fence[i]);
    if (U->vbo) glDeleteBuffers(1, &U->vbo);
    if (U->ibo) glDeleteBuffers(1, &U->ibo);
    if (U->vao) glDeleteVertexArrays(1, &U->vao);
    if (U->tex) glDeleteTextures(1, &U->tex);
    if (U->prog) glDeleteProgram(U->prog);
    for (int i = 0; i <= L_COUNT; i++) { free(U->layer[i].v); free(U->layer[i].cmd); }
    free(U->store);
    free(U->fmt);
    free(U->clipb);
    ui_fonts_free(&U->fs);
    free(U);
}

/* ---- test hooks (not part of ui.h; used by build\scratch_ui tests) ---- */
void ui__debug_last_rect(const ui_ctx *U, float out[4]);
void ui__debug_stats(const ui_ctx *U, uint32_t *quads, uint32_t *draws, uint32_t *allocs, double *font_ms);

void ui__debug_last_rect(const ui_ctx *U, float out[4])
{
    out[0] = U->last_r.x; out[1] = U->last_r.y; out[2] = U->last_r.w; out[3] = U->last_r.h;
}

void ui__debug_stats(const ui_ctx *U, uint32_t *quads, uint32_t *draws, uint32_t *allocs, double *font_ms)
{
    if (quads) *quads = U->quads_drawn;
    if (draws) *draws = U->draws;
    if (allocs) *allocs = U->allocs;
    if (font_ms) *font_ms = U->fs.build_ms;
}
