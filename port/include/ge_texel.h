/* the texels of the 2D engine's pieces (video_miyoo.c) and of the HUD's panels (hud_panel_miyoo.c) */
#ifndef GE_TEXEL_H
#define GE_TEXEL_H
#include <stdint.h>
#include "port_miyoo.h"

static inline uint32_t mul255(uint32_t a, uint32_t b) {
    const uint32_t x = a * b + 128;
    return (x + (x >> 8)) >> 8;
}

/* one texel as the cores would blend it, premultiplied: c the vertex colour, o the offset */
static inline uint32_t ge_texel(uint32_t t, int mode, uint32_t c, uint32_t o) {
    uint32_t a = t >> 24, r = (t >> 16) & 255, g = (t >> 8) & 255, b = t & 255;
    const uint32_t cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255, ca = c >> 24;
    switch (mode) {
        case PORT_GE_FILL:
            r = cr; g = cg; b = cb; a = ca;
            break;
        case PORT_GE_MOD:
        case PORT_GE_MODA:
            r = mul255(r, cr);
            g = mul255(g, cg);
            b = mul255(b, cb);
            if (mode == PORT_GE_MODA)
                a = mul255(a, ca);
            break;
        case PORT_GE_DECAL:
            r = mul255(cr, 255 - a) + mul255(r, a);
            g = mul255(cg, 255 - a) + mul255(g, a);
            b = mul255(cb, 255 - a) + mul255(b, a);
            a = ca;
            break;
        default:
            break;
    }
    if (o && mode != PORT_GE_FILL) {
        r += (o >> 16) & 255;
        g += (o >> 8) & 255;
        b += o & 255;
        if (r > 255) r = 255;
        if (g > 255) g = 255;
        if (b > 255) b = 255;
    }
    if (a != 255) {
        r = mul255(r, a);
        g = mul255(g, a);
        b = mul255(b, a);
    }
    return a << 24 | r << 16 | g << 8 | b;
}

/* a texel coordinate outside the texture, as the cores read it */
static inline int ge_wrap(int i, int n, int mode) {
    if (i >= 0 && i < n)
        return i;
    if (mode == PORT_GE_CLAMP)
        return i < 0 ? 0 : n - 1;
    if (mode == PORT_GE_MIRROR) {
        int k = i % (2 * n);
        if (k < 0)
            k += 2 * n;
        return k < n ? k : 2 * n - 1 - k;
    }
    int k = i % n;
    return k < 0 ? k + n : k;
}

/* the vertex colour at step k of n (the gradient's rows or columns, at their centres) */
static inline uint32_t ge_lerp(uint32_t c0, uint32_t c1, int k, int n) {
    if (c0 == c1 || n <= 1)
        return c0;
    const uint32_t f = (uint32_t) ((2 * k + 1) * 256 / (2 * n)), g = 256 - f;
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8)
        r |= ((((c0 >> s) & 255) * g + ((c1 >> s) & 255) * f + 128) >> 8) << s;
    return r;
}

/* between two premultiplied pixels */
static inline uint32_t lerp_px(uint32_t a, uint32_t b, uint32_t f) {   /* f 0..256 */
    const uint32_t m = 0x00FF00FFu, g = 256 - f;
    const uint32_t rb = (((a & m) * g + (b & m) * f + 0x00800080u) >> 8) & m;
    const uint32_t ag = ((a >> 8) & m) * g + ((b >> 8) & m) * f + 0x00800080u;
    return rb | (ag & ~m);
}

#endif
