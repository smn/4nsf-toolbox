/*
 * navclient: a serverless turn-by-turn navigation client for the 4NSF.
 * Raster map tiles, routes and geocoding come straight from web services
 * over the phone's data link (TLS through mbedTLS); guidance, map matching
 * and voice run on the device. See Devkit/navclient/README.md.
 *
 * main.c: the window, drawing and input, and the glue between the modules.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"
#include "gfx.h"
#include "vmap.h"

#define PI 3.14159265358979323846

/* ---- state ------------------------------------------------------------------- */
static HWND g_wnd;
static int W = 480, H = 272;
static HDC g_dc;
static HBITMAP g_dib;
static uint16_t *g_fb;                  /* W x H, RGB565, top-down */
static uint16_t *g_map;                 /* MS x MS north-up map for the rotated view */
static int MS;
static HFONT f_tiny, f_small, f_med, f_bold, f_num, f_big;

enum { SCR_MAP, SCR_MENU, SCR_KEYS, SCR_RESULTS, SCR_STEPS, SCR_SAVED };
static int g_saved_page;
/* obstructions on the route, nearest first (traffic.c) */
static jam_t g_jams[6];
static int g_njams;
static int g_screen = SCR_MAP;

/* view */
#define CAR_AT 77                       /* while guiding the car sits this far down the screen, in percent */
#define CARD_W 240                      /* width of the instruction card at the top left */
/* ... and sideways in the middle of the open strip between the instruction
 * card on the left and the round buttons on the right, so that the road ahead
 * runs up beside the card instead of under it */
#define CAR_X ((6 + CARD_W + W - 54) / 2)
static uint32_t v_wx, v_wy;             /* world position at the anchor point */
static int v_zoom, v_follow = 1, v_rot, v_userzoom, v_zoom_want, v_zoom_votes;
static int g_ax, g_ay, g_cos = 65536, g_sin = 0;

/* position */
static gps_t g_gps;
static double p_lat, p_lon;
static uint32_t p_wx, p_wy;
static float p_heading;
static int g_gps_count, g_ticks;

/* route and guidance */
static route_t *g_route;
static guide_t g_guide;
static int g_guiding, g_req_id, g_req_busy;
static dest_t g_dest;
static DWORD g_last_reroute, g_arrived_at;
static utter_t g_last_utter;

/* misc UI */
static char g_toast[200];
static DWORD g_toast_until;
static int g_pin;
static uint32_t pin_wx, pin_wy;
static wchar_t g_text[100];             /* keyboard input */
static int g_keys_sym, g_steps_page;
static place_t g_places[5];
/* suggestions while typing: asked 0.6 s after the last key, one request at a time */
static place_t g_sugg[2];
static int g_nsugg, g_sugg_busy;
static char g_sugg_for[300];
static void sugg_touch(void);
static int g_nplaces;

typedef struct { int id, x, y, w, h; } btn_t;
static btn_t g_btn[64];
static int g_nbtn, g_down_btn = -1;
static int g_drag, g_panned, g_down_x, g_down_y;
static RECT g_blk[16];
static int g_nblk;
static uint32_t g_drag_wx, g_drag_wy;

enum { B_MENU = 1, B_ZIN, B_ZOUT, B_CENTER, B_GO, B_NOPIN, B_MUTE, B_TRAFFIC,
       SV_ROW = 400, SV_STAR = 410, SV_PREV = 420, SV_NEXT, SV_BACK, M_SAVED,
       M_DEST = 20, M_STOP, M_VOICE, M_NIGHT, M_HEAD, M_REPEAT, M_BACK, M_EXIT, M_OVERVIEW, M_STEPS,
       S_PREV = 40, S_NEXT, S_BACK,
       K_KEY = 100, K_BKSP = 200, K_SPACE, K_SYM, K_SEARCH, K_CANCEL, R_PLACE = 300, R_CANCEL = 310, K_SUGG = 320 };

/* ---- small helpers ----------------------------------------------------------- */
static void update_night(void);

static void toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_toast, sizeof g_toast, fmt, ap);
    va_end(ap);
    g_toast_until = GetTickCount() + 6000;
    nlog("toast: %s", g_toast);
    InvalidateRect(g_wnd, NULL, FALSE);
}

static COLORREF rgb(int r, int g, int b) { return RGB(r, g, b); }
#define C_CARD   gfx_rgb(22, 24, 28)
#define C_WHITE  0xFFFF
#define C_BLUE   gfx_rgb(36, 128, 255)

static void fill(int x, int y, int w, int h, COLORREF c)
{
    gfx_rrect(x, y, w, h, 0, gfx_rgb(GetRValue(c), GetGValue(c), GetBValue(c)), 32);
}

static void text(int x, int y, int w, int h, HFONT f, COLORREF c, const char *utf8, UINT flags)
{
    wchar_t ws[260];
    RECT r = { x, y, x + w, y + h };
    to_wide(utf8, ws, 260);
    SelectObject(g_dc, f);
    SetTextColor(g_dc, c);
    SetBkMode(g_dc, TRANSPARENT);
    DrawTextW(g_dc, ws, -1, &r, flags | DT_SINGLELINE | DT_NOPREFIX);
}

static int text_w(HFONT f, const char *utf8)
{
    wchar_t ws[260];
    SIZE sz = { 0, 0 };
    to_wide(utf8, ws, 260);
    SelectObject(g_dc, f);
    GetTextExtentPoint32W(g_dc, ws, (int) wcslen(ws), &sz);
    return sz.cx;
}

/* parts of the map screen that belong to a card: no panning or pin there */
static void block(int x, int y, int w, int h)
{
    if (g_nblk < 16) { RECT r = { x, y, x + w, y + h }; g_blk[g_nblk++] = r; }
}

/* a floating dark card with a soft shadow */
static void card(int x, int y, int w, int h, int rad)
{
    gfx_rrect(x + 1, y + 3, w, h, rad, 0x0000, 6);
    gfx_rrect(x, y, w, h, rad, C_CARD, 29);
    block(x, y, w, h);
}

static void button(int id, int x, int y, int w, int h, const char *label, HFONT f, int enabled)
{
    int down = g_down_btn == id;
    gfx_rrect(x, y, w, h, 9, down ? gfx_rgb(36, 110, 220) : gfx_rgb(40, 44, 52), 32);
    text(x + 4, y, w - 8, h, f, enabled ? rgb(240, 240, 240) : rgb(105, 108, 114), label, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
    if (enabled && g_nbtn < 64) { btn_t b = { id, x, y, w, h }; g_btn[g_nbtn++] = b; }
}

/* a round button floating on the map; the caller draws the symbol */
static void map_button(int id, int cx, int cy)
{
    int down = g_down_btn == id;
    gfx_disc(cx + 0.5f, cy + 2.5f, 21, 0x0000, 6);
    gfx_disc(cx, cy, 20, down ? gfx_rgb(36, 110, 220) : C_CARD, 29);
    block(cx - 22, cy - 22, 44, 44);
    if (g_nbtn < 64) { btn_t b = { id, cx - 22, cy - 22, 44, 44 }; g_btn[g_nbtn++] = b; }
}

static void fmt_dist(float m, char *out, int n)
{
    if (m >= 10000) snprintf(out, n, "%d km", (int) (m / 1000 + 0.5f));
    else if (m >= 1000) snprintf(out, n, "%d.%d km", (int) (m / 1000), ((int) (m / 100)) % 10);
    else if (m >= 100) snprintf(out, n, "%d m", ((int) (m + 25) / 50) * 50);
    else snprintf(out, n, "%d m", ((int) (m + 5) / 10) * 10);
}

/* ---- road numbers and names -------------------------------------------------- */
/* "A 12; E 35" -> "A12" */
static void first_ref(const char *ref, char *out, int n)
{
    int o = 0;
    for (; *ref && *ref != ';' && *ref != ',' && o < n - 1; ref++)
        if (*ref != ' ') out[o++] = *ref;
    out[o] = 0;
}

static int looks_like_ref(const char *s, int len)
{
    int digit = 0;
    if (len < 2 || len > 9 || !(s[0] >= 'A' && s[0] <= 'Z')) return 0;
    for (int i = 0; i < len; i++) {
        if (s[i] >= '0' && s[i] <= '9') digit = 1;
        else if (!(s[i] >= 'A' && s[i] <= 'Z') && s[i] != ' ') return 0;
    }
    return digit;
}

/* what to show for a step: a road shield and a line of text */
static void step_label(const step_t *st, char *shield, int sn, char *label, int ln)
{
    const char *colon = strstr(st->dest, ": ");
    shield[0] = label[0] = 0;
    if (st->type == M_ARRIVE) { snprintf(label, ln, "%s", g_route && g_route->dname[0] ? g_route->dname : "Destination"); return; }
    if (st->dest[0] && colon && looks_like_ref(st->dest, (int) (colon - st->dest))) {
        char tmp[32];
        snprintf(tmp, sizeof tmp, "%.*s", (int) (colon - st->dest), st->dest);
        first_ref(tmp, shield, sn);
        snprintf(label, ln, "%s", colon + 2);
    } else if (st->dest[0] && (st->type == M_FORK || st->type == M_ONRAMP || st->type == M_OFFRAMP || st->type == M_MERGE)) {
        first_ref(st->ref, shield, sn);
        snprintf(label, ln, "%s", st->dest);
    } else {
        first_ref(st->ref, shield, sn);
        snprintf(label, ln, "%s", st->name);
    }
    if (!label[0] && !shield[0]) {              /* nothing to name: say what to do */
        char t[200], *c;
        step_text(st, t, sizeof t);
        c = strstr(t, ": ");
        if (c) *c = 0;
        snprintf(label, ln, "%s", t);
    }
}

/* a road shield; returns its width. Colours follow the usual signs: motorways
 * red in the Netherlands and France and blue elsewhere, E-roads green,
 * other numbered roads yellow. */
static int draw_shield(int x, int y, int h, const char *ref, int draw)
{
    int w = text_w(f_tiny, ref) + 10;
    uint16_t bg = gfx_rgb(250, 250, 250);
    COLORREF fg = rgb(20, 20, 20);
    int nl = p_lat > 50.7 && p_lat < 53.6 && p_lon > 3.3 && p_lon < 7.25;
    int fr = p_lat > 42.3 && p_lat < 51.1 && p_lon > -4.8 && p_lon < 8.2 && !nl;
    if (!ref[0]) return 0;
    if (ref[0] == 'A' && ref[1] >= '0' && ref[1] <= '9') { bg = nl || fr ? gfx_rgb(205, 30, 36) : gfx_rgb(0, 92, 175); fg = rgb(255, 255, 255); }
    else if (ref[0] == 'E' && ref[1] >= '0' && ref[1] <= '9') { bg = gfx_rgb(0, 128, 72); fg = rgb(255, 255, 255); }
    else if (ref[1] >= '0' && ref[1] <= '9') { bg = gfx_rgb(250, 204, 20); fg = rgb(20, 20, 20); }
    if (draw) {
        gfx_rrect(x, y, w, h, 4, bg, 32);
        text(x, y, w, h, f_tiny, fg, ref, DT_CENTER | DT_VCENTER);
    }
    return w;
}

/* shield + text in one line, clipped to maxw; centred when centre is set */
static void shield_line(int x, int y, int maxw, int h, HFONT f, COLORREF c, const char *shield, const char *label, int centre)
{
    int sw = shield[0] ? draw_shield(0, 0, 0, shield, 0) + 6 : 0, tw = label[0] ? text_w(f, label) : 0;
    if (sw + tw > maxw) tw = maxw - sw;
    if (centre) x += (maxw - sw - tw) / 2;
    if (shield[0]) draw_shield(x, y + (h - 18) / 2, 18, shield, 1);
    if (tw > 0) text(x + sw, y, tw, h, f, c, label, DT_VCENTER | DT_END_ELLIPSIS);
}

/* ---- map geometry ------------------------------------------------------------ */
static int shift(void) { return WORLD_BITS - 8 - v_zoom; }

static void w2s(uint32_t wx, uint32_t wy, int *sx, int *sy)
{
    int dx = (int32_t) (wx - v_wx) >> shift(), dy = (int32_t) (wy - v_wy) >> shift();
    *sx = g_ax + (int) (((int64_t) dx * g_cos + (int64_t) dy * g_sin) >> 16);
    *sy = g_ay + (int) (((int64_t) dy * g_cos - (int64_t) dx * g_sin) >> 16);
}

static void s2w(int sx, int sy, uint32_t *wx, uint32_t *wy)
{
    int u = sx - g_ax, v = sy - g_ay;
    int dx = (int) (((int64_t) u * g_cos - (int64_t) v * g_sin) >> 16);
    int dy = (int) (((int64_t) u * g_sin + (int64_t) v * g_cos) >> 16);
    *wx = v_wx + ((uint32_t) dx << shift());
    *wy = v_wy + ((uint32_t) dy << shift());
}

static void set_view_frame(void)
{
    int rotated = v_follow && cfg.heading_up && g_guiding;
    v_rot = rotated ? (int) (p_heading + 0.5f) % 360 : 0;
    if (v_follow) { v_wx = p_wx; v_wy = p_wy; }
    g_ax = (v_follow && g_guiding) ? CAR_X : W / 2;
    g_ay = (v_follow && g_guiding) ? H * CAR_AT / 100 : H / 2;
    g_cos = (int) (cos(v_rot * PI / 180.0) * 65536.0);
    g_sin = (int) (sin(v_rot * PI / 180.0) * 65536.0);
}

/* show the whole route, north-up */
static void fit_route(void)
{
    const route_t *r = g_route;
    uint32_t x0, x1, y0, y1;
    int z;
    if (!r) return;
    x0 = x1 = r->wx[0]; y0 = y1 = r->wy[0];
    for (int i = 1; i < r->npts; i++) {
        if (r->wx[i] < x0) x0 = r->wx[i];
        if (r->wx[i] > x1) x1 = r->wx[i];
        if (r->wy[i] < y0) y0 = r->wy[i];
        if (r->wy[i] > y1) y1 = r->wy[i];
    }
    for (z = cfg.max_zoom; z > cfg.min_zoom; z--) {
        int sh = WORLD_BITS - 8 - z;
        if ((int) ((x1 - x0) >> sh) < W - 90 && (int) ((y1 - y0) >> sh) < H - 120) break;
    }
    v_zoom = z; v_userzoom = 1; v_follow = 0;
    v_wx = x0 + (x1 - x0) / 2;
    v_wy = y0 + (y1 - y0) / 2 - ((uint32_t) 12 << (WORLD_BITS - 8 - z));   /* a little lower: the panel covers the top */
}

/* north-up tiles into dst so that the view position lands on (cx, cy) */
static void draw_tiles(uint16_t *dst, int dw, int dh, int cx, int cy)
{
    int z = v_zoom, n = 1 << z;
    int px = (int) (v_wx >> shift()), py = (int) (v_wy >> shift());
    int left = px - cx, top = py - cy;
    uint16_t blank = g_night ? 0x18E3 : 0xDEDB;
    for (int ty = top >> 8; ty <= (top + dh - 1) >> 8; ty++) {
        for (int tx = left >> 8; tx <= (left + dw - 1) >> 8; tx++) {
            int ox = (tx << 8) - left, oy = (ty << 8) - top;       /* where the tile goes in dst */
            int x0 = ox < 0 ? -ox : 0, x1 = ox + TILE > dw ? dw - ox : TILE;
            int y0 = oy < 0 ? -oy : 0, y1 = oy + TILE > dh ? dh - oy : TILE;
            const uint16_t *t = (ty >= 0 && ty < n) ? tile_get(z, tx, ty) : NULL;
            if (t) {
                for (int y = y0; y < y1; y++)
                    memcpy(dst + (oy + y) * dw + ox + x0, t + y * TILE + x0, (x1 - x0) * 2);
                continue;
            }
            /* not loaded yet: stretch a part of a coarser tile if one is in memory */
            int k, wtx = ((tx % n) + n) % n;
            const uint16_t *p = NULL;
            for (k = 1; k <= 5 && z - k >= 0 && ty >= 0 && ty < n; k++)
                if ((p = tile_peek(z - k, wtx >> k, ty >> k)) != NULL) break;
            if (p) {
                int sx0 = (wtx & ((1 << k) - 1)) * (TILE >> k), sy0 = (ty & ((1 << k) - 1)) * (TILE >> k);
                for (int y = y0; y < y1; y++) {
                    const uint16_t *srow = p + (sy0 + (y >> k)) * TILE + sx0;
                    uint16_t *drow = dst + (oy + y) * dw + ox;
                    for (int x = x0; x < x1; x++) drow[x] = srow[x >> k];
                }
            } else {
                for (int y = y0; y < y1; y++) {
                    uint16_t *drow = dst + (oy + y) * dw + ox;
                    for (int x = x0; x < x1; x++) drow[x] = blank;
                }
            }
        }
    }
}

static void draw_map(void)
{
    if (v_rot == 0) { draw_tiles(g_fb, W, H, g_ax, g_ay); return; }
    draw_tiles(g_map, MS, MS, MS / 2, MS / 2);
    for (int sy = 0; sy < H; sy++) {
        int v = sy - g_ay;
        int fx = -g_ax * g_cos - v * g_sin + (MS / 2 << 16) + 32768;
        int fy = -g_ax * g_sin + v * g_cos + (MS / 2 << 16) + 32768;
        uint16_t *row = g_fb + sy * W;
        for (int sx = 0; sx < W; sx++, fx += g_cos, fy += g_sin) {
            unsigned mx = (unsigned) (fx >> 16), my = (unsigned) (fy >> 16);
            row[sx] = (mx < (unsigned) MS && my < (unsigned) MS) ? g_map[my * MS + mx] : 0;
        }
    }
}

/* ---- overlays ---------------------------------------------------------------- */
/* clip a segment to a box around the screen; 0 = not visible */
static int clip_seg(double *x0, double *y0, double *x1, double *y1)
{
    double t0 = 0, t1 = 1, dx = *x1 - *x0, dy = *y1 - *y0;
    double p[4] = { -dx, dx, -dy, dy };
    double q[4] = { *x0 + 64, W + 64 - *x0, *y0 + 64, H + 64 - *y0 };
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0) { if (q[i] < 0) return 0; }
        else {
            double r = q[i] / p[i];
            if (p[i] < 0) { if (r > t1) return 0; if (r > t0) t0 = r; }
            else { if (r < t0) return 0; if (r < t1) t1 = r; }
        }
    }
    *x1 = *x0 + t1 * dx; *y1 = *y0 + t1 * dy;
    *x0 = *x0 + t0 * dx; *y0 = *y0 + t0 * dy;
    return 1;
}

/* the route as a smooth line with a darker casing, from the car onwards */
static void draw_route(void)
{
    static float seg[1200][4];
    int n = 0, px = 0, py = 0, have_prev = 0, start;
    const route_t *r = g_route;
    float wide = v_zoom >= 15 ? 10.0f : v_zoom >= 12 ? 8.0f : 6.5f;
    if (!r) return;
    start = g_guiding && g_guide.snap.seg >= 0 ? g_guide.snap.seg + 1 : 0;
    if (g_guiding && g_guide.snap.seg >= 0 && g_guide.snap.lateral < 50) {
        w2s(p_wx, p_wy, &px, &py);
        have_prev = 1;
    }
    for (int i = start; i < r->npts && n < 1200; i++) {
        int sx, sy;
        w2s(r->wx[i], r->wy[i], &sx, &sy);
        if (have_prev) {
            int in_a = px >= -64 && px < W + 64 && py >= -64 && py < H + 64;
            int in_b = sx >= -64 && sx < W + 64 && sy >= -64 && sy < H + 64;
            if (in_a && in_b) {
                if (abs(sx - px) + abs(sy - py) < 2 && i != r->npts - 1) continue;   /* too short to matter */
                seg[n][0] = (float) px; seg[n][1] = (float) py; seg[n][2] = (float) sx; seg[n][3] = (float) sy; n++;
            } else if (!((px < -64 && sx < -64) || (px >= W + 64 && sx >= W + 64) || (py < -64 && sy < -64) || (py >= H + 64 && sy >= H + 64))) {
                double x0 = px, y0 = py, x1 = sx, y1 = sy;
                if (clip_seg(&x0, &y0, &x1, &y1)) {
                    seg[n][0] = (float) x0; seg[n][1] = (float) y0; seg[n][2] = (float) x1; seg[n][3] = (float) y1; n++;
                }
            }
        }
        px = sx; py = sy; have_prev = 1;
    }
    for (int i = 0; i < n; i++) gfx_line(seg[i][0], seg[i][1], seg[i][2], seg[i][3], wide, gfx_rgb(14, 70, 190), 32);
    for (int i = 0; i < n; i++) gfx_line(seg[i][0], seg[i][1], seg[i][2], seg[i][3], wide - 3.5f, C_BLUE, 32);
}

static uint16_t jam_colour(const jam_t *j)
{
    return j->type == 7 || !strcmp(j->what, "stationary traffic") ? gfx_rgb(214, 40, 40) : gfx_rgb(240, 136, 16);
}

/* The stretches of the route that the traffic feed reports as slow, drawn over
 * the blue line from the tail of the queue to its head, with the delay beside
 * the tail while that is still ahead. */
static void draw_jams(void)
{
    const route_t *r = g_route;
    float wide = (v_zoom >= 15 ? 10.0f : v_zoom >= 12 ? 8.0f : 6.5f) - 3.5f;
    float here = g_guide.snap.seg >= 0 ? g_guide.snap.progress : 0;
    if (!r || !g_guiding) return;
    for (int k = 0; k < g_njams; k++) {
        const jam_t *j = &g_jams[k];
        float a = j->from > here ? j->from : here, b = j->progress;
        int tx = 0, ty = 0, tag = 0;
        if (b - a < 30) continue;
        for (int i = 1; i < r->npts; i++) {
            float c0 = r->cum[i - 1], c1 = r->cum[i], t0, t1;
            int32_t dx, dy;
            int ax, ay, bx, by;
            double x0, y0, x1, y1;
            if (c1 <= a || c1 - c0 < 0.01f) continue;
            if (c0 >= b) break;
            t0 = a > c0 ? (a - c0) / (c1 - c0) : 0;
            t1 = b < c1 ? (b - c0) / (c1 - c0) : 1;
            dx = (int32_t) (r->wx[i] - r->wx[i - 1]); dy = (int32_t) (r->wy[i] - r->wy[i - 1]);
            w2s(r->wx[i - 1] + (uint32_t) (int32_t) (dx * t0), r->wy[i - 1] + (uint32_t) (int32_t) (dy * t0), &ax, &ay);
            w2s(r->wx[i - 1] + (uint32_t) (int32_t) (dx * t1), r->wy[i - 1] + (uint32_t) (int32_t) (dy * t1), &bx, &by);
            if (c0 <= a && a > here + 1) { tx = ax; ty = ay; tag = 1; }
            x0 = ax; y0 = ay; x1 = bx; y1 = by;
            if (clip_seg(&x0, &y0, &x1, &y1)) gfx_line((float) x0, (float) y0, (float) x1, (float) y1, wide, jam_colour(j), 32);
        }
        if (tag && j->delay_min > 0 && tx > 20 && tx < W - 110 && ty > 20 && ty < H - 60) {
            char msg[24];
            int w;
            snprintf(msg, sizeof msg, "+%d min", j->delay_min);
            w = text_w(f_small, msg) + 16;
            gfx_rrect(tx + 13, ty - 9, w, 22, 11, 0x0000, 6);
            gfx_rrect(tx + 12, ty - 11, w, 22, 11, jam_colour(j), 32);
            text(tx + 12, ty - 11, w, 22, f_small, rgb(255, 255, 255), msg, DT_CENTER | DT_VCENTER);
        }
    }
}

static void dot(uint32_t wx, uint32_t wy, float rad, uint16_t fillc, uint16_t edge)
{
    int sx, sy;
    w2s(wx, wy, &sx, &sy);
    if (sx < -20 || sx > W + 20 || sy < -20 || sy > H + 20) return;
    gfx_disc((float) sx, sy + 1.5f, rad + 1.5f, 0x0000, 6);
    gfx_disc((float) sx, (float) sy, rad, edge, 32);
    gfx_disc((float) sx, (float) sy, rad - 2.5f, fillc, 32);
}

/* a pictogram, with the exit number inside a roundabout */
static void glyph(int cx, int cy, int size, const step_t *st, uint16_t col)
{
    gfx_glyph((float) cx, (float) cy, (float) size, st->type, st->mod, st->angle, col);
    if (st->type == M_ROUNDABOUT && st->exit && size >= 40) {
        char num[4];
        int r = size / 5;
        snprintf(num, sizeof num, "%d", st->exit);
        text(cx - r, cy - size / 25 - r, 2 * r, 2 * r, f_tiny, rgb(255, 255, 255), num, DT_CENTER | DT_VCENTER);
    }
}

static void draw_lanes(const step_t *s, int x, int y, int w)
{
    int bw = 28, total = s->nlanes * bw, x0 = x + (w - total) / 2;
    for (int i = 0; i < s->nlanes; i++) {
        int valid = s->lanes[i] & LANE_VALID;
        if (valid) gfx_rrect(x0 + i * bw + 1, y, bw - 2, 30, 6, gfx_rgb(52, 58, 68), 32);
        gfx_lane(x0 + i * bw + bw / 2.0f, y + 15.0f, 26, bw - 8.0f, s->lanes[i], valid ? C_WHITE : gfx_rgb(96, 100, 108));
    }
}

/* ---- screens ----------------------------------------------------------------- */
static void draw_turn_card(void)
{
    const route_t *r = g_route;
    const step_t *n = g_guide.next >= 0 ? &r->steps[g_guide.next] : NULL;
    int x = 6, y = 6, w = CARD_W;
    if (g_guide.snap.lateral > 50 && !g_guide.arrived) {
        card(x, y, w, 44, 12);
        text(x + 16, y, w - 24, 44, f_med, rgb(255, 205, 90), g_req_busy ? "Recalculating the route..." : "Off the route", DT_VCENTER);
        return;
    }
    if (g_guide.arrived) {
        step_t arr;
        memset(&arr, 0, sizeof arr);
        arr.type = M_ARRIVE;
        card(x, y, w, 70, 12);
        glyph(x + 35, y + 35, 54, &arr, C_WHITE);
        text(x + 70, y + 5, w - 78, 36, f_big, rgb(255, 255, 255), "Arrived", DT_VCENTER);
        text(x + 70, y + 41, w - 78, 22, f_med, rgb(190, 200, 212), r->dname, DT_VCENTER | DT_END_ELLIPSIS);
        return;
    }
    if (!n) return;
    {
        char d[24], shield[16], label[200];
        int lanes = n->nlanes >= 2 && g_guide.to_next < 900, h = 70 + (lanes ? 38 : 0), chain = -1;
        for (int j = g_guide.next + 1; j < r->nsteps; j++)
            if (step_spoken(&r->steps[j])) { if (r->steps[j].at - n->at < 150) chain = j; break; }
        card(x, y, w, h, 12);
        glyph(x + 35, y + 35, 54, n, C_WHITE);
        fmt_dist(g_guide.to_next, d, sizeof d);
        text(x + 70, y + 3, w - 78, 38, f_big, rgb(255, 255, 255), d, DT_VCENTER);
        step_label(n, shield, sizeof shield, label, sizeof label);
        shield_line(x + 70, y + 41, w - 80, 22, f_med, rgb(190, 200, 212), shield, label, 0);
        if (lanes) draw_lanes(n, x, y + 70, w);
        if (chain >= 0) {
            card(x, y + h + 5, 96, 36, 10);
            text(x + 12, y + h + 5, 46, 36, f_small, rgb(190, 200, 212), "Then", DT_VCENTER);
            glyph(x + 72, y + h + 23, 30, &r->steps[chain], C_WHITE);
        }
    }
}

static void draw_arrival_card(void)
{
    SYSTEMTIME st;
    int secs = (int) g_guide.remain_s, mins, x = 6, y = H - 52, cw = 68;
    char v[3][16];
    const char *lab[3] = { "arrival", "min", "km" };
    GetLocalTime(&st);
    mins = st.wHour * 60 + st.wMinute + (secs + 30) / 60;
    snprintf(v[0], 16, "%d:%02d", (mins / 60) % 24, mins % 60);
    if (secs < 6000) snprintf(v[1], 16, "%d", (secs + 30) / 60);
    else { snprintf(v[1], 16, "%d:%02d", secs / 3600, (secs / 60) % 60); lab[1] = "hrs"; }
    if (g_guide.remain_m >= 10000) snprintf(v[2], 16, "%d", (int) (g_guide.remain_m / 1000 + 0.5f));
    else if (g_guide.remain_m >= 1000) snprintf(v[2], 16, "%d.%d", (int) (g_guide.remain_m / 1000), ((int) (g_guide.remain_m / 100)) % 10);
    else { snprintf(v[2], 16, "%d", ((int) (g_guide.remain_m + 5) / 10) * 10); lab[2] = "m"; }
    card(x, y, cw * 3 + 2, 46, 12);
    for (int i = 0; i < 3; i++) {
        text(x + i * cw, y + 2, cw, 28, f_num, i == 0 ? rgb(110, 220, 130) : rgb(255, 255, 255), v[i], DT_CENTER | DT_VCENTER);
        text(x + i * cw, y + 28, cw, 14, f_tiny, rgb(150, 158, 170), lab[i], DT_CENTER | DT_VCENTER);
    }
    if (cfg.show_speed) {
        char sp[8];
        gfx_disc(30.5f, y - 25.5f, 22, 0x0000, 6);
        gfx_disc(30, y - 28.0f, 21, C_CARD, 29);
        block(8, y - 50, 44, 44);
        snprintf(sp, sizeof sp, "%d", (int) (g_gps.speed * 3.6f + 0.5f));
        text(8, y - 47, 44, 26, f_bold, rgb(255, 255, 255), sp, DT_CENTER | DT_VCENTER);
        text(8, y - 25, 44, 12, f_tiny, rgb(150, 158, 170), "km/h", DT_CENTER | DT_VCENTER);
        if (g_gps.limit > 0) {
            /* the road's speed limit as Navigon knows it: a round sign beside the speed */
            char lim[8];
            gfx_disc(78, y - 28.0f, 20, gfx_rgb(255, 255, 255), 32);
            gfx_ring(78, y - 28.0f, 18, 4, gfx_rgb(214, 30, 30), 32);
            block(58, y - 48, 40, 40);
            snprintf(lim, sizeof lim, "%d", g_gps.limit);
            text(58, y - 41, 40, 26, g_gps.limit >= 100 ? f_small : f_bold, rgb(20, 20, 20), lim, DT_CENTER | DT_VCENTER);
        }
    }
}

/* the road being driven, in a pill at the bottom */
static void draw_street_pill(void)
{
    const step_t *cur = &g_route->steps[g_guide.step];
    char shield[16];
    int x0 = 218, span = W - 56 - x0, sw, tw, w;
    first_ref(cur->ref, shield, sizeof shield);
    if (!cur->name[0] && !shield[0]) return;
    sw = shield[0] ? draw_shield(0, 0, 0, shield, 0) + 6 : 0;
    tw = cur->name[0] ? text_w(f_small, cur->name) : 0;
    w = sw + tw + 22;
    if (w > span) w = span;
    {
        int x = x0 + (span - w) / 2, y = H - 40;
        gfx_rrect(x + 1, y + 2, w, 28, 14, 0x0000, 6);
        gfx_rrect(x, y, w, 28, 14, g_night ? gfx_rgb(40, 44, 52) : gfx_rgb(250, 250, 250), 30);
        block(x, y, w, 28);
        shield_line(x + 11, y, w - 22, 28, f_small, g_night ? rgb(235, 235, 235) : rgb(30, 32, 36), shield, cur->name, 1);
    }
}

static void pill(int cx, int y, const char *msg, uint16_t bg, COLORREF fg)
{
    int w = text_w(f_small, msg) + 28;
    if (w > W - 120) w = W - 120;
    gfx_rrect(cx - w / 2 + 1, y + 2, w, 28, 14, 0x0000, 6);
    gfx_rrect(cx - w / 2, y, w, 28, 14, bg, 30);
    text(cx - w / 2 + 12, y, w - 24, 28, f_small, fg, msg, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
}

/* Place names of the offline map, upright whatever way the map is turned.
 * The list is sorted by importance, so the first that fit win. */
static void draw_places(void)
{
    RECT used[14];
    int nused = 0, n = vmap_place_count();
    COLORREF ink = g_night ? rgb(214, 220, 230) : rgb(40, 44, 52), halo = g_night ? rgb(16, 20, 26) : rgb(250, 248, 244);
    for (int i = 0; i < n && nused < 14; i++) {
        const vplace_t *p = vmap_place(i);
        HFONT f = p->rank <= 2 ? f_med : f_small;
        int sx, sy, w, h = p->rank <= 2 ? 22 : 18, hit = 0;
        RECT r;
        if (v_zoom < vmap_place_zoom(p->rank)) break;               /* the ranks after this one need more zoom still */
        if (p->rank <= 1 && v_zoom >= 14) continue;                 /* inside the city its name is no help */
        w2s(p->wx >> 2, p->wy >> 2, &sx, &sy);
        if (sx < 30 || sy < 10 || sx > W - 30 || sy > H - 10) continue;
        w = text_w(f, p->name) + 6;
        r.left = sx - w / 2; r.top = sy - h / 2; r.right = r.left + w; r.bottom = r.top + h;
        for (int k = 0; k < nused && !hit; k++)
            hit = r.left < used[k].right + 8 && r.right > used[k].left - 8 && r.top < used[k].bottom + 4 && r.bottom > used[k].top - 4;
        if (hit) continue;
        used[nused++] = r;
        for (int d = 0; d < 4; d++)
            text(r.left + (d == 0) - (d == 1), r.top + (d == 2) - (d == 3), w, h, f, halo, p->name, DT_CENTER | DT_VCENTER);
        text(r.left, r.top, w, h, f, ink, p->name, DT_CENTER | DT_VCENTER);
    }
}

static void draw_map_screen(void)
{
    char buf[200];
    int sx, sy;
    set_view_frame();
    draw_map();
    if (vmap_loaded()) draw_places();
    draw_route();
    if (g_route) dot(g_route->wx[g_route->npts - 1], g_route->wy[g_route->npts - 1], 8, gfx_rgb(226, 44, 44), C_WHITE);
    if (g_guiding && g_guide.next >= 0) {
        const step_t *n = &g_route->steps[g_guide.next];
        dot(g_route->wx[n->pt], g_route->wy[n->pt], 6, C_WHITE, gfx_rgb(14, 70, 190));
    }
    if (g_pin) dot(pin_wx, pin_wy, 8, gfx_rgb(255, 150, 0), C_WHITE);
    draw_jams();
    for (int i = 0; g_guiding && i < g_njams; i++) {
        uint32_t jx, jy;
        if (g_jams[i].progress - g_jams[i].from >= 30) continue;        /* drawn as a stretch of the route */
        world_from_ll(g_jams[i].lat, g_jams[i].lon, &jx, &jy);
        dot(jx, jy, 7, jam_colour(&g_jams[i]), C_WHITE);
    }
    w2s(p_wx, p_wy, &sx, &sy);
    gfx_puck((float) sx, (float) sy, p_heading - v_rot, g_gps.valid ? C_BLUE : gfx_rgb(140, 140, 140));

    if (cfg.attribution[0])
        text(W - 250, 0, 246, 13, f_tiny, g_night ? rgb(150, 150, 150) : rgb(70, 70, 70), cfg.attribution, DT_RIGHT | DT_VCENTER);

    if (g_guiding && g_route) {
        draw_turn_card();
        draw_arrival_card();
        if (!g_guide.arrived) draw_street_pill();
    } else if (g_pin) {
        button(B_GO, W / 2 - 110, H - 48, 150, 40, "Navigate here", f_med, 1);
        button(B_NOPIN, W / 2 + 46, H - 48, 70, 40, "Clear", f_small, 1);
        block(W / 2 - 110, H - 48, 226, 40);
    } else {
        int q, mem, net, disk;
        tiles_stats(&q, &mem, &net, &disk);
        if (g_gps.valid && g_gps.sats < 0) snprintf(buf, sizeof buf, "Position from Navigon   %.4f  %.4f%s", p_lat, p_lon, q ? "   loading" : "");
        else if (g_gps.valid) snprintf(buf, sizeof buf, "GPS %d sats   %.4f  %.4f%s", g_gps.sats, p_lat, p_lon, q ? "   loading" : "");
        else snprintf(buf, sizeof buf, "No GPS fix%s", q ? "   loading" : "");
        card(6, H - 36, text_w(f_small, buf) + 24, 30, 12);
        text(18, H - 36, W - 80, 30, f_small, rgb(200, 210, 222), buf, DT_VCENTER);
    }

    /* round buttons on the right: zoom, back to the car, menu */
    {
        int bx = W - 28, by = 96;
        {
            /* voice on or off: a loudspeaker, struck through when silent */
            int my = by - 46;
            float sp[12] = { bx - 10.0f, my - 3.5f, bx - 6.0f, my - 3.5f, bx - 0.5f, my - 8.5f,
                             bx - 0.5f, my + 8.5f, bx - 6.0f, my + 3.5f, bx - 10.0f, my + 3.5f };
            uint16_t ink = cfg.voice ? C_WHITE : gfx_rgb(150, 154, 162);
            map_button(B_MUTE, bx, my);
            gfx_poly(sp, 6, ink, 32);
            if (cfg.voice) {
                gfx_line(bx + 3.5f, my - 4.0f, bx + 5.5f, (float) my, 2, ink, 32);
                gfx_line(bx + 5.5f, (float) my, bx + 3.5f, my + 4.0f, 2, ink, 32);
                gfx_line(bx + 7.5f, my - 7.5f, bx + 10.5f, (float) my, 2, ink, 32);
                gfx_line(bx + 10.5f, (float) my, bx + 7.5f, my + 7.5f, 2, ink, 32);
            } else gfx_line(bx - 10.0f, my + 10.0f, bx + 10.0f, my - 10.0f, 3, gfx_rgb(232, 64, 56), 32);
        }
        map_button(B_ZIN, bx, by);
        gfx_line(bx - 8.0f, (float) by, bx + 8.0f, (float) by, 3, C_WHITE, 32);
        gfx_line((float) bx, by - 8.0f, (float) bx, by + 8.0f, 3, C_WHITE, 32);
        map_button(B_ZOUT, bx, by + 46);
        gfx_line(bx - 8.0f, by + 46.0f, bx + 8.0f, by + 46.0f, 3, C_WHITE, 32);
        if (!v_follow || v_userzoom) {
            float p[8] = { bx + 0.0f, by + 46 - 9.0f - 46 + 92, bx + 7.5f, by + 92 + 7.0f, bx + 0.0f, by + 92 + 3.0f, bx - 7.5f, by + 92 + 7.0f };
            map_button(B_CENTER, bx, by + 92);
            gfx_poly(p, 4, C_BLUE, 32);
        }
        map_button(B_MENU, bx, H - 28);
        for (int i = -1; i <= 1; i++) gfx_line(bx - 8.0f, H - 28 + i * 6.0f, bx + 8.0f, H - 28 + i * 6.0f, 2.6f, C_WHITE, 32);
    }
    if (net_fail_streak >= 3) pill(W - 110, 16, "no data link", gfx_rgb(190, 36, 36), rgb(255, 255, 255));
    else if (g_guiding && g_route) {
        /* the next obstruction ahead on the route: road, delay or kind, distance. A tap tells more. */
        for (int i = 0; i < g_njams; i++) {
            const jam_t *j = &g_jams[i];
            float ahead = j->from - g_guide.snap.progress, left = j->progress - g_guide.snap.progress;
            const char *kind = j->type == 7 ? "closed" : j->type == 4 ? "jam" : "incident";
            char msg[80], d[24], what[24];
            int w, x1 = W - 54;
            if (left < -300) continue;
            /* before the queue: how far to its tail; inside it: how much of it is left */
            if (j->delay_min > 0) snprintf(what, sizeof what, "+%d min", j->delay_min);
            else snprintf(what, sizeof what, "%s", kind);
            fmt_dist(ahead > 0 ? ahead : left > 0 ? left : 0, d, sizeof d);
            snprintf(msg, sizeof msg, "%s %s %s %s", j->road, what, ahead > 0 || left <= 0 ? "in" : "for", d);
            w = text_w(f_small, msg) + 28;
            if (w > x1 - 252) w = x1 - 252;
            gfx_rrect(x1 - w + 1, 18, w, 28, 14, 0x0000, 6);
            gfx_rrect(x1 - w, 16, w, 28, 14, jam_colour(j), 30);
            text(x1 - w + 12, 16, w - 24, 28, f_small, rgb(255, 255, 255), msg, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
            if (g_nbtn < 64) { btn_t b = { B_TRAFFIC, x1 - w, 12, w, 36 }; g_btn[g_nbtn++] = b; }
            break;
        }
    }
    if (g_req_busy && !(g_guiding && g_guide.snap.lateral > 50))
        pill(W / 2, H - 92, "Calculating the route...", C_CARD, rgb(255, 255, 255));
    else if (g_toast[0] && (int) (g_toast_until - GetTickCount()) > 0)
        pill(W / 2, H - 92, g_toast, C_CARD, rgb(255, 228, 150));
}

static void draw_menu(void)
{
    static const int ids[10] = { M_DEST, M_STOP, M_OVERVIEW, M_STEPS, M_REPEAT, M_SAVED, M_NIGHT, M_HEAD, M_BACK, M_EXIT };
    const char *label[10] = { "Enter destination", "Stop guidance", "Route overview", "Instructions", "Repeat instruction",
                              "Saved places",
                              cfg.night == 2 ? "Colours: automatic" : cfg.night ? "Colours: night" : "Colours: day",
                              cfg.heading_up ? "Map: heading up" : "Map: north up", "Back to the map", "Exit" };
    fill(0, 0, W, H, rgb(12, 14, 18));
    text(12, 0, W - 24, 30, f_bold, rgb(200, 210, 222), "Navigation", DT_VCENTER);
    {   /* where the phone sends destinations to */
        char addr[40], line[64];
        httpd_address(addr, sizeof addr);
        if (addr[0]) {
            snprintf(line, sizeof line, "from the phone: %s", addr);
            text(W / 2, 0, W / 2 - 12, 30, f_tiny, rgb(130, 140, 154), line, DT_VCENTER | DT_RIGHT);
        }
    }
    for (int i = 0; i < 10; i++) {
        int needs_route = ids[i] == M_STOP || ids[i] == M_REPEAT || ids[i] == M_OVERVIEW || ids[i] == M_STEPS;
        button(ids[i], 6 + (i % 2) * (W / 2), 32 + (i / 2) * 48, W / 2 - 12, 43, label[i], f_med, !needs_route || g_guiding);
    }
}

/* the manoeuvres of the route as a list */
static void draw_steps(void)
{
    const route_t *r = g_route;
    int shown = 0, idx = 0, per = 5;
    char buf[260], d[24], shield[16];
    fill(0, 0, W, H, rgb(12, 14, 18));
    if (!r) { g_screen = SCR_MAP; return; }
    fmt_dist(r->dist, d, sizeof d);
    snprintf(buf, sizeof buf, "%s   %s   %d:%02d h", r->dname[0] ? r->dname : "Route", d, (int) r->dur / 3600, ((int) r->dur / 60) % 60);
    text(10, 0, W - 20, 28, f_bold, rgb(200, 210, 222), buf, DT_VCENTER | DT_END_ELLIPSIS);
    for (int i = 1; i < r->nsteps; i++) {
        const step_t *st = &r->steps[i];
        if (!step_spoken(st)) continue;
        if (idx++ < g_steps_page * per) continue;
        if (shown == per) { shown++; break; }
        int y = 30 + shown * 41;
        gfx_rrect(4, y, W - 8, 39, 9, gfx_rgb(30, 34, 40), 32);
        glyph(28, y + 19, 36, st, C_WHITE);
        fmt_dist(st->at, d, sizeof d);
        text(54, y, 78, 39, f_bold, rgb(255, 255, 255), d, DT_VCENTER);
        step_label(st, shield, sizeof shield, buf, sizeof buf);
        shield_line(134, y, W - 146, 39, f_med, rgb(200, 210, 222), shield, buf, 0);
        shown++;
    }
    button(S_BACK, 4, H - 34, 110, 32, "Back", f_small, 1);
    button(S_PREV, W - 232, H - 34, 110, 32, "Previous", f_small, g_steps_page > 0);
    button(S_NEXT, W - 116, H - 34, 110, 32, "Next", f_small, shown > per);
}

static const char *const k_rows[2][3] = { { "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM,." }, { "1234567890", "-/:;()&@\"", "'?!+*#%=_" } };

static void draw_keys(void)
{
    char t[300];
    int kw = W / 10, kh = 42, top = 104;
    fill(0, 0, W, H, rgb(12, 14, 18));
    gfx_rrect(4, 3, W - 8, 30, 9, gfx_rgb(244, 244, 244), 32);
    to_utf8(g_text, t, sizeof t - 2);
    strcat(t, "_");
    text(14, 3, W - 28, 30, f_med, t[1] ? rgb(0, 0, 0) : rgb(120, 120, 120), t[1] ? t : "Address or place", DT_VCENTER);
    /* two suggestions between the text and the keys; a tap on one starts the route */
    for (int i = 0; i < 2; i++) {
        if (i < g_nsugg) button(K_SUGG + i, 4, 36 + i * 33, W - 8, 31, g_sugg[i].name, f_small, 1);
        else if (i == 0) text(14, 36, W - 28, 31, f_small, rgb(120, 126, 136),
                              !cfg.suggest_url[0] ? "" : g_sugg_busy ? "Searching..." : wcslen(g_text) < 3 ? "Type a street and a town, in any order" : "",
                              DT_VCENTER);
    }
    for (int r = 0; r < 3; r++) {
        const char *row = k_rows[g_keys_sym][r];
        int n = (int) strlen(row), x0 = (W - n * kw) / 2 - (r == 2 ? kw / 2 : 0);
        for (int i = 0; i < n; i++) {
            char l[2] = { row[i], 0 };
            button(K_KEY + (unsigned char) row[i], x0 + i * kw, top + r * kh, kw - 3, kh - 3, l, f_med, 1);
        }
        if (r == 2) button(K_BKSP, x0 + n * kw, top + r * kh, kw - 3, kh - 3, "<", f_med, 1);
    }
    button(K_CANCEL, 2, top + 3 * kh, 80, kh - 3, "Cancel", f_small, 1);
    button(K_SYM, 85, top + 3 * kh, 60, kh - 3, g_keys_sym ? "ABC" : "123", f_small, 1);
    button(K_SPACE, 148, top + 3 * kh, 198, kh - 3, "space", f_small, 1);
    button(K_SEARCH, 349, top + 3 * kh, W - 351, kh - 3, "Search", f_med, g_text[0] != 0);
    if (g_toast[0] && (int) (g_toast_until - GetTickCount()) > 0) pill(W / 2, 8, g_toast, gfx_rgb(120, 40, 40), rgb(255, 255, 255));
}

/* favourites and recent destinations: a tap on the name navigates there, a
 * tap on the star keeps the place or lets it go back to the recent ones */
static void draw_saved(void)
{
    int n = saved_count(), per = 5, pages = (n + per - 1) / per;
    fill(0, 0, W, H, rgb(12, 14, 18));
    if (g_saved_page >= pages) g_saved_page = pages ? pages - 1 : 0;
    text(12, 0, W - 24, 30, f_bold, rgb(200, 210, 222), "Saved places", DT_VCENTER);
    if (!n) text(12, 60, W - 24, 60, f_med, rgb(150, 158, 170), "Places you navigate to appear here.", DT_CENTER | DT_VCENTER);
    for (int i = 0; i < per && g_saved_page * per + i < n; i++) {
        const saved_t *s = saved_get(g_saved_page * per + i);
        int y = 32 + i * 40, cx = W - 26, cy = y + 18;
        float st[20];
        button(SV_ROW + i, 4, y, W - 56, 37, s->name, f_small, 1);
        button(SV_STAR + i, W - 48, y, 44, 37, "", f_small, 1);
        for (int k = 0; k < 10; k++) {
            float r = k & 1 ? 5.0f : 12.0f, a = (float) (k * 36 - 90) * 3.14159265f / 180.0f;
            st[2 * k] = cx + r * (float) cos(a); st[2 * k + 1] = cy + r * (float) sin(a);
        }
        gfx_poly(st, 10, s->fav ? gfx_rgb(255, 204, 60) : gfx_rgb(92, 98, 110), 32);
    }
    button(SV_BACK, 4, H - 34, 110, 32, "Back", f_small, 1);
    button(SV_PREV, W - 232, H - 34, 110, 32, "Previous", f_small, g_saved_page > 0);
    button(SV_NEXT, W - 116, H - 34, 110, 32, "Next", f_small, g_saved_page + 1 < pages);
}

static void draw_results(void)
{
    fill(0, 0, W, H, rgb(12, 14, 18));
    text(12, 0, W - 24, 30, f_bold, rgb(200, 210, 222), g_nplaces ? "Choose a destination" : "Searching...", DT_VCENTER);
    for (int i = 0; i < g_nplaces; i++)
        button(R_PLACE + i, 4, 32 + i * 40, W - 8, 37, g_places[i].name, f_small, 1);
    button(R_CANCEL, 4, H - 36, 120, 33, "Cancel", f_small, 1);
}

static void render(void)
{
    g_nbtn = 0; g_nblk = 0;
    gfx_target(g_fb, W, H);
    switch (g_screen) {
    case SCR_MENU: draw_menu(); break;
    case SCR_KEYS: draw_keys(); break;
    case SCR_RESULTS: draw_results(); break;
    case SCR_SAVED: draw_saved(); break;
    case SCR_STEPS: draw_steps(); break;
    default: draw_map_screen(); break;
    }
}

/* ---- routing ----------------------------------------------------------------- */
typedef struct { int id, reroute; double flat, flon; float heading, speed; dest_t d; } rreq_t;
typedef struct { route_t *r; dest_t d; int reroute; char err[160]; } rres_t;

static void expand_route_url(char *out, int n, const rreq_t *q)
{
    const char *t = cfg.route_url;
    int o = 0;
    while (*t && o < n - 80) {
        if (!strncmp(t, "{from}", 6)) { o += sprintf(out + o, "%.6f,%.6f", q->flon, q->flat); t += 6; }
        else if (!strncmp(t, "{to}", 4)) { o += sprintf(out + o, "%.6f,%.6f", q->d.lon, q->d.lat); t += 4; }
        else out[o++] = *t++;
    }
    out[o] = 0;
    /* tell the router which way the car is moving so it does not ask for a U-turn */
    if (q->speed > 5.0f && !strstr(out, "bearings="))
        sprintf(out + o, "%cbearings=%d,60;", strchr(out, '?') ? '&' : '?', (int) q->heading % 360);
}

static DWORD WINAPI route_thread(LPVOID arg)
{
    rreq_t *q = arg;
    rres_t *res = calloc(1, sizeof *res);
    char url[700];
    http_resp_t resp;
    DWORD t0 = GetTickCount();
    InterlockedIncrement(&net_urgent);
    res->reroute = q->reroute;
    if (!q->d.have_ll) {
        place_t pl;
        if (geocode(q->d.query, q->flat, q->flon, &pl, 1, res->err, sizeof res->err) < 1) goto done;
        q->d.lat = pl.lat; q->d.lon = pl.lon; q->d.have_ll = 1;
        if (!q->d.name[0]) {
            char *c;
            strncpy(q->d.name, pl.name, sizeof q->d.name - 1);
            c = strchr(q->d.name, ',');
            if (c && (c = strchr(c + 1, ',')) != NULL) *c = 0;      /* keep the first two parts */
        }
        nlog("geocode: '%s' -> %.5f, %.5f (%s) in %lu ms", q->d.query, pl.lat, pl.lon, pl.name, GetTickCount() - t0);
    }
    expand_route_url(url, sizeof url, q);
    if (http_get(url, &resp) != 0) { snprintf(res->err, sizeof res->err, "No data connection"); goto done; }
    nlog("route: HTTP %d, %d bytes in %lu ms", resp.status, resp.len, GetTickCount() - t0);
    if (resp.len > 0) {
        DWORD t1 = GetTickCount();
        res->r = route_parse(resp.body, cfg.precision, res->err, sizeof res->err);
        if (res->r) {
            strncpy(res->r->dname, q->d.name, sizeof res->r->dname - 1);
            nlog("route: %d points, %d steps, %.1f km, parsed in %lu ms", res->r->npts, res->r->nsteps,
                 res->r->dist / 1000, GetTickCount() - t1);
        }
    } else snprintf(res->err, sizeof res->err, "Routing service answered %d", resp.status);
    free(resp.body);
done:
    InterlockedDecrement(&net_urgent);
    res->d = q->d;
    PostMessageW(g_wnd, WM_APP_ROUTE, q->id, (LPARAM) res);
    free(q);
    return 0;
}

static void request_route(const dest_t *d, int reroute)
{
    rreq_t *q = calloc(1, sizeof *q);
    q->id = ++g_req_id;
    q->reroute = reroute;
    q->flat = p_lat; q->flon = p_lon;
    q->heading = p_heading; q->speed = g_gps.valid ? g_gps.speed : 0;
    q->d = *d;
    g_req_busy = 1;
    g_last_reroute = GetTickCount();
    CloseHandle(CreateThread(NULL, 0, route_thread, q, 0, NULL));
    InvalidateRect(g_wnd, NULL, FALSE);
}

static void stop_guidance(void)
{
    if (g_guiding) guide_stop(&g_guide);
    g_guiding = 0;
    route_free(g_route);
    g_route = NULL;
    g_req_id++;                         /* drop answers that are still on their way */
    g_req_busy = 0;
    v_userzoom = 0;
}

static void on_route(int id, rres_t *res)
{
    if (id != g_req_id) { route_free(res->r); free(res); return; }
    g_req_busy = 0;
    if (!res->r) {
        toast("%s", res->err[0] ? res->err : "No route");
        if (!res->reroute) voice_say_clip(strstr(res->err, "connection") ? "nolink" : "noroute");
    } else {
        if (g_guiding) guide_stop(&g_guide);
        route_free(g_route);
        g_route = res->r;
        g_dest = res->d;
        guide_start(&g_guide, g_route);
        g_guiding = 1; g_arrived_at = 0;
        v_follow = 1; v_userzoom = 0; g_pin = 0;
        g_screen = SCR_MAP;
        g_njams = traffic_on_route(g_route, g_jams, 6);
        traffic_active = 1;
        traffic_refresh();
        if (!res->reroute) {
            if (g_dest.have_ll && strcmp(g_dest.name, "Point on the map")) saved_visit(g_dest.lat, g_dest.lon, g_dest.name);
            voice_say_clip("calculated");
            toast("%s: %d km", g_route->dname[0] ? g_route->dname : "Destination", (int) (g_route->dist / 1000 + 0.5f));
        }
    }
    free(res);
    InvalidateRect(g_wnd, NULL, FALSE);
}

/* ---- search ------------------------------------------------------------------ */
static DWORD WINAPI search_thread(LPVOID arg)
{
    char *q = arg, err[160];
    place_t *pl = calloc(5, sizeof *pl);
    int n;
    InterlockedIncrement(&net_urgent);
    n = geocode(q, p_lat, p_lon, pl, 5, err, sizeof err);
    InterlockedDecrement(&net_urgent);
    if (n < 1) { strncpy(pl[0].name, err, sizeof pl[0].name - 1); n = 0; }
    PostMessageW(g_wnd, WM_APP_PLACES, n, (LPARAM) pl);
    free(q);
    return 0;
}

static DWORD WINAPI suggest_thread(LPVOID arg)
{
    char *q = arg, err[160];
    place_t *pl = calloc(3, sizeof *pl);
    int n;
    InterlockedIncrement(&net_urgent);
    n = geocode_at(cfg.suggest_url, q, p_lat, p_lon, pl, 2, err, sizeof err);
    InterlockedDecrement(&net_urgent);
    if (n < 0) n = 0;
    strncpy(pl[2].name, q, sizeof pl[2].name - 1);          /* what was asked, to spot a stale answer */
    PostMessageW(g_wnd, WM_APP_SUGGEST, n, (LPARAM) pl);
    free(q);
    return 0;
}

/* the text changed: ask again once the typing pauses */
static void sugg_touch(void)
{
    if (!cfg.suggest_url[0]) return;
    if (wcslen(g_text) < 3) { g_nsugg = 0; KillTimer(g_wnd, 2); return; }
    SetTimer(g_wnd, 2, 600, NULL);
}

static void sugg_ask(void)
{
    char *q;
    KillTimer(g_wnd, 2);
    if (g_screen != SCR_KEYS || wcslen(g_text) < 3) return;
    if (g_sugg_busy) return;                                /* the answer's arrival asks again if needed */
    q = malloc(300);
    to_utf8(g_text, q, 300);
    if (!strcmp(q, g_sugg_for)) { free(q); return; }
    strcpy(g_sugg_for, q);
    g_sugg_busy = 1;
    CloseHandle(CreateThread(NULL, 0, suggest_thread, q, 0, NULL));
}

/* ---- position updates -------------------------------------------------------- */
static void prefetch_ahead(void)
{
    const route_t *r = g_route;
    int z = v_zoom, sh = WORLD_BITS - z, count = 0, lx = -1, ly = -1;
    float p = g_guide.snap.progress, ahead = z >= 16 ? 2500 : z >= 15 ? 6000 : 15000;
    for (int i = g_guide.snap.seg < 0 ? 0 : g_guide.snap.seg; i < r->npts - 1 && r->cum[i] < p + ahead && count < 40; i++) {
        int x0 = r->wx[i] >> sh, y0 = r->wy[i] >> sh, x1 = r->wx[i + 1] >> sh, y1 = r->wy[i + 1] >> sh;
        int steps = abs(x1 - x0) > abs(y1 - y0) ? abs(x1 - x0) : abs(y1 - y0);
        for (int s = 0; s <= steps; s++) {
            int x = steps ? x0 + (x1 - x0) * s / steps : x0, y = steps ? y0 + (y1 - y0) * s / steps : y0;
            if (x == lx && y == ly) continue;
            tile_prefetch(z, x, y);
            lx = x; ly = y; count++;
        }
    }
}

static int auto_zoom(void)
{
    float d = g_guide.to_next, v = g_gps.speed;
    int z;
    if (d < 350) z = 17;
    else if (v > 22 && d > 3000) z = 14;
    else if (d < 1200 || v < 14) z = 16;
    else z = 15;
    return z > cfg.max_zoom ? cfg.max_zoom : z;
}

static void on_gps(void)
{
    gps_get(&g_gps);
    if (!g_gps.valid) { InvalidateRect(g_wnd, NULL, FALSE); return; }
    p_lat = g_gps.lat; p_lon = g_gps.lon; p_heading = g_gps.heading;
    world_from_ll(p_lat, p_lon, &p_wx, &p_wy);
    if (++g_gps_count == 2) update_night();
    if (g_guiding && g_route) {
        utter_t u;
        int fl = guide_update(&g_guide, p_lat, p_lon, g_gps.speed, &u);
        if (fl & G_SPEAK) { g_last_utter = u; voice_say(&u); }
        if ((fl & G_OFFROUTE) && !g_req_busy && GetTickCount() - g_last_reroute > 8000) {
            nlog("off route by %.0f m, recalculating", g_guide.snap.lateral);
            voice_say_clip("recalc");
            request_route(&g_dest, 1);
        }
        if ((fl & G_ARRIVED) && !g_arrived_at) { g_arrived_at = GetTickCount() | 1; toast("You have arrived"); }
        if (g_arrived_at && GetTickCount() - g_arrived_at > 20000) stop_guidance();
        if (g_guiding) {
            /* on the route the car is drawn on the road, pointing along it */
            if (g_guide.snap.lateral < 30 && g_guide.snap.seg >= 0) p_heading = g_guide.snap.bearing;
            if (!v_userzoom) {
                int z = auto_zoom();
                if (z == v_zoom) v_zoom_votes = 0;
                else if (z == v_zoom_want) { if (++v_zoom_votes >= 2) { v_zoom = z; v_zoom_votes = 0; } }
                else { v_zoom_want = z; v_zoom_votes = 1; }
            }
            if (g_gps_count % 4 == 0) prefetch_ahead();
        }
    }
    InvalidateRect(g_wnd, NULL, FALSE);
}

void app_status_json(char *out, int len)
{
    char next[200] = "", dname[120] = "";
    int q, mem, net, disk;
    tiles_stats(&q, &mem, &net, &disk);
    if (g_guiding && g_route && g_guide.next >= 0) step_text(&g_route->steps[g_guide.next], next, sizeof next);
    if (g_route) strncpy(dname, g_route->dname, sizeof dname - 1);
    for (char *p = next; *p; p++) if (*p == '"' || *p == '\\') *p = '\'';
    for (char *p = dname; *p; p++) if (*p == '"' || *p == '\\') *p = '\'';
    snprintf(out, len,
             "{\"version\":\"" NAV_VERSION "\",\"gps\":%s,\"lat\":%.6f,\"lon\":%.6f,\"speed_kmh\":%d,\"heading\":%d,"
             "\"guiding\":%s,\"destination\":\"%s\",\"remaining_m\":%d,\"remaining_s\":%d,\"next\":\"%s\",\"next_m\":%d,"
             "\"off_route_m\":%d,\"zoom\":%d,\"tiles_queued\":%d,\"tiles_net\":%d,\"tiles_disk\":%d,\"net_fail_streak\":%ld}\n",
             g_gps.valid ? "true" : "false", p_lat, p_lon, (int) (g_gps.speed * 3.6f), (int) p_heading,
             g_guiding ? "true" : "false", dname, g_guiding ? (int) g_guide.remain_m : 0, g_guiding ? (int) g_guide.remain_s : 0,
             next, g_guiding ? (int) g_guide.to_next : 0, g_guiding ? (int) g_guide.snap.lateral : 0,
             v_zoom, q, net, disk, (long) net_fail_streak);
}

void app_steps_text(char *out, int len)
{
    const route_t *r = g_route;
    int o = 0;
    out[0] = 0;
    if (!r) { snprintf(out, len, "no route\n"); return; }
    o += snprintf(out + o, len - o, "%s: %.1f km, %d min\n", r->dname[0] ? r->dname : "Route", r->dist / 1000, (int) (r->dur / 60 + 0.5f));
    for (int i = 0; i < r->nsteps && o < len - 300; i++) {
        char t[220];
        step_text(&r->steps[i], t, sizeof t);
        o += snprintf(out + o, len - o, "%7.1f km  %s%s\n", r->steps[i].at / 1000, t, step_spoken(&r->steps[i]) ? "" : "  (not announced)");
    }
}

/* day or night colours: fixed, or by the sun at the car's position */
static void update_night(void)
{
    int n = cfg.night == 1;
    if (cfg.night == 2) {
        /* the receiver's UTC is right wherever the clock and time zone are set */
        if (g_gps.year) n = sun_is_down(p_lat, p_lon, g_gps.year, g_gps.month, g_gps.day, g_gps.hour, g_gps.minute);
        else {
            SYSTEMTIME st;
            GetSystemTime(&st);
            n = sun_is_down(p_lat, p_lon, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
        }
    }
    if (n != g_night) {
        g_night = n;
        tiles_flush();
        nlog("colours: %s", n ? "night" : "day");
        InvalidateRect(g_wnd, NULL, FALSE);
    }
}

/* ---- input ------------------------------------------------------------------- */
static int hit(int x, int y)
{
    for (int i = g_nbtn - 1; i >= 0; i--)
        if (x >= g_btn[i].x && x < g_btn[i].x + g_btn[i].w && y >= g_btn[i].y && y < g_btn[i].y + g_btn[i].h) return g_btn[i].id;
    return -1;
}

static void click(int id)
{
    if (id >= K_KEY && id < K_BKSP) {
        int n = (int) wcslen(g_text);
        if (n < 90) { g_text[n] = (wchar_t) (id - K_KEY); g_text[n + 1] = 0; }
        sugg_touch();
        return;
    }
    if ((id >= R_PLACE && id < R_PLACE + 5) || (id >= K_SUGG && id < K_SUGG + 2)) {
        dest_t d;
        place_t *p = id >= K_SUGG ? &g_sugg[id - K_SUGG] : &g_places[id - R_PLACE];
        char *c;
        memset(&d, 0, sizeof d);
        d.have_ll = 1; d.lat = p->lat; d.lon = p->lon;
        strncpy(d.name, p->name, sizeof d.name - 1);
        c = strchr(d.name, ',');
        if (c && (c = strchr(c + 1, ',')) != NULL) *c = 0;
        g_screen = SCR_MAP;
        request_route(&d, 0);
        return;
    }
    if (id >= SV_ROW && id < SV_ROW + 5) {
        const saved_t *s = saved_get(g_saved_page * 5 + id - SV_ROW);
        dest_t d;
        if (!s) return;
        memset(&d, 0, sizeof d);
        d.have_ll = 1; d.lat = s->lat; d.lon = s->lon;
        strncpy(d.name, s->name, sizeof d.name - 1);
        g_screen = SCR_MAP;
        request_route(&d, 0);
        return;
    }
    if (id >= SV_STAR && id < SV_STAR + 5) { saved_toggle(g_saved_page * 5 + id - SV_STAR); return; }
    switch (id) {
    case B_TRAFFIC:
        for (int i = 0; i < g_njams; i++)
            if (g_jams[i].progress - g_guide.snap.progress >= -300) {
                toast("%s: %s. %s", g_jams[i].road, g_jams[i].what, g_jams[i].where);
                break;
            }
        break;
    case B_MUTE:
        cfg.voice = !cfg.voice;
        toast(cfg.voice ? "Voice on" : "Voice off");
        saved_store();
        break;
    case M_SAVED: g_saved_page = 0; g_screen = SCR_SAVED; break;
    case SV_PREV: if (g_saved_page) g_saved_page--; break;
    case SV_NEXT: g_saved_page++; break;
    case SV_BACK: g_screen = SCR_MENU; break;
    case B_MENU: g_screen = SCR_MENU; break;
    case B_ZIN: if (v_zoom < cfg.max_zoom) v_zoom++; v_userzoom = 1; break;
    case B_ZOUT: if (v_zoom > cfg.min_zoom) v_zoom--; v_userzoom = 1; break;
    case B_CENTER: v_follow = 1; v_userzoom = 0; break;
    case B_NOPIN: g_pin = 0; break;
    case B_GO: {
        dest_t d;
        memset(&d, 0, sizeof d);
        d.have_ll = 1;
        ll_from_world(pin_wx, pin_wy, &d.lat, &d.lon);
        strcpy(d.name, "Point on the map");
        request_route(&d, 0);
        break;
    }
    case M_DEST: g_text[0] = 0; g_keys_sym = 0; g_toast[0] = 0; g_nsugg = 0; g_sugg_for[0] = 0; g_screen = SCR_KEYS; break;
    case M_STOP: stop_guidance(); g_screen = SCR_MAP; break;
    case M_VOICE: cfg.voice = !cfg.voice; break;
    case M_NIGHT: cfg.night = cfg.night == 2 ? 0 : cfg.night == 0 ? 1 : 2; update_night(); break;
    case M_HEAD: cfg.heading_up = !cfg.heading_up; break;
    case M_REPEAT: if (g_last_utter.nclips) voice_say(&g_last_utter); g_screen = SCR_MAP; break;
    case M_BACK: g_screen = SCR_MAP; break;
    case M_OVERVIEW: fit_route(); g_screen = SCR_MAP; break;
    case M_STEPS: g_steps_page = 0; g_screen = SCR_STEPS; break;
    case S_PREV: if (g_steps_page) g_steps_page--; break;
    case S_NEXT: g_steps_page++; break;
    case S_BACK: g_screen = SCR_MAP; break;
    case M_EXIT: PostMessageW(g_wnd, WM_CLOSE, 0, 0); break;
    case K_BKSP: { int n = (int) wcslen(g_text); if (n) g_text[n - 1] = 0; sugg_touch(); break; }
    case K_SPACE: { int n = (int) wcslen(g_text); if (n && n < 90) { g_text[n] = L' '; g_text[n + 1] = 0; } sugg_touch(); break; }
    case K_SYM: g_keys_sym = !g_keys_sym; break;
    case K_CANCEL: case R_CANCEL: g_screen = SCR_MAP; break;
    case K_SEARCH: {
        char *q = malloc(300);
        to_utf8(g_text, q, 300);
        g_nplaces = 0;
        g_screen = SCR_RESULTS;
        CloseHandle(CreateThread(NULL, 0, search_thread, q, 0, NULL));
        break;
    }
    }
}

static LRESULT CALLBACK wndproc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        {
            /* how long a frame takes, summed up in the log twice a minute */
            static DWORD frames, total, worst, since;
            DWORD t = GetTickCount();
            render();
            BitBlt(dc, 0, 0, W, H, g_dc, 0, 0, SRCCOPY);
            t = GetTickCount() - t;
            frames++; total += t;
            if (t > worst) worst = t;
            if (!since) since = GetTickCount();
            if (GetTickCount() - since > 30000) {
                nlog("draw: %lu frames, average %lu ms, slowest %lu ms, screen %d, zoom %d, heading up %d", frames, total / frames,
                     worst, (int) g_screen, v_zoom, cfg.heading_up);
                frames = total = worst = 0; since = GetTickCount();
            }
        }
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:
        if (wp == 2) { sugg_ask(); return 0; }
        traffic_active = g_guiding;
        if (!g_guiding) g_njams = 0;
        if (++g_ticks % 20 == 1) update_night();
        InvalidateRect(w, NULL, FALSE);
        return 0;
    case WM_APP_TILE: InvalidateRect(w, NULL, FALSE); return 0;
    case WM_APP_GPS: on_gps(); return 0;
    case WM_APP_ROUTE: on_route((int) wp, (rres_t *) lp); return 0;
    case WM_APP_STOP: stop_guidance(); InvalidateRect(w, NULL, FALSE); return 0;
    case WM_APP_DEST: {
        dest_t *d = (dest_t *) lp;
        nlog("destination from outside: %s %s %.5f %.5f", d->name, d->query, d->lat, d->lon);
        toast("Destination received: %s", d->query[0] ? d->query : d->name);
        g_screen = SCR_MAP;
        request_route(d, 0);
        free(d);
        SetForegroundWindow(w);
        return 0;
    }
    case WM_APP_PLACES: {
        place_t *pl = (place_t *) lp;
        if (g_screen == SCR_RESULTS) {
            if (wp == 0) { g_screen = SCR_KEYS; toast("%s", pl[0].name); }
            else { memcpy(g_places, pl, sizeof g_places); g_nplaces = (int) wp; }
        }
        free(pl);
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_APP_TRAFFIC: {
        int before = g_njams;
        g_njams = g_guiding ? traffic_on_route(g_route, g_jams, 6) : 0;
        if (g_njams) nlog("traffic: %d on the route, the first is %s %s, +%d min, its tail %.1f km along it", g_njams, g_jams[0].road,
                          g_jams[0].what, g_jams[0].delay_min, g_jams[0].from / 1000);
        if (g_njams > before) toast("Traffic on your route: %s %s", g_jams[0].road, g_jams[0].what);
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_APP_SUGGEST: {
        place_t *pl = (place_t *) lp;
        char now[300];
        g_sugg_busy = 0;
        to_utf8(g_text, now, sizeof now);
        if (g_screen == SCR_KEYS) {
            memcpy(g_sugg, pl, sizeof g_sugg);
            g_nsugg = (int) wp > 2 ? 2 : (int) wp;
            if (strncmp(now, pl[2].name, sizeof pl[2].name - 1)) sugg_touch();     /* typed on meanwhile */
        }
        free(pl);
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int x = (short) LOWORD(lp), y = (short) HIWORD(lp);
        SetCapture(w);
        g_down_x = x; g_down_y = y; g_panned = 0;
        g_down_btn = hit(x, y);
        g_drag = g_down_btn < 0 && g_screen == SCR_MAP;
        for (int i = 0; i < g_nblk; i++)
            if (x >= g_blk[i].left && x < g_blk[i].right && y >= g_blk[i].top && y < g_blk[i].bottom) g_drag = 0;
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_drag && (wp & MK_LBUTTON)) {
            int x = (short) LOWORD(lp), y = (short) HIWORD(lp);
            if (!g_panned && abs(x - g_down_x) + abs(y - g_down_y) > 10) {
                /* start panning: freeze the view north-up where it is */
                uint32_t cx, cy;
                s2w(W / 2, H / 2, &cx, &cy);
                v_follow = 0;
                v_wx = cx; v_wy = cy;
                set_view_frame();
                g_drag_wx = v_wx; g_drag_wy = v_wy;
                g_panned = 1;
            }
            if (g_panned) {
                v_wx = g_drag_wx - ((uint32_t) (x - g_down_x) << shift());
                v_wy = g_drag_wy - ((uint32_t) (y - g_down_y) << shift());
                InvalidateRect(w, NULL, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP: {
        int x = (short) LOWORD(lp), y = (short) HIWORD(lp), b = hit(x, y);
        ReleaseCapture();
        if (g_down_btn >= 0 && b == g_down_btn) click(b);
        else if (g_drag && !g_panned) { s2w(x, y, &pin_wx, &pin_wy); g_pin = 1; }
        g_down_btn = -1; g_drag = 0;
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static HFONT font(int height, int bold)
{
    LOGFONTW lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = -height;
    lf.lfWeight = bold ? FW_BOLD : FW_NORMAL;
    lf.lfQuality = ANTIALIASED_QUALITY;
    to_wide(cfg.font_face, lf.lfFaceName, LF_FACESIZE);
    return CreateFontIndirectW(&lf);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmdline, int show)
{
    WNDCLASSW wc;
    MSG msg;
    struct { BITMAPINFOHEADER h; DWORD mask[3]; } bi;
    HWND other = FindWindowW(L"NavClient", NULL);
    (void) prev; (void) cmdline; (void) show;
    if (other) { SetForegroundWindow(other); return 0; }

    cfg_load();
    saved_load();
    nlog("navclient " NAV_VERSION " starting");
    W = GetSystemMetrics(SM_CXSCREEN); H = GetSystemMetrics(SM_CYSCREEN);
    if (W > 800 || W < 240) { W = 480; H = 272; }
    {   /* the rotated view samples a square north-up map that covers the screen at any angle */
        int ay = H * CAR_AT / 100, ax = CAR_X > W / 2 ? CAR_X : W / 2;
        int reach = (int) sqrt((double) ax * ax + (double) ay * ay) + 4;
        MS = reach * 2;
        g_map = malloc((size_t) MS * MS * 2);
    }

    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc; wc.hInstance = inst; wc.lpszClassName = L"NavClient";
    wc.hbrBackground = (HBRUSH) GetStockObject(BLACK_BRUSH);
    RegisterClassW(&wc);
    g_wnd = CreateWindowExW(0, L"NavClient", L"NavClient", WS_VISIBLE | WS_POPUP, 0, 0, W, H, NULL, NULL, inst, NULL);
    if (!g_wnd) { nlog("CreateWindow failed %lu", GetLastError()); return 1; }

    memset(&bi, 0, sizeof bi);
    bi.h.biSize = sizeof bi.h; bi.h.biWidth = W; bi.h.biHeight = -H; bi.h.biPlanes = 1; bi.h.biBitCount = 16;
    bi.h.biCompression = BI_BITFIELDS;
    bi.mask[0] = 0xF800; bi.mask[1] = 0x07E0; bi.mask[2] = 0x001F;
    {
        HDC screen = GetDC(g_wnd);
        g_dc = CreateCompatibleDC(screen);
        g_dib = CreateDIBSection(screen, (BITMAPINFO *) &bi, DIB_RGB_COLORS, (void **) &g_fb, NULL, 0);
        ReleaseDC(g_wnd, screen);
    }
    if (!g_dib || !g_fb || !g_map) { nlog("no frame buffer"); return 1; }
    SelectObject(g_dc, g_dib);
    if (cfg.font_file[0]) {
        wchar_t wf[MAX_PATH];
        to_wide(cfg.font_file, wf, MAX_PATH);
        if (!AddFontResourceW(wf)) nlog("font file %s not loaded", cfg.font_file);
    }
    f_tiny = font(11, 1); f_small = font(14, 0); f_med = font(17, 0); f_bold = font(17, 1);
    f_num = font(21, 1); f_big = font(31, 1);

    p_lat = cfg.home_lat; p_lon = cfg.home_lon;
    world_from_ll(p_lat, p_lon, &p_wx, &p_wy);
    v_wx = p_wx; v_wy = p_wy; v_zoom = cfg.zoom;

    net_init();
    link_init();
    tiles_init(g_wnd);
    traffic_init(g_wnd);
    voice_init();
    gps_init(g_wnd);
    httpd_init(g_wnd);
    appcom_init(g_wnd);
    update_night();
    SetTimer(g_wnd, 1, 1000, NULL);
    SetForegroundWindow(g_wnd);
    UpdateWindow(g_wnd);

    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    nlog("navclient exiting");
    return 0;
}
