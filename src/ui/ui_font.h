/* ui_font.h - PRIVATE to the ui module (ui.c, font_gdi.c). Fonts are rasterised once with GDI at start-up into
 * one shared 8-bit coverage atlas; ui.c uploads it as a GL_R8 texture and lays text out with the metrics below.
 * Owner: ui. Not part of the public interface (ui.h). */
#ifndef UI_FONT_H
#define UI_FONT_H

#include <stdint.h>
#include <stdbool.h>
#include "ui.h"

/* Internal fonts that follow the public UI_FONT_* ids. */
enum { UI_FONT_BIG = UI_FONT_COUNT,   /* Consolas 24 px (the console theme, font_gdi.c FACES): UI_INPUT_BIG text fields */
       UI_FONT_TOTAL };

typedef struct {
    int16_t  ox, oy;     /* top-left of the ink box relative to the pen position on the baseline (px, y down) */
    uint16_t w, h;       /* ink box size in px (0 x 0 for blanks such as the space) */
    uint16_t ax, ay;     /* position of the ink box in the atlas (px) */
    float    adv;        /* horizontal advance in px (hinted, integral; includes the font's tracking) */
} ui_glyph;

typedef struct {
    float     em;               /* em size in px (already multiplied by the dpi scale) */
    float     ascent, descent;  /* px, integral */
    float     line_h;           /* ascent + descent: height of one line box */
    float     tracking;         /* letter spacing in px added to every advance (title font) */
    ui_glyph *glyphs;
    uint32_t  n;
    uint16_t *page[256];        /* BMP code point >> 8 -> 256 glyph indices (0xFFFF = not covered); NULL pages */
    uint16_t  fallback;         /* glyph drawn for code points outside the coverage (U+FFFD, else '?') */
    int       n_fallback_face;  /* covered code points that came from a fallback face (statistics) */
    int       n_missing;        /* code points of the coverage set that no face could supply */
    bool      face_ok;          /* the requested face exists (GDI did not substitute another family) */
} ui_font;

typedef struct {
    ui_font  f[UI_FONT_TOTAL];
    uint8_t *atlas;             /* aw x ah coverage bytes, row 0 = top (freed by ui.c after the upload) */
    int      aw, ah;
    double   build_ms;          /* rasterisation time */
} ui_fontset;

/* Rasterise every font at dpi_scale. max_tex = GL_MAX_TEXTURE_SIZE. Returns false on failure (fs is then
 * left empty; ui_fonts_free is still safe). */
bool ui_fonts_build(ui_fontset *fs, float dpi_scale, int max_tex);
void ui_fonts_free(ui_fontset *fs);

static inline const ui_glyph *ui_font_glyph(const ui_font *f, uint32_t cp)
{
    if (cp < 0x10000u) {
        const uint16_t *pg = f->page[cp >> 8];
        if (pg) {
            uint16_t i = pg[cp & 0xFFu];
            if (i != 0xFFFFu) return &f->glyphs[i];
        }
    }
    return &f->glyphs[f->fallback];
}

#endif
