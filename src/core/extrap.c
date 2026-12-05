/* extrap.c - the three extrapolation streams (ROW, DET, MICRO) and their letter forms. SPEC 4 and 7.1.
 * Part of the Multi-Galois Field Explorer (MGFE).
 *
 * Streams (SPEC 4): planets [first, first + count) of a chain in chain order; each planet contributes
 *   ROW   its top row (n values; the top row determines the circulant),
 *   DET   det(P) (1 value; the dead planet and any singular planet contribute 0),
 *   MICRO all C(n,2)^2 2x2 minors, row pairs (r1 < r2) lexicographic outer, column pairs (c1 < c2) inner.
 * Value i of the stream belongs to planet first + i / per_planet, slot i % per_planet.
 *
 * MICRO of a circulant (the hot path: 200,000 planets x 36 minors). Entry (r, c) of C(row) is row[(c - r) mod n],
 * so every minor a[r1][c1] a[r2][c2] - a[r1][c2] a[r2][c1] is a difference of two products row[x] row[y]. The
 * n(n+1)/2 distinct products are computed once per planet into a symmetric n x n table P, and each minor is one
 * subtraction of two table entries (n = 4: 10 multiplications per planet instead of 72). Single-limb fields use the
 * inline gf1_* operations (and plain XOR in characteristic 2); nothing is allocated per planet or per value.
 *
 * Letters (SPEC 7.1), from the canonical integer v of each value (gf_canon_mod: Horner over the base-p digits, so
 * no big integers):
 *   mod26     'A' + v mod 26
 *   mod26-a1  '.' for v = 0, else 'A' + ((v - 1) mod 26) = 'A' + ((v mod 26) + 25) mod 26
 *   runes29   rune_latin(v mod 29), 1 or 2 letters; text_src[j] = index of the value that produced letter j.
 *             The stream first stores one rune index per value in the text buffer, then grows the buffer to the
 *             exact letter count and expands it in place from the back (letter positions of value i start at
 *             sum_{j<i} len_j >= i, so no unread rune index is ever overwritten).
 *
 * cyclic is set when the chain is a loop and the stream covers the whole lap (a partial window of a loop is not
 * cyclic: wrapping from its last planet to its first would join planets that are not neighbours).
 *
 * Thread safety: no global state; streams of distinct chains can be built concurrently on a shared gf_field.
 */
#include "extrap.h"
#include "encode.h"
#include "mat.h"

#include <stdlib.h>
#include <string.h>

static const char *const XS_NAMES[XS_COUNT] = {"Matrix Inverse (rows)", "Macro Determinant", "Micro Determinant"};
static const char *const LM_NAMES[LET_COUNT] = {"mod26", "mod26-a1", "runes29"};

const char *xs_name(xs_kind k) { return (unsigned)k < (unsigned)XS_COUNT ? XS_NAMES[k] : "?"; }
const char *letter_mode_name(letter_mode m) { return (unsigned)m < (unsigned)LET_COUNT ? LM_NAMES[m] : "?"; }

/* C(n,2)^2 */
static uint32_t minors_per_planet(uint32_t n)
{
    const uint32_t c = n < 2 ? 0u : n * (n - 1u) / 2u;
    return c * c;
}

/* D[r*MAT_MAX_N + c] = (c - r) mod n: entry (r, c) of the circulant C(row) is row[D[r][c]] (SPEC 2.4) */
static void circ_index_table(uint32_t n, uint8_t *D)
{
    uint32_t r, c;
    for (r = 0; r < n; r++)
        for (c = 0; c < n; c++) D[r * MAT_MAX_N + c] = (uint8_t)(c >= r ? c - r : c + n - r);
}

/* All 2x2 minors of C(row) in SPEC 4.3 order into out (C(n,2)^2 elements). P: scratch of n*n elements (n*n*w
 * limbs) for the products P[x][y] = row[x] row[y]; minor(r1,r2;c1,c2) = P[D[r1][c1]][D[r2][c2]] - P[D[r1][c2]][D[r2][c1]]. */
static void micro_fill(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *out, gf_limb *P, const uint8_t *D)
{
    uint32_t x, y, r1, r2, c1, c2;
    if (F->kind != GF_POLY) {
        for (x = 0; x < n; x++)
            for (y = x; y < n; y++) P[x * n + y] = P[y * n + x] = gf1_mul(F, row[x], row[y]);
        for (r1 = 0; r1 < n; r1++)
            for (r2 = r1 + 1; r2 < n; r2++) {
                const uint8_t *d1 = D + r1 * MAT_MAX_N, *d2 = D + r2 * MAT_MAX_N;
                for (c1 = 0; c1 < n; c1++) {
                    const gf_limb *pa = P + (size_t)d1[c1] * n, *pb = P + d2[c1];   /* P[d1[c1]][.], P[.][d2[c1]] */
                    if (F->p == 2) {
                        for (c2 = c1 + 1; c2 < n; c2++) *out++ = pa[d2[c2]] ^ pb[(size_t)d1[c2] * n];
                    } else {
                        for (c2 = c1 + 1; c2 < n; c2++) *out++ = gf1_sub(F, pa[d2[c2]], pb[(size_t)d1[c2] * n]);
                    }
                }
            }
        return;
    }
    {
        const size_t w = F->w;
        for (x = 0; x < n; x++)
            for (y = x; y < n; y++) {
                gf_mul(F, P + ((size_t)x * n + y) * w, row + x * w, row + y * w);
                if (y != x) memcpy(P + ((size_t)y * n + x) * w, P + ((size_t)x * n + y) * w, sizeof(gf_limb) * w);
            }
        for (r1 = 0; r1 < n; r1++)
            for (r2 = r1 + 1; r2 < n; r2++) {
                const uint8_t *d1 = D + r1 * MAT_MAX_N, *d2 = D + r2 * MAT_MAX_N;
                for (c1 = 0; c1 < n; c1++)
                    for (c2 = c1 + 1; c2 < n; c2++) {
                        gf_sub(F, out, P + ((size_t)d1[c1] * n + d2[c2]) * w, P + ((size_t)d1[c2] * n + d2[c1]) * w);
                        out += w;
                    }
            }
    }
}

/* the same minors without the product table (no scratch memory: fallback when an allocation fails) */
static void micro_direct(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *out, const uint8_t *D)
{
    gf_limb x[GF_MAX_K], y[GF_MAX_K];
    const size_t w = F->w;
    uint32_t r1, r2, c1, c2;
    for (r1 = 0; r1 < n; r1++)
        for (r2 = r1 + 1; r2 < n; r2++) {
            const uint8_t *d1 = D + r1 * MAT_MAX_N, *d2 = D + r2 * MAT_MAX_N;
            for (c1 = 0; c1 < n; c1++)
                for (c2 = c1 + 1; c2 < n; c2++) {
                    gf_mul(F, x, row + d1[c1] * w, row + d2[c2] * w);
                    gf_mul(F, y, row + d1[c2] * w, row + d2[c1] * w);
                    gf_sub(F, out, x, y);
                    out += w;
                }
        }
}

/* One letter code per value: the letter itself (mod26, mod26-a1) or the rune index 0..28 (runes29, expanded later). */
static void letter_codes(const gf_field *F, const gf_limb *v, uint32_t cnt, letter_mode lm, char *out)
{
    uint32_t i;
    if (F->kind != GF_POLY) { /* one limb = the canonical integer */
        switch (lm) {
        case LET_MOD26:
            for (i = 0; i < cnt; i++) out[i] = (char)('A' + v[i] % 26u);
            break;
        case LET_MOD26_A1:
            for (i = 0; i < cnt; i++) out[i] = v[i] ? (char)('A' + (v[i] - 1u) % 26u) : '.';
            break;
        default:
            for (i = 0; i < cnt; i++) out[i] = (char)(v[i] % 29u);
            break;
        }
        return;
    }
    for (i = 0; i < cnt; i++, v += F->w) {
        switch (lm) {
        case LET_MOD26:
            out[i] = (char)('A' + gf_canon_mod(F, v, 26));
            break;
        case LET_MOD26_A1:
            out[i] = gf_is_zero(F, v) ? '.' : (char)('A' + (gf_canon_mod(F, v, 26) + 25u) % 26u);
            break;
        default:
            out[i] = (char)gf_canon_mod(F, v, 29);
            break;
        }
    }
}

/* runes29: text holds one rune index per value (length values); replace it by the transliterations and fill
 * text_src. In place from the back (see the file comment). */
static int expand_runes(xstream *S)
{
    const char *lat[29];
    uint8_t ll[29];
    const uint64_t L = S->length;
    uint64_t total = 0, i, pos;
    uint32_t r;
    char *t;
    for (r = 0; r < 29; r++) {
        lat[r] = rune_latin(r);
        ll[r] = (uint8_t)strlen(lat[r]);
    }
    for (i = 0; i < L; i++) total += ll[(uint8_t)S->text[i]];
    if (total >= (uint64_t)(SIZE_MAX / sizeof(uint64_t))) return GFX_ERR_NOMEM;
    t = (char *)realloc(S->text, (size_t)total + 1);
    if (!t) return GFX_ERR_NOMEM;
    S->text = t;
    S->text_src = (uint64_t *)malloc(sizeof(uint64_t) * (size_t)(total ? total : 1));
    if (!S->text_src) return GFX_ERR_NOMEM;
    pos = total;
    for (i = L; i-- > 0;) {
        const uint8_t code = (uint8_t)t[i];   /* read before anything at index >= i is written */
        const char *s = lat[code];
        uint32_t j;
        pos -= ll[code];
        for (j = 0; j < ll[code]; j++) {
            t[pos + j] = s[j];
            S->text_src[pos + j] = i;
        }
    }
    t[total] = '\0';
    S->text_len = total;
    return GFX_OK;
}

int xstream_build(xstream *S, const chain_t *C, xs_kind kind, letter_mode lm, uint32_t first, uint32_t count,
                  bool keep_values, volatile const int *cancel)
{
    const gf_field *F;
    uint32_t n, w, per, pi;
    uint64_t L;
    gf_limb *buf = NULL, *P = NULL, *scr = NULL;
    uint8_t D[MAT_MAX_N * MAT_MAX_N];
    int rc = GFX_OK;

    if (!S) return GFX_ERR_ARG;
    memset(S, 0, sizeof *S);
    if (!C || !C->F || (unsigned)kind >= (unsigned)XS_COUNT || (unsigned)lm >= (unsigned)LET_COUNT || C->n == 0 ||
        C->n > MAT_MAX_N || (C->count && !C->rows) || first > C->count)
        return GFX_ERR_ARG;
    F = C->F;
    n = C->n;
    w = F->w;
    if (count == 0 || count > C->count - first) count = C->count - first;   /* 0 = all; clamped to the chain */
    per = kind == XS_ROW ? n : kind == XS_DET ? 1u : minors_per_planet(n);
    L = (uint64_t)count * per;

    S->kind = kind;
    S->lmode = lm;
    S->F = F;
    S->n = n;
    S->per_planet = per;
    S->first_planet = first;
    S->planets = count;
    S->length = L;
    S->cyclic = C->status == CH_LOOP && first == 0 && count == C->count && count > 0;

    if (L >= (uint64_t)(SIZE_MAX / 2) || (keep_values && L >= (uint64_t)(SIZE_MAX / sizeof(gf_limb) / w))) goto nomem;
    S->text = (char *)malloc((size_t)L + 1);
    if (!S->text) goto nomem;
    if (keep_values) {
        S->values = (gf_limb *)malloc(sizeof(gf_limb) * w * (size_t)(L ? L : 1));
        if (!S->values) goto nomem;
    }
    if (!keep_values && kind != XS_ROW) { /* one planet's values (ROW reads the chain rows directly) */
        buf = (gf_limb *)malloc(sizeof(gf_limb) * w * (size_t)(per ? per : 1));
        if (!buf) goto nomem;
    }
    if (kind == XS_MICRO) {
        P = (gf_limb *)malloc(sizeof(gf_limb) * w * (size_t)n * n);
        if (!P) goto nomem;
        circ_index_table(n, D);
    } else if (kind == XS_DET) {
        scr = (gf_limb *)malloc(sizeof(gf_limb) * CIRC_SCRATCH_LIMBS(n, w));
        if (!scr) goto nomem;
    }

    for (pi = 0; pi < count; pi++) {
        const uint32_t planet = first + pi;
        const gf_limb *row = chain_row(C, planet);
        gf_limb *dst = S->values ? S->values + (size_t)pi * per * w : buf;
        const gf_limb *src = dst;
        if (cancel && *cancel) {
            rc = GFX_ERR_CANCELLED;
            goto fail;
        }
        switch (kind) {
        case XS_ROW:
            if (S->values) memcpy(dst, row, sizeof(gf_limb) * (size_t)n * w);
            else src = row;
            break;
        case XS_DET:
            /* the dead planet (and any singular planet) contributes 0 (SPEC 4.2) */
            if ((C->flags && (C->flags[planet] & PL_DEAD)) || !circ_det(F, n, row, dst, scr)) gf_set_zero(F, dst);
            break;
        default:
            if (per) micro_fill(F, n, row, dst, P, D);
            break;
        }
        letter_codes(F, src, per, lm, S->text + (size_t)pi * per);
    }
    S->text[L] = '\0';
    S->text_len = L;
    if (lm == LET_RUNES29) {
        rc = expand_runes(S);
        if (rc != GFX_OK) goto fail;
    }
    free(buf);
    free(P);
    free(scr);
    return GFX_OK;

nomem:
    rc = GFX_ERR_NOMEM;
fail:
    free(buf);
    free(P);
    free(scr);
    xstream_free(S);
    return rc;
}

void xstream_free(xstream *S)
{
    if (!S) return;
    free(S->values);
    free(S->text);
    free(S->text_src);
    memset(S, 0, sizeof *S);
}

void xstream_locate(const xstream *S, uint64_t text_pos, uint32_t *planet, uint32_t *slot)
{
    uint32_t pl = 0, sl = 0;
    if (S) {
        pl = S->first_planet;
        if (S->text_len && S->per_planet && S->text) {
            /* positions past the end wrap around (cyclic searches report wrapped words) */
            const uint64_t pos = text_pos < S->text_len ? text_pos : text_pos % S->text_len;
            const uint64_t vi = S->text_src ? S->text_src[pos] : pos;
            pl = S->first_planet + (uint32_t)(vi / S->per_planet);
            sl = (uint32_t)(vi % S->per_planet);
        }
    }
    if (planet) *planet = pl;
    if (slot) *slot = sl;
}

bool xstream_window_aligned(const xstream *S, uint64_t pos, uint64_t len)
{
    uint64_t e;
    if (!S || !S->text_src || len == 0) return true;            /* letters map 1:1 to values */
    if (pos >= S->text_len || len > S->text_len) return false;
    /* the first letter starts its rune (the text itself starts with a rune) */
    if (pos > 0 && S->text_src[pos - 1] == S->text_src[pos]) return false;
    e = pos + len;                                               /* one past the last letter */
    if (e > S->text_len) {
        if (!S->cyclic) return false;
        e -= S->text_len;                                        /* a word that wraps from the end to the start */
    }
    /* the last letter ends its rune: the text ends there or the next letter starts another rune */
    return e == S->text_len || S->text_src[e] != S->text_src[e - 1];
}

/* ------------------------------------------------------------------------------------------------
 * one-planet helpers (inspector)
 * ---------------------------------------------------------------------------------------------- */
#define EXTRAP_STACK_LIMBS 4096u   /* 16 KB of stack scratch before falling back to the heap */

void extrap_det_of_row(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *det)
{
    gf_limb stack_scr[EXTRAP_STACK_LIMBS];
    gf_limb *scr;
    size_t need;
    if (!F || !det) return;
    if (!row || n == 0 || n > MAT_MAX_N) {
        gf_set_zero(F, det);
        return;
    }
    need = CIRC_SCRATCH_LIMBS(n, F->w);
    scr = need <= EXTRAP_STACK_LIMBS ? stack_scr : (gf_limb *)malloc(sizeof(gf_limb) * need);
    if (!scr) { /* out of memory: no way to report it through this interface */
        gf_set_zero(F, det);
        return;
    }
    if (!circ_det(F, n, row, det, scr)) gf_set_zero(F, det);
    if (scr != stack_scr) free(scr);
}

void extrap_micro_of_row(const gf_field *F, uint32_t n, const gf_limb *row, gf_limb *out)
{
    gf_limb stack_P[EXTRAP_STACK_LIMBS];
    uint8_t D[MAT_MAX_N * MAT_MAX_N];
    gf_limb *P;
    size_t need;
    if (!F || !row || !out || n < 2 || n > MAT_MAX_N) return;
    circ_index_table(n, D);
    need = (size_t)n * n * F->w;
    P = need <= EXTRAP_STACK_LIMBS ? stack_P : (gf_limb *)malloc(sizeof(gf_limb) * need);
    if (!P) {
        micro_direct(F, n, row, out, D);
        return;
    }
    micro_fill(F, n, row, out, P, D);
    if (P != stack_P) free(P);
}

int extrap_letters(const gf_field *F, const gf_limb *a, letter_mode lm, char *buf, size_t n)
{
    char t[4];
    const char *s = t;
    size_t len, i;
    if (!buf || n == 0) return 0;
    buf[0] = '\0';
    if (!F || !a || (unsigned)lm >= (unsigned)LET_COUNT) return 0;
    switch (lm) {
    case LET_MOD26:
        t[0] = (char)('A' + gf_canon_mod(F, a, 26));
        t[1] = '\0';
        break;
    case LET_MOD26_A1:
        t[0] = gf_is_zero(F, a) ? '.' : (char)('A' + (gf_canon_mod(F, a, 26) + 25u) % 26u);
        t[1] = '\0';
        break;
    default:
        s = rune_latin(gf_canon_mod(F, a, 29));
        break;
    }
    len = strlen(s);
    if (len > n - 1) len = n - 1;
    for (i = 0; i < len; i++) buf[i] = s[i];
    buf[len] = '\0';
    return (int)len;
}
