/*
 * vmap.c: offline vector map. One file holds three levels of detail (data
 * tiles at zoom 7, 10 and 13), each tile a zlib-compressed list of polygons
 * and lines in tile units (4096 per tile side, delta-coded varints), sorted
 * in drawing order. A display tile at any zoom is drawn from the data tile
 * that contains it. See tools/mkvmap.py for the writer and the format.
 *
 * Nothing here uses gfx.c: that module keeps its target in globals and
 * belongs to the window thread, while this runs on the tile threads.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "vmap.h"

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION g_lock;
#define LOCK() EnterCriticalSection(&g_lock)
#define UNLOCK() LeaveCriticalSection(&g_lock)
#define LOCK_INIT() InitializeCriticalSection(&g_lock)
#else
#define LOCK()
#define UNLOCK()
#define LOCK_INIT()
#endif

/* the inflate of stb_image, compiled in tiles.c (or in the host test) */
char *stbi_zlib_decode_malloc(const char *buffer, int len, int *outlen);

#define TILE 256
#define UNITS 4096
#define NLEVEL 3
#define NCACHE 4

/* feature kinds, in drawing order */
enum { K_END = 0, K_BUILTUP = 1, K_INDUSTRY, K_FOREST, K_PARK, K_WATER, K_ISLAND,
       K_WATERWAY = 10, K_RAIL,
       K_SERVICE = 20, K_STREET, K_TERTIARY, K_SECONDARY, K_PRIMARY, K_TRUNK, K_MOTORWAY };

typedef struct { uint32_t z, x0, y0, w, h, index; } level_t;
typedef struct { int level; uint32_t tx, ty; unsigned char *data; int len; unsigned stamp; } blob_t;

static FILE *g_f;
static level_t g_lv[NLEVEL];
static int g_nlv;
static blob_t g_cache[NCACHE];
static unsigned g_stamp;
static vplace_t *g_places;
static int g_nplaces;
static char *g_names;

static uint32_t rd32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t) p[3] << 24); }

int vmap_loaded(void) { return g_f != NULL; }
int vmap_min_zoom(void) { return g_nlv ? (int) g_lv[0].z : 0; }
int vmap_place_count(void) { return g_nplaces; }
const vplace_t *vmap_place(int i) { return &g_places[i]; }
int vmap_place_zoom(int rank) { return rank <= 1 ? 7 : rank == 2 ? 9 : rank == 3 ? 11 : rank == 4 ? 13 : 15; }

int vmap_open(const char *path)
{
    unsigned char h[12 + NLEVEL * 24 + 12];
    uint32_t poff, pcount;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fread(h, 1, sizeof h, f) != sizeof h || memcmp(h, "VMP1", 4) || rd32(h + 8) != NLEVEL) { fclose(f); return 0; }
    for (int i = 0; i < NLEVEL; i++) {
        const unsigned char *p = h + 12 + i * 24;
        g_lv[i].z = rd32(p); g_lv[i].x0 = rd32(p + 4); g_lv[i].y0 = rd32(p + 8);
        g_lv[i].w = rd32(p + 12); g_lv[i].h = rd32(p + 16); g_lv[i].index = rd32(p + 20);
    }
    poff = rd32(h + 12 + NLEVEL * 24); pcount = rd32(h + 16 + NLEVEL * 24);
    if (pcount && pcount < 200000 && fseek(f, (long) poff, SEEK_SET) == 0) {
        unsigned char e[10];
        size_t cap = 0, used = 0;
        g_places = calloc(pcount, sizeof *g_places);
        for (uint32_t i = 0; g_places && i < pcount; i++) {
            if (fread(e, 1, 10, f) != 10) break;
            if (used + e[9] + 1 > cap) {
                char *n = realloc(g_names, cap = cap * 2 + 4096);
                if (!n) break;
                g_names = n;
            }
            if (fread(g_names + used, 1, e[9], f) != e[9]) break;
            g_names[used + e[9]] = 0;
            g_places[i].wx = rd32(e); g_places[i].wy = rd32(e + 4); g_places[i].rank = e[8];
            g_places[i].name = (const char *) used;          /* offset for now: the block may still move */
            used += e[9] + 1;
            g_nplaces = (int) i + 1;
        }
        for (int i = 0; i < g_nplaces; i++) g_places[i].name = g_names + (size_t) g_places[i].name;
    }
    g_nlv = NLEVEL;
    LOCK_INIT();
    g_f = f;
    return 1;
}

/* the unpacked data tile, from the cache or the file; NULL if there is none */
static const blob_t *blob(int level, uint32_t tx, uint32_t ty)
{
    const level_t *lv = &g_lv[level];
    unsigned char e[8], *packed;
    uint32_t off, clen;
    int victim = 0, len = 0;
    char *data;
    for (int i = 0; i < NCACHE; i++) {
        if (g_cache[i].data && g_cache[i].level == level && g_cache[i].tx == tx && g_cache[i].ty == ty) {
            g_cache[i].stamp = ++g_stamp;
            return &g_cache[i];
        }
        if (g_cache[i].stamp < g_cache[victim].stamp) victim = i;
    }
    if (fseek(g_f, (long) (lv->index + ((ty - lv->y0) * lv->w + (tx - lv->x0)) * 8), SEEK_SET) != 0) return NULL;
    if (fread(e, 1, 8, g_f) != 8) return NULL;
    off = rd32(e); clen = rd32(e + 4);
    if (!off || !clen || clen > 8u * 1024 * 1024) return NULL;
    packed = malloc(clen);
    if (!packed) return NULL;
    if (fseek(g_f, (long) off, SEEK_SET) != 0 || fread(packed, 1, clen, g_f) != clen) { free(packed); return NULL; }
    data = stbi_zlib_decode_malloc((const char *) packed, (int) clen, &len);
    free(packed);
    if (!data) return NULL;
    free(g_cache[victim].data);
    g_cache[victim].data = (unsigned char *) data; g_cache[victim].len = len;
    g_cache[victim].level = level; g_cache[victim].tx = tx; g_cache[victim].ty = ty;
    g_cache[victim].stamp = ++g_stamp;
    return &g_cache[victim];
}

/* ---- drawing into one tile ---------------------------------------------- */

static inline uint16_t rgb(int r, int g, int b) { return (uint16_t) (((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)); }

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

/* a capsule: all points within width/2 of the segment (the code of gfx_line) */
static void line(uint16_t *px, float x0, float y0, float x1, float y1, float width, uint16_t col)
{
    float dx = x1 - x0, dy = y1 - y0, len = (float) sqrt(dx * dx + dy * dy), r = width * 0.5f;
    int ux = len > 0.001f ? (int) (dx / len * 16384.0f) : 16384, uy = len > 0.001f ? (int) (dy / len * 16384.0f) : 0;
    int len8 = (int) (len * 256.0f), r8 = (int) (r * 256.0f), lim = r8 + 256;
    int bx0 = (int) floor((x0 < x1 ? x0 : x1) - r - 1), bx1 = (int) ceil((x0 > x1 ? x0 : x1) + r + 1);
    int by0 = (int) floor((y0 < y1 ? y0 : y1) - r - 1), by1 = (int) ceil((y0 > y1 ? y0 : y1) + r + 1);
    int ax4 = (int) (x0 * 16.0f), ay4 = (int) (y0 * 16.0f);
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > TILE) bx1 = TILE;
    if (by1 > TILE) by1 = TILE;
    if (bx0 >= bx1 || by0 >= by1) return;
    for (int y = by0; y < by1; y++) {
        int py = y * 16 + 8 - ay4, pxs = bx0 * 16 + 8 - ax4;
        int along = pxs * ux + py * uy, perp = pxs * uy - py * ux;      /* Q18 */
        uint16_t *row = px + y * TILE;
        for (int x = bx0; x < bx1; x++, along += ux * 16, perp += uy * 16) {
            int al = along >> 10, pe = perp >> 10, d, cov;              /* Q8 pixels */
            if (pe < 0) pe = -pe;
            if (pe >= lim) continue;
            if (al < 0 || al > len8) {
                int ex = al < 0 ? -al : al - len8;
                if (ex >= lim) continue;
                d = (int) isqrt((unsigned) (ex * ex + pe * pe));
            } else d = pe;
            cov = r8 + 128 - d;                                         /* Q8, full at >= 256 */
            if (cov <= 0) continue;
            put(row + x, col, cov >= 256 ? 32 : cov >> 3);
        }
    }
}

/* fill one ring, even-odd, sampled at pixel centres. xy: n points, closed implicitly. */
static void fill(uint16_t *px, const float *xy, int n, uint16_t col)
{
    static float xs[512];
    float miny = 1e9f, maxy = -1e9f;
    int y0, y1;
    if (n < 3) return;
    for (int i = 0; i < n; i++) {
        if (xy[2 * i + 1] < miny) miny = xy[2 * i + 1];
        if (xy[2 * i + 1] > maxy) maxy = xy[2 * i + 1];
    }
    y0 = (int) floor(miny); y1 = (int) ceil(maxy);
    if (y0 < 0) y0 = 0;
    if (y1 > TILE) y1 = TILE;
    for (int y = y0; y < y1; y++) {
        float sy = y + 0.5f;
        int k = 0;
        for (int i = 0, j = n - 1; i < n; j = i++) {
            float ya = xy[2 * j + 1], yb = xy[2 * i + 1];
            if ((ya <= sy) == (yb <= sy)) continue;
            if (k < 512) xs[k++] = xy[2 * j] + (sy - ya) * (xy[2 * i] - xy[2 * j]) / (yb - ya);
        }
        for (int a = 1; a < k; a++) {                       /* insertion sort: k is small */
            float v = xs[a];
            int b = a - 1;
            while (b >= 0 && xs[b] > v) { xs[b + 1] = xs[b]; b--; }
            xs[b + 1] = v;
        }
        for (int a = 0; a + 1 < k; a += 2) {
            int xa = (int) ceil(xs[a] - 0.5f), xb = (int) ceil(xs[a + 1] - 0.5f);
            uint16_t *row = px + y * TILE;
            if (xa < 0) xa = 0;
            if (xb > TILE) xb = TILE;
            for (int x = xa; x < xb; x++) row[x] = col;
        }
    }
}

typedef struct { uint16_t land, builtup, industry, forest, park, water, waterway, rail,
                 street, street_edge, mid, mid_edge, major, major_edge, motorway, motorway_edge; } palette_t;

static void palette(palette_t *p, int night)
{
    if (!night) {
        p->land = rgb(242, 239, 233); p->builtup = rgb(232, 228, 220); p->industry = rgb(224, 221, 226);
        p->forest = rgb(196, 222, 178); p->park = rgb(212, 234, 196); p->water = rgb(158, 204, 232);
        p->waterway = rgb(158, 204, 232); p->rail = rgb(168, 168, 172);
        p->street = rgb(255, 255, 255); p->street_edge = rgb(206, 200, 190);
        p->mid = rgb(255, 250, 214); p->mid_edge = rgb(206, 192, 140);
        p->major = rgb(255, 224, 130); p->major_edge = rgb(204, 160, 70);
        p->motorway = rgb(250, 164, 80); p->motorway_edge = rgb(196, 110, 40);
    } else {
        p->land = rgb(24, 28, 36); p->builtup = rgb(30, 34, 44); p->industry = rgb(32, 34, 46);
        p->forest = rgb(20, 40, 36); p->park = rgb(22, 44, 38); p->water = rgb(10, 26, 48);
        p->waterway = rgb(10, 26, 48); p->rail = rgb(70, 72, 80);
        p->street = rgb(64, 70, 84); p->street_edge = rgb(36, 40, 50);
        p->mid = rgb(92, 92, 84); p->mid_edge = rgb(48, 48, 44);
        p->major = rgb(132, 110, 56); p->major_edge = rgb(70, 58, 30);
        p->motorway = rgb(170, 100, 40); p->motorway_edge = rgb(86, 50, 20);
    }
}

/* road width in pixels at a zoom level; 0 means not drawn at this zoom */
static float road_width(int kind, int z)
{
    static const float grow[] = { 0.30f, 0.30f, 0.30f, 0.30f, 0.30f, 0.30f, 0.30f, 0.32f, 0.36f, 0.40f,
                                  0.46f, 0.55f, 0.68f, 0.85f, 1.15f, 1.60f, 2.40f, 3.60f, 5.40f, 8.00f };
    float base;
    switch (kind) {
    case K_MOTORWAY: base = 5.6f; break;
    case K_TRUNK: base = 5.0f; break;
    case K_PRIMARY: base = 4.6f; break;
    case K_SECONDARY: base = 4.0f; break;
    case K_TERTIARY: base = 3.6f; break;
    case K_STREET: if (z < 13) return 0; base = 2.8f; break;
    case K_SERVICE: if (z < 15) return 0; base = 1.5f; break;
    default: return 0;
    }
    if (z > 19) z = 19;
    base *= grow[z];
    return base < 1.0f ? 1.0f : base;
}

static const unsigned char *varint(const unsigned char *p, const unsigned char *end, uint32_t *v)
{
    uint32_t r = 0;
    int s = 0;
    while (p < end) {
        unsigned char c = *p++;
        r |= (uint32_t) (c & 0x7f) << s;
        if (!(c & 0x80)) break;
        s += 7;
        if (s > 28) break;
    }
    *v = r;
    return p;
}

#define MAXPTS 6000
static float g_xy[MAXPTS * 2];

/* read one feature's points into g_xy (pixels of this display tile); returns
 * the position after it, the kind in *kind, the count in *n (0 if it can be
 * skipped: outside the tile by more than margin pixels) */
static const unsigned char *feature(const unsigned char *p, const unsigned char *end, int *kind, int *n,
                                    float scale, float ox, float oy, float margin)
{
    uint32_t cnt, v;
    int32_t ux = 0, uy = 0;
    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    int k = 0;
    *kind = *p++;
    *n = 0;
    if (*kind == K_END) return NULL;
    p = varint(p, end, &cnt);
    for (uint32_t i = 0; i < cnt && p < end; i++) {
        float x, y;
        p = varint(p, end, &v); ux += (int32_t) ((v >> 1) ^ (uint32_t) -(int32_t) (v & 1));
        p = varint(p, end, &v); uy += (int32_t) ((v >> 1) ^ (uint32_t) -(int32_t) (v & 1));
        if (k >= MAXPTS) continue;
        x = ux * scale - ox; y = uy * scale - oy;
        g_xy[2 * k] = x; g_xy[2 * k + 1] = y; k++;
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
    }
    if (maxx < -margin || maxy < -margin || minx > TILE + margin || miny > TILE + margin) return p;
    *n = k;
    return p;
}

static void polyline(uint16_t *px, int n, float width, uint16_t col)
{
    float r = width * 0.5f + 1;
    for (int i = 0; i + 1 < n; i++) {
        const float *a = g_xy + 2 * i, *b = a + 2;
        if ((a[0] < -r && b[0] < -r) || (a[1] < -r && b[1] < -r) || (a[0] > TILE + r && b[0] > TILE + r) ||
            (a[1] > TILE + r && b[1] > TILE + r)) continue;
        line(px, a[0], a[1], b[0], b[1], width, col);
    }
}

int vmap_covers(int z, int x, int y)
{
    const level_t *lv;
    int shift;
    uint32_t tx, ty;
    if (!g_f || z < (int) g_lv[0].z) return 0;
    lv = &g_lv[z >= (int) g_lv[2].z ? 2 : z >= (int) g_lv[1].z ? 1 : 0];
    shift = z - (int) lv->z;
    if (shift > 12) return 0;
    tx = (uint32_t) x >> shift; ty = (uint32_t) y >> shift;
    return tx >= lv->x0 && ty >= lv->y0 && tx < lv->x0 + lv->w && ty < lv->y0 + lv->h;
}

int vmap_render(int z, int x, int y, uint16_t *out, int night)
{
    int level, shift, kind, n;
    const level_t *lv;
    const blob_t *b;
    const unsigned char *p, *end, *roads = NULL;
    uint32_t tx, ty;
    float scale, ox, oy;
    palette_t pal;
    if (!g_f || z < (int) g_lv[0].z) return 0;
    level = z >= (int) g_lv[2].z ? 2 : z >= (int) g_lv[1].z ? 1 : 0;
    lv = &g_lv[level];
    shift = z - (int) lv->z;
    if (shift > 12) return 0;
    tx = (uint32_t) x >> shift; ty = (uint32_t) y >> shift;
    if (tx < lv->x0 || ty < lv->y0 || tx >= lv->x0 + lv->w || ty >= lv->y0 + lv->h) return 0;
    palette(&pal, night);
    for (int i = 0; i < TILE * TILE; i++) out[i] = pal.land;
    LOCK();
    b = blob(level, tx, ty);
    if (!b) { UNLOCK(); return 1; }                 /* inside the coverage, nothing there */
    scale = (float) (TILE << shift) / UNITS;
    ox = (float) ((x - (int) (tx << shift)) * TILE); oy = (float) ((y - (int) (ty << shift)) * TILE);
    p = b->data; end = b->data + b->len;
    /* areas and thin lines, in file order */
    while (p && p < end) {
        const unsigned char *at = p;
        p = feature(p, end, &kind, &n, scale, ox, oy, 24);
        if (!p) break;
        if (kind >= K_SERVICE) { roads = at; break; }
        if (!n) continue;
        switch (kind) {
        case K_BUILTUP: fill(out, g_xy, n, pal.builtup); break;
        case K_INDUSTRY: fill(out, g_xy, n, pal.industry); break;
        case K_FOREST: fill(out, g_xy, n, pal.forest); break;
        case K_PARK: fill(out, g_xy, n, pal.park); break;
        case K_WATER: fill(out, g_xy, n, pal.water); break;
        case K_ISLAND: fill(out, g_xy, n, pal.land); break;
        case K_WATERWAY: polyline(out, n, z >= 15 ? 5.0f : z >= 13 ? 3.0f : 1.6f, pal.waterway); break;
        case K_RAIL: if (z >= 11) polyline(out, n, z >= 15 ? 2.0f : 1.2f, pal.rail); break;
        }
    }
    /* roads: every edge first, then every fill, so that crossings join cleanly */
    for (int pass = 0; roads && pass < 2; pass++) {
        if (pass == 0 && z < 12) continue;          /* too thin for an edge */
        p = roads;
        while (p && p < end) {
            float w;
            uint16_t col;
            p = feature(p, end, &kind, &n, scale, ox, oy, 24);
            if (!p) break;
            if (!n || (w = road_width(kind, z)) == 0) continue;
            if (kind == K_MOTORWAY) col = pass ? pal.motorway : pal.motorway_edge;
            else if (kind >= K_PRIMARY) col = pass ? pal.major : pal.major_edge;
            else if (kind == K_SECONDARY) col = pass ? pal.mid : pal.mid_edge;
            else col = pass ? pal.street : pal.street_edge;
            if (pass == 0) { if (w < 2.2f) continue; w += 2.0f; }
            polyline(out, n, w, col);
        }
    }
    UNLOCK();
    return 1;
}
