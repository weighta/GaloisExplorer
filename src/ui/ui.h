/* ui.h - immediate-mode user interface rendered with OpenGL 4.3 core, fonts rasterised with GDI at start-up.
 * No third-party libraries. Draws into whatever framebuffer is bound (render.h: the final target). */
#ifndef UI_H
#define UI_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "platform.h"

typedef struct ui_ctx ui_ctx;

enum { UI_FONT_UI = 0,      /* Consolas 15 px: panels, buttons (console theme) */
       UI_FONT_SMALL,       /* Consolas 13 px */
       UI_FONT_MONO,        /* Consolas 15 px: matrices, streams (monospace cell even for fallback glyphs) */
       UI_FONT_TITLE,       /* Consolas 36 px, wide letter spacing: title screen */
       UI_FONT_LABEL,       /* Consolas bold 14 px: titles, headings, world labels */
       UI_FONT_COUNT };
/* Glyph coverage of every font: ASCII, Latin-1, Greek, ⊕ · × ≤ ≥ ≠ ∞ √ ∑ → ← ↑ ↓ • …, super/subscript digits,
 * and the runic block U+16A0..U+16F8 (falls back to Lucida Console, Segoe UI Symbol/Historic for missing glyphs). */

/* Console theme (black panels, white text and 1 px white frames, square corners; colour only where it means
 * something: outcomes, warnings, errors, word hits). The 3D scene keeps its own colours (render.c pins them). */
#define UI_RGBA(r, g, b, a) ((uint32_t)(((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b)))
#define UI_COL_TEXT     UI_RGBA(255, 255, 255, 255)   /* all text and numbers */
#define UI_COL_DIM      UI_RGBA(160, 160, 160, 255)   /* captions, keys, hints, indices, zero entries */
#define UI_COL_ACCENT   UI_RGBA(255, 255, 255, 255)   /* active toggles, links, primary buttons, progress fill */
#define UI_COL_DISABLED UI_RGBA(96, 96, 96, 255)      /* disabled labels */
#define UI_COL_PANEL    UI_RGBA(0, 0, 0, 255)         /* panel, dialog, popup, tooltip, toast, hover card, field fill */
#define UI_COL_LINE     UI_RGBA(255, 255, 255, 255)   /* frames; hovered widget frame; focused field (2 px); brackets */
#define UI_COL_LINE_DIM UI_RGBA(140, 140, 140, 255)   /* idle frames of fields, buttons, combos, lists */
#define UI_COL_RULE     UI_RGBA(70, 70, 70, 255)      /* heading rules, separators, card outlines */
#define UI_COL_HOVER_BG UI_RGBA(38, 38, 38, 255)      /* hovered row, item, button, tab */
#define UI_COL_SEL_BG   UI_RGBA(56, 56, 56, 255)      /* selected list row (+ 2 px white bar at its left) */
#define UI_COL_TEXT_SEL UI_RGBA(85, 85, 85, 255)      /* selected text in fields */
#define UI_COL_INK      UI_RGBA(0, 0, 0, 255)         /* text on white (inverse) fills */
#define UI_COL_GOLD     UI_RGBA(255, 205, 90, 255)
#define UI_COL_RING     UI_RGBA(150, 210, 255, 255)
#define UI_COL_BLOCKED  UI_RGBA(255, 140, 90, 255)
#define UI_COL_CAPPED   UI_RGBA(190, 150, 255, 255)
#define UI_COL_WARN     UI_RGBA(255, 190, 70, 255)
#define UI_COL_BAD      UI_RGBA(255, 90, 90, 255)
#define UI_COL_GOOD     UI_RGBA(120, 230, 150, 255)

ui_ctx *ui_create(float dpi_scale);
void    ui_destroy(ui_ctx *U);
void    ui_begin_frame(ui_ctx *U, int width, int height, const plat_input *in, double dt);
void    ui_end_frame(ui_ctx *U);            /* renders everything queued this frame, toasts last */
bool    ui_wants_mouse(const ui_ctx *U);    /* pointer over UI or a UI drag/scroll in progress */
bool    ui_wants_keyboard(const ui_ctx *U); /* a text field has keyboard focus */

/* ---- panels (console panels: opaque black, 1 px white frame) ---- */
enum { UI_PANEL_NO_TITLE = 1, UI_PANEL_SCROLL = 2, UI_PANEL_NO_BG = 4, UI_PANEL_MOVABLE = 8, UI_PANEL_CLOSABLE = 16 };
/* Position is in/out (movable panels update it). Returns false when collapsed/closed (then do not call ui_panel_end). */
bool ui_panel_begin(ui_ctx *U, const char *id, float *x, float *y, float w, float h, const char *title,
                    uint32_t flags, bool *open);
void ui_panel_end(ui_ctx *U);

/* ---- layout inside a panel: rows flow top to bottom ---- */
/* widths: NULL = equal split; a positive value = pixels; a negative value = fraction of the remaining width */
void ui_layout_row(ui_ctx *U, int columns, const float *widths, float height /* 0 = default */);
void ui_spacing(ui_ctx *U, float px);
void ui_separator(ui_ctx *U);
void ui_reserve(ui_ctx *U, float height, float *x, float *y, float *w);  /* custom drawing area in the flow */

/* ---- widgets ---- */
void ui_text(ui_ctx *U, const char *fmt, ...);                               /* word-wrapped */
void ui_text_ex(ui_ctx *U, int font, uint32_t color, const char *fmt, ...);
void ui_heading(ui_ctx *U, const char *fmt, ...);
bool ui_button(ui_ctx *U, const char *label);
bool ui_button_ex(ui_ctx *U, const char *label, uint32_t color, bool enabled);
bool ui_checkbox(ui_ctx *U, const char *label, bool *v);
bool ui_radio(ui_ctx *U, const char *label, int *v, int value);
bool ui_slider_float(ui_ctx *U, const char *label, float *v, float lo, float hi, const char *fmt);
bool ui_slider_int(ui_ctx *U, const char *label, int *v, int lo, int hi);
bool ui_combo(ui_ctx *U, const char *label, int *current, const char *const *items, int count);
/* UI_INPUT_WARN / UI_INPUT_BAD: the frame in the warning / error colour (2 px while focused): a draft field */
enum { UI_INPUT_ENTER_RETURNS = 1, UI_INPUT_MONO = 2, UI_INPUT_NUMERIC = 4, UI_INPUT_AUTOFOCUS = 8, UI_INPUT_BIG = 16,
       UI_INPUT_WARN = 32, UI_INPUT_BAD = 64 };
/* Single-line UTF-8 text field (cursor, selection, Ctrl+A/C/V/X, Home/End). Returns true when the text
 * changed, or (with UI_INPUT_ENTER_RETURNS) only when Enter is pressed. */
bool ui_input_text(ui_ctx *U, const char *id, char *buf, size_t cap, uint32_t flags);
/* events of one frame of a text field (ui_input_text_ev): CHANGED the text changed; ENTER Enter pressed while focused;
 * ESCAPE Esc pressed while focused (the field gave up the focus, the key is consumed); FOCUS the field took the focus
 * this frame; BLUR it had the focus last frame and lost it since, not by Esc (a click elsewhere, ui_focus_clear);
 * FOCUSED it has the focus now */
enum { UI_EV_CHANGED = 1, UI_EV_ENTER = 2, UI_EV_ESCAPE = 4, UI_EV_FOCUS = 8, UI_EV_BLUR = 16, UI_EV_FOCUSED = 32 };
/* ui_input_text with this frame's events in *events (may be NULL). Returns true when the text changed. */
bool ui_input_text_ev(ui_ctx *U, const char *id, char *buf, size_t cap, uint32_t flags, uint32_t *events);
/* The text field whose label ends in "##" + suffix (compared with strcmp; at most 31 characters) takes the focus when it
 * is drawn within the next 2 frames, in any panel, caret at the end. ui_wants_keyboard is true while the request is
 * pending (so a key typed right after it never reaches the camera). ui_focus_request(ui, "row") matches
 * "Type a row…##row". */
void ui_focus_request(ui_ctx *U, const char *suffix);
void ui_focus_clear(ui_ctx *U);              /* no field has the focus from now on (a pending request is dropped) */
bool ui_tabs(ui_ctx *U, const char *id, const char *const *names, int count, int *current);
bool ui_collapsing(ui_ctx *U, const char *label, bool default_open);
void ui_progress(ui_ctx *U, float v01, const char *text);
/* Virtualised list: draws only visible rows (works for 200,000 rows). Returns the clicked row or -1. */
typedef void (*ui_row_fn)(void *user, ui_ctx *U, uint32_t row, float x, float y, float w, float h,
                          bool hovered, bool selected);
int  ui_list(ui_ctx *U, const char *id, uint32_t rows, float row_h, float height, uint32_t selected,
             ui_row_fn draw, void *user);
/* scroll a ui_list so that `row` is visible (call before ui_list in the same frame) */
void ui_list_scroll_to(ui_ctx *U, const char *id, uint32_t row);
void ui_tooltip(ui_ctx *U, const char *fmt, ...);   /* attaches to the previous widget when hovered */
bool ui_last_hovered(const ui_ctx *U);
bool ui_last_clicked(const ui_ctx *U);

/* ---- free drawing in screen pixels (top-left origin) ---- */
void  ui_draw_rect(ui_ctx *U, float x, float y, float w, float h, uint32_t color);
void  ui_draw_rect_round(ui_ctx *U, float x, float y, float w, float h, float radius, uint32_t color);
void  ui_draw_rect_outline(ui_ctx *U, float x, float y, float w, float h, float thickness, uint32_t color);
void  ui_draw_line(ui_ctx *U, float x0, float y0, float x1, float y1, float thickness, uint32_t color);
void  ui_draw_circle(ui_ctx *U, float cx, float cy, float r, uint32_t color, bool filled);
void  ui_draw_text(ui_ctx *U, int font, float x, float y, uint32_t color, const char *utf8);
void  ui_draw_text_shadow(ui_ctx *U, int font, float x, float y, uint32_t color, const char *utf8);
float ui_text_width(ui_ctx *U, int font, const char *utf8);
float ui_font_height(ui_ctx *U, int font);

/* ---- overlays ---- */
bool ui_modal_begin(ui_ctx *U, const char *id, const char *title, float w, float h);  /* dims the screen */
void ui_modal_end(ui_ctx *U);
void ui_toast(ui_ctx *U, const char *utf8, uint32_t color, float seconds);            /* stacked, bottom-right */

/* ---- queries and placement (added by the integration pass; additive) ---- */
/* The rectangle the toasts stack in (bottom-right corner, newest at the bottom, stacking upward). ui_begin_frame resets
 * it to the window; call it every frame in between to keep toasts off side panels. A card whose top would cross the
 * rectangle's top is not drawn (it waits for the newer ones to expire; it still expires on time). A rectangle narrower
 * than 240 px or lower than 60 px (dpi 1) is ignored. */
void ui_set_toast_area(ui_ctx *U, float x, float y, float w, float h);
/* true while a text field has the keyboard focus, so typed keys belong to it (ui_wants_keyboard is also true while
 * a modal or a combo list is open, where single-letter shortcuts may still apply) */
bool ui_text_focused(const ui_ctx *U);
/* Screen rectangles {x, y, w, h} of the panels, dialogs and combo lists drawn in the previous frame (between
 * ui_begin_frame and ui_end_frame; afterwards: the frame just ended). Returns the count written, at most max. */
int  ui_covered_rects(const ui_ctx *U, float (*out)[4], int max);
/* ui_draw_* calls between these two go to the topmost layer (with the tooltips, above panels and toasts): for
 * pointer-attached overlays such as a hover card. Not nestable; call both in the same frame. */
void ui_overlay_begin(ui_ctx *U);
void ui_overlay_end(ui_ctx *U);

/* ---- toasts with a context (added by the polish pass; additive) ---- */
/* A toast that belongs to a context (e.g. one solar system): tag != 0. ui_toast is ui_toast_tagged(..., 0). */
void ui_toast_tagged(ui_ctx *U, const char *utf8, uint32_t color, float seconds, uint32_t tag);
/* Fade out (within 0.35 s) every tagged toast whose tag differs from keep_tag (keep_tag 0: every tagged toast), and
 * the untagged ones too when untagged_too. */
void ui_toast_expire(ui_ctx *U, uint32_t keep_tag, bool untagged_too);
/* (layout switch; additive) fade out (within 0.35 s) only the toasts with exactly this tag (tag != 0): a new toast of
 * the same kind replaces the last one instead of stacking on it */
void ui_toast_expire_tag(ui_ctx *U, uint32_t tag);
/* UI_TOAST_TICKER: one line per toast at the bottom of the toast area, newest at the bottom (narrow views);
 * ui_begin_frame resets to cards */
enum { UI_TOAST_CARDS = 0, UI_TOAST_TICKER = 1 };
void ui_set_toast_style(ui_ctx *U, int style);
/* Screen rectangles {x, y, w, h} of the toasts drawn by the last ui_end_frame (final, not sliding, positions). */
int  ui_toast_rects(const ui_ctx *U, float (*out)[4], int max);

/* ---- (label polish; additive) ---- */
/* ui_list with options: UI_LIST_NO_ZEBRA leaves the row background to the draw callback (rows that are lines of a
 * larger block stripe per block, not per line). ui_list is ui_list_ex(..., 0). */
enum { UI_LIST_NO_ZEBRA = 1 };
int  ui_list_ex(ui_ctx *U, const char *id, uint32_t rows, float row_h, float height, uint32_t selected,
                ui_row_fn draw, void *user, uint32_t flags);
/* A dialog whose action row stays visible: the content scrolls above a footer band of footer_h px (physical) pinned to
 * the bottom edge. After the content call ui_modal_footer, then the footer widgets, then ui_modal_end. A fixed height
 * h > 0 is required (footer_h is ignored for an automatic height). */
bool ui_modal_begin_footer(ui_ctx *U, const char *id, const char *title, float w, float h, float footer_h);
void ui_modal_footer(ui_ctx *U);

/* ---- (polish-c, crit-perf-07; additive) ---- */
/* The host promises the GL state at every ui_end_frame: program 0, vertex array 0, array buffer 0, texture unit 0
 * active with no 2D texture and no sampler, viewport (0, 0, W, H), blend / depth / scissor / cull / stencil / sRGB off,
 * clip origin lower left (a DSA renderer that ends its passes there). The UI then reads no GL state back - every
 * glGet* / glIsEnabled waits for the driver's thread, which took 10-48 ms per frame while compute threads kept every
 * core busy - and leaves exactly that state behind. Off by default (the UI saves and restores whatever it finds). */
void ui_set_gl_defaults(ui_ctx *U, bool host_leaves_defaults);

#endif
