/* gfx.c: anti-aliased primitives on RGB565. Per-pixel work is integer only
 * (the device has no FPU); floats are used once per primitive for set-up. */
#include <math.h>
#include <stdlib.h>
#include "navcore.h"
#include "gfx.h"

static uint16_t *g_px;
static int g_w, g_h, g_cx0, g_cy0, g_cx1, g_cy1;

void gfx_target(uint16_t *px, int w, int h)
{
    g_px = px; g_w = w; g_h = h;
    g_cx0 = 0; g_cy0 = 0; g_cx1 = w; g_cy1 = h;
}

void gfx_clip(int x0, int y0, int x1, int y1)
{
    g_cx0 = x0 < 0 ? 0 : x0; g_cy0 = y0 < 0 ? 0 : y0;
    g_cx1 = x1 > g_w ? g_w : x1; g_cy1 = y1 > g_h ? g_h : y1;
}

static inline void put(uint16_t *p, uint16_t s, int a)     /* a: 0..32 */
{
    if (a >= 32) { *p = s; return; }
    if (a <= 0) return;
    uint32_t d = *p;
    uint32_t D = (d | (d << 16)) & 0x07E0F81F, S = ((uint32_t) s | ((uint32_t) s << 16)) & 0x07E0F81F;
    uint32_t R = (D + (((S - D) * (uint32_t) a) >> 5)) & 0x07E0F81F;
    *p = (uint16_t) (R | (R >> 16));
}

static unsigned isqrt(unsigned v)
{
    unsigned r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return r;
}

/* a capsule: all points within width/2 of the segment */
void gfx_line(float x0, float y0, float x1, float y1, float width, uint16_t col, int alpha)
{
    float dx = x1 - x0, dy = y1 - y0, len = (float) sqrt(dx * dx + dy * dy), r = width * 0.5f;
    int ux = len > 0.001f ? (int) (dx / len * 16384.0f) : 16384, uy = len > 0.001f ? (int) (dy / len * 16384.0f) : 0;
    int len8 = (int) (len * 256.0f), r8 = (int) (r * 256.0f), lim = r8 + 256;
    int bx0 = (int) floor((x0 < x1 ? x0 : x1) - r - 1), bx1 = (int) ceil((x0 > x1 ? x0 : x1) + r + 1);
    int by0 = (int) floor((y0 < y1 ? y0 : y1) - r - 1), by1 = (int) ceil((y0 > y1 ? y0 : y1) + r + 1);
    int ax4 = (int) (x0 * 16.0f), ay4 = (int) (y0 * 16.0f);
    if (bx0 < g_cx0) bx0 = g_cx0;
    if (by0 < g_cy0) by0 = g_cy0;
    if (bx1 > g_cx1) bx1 = g_cx1;
    if (by1 > g_cy1) by1 = g_cy1;
    if (bx0 >= bx1 || by0 >= by1 || alpha <= 0) return;
    if (bx1 - bx0 > 4000 || by1 - by0 > 4000) return;
    for (int y = by0; y < by1; y++) {
        int py = y * 16 + 8 - ay4, pxs = bx0 * 16 + 8 - ax4;
        int along = pxs * ux + py * uy, perp = pxs * uy - py * ux;      /* Q18 */
        uint16_t *row = g_px + y * g_w;
        for (int x = bx0; x < bx1; x++, along += ux * 16, perp -= -uy * 16) {
            int al = along >> 10, pe = perp >> 10, d;                   /* Q8 pixels */
            if (pe < 0) pe = -pe;
            if (pe >= lim) continue;
            if (al < 0 || al > len8) {
                int ex = al < 0 ? -al : al - len8;
                if (ex >= lim) continue;
                d = (int) isqrt((unsigned) (ex * ex + pe * pe));
            } else d = pe;
            int cov = r8 + 128 - d;                                     /* Q8, full at >= 256 */
            if (cov <= 0) continue;
            put(row + x, col, cov >= 256 ? alpha : (cov * alpha) >> 8);
        }
    }
}

void gfx_disc(float cx, float cy, float r, uint16_t col, int alpha)
{
    gfx_line(cx, cy, cx, cy, r * 2.0f, col, alpha);
}

void gfx_ring(float cx, float cy, float r, float width, uint16_t col, int alpha)
{
    float o = r + width * 0.5f + 1;
    int bx0 = (int) floor(cx - o), bx1 = (int) ceil(cx + o), by0 = (int) floor(cy - o), by1 = (int) ceil(cy + o);
    int cx4 = (int) (cx * 16.0f), cy4 = (int) (cy * 16.0f), r8 = (int) (r * 256.0f), h8 = (int) (width * 128.0f);
    if (bx0 < g_cx0) bx0 = g_cx0;
    if (by0 < g_cy0) by0 = g_cy0;
    if (bx1 > g_cx1) bx1 = g_cx1;
    if (by1 > g_cy1) by1 = g_cy1;
    for (int y = by0; y < by1; y++) {
        int dy = y * 16 + 8 - cy4;
        uint16_t *row = g_px + y * g_w;
        for (int x = bx0; x < bx1; x++) {
            int dx = x * 16 + 8 - cx4;
            int d = (int) isqrt((unsigned) (dx * dx + dy * dy) << 8) - r8;      /* Q8 distance from the circle */
            if (d < 0) d = -d;
            int cov = h8 + 128 - d;
            if (cov <= 0) continue;
            put(row + x, col, cov >= 256 ? alpha : (cov * alpha) >> 8);
        }
    }
}

/* small polygons (arrow heads, the chevron): 4x4 samples per pixel, even-odd */
void gfx_poly(const float *xy, int n, uint16_t col, int alpha)
{
    int px[12], py[12], slope[12];
    float minx = xy[0], maxx = xy[0], miny = xy[1], maxy = xy[1];
    if (n > 12) n = 12;
    for (int i = 0; i < n; i++) {
        px[i] = (int) (xy[2 * i] * 256.0f); py[i] = (int) (xy[2 * i + 1] * 256.0f);
        if (xy[2 * i] < minx) minx = xy[2 * i];
        if (xy[2 * i] > maxx) maxx = xy[2 * i];
        if (xy[2 * i + 1] < miny) miny = xy[2 * i + 1];
        if (xy[2 * i + 1] > maxy) maxy = xy[2 * i + 1];
    }
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n, dy = py[j] - py[i];
        slope[i] = dy ? (int) (((int64_t) (px[j] - px[i]) * 4096) / dy) : 0;    /* Q12 */
    }
    int bx0 = (int) floor(minx), bx1 = (int) ceil(maxx) + 1, by0 = (int) floor(miny), by1 = (int) ceil(maxy) + 1;
    if (bx0 < g_cx0) bx0 = g_cx0;
    if (by0 < g_cy0) by0 = g_cy0;
    if (bx1 > g_cx1) bx1 = g_cx1;
    if (by1 > g_cy1) by1 = g_cy1;
    for (int y = by0; y < by1; y++) {
        uint16_t *row = g_px + y * g_w;
        for (int x = bx0; x < bx1; x++) {
            int hits = 0;
            for (int sy = 0; sy < 4; sy++) {
                int yy = y * 256 + 32 + sy * 64;
                for (int sx = 0; sx < 4; sx++) {
                    int xx = x * 256 + 32 + sx * 64, in = 0;
                    for (int i = 0; i < n; i++) {
                        int j = (i + 1) % n;
                        if ((py[i] > yy) != (py[j] > yy) && xx < px[i] + (((yy - py[i]) * slope[i]) >> 12)) in ^= 1;
                    }
                    hits += in;
                }
            }
            if (hits) put(row + x, col, (hits * alpha) >> 4);
        }
    }
}

void gfx_rrect(int x, int y, int w, int h, int rad, uint16_t col, int alpha)
{
    if (rad * 2 > w) rad = w / 2;
    if (rad * 2 > h) rad = h / 2;
    for (int yy = y; yy < y + h; yy++) {
        if (yy < g_cy0 || yy >= g_cy1) continue;
        uint16_t *row = g_px + yy * g_w;
        int cyc = yy < y + rad ? y + rad : yy >= y + h - rad ? y + h - rad - 1 : -1;     /* corner row? */
        for (int xx = x; xx < x + w; xx++) {
            if (xx < g_cx0 || xx >= g_cx1) continue;
            int cxc = xx < x + rad ? x + rad : xx >= x + w - rad ? x + w - rad - 1 : -1;
            if (cyc >= 0 && cxc >= 0) {
                int dx = (xx - cxc) * 16, dy = (yy - cyc) * 16;
                int d = (int) isqrt((unsigned) (dx * dx + dy * dy) << 8);      /* Q8 */
                int cov = rad * 256 + 128 - d;
                if (cov <= 0) continue;
                put(row + xx, col, cov >= 256 ? alpha : (cov * alpha) >> 8);
            } else put(row + xx, col, alpha);
        }
    }
}

/* ---- pictograms -------------------------------------------------------------- */
#define PI 3.14159265f

static void head(float x, float y, float dx, float dy, float s, uint16_t col, int alpha)
{
    /* arrow head with its base centre at (x, y), pointing along (dx, dy) */
    float l = s * 0.30f, w = s * 0.21f;
    float p[6] = { x + dx * l, y + dy * l, x - dy * w, y + dx * w, x + dy * w, y - dx * w };
    gfx_poly(p, 3, col, alpha);
}

/* a stem from the bottom that bends to `deg` (0 = straight on, + = right);
 * hd = 0 leaves the arrow head off (the road not taken at a fork) */
static void bent_arrow(float cx, float cy, float s, float deg, float shift, int hd, uint16_t col, int alpha)
{
    float w = s * 0.14f, a = deg * PI / 180.0f, dx = (float) sin(a), dy = (float) -cos(a);
    float xs = cx + shift, y0 = cy + s * 0.42f;
    int sharp = deg > 100 || deg < -100;
    if (deg > -1 && deg < 1) {
        float top = cy - s * (hd ? 0.16f : 0.40f);
        gfx_line(xs, y0, xs, top, w, col, alpha);
        if (hd) head(xs, top, 0, -1, s, col, alpha);
        return;
    }
    float ey = cy + (sharp ? -s * 0.27f : s * 0.06f);                            /* elbow */
    float rr = s * (sharp ? 0.08f : 0.13f), arm = s * (sharp ? 0.25f : hd ? 0.20f : 0.42f);
    float ax = xs, ay = ey + rr, bx = xs + dx * rr, by = ey + dy * rr;
    float lx = ax, ly = ay;
    gfx_line(xs, y0, ax, ay, w, col, alpha);
    for (int i = 1; i <= 6; i++) {                                               /* rounded corner */
        float t = i / 6.0f, u = 1 - t;
        float qx = u * u * ax + 2 * u * t * xs + t * t * bx, qy = u * u * ay + 2 * u * t * ey + t * t * by;
        gfx_line(lx, ly, qx, qy, w, col, alpha);
        lx = qx; ly = qy;
    }
    float tx = xs + dx * (rr + arm), ty = ey + dy * (rr + arm);
    gfx_line(bx, by, tx, ty, w, col, alpha);
    if (hd) head(tx, ty, dx, dy, sharp ? s * 0.72f : s, col, alpha);
}

static float mod_deg(int mod)
{
    switch (mod) {
    case D_SHARP_LEFT: return -135;
    case D_LEFT: return -90;
    case D_SLIGHT_LEFT: return -42;
    case D_SLIGHT_RIGHT: return 42;
    case D_RIGHT: return 90;
    case D_SHARP_RIGHT: return 135;
    default: return 0;
    }
}

void gfx_glyph(float cx, float cy, float s, int type, int mod, int angle, uint16_t col)
{
    float w = s * 0.14f;
    int dim = 11;                                   /* the road not taken */
    if (type == M_ARRIVE) {
        gfx_ring(cx, cy, s * 0.26f, w, col, 32);
        gfx_disc(cx, cy, s * 0.10f, col, 32);
        return;
    }
    if (type == M_ROUNDABOUT) {
        float r = s * 0.20f, ccy = cy - s * 0.04f, a = angle * PI / 180.0f;
        float dx = (float) sin(a), dy = (float) -cos(a);
        gfx_line(cx, cy + s * 0.44f, cx, ccy + r, w, col, 32);
        gfx_ring(cx, ccy, r, w * 0.85f, col, 32);
        gfx_line(cx + dx * r, ccy + dy * r, cx + dx * (r + s * 0.10f), ccy + dy * (r + s * 0.10f), w, col, 32);
        head(cx + dx * (r + s * 0.10f), ccy + dy * (r + s * 0.10f), dx, dy, s * 0.72f, col, 32);
        return;
    }
    if (mod == D_UTURN) {
        float r = s * 0.17f, top = cy - s * 0.12f, lx = cx + r, ly = top;
        gfx_line(cx + r, cy + s * 0.42f, cx + r, top, w, col, 32);
        for (int i = 1; i <= 10; i++) {
            float t = i * PI / 10.0f, qx = cx + r * (float) cos(t), qy = top - r * (float) sin(t);
            gfx_line(lx, ly, qx, qy, w, col, 32);
            lx = qx; ly = qy;
        }
        gfx_line(cx - r, top, cx - r, cy + s * 0.08f, w, col, 32);
        head(cx - r, cy + s * 0.08f, 0, 1, s, col, 32);
        return;
    }
    if (type == M_FORK || type == M_OFFRAMP || type == M_ONRAMP) {
        int right = mod >= D_SLIGHT_RIGHT, straight = mod == D_STRAIGHT || mod == D_NONE;
        float take = straight ? 0 : right ? 38.0f : -38.0f;
        float other = type == M_FORK ? (straight ? 38.0f : -take) : 0;
        float sh = straight || type == M_FORK ? 0 : right ? -s * 0.08f : s * 0.08f;
        bent_arrow(cx, cy, s, other, sh, 0, col, dim);
        bent_arrow(cx, cy, s, take, sh, 1, col, 32);
        return;
    }
    {
        float deg = mod_deg(mod);
        int sharp = deg > 100 || deg < -100;
        float sh = deg == 0 ? 0 : -(deg > 0 ? 1 : -1) * s * (sharp ? 0.22f : 0.12f);
        bent_arrow(cx, cy, s, deg, sh, 1, col, 32);
    }
}

/* The arrows of one lane (dirs: bits 1 << D_xxx) on one shared stem, the
 * whole centred on cx and drawn smaller if it would be wider than maxw. */
void gfx_lane(float cx, float cy, float s, float maxw, unsigned dirs, uint16_t col)
{
    /* how far each arrow reaches sideways from the middle of the stem, in parts of s */
    static const float reach[9] = { 0, 0, 0.39f, 0.63f, 0.42f, 0.21f, 0.42f, 0.63f, 0.39f };
    float l = 0.07f, r = 0.07f, xs;
    dirs &= 0x1FE;
    if (dirs == 1 << D_UTURN) { gfx_glyph(cx + s * 0.07f, cy, s, M_TURN, D_UTURN, 0, col); return; }
    dirs &= ~(1u << D_UTURN);
    if (!dirs) dirs = 1 << D_STRAIGHT;
    for (int m = D_SHARP_LEFT; m <= D_SHARP_RIGHT; m++) {
        if (!(dirs & (1 << m))) continue;
        if (m <= D_STRAIGHT && reach[m] > l) l = reach[m];
        if (m >= D_STRAIGHT && reach[m] > r) r = reach[m];
    }
    if ((l + r) * s > maxw) s = maxw / (l + r);
    xs = cx + (l - r) * s / 2;
    for (int m = D_SHARP_LEFT; m <= D_SHARP_RIGHT; m++)
        if (dirs & (1 << m)) bent_arrow(xs, cy, s, mod_deg(m), 0, 1, col, 32);
}

void gfx_puck(float cx, float cy, float heading, uint16_t chevron)
{
    static const float shape[4][2] = { { 0, -8.5f }, { 6.8f, 6.2f }, { 0, 2.6f }, { -6.8f, 6.2f } };
    float a = heading * PI / 180.0f, c = (float) cos(a), s = (float) sin(a), p[8];
    gfx_disc(cx, cy + 1.5f, 15.5f, 0x0000, 7);                 /* soft shadow */
    gfx_disc(cx, cy, 13.5f, 0xFFFF, 32);
    for (int i = 0; i < 4; i++) {
        p[2 * i] = cx + shape[i][0] * c - shape[i][1] * s;
        p[2 * i + 1] = cy + shape[i][0] * s + shape[i][1] * c;
    }
    gfx_poly(p, 4, chevron, 32);
}
