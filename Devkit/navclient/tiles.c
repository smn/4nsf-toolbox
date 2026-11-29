/*
 * tiles.c: raster map tiles. A fixed set of decoded 256x256 RGB565 tiles in
 * memory, the downloaded files in a folder tree on flash (z\x\y.png), and
 * two worker threads that load from flash or the network on request.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_ASSERT(x) ((void) 0)
#include "stb_image.h"
#include "vmap.h"

typedef struct { int z, x, y, used; DWORD stamp; uint16_t *px; } mtile_t;
typedef struct { int z, x, y, prefetch; } req_t;
typedef struct { int z, x, y; DWORD tick; } bad_t;

#define QMAX 256
#define NBAD 32
static mtile_t *g_mem;
static int g_nmem;
static req_t g_q[QMAX];
static int g_qn;
static req_t g_active[2];
static bad_t g_bad[NBAD];
static int g_badpos;
static CRITICAL_SECTION g_lock;
static HANDLE g_wake;
static HWND g_notify;
static DWORD g_clock;
static volatile LONG g_from_net, g_from_disk;

static mtile_t *mem_find(int z, int x, int y)
{
    for (int i = 0; i < g_nmem; i++)
        if (g_mem[i].used && g_mem[i].z == z && g_mem[i].x == x && g_mem[i].y == y) return &g_mem[i];
    return NULL;
}

static int queued(int z, int x, int y)
{
    for (int i = 0; i < g_qn; i++)
        if (g_q[i].z == z && g_q[i].x == x && g_q[i].y == y) return i;
    for (int i = 0; i < 2; i++)
        if (g_active[i].z == z && g_active[i].x == x && g_active[i].y == y) return QMAX + i;
    return -1;
}

static int is_bad(int z, int x, int y)
{
    DWORD now = GetTickCount();
    for (int i = 0; i < NBAD; i++)
        if (g_bad[i].tick && g_bad[i].z == z && g_bad[i].x == x && g_bad[i].y == y && now - g_bad[i].tick < 20000) return 1;
    return 0;
}

static void enqueue(int z, int x, int y, int prefetch)
{
    int i = queued(z, x, y);
    if (i >= 0) {
        if (i < QMAX && !prefetch && g_q[i].prefetch) g_q[i].prefetch = 0;      /* now visible: upgrade */
        if (i < QMAX && !prefetch && i != g_qn - 1) {                            /* most recent first */
            req_t r = g_q[i];
            memmove(&g_q[i], &g_q[i + 1], (g_qn - 1 - i) * sizeof(req_t));
            g_q[g_qn - 1] = r;
        }
        return;
    }
    if (is_bad(z, x, y)) return;
    if (g_qn == QMAX) {             /* full: drop the oldest prefetch, else the oldest */
        int drop = 0;
        for (i = 0; i < g_qn; i++) if (g_q[i].prefetch) { drop = i; break; }
        memmove(&g_q[drop], &g_q[drop + 1], (g_qn - 1 - drop) * sizeof(req_t));
        g_qn--;
    }
    if (prefetch) {                 /* behind everything that is visible */
        memmove(&g_q[1], &g_q[0], g_qn * sizeof(req_t));
        g_q[0].z = z; g_q[0].x = x; g_q[0].y = y; g_q[0].prefetch = 1;
    } else {
        g_q[g_qn].z = z; g_q[g_qn].x = x; g_q[g_qn].y = y; g_q[g_qn].prefetch = 0;
    }
    g_qn++;
    SetEvent(g_wake);
}

const uint16_t *tile_peek(int z, int x, int y)
{
    const uint16_t *px = NULL;
    EnterCriticalSection(&g_lock);
    mtile_t *t = mem_find(z, x, y);
    if (t) { t->stamp = ++g_clock; px = t->px; }
    LeaveCriticalSection(&g_lock);
    return px;
}

const uint16_t *tile_get(int z, int x, int y)
{
    const uint16_t *px = NULL;
    int n = 1 << z;
    if (y < 0 || y >= n) return NULL;
    x = ((x % n) + n) % n;
    EnterCriticalSection(&g_lock);
    mtile_t *t = mem_find(z, x, y);
    if (t) { t->stamp = ++g_clock; px = t->px; }
    else enqueue(z, x, y, 0);
    LeaveCriticalSection(&g_lock);
    return px;
}

void tile_prefetch(int z, int x, int y)
{
    int n = 1 << z;
    if (y < 0 || y >= n || x < 0 || x >= n) return;
    EnterCriticalSection(&g_lock);
    if (!mem_find(z, x, y)) enqueue(z, x, y, 1);
    LeaveCriticalSection(&g_lock);
}

void tiles_flush(void)
{
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_nmem; i++) g_mem[i].used = 0;
    LeaveCriticalSection(&g_lock);
}

void tiles_stats(int *q, int *mem, int *net, int *disk)
{
    int m = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_nmem; i++) m += g_mem[i].used;
    *q = g_qn + (g_active[0].z >= 0) + (g_active[1].z >= 0);
    LeaveCriticalSection(&g_lock);
    *mem = m; *net = g_from_net; *disk = g_from_disk;
}

/* files are kept per tile source: cache\<hash of the URL template>\z\x\y.png,
 * so switching the map style or having a night style never mixes tiles */
static void tile_path(wchar_t *out, int night_style, int z, int x, int y, int mkdirs)
{
    const char *url = night_style ? cfg.tile_url_night : cfg.tile_url;
    unsigned hash = 2166136261u;
    for (; *url; url++) hash = (hash ^ (unsigned char) *url) * 16777619u;
    if (mkdirs) {
        CreateDirectoryW(cfg.cache_dir, NULL);
        wsprintfW(out, L"%s\\%08x", cfg.cache_dir, hash); CreateDirectoryW(out, NULL);
        wsprintfW(out, L"%s\\%08x\\%d", cfg.cache_dir, hash, z); CreateDirectoryW(out, NULL);
        wsprintfW(out, L"%s\\%08x\\%d\\%d", cfg.cache_dir, hash, z, x); CreateDirectoryW(out, NULL);
    }
    wsprintfW(out, L"%s\\%08x\\%d\\%d\\%d.png", cfg.cache_dir, hash, z, x, y);
}

static char *read_all(const wchar_t *path, int *len)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD size, n = 0;
    char *buf;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    size = GetFileSize(h, NULL);
    buf = malloc(size + 1);
    if (buf) ReadFile(h, buf, size, &n, NULL);
    CloseHandle(h);
    if (!buf || n != size || size < 32) { free(buf); return NULL; }
    *len = (int) n;
    return buf;
}

/* night colours: flip lightness, keep hue, dim a little */
static inline void night(int *r, int *g, int *b)
{
    int mx = *r > *g ? (*r > *b ? *r : *b) : (*g > *b ? *g : *b);
    int mn = *r < *g ? (*r < *b ? *r : *b) : (*g < *b ? *g : *b);
    int k = 255 - mx - mn;
    *r = (*r + k) * 7 / 8; *g = (*g + k) * 7 / 8; *b = (*b + k) * 7 / 8 + 8;
}

/* decode into a size x size RGB565 image (256, or 512 for double-size tiles);
 * smaller sources are enlarged with bilinear filtering, larger ones sampled */
static int decode(const char *data, int len, uint16_t *out, int size, int recolour)
{
    int w, h, comp;
    unsigned char *rgb = stbi_load_from_memory((const unsigned char *) data, len, &w, &h, &comp, 3);
    if (!rgb) return 0;
    if (w < 16 || h < 16) { stbi_image_free(rgb); return 0; }
    for (int y = 0; y < size; y++) {
        int fy = (int) (((int64_t) y * h << 8) / size), y0 = fy >> 8, wy = fy & 255, y1 = y0 + 1 < h ? y0 + 1 : y0;
        const unsigned char *r0 = rgb + (size_t) y0 * w * 3, *r1 = rgb + (size_t) y1 * w * 3;
        for (int x = 0; x < size; x++) {
            int r, g, b;
            if (w >= size) {
                const unsigned char *p = r0 + (x * w / size) * 3;
                r = p[0]; g = p[1]; b = p[2];
            } else {
                int fx = (x * w << 8) / size, x0 = fx >> 8, wx = fx & 255, x1 = x0 + 1 < w ? x0 + 1 : x0;
                const unsigned char *a = r0 + x0 * 3, *bq = r0 + x1 * 3, *c = r1 + x0 * 3, *d = r1 + x1 * 3;
                int w00 = (256 - wx) * (256 - wy), w10 = wx * (256 - wy), w01 = (256 - wx) * wy, w11 = wx * wy;
                r = (a[0] * w00 + bq[0] * w10 + c[0] * w01 + d[0] * w11) >> 16;
                g = (a[1] * w00 + bq[1] * w10 + c[1] * w01 + d[1] * w11) >> 16;
                b = (a[2] * w00 + bq[2] * w10 + c[2] * w01 + d[2] * w11) >> 16;
            }
            if (recolour) night(&r, &g, &b);
            out[y * size + x] = (uint16_t) (((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
    stbi_image_free(rgb);
    return 1;
}

static void build_url(char *url, int n, const char *t, int z, int x, int y)
{
    int o = 0;
    while (*t && o < n - 16) {
        if (!strncmp(t, "{z}", 3)) { o += sprintf(url + o, "%d", z); t += 3; }
        else if (!strncmp(t, "{x}", 3)) { o += sprintf(url + o, "%d", x); t += 3; }
        else if (!strncmp(t, "{y}", 3)) { o += sprintf(url + o, "%d", y); t += 3; }
        else url[o++] = *t++;
    }
    url[o] = 0;
}

static void mem_store(int z, int x, int y, const uint16_t *src, int stride)
{
    mtile_t *slot = mem_find(z, x, y);
    for (int i = 0; i < g_nmem && !slot; i++)
        if (!g_mem[i].used) slot = &g_mem[i];
    if (!slot) {
        slot = &g_mem[0];
        for (int i = 1; i < g_nmem; i++)
            if (g_mem[i].stamp < slot->stamp) slot = &g_mem[i];
    }
    for (int r = 0; r < TILE; r++) memcpy(slot->px + r * TILE, src + r * stride, TILE * 2);
    slot->z = z; slot->x = x; slot->y = y; slot->used = 1; slot->stamp = ++g_clock;
}

static DWORD WINAPI worker(LPVOID arg)
{
    int me = (int) (INT_PTR) arg;
    uint16_t *scratch = malloc(TILE * TILE * 2 * 4);
    for (;;) {
        req_t r;
        wchar_t path[MAX_PATH];
        char *data = NULL;
        int len = 0, from_net = 0, ok = 0, have;
        int night_style, recolour, sc, sz, sx, sy;

        EnterCriticalSection(&g_lock);
        if (g_qn == 0) {
            LeaveCriticalSection(&g_lock);
            WaitForSingleObject(g_wake, 2000);
            continue;
        }
        r = g_q[--g_qn];
        g_active[me] = r;
        have = mem_find(r.z, r.x, r.y) != NULL;         /* a sibling's load may have brought it */
        LeaveCriticalSection(&g_lock);
        if (have) goto done;

        /* the offline map first: drawn here, no file and no network involved */
        if (vmap_covers(r.z, r.x, r.y)) {
            int night_now = g_night;
            DWORD t0 = GetTickCount();
            static LONG drawn, ms;
            if (r.prefetch) goto done;
            if (vmap_render(r.z, r.x, r.y, scratch, night_now) && night_now == g_night) {
                EnterCriticalSection(&g_lock);
                mem_store(r.z, r.x, r.y, scratch, TILE);
                LeaveCriticalSection(&g_lock);
                ok = 1;
                InterlockedExchangeAdd(&ms, (LONG) (GetTickCount() - t0));
                if (InterlockedIncrement(&drawn) % 50 == 0) {
                    nlog("map: 50 tiles drawn from the offline map, %ld ms each on average (last at zoom %d)", ms / 50, r.z);
                    InterlockedExchange(&ms, 0);
                }
            }
            goto done;
        }

        night_style = g_night && cfg.tile_url_night[0];
        recolour = g_night && !cfg.tile_url_night[0];
        /* double size: the tile shown at zoom z is a quarter of the source tile at z - 1 */
        sc = cfg.tile_scale == 2 && r.z > 0 ? 2 : 1;
        sz = r.z - (sc == 2); sx = r.x >> (sc == 2); sy = r.y >> (sc == 2);

        tile_path(path, night_style, sz, sx, sy, 0);
        if (r.prefetch && GetFileAttributesW(path) != 0xFFFFFFFF) goto done;     /* already on flash */
        data = read_all(path, &len);
        if (!data) {
            char url[400];
            http_resp_t resp;
            build_url(url, sizeof url, night_style ? cfg.tile_url_night : cfg.tile_url, sz, sx, sy);
            /* the link on the device carries about a kilobyte a second: a search or a
             * route goes first, a tile already on its way is the only competition */
            while (net_urgent > 0) Sleep(150);
            if (http_get(url, &resp) == 0 && resp.status == 200 && resp.len > 32) {
                HANDLE h;
                data = resp.body; len = resp.len; from_net = 1;
                tile_path(path, night_style, sz, sx, sy, 1);
                h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                if (h != INVALID_HANDLE_VALUE) {
                    DWORD w;
                    WriteFile(h, data, len, &w, NULL);
                    CloseHandle(h);
                }
                InterlockedIncrement(&g_from_net);
            } else {
                if (resp.body) { nlog("tile %d/%d/%d: HTTP %d", sz, sx, sy, resp.status); free(resp.body); }
                EnterCriticalSection(&g_lock);
                g_bad[g_badpos].z = r.z; g_bad[g_badpos].x = r.x; g_bad[g_badpos].y = r.y;
                g_bad[g_badpos].tick = GetTickCount() | 1;
                g_badpos = (g_badpos + 1) % NBAD;
                LeaveCriticalSection(&g_lock);
            }
        } else InterlockedIncrement(&g_from_disk);

        if (data && !r.prefetch) {
            ok = decode(data, len, scratch, TILE * sc, recolour);
            if (!ok && !from_net) DeleteFileW(path);            /* damaged cache file */
            /* the style may have changed while loading; then the pixels are stale */
            if (ok && night_style == (g_night && cfg.tile_url_night[0]) && recolour == (g_night && !cfg.tile_url_night[0])) {
                EnterCriticalSection(&g_lock);
                if (sc == 1) mem_store(r.z, r.x, r.y, scratch, TILE);
                else {
                    /* the requested quarter last, so it is the freshest of the four */
                    for (int q = 0; q < 4; q++) {
                        int qx = (sx << 1) + (q & 1), qy = (sy << 1) + (q >> 1);
                        if (qx == r.x && qy == r.y) continue;
                        mem_store(r.z, qx, qy, scratch + (q >> 1) * TILE * (TILE * 2) + (q & 1) * TILE, TILE * 2);
                    }
                    mem_store(r.z, r.x, r.y, scratch + (r.y & 1) * TILE * (TILE * 2) + (r.x & 1) * TILE, TILE * 2);
                }
                LeaveCriticalSection(&g_lock);
            } else ok = 0;
        }
        free(data);
done:
        EnterCriticalSection(&g_lock);
        g_active[me].z = -1;
        LeaveCriticalSection(&g_lock);
        if (ok) PostMessageW(g_notify, WM_APP_TILE, 0, 0);
    }
    return 0;
}

void tiles_init(HWND notify)
{
    if (cfg.map_file[0]) {
        if (vmap_open(cfg.map_file)) nlog("map: offline map %s, zoom %d and up, %d place names", cfg.map_file, vmap_min_zoom(), vmap_place_count());
        else nlog("map: cannot open the offline map %s", cfg.map_file);
    }
    g_notify = notify;
    InitializeCriticalSection(&g_lock);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_nmem = cfg.mem_tiles;
    g_mem = calloc(g_nmem, sizeof(mtile_t));
    for (int i = 0; i < g_nmem; i++) g_mem[i].px = malloc(TILE * TILE * 2);
    g_active[0].z = g_active[1].z = -1;
    CloseHandle(CreateThread(NULL, 0, worker, (LPVOID) 0, 0, NULL));
    CloseHandle(CreateThread(NULL, 0, worker, (LPVOID) 1, 0, NULL));
}
