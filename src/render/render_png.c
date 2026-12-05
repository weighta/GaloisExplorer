/* render_png.c - minimal PNG writer for screenshots (render_save_png). Owner: render.
 *
 * Output: 8-bit RGB PNG (colour type 2, no interlace) with
 *   - adaptive per-row filters (None/Sub/Up/Average/Paeth, minimum sum of absolute differences),
 *   - a zlib stream (RFC 1950) holding ONE fixed-Huffman deflate block (RFC 1951, BTYPE 01) produced by greedy LZ77
 *     with hash chains over a 32 KiB window,
 *   - CRC-32 per chunk and Adler-32 of the uncompressed data.
 * No external libraries. A mostly black 1920x1080 screenshot compresses to a few hundred KiB in ~0.1 s.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "render_internal.h"

/* ============================================================================================ CRC-32 === */
static uint32_t s_crc_table[256];
static int s_crc_ready;

static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        s_crc_table[n] = c;
    }
    s_crc_ready = 1;
}

/* the CRC table is filled once on the calling thread, so that encoders on other threads only read it */
void render_png_prepare(void)
{
    if (!s_crc_ready) crc_init();
}

static uint32_t crc_update(uint32_t crc, const uint8_t *p, size_t n)
{
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = s_crc_table[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ========================================================================================== Adler-32 === */
static uint32_t adler32(const uint8_t *p, size_t n)
{
    uint32_t a = 1, b = 0;
    while (n > 0) {
        size_t k = n < 5552 ? n : 5552;          /* largest block without 32-bit overflow before the modulo */
        n -= k;
        while (k--) { a += *p++; b += a; }
        a %= 65521u;
        b %= 65521u;
    }
    return (b << 16) | a;
}

/* ======================================================================================== bit writer === */
typedef struct {
    uint8_t *buf;
    size_t   len, cap;
    uint64_t acc;        /* pending bits, LSB first */
    int      nacc;
    int      err;
} bitw;

static void bw_reserve(bitw *b, size_t extra)
{
    if (b->err || b->len + extra <= b->cap) return;
    size_t cap = b->cap ? b->cap : 65536;
    while (cap < b->len + extra) cap *= 2;
    uint8_t *nb = (uint8_t *)realloc(b->buf, cap);
    if (!nb) { b->err = 1; return; }
    b->buf = nb;
    b->cap = cap;
}

/* append n (<= 32) bits of v, least significant first (deflate bit order) */
static void bw_put(bitw *b, uint32_t v, int n)
{
    b->acc |= (uint64_t)(v & ((n == 32) ? 0xFFFFFFFFu : ((1u << n) - 1u))) << b->nacc;
    b->nacc += n;
    if (b->nacc >= 32) {
        bw_reserve(b, 4);
        if (b->err) return;
        for (int i = 0; i < 4; i++) b->buf[b->len++] = (uint8_t)(b->acc >> (8 * i));
        b->acc >>= 32;
        b->nacc -= 32;
    }
}

static void bw_flush(bitw *b)
{
    while (b->nacc > 0 && !b->err) {
        bw_reserve(b, 1);
        if (b->err) return;
        b->buf[b->len++] = (uint8_t)b->acc;
        b->acc >>= 8;
        b->nacc -= 8;
    }
    b->acc = 0;
    b->nacc = 0;
}

static void bw_bytes(bitw *b, const uint8_t *p, size_t n)   /* byte aligned */
{
    bw_reserve(b, n);
    if (b->err) return;
    memcpy(b->buf + b->len, p, n);
    b->len += n;
}

/* Huffman codes are defined MSB first: emit them bit-reversed */
static uint32_t rev_bits(uint32_t v, int n)
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++) { r = (r << 1) | (v & 1u); v >>= 1; }
    return r;
}

/* ================================================================================ fixed Huffman codes === */
static void put_litlen(bitw *b, int sym)
{
    if (sym < 144)      bw_put(b, rev_bits(0x30u + (uint32_t)sym, 8), 8);
    else if (sym < 256) bw_put(b, rev_bits(0x190u + (uint32_t)(sym - 144), 9), 9);
    else if (sym < 280) bw_put(b, rev_bits((uint32_t)(sym - 256), 7), 7);
    else                bw_put(b, rev_bits(0xC0u + (uint32_t)(sym - 280), 8), 8);
}

static const uint16_t LEN_BASE[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
                                       67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t  LEN_EXTRA[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
                                        4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t DIST_BASE[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t  DIST_EXTRA[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8,
                                         9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static void put_match(bitw *b, int len, int dist)
{
    int lc;
    if (len == 258) lc = 28;                                   /* 258 has its own code (285) */
    else { lc = 27; while (LEN_BASE[lc] > len) lc--; }
    put_litlen(b, 257 + lc);
    if (LEN_EXTRA[lc]) bw_put(b, (uint32_t)(len - LEN_BASE[lc]), LEN_EXTRA[lc]);
    int dc = 29;
    while (DIST_BASE[dc] > dist) dc--;
    bw_put(b, rev_bits((uint32_t)dc, 5), 5);
    if (DIST_EXTRA[dc]) bw_put(b, (uint32_t)(dist - DIST_BASE[dc]), DIST_EXTRA[dc]);
}

/* ============================================================================================ deflate === */
#define WSIZE     32768
#define WMASK     (WSIZE - 1)
#define HBITS     15
#define HSIZE     (1 << HBITS)
#define MAX_CHAIN 48
#define MIN_MATCH 3
#define MAX_MATCH 258

static uint32_t hash3b(const uint8_t *p)
{
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    return (v * 2654435761u) >> (32 - HBITS);
}

/* one final fixed-Huffman block for all of src */
static int deflate_fixed(bitw *b, const uint8_t *src, size_t n)
{
    int32_t *head = (int32_t *)malloc(HSIZE * sizeof(int32_t));
    int32_t *prev = (int32_t *)malloc(WSIZE * sizeof(int32_t));
    if (!head || !prev) { free(head); free(prev); return -2; }
    for (int i = 0; i < HSIZE; i++) head[i] = -1;

    bw_put(b, 1, 1);        /* BFINAL */
    bw_put(b, 1, 2);        /* BTYPE = 01: fixed Huffman */
    size_t i = 0;
    while (i < n && !b->err) {
        int best_len = 0, best_dist = 0;
        if (i + MIN_MATCH <= n) {
            uint32_t h = hash3b(src + i);
            int32_t cand = head[h];
            int chain = MAX_CHAIN;
            size_t maxlen = n - i < MAX_MATCH ? n - i : MAX_MATCH;
            int32_t last = (int32_t)i;
            while (cand >= 0 && cand < last && (size_t)(i - (size_t)cand) <= WSIZE - 1 && chain-- > 0) {
                const uint8_t *a = src + cand, *c = src + i;
                if (a[best_len] == c[best_len] && a[0] == c[0]) {
                    size_t l = 0;
                    while (l < maxlen && a[l] == c[l]) l++;
                    if ((int)l > best_len) {
                        best_len = (int)l;
                        best_dist = (int)(i - (size_t)cand);
                        if (l == maxlen) break;
                    }
                }
                last = cand;
                cand = prev[cand & WMASK];
            }
            prev[i & WMASK] = head[h];
            head[h] = (int32_t)i;
        }
        if (best_len >= MIN_MATCH) {
            put_match(b, best_len, best_dist);
            /* index the positions inside the match so later data can refer to them */
            for (size_t k = i + 1; k < i + (size_t)best_len; k++) {
                if (k + MIN_MATCH <= n) {
                    uint32_t h = hash3b(src + k);
                    prev[k & WMASK] = head[h];
                    head[h] = (int32_t)k;
                }
            }
            i += (size_t)best_len;
        } else {
            put_litlen(b, src[i]);
            i++;
        }
    }
    put_litlen(b, 256);     /* end of block */
    bw_flush(b);
    free(head);
    free(prev);
    return b->err ? -2 : 0;
}

/* ======================================================================================= PNG filters === */
static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

/* filter one row (len bytes, bpp bytes per pixel) with filter type ft into out; returns the cost estimate */
static unsigned long filter_row(int ft, const uint8_t *row, const uint8_t *up, size_t len, int bpp, uint8_t *out)
{
    unsigned long cost = 0;
    for (size_t x = 0; x < len; x++) {
        int a = x >= (size_t)bpp ? row[x - (size_t)bpp] : 0;
        int b = up ? up[x] : 0;
        int c = (up && x >= (size_t)bpp) ? up[x - (size_t)bpp] : 0;
        int pred = 0;
        switch (ft) {
        case 1: pred = a; break;
        case 2: pred = b; break;
        case 3: pred = (a + b) >> 1; break;
        case 4: pred = paeth(a, b, c); break;
        default: pred = 0; break;
        }
        uint8_t v = (uint8_t)(row[x] - pred);
        out[x] = v;
        cost += (unsigned long)(v < 128 ? v : 256 - v);
    }
    return cost;
}

/* ============================================================================================ chunks === */
static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static int write_chunk(FILE *f, const char type[4], const uint8_t *data, size_t len)
{
    uint8_t hdr[8];
    be32(hdr, (uint32_t)len);
    memcpy(hdr + 4, type, 4);
    uint32_t crc = crc_update(0, hdr + 4, 4);
    if (len) crc = crc_update(crc, data, len);
    uint8_t tail[4];
    be32(tail, crc);
    if (fwrite(hdr, 1, 8, f) != 8) return -3;
    if (len && fwrite(data, 1, len, f) != len) return -3;
    if (fwrite(tail, 1, 4, f) != 4) return -3;
    return 0;
}

int render_png_write_rgb(const char *path, const uint8_t *rgb, int w, int h, size_t stride)
{
    if (!path || !rgb || w <= 0 || h <= 0 || stride < (size_t)w * 3) return -1;
    if (!s_crc_ready) crc_init();

    size_t row_len = (size_t)w * 3;
    size_t raw_len = (row_len + 1) * (size_t)h;
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    uint8_t *tmp = (uint8_t *)malloc(row_len * 5);
    if (!raw || !tmp) { free(raw); free(tmp); return -2; }

    /* adaptive filtering */
    for (int y = 0; y < h; y++) {
        const uint8_t *row = rgb + (size_t)y * stride;
        const uint8_t *up = y > 0 ? rgb + (size_t)(y - 1) * stride : NULL;
        int best = 0;
        unsigned long best_cost = 0;
        for (int ft = 0; ft < 5; ft++) {
            unsigned long c = filter_row(ft, row, up, row_len, 3, tmp + row_len * (size_t)ft);
            if (ft == 0 || c < best_cost) { best = ft; best_cost = c; }
        }
        uint8_t *dst = raw + (size_t)y * (row_len + 1);
        dst[0] = (uint8_t)best;
        memcpy(dst + 1, tmp + row_len * (size_t)best, row_len);
    }
    free(tmp);

    /* zlib stream: CMF 0x78 (deflate, 32 KiB window), FLG 0x01 (check bits, fastest) */
    bitw b;
    memset(&b, 0, sizeof b);
    static const uint8_t zhdr[2] = { 0x78, 0x01 };
    bw_bytes(&b, zhdr, 2);
    int rc = deflate_fixed(&b, raw, raw_len);
    uint8_t ad[4];
    be32(ad, adler32(raw, raw_len));
    bw_bytes(&b, ad, 4);
    free(raw);
    if (rc != 0 || b.err) { free(b.buf); return -2; }

    FILE *f = fopen(path, "wb");
    if (!f) { free(b.buf); return -3; }
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    uint8_t ihdr[13];
    be32(ihdr, (uint32_t)w);
    be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8;        /* bit depth */
    ihdr[9] = 2;        /* colour type: RGB */
    ihdr[10] = 0;       /* deflate */
    ihdr[11] = 0;       /* adaptive filtering */
    ihdr[12] = 0;       /* no interlace */
    rc = fwrite(sig, 1, 8, f) == 8 ? 0 : -3;
    if (!rc) rc = write_chunk(f, "IHDR", ihdr, sizeof ihdr);
    if (!rc) rc = write_chunk(f, "IDAT", b.buf, b.len);
    if (!rc) rc = write_chunk(f, "IEND", NULL, 0);
    if (fclose(f) != 0 && !rc) rc = -3;
    free(b.buf);
    return rc;
}
