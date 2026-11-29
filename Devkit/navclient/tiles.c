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

static void tile_path(wchar_t *out, int z, int x, int y, int mkdirs)
{
    if (mkdirs) {
        CreateDirectoryW(cfg.cache_dir, NULL);
        wsprintfW(out, L"%s\\%d", cfg.cache_dir, z); CreateDirectoryW(out, NULL);
        wsprintfW(out, L"%s\\%d\\%d", cfg.cache_dir, z, x); CreateDirectoryW(out, NULL);
    }
    wsprintfW(out, L"%s\\%d\\%d\\%d.png", cfg.cache_dir, z, x, y);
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

static int decode(const char *data, int len, uint16_t *out)
{
    int w, h, comp;
    unsigned char *rgb = stbi_load_from_memory((const unsigned char *) data, len, &w, &h, &comp, 3);
    if (!rgb) return 0;
    if (w < 16 || h < 16) { stbi_image_free(rgb); return 0; }
    for (int y = 0; y < TILE; y++) {
        const unsigned char *row = rgb + (size_t) (y * h / TILE) * w * 3;
        for (int x = 0; x < TILE; x++) {
            const unsigned char *p = row + (x * w / TILE) * 3;
            int r = p[0], g = p[1], b = p[2];
            if (cfg.night) night(&r, &g, &b);
            out[y * TILE + x] = (uint16_t) (((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
    stbi_image_free(rgb);
    return 1;
}

static void build_url(char *url, int n, int z, int x, int y)
{
    const char *t = cfg.tile_url;
    int o = 0;
    while (*t && o < n - 16) {
        if (!strncmp(t, "{z}", 3)) { o += sprintf(url + o, "%d", z); t += 3; }
        else if (!strncmp(t, "{x}", 3)) { o += sprintf(url + o, "%d", x); t += 3; }
        else if (!strncmp(t, "{y}", 3)) { o += sprintf(url + o, "%d", y); t += 3; }
        else url[o++] = *t++;
    }
    url[o] = 0;
}

static DWORD WINAPI worker(LPVOID arg)
{
    int me = (int) (INT_PTR) arg;
    uint16_t *scratch = malloc(TILE * TILE * 2);
    for (;;) {
        req_t r;
        wchar_t path[MAX_PATH];
        char *data = NULL;
        int len = 0, from_net = 0, ok = 0;

        EnterCriticalSection(&g_lock);
        if (g_qn == 0) {
            LeaveCriticalSection(&g_lock);
            WaitForSingleObject(g_wake, 2000);
            continue;
        }
        r = g_q[--g_qn];
        g_active[me] = r;
        LeaveCriticalSection(&g_lock);

        tile_path(path, r.z, r.x, r.y, 0);
        if (r.prefetch && GetFileAttributesW(path) != 0xFFFFFFFF) goto done;     /* already on flash */
        data = read_all(path, &len);
        if (!data) {
            char url[400];
            http_resp_t resp;
            build_url(url, sizeof url, r.z, r.x, r.y);
            if (http_get(url, &resp) == 0 && resp.status == 200 && resp.len > 32) {
                HANDLE h;
                data = resp.body; len = resp.len; from_net = 1;
                tile_path(path, r.z, r.x, r.y, 1);
                h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                if (h != INVALID_HANDLE_VALUE) {
                    DWORD w;
                    WriteFile(h, data, len, &w, NULL);
                    CloseHandle(h);
                }
                InterlockedIncrement(&g_from_net);
            } else {
                if (resp.body) { nlog("tile %d/%d/%d: HTTP %d", r.z, r.x, r.y, resp.status); free(resp.body); }
                EnterCriticalSection(&g_lock);
                g_bad[g_badpos].z = r.z; g_bad[g_badpos].x = r.x; g_bad[g_badpos].y = r.y;
                g_bad[g_badpos].tick = GetTickCount() | 1;
                g_badpos = (g_badpos + 1) % NBAD;
                LeaveCriticalSection(&g_lock);
            }
        } else InterlockedIncrement(&g_from_disk);

        if (data && !r.prefetch) {
            ok = decode(data, len, scratch);
            if (!ok && !from_net) DeleteFileW(path);            /* damaged cache file */
            if (ok) {
                mtile_t *slot = NULL;
                EnterCriticalSection(&g_lock);
                for (int i = 0; i < g_nmem; i++) {
                    if (!g_mem[i].used) { slot = &g_mem[i]; break; }
                    if (!slot || g_mem[i].stamp < slot->stamp) slot = &g_mem[i];
                }
                memcpy(slot->px, scratch, TILE * TILE * 2);
                slot->z = r.z; slot->x = r.x; slot->y = r.y; slot->used = 1; slot->stamp = ++g_clock;
                LeaveCriticalSection(&g_lock);
            }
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
