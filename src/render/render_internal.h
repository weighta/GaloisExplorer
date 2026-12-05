/* render_internal.h - private declarations shared by the renderer's own source files (render.c,
 * render_shaders.c, render_png.c). This is NOT a public contract: nothing outside src/render/render*.c includes it.
 * Owner: render. */
#ifndef RENDER_INTERNAL_H
#define RENDER_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* ---------------------------------------------------------------------------------------- GLSL sources --- */
/* Programs of the renderer, in the order of rs_sources[]. */
enum {
    RS_BACKGROUND = 0,   /* sky dome: starfield + faint dust (fullscreen) */
    RS_GALAXY,           /* all galaxies, one instanced draw (disk quad + camera-facing bulge per instance) */
    RS_PARTICLES,        /* decorative star particles of the focused galaxy (GL_POINTS) */
    RS_STARS,            /* solar systems of the focused galaxy as star sprites */
    RS_SUN,              /* central star of the focused solar system: sphere impostor (mode 0) and corona (mode 1) */
    RS_PLANET,           /* all planets of a solar system, one instanced draw of sphere impostors */
    RS_GLOW,             /* additive halos of highlighted planets (dead planet, word hits) */
    RS_LINE,             /* anti-aliased screen-space lines: orbit curve, word path, subfield filaments */
    RS_BLOOM_DOWN,       /* 13-tap downsample (Karis average on the first level) */
    RS_BLOOM_UP,         /* 3x3 tent upsample, blended additively */
    RS_TONEMAP,          /* exposure + bloom + ACES fit + sRGB + dither into the final RGBA8 target */
    RS_RING,             /* screen-space selection / hover rings on the final target */
    RS_PRESENT,          /* final target -> window */
    RS_COUNT
};

typedef struct {
    const char *name;
    const char *body;    /* both stages, separated by #ifdef VERTEX / #ifdef FRAGMENT */
    bool pickable;       /* also compiled with PICK 1: the fragment stage writes an R32UI object id */
} rs_source;

/* Common GLSL (frame uniform block, hashes, noise) inserted between the #version/#define header and each body. */
extern const char rs_common_glsl[];
extern const rs_source rs_sources[RS_COUNT];

/* ------------------------------------------------------------------------------------------ PNG writer --- */
/* Write an 8-bit RGB PNG (colour type 2). rgb: h rows from top to bottom, `stride` bytes apart, 3 bytes per pixel.
 * zlib stream with fixed-Huffman deflate blocks (greedy LZ77), adaptive per-row PNG filters, CRC-32 and
 * Adler-32. Returns 0 on success, -1 bad arguments, -2 out of memory, -3 file error. */
int render_png_write_rgb(const char *path, const uint8_t *rgb, int w, int h, size_t stride);
/* fill the CRC table now (call on the main thread before render_png_write_rgb runs on another thread) */
void render_png_prepare(void);

#endif
