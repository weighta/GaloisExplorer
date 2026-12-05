/* font_gdi.c - start-up glyph rasterisation with GDI into one shared 8-bit coverage atlas (see ui_font.h).
 *
 * For every font slot (ui.h: UI, SMALL, MONO, TITLE, LABEL, plus the internal BIG input font):
 *   1. CreateFontW with a negative height (= em size in px, scaled by the dpi), ANTIALIASED_QUALITY (grayscale
 *      anti-aliasing, hinted outlines, no ClearType colour fringes).
 *   2. GetGlyphIndicesW(GGI_MARK_NONEXISTING_GLYPHS) decides, per code point of the coverage set, which face
 *      supplies the glyph: the primary face (Consolas: the console theme), else Lucida Console, Segoe UI Symbol,
 *      Segoe UI Historic (runes), Segoe UI, Cambria Math (in that order).
 *   3. Each glyph is drawn white-on-black with ExtTextOutW(ETO_GLYPH_INDEX) into a 32-bit top-down DIB section,
 *      the tight ink box is found by scanning the coverage, copied into a byte pool and the DIB area cleared.
 *      Advances come from GetCharABCWidthsI (hinted, integral pixels), so text laid out from a whole-pixel pen
 *      position maps every atlas texel to exactly one screen pixel.
 *   4. All ink boxes of all fonts are shelf-packed (tallest first, 1 px gutter) into one atlas.
 * Layout is kerning-free by design. The MONO font forces every glyph that comes from a fallback face onto the
 * Consolas cell width (centred), so matrices and streams stay aligned even with runes or symbols.
 * Super/subscript digits and letters are synthesised from the primary face at 64 % size (see SCRIPTS).
 * Cost (measured, RTX 3090 box): ~3,900 glyphs, 35-40 ms once GDI has cached the realisations (later runs),
 * ~210 ms the very first time a size is used after boot. The atlas is 1024 x 684 at 96 dpi. Owner: ui. */
#include <windows.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "ui_font.h"

/* ---------------------------------------------------------------------------------------------- faces --- */
typedef struct {
    const wchar_t *face;
    int   weight;
    float px;            /* em size at 96 dpi */
    float tracking_em;   /* letter spacing as a fraction of the em */
    bool  mono;
    bool  text;          /* shows user text: also gets Latin Extended-A */
} face_desc;

/* the console theme (design B8.4): Consolas in every slot - a simple terminal look; the MONO slot keeps the monospace
 * cell for fallback glyphs (matrices, streams) */
static const face_desc FACES[UI_FONT_TOTAL] = {
    { L"Consolas",           FW_NORMAL,   15.0f, 0.00f, false, true  },  /* UI_FONT_UI */
    { L"Consolas",           FW_NORMAL,   13.0f, 0.00f, false, true  },  /* UI_FONT_SMALL */
    { L"Consolas",           FW_NORMAL,   15.0f, 0.00f, true,  true  },  /* UI_FONT_MONO */
    { L"Consolas",           FW_NORMAL,   36.0f, 0.08f, false, false },  /* UI_FONT_TITLE: wide spacing */
    { L"Consolas",           FW_BOLD,     14.0f, 0.00f, false, false },  /* UI_FONT_LABEL */
    { L"Consolas",           FW_NORMAL,   24.0f, 0.00f, false, true  },  /* UI_FONT_BIG (internal) */
};

/* Fallback faces, tried in order for code points the primary face lacks. */
static const wchar_t *const FALLBACKS[] = {
    L"Lucida Console", L"Segoe UI Symbol", L"Segoe UI Historic", L"Segoe UI", L"Cambria Math"
};
#define N_FALLBACK ((int)(sizeof FALLBACKS / sizeof FALLBACKS[0]))
#define N_FACES (1 + N_FALLBACK)

/* ------------------------------------------------------------------------------------------- coverage --- */
/* Curated so that start-up stays short (GDI needs ~10 us per cached glyph, ~45 us the first time after boot):
 * everything ui.h promises plus the symbols a field explorer is likely to print. TEXT_ONLY ranges are only
 * rasterised for the fonts that display user text (UI, SMALL, MONO, BIG). The first range must start at U+0020. */
enum { ALL_FONTS = 0, TEXT_ONLY = 1 };
typedef struct { uint16_t lo, hi; uint8_t cls; } cp_range;
static const cp_range COVERAGE[] = {
    { 0x0020, 0x007E, ALL_FONTS },   /* ASCII */
    { 0x00A0, 0x00FF, ALL_FONTS },   /* Latin-1: · × ¹ ² ³ ° ± ¬ ... */
    { 0x0100, 0x017F, TEXT_ONLY },   /* Latin Extended-A (user text, word lists) */
    { 0x02B0, 0x02B0, ALL_FONTS },   /* ʰ   (modifier letters: synthesised superscripts) */
    { 0x02B2, 0x02B3, ALL_FONTS },   /* ʲ ʳ */
    { 0x02B7, 0x02B8, ALL_FONTS },   /* ʷ ʸ */
    { 0x02E1, 0x02E3, ALL_FONTS },   /* ˡ ˢ ˣ */
    { 0x0391, 0x03A9, ALL_FONTS },   /* Greek capitals */
    { 0x03B1, 0x03C9, ALL_FONTS },   /* Greek small letters */
    { 0x03D1, 0x03D1, ALL_FONTS },   /* ϑ */
    { 0x03D5, 0x03D6, ALL_FONTS },   /* ϕ ϖ */
    { 0x03F5, 0x03F5, ALL_FONTS },   /* ϵ */
    { 0x16A0, 0x16F8, ALL_FONTS },   /* Runic (Gematria Primus) */
    { 0x1D43, 0x1D43, ALL_FONTS },   /* ᵃ */
    { 0x1D47, 0x1D49, ALL_FONTS },   /* ᵇ ᵈ ᵉ */
    { 0x1D4D, 0x1D4D, ALL_FONTS },   /* ᵍ */
    { 0x1D4F, 0x1D50, ALL_FONTS },   /* ᵏ ᵐ  (GF(pᵏ)) */
    { 0x1D52, 0x1D52, ALL_FONTS },   /* ᵒ */
    { 0x1D56, 0x1D58, ALL_FONTS },   /* ᵖ ᵗ ᵘ */
    { 0x1D5B, 0x1D5B, ALL_FONTS },   /* ᵛ */
    { 0x1D62, 0x1D65, ALL_FONTS },   /* ᵢ ᵣ ᵤ ᵥ */
    { 0x1D9C, 0x1D9C, ALL_FONTS },   /* ᶜ */
    { 0x1DA0, 0x1DA0, ALL_FONTS },   /* ᶠ */
    { 0x1DBB, 0x1DBB, ALL_FONTS },   /* ᶻ */
    { 0x2010, 0x2027, ALL_FONTS },   /* dashes, quotes, dagger, bullet •, ellipsis … */
    { 0x2030, 0x2033, ALL_FONTS },   /* ‰ ′ ″ */
    { 0x2039, 0x203A, ALL_FONTS },   /* ‹ › */
    { 0x2070, 0x2071, ALL_FONTS },   /* ⁰ ⁱ */
    { 0x2074, 0x208E, ALL_FONTS },   /* ⁴..⁹ ⁺ ⁻ ⁼ ⁽ ⁾ ⁿ ₀..₉ ₊ ₋ ₌ ₍ ₎ */
    { 0x2090, 0x209C, ALL_FONTS },   /* ₐ ₑ ₒ ₓ ₔ ₕ ₖ ₗ ₘ ₙ ₚ ₛ ₜ */
    { 0x20AC, 0x20AC, ALL_FONTS },   /* € */
    { 0x2102, 0x2102, ALL_FONTS },   /* ℂ */
    { 0x2113, 0x2113, ALL_FONTS },   /* ℓ */
    { 0x2115, 0x2116, ALL_FONTS },   /* ℕ № */
    { 0x2119, 0x211A, ALL_FONTS },   /* ℙ ℚ */
    { 0x211D, 0x211D, ALL_FONTS },   /* ℝ */
    { 0x2122, 0x2122, ALL_FONTS },   /* ™ */
    { 0x2124, 0x2124, ALL_FONTS },   /* ℤ */
    { 0x2126, 0x2126, ALL_FONTS },   /* Ω */
    { 0x2190, 0x2199, ALL_FONTS },   /* ← ↑ → ↓ ↔ ↕ ↖ ↗ ↘ ↙ */
    { 0x21A9, 0x21AA, ALL_FONTS },   /* ↩ ↪ */
    { 0x21B5, 0x21B5, ALL_FONTS },   /* ↵ (Enter) */
    { 0x21BA, 0x21BB, ALL_FONTS },   /* ↺ ↻ (loops) */
    { 0x21D0, 0x21D5, ALL_FONTS },   /* ⇐ ⇑ ⇒ ⇓ ⇔ ⇕ */
    { 0x2200, 0x2213, ALL_FONTS },   /* ∀ ∁ ∂ ∃ ∄ ∅ ∆ ∇ ∈ ∉ ∊ ∋ ∌ ∍ ∎ ∏ ∐ ∑ − ∓ */
    { 0x2215, 0x2215, ALL_FONTS },   /* ∕ */
    { 0x2217, 0x221E, ALL_FONTS },   /* ∗ ∘ ∙ √ ∛ ∜ ∝ ∞ */
    { 0x2220, 0x2220, ALL_FONTS },   /* ∠ */
    { 0x2223, 0x222B, ALL_FONTS },   /* ∣ ∤ ∥ ∦ ∧ ∨ ∩ ∪ ∫ */
    { 0x2234, 0x2237, ALL_FONTS },   /* ∴ ∵ ∶ ∷ */
    { 0x223C, 0x223C, ALL_FONTS },   /* ∼ */
    { 0x2245, 0x2245, ALL_FONTS },   /* ≅ */
    { 0x2248, 0x2249, ALL_FONTS },   /* ≈ ≉ */
    { 0x2260, 0x2265, ALL_FONTS },   /* ≠ ≡ ≢ ≣ ≤ ≥ */
    { 0x226A, 0x226B, ALL_FONTS },   /* ≪ ≫ */
    { 0x2282, 0x2287, ALL_FONTS },   /* ⊂ ⊃ ⊄ ⊅ ⊆ ⊇ */
    { 0x2295, 0x2299, ALL_FONTS },   /* ⊕ ⊖ ⊗ ⊘ ⊙ */
    { 0x22A4, 0x22A5, ALL_FONTS },   /* ⊤ ⊥ */
    { 0x22C5, 0x22C6, ALL_FONTS },   /* ⋅ ⋆ */
    { 0x22EE, 0x22EF, ALL_FONTS },   /* ⋮ ⋯ */
    { 0x2308, 0x230B, ALL_FONTS },   /* ⌈ ⌉ ⌊ ⌋ */
    { 0x23CE, 0x23CE, ALL_FONTS },   /* ⏎ */
    { 0x25A0, 0x25A1, ALL_FONTS },   /* ■ □ */
    { 0x25AA, 0x25AB, ALL_FONTS },   /* ▪ ▫ */
    { 0x25B2, 0x25B3, ALL_FONTS },   /* ▲ △ */
    { 0x25B6, 0x25B7, ALL_FONTS },   /* ▶ ▷ */
    { 0x25BA, 0x25BA, ALL_FONTS },   /* ► (Consolas has it at the cell width, as ▼: the seed panel's closed chevron) */
    { 0x25BC, 0x25BD, ALL_FONTS },   /* ▼ ▽ */
    { 0x25C0, 0x25C1, ALL_FONTS },   /* ◀ ◁ */
    { 0x25C6, 0x25C7, ALL_FONTS },   /* ◆ ◇ */
    { 0x25CB, 0x25CB, ALL_FONTS },   /* ○ */
    { 0x25CF, 0x25CF, ALL_FONTS },   /* ● */
    { 0x25E6, 0x25E6, ALL_FONTS },   /* ◦ */
    { 0x2605, 0x2606, ALL_FONTS },   /* ★ ☆ */
    { 0x2713, 0x2718, ALL_FONTS },   /* ✓ ✔ ✕ ✖ ✗ ✘ */
    { 0x2C7C, 0x2C7C, ALL_FONTS },   /* ⱼ */
    { 0xFFFD, 0xFFFD, ALL_FONTS },   /* replacement character */
};
#define N_RANGES ((int)(sizeof COVERAGE / sizeof COVERAGE[0]))

static int coverage_count(void)
{
    int n = 0;
    for (int i = 0; i < N_RANGES; i++) n += COVERAGE[i].hi - COVERAGE[i].lo + 1;
    return n;
}

/* Super- and subscripts are synthesised from the font's own glyphs drawn at 64 % size and shifted, so that
 * "x⁸ + x⁴ + x³ + x + 1" looks uniform in every font (most faces have only ¹ ² ³ natively; the fallback faces'
 * versions differ in size and weight). */
typedef struct { uint16_t cp, base; int8_t sup; } script_map;
static const script_map SCRIPTS[] = {
    { 0x00B9, '1', 1 }, { 0x00B2, '2', 1 }, { 0x00B3, '3', 1 }, { 0x2070, '0', 1 }, { 0x2071, 'i', 1 },
    { 0x2074, '4', 1 }, { 0x2075, '5', 1 }, { 0x2076, '6', 1 }, { 0x2077, '7', 1 }, { 0x2078, '8', 1 },
    { 0x2079, '9', 1 }, { 0x207A, '+', 1 }, { 0x207B, 0x2212, 1 }, { 0x207C, '=', 1 }, { 0x207D, '(', 1 },
    { 0x207E, ')', 1 }, { 0x207F, 'n', 1 },
    { 0x2080, '0', 0 }, { 0x2081, '1', 0 }, { 0x2082, '2', 0 }, { 0x2083, '3', 0 }, { 0x2084, '4', 0 },
    { 0x2085, '5', 0 }, { 0x2086, '6', 0 }, { 0x2087, '7', 0 }, { 0x2088, '8', 0 }, { 0x2089, '9', 0 },
    { 0x208A, '+', 0 }, { 0x208B, 0x2212, 0 }, { 0x208C, '=', 0 }, { 0x208D, '(', 0 }, { 0x208E, ')', 0 },
    { 0x2090, 'a', 0 }, { 0x2091, 'e', 0 }, { 0x2092, 'o', 0 }, { 0x2093, 'x', 0 }, { 0x2094, 0x0259, 0 },
    { 0x2095, 'h', 0 }, { 0x2096, 'k', 0 }, { 0x2097, 'l', 0 }, { 0x2098, 'm', 0 }, { 0x2099, 'n', 0 },
    { 0x209A, 'p', 0 }, { 0x209B, 's', 0 }, { 0x209C, 't', 0 },
    { 0x02B0, 'h', 1 }, { 0x02B2, 'j', 1 }, { 0x02B3, 'r', 1 }, { 0x02B7, 'w', 1 }, { 0x02B8, 'y', 1 },
    { 0x02E1, 'l', 1 }, { 0x02E2, 's', 1 }, { 0x02E3, 'x', 1 }, { 0x1D43, 'a', 1 }, { 0x1D47, 'b', 1 },
    { 0x1D48, 'd', 1 }, { 0x1D49, 'e', 1 }, { 0x1D4D, 'g', 1 }, { 0x1D4F, 'k', 1 }, { 0x1D50, 'm', 1 },
    { 0x1D52, 'o', 1 }, { 0x1D56, 'p', 1 }, { 0x1D57, 't', 1 }, { 0x1D58, 'u', 1 }, { 0x1D5B, 'v', 1 },
    { 0x1D9C, 'c', 1 }, { 0x1DA0, 'f', 1 }, { 0x1DBB, 'z', 1 },
    { 0x1D62, 'i', 0 }, { 0x1D63, 'r', 0 }, { 0x1D64, 'u', 0 }, { 0x1D65, 'v', 0 }, { 0x2C7C, 'j', 0 },
};
#define N_SCRIPTS ((int)(sizeof SCRIPTS / sizeof SCRIPTS[0]))
#define SCRIPT_SCALE 0.64f    /* size of the synthesised glyphs relative to the em */
#define SUP_RISE     0.31f    /* superscript baseline shift (em) */
#define SUB_DROP     0.13f    /* subscript baseline shift (em) */

/* ------------------------------------------------------------------------------------------ byte pool --- */
typedef struct { uint8_t *p; size_t n, cap; } pool_t;

static bool pool_reserve(pool_t *P, size_t add)
{
    if (P->n + add <= P->cap) return true;
    size_t cap = P->cap ? P->cap : (size_t)1 << 20;
    while (cap < P->n + add) cap *= 2;
    uint8_t *q = (uint8_t *)realloc(P->p, cap);
    if (!q) return false;
    P->p = q;
    P->cap = cap;
    return true;
}

/* -------------------------------------------------------------------------------------------- packing --- */
typedef struct { uint16_t font, index, w, h; uint32_t off; } pending;

static int cmp_pending(const void *a, const void *b)
{
    const pending *x = (const pending *)a, *y = (const pending *)b;
    if (x->h != y->h) return (int)y->h - (int)x->h;      /* tallest first */
    if (x->w != y->w) return (int)y->w - (int)x->w;
    if (x->font != y->font) return (int)x->font - (int)y->font;
    return (int)x->index - (int)y->index;
}

/* Shelf packing with a 1 px gutter. Returns the used height, or -1 if a glyph is wider than the atlas. */
static int shelf_pack(ui_fontset *fs, pending *pd, int np, int aw, bool commit)
{
    int x = 1, y = 1, shelf = 0;
    for (int i = 0; i < np; i++) {
        int w = pd[i].w, h = pd[i].h;
        if (w + 2 > aw) return -1;
        if (x + w + 1 > aw) { x = 1; y += shelf + 1; shelf = 0; }
        if (commit) {
            ui_glyph *g = &fs->f[pd[i].font].glyphs[pd[i].index];
            g->ax = (uint16_t)x;
            g->ay = (uint16_t)y;
        }
        x += w + 1;
        if (h > shelf) shelf = h;
    }
    return y + shelf + 1;
}

/* ------------------------------------------------------------------------------------------ rasteriser --- */
typedef struct {
    HDC      dc;
    HBITMAP  bmp;
    HGDIOBJ  old_bmp;
    uint8_t *bits;       /* BGRA, top-down */
    int      cw, ch;     /* cell size */
    int      ox, oy;     /* pen origin (baseline) inside the cell */
} raster;

static HFONT make_font(const wchar_t *face, int em, int weight)
{
    return CreateFontW(-em, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
}

/* Draw glyph `gi` of the selected font with its baseline `dy` px below the cell baseline, find the ink box,
 * append the coverage to the pool and clear the DIB again. Columns [scan_x0, scan_x1) bound the ink (from the
 * hinted ABC widths plus a margin); all rows are scanned. Offsets are relative to the cell baseline.
 * Returns false only when out of memory. */
static bool raster_glyph(raster *R, WORD gi, int scan_x0, int scan_x1, int dy, pool_t *P, ui_glyph *g,
                         uint32_t *off)
{
    ExtTextOutW(R->dc, R->ox, R->oy + dy, ETO_GLYPH_INDEX, NULL, (LPCWSTR)&gi, 1, NULL);
    GdiFlush();                                         /* GDI batches calls: flush before touching the bits */
    if (scan_x0 < 0) scan_x0 = 0;
    if (scan_x1 > R->cw) scan_x1 = R->cw;
    int x0 = INT_MAX, y0 = INT_MAX, x1 = -1, y1 = -1;
    for (int y = 0; y < R->ch; y++) {
        const uint8_t *row = R->bits + (size_t)y * (size_t)R->cw * 4u;
        bool any = false;
        for (int x = scan_x0; x < scan_x1; x++) {
            if (row[x * 4 + 1]) {                       /* green channel = coverage (white text, gray AA) */
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                any = true;
            }
        }
        if (any) { if (y < y0) y0 = y; y1 = y; }
    }
    g->w = g->h = 0;
    g->ox = g->oy = 0;
    *off = 0;
    if (x1 < 0) return true;                            /* blank glyph (space) */
    int w = x1 - x0 + 1, h = y1 - y0 + 1;
    if (!pool_reserve(P, (size_t)w * (size_t)h)) return false;
    *off = (uint32_t)P->n;
    for (int y = y0; y <= y1; y++) {
        uint8_t *row = R->bits + (size_t)y * (size_t)R->cw * 4u;
        for (int x = x0; x <= x1; x++) P->p[P->n++] = row[x * 4 + 1];
        memset(row + (size_t)x0 * 4u, 0, (size_t)w * 4u); /* only the ink box was touched */
    }
    g->w = (uint16_t)w;
    g->h = (uint16_t)h;
    g->ox = (int16_t)(x0 - R->ox);
    g->oy = (int16_t)(y0 - R->oy);
    return true;
}

static bool face_matches(HDC dc, const wchar_t *want)
{
    wchar_t got[LF_FACESIZE];
    if (!GetTextFaceW(dc, LF_FACESIZE, got)) return false;
    return _wcsicmp(got, want) == 0;
}

static int find_cp(const WCHAR *cps, int n, uint32_t cp)       /* cps is sorted ascending */
{
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (cps[mid] == cp) return mid;
        if (cps[mid] < cp) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}

/* --------------------------------------------------------------------------------------------- build --- */
void ui_fonts_free(ui_fontset *fs)
{
    if (!fs) return;
    for (int i = 0; i < UI_FONT_TOTAL; i++) {
        ui_font *f = &fs->f[i];
        for (int p = 0; p < 256; p++) free(f->page[p]);
        free(f->glyphs);
    }
    free(fs->atlas);
    memset(fs, 0, sizeof *fs);
}

#define SRC_SCRIPT N_FACES        /* pseudo face: synthesised super/subscript */

/* Rasterise one font slot into F (glyph table + page map); ink boxes are appended to pd/pool for packing. */
static bool build_font(raster *R, int s, float dpi_scale, const WCHAR *cps, const uint8_t *cls, int ncp,
                       WORD *gidx, int *src, WORD *sgi, int8_t *ssup, WORD *batch, int *bcp, ABC *abc,
                       pending *pd, int *np, pool_t *pool, ui_font *F)
{
    const face_desc *D = &FACES[s];
    int em = (int)roundf(D->px * dpi_scale);
    if (em < 6) em = 6;
    int em_s = (int)roundf((float)em * SCRIPT_SCALE);
    if (em_s < 5) em_s = 5;
    HFONT hf[N_FACES + 1];
    memset(hf, 0, sizeof hf);
    hf[0] = make_font(D->face, em, D->weight);
    for (int i = 0; i < N_FALLBACK; i++) hf[1 + i] = make_font(FALLBACKS[i], em, FW_NORMAL);
    hf[SRC_SCRIPT] = make_font(D->face, em_s, D->weight);
    bool ok = false;
    HGDIOBJ old_font = NULL;
    if (!hf[0]) goto out;
    old_font = SelectObject(R->dc, hf[0]);
    F->face_ok = face_matches(R->dc, D->face);
    TEXTMETRICW tm;
    GetTextMetricsW(R->dc, &tm);
    F->em = (float)em;
    F->ascent = (float)tm.tmAscent;
    F->descent = (float)tm.tmDescent;
    F->line_h = (float)(tm.tmAscent + tm.tmDescent);
    F->tracking = roundf(D->tracking_em * (float)em);

    /* ---- which face supplies each code point ---- */
    for (int fi = 0; fi < N_FACES; fi++) {
        WORD *gi = gidx + (size_t)fi * (size_t)ncp;
        if (!hf[fi]) { for (int i = 0; i < ncp; i++) gi[i] = 0xFFFF; continue; }
        SelectObject(R->dc, hf[fi]);
        if (GetGlyphIndicesW(R->dc, cps, ncp, gi, GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR)
            for (int i = 0; i < ncp; i++) gi[i] = 0xFFFF;
    }
    for (int i = 0; i < ncp; i++) {
        src[i] = -1;
        if (cls[i] == TEXT_ONLY && !D->text) continue;          /* not part of this font's coverage */
        for (int fi = 0; fi < N_FACES; fi++) {
            WORD g = gidx[(size_t)fi * (size_t)ncp + (size_t)i];
            if (g != 0xFFFF && g != 0) { src[i] = fi; break; }  /* glyph 0 is .notdef */
        }
        if (src[i] < 0) F->n_missing++;
    }
    /* super/subscripts from the primary face at script size, when it has the base character */
    if (hf[SRC_SCRIPT]) {
        SelectObject(R->dc, hf[SRC_SCRIPT]);
        for (int k = 0; k < N_SCRIPTS; k++) {
            int i = find_cp(cps, ncp, SCRIPTS[k].cp);
            if (i < 0 || (cls[i] == TEXT_ONLY && !D->text)) continue;
            WCHAR b = (WCHAR)SCRIPTS[k].base;
            WORD g;
            if (GetGlyphIndicesW(R->dc, &b, 1, &g, GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR || g == 0xFFFF || g == 0)
                continue;
            if (src[i] < 0) F->n_missing--;
            src[i] = SRC_SCRIPT;
            sgi[i] = g;
            ssup[i] = SCRIPTS[k].sup;
        }
    }
    int n_cover = 0;
    for (int i = 0; i < ncp; i++) {
        if (src[i] < 0) continue;
        n_cover++;
        if (src[i] > 0 && src[i] < SRC_SCRIPT) F->n_fallback_face++;
    }
    F->glyphs = (ui_glyph *)calloc((size_t)n_cover + 1, sizeof(ui_glyph));
    if (!F->glyphs) goto out;

    /* monospace cell = advance of '0' in the primary face ('0' lies in the first range, which starts at 0x20) */
    float mono_adv = 0.0f;
    if (D->mono) {
        SelectObject(R->dc, hf[0]);
        WORD g0 = gidx['0' - 0x20];
        ABC a0;
        if (g0 != 0xFFFF && GetCharABCWidthsI(R->dc, 0, 1, &g0, &a0))
            mono_adv = (float)(a0.abcA + (int)a0.abcB + a0.abcC);
    }
    const int rise = (int)roundf((float)em * SUP_RISE), drop = (int)roundf((float)em * SUB_DROP);

    /* ---- rasterise, grouped by face: one SelectObject and one ABC query per face ---- */
    uint32_t gcount = 0;
    for (int fi = 0; fi <= SRC_SCRIPT; fi++) {
        int nb = 0;
        for (int i = 0; i < ncp; i++) {
            if (src[i] != fi) continue;
            batch[nb] = fi == SRC_SCRIPT ? sgi[i] : gidx[(size_t)fi * (size_t)ncp + (size_t)i];
            bcp[nb] = i;
            nb++;
        }
        if (!nb) continue;
        SelectObject(R->dc, hf[fi]);
        bool have_abc = GetCharABCWidthsI(R->dc, 0, (UINT)nb, batch, abc) != 0;
        for (int b = 0; b < nb; b++) {
            int ci = bcp[b];
            uint32_t cp = cps[ci];
            ui_glyph *g = &F->glyphs[gcount];
            uint32_t off = 0;
            int sx0 = 0, sx1 = R->cw;
            float adv;
            if (have_abc) {
                adv = (float)(abc[b].abcA + (int)abc[b].abcB + abc[b].abcC);
                sx0 = R->ox + abc[b].abcA - 4;
                sx1 = R->ox + abc[b].abcA + (int)abc[b].abcB + 4;
            } else {
                SIZE sz;
                adv = GetTextExtentPoint32W(R->dc, &cps[ci], 1, &sz) ? (float)sz.cx : F->em * 0.5f;
            }
            int dy = fi == SRC_SCRIPT ? (ssup[ci] ? -rise : drop) : 0;
            if (!raster_glyph(R, batch[b], sx0, sx1, dy, pool, g, &off)) goto out;
            if (D->mono && fi != 0 && mono_adv > 0.0f) {
                adv = mono_adv;                                   /* keep the monospace grid */
                if (g->w) g->ox = (int16_t)floorf((mono_adv - (float)g->w) * 0.5f + 0.5f);
            }
            g->adv = adv + F->tracking;
            if (g->w) {
                pd[*np].font = (uint16_t)s;
                pd[*np].index = (uint16_t)gcount;
                pd[*np].w = g->w;
                pd[*np].h = g->h;
                pd[*np].off = off;
                (*np)++;
            }
            uint16_t **page = &F->page[cp >> 8];
            if (!*page) {
                *page = (uint16_t *)malloc(256 * sizeof(uint16_t));
                if (!*page) goto out;
                memset(*page, 0xFF, 256 * sizeof(uint16_t));
            }
            (*page)[cp & 0xFF] = (uint16_t)gcount;
            gcount++;
        }
    }
    F->n = gcount;
    /* unknown code points: U+FFFD, else '?', else the first glyph */
    F->fallback = 0;
    {
        const uint32_t pref[2] = { 0xFFFD, '?' };
        for (int p = 0; p < 2; p++) {
            const uint16_t *pg = F->page[pref[p] >> 8];
            if (pg && pg[pref[p] & 0xFF] != 0xFFFF) { F->fallback = pg[pref[p] & 0xFF]; break; }
        }
    }
    if (F->n == 0) { F->n = 1; F->glyphs[0].adv = F->em * 0.5f; }  /* never index an empty table */
    ok = true;
out:
    if (old_font) SelectObject(R->dc, old_font);
    for (int i = 0; i <= SRC_SCRIPT; i++) if (hf[i]) DeleteObject(hf[i]);
    return ok;
}

bool ui_fonts_build(ui_fontset *fs, float dpi_scale, int max_tex)
{
    LARGE_INTEGER q0, q1, qf;
    QueryPerformanceCounter(&q0);
    memset(fs, 0, sizeof *fs);
    if (!(dpi_scale > 0.25f && dpi_scale < 8.0f)) dpi_scale = 1.0f;
    if (max_tex < 1024) max_tex = 1024;

    const int ncp = coverage_count();
    WCHAR   *cps   = (WCHAR *)malloc(sizeof(WCHAR) * (size_t)ncp);
    uint8_t *cls   = (uint8_t *)malloc((size_t)ncp);
    WORD    *gidx  = (WORD *)malloc(sizeof(WORD) * (size_t)ncp * N_FACES);   /* glyph index per face */
    int     *src   = (int *)malloc(sizeof(int) * (size_t)ncp);                /* face supplying each cp */
    WORD    *sgi   = (WORD *)malloc(sizeof(WORD) * (size_t)ncp);              /* script glyph index */
    int8_t  *ssup  = (int8_t *)malloc((size_t)ncp);                           /* 1 superscript, 0 sub */
    WORD    *batch = (WORD *)malloc(sizeof(WORD) * (size_t)ncp);
    int     *bcp   = (int *)malloc(sizeof(int) * (size_t)ncp);
    ABC     *abc   = (ABC *)malloc(sizeof(ABC) * (size_t)ncp);
    pending *pd    = (pending *)malloc(sizeof(pending) * (size_t)ncp * UI_FONT_TOTAL);
    pool_t   pool  = { 0 };
    raster   R;
    memset(&R, 0, sizeof R);
    bool ok = false;
    int  np = 0;
    if (!cps || !cls || !gidx || !src || !sgi || !ssup || !batch || !bcp || !abc || !pd) goto done;
    {
        int k = 0;
        for (int i = 0; i < N_RANGES; i++)
            for (uint32_t c = COVERAGE[i].lo; c <= COVERAGE[i].hi; c++) { cps[k] = (WCHAR)c; cls[k] = COVERAGE[i].cls; k++; }
    }

    /* One DIB cell large enough for the biggest em: 1 em of left overhang, 3 em to the right, 2 em above the
     * baseline and 1 em below. */
    float max_em = 0.0f;
    for (int s = 0; s < UI_FONT_TOTAL; s++) {
        float em = roundf(FACES[s].px * dpi_scale);
        if (em > max_em) max_em = em;
    }
    R.dc = CreateCompatibleDC(NULL);
    if (!R.dc) goto done;
    R.cw = (int)(max_em * 4.0f) + 16;
    R.ch = (int)(max_em * 3.0f) + 16;
    R.ox = (int)max_em + 8;
    R.oy = (int)(max_em * 2.0f) + 8;
    {
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = R.cw;
        bi.bmiHeader.biHeight = -R.ch;                   /* top-down */
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void *bits = NULL;
        R.bmp = CreateDIBSection(R.dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (!R.bmp || !bits) goto done;
        R.bits = (uint8_t *)bits;
        memset(R.bits, 0, (size_t)R.cw * (size_t)R.ch * 4u);
        R.old_bmp = SelectObject(R.dc, R.bmp);
    }
    SetBkMode(R.dc, TRANSPARENT);
    SetTextColor(R.dc, RGB(255, 255, 255));
    SetTextAlign(R.dc, TA_BASELINE | TA_LEFT | TA_NOUPDATECP);
    SetMapMode(R.dc, MM_TEXT);

    for (int s = 0; s < UI_FONT_TOTAL; s++)
        if (!build_font(&R, s, dpi_scale, cps, cls, ncp, gidx, src, sgi, ssup, batch, bcp, abc, pd, &np, &pool,
                        &fs->f[s]))
            goto done;

    /* ---- pack all ink boxes into one atlas ---- */
    qsort(pd, (size_t)np, sizeof(pending), cmp_pending);
    {
        double area = 0.0;
        for (int i = 0; i < np; i++) area += (double)(pd[i].w + 1) * (double)(pd[i].h + 1);
        int aw = 256;
        while (aw < 4096 && aw < max_tex && (double)aw * (double)aw < area * 1.2) aw *= 2;
        int ah;
        for (;;) {
            ah = shelf_pack(fs, pd, np, aw, false);
            if (ah > 0 && ah <= max_tex) break;
            if (aw * 2 > max_tex) goto done;          /* does not fit any texture this GPU supports */
            aw *= 2;
        }
        ah = (ah + 3) & ~3;
        shelf_pack(fs, pd, np, aw, true);
        fs->aw = aw;
        fs->ah = ah;
        fs->atlas = (uint8_t *)calloc((size_t)aw * (size_t)ah, 1);
        if (!fs->atlas) goto done;
        for (int i = 0; i < np; i++) {
            const ui_glyph *g = &fs->f[pd[i].font].glyphs[pd[i].index];
            const uint8_t *sp = pool.p + pd[i].off;
            for (int y = 0; y < g->h; y++)
                memcpy(fs->atlas + (size_t)(g->ay + y) * (size_t)aw + g->ax, sp + (size_t)y * g->w, g->w);
        }
    }
    ok = true;

done:
    if (R.dc) {
        if (R.old_bmp) SelectObject(R.dc, R.old_bmp);
        if (R.bmp) DeleteObject(R.bmp);
        DeleteDC(R.dc);
    }
    free(pool.p);
    free(cps); free(cls); free(gidx); free(src); free(sgi); free(ssup); free(batch); free(bcp); free(abc); free(pd);
    if (!ok) { ui_fonts_free(fs); return false; }
    QueryPerformanceCounter(&q1);
    QueryPerformanceFrequency(&qf);
    fs->build_ms = (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)qf.QuadPart;
    return true;
}
