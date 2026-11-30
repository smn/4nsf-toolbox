/* gps.c: read NMEA 0183 from a serial port and keep the latest fix. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "nav.h"

static gps_t g_gps;
static CRITICAL_SECTION g_lock;
static HWND g_notify;
static DWORD g_nmea_tick;       /* when the receiver last gave a fix itself, 0 = never */

void gps_get(gps_t *out)
{
    EnterCriticalSection(&g_lock);
    *out = g_gps;
    LeaveCriticalSection(&g_lock);
    if (out->valid && GetTickCount() - out->tick > 5000) out->valid = 0;     /* stale */
}

static double nmea_deg(const char *s)
{
    double v = atof(s);
    int d = (int) (v / 100);
    return d + (v - d * 100) / 60.0;
}

static int checksum_ok(const char *line)
{
    unsigned char c = 0;
    const char *p = line + 1, *star = strchr(line, '*');
    if (line[0] != '$' || !star) return 0;
    for (; p < star; p++) c ^= (unsigned char) *p;
    return (int) strtol(star + 1, NULL, 16) == c;
}

/* the receiver itself gave a fix in the last five seconds: its data wins over
 * what Navigon broadcasts */
static int nmea_live(void) { return g_nmea_tick && GetTickCount() - g_nmea_tick < 5000; }

static void sentence(char *line)
{
    char *f[24];
    int n = 0;
    if (!checksum_ok(line)) return;
    *strchr(line, '*') = 0;
    for (char *p = line; p && n < 24; ) {
        f[n++] = p;
        p = strchr(p, ',');
        if (p) *p++ = 0;
    }
    if (n >= 10 && !strcmp(f[0] + 3, "RMC")) {
        EnterCriticalSection(&g_lock);
        g_gps.tick = GetTickCount();
        if (strlen(f[1]) >= 4 && strlen(f[9]) == 6) {          /* hhmmss, ddmmyy */
            g_gps.hour = (f[1][0] - '0') * 10 + f[1][1] - '0'; g_gps.minute = (f[1][2] - '0') * 10 + f[1][3] - '0';
            g_gps.day = (f[9][0] - '0') * 10 + f[9][1] - '0'; g_gps.month = (f[9][2] - '0') * 10 + f[9][3] - '0';
            g_gps.year = 2000 + (f[9][4] - '0') * 10 + f[9][5] - '0';
        }
        if (f[2][0] == 'A' && f[3][0] && f[5][0]) {
            float sp = (float) (atof(f[7]) * 0.514444);
            g_gps.lat = nmea_deg(f[3]) * (f[4][0] == 'S' ? -1 : 1);
            g_gps.lon = nmea_deg(f[5]) * (f[6][0] == 'W' ? -1 : 1);
            g_gps.speed = sp;
            if (sp > 1.0f && f[8][0]) g_gps.heading = (float) atof(f[8]);
            g_gps.valid = 1;
            g_gps.fixes++;
            if (!g_nmea_tick) nlog("gps: first fix from the receiver on %ls", cfg.gps_port);
            g_nmea_tick = GetTickCount();
            if (!g_nmea_tick) g_nmea_tick = 1;
        } else if (nmea_live()) g_gps.valid = 0;
        LeaveCriticalSection(&g_lock);
        PostMessageW(g_notify, WM_APP_GPS, 0, 0);
    } else if (n >= 8 && !strcmp(f[0] + 3, "GGA")) {
        EnterCriticalSection(&g_lock);
        if (nmea_live()) g_gps.sats = atoi(f[7]);
        LeaveCriticalSection(&g_lock);
    }
}

/* Position and speed from Navigon's AppCom broadcasts (appcom.c). Navigon
 * keeps the receiver's port to itself while it runs, and sends what it knows
 * once a second; the heading comes from the movement between positions. */
void gps_feed_position(double lat, double lon)
{
    static double hlat, hlon;
    static int have;
    SYSTEMTIME st;
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180 || (lat == 0 && lon == 0)) return;
    if (nmea_live()) return;
    GetSystemTime(&st);
    EnterCriticalSection(&g_lock);
    if (!have) { hlat = lat; hlon = lon; have = 1; }
    else if (dist_m(hlat, hlon, lat, lon) > 6) {
        uint32_t x, y, x0, y0;
        world_from_ll(lat, lon, &x, &y);
        world_from_ll(hlat, hlon, &x0, &y0);
        /* world y grows to the south */
        g_gps.heading = (float) (atan2((double) (int32_t) (x - x0), (double) (int32_t) (y0 - y)) * 180 / 3.14159265358979);
        if (g_gps.heading < 0) g_gps.heading += 360;
        hlat = lat; hlon = lon;
    }
    g_gps.lat = lat; g_gps.lon = lon;
    g_gps.valid = 1; g_gps.sats = -1; g_gps.fixes++;
    g_gps.tick = GetTickCount();
    g_gps.year = st.wYear; g_gps.month = st.wMonth; g_gps.day = st.wDay; g_gps.hour = st.wHour; g_gps.minute = st.wMinute;
    LeaveCriticalSection(&g_lock);
    PostMessageW(g_notify, WM_APP_GPS, 0, 0);
}

void gps_feed_speed(int kmh, int limit)
{
    if (kmh < 0 || kmh > 400) return;
    EnterCriticalSection(&g_lock);
    g_gps.limit = limit > 0 && limit <= 150 ? limit : 0;
    if (!nmea_live()) g_gps.speed = kmh / 3.6f;
    LeaveCriticalSection(&g_lock);
}

/* the port did not open: write down what could tell us why. Which serial
 * and GPS drivers are loaded, and whether the port opens in any other way
 * (another program, Navigon, normally holds it). */
static void diagnose(void)
{
    static const struct { DWORD access, share; const char *what; } tries[] = {
        { GENERIC_READ, 0, "read only" },
        { GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, "read only, shared" },
        { GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, "read/write, shared" },
        { 0, FILE_SHARE_READ | FILE_SHARE_WRITE, "query only" },
    };
    HKEY k, sub;
    char line[600] = "";
    for (int i = 0; i < 4; i++) {
        HANDLE h = CreateFileW(cfg.gps_port, tries[i].access, tries[i].share, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) nlog("gps: %ls %s: error %lu", cfg.gps_port, tries[i].what, GetLastError());
        else { nlog("gps: %ls %s: opens", cfg.gps_port, tries[i].what); CloseHandle(h); }
    }
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Drivers\\Active", 0, 0, &k) != ERROR_SUCCESS) return;
    for (DWORD i = 0; i < 200; i++) {
        wchar_t name[64], dev[32] = L"", key[160] = L"";
        DWORD n = 64, sz, type;
        if (RegEnumKeyExW(k, i, name, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (RegOpenKeyExW(k, name, 0, 0, &sub) != ERROR_SUCCESS) continue;
        sz = sizeof dev; RegQueryValueExW(sub, L"Name", NULL, &type, (BYTE *) dev, &sz);
        sz = sizeof key; RegQueryValueExW(sub, L"Key", NULL, &type, (BYTE *) key, &sz);
        RegCloseKey(sub);
        if (!dev[0]) continue;
        if (!wcsncmp(dev, L"COM", 3) || !wcsncmp(dev, L"GP", 2) || !wcsncmp(dev, L"BSP", 3) || !wcsncmp(dev, L"RDS", 3)) {
            nlog("gps: driver %ls = %ls", dev, key);
        } else if (strlen(line) < sizeof line - 12) {
            snprintf(line + strlen(line), 12, "%ls ", dev);
        }
    }
    RegCloseKey(k);
    nlog("gps: other drivers: %s", line);
}

static DWORD WINAPI reader(LPVOID arg)
{
    (void) arg;
    for (;;) {
        HANDLE h = CreateFileW(cfg.gps_port, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        DCB dcb;
        COMMTIMEOUTS to;
        char line[128];
        int len = 0;
        if (h == INVALID_HANDLE_VALUE) {
            static int said;
            if (!said++) {
                nlog("gps: cannot open %ls (error %lu), retrying", cfg.gps_port, GetLastError());
                diagnose();
            }
            Sleep(5000);
            continue;
        }
        memset(&dcb, 0, sizeof dcb); dcb.DCBlength = sizeof dcb;
        GetCommState(h, &dcb);
        dcb.BaudRate = cfg.gps_baud; dcb.ByteSize = 8; dcb.Parity = NOPARITY; dcb.StopBits = ONESTOPBIT; dcb.fBinary = 1;
        SetCommState(h, &dcb);
        memset(&to, 0, sizeof to);
        to.ReadIntervalTimeout = 50; to.ReadTotalTimeoutConstant = 1000;
        SetCommTimeouts(h, &to);
        nlog("gps: reading %ls", cfg.gps_port);
        for (;;) {
            char buf[256];
            DWORD n = 0;
            if (!ReadFile(h, buf, sizeof buf, &n, NULL)) break;
            if (!n) Sleep(30);      /* a port without timeouts must not spin */
            for (DWORD i = 0; i < n; i++) {
                char c = buf[i];
                if (c == '$') len = 0;
                if (c == '\r' || c == '\n') {
                    if (len > 6) { line[len] = 0; sentence(line); }
                    len = 0;
                } else if (len < (int) sizeof line - 1) line[len++] = c;
            }
        }
        CloseHandle(h);
        Sleep(2000);
    }
    return 0;
}

void gps_init(HWND notify)
{
    g_notify = notify;
    InitializeCriticalSection(&g_lock);
    CloseHandle(CreateThread(NULL, 0, reader, NULL, 0, NULL));
}
