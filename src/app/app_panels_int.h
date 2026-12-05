/* app_panels_int.h - PRIVATE to the app-panels files (app_panels*.c): helpers and state shared by the panels.
 * Owner: app-panels. Not part of app.h (the panels keep their widget state in static variables, app.h is unchanged).
 *
 *   app_panels.c            helpers below, panels_title, panels_hud, panels_labels, panels_help
 *   app_panels_left.c       panels_left: galaxy browser, solar system list, galaxy insights
 *   app_panels_inspect.c    panels_inspector: Overview, Planet, Math tabs (+ tab frame, subject resolution)
 *   app_panels_streams.c    panels_inspector parts: Streams, Words and Export tabs
 *   app_panels_dialogs.c    panels_search, panels_settings, panels_modals (heavy-galaxy estimate, add field)
 *   app_panels_seed.c       the seed panel at the top left (row editor + seed disclosure), the title's seed preview
 *
 * Conventions: every size is in physical pixels (layout constants are multiplied by A->dpi); all text is UTF-8 with
 * glyphs from the UI font coverage (ui_font / font_gdi.c); no heap allocation per frame (caches allocate only when
 * their key - solar system, version, selection - changes). Math values (field elements, matrix entries, codes) follow
 * the one number-format setting (A->U.set.numfmt: decimal by default, hex, polynomial), formatted like tools/mgfe_cli.c
 * with the same --fmt; counts carry thousands separators ("6,635"), math values never do ("70000"). */
#ifndef APP_PANELS_INT_H
#define APP_PANELS_INT_H

#include "app.h"
#include "mat.h"

#include <stdarg.h>

#define PN_NONE UINT32_MAX

/* ---- colours (APP.md 3, SPEC 10; the console theme: cards are outlines, no fills) ---- */
#define PN_COL_NOTCOMP   UI_RGBA(140, 150, 170, 255)  /* not computed (grey, the 3D star's colour) */
#define PN_COL_CARD      UI_RGBA(0, 0, 0, 0)          /* no card fill */
#define PN_COL_CARD_LINE UI_COL_RULE                  /* card outlines */
#define PN_COL_HIT_BG    UI_RGBA(255, 205, 90, 46)    /* gold background behind word-hit letters */
#define PN_COL_SEL_BG    UI_RGBA(255, 205, 90, 110)   /* the selected word hit */

/* ---- screen layout shared by the HUD, the left panel and the inspector ---- */
typedef struct {
    float s;                    /* dpi scale */
    float W, H;
    float m;                    /* outer margin */
    float row_h;                /* ui row height (ui.c metrics) */
    float pad;                  /* ui panel padding */
    float bar_h;                /* top bar height (breadcrumb / toggles) */
    float top;                  /* y where the side panels start */
    float bottom;               /* y where the side panels end (status row below) */
    float left_x, left_w;
    float insp_x, insp_w;
    float hud_dy;               /* explosion reveal: the top bar slides in from above (0 once revealed) */
} pn_layout;
void pn_layout_get(const app *A, pn_layout *L);

/* ---- modal ownership: only one dialog at a time (estimate > add field > settings > search > help) ---- */
enum { PN_MODAL_NONE = 0, PN_MODAL_EST, PN_MODAL_ADD, PN_MODAL_SETTINGS, PN_MODAL_SEARCH, PN_MODAL_HELP };
int pn_modal_owner(const app *A);

/* ---- number and element formatting (CLI-compatible) ---- */
void pn_u64(uint64_t v, char *buf, size_t n);                                         /* 1,380 */
void pn_sci(double log10v, int decimals, char *buf, size_t n);                       /* 10^x as 1.39 x 10^139 (superscript) */
void pn_count(double log10v, uint64_t exact, bool exact_valid, char *buf, size_t n); /* 4,080 or 1.39 x 10^139 */
void pn_q_text(const galaxy *g, char *buf, size_t n);                                /* 256 or 5.62 x 10^140 */
void pn_real(double v, char *buf, size_t n);                                         /* 9.84, 0.0021, 1,380 */
void pn_secs(double s, char *buf, size_t n);                                         /* 3 ms, 1.25 s, 2.5 min */
void pn_duration(double s, char *buf, size_t n);   /* (leftovers) an estimate: 9.11 s, 4.1 min, 2.5 h, 1,234 days */
void pn_bytes(double b, char *buf, size_t n);      /* (leftovers) 512 KB, 29.9 MB, 1.95 GB, 1,234 GB */
/* the number format of math values (GFX_NUMFMT_DEC 0 / HEX 1 / POLY 2): A->U.set.numfmt (A->set.numfmt before a universe
   exists), taken by pn_layout_get every panels pass and set by app_set_number_format */
extern int pn_numfmt;
int  pn_style_for(const gf_field *F);       /* the gf_format style of the number format (pn_numfmt) */
/* one element; style as gf_format (0 dec, 1 hex, 2 polynomial). Hex for p = 2 and q <= 256 prints two digits
 * ("5D", as the research tables and mgfe_cli); short = drop the "0x" prefix of other hex values (grid cells). */
void pn_elem(const gf_field *F, const gf_limb *a, int style, bool shrt, char *buf, size_t n);
void pn_row_text(const gf_field *F, const gf_limb *row, uint32_t n, int style, char *buf, size_t cap);
/* the group element of a symmetric copy, "5D * rot^2(P_0)" exactly as mgfe_cli prints it */
void pn_symcopy_text(const gf_field *F, const chain_symcopy *sc, uint32_t n, char *buf, size_t cap);

/* ---- outcomes (SPEC 3.2 words, SPEC 10 colours) ---- */
int         pn_solar_status(const solar *s);          /* chain_status from the data or the summary, -1 = none */
uint32_t    pn_solar_planets(const solar *s);         /* planet count, 0 if unknown */
uint32_t    pn_status_color(int status);
const char *pn_status_word(int status);               /* "ring", "blocked", "capped", ... */
/* "ring 1,380", "blocked 6", "capped 200,000", "computing 42%", "-" */
uint32_t    pn_solar_outcome(const solar *s, char *buf, size_t n);   /* returns the colour */
const char *pn_galaxy_state_word(const galaxy *g, uint32_t *col);

/* ---- status labels (SPEC: [PROVEN] ...) ---- */
enum { PN_PROVEN = 0, PN_VERIFIED, PN_OBSERVED, PN_CITED, PN_CONVENTION };
uint32_t    pn_label_color(int st);
const char *pn_label_text(int st);

/* ---- text helpers ---- */
float pn_tw(ui_ctx *ui, int font, const char *s);                                      /* width */
/* one line, cut with an ellipsis to maxw; returns the drawn width */
float pn_text_fit(ui_ctx *ui, int font, float x, float y, float maxw, uint32_t col, const char *s);
float pn_text_fit_right(ui_ctx *ui, int font, float right, float y, float maxw, uint32_t col, const char *s);
/* greedy word wrap of s into maxw: number of lines; draw = false only counts */
int   pn_wrap(ui_ctx *ui, int font, const char *s, float maxw, bool draw, float x, float y, uint32_t col);
uint32_t pn_srgb(const float lin[3]);                                                 /* linear RGB -> UI colour */
void  pn_fmt(char *buf, size_t n, const char *fmt, ...);

/* ---- flow helpers inside a panel (single-column rows) ---- */
float pn_width(ui_ctx *ui);                     /* content width of the current panel row (no visible effect) */
void  pn_row1(ui_ctx *ui);                      /* back to one column, natural height */
void  pn_caption(ui_ctx *ui, const char *fmt, ...);                       /* small dim section caption */
/* key (dim, small) + value (wrapped). keyw = width of the key column. */
void  pn_kv(ui_ctx *ui, float keyw, const char *key, uint32_t vcol, const char *fmt, ...);
void  pn_kv_font(ui_ctx *ui, float keyw, const char *key, int vfont, uint32_t vcol, const char *fmt, ...);
/* wrapped paragraph in any font/colour with a coloured marker dot on the left (insights, notes) */
void  pn_bullet(ui_ctx *ui, uint32_t dot, int font, uint32_t col, const char *fmt, ...);
/* chips (small rounded labels) laid out with wrapping; returns the index of a clicked chip or -1 */
int   pn_chips(ui_ctx *ui, const char *const *labels, const uint32_t *colors, int n);
/* [STATUS] statement rows (theorems, research notes) */
void  pn_status_row(ui_ctx *ui, int st, const char *statement, bool applies);
/* centred single line of text */
void  pn_center_text(ui_ctx *ui, int font, uint32_t col, const char *s);
/* a coloured stacked bar (outcome counts); values/colours of n parts */
void  pn_stack_bar(ui_ctx *ui, float h, const double *v, const uint32_t *col, int n);
void  pn_tooltip_last(ui_ctx *ui, const char *fmt, ...);   /* ui_tooltip with a printf-style text */

/* ---- subject of the inspector ---- */
typedef struct {
    const galaxy *g;  uint32_t gi;      /* NULL / PN_NONE if none */
    const solar  *s;  uint32_t si;      /* the solar system (focused or selected), may not be computed */
    bool ready;                         /* s is SS_READY with chain, field and streams */
    bool focused;                       /* s is the focused (opened) solar system of VIEW_SOLAR */
    uint32_t planet;                    /* selected planet (chain index) or PN_NONE */
} pn_subject;
void pn_subject_get(const app *A, pn_subject *S);
/* planet round (index - start_index) */
static inline long long pn_round(const solar *s, uint32_t idx) { return (long long)idx - (long long)s->chain.start_index; }

/* ---- inspector tabs (app_panels_inspect.c / app_panels_streams.c) ---- */
void pn_tab_overview(app *A, const pn_subject *S);
void pn_tab_planet(app *A, const pn_subject *S);
void pn_tab_math(app *A, const pn_subject *S);
void pn_tab_streams(app *A, const pn_subject *S);
void pn_tab_words(app *A, const pn_subject *S);
void pn_tab_export(app *A, const pn_subject *S);
/* (polish-a) the mgfe_cli chain / words commands that reproduce a computed solar system (Export tab, script dump) */
void pn_cli_commands(const app *A, const galaxy *g, const solar *so, char *cmd, size_t cn, char *wcmd, size_t wn);
/* letters of one planet in a stream: text positions [*a, *b) (false if the stream does not cover the planet) */
bool pn_planet_letters(const xstream *X, uint32_t planet, uint64_t *a, uint64_t *b);
/* is text position t of stream k part of a dictionary hit (the gold letters of the Streams tab)? (cached per solar) */
bool pn_hit_letter(const solar *s, int k, uint64_t t);
/* the verdict of a stream from the solar system's INSK_STATS insight (insight.c wording); colour and short phrase */
const char *pn_stream_verdict(const solar *s, int k, uint32_t *col, const char **full);
extern const char *const PN_STREAM_SHORT[XS_COUNT];   /* ROW DET MICRO */
extern int pn_stream_tab;                              /* sub-tab shared by Streams and Words */
extern int pn_help_tab;                                /* Help: 0 controls, 1 colours, 2 concepts */

/* ---- the seed panel (app_panels_seed.c; design B4) ---- */
/* the free view between the side panels: [*x0, *x1) (the left panel's right edge + margin .. the inspector - margin) */
void pn_free_view(const app *A, const pn_layout *L, float *x0, float *x1);
/* the row editor and the seed disclosure at the top left of the free view, every level after the explosion; out = its
   RESTING rectangle {x, y, w, h} (w = 0 when not drawn) for the toast area below it: during the explosion reveal the
   panel is drawn above that place, sliding in, so do not hit-test or draw beside it with this rectangle */
void pn_seed_panel(app *A, const pn_layout *L, float out[4]);
/* the seed panel's RESTING rectangle {x, y, w, h} (as out above) in the last frame it was drawn and the view level it
   was drawn at (app_core frames a solar system in the part of the free view below it); false when it was not drawn */
bool pn_seed_rect(float out[4], int *level);
/* the title screen's seed preview: the circulant of the draft in a w-wide box at (x, y), at most max_rows rows (rows
   0..max_rows-2, a dim (vertical dots), the last row) and, in letter mode, the legend under it; returns the height
   used (draw = false: only measures) */
float pn_seed_preview(app *A, float x, float y, float w, int max_rows, bool draw);
/* the outcome word of a galaxy's summaries: "64 fixed points", "60 rings (4 fixed points)", "64 rings" */
void pn_rings_text(const galaxy *g, char *buf, size_t n);

/* ---- dialogs and visibility ---- */
void pn_settings_open_add_field(app *A);   /* opens the add-field dialog */
void pn_search_preset(const char *q);      /* preset the search query (tests, or a "search <text>" script command) */
bool pn_inspector_shown(const app *A);     /* the inspector panel is on screen this frame */
/* the hover card of the previous frame {x, y, w, h} (app_core keeps world labels out of it); false if none */
bool pn_hover_card_rect(float out[4]);

/* ---- counts and names (polish pass) ---- */
const char *pn_pl(uint64_t v, const char *one, const char *many);   /* "planet" / "planets" for a count */
/* a solar system's display name: in the hex format p = 2 its hex code; otherwise the polynomial when short (else "c" +
 * code), a prime field "x (prime field)" - a bare decimal code such as 283 or 34 reads like a count (render.c's
 * solar_name follows the same rule) */
void pn_solar_name(const galaxy *g, const solar *s, char *buf, size_t n);
/* explosion reveal: 0 while the universe appears, rising to 1 (the HUD and panels fade in, APP.md 1.2) */
float pn_reveal(const app *A);
/* pn_layout_get as it is once the explosion reveal has ended (side panels and top bar in place): for layout that must
   not follow the slide (the seed panel's place, the framing of a solar system opened during the reveal) */
void pn_layout_revealed(const app *A, pn_layout *L);

#endif
