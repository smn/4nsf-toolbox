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

#define PI 3.14159265358979323846

/* ---- state ------------------------------------------------------------------- */
static HWND g_wnd;
static int W = 480, H = 272;
static HDC g_dc;
static HBITMAP g_dib;
static uint16_t *g_fb;                  /* W x H, RGB565, top-down */
static uint16_t *g_map;                 /* MS x MS north-up map for the rotated view */
static int MS;
static HFONT f_small, f_med, f_big;

enum { SCR_MAP, SCR_MENU, SCR_KEYS, SCR_RESULTS, SCR_STEPS };
static int g_screen = SCR_MAP;

/* view */
static uint32_t v_wx, v_wy;             /* world position at the anchor point */
static int v_zoom, v_follow = 1, v_rot, v_userzoom, v_zoom_want, v_zoom_votes;
static int g_ax, g_ay, g_cos = 65536, g_sin = 0;

/* position */
static gps_t g_gps;
static double p_lat, p_lon;
static uint32_t p_wx, p_wy;
static float p_heading;
static int g_gps_count;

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
static int g_nplaces;

typedef struct { int id, x, y, w, h; } btn_t;
static btn_t g_btn[64];
static int g_nbtn, g_down_btn = -1;
static int g_drag, g_panned, g_down_x, g_down_y;
static uint32_t g_drag_wx, g_drag_wy;

enum { B_MENU = 1, B_ZIN, B_ZOUT, B_CENTER, B_GO, B_NOPIN,
       M_DEST = 20, M_STOP, M_VOICE, M_NIGHT, M_HEAD, M_REPEAT, M_BACK, M_EXIT, M_OVERVIEW, M_STEPS,
       S_PREV = 40, S_NEXT, S_BACK,
       K_KEY = 100, K_BKSP = 200, K_SPACE, K_SYM, K_SEARCH, K_CANCEL, R_PLACE = 300, R_CANCEL = 310 };

/* ---- small helpers ----------------------------------------------------------- */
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

static void fill(int x, int y, int w, int h, COLORREF c)
{
    RECT r = { x, y, x + w, y + h };
    HBRUSH b = CreateSolidBrush(c);
    FillRect(g_dc, &r, b);
    DeleteObject(b);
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

static void button(int id, int x, int y, int w, int h, const char *label, HFONT f, int enabled)
{
    int down = g_down_btn == id;
    fill(x, y, w, h, rgb(70, 76, 84));
    fill(x + 1, y + 1, w - 2, h - 2, down ? rgb(40, 110, 200) : rgb(34, 38, 44));
    text(x + 2, y, w - 4, h, f, enabled ? rgb(240, 240, 240) : rgb(110, 110, 110), label, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
    if (enabled && g_nbtn < 64) { btn_t b = { id, x, y, w, h }; g_btn[g_nbtn++] = b; }
}

static void fmt_dist(float m, char *out, int n)
{
    if (m >= 10000) snprintf(out, n, "%d km", (int) (m / 1000 + 0.5f));
    else if (m >= 1000) snprintf(out, n, "%d.%d km", (int) (m / 1000), ((int) (m / 100)) % 10);
    else if (m >= 100) snprintf(out, n, "%d m", ((int) (m + 25) / 50) * 50);
    else snprintf(out, n, "%d m", ((int) (m + 5) / 10) * 10);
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
    g_ax = W / 2;
    g_ay = (v_follow && g_guiding) ? H * 62 / 100 : H / 2;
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
    uint16_t blank = cfg.night ? 0x18E3 : 0xDEDB;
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
static void polyline2(POINT *pts, int n)
{
    HPEN outer = CreatePen(PS_SOLID, 9, rgb(18, 60, 160)), inner = CreatePen(PS_SOLID, 5, rgb(70, 150, 255));
    HGDIOBJ old = SelectObject(g_dc, outer);
    Polyline(g_dc, pts, n);
    SelectObject(g_dc, inner);
    Polyline(g_dc, pts, n);
    SelectObject(g_dc, old);
    DeleteObject(outer); DeleteObject(inner);
}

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

static void draw_route(void)
{
    POINT pts[256];
    int n = 0, px = 0, py = 0, have_prev = 0;
    const route_t *r = g_route;
    int start;
    if (!r) return;
    start = g_guiding && g_guide.snap.seg >= 0 ? g_guide.snap.seg + 1 : 0;
    if (g_guiding && g_guide.snap.seg >= 0 && g_guide.snap.lateral < 50) {
        w2s(p_wx, p_wy, &px, &py);          /* begin at the car */
        have_prev = 1;
    }
    for (int i = start; i < r->npts; i++) {
        int sx, sy;
        w2s(r->wx[i], r->wy[i], &sx, &sy);
        if (have_prev) {
            int in_a = px > -2000 && px < 2000 + W && py > -2000 && py < 2000 + H;
            int in_b = sx > -2000 && sx < 2000 + W && sy > -2000 && sy < 2000 + H;
            if (in_a && in_b) {
                if (n == 0) { pts[0].x = px; pts[0].y = py; n = 1; }
                if (abs(sx - pts[n - 1].x) + abs(sy - pts[n - 1].y) >= 3 || i == r->npts - 1) {
                    pts[n].x = sx; pts[n].y = sy;
                    if (++n == 256) { polyline2(pts, n); pts[0] = pts[255]; n = 1; }
                }
            } else {
                double x0 = px, y0 = py, x1 = sx, y1 = sy;
                if (n > 1) polyline2(pts, n);
                n = 0;
                if (clip_seg(&x0, &y0, &x1, &y1)) {
                    POINT s[2] = { { (int) x0, (int) y0 }, { (int) x1, (int) y1 } };
                    polyline2(s, 2);
                }
            }
        }
        px = sx; py = sy; have_prev = 1;
    }
    if (n > 1) polyline2(pts, n);
}

static void dot(uint32_t wx, uint32_t wy, int rad, COLORREF fillc, COLORREF edge)
{
    int sx, sy;
    HBRUSH b = CreateSolidBrush(fillc);
    HPEN p = CreatePen(PS_SOLID, 2, edge);
    HGDIOBJ ob, op;
    w2s(wx, wy, &sx, &sy);
    if (sx < -20 || sx > W + 20 || sy < -20 || sy > H + 20) { DeleteObject(b); DeleteObject(p); return; }
    ob = SelectObject(g_dc, b); op = SelectObject(g_dc, p);
    Ellipse(g_dc, sx - rad, sy - rad, sx + rad + 1, sy + rad + 1);
    SelectObject(g_dc, ob); SelectObject(g_dc, op);
    DeleteObject(b); DeleteObject(p);
}

static void draw_car(void)
{
    static const int shape[4][2] = { { 0, -15 }, { 10, 11 }, { 0, 5 }, { -10, 11 } };
    POINT pts[4];
    int sx, sy;
    double a = (p_heading - v_rot) * PI / 180.0, c = cos(a), s = sin(a);
    HBRUSH b = CreateSolidBrush(g_gps.valid ? rgb(30, 110, 255) : rgb(130, 130, 130));
    HPEN p = CreatePen(PS_SOLID, 2, rgb(255, 255, 255));
    HGDIOBJ ob, op;
    w2s(p_wx, p_wy, &sx, &sy);
    for (int i = 0; i < 4; i++) {
        pts[i].x = sx + (int) (shape[i][0] * c - shape[i][1] * s);
        pts[i].y = sy + (int) (shape[i][0] * s + shape[i][1] * c);
    }
    ob = SelectObject(g_dc, b); op = SelectObject(g_dc, p);
    Polygon(g_dc, pts, 4);
    SelectObject(g_dc, ob); SelectObject(g_dc, op);
    DeleteObject(b); DeleteObject(p);
}

static int mod_angle(int type, int mod)
{
    switch (mod) {
    case D_UTURN: return 180;
    case D_SHARP_LEFT: return -135;
    case D_LEFT: return type == M_FORK || type == M_OFFRAMP || type == M_ONRAMP || type == M_MERGE ? -40 : -90;
    case D_SLIGHT_LEFT: return -40;
    case D_SLIGHT_RIGHT: return 40;
    case D_RIGHT: return type == M_FORK || type == M_OFFRAMP || type == M_ONRAMP || type == M_MERGE ? 40 : 90;
    case D_SHARP_RIGHT: return 135;
    default: return 0;
    }
}

/* a manoeuvre pictogram in a size x size box with centre (cx, cy) */
static void draw_arrow(int cx, int cy, int size, int type, int mod, int exit_no, COLORREF col)
{
    int pw = size / 7 < 2 ? 2 : size / 7;
    HPEN pen = CreatePen(PS_SOLID, pw, col);
    HBRUSH br = CreateSolidBrush(col);
    HGDIOBJ op = SelectObject(g_dc, pen), ob = SelectObject(g_dc, br);
    if (type == M_ARRIVE) {
        int r = size / 3;
        HBRUSH hole = CreateSolidBrush(rgb(20, 24, 28));
        Ellipse(g_dc, cx - r, cy - r, cx + r + 1, cy + r + 1);
        SelectObject(g_dc, hole);
        Ellipse(g_dc, cx - r / 2, cy - r / 2, cx + r / 2 + 1, cy + r / 2 + 1);
        SelectObject(g_dc, br);
        DeleteObject(hole);
    } else if (type == M_ROUNDABOUT) {
        int r = size * 3 / 10;
        char num[4];
        HBRUSH hole = (HBRUSH) GetStockObject(NULL_BRUSH);
        SelectObject(g_dc, hole);
        Ellipse(g_dc, cx - r, cy - r, cx + r + 1, cy + r + 1);
        SelectObject(g_dc, br);
        if (exit_no) {
            snprintf(num, sizeof num, "%d", exit_no);
            text(cx - r, cy - r, 2 * r, 2 * r, size > 30 ? f_med : f_small, col, num, DT_CENTER | DT_VCENTER);
        }
    } else if (mod == D_UTURN) {
        POINT p[4] = { { cx + size / 5, cy + size * 2 / 5 }, { cx + size / 5, cy - size / 4 },
                       { cx - size / 5, cy - size / 4 }, { cx - size / 5, cy + size / 8 } };
        POINT h[3] = { { cx - size / 5, cy + size * 2 / 5 }, { cx - size / 5 - size / 5, cy + size / 10 }, { cx - size / 5 + size / 5, cy + size / 10 } };
        Polyline(g_dc, p, 4);
        Polygon(g_dc, h, 3);
    } else {
        double a = mod_angle(type, mod) * PI / 180.0, s = sin(a), c = cos(a);
        int stem = size * 2 / 5, arm = a == 0 ? size * 3 / 10 : size * 3 / 10, head = size / 4;
        int ex = cx, ey = cy + (a == 0 ? 0 : size / 10);                 /* elbow */
        int tx = ex + (int) (arm * s), ty = ey - (int) (arm * c);        /* start of the head */
        POINT p[3] = { { cx, cy + stem }, { ex, ey }, { tx, ty } };
        POINT h[3] = { { tx + (int) (head * s), ty - (int) (head * c) },
                       { tx + (int) (head * 0.7 * c), ty + (int) (head * 0.7 * s) },
                       { tx - (int) (head * 0.7 * c), ty - (int) (head * 0.7 * s) } };
        Polyline(g_dc, p, 3);
        Polygon(g_dc, h, 3);
    }
    SelectObject(g_dc, op); SelectObject(g_dc, ob);
    DeleteObject(pen); DeleteObject(br);
}

static void draw_lanes(const step_t *s)
{
    int bw = 26, total = s->nlanes * bw, x = (W - total) / 2, y = H - 30 - 34;
    if (s->nlanes < 2) return;
    fill(x - 3, y - 3, total + 6, 34, rgb(20, 24, 28));
    for (int i = 0; i < s->nlanes; i++) {
        int valid = s->lanes[i] & LANE_VALID;
        COLORREF col = valid ? rgb(255, 255, 255) : rgb(95, 100, 105);
        fill(x + i * bw + 1, y, bw - 2, 28, valid ? rgb(30, 90, 60) : rgb(40, 44, 50));
        for (int m = D_UTURN; m <= D_SHARP_RIGHT; m++)
            if (s->lanes[i] & (1 << m)) draw_arrow(x + i * bw + bw / 2, y + 13, 22, M_TURN, m, 0, col);
        if (!(s->lanes[i] & 0x1FE)) draw_arrow(x + i * bw + bw / 2, y + 13, 22, M_TURN, D_STRAIGHT, 0, col);
    }
}

/* ---- screens ----------------------------------------------------------------- */
static void draw_map_screen(void)
{
    char buf[200];
    set_view_frame();
    draw_map();
    draw_route();
    if (g_route) dot(g_route->wx[g_route->npts - 1], g_route->wy[g_route->npts - 1], 7, rgb(220, 40, 40), rgb(255, 255, 255));
    if (g_guiding && g_guide.next >= 0) {
        const step_t *n = &g_route->steps[g_guide.next];
        dot(g_route->wx[n->pt], g_route->wy[n->pt], 5, rgb(255, 255, 255), rgb(18, 60, 160));
    }
    if (g_pin) dot(pin_wx, pin_wy, 7, rgb(255, 150, 0), rgb(255, 255, 255));
    draw_car();

    /* top panel: next manoeuvre */
    if (g_guiding && g_route) {
        const step_t *n = g_guide.next >= 0 ? &g_route->steps[g_guide.next] : NULL;
        int off = g_guide.snap.lateral > 50;
        fill(0, 0, W, 54, rgb(20, 24, 28));
        if (off) {
            text(10, 0, W - 20, 54, f_med, rgb(255, 200, 80), g_req_busy ? "Recalculating the route..." : "Off the route", DT_VCENTER);
        } else if (g_guide.arrived) {
            draw_arrow(28, 26, 48, M_ARRIVE, 0, 0, rgb(255, 255, 255));
            text(60, 0, W - 64, 30, f_big, rgb(255, 255, 255), "Arrived", DT_VCENTER);
            text(60, 29, W - 64, 24, f_med, rgb(200, 215, 230), g_route->dname, DT_VCENTER | DT_END_ELLIPSIS);
        } else if (n) {
            char d[24], t[200];
            int chain = -1;
            for (int j = g_guide.next + 1; j < g_route->nsteps; j++)
                if (step_spoken(&g_route->steps[j])) { if (g_route->steps[j].at - n->at < 150) chain = j; break; }
            draw_arrow(28, 26, 48, n->type, n->mod, n->exit, rgb(255, 255, 255));
            fmt_dist(g_guide.to_next, d, sizeof d);
            step_text(n, t, sizeof t);
            text(60, 0, 200, 30, f_big, rgb(255, 255, 255), d, DT_VCENTER);
            text(60, 29, W - 64 - (chain >= 0 ? 44 : 0), 24, f_med, rgb(200, 215, 230), t, DT_VCENTER | DT_END_ELLIPSIS);
            if (chain >= 0) {
                const step_t *c = &g_route->steps[chain];
                fill(W - 44, 4, 40, 46, rgb(40, 46, 54));
                draw_arrow(W - 24, 24, 30, c->type, c->mod, c->exit, rgb(200, 215, 230));
            }
            if (g_guide.to_next < 900) draw_lanes(n);
        }
    }

    /* bottom bar */
    fill(0, H - 30, W, 30, rgb(20, 24, 28));
    button(B_MENU, 0, H - 30, 58, 30, "Menu", f_small, 1);
    if (g_guiding && g_route) {
        SYSTEMTIME st;
        int secs = (int) g_guide.remain_s, mins;
        char d[24];
        GetLocalTime(&st);
        mins = st.wHour * 60 + st.wMinute + (secs + 30) / 60;
        fmt_dist(g_guide.remain_m, d, sizeof d);
        snprintf(buf, sizeof buf, "%02d:%02d    %s    %d:%02d h", (mins / 60) % 24, mins % 60, d, secs / 3600, (secs / 60) % 60);
        text(68, H - 30, 270, 30, f_med, rgb(255, 255, 255), buf, DT_VCENTER);
        snprintf(buf, sizeof buf, "%d km/h", (int) (g_gps.speed * 3.6f + 0.5f));
        text(W - 110, H - 30, 104, 30, f_med, rgb(200, 215, 230), buf, DT_VCENTER | DT_RIGHT);
    } else if (g_pin) {
        button(B_GO, W - 124, H - 30, 124, 30, "Navigate here", f_small, 1);
        button(B_NOPIN, W - 124 - 60, H - 30, 58, 30, "Clear", f_small, 1);
    } else {
        int q, mem, net, disk;
        tiles_stats(&q, &mem, &net, &disk);
        if (g_gps.valid) snprintf(buf, sizeof buf, "GPS %d sats  %.4f %.4f  z%d%s", g_gps.sats, p_lat, p_lon, v_zoom, q ? "  loading" : "");
        else snprintf(buf, sizeof buf, "No GPS fix  z%d%s", v_zoom, q ? "  loading" : "");
        text(68, H - 30, W - 72, 30, f_small, rgb(200, 215, 230), buf, DT_VCENTER | DT_END_ELLIPSIS);
    }

    /* map buttons */
    {
        int by = g_guiding ? 62 : 8;
        button(B_ZIN, W - 44, by, 40, 40, "+", f_big, 1);
        button(B_ZOUT, W - 44, by + 44, 40, 40, "-", f_big, 1);
        if (!v_follow || v_userzoom) button(B_CENTER, W - 44, by + 88, 40, 40, "O", f_med, 1);
    }
    if (net_fail_streak >= 3) {
        fill(4, g_guiding ? 58 : 4, 76, 20, rgb(170, 30, 30));
        text(4, g_guiding ? 58 : 4, 76, 20, f_small, rgb(255, 255, 255), "no data link", DT_CENTER | DT_VCENTER);
    }
    if (g_req_busy && !(g_guiding && g_guide.snap.lateral > 50)) {
        fill(W / 2 - 110, H - 64, 220, 26, rgb(20, 24, 28));
        text(W / 2 - 110, H - 64, 220, 26, f_small, rgb(255, 255, 255), "Calculating the route...", DT_CENTER | DT_VCENTER);
    } else if (g_toast[0] && (int) (g_toast_until - GetTickCount()) > 0) {
        fill(20, H - 66, W - 40, 28, rgb(20, 24, 28));
        text(24, H - 66, W - 48, 28, f_small, rgb(255, 230, 150), g_toast, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
    }
}

static void draw_menu(void)
{
    static const int ids[10] = { M_DEST, M_STOP, M_OVERVIEW, M_STEPS, M_REPEAT, M_VOICE, M_NIGHT, M_HEAD, M_BACK, M_EXIT };
    const char *label[10] = { "Enter destination", "Stop guidance", "Route overview", "Instructions", "Repeat instruction",
                              cfg.voice ? "Voice: on" : "Voice: off", cfg.night ? "Colours: night" : "Colours: day",
                              cfg.heading_up ? "Map: heading up" : "Map: north up", "Back to the map", "Exit" };
    fill(0, 0, W, H, rgb(12, 14, 18));
    text(10, 0, W - 20, 30, f_med, rgb(200, 215, 230), "Navigation  " NAV_VERSION, DT_VCENTER);
    for (int i = 0; i < 10; i++) {
        int needs_route = ids[i] == M_STOP || ids[i] == M_REPEAT || ids[i] == M_OVERVIEW || ids[i] == M_STEPS;
        button(ids[i], 6 + (i % 2) * (W / 2), 32 + (i / 2) * 48, W / 2 - 12, 44, label[i], f_med, !needs_route || g_guiding);
    }
}

/* the manoeuvres of the route as a list */
static void draw_steps(void)
{
    const route_t *r = g_route;
    int shown = 0, idx = 0, per = 5;
    char buf[260], d[24];
    fill(0, 0, W, H, rgb(12, 14, 18));
    if (!r) { g_screen = SCR_MAP; return; }
    fmt_dist(r->dist, d, sizeof d);
    snprintf(buf, sizeof buf, "%s   %s   %d:%02d h", r->dname[0] ? r->dname : "Route", d, (int) r->dur / 3600, ((int) r->dur / 60) % 60);
    text(8, 0, W - 16, 28, f_med, rgb(200, 215, 230), buf, DT_VCENTER | DT_END_ELLIPSIS);
    for (int i = 1; i < r->nsteps; i++) {
        const step_t *st = &r->steps[i];
        if (!step_spoken(st)) continue;
        if (idx++ < g_steps_page * per) continue;
        if (shown == per) { shown++; break; }
        int y = 30 + shown * 41;
        fill(4, y, W - 8, 39, rgb(28, 32, 38));
        draw_arrow(26, y + 19, 34, st->type, st->mod, st->exit, rgb(255, 255, 255));
        fmt_dist(st->at, d, sizeof d);
        text(52, y, 78, 39, f_med, rgb(255, 255, 255), d, DT_VCENTER);
        step_text(st, buf, sizeof buf);
        text(132, y, W - 140, 39, f_small, rgb(200, 215, 230), buf, DT_VCENTER | DT_END_ELLIPSIS);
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
    int kw = W / 10, kh = 45;
    fill(0, 0, W, H, rgb(12, 14, 18));
    fill(4, 4, W - 8, 38, rgb(240, 240, 240));
    to_utf8(g_text, t, sizeof t - 2);
    strcat(t, "_");
    text(10, 4, W - 20, 38, f_med, rgb(0, 0, 0), t[1] ? t : "Destination: address or place_", DT_VCENTER);
    for (int r = 0; r < 3; r++) {
        const char *row = k_rows[g_keys_sym][r];
        int n = (int) strlen(row), x0 = (W - n * kw) / 2 - (r == 2 ? kw / 2 : 0);
        for (int i = 0; i < n; i++) {
            char l[2] = { row[i], 0 };
            button(K_KEY + (unsigned char) row[i], x0 + i * kw, 46 + r * kh, kw - 2, kh - 2, l, f_med, 1);
        }
        if (r == 2) button(K_BKSP, x0 + n * kw, 46 + r * kh, kw - 2, kh - 2, "<", f_med, 1);
    }
    button(K_CANCEL, 2, 46 + 3 * kh, 80, kh - 2, "Cancel", f_small, 1);
    button(K_SYM, 84, 46 + 3 * kh, 60, kh - 2, g_keys_sym ? "ABC" : "123", f_small, 1);
    button(K_SPACE, 146, 46 + 3 * kh, 200, kh - 2, "space", f_small, 1);
    button(K_SEARCH, 348, 46 + 3 * kh, W - 350, kh - 2, "Search", f_med, g_text[0] != 0);
    if (g_toast[0] && (int) (g_toast_until - GetTickCount()) > 0)
        text(10, H - 44, W - 20, 40, f_small, rgb(255, 230, 150), g_toast, DT_VCENTER | DT_END_ELLIPSIS);
}

static void draw_results(void)
{
    fill(0, 0, W, H, rgb(12, 14, 18));
    text(10, 0, W - 20, 30, f_med, rgb(200, 215, 230), g_nplaces ? "Choose a destination" : "Searching...", DT_VCENTER);
    for (int i = 0; i < g_nplaces; i++)
        button(R_PLACE + i, 4, 32 + i * 40, W - 8, 38, g_places[i].name, f_small, 1);
    button(R_CANCEL, 4, H - 36, 120, 34, "Cancel", f_small, 1);
}

static void render(void)
{
    g_nbtn = 0;
    switch (g_screen) {
    case SCR_MENU: draw_menu(); break;
    case SCR_KEYS: draw_keys(); break;
    case SCR_RESULTS: draw_results(); break;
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
        if (!res->reroute) {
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
    int n = geocode(q, p_lat, p_lon, pl, 5, err, sizeof err);
    if (n < 1) { strncpy(pl[0].name, err, sizeof pl[0].name - 1); n = 0; }
    PostMessageW(g_wnd, WM_APP_PLACES, n, (LPARAM) pl);
    free(q);
    return 0;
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
    g_gps_count++;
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
        return;
    }
    if (id >= R_PLACE && id < R_PLACE + 5) {
        dest_t d;
        place_t *p = &g_places[id - R_PLACE];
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
    switch (id) {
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
    case M_DEST: g_text[0] = 0; g_keys_sym = 0; g_toast[0] = 0; g_screen = SCR_KEYS; break;
    case M_STOP: stop_guidance(); g_screen = SCR_MAP; break;
    case M_VOICE: cfg.voice = !cfg.voice; break;
    case M_NIGHT: cfg.night = !cfg.night; tiles_flush(); break;
    case M_HEAD: cfg.heading_up = !cfg.heading_up; break;
    case M_REPEAT: if (g_last_utter.nclips) voice_say(&g_last_utter); g_screen = SCR_MAP; break;
    case M_BACK: g_screen = SCR_MAP; break;
    case M_OVERVIEW: fit_route(); g_screen = SCR_MAP; break;
    case M_STEPS: g_steps_page = 0; g_screen = SCR_STEPS; break;
    case S_PREV: if (g_steps_page) g_steps_page--; break;
    case S_NEXT: g_steps_page++; break;
    case S_BACK: g_screen = SCR_MAP; break;
    case M_EXIT: PostMessageW(g_wnd, WM_CLOSE, 0, 0); break;
    case K_BKSP: { int n = (int) wcslen(g_text); if (n) g_text[n - 1] = 0; break; }
    case K_SPACE: { int n = (int) wcslen(g_text); if (n && n < 90) { g_text[n] = L' '; g_text[n + 1] = 0; } break; }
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
        render();
        BitBlt(dc, 0, 0, W, H, g_dc, 0, 0, SRCCOPY);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: InvalidateRect(w, NULL, FALSE); return 0;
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
    case WM_LBUTTONDOWN: {
        int x = (short) LOWORD(lp), y = (short) HIWORD(lp);
        SetCapture(w);
        g_down_x = x; g_down_y = y; g_panned = 0;
        g_down_btn = hit(x, y);
        g_drag = g_down_btn < 0 && g_screen == SCR_MAP && y < H - 30 && !(g_guiding && y < 54);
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
    lf.lfQuality = DEFAULT_QUALITY;
    wcscpy(lf.lfFaceName, L"Tahoma");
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
    nlog("navclient " NAV_VERSION " starting");
    W = GetSystemMetrics(SM_CXSCREEN); H = GetSystemMetrics(SM_CYSCREEN);
    if (W > 800 || W < 240) { W = 480; H = 272; }
    {   /* the rotated view samples a square north-up map that covers the screen at any angle */
        int ay = H * 62 / 100, reach = (int) sqrt((double) (W / 2) * (W / 2) + (double) ay * ay) + 4;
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
    f_small = font(13, 0); f_med = font(17, 0); f_big = font(25, 1);

    p_lat = cfg.home_lat; p_lon = cfg.home_lon;
    world_from_ll(p_lat, p_lon, &p_wx, &p_wy);
    v_wx = p_wx; v_wy = p_wy; v_zoom = cfg.zoom;

    net_init();
    tiles_init(g_wnd);
    voice_init();
    gps_init(g_wnd);
    httpd_init(g_wnd);
    appcom_init(g_wnd);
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
