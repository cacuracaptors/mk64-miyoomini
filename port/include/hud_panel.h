/* hud_panel_miyoo.c: a piece of the HUD, and a panel made of several (see there) */
#ifndef HUD_PANEL_H
#define HUD_PANEL_H
#include <stdint.h>
#include "port_miyoo.h"

#define HUD_PANEL_PIECES 48
#define HUD_PANEL_PIXELS 40960   /* the largest panel, its border included (the map with its markers) */

typedef struct {
    GeArgs a;             /* a rectangle: all of it; two triangles: the texture and the colour */
    int tri;
    int x0, y0, x1, y1;   /* its place on the 640x480 screen */
    float q[6][4];        /* (two triangles) x, y, u, v in texels */
} HudPiece;

typedef struct {
    uint32_t stamp;       /* the last frame that used it */
    int x0, y0, w, h, pw;
    int n;                /* pieces in it now (0: nothing known) */
    HudPiece p[HUD_PANEL_PIECES];
} HudPanel;

/* makes the panel's picture (premultiplied ARGB, h + 2 rows of pw, the picture from 1,1) that of
   the pieces p, touching only what changed; rows r0..r1 were written. 0: it could not */
int hud_panel_update(HudPanel *pn, uint32_t *mem, const HudPiece *const *p, int n, int *r0, int *r1);
void hud_panel_frame(void);   /* once a frame, before any panel */

int port_ge_panel_ok(void);
int port_ge_panel_add(const HudPiece *const *p, int n, int x0, int y0, int x1, int y1);
#endif
