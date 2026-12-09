/* util.c: navclient.ini, the log file and string helpers. */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"

config_t cfg;
int g_night;
static CRITICAL_SECTION g_loglock;
static FILE *g_log;
static int g_loglines;

void to_wide(const char *utf8, wchar_t *out, int n)
{
    if (!MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, n)) out[0] = 0;
    out[n - 1] = 0;
}

void to_utf8(const wchar_t *w, char *out, int n)
{
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL)) out[0] = 0;
    out[n - 1] = 0;
}

/* keep the logs of the last runs: navclient.log, navclient-1.log (the one before) ... -5 */
static void log_open(void)
{
    wchar_t path[MAX_PATH];
    if (g_log) fclose(g_log);
    for (int i = 5; i >= 1; i--) {
        wchar_t to[300];
        wsprintfW(to, L"%snavclient-%d.log", cfg.dir, i);
        if (i > 1) wsprintfW(path, L"%snavclient-%d.log", cfg.dir, i - 1);
        else wsprintfW(path, L"%snavclient.log", cfg.dir);
        DeleteFileW(to);
        MoveFileW(path, to);
    }
    wsprintfW(path, L"%snavclient.log", cfg.dir);
    g_log = _wfopen(path, L"w");
    g_loglines = 0;
}

void nlog(const char *fmt, ...)
{
    char buf[700];
    wchar_t w[760];
    SYSTEMTIME st;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    buf[sizeof buf - 1] = 0;
    wsprintfW(w, L"NAV: [%lu] %hs", GetTickCount() / 100 % 100000, buf);
    OutputDebugStringW(w);
    EnterCriticalSection(&g_loglock);
    /* the program runs for weeks across the unit's sleeps: start a new file
     * now and then instead of going silent, and say what day it is */
    if (g_log && g_loglines >= 12000) log_open();
    if (g_log) {
        static int day;
        GetLocalTime(&st);
        if (st.wDay != day) {
            day = st.wDay;
            fprintf(g_log, "date: %04d-%02d-%02d\n", st.wYear, st.wMonth, st.wDay);
        }
        /* the wall clock, and seconds since the system started: the clock gets set while we run */
        fprintf(g_log, "%02d:%02d:%02d %7.1f %s\n", st.wHour, st.wMinute, st.wSecond, GetTickCount() / 1000.0, buf);
        fflush(g_log);
        g_loglines++;
    }
    LeaveCriticalSection(&g_loglock);
}

static void set(char *dst, int n, const char *v)
{
    strncpy(dst, v, n - 1);
    dst[n - 1] = 0;
}

void cfg_load(void)
{
    wchar_t path[MAX_PATH], *bs;
    char line[600];
    FILE *f;

    InitializeCriticalSection(&g_loglock);
    GetModuleFileNameW(NULL, cfg.dir, MAX_PATH);
    bs = wcsrchr(cfg.dir, L'\\');
    if (bs) bs[1] = 0;
    log_open();

    /* defaults: the keyless development services; see navclient.ini for the others */
    set(cfg.tile_url, sizeof cfg.tile_url, "https://a.tile.openstreetmap.fr/hot/{z}/{x}/{y}.png");
    set(cfg.attribution, sizeof cfg.attribution, "\xC2\xA9 OpenStreetMap contributors, HOT");
    set(cfg.font_face, sizeof cfg.font_face, "Tahoma");
    cfg.tile_scale = 1; cfg.show_speed = 1;
    set(cfg.route_url, sizeof cfg.route_url,
        "https://router.project-osrm.org/route/v1/driving/{from};{to}?steps=true&geometries=polyline6&overview=full");
    set(cfg.geocode_url, sizeof cfg.geocode_url, "https://photon.komoot.io/api/?q={q}&limit=5&lat={lat}&lon={lon}&lang=en");
    set(cfg.suggest_url, sizeof cfg.suggest_url, "https://photon.komoot.io/api/?q={q}&limit=5&lat={lat}&lon={lon}&lang=en");
    set(cfg.traffic_url, sizeof cfg.traffic_url, "https://api.rwsverkeersinfo.nl/api/traffic/");
    set(cfg.user_agent, sizeof cfg.user_agent, "4nsf-navclient/" NAV_VERSION);
    wcscpy(cfg.gps_port, L"COM1:");
    cfg.gps_baud = 4800;
    cfg.audio_claim = 0;                /* off: in the car it left the radio stuck on its phone source */
    wsprintfW(cfg.cache_dir, L"%scache", cfg.dir);
    cfg.http_port = 8080;
    cfg.appcom_port = 27110;
    cfg.home_lat = 52.4227; cfg.home_lon = 10.7865;
    cfg.zoom = 15; cfg.min_zoom = 3; cfg.max_zoom = 18;
    cfg.heading_up = 1; cfg.voice = 1; cfg.night = 2; cfg.precision = 6; cfg.mem_tiles = 40; cfg.net_timeout = 30;

    wsprintfW(path, L"%snavclient.ini", cfg.dir);
    f = _wfopen(path, L"r");
    if (!f) { nlog("no navclient.ini, using defaults"); return; }
    while (fgets(line, sizeof line, f)) {
        char *eq, *v, *e;
        if (line[0] == '#' || line[0] == ';') continue;
        eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0; v = eq + 1;
        e = v + strlen(v);
        while (e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        while (*v == ' ') v++;
        e = line + strlen(line);
        while (e > line && e[-1] == ' ') *--e = 0;
        if (!strcmp(line, "tile_url")) set(cfg.tile_url, sizeof cfg.tile_url, v);
        else if (!strcmp(line, "tile_url_night")) set(cfg.tile_url_night, sizeof cfg.tile_url_night, v);
        else if (!strcmp(line, "tile_scale")) cfg.tile_scale = atoi(v) == 2 ? 2 : 1;
        else if (!strcmp(line, "attribution")) set(cfg.attribution, sizeof cfg.attribution, v);
        else if (!strcmp(line, "font_face")) set(cfg.font_face, sizeof cfg.font_face, v);
        else if (!strcmp(line, "font_file")) set(cfg.font_file, sizeof cfg.font_file, v);
        else if (!strcmp(line, "show_speed")) cfg.show_speed = atoi(v);
        else if (!strcmp(line, "route_url")) set(cfg.route_url, sizeof cfg.route_url, v);
        else if (!strcmp(line, "geocode_url")) set(cfg.geocode_url, sizeof cfg.geocode_url, v);
        else if (!strcmp(line, "suggest_url")) set(cfg.suggest_url, sizeof cfg.suggest_url, v);
        else if (!strcmp(line, "map_file")) set(cfg.map_file, sizeof cfg.map_file, v);
        else if (!strcmp(line, "traffic_url")) set(cfg.traffic_url, sizeof cfg.traffic_url, v);
        else if (!strcmp(line, "user_agent")) set(cfg.user_agent, sizeof cfg.user_agent, v);
        else if (!strcmp(line, "cafile")) set(cfg.cafile, sizeof cfg.cafile, v);
        else if (!strcmp(line, "proxy")) {
            char *c = strrchr(v, ':');
            if (c) { *c = 0; cfg.proxy_port = atoi(c + 1); set(cfg.proxy_host, sizeof cfg.proxy_host, v); }
            else cfg.proxy_port = 0;
        }
        else if (!strcmp(line, "gps_port")) to_wide(v, cfg.gps_port, 16);
        else if (!strcmp(line, "gps_baud")) cfg.gps_baud = atoi(v);
        else if (!strcmp(line, "cache_dir")) to_wide(v, cfg.cache_dir, MAX_PATH);
        else if (!strcmp(line, "http_port")) cfg.http_port = atoi(v);
        else if (!strcmp(line, "appcom_port")) cfg.appcom_port = atoi(v);
        else if (!strcmp(line, "home")) { cfg.home_lat = atof(v); if (strchr(v, ',')) cfg.home_lon = atof(strchr(v, ',') + 1); }
        else if (!strcmp(line, "zoom")) cfg.zoom = atoi(v);
        else if (!strcmp(line, "max_zoom")) cfg.max_zoom = atoi(v);
        else if (!strcmp(line, "heading_up")) cfg.heading_up = atoi(v);
        else if (!strcmp(line, "voice")) cfg.voice = atoi(v);
        else if (!strcmp(line, "voice_dump")) cfg.voice_dump = atoi(v);
        else if (!strcmp(line, "net_debug")) cfg.net_debug = atoi(v);
        else if (!strcmp(line, "audio_claim")) cfg.audio_claim = atoi(v);
        else if (!strcmp(line, "link_window")) cfg.link_window = atoi(v);
        else if (!strcmp(line, "link_window_test")) cfg.link_window_test = atoi(v);
        else if (!strcmp(line, "net_timeout")) cfg.net_timeout = atoi(v);
        else if (!strcmp(line, "night")) cfg.night = !strcmp(v, "auto") ? 2 : atoi(v);
        else if (!strcmp(line, "polyline_precision")) cfg.precision = atoi(v);
        else if (!strcmp(line, "mem_tiles")) cfg.mem_tiles = atoi(v);
    }
    fclose(f);
    if (cfg.mem_tiles < 16) cfg.mem_tiles = 16;
    if (cfg.mem_tiles > 128) cfg.mem_tiles = 128;
    if (cfg.max_zoom > 19) cfg.max_zoom = 19;
    g_night = cfg.night == 1;
    nlog("config: tiles %s", cfg.tile_url);
    nlog("config: proxy %s:%d gps %ls cache %ls", cfg.proxy_host, cfg.proxy_port, cfg.gps_port, cfg.cache_dir);
}
