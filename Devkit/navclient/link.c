/*
 * link.c: write what can be learned about the data link to the log.
 *
 * On the device the phone's hotspot is reached like this: the Bluetooth
 * program (BTCore.exe) sets up a "Bluetooth Modem", Windows CE dials it as a
 * dial-up (RAS) connection, and BTCore passes the data on to the phone. The
 * address is self-assigned (169.254.x.x) until the phone hands one out
 * (172.20.10.x from an iPhone). Downloads were measured at about 960 bytes a
 * second, the speed of a 9600 baud line, so this thread also logs the
 * dial-up entries, the speed they are configured for, and the counters of
 * the connection. It only reads; nothing is changed.
 *
 * The structures are the Windows CE ones (names of 20 characters), which
 * differ from the desktop ones in the toolchain's ras.h, and the functions
 * are looked up in coredll because their names have no W there.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"
#include <iphlpapi.h>

typedef struct { DWORD size; HANDLE h; WCHAR entry[21]; } ce_rasconn;
typedef struct { DWORD size; DWORD state; DWORD error; WCHAR devtype[17]; WCHAR devname[33]; } ce_rasstatus;
typedef struct { DWORD size; WCHAR entry[21]; } ce_rasentryname;
typedef struct {
    DWORD size, bytes_out, bytes_in, frames_out, frames_in, crc, timeout, alignment, overrun, framing, buffer_overrun,
          ratio_in, ratio_out, bps, duration;
} ce_rasstats;

typedef DWORD (WINAPI *enum_conn_fn)(void *, DWORD *, DWORD *);
typedef DWORD (WINAPI *status_fn)(HANDLE, void *);
typedef DWORD (WINAPI *enum_entries_fn)(const WCHAR *, const WCHAR *, void *, DWORD *, DWORD *);
typedef DWORD (WINAPI *devconfig_fn)(const WCHAR *, const WCHAR *, DWORD *, DWORD *, void *);
typedef DWORD (WINAPI *stats_fn)(HANDLE, void *);

static enum_conn_fn ras_enum;
static status_fn ras_status;
static enum_entries_fn ras_entries;
static devconfig_fn ras_devconfig;
static stats_fn ras_stats;

static void hex(char *out, int n, const unsigned char *p, int len)
{
    int o = 0;
    for (int i = 0; i < len && o < n - 4; i++) o += snprintf(out + o, n - o, "%02x%s", p[i], i % 4 == 3 ? " " : "");
}

/* the values of one registry key, numbers and short strings */
static void dump_key(const WCHAR *path)
{
    HKEY k;
    char line[500] = "";
    int o = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, 0, &k) != ERROR_SUCCESS) { nlog("link: no registry key %ls", path); return; }
    for (DWORD i = 0; i < 40 && o < (int) sizeof line - 80; i++) {
        WCHAR name[64];
        BYTE data[128];
        DWORD nn = 64, dn = sizeof data - 2, type;
        memset(data, 0, sizeof data);
        if (RegEnumValueW(k, i, name, &nn, NULL, &type, data, &dn) != ERROR_SUCCESS) break;
        if (type == REG_DWORD) o += snprintf(line + o, sizeof line - o, "%ls=%lu ", name, *(DWORD *) data);
        else if (type == REG_SZ) o += snprintf(line + o, sizeof line - o, "%ls='%.30ls' ", name, (WCHAR *) data);
        else o += snprintf(line + o, sizeof line - o, "%ls=(%lu bytes) ", name, dn);
    }
    RegCloseKey(k);
    nlog("link: %ls: %s", path, line);
}

/* a registry key with the keys below it, two levels down */
static void dump_tree(const WCHAR *path, int depth)
{
    HKEY k;
    dump_key(path);
    if (depth <= 0 || RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, 0, &k) != ERROR_SUCCESS) return;
    for (DWORD i = 0; i < 12; i++) {
        WCHAR name[64], sub[200];
        DWORD n = 64;
        if (RegEnumKeyExW(k, i, name, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        wsprintfW(sub, L"%s\\%s", path, name);
        dump_tree(sub, depth - 1);
    }
    RegCloseKey(k);
}

DWORD WINAPI GetIdleTime(void);         /* coredll; missing from the headers of this toolchain */

/* battery and charger, when they change and once a minute */
static void battery(int force)
{
    static char last[160];
    char now[160];
    SYSTEM_POWER_STATUS_EX2 ps;
    memset(&ps, 0, sizeof ps);
    if (!GetSystemPowerStatusEx2(&ps, sizeof ps, TRUE)) { if (force) nlog("power: no status"); return; }
    snprintf(now, sizeof now, "external power %u, battery flag 0x%02x, %u%%", ps.ACLineStatus, ps.BatteryFlag, ps.BatteryLifePercent);
    if (force || strcmp(now, last)) {
        /* how busy the whole unit was since the last line: to tell a starved processor from a starved link */
        static DWORD idle0, tick0;
        DWORD idle = GetIdleTime(), tick = GetTickCount();
        /* after a sleep the idle counter can have run on while the tick count stood still */
        if (tick0 && idle != 0xFFFFFFFFu && tick - tick0 >= 1000 && idle - idle0 <= tick - tick0)
            nlog("cpu: %lu%% busy over the last %lu s", 100 - (idle - idle0) * 100 / (tick - tick0), (tick - tick0) / 1000);
        idle0 = idle; tick0 = tick;
        nlog("power: %s, %lu mV, %ld mA, %ld C", now, ps.BatteryVoltage, (long) ps.BatteryCurrent, (long) ps.BatteryTemperature / 10);
        strcpy(last, now);
    }
}

/* once: the dial-up entries and what speed each is set to */
static void describe_entries(void)
{
    static union { ce_rasentryname e[8]; BYTE raw[8 * 64]; } names;
    DWORD size = sizeof names, count = 0, err;
    if (!ras_entries) return;
    memset(&names, 0, sizeof names);
    names.e[0].size = sizeof names.e[0];
    err = ras_entries(NULL, NULL, &names, &size, &count);
    nlog("link: %lu dial-up entries (result %lu)", count, err);
    for (DWORD i = 0; !err && i < count && i < 8; i++) {
        BYTE cfg[512];
        DWORD dev = 0, n = sizeof cfg;
        char h[200];
        memset(cfg, 0, sizeof cfg);
        err = ras_devconfig ? ras_devconfig(NULL, names.e[i].entry, &dev, &n, cfg) : 1;
        if (err) { nlog("link: entry '%ls': no device settings (result %lu)", names.e[i].entry, err); err = 0; continue; }
        hex(h, sizeof h, cfg, n < 40 ? (int) n : 40);
        /* unimodem's settings block keeps the baud rate in the fourth 32-bit word */
        nlog("link: entry '%ls': device %lu, %lu bytes of settings, baud field %lu, raw %s", names.e[i].entry, dev, n,
             n >= 16 ? *(DWORD *) (cfg + 12) : 0, h);
    }
    dump_key(L"ExtModems\\HayesCompat");
    dump_key(L"ExtModems\\HayesCompat\\Init");
    dump_key(L"Drivers\\Unimodem");
    dump_key(L"Drivers\\Unimodem\\Settings");
    /* the adapter the phone link arrives on is Garmin's own (GRM_Miniport1) */
    dump_tree(L"Comm\\GRM_Miniport1", 2);
    dump_tree(L"Comm\\GRM_Miniport", 2);
}

/* The network adapters: name, address, gateway and when the address was
 * handed out, then the speed each interface reports and its counters. In
 * "brief" form only the counters, on one line, to see data flow and stall. */
static void describe_adapters(int brief)
{
    static BYTE abuf[4096], ibuf[8192];
    ULONG n = sizeof abuf;
    IP_ADAPTER_INFO *a = (IP_ADAPTER_INFO *) abuf;
    MIB_IFTABLE *t = (MIB_IFTABLE *) ibuf;
    char line[400] = "";
    int o = 0;
    if (!brief) {
        if (GetAdaptersInfo(a, &n) != NO_ERROR) nlog("link: no adapter list");
        else for (; a; a = a->Next)
            nlog("link: adapter '%s' (%s) type %u index %lu address %s gateway %s dhcp %u server %s, lease from %ld to %ld",
                 a->AdapterName, a->Description, a->Type, a->Index, a->IpAddressList.IpAddress.String,
                 a->GatewayList.IpAddress.String, a->DhcpEnabled, a->DhcpServer.IpAddress.String,
                 (long) a->LeaseObtained, (long) a->LeaseExpires);
    }
    n = sizeof ibuf;
    if (GetIfTable(t, &n, FALSE) != NO_ERROR) { if (!brief) nlog("link: no interface table"); return; }
    for (DWORD i = 0; i < t->dwNumEntries; i++) {
        MIB_IFROW *r = &t->table[i];
        if (r->dwType == 24) continue;                     /* loopback */
        if (brief) o += snprintf(line + o, sizeof line - o, "if %lu: status %lu in %lu out %lu errors %lu/%lu discards %lu/%lu; ",
                                 r->dwIndex, r->dwOperStatus, r->dwInOctets, r->dwOutOctets, r->dwInErrors, r->dwOutErrors,
                                 r->dwInDiscards, r->dwOutDiscards);
        else nlog("link: interface %lu '%.60s' type %lu mtu %lu speed %lu bit/s status %lu, in %lu out %lu bytes", r->dwIndex,
                  (char *) r->bDescr, r->dwType, r->dwMtu, r->dwSpeed, r->dwOperStatus, r->dwInOctets, r->dwOutOctets);
    }
    if (brief && o) nlog("link: %s", line);
}

static DWORD WINAPI watcher(LPVOID arg)
{
    char last[400] = "";
    HMODULE core = GetModuleHandleW(L"coredll.dll");
    DWORD last_in = 0, last_tick = 0;
    int ticks = 0;
    (void) arg;
    ras_enum = (enum_conn_fn) GetProcAddressW(core, L"RasEnumConnections");
    ras_status = (status_fn) GetProcAddressW(core, L"RasGetConnectStatus");
    ras_entries = (enum_entries_fn) GetProcAddressW(core, L"RasEnumEntries");
    ras_devconfig = (devconfig_fn) GetProcAddressW(core, L"RasGetEntryDevConfig");
    ras_stats = (stats_fn) GetProcAddressW(core, L"RasGetLinkStatistics");
    nlog("link: RAS functions: connections %d status %d entries %d settings %d counters %d", ras_enum != NULL, ras_status != NULL,
         ras_entries != NULL, ras_devconfig != NULL, ras_stats != NULL);
    describe_entries();
    for (;; ticks++) {
        char now[400] = "", host[64] = "";
        static union { ce_rasconn c[4]; BYTE raw[4 * 128]; } conns;
        DWORD size = sizeof conns, count = 0, err = 1;
        int o = 0;
        memset(&conns, 0, sizeof conns);
        conns.c[0].size = sizeof conns.c[0];
        if (ras_enum) err = ras_enum(&conns, &size, &count);
        if (err) o += snprintf(now + o, sizeof now - o, "dial-up: result %lu; ", err);
        else if (!count) o += snprintf(now + o, sizeof now - o, "dial-up: not connected; ");
        for (DWORD i = 0; !err && i < count && i < 4; i++) {
            union { ce_rasstatus s; BYTE raw[256]; } st;
            union { ce_rasstats s; BYTE raw[128]; } stats;
            DWORD e2;
            memset(&st, 0, sizeof st);
            st.s.size = sizeof st.s;
            e2 = ras_status ? ras_status(conns.c[i].h, &st) : 1;
            o += snprintf(now + o, sizeof now - o, "dial-up '%ls': state %lu result %lu device '%ls' (%ls); ", conns.c[i].entry,
                          st.s.state, e2 ? e2 : st.s.error, st.s.devname, st.s.devtype);
            memset(&stats, 0, sizeof stats);
            stats.s.size = sizeof stats.s;
            /* the counters every 10 s while data flows: bytes in, and the rate since the last line */
            if (ras_stats && ticks % 5 == 0 && ras_stats(conns.c[i].h, &stats) == 0 && stats.s.bytes_in != last_in) {
                DWORD t = GetTickCount();
                nlog("link: '%ls' reports %lu bit/s; in %lu bytes (%lu B/s since the last line), out %lu; errors crc %lu framing %lu overrun %lu %lu",
                     conns.c[i].entry, stats.s.bps, stats.s.bytes_in,
                     last_tick && t != last_tick ? (stats.s.bytes_in - last_in) * 1000 / (t - last_tick) : 0, stats.s.bytes_out,
                     stats.s.crc, stats.s.framing, stats.s.overrun, stats.s.buffer_overrun);
                last_in = stats.s.bytes_in; last_tick = t;
            }
        }
        if (gethostname(host, sizeof host) == 0) {
            struct hostent *he = gethostbyname(host);
            o += snprintf(now + o, sizeof now - o, "addresses:");
            for (int i = 0; he && he->h_addr_list[i] && i < 6 && o < (int) sizeof now - 20; i++) {
                struct in_addr a;
                memcpy(&a, he->h_addr_list[i], 4);
                o += snprintf(now + o, sizeof now - o, " %s", inet_ntoa(a));
            }
        }
        if (strcmp(now, last)) { nlog("link: %s", now); strcpy(last, now); describe_adapters(0); }
        else if (ticks % 5 == 0) describe_adapters(1);      /* every 10 s */
        battery(ticks % 30 == 0);
        Sleep(2000);
    }
    return 0;
}

/* ---- the adapter's window setting ---------------------------------------------
 * The phone's internet arrives on the adapter of the driver behind SMS1:. The
 * unit's own software has a call (SetTCPWindowSize in WolfSpecial.dll) that
 * sends that driver control code 0x80132000 with the 16-bit value 300. What
 * the value means is not documented; if it is a number of bytes per round
 * trip it would explain the 1.35 KB/s the link gives. link_window sets
 * another value at start, link_window_test=1 measures a download with several
 * values and keeps the fastest. */
static int window_set(int value)
{
    HANDLE h = CreateFileW(L"SMS1:", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    unsigned short v = (unsigned short) value;
    DWORD got = 0, err;
    BOOL ok;
    if (h == INVALID_HANDLE_VALUE) h = CreateFileW(L"SMS1:", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { nlog("window: cannot open SMS1: (error %lu)", GetLastError()); return 0; }
    ok = DeviceIoControl(h, 0x80132000, &v, sizeof v, NULL, 0, &got, NULL);
    err = GetLastError();
    CloseHandle(h);
    nlog("window: set to %d: %s (error %lu)", value, ok ? "accepted" : "refused", ok ? 0 : err);
    return ok;
}

/* one download of the test address; bytes per second on the wire, 0 on failure */
static int window_measure(const char *label)
{
    http_resp_t r;
    DWORD t0 = GetTickCount(), ms;
    int wire, rate;
    memset(&r, 0, sizeof r);
    if (http_get(cfg.traffic_url, &r) != 0 || r.status != 200) {
        nlog("window: %s: download failed (status %d)", label, r.status);
        free(r.body);
        return 0;
    }
    ms = GetTickCount() - t0;
    wire = r.packed ? r.packed : r.len;
    rate = ms ? (int) ((double) wire * 1000 / ms) : 0;
    nlog("window: %s: %d bytes in %lu ms, %d bytes/s", label, wire, ms, rate);
    free(r.body);
    return rate;
}

static DWORD WINAPI window_test(LPVOID arg)
{
    /* larger values were tried once (19200, 65535): no download completed with them */
    static const int values[] = { 300, 1200, 4800 };
    int best = 0, best_rate, base;
    char label[32];
    (void) arg;
    /* the traffic refresh and tile downloads wait from the start: they would share the link */
    InterlockedIncrement(&net_urgent);
    /* wait for the link: up to two minutes for a first good answer */
    for (int i = 0; i < 120 && !net_last_ok; i++) Sleep(1000);
    if (!cfg.traffic_url[0]) { nlog("window: no traffic_url to measure with"); InterlockedDecrement(&net_urgent); return 0; }
    window_measure("warm-up, with the handshake");
    base = window_measure("as found");
    best_rate = base + base / 5;                    /* a fifth faster or it is noise */
    for (int i = 0; i < 3; i++) {
        int rate;
        if (!window_set(values[i])) break;
        Sleep(500);
        snprintf(label, sizeof label, "value %d", values[i]);
        rate = window_measure(label);
        if (rate > best_rate) { best_rate = rate; best = values[i]; }
    }
    if (best) { window_set(best); nlog("window: fastest was %d with %d bytes/s (as found: %d)", best, best_rate, base); }
    else { window_set(300); nlog("window: nothing was clearly faster than as found (%d bytes/s), back to 300", base); }
    InterlockedDecrement(&net_urgent);
    return 0;
}

void link_init(void)
{
    CloseHandle(CreateThread(NULL, 0, watcher, NULL, 0, NULL));
    if (cfg.link_window_test) CloseHandle(CreateThread(NULL, 0, window_test, NULL, 0, NULL));
    else if (cfg.link_window > 0) window_set(cfg.link_window);
}
