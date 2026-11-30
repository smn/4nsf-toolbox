/* gfx.h: anti-aliased drawing into an RGB565 frame buffer. Portable, so the
 * look of lines, cards and pictograms can be checked on the host (test/). */
#ifndef GFX_H
#define GFX_H
#include <stdint.h>

void gfx_target(uint16_t *px, int w, int h);            /* also resets the clip to the whole buffer */
void gfx_clip(int x0, int y0, int x1, int y1);
static inline uint16_t gfx_rgb(int r, int g, int b) { return (uint16_t) (((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)); }

/* alpha is 0..32 everywhere */
void gfx_line(float x0, float y0, float x1, float y1, float width, uint16_t col, int alpha);   /* round caps */
void gfx_disc(float cx, float cy, float r, uint16_t col, int alpha);
void gfx_ring(float cx, float cy, float r, float width, uint16_t col, int alpha);
void gfx_poly(const float *xy, int n, uint16_t col, int alpha);                                 /* n <= 12 points */
void gfx_rrect(int x, int y, int w, int h, int rad, uint16_t col, int alpha);

/* manoeuvre pictogram in a size x size box around (cx, cy); type/mod are the
 * M_ and D_ values of navcore.h, angle the real exit angle for roundabouts */
void gfx_glyph(float cx, float cy, float size, int type, int mod, int angle, uint16_t col);
void gfx_lane(float cx, float cy, float size, float maxw, unsigned dirs, uint16_t col);     /* one lane's arrows, centred */
/* the position marker: a white disc with a chevron pointing to heading (degrees, 0 = up) */
void gfx_puck(float cx, float cy, float heading, uint16_t chevron);

#endif
