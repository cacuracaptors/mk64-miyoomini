/*
 * hud_panel_miyoo.c -- the race's HUD as a few pictures kept from frame to frame.
 *
 * A panel is a rectangle of the 640x480 screen holding several pieces of the HUD, one over the
 * other. Only the places where a piece changed, came or went are cleared and made again, from
 * all the pieces that touch them. Each rectangular piece is first scaled once to its size on the
 * screen (bilinear, as the 2D engine scales) and kept (a "stamp"): the ten digits, the portraits,
 * the map... so making a place again is only blending. Pieces that are not rectangles (the map's
 * turned markers) are drawn straight from their texture; they are tiny.
 */
#include <stdlib.h>
#include <string.h>
#include "hud_panel.h"
#include "ge_texel.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#else
#include "neon_emu.h"
#endif

/* ---- stamps ---- */
#define STAMPS 512
#define STAMP_BYTES (1536u << 10)   /* all thrown away over this (a fade makes new ones every frame) */
typedef struct { GeArgs a; uint32_t *px; } Stamp;
static Stamp sStamps[STAMPS];
static uint32_t sStampBytes;
static int sStampN;

void hud_panel_frame(void) {
    if (sStampBytes <= STAMP_BYTES && sStampN < STAMPS * 3 / 4)
        return;
    for (int i = 0; i < STAMPS; i++) {
        free(sStamps[i].px);
        sStamps[i].px = NULL;
    }
    sStampBytes = 0;
    sStampN = 0;
}

static uint32_t *stamp_make(const GeArgs *a) {
    const int sw = a->sw, sh = a->sh, dw = a->dw, dh = a->dh;
    uint32_t *src = malloc((size_t) sw * sh * 4), *out = malloc((size_t) dw * dh * 4);
    int *xi = malloc((size_t) dw * 2 * sizeof(int));
    if (!src || !out || !xi) {
        free(src);
        free(out);
        free(xi);
        return NULL;
    }
    for (int y = 0; y < sh; y++) {
        const uint32_t *s = a->px ? a->px + (size_t) ge_wrap(a->sy + y, a->th, a->wv) * a->tw : NULL;
        const uint32_t rc = a->grad == PORT_GE_ROWS ? ge_lerp(a->c0, a->c1, y, sh) : a->c0;
        const uint32_t ro = a->grad == PORT_GE_ROWS ? ge_lerp(a->o0, a->o1, y, sh) : a->o0;
        for (int x = 0; x < sw; x++) {
            const int cols = a->grad == PORT_GE_COLS;
            src[y * sw + x] = ge_texel(s ? s[ge_wrap(a->sx + x, a->tw, a->wu)] : 0, s ? a->mode : PORT_GE_FILL,
                                       cols ? ge_lerp(a->c0, a->c1, x, sw) : rc, cols ? ge_lerp(a->o0, a->o1, x, sw) : ro);
        }
    }
    if (sw == dw && sh == dh) {
        free(out);
        free(xi);
        return src;
    }
    for (int x = 0; x < dw; x++) {   /* the texel to the left of the pixel's centre, and how far past it (8 bits) */
        int p = (int) (((int64_t) (2 * x + 1) * sw * 256) / (2 * dw)) - 128;
        if (p < 0) p = 0;
        if (p > (sw - 1) * 256) p = (sw - 1) * 256;
        xi[2 * x] = p >> 8;
        xi[2 * x + 1] = p & 255;
    }
    for (int y = 0; y < dh; y++) {
        int p = (int) (((int64_t) (2 * y + 1) * sh * 256) / (2 * dh)) - 128;
        if (p < 0) p = 0;
        if (p > (sh - 1) * 256) p = (sh - 1) * 256;
        const uint32_t fy = p & 255;
        const uint32_t *r0 = src + (size_t) (p >> 8) * sw, *r1 = fy ? r0 + sw : r0;
        uint32_t *d = out + (size_t) y * dw;
        for (int x = 0; x < dw; x++) {
            const int i = xi[2 * x], j = xi[2 * x + 1] ? i + 1 : i;
            const uint32_t f = (uint32_t) xi[2 * x + 1];
            d[x] = lerp_px(lerp_px(r0[i], r0[j], f), lerp_px(r1[i], r1[j], f), fy);
        }
    }
    free(src);
    free(xi);
    return out;
}

/* the same picture, the same arguments (as port_ge_overlay_add does) */
static void args_norm(GeArgs *a) {
    a->dx = a->dy = a->layer = 0;
    if (a->grad == PORT_GE_FLAT) {
        a->c1 = a->c0;
        a->o1 = a->o0;
    }
    if (a->mode == PORT_GE_TEX) {
        a->c0 = a->c1 = 0;
    } else if (a->mode == PORT_GE_MOD) {
        a->c0 |= 0xFF000000u;
        a->c1 |= 0xFF000000u;
    } else if (a->mode == PORT_GE_FILL) {
        a->o0 = a->o1 = 0;
    }
    if (a->c0 == a->c1 && a->o0 == a->o1)
        a->grad = PORT_GE_FLAT;
    if (!a->px) {
        a->tw = a->th = a->sx = a->sy = 0;
        a->sw = a->grad == PORT_GE_COLS ? a->dw : 1;
        a->sh = a->grad == PORT_GE_ROWS ? a->dh : 1;
    }
}

static const uint32_t *stamp_get(const GeArgs *in) {
    GeArgs a = *in;
    args_norm(&a);
    if (a.sw < 1 || a.sh < 1 || a.dw < 1 || a.dh < 1 || a.sw * a.sh > 65536 || a.dw * a.dh > HUD_PANEL_PIXELS)
        return NULL;
    uint32_t h = 2166136261u, w;
    for (size_t i = 0; i + 4 <= sizeof a; i += 4) {
        memcpy(&w, (const char *) &a + i, 4);
        h = (h ^ w) * 16777619u;
    }
    h ^= h >> 15;
    Stamp *s = NULL;
    for (int k = 0; k < STAMPS; k++) {
        s = &sStamps[(h + (uint32_t) k) & (STAMPS - 1)];
        if (!s->px)
            break;
        if (!memcmp(&s->a, &a, sizeof a))
            return s->px;
        s = NULL;
    }
    if (!s || !(s->px = stamp_make(&a)))
        return NULL;
    s->a = a;
    sStampN++;
    sStampBytes += (uint32_t) (a.dw * a.dh) * 4;
    return s->px;
}

/* ---- blending (premultiplied, s over d) ---- */
static inline uint32_t over_px(uint32_t d, uint32_t s) {
    const uint32_t ia = 255 - (s >> 24);
    if (!ia)
        return s;
    if (ia == 255 && !s)
        return d;
    uint32_t r = 0;
    for (int k = 0; k < 32; k += 8) {
        uint32_t c = ((s >> k) & 255) + mul255((d >> k) & 255, ia);
        r |= (c > 255 ? 255 : c) << k;
    }
    return r;
}

static void over_row(uint32_t *d, const uint32_t *s, int n) {
    for (; n >= 8; n -= 8, d += 8, s += 8) {
        const uint8x8x4_t a = vld4_u8((const uint8_t *) s);
        const uint64_t al = vget_lane_u64(vreinterpret_u64_u8(a.val[3]), 0);
        if (!al)
            continue;
        if (al == ~0ull) {
            memcpy(d, s, 32);
            continue;
        }
        const uint8x8_t ia = vmvn_u8(a.val[3]);
        uint8x8x4_t b = vld4_u8((const uint8_t *) d);
        for (int k = 0; k < 4; k++) {
            const uint16x8_t x = vmull_u8(b.val[k], ia);
            const uint8x8_t y = vshrn_n_u16(vaddq_u16(vaddq_u16(x, vdupq_n_u16(128)), vshrq_n_u16(vaddq_u16(x, vdupq_n_u16(128)), 8)), 8);
            b.val[k] = vqadd_u8(a.val[k], y);
        }
        vst4_u8((uint8_t *) d, b);
    }
    for (int i = 0; i < n; i++)
        d[i] = over_px(d[i], s[i]);
}

/* ---- two triangles, straight from the texture ---- */
static uint32_t tri_sample(const GeArgs *a, float u, float v) {
    u -= 0.5f;
    v -= 0.5f;
    const int U = (int) (u * 256.0f + 262144.0f) - 262144, V = (int) (v * 256.0f + 262144.0f) - 262144;
    const int iu = U >> 8, iv = V >> 8;
    const int u0 = ge_wrap(iu, a->tw, a->wu), u1 = ge_wrap(iu + 1, a->tw, a->wu);
    const uint32_t *r0 = a->px + (size_t) ge_wrap(iv, a->th, a->wv) * a->tw, *r1 = a->px + (size_t) ge_wrap(iv + 1, a->th, a->wv) * a->tw;
    return lerp_px(lerp_px(ge_texel(r0[u0], a->mode, a->c0, a->o0), ge_texel(r0[u1], a->mode, a->c0, a->o0), U & 255),
                   lerp_px(ge_texel(r1[u0], a->mode, a->c0, a->o0), ge_texel(r1[u1], a->mode, a->c0, a->o0), U & 255), V & 255);
}

static void tri_draw(uint32_t *mem, const HudPanel *pn, const HudPiece *p, const int *r) {
    float k[2][7];   /* per triangle: the two weights' steps and starts, and 1 when it has an area */
    for (int t = 0; t < 2; t++) {
        const float (*q)[4] = &p->q[3 * t];
        const float ax = q[1][0] - q[0][0], ay = q[1][1] - q[0][1], bx = q[2][0] - q[0][0], by = q[2][1] - q[0][1];
        const float det = ax * by - ay * bx;
        k[t][6] = det > 1e-3f || det < -1e-3f;
        if (k[t][6] == 0)
            continue;
        const float id = 1.0f / det;
        k[t][0] = by * id; k[t][1] = -bx * id;    /* weight of vertex 1: dx, dy */
        k[t][2] = -ay * id; k[t][3] = ax * id;    /* weight of vertex 2 */
        k[t][4] = q[0][0];
        k[t][5] = q[0][1];
    }
    for (int y = r[1]; y < r[3]; y++) {
        uint32_t *d = mem + (size_t) (y - pn->y0 + 1) * pn->pw + 1 - pn->x0;
        for (int x = r[0]; x < r[2]; x++)
            for (int t = 0; t < 2; t++) {
                if (k[t][6] == 0)
                    continue;
                const float px = x + 0.5f - k[t][4], py = y + 0.5f - k[t][5];
                const float w1 = px * k[t][0] + py * k[t][1], w2 = px * k[t][2] + py * k[t][3];
                if (w1 < 0 || w2 < 0 || w1 + w2 > 1.0f)
                    continue;
                const float (*q)[4] = &p->q[3 * t];
                const float u = q[0][2] + w1 * (q[1][2] - q[0][2]) + w2 * (q[2][2] - q[0][2]);
                const float v = q[0][3] + w1 * (q[1][3] - q[0][3]) + w2 * (q[2][3] - q[0][3]);
                d[x] = over_px(d[x], tri_sample(&p->a, u, v));
                break;   /* (on the edge they share: once) */
            }
    }
}

/* ---- a panel ---- */
static int meet(int *r, const HudPiece *p) {   /* r cut to the piece; 0: apart */
    if (p->x0 > r[0]) r[0] = p->x0;
    if (p->y0 > r[1]) r[1] = p->y0;
    if (p->x1 < r[2]) r[2] = p->x1;
    if (p->y1 < r[3]) r[3] = p->y1;
    return r[0] < r[2] && r[1] < r[3];
}

int hud_panel_update(HudPanel *pn, uint32_t *mem, const HudPiece *const *p, int n, int *r0, int *r1) {
    int dirty[2 * HUD_PANEL_PIECES + 1][4], nd = 0, area = 0;
    const int whole[4] = { pn->x0, pn->y0, pn->x0 + pn->w, pn->y0 + pn->h };
    *r0 = pn->h + 2;
    *r1 = 0;
    if (n < 1 || n > HUD_PANEL_PIECES)
        return 0;
    if (pn->n) {
        const int m = n > pn->n ? n : pn->n;
        for (int i = 0; i < m; i++) {
            const HudPiece *a = i < pn->n ? &pn->p[i] : NULL, *b = i < n ? p[i] : NULL;
            if (a && b && !memcmp(a, b, sizeof *a))
                continue;
            int box[2][4], k = 0;
            for (int s = 0; s < 2; s++) {
                const HudPiece *q = s ? b : a;
                if (!q)
                    continue;
                memcpy(box[k], whole, sizeof whole);
                if (meet(box[k], q))
                    k++;
            }
            if (k == 2 && box[0][0] < box[1][2] && box[1][0] < box[0][2] && box[0][1] < box[1][3] && box[1][1] < box[0][3]) {
                for (int c = 0; c < 2; c++) {   /* (it moved a little: one rectangle) */
                    if (box[1][c] < box[0][c]) box[0][c] = box[1][c];
                    if (box[1][c + 2] > box[0][c + 2]) box[0][c + 2] = box[1][c + 2];
                }
                k = 1;
            }
            for (int s = 0; s < k; s++) {
                memcpy(dirty[nd++], box[s], sizeof box[s]);
                area += (box[s][2] - box[s][0]) * (box[s][3] - box[s][1]);
            }
        }
        if (!nd)
            goto keep;
    }
    if (!pn->n || area >= pn->w * pn->h) {
        if (!pn->n) {   /* (the border as well) */
            memset(mem, 0, (size_t) pn->pw * (pn->h + 2) * 4);
            *r0 = 0;
            *r1 = pn->h + 2;
        }
        memcpy(dirty[0], whole, sizeof whole);
        nd = 1;
    }
    for (int i = 0; i < nd; i++) {
        const int *d = dirty[i];
        const int a = d[1] - pn->y0 + 1, b = d[3] - pn->y0 + 1;
        if (a < *r0) *r0 = a;
        if (b > *r1) *r1 = b;
        for (int y = a; y < b; y++)
            memset(mem + (size_t) y * pn->pw + d[0] - pn->x0 + 1, 0, (size_t) (d[2] - d[0]) * 4);
        for (int k = 0; k < n; k++) {
            int r[4];
            memcpy(r, d, sizeof r);
            if (!meet(r, p[k]))
                continue;
            if (p[k]->tri) {
                tri_draw(mem, pn, p[k], r);
                continue;
            }
            const uint32_t *s = stamp_get(&p[k]->a);
            if (!s)
                return 0;
            for (int y = r[1]; y < r[3]; y++)
                over_row(mem + (size_t) (y - pn->y0 + 1) * pn->pw + r[0] - pn->x0 + 1,
                         s + (size_t) (y - p[k]->y0) * p[k]->a.dw + r[0] - p[k]->x0, r[2] - r[0]);
        }
    }
keep:
    for (int k = 0; k < n; k++)
        pn->p[k] = *p[k];
    pn->n = n;
    return 1;
}
