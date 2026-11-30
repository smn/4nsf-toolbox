/*
 * appcom.c: take destinations from the VW applications. The phone app sends
 * AppCom message 12 (docs/appcom.md) when the user picks "Start navigation"
 * for a contact; anything that can send that datagram to our port gets the
 * address geocoded and routed here:
 *   [12, [action, name, street, number, city, postal code, country, region]]
 * Action 0 starts navigation; the others are ignored.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"

static HWND g_notify;

typedef struct { const unsigned char *p, *end; } rd_t;

static int u32(rd_t *r, unsigned *v)
{
    if (r->end - r->p < 4) return 0;
    *v = r->p[0] | (r->p[1] << 8) | (r->p[2] << 16) | ((unsigned) r->p[3] << 24);
    r->p += 4;
    return 1;
}

/* read an Int or a Binary; returns the type (8 or 6), 0 on anything else */
static int field(rd_t *r, int *ival, char *sval, int n)
{
    unsigned type, len;
    if (!u32(r, &type)) return 0;
    if (type == 8) { unsigned v; if (!u32(r, &v)) return 0; *ival = (int) v; return 8; }
    if (type == 6) {
        if (!u32(r, &len) || (unsigned) (r->end - r->p) < len) return 0;
        unsigned take = len < (unsigned) n - 1 ? len : (unsigned) n - 1;
        memcpy(sval, r->p, take); sval[take] = 0;
        r->p += (len + 3) & ~3u;
        return 6;
    }
    return 0;
}

/* print a variant tree (docs/appcom.md) into out: lists as [..], strings quoted,
 * ints plain, and the raw bytes of anything of a type we have not met yet */
static void dump(rd_t *r, char *out, int n, int depth)
{
    unsigned type, v, len;
    int o = (int) strlen(out);
    if (o > n - 40 || depth > 6 || !u32(r, &type)) return;
    if (type == 4) {
        if (!u32(r, &v)) return;
        strcat(out, "[");
        for (unsigned i = 0; i < v && i < 64 && r->p < r->end; i++) {
            if (i) strcat(out, ", ");
            dump(r, out, n, depth + 1);
            if ((int) strlen(out) > n - 40) break;
        }
        strcat(out, "]");
    } else if (type == 8) {
        if (u32(r, &v)) snprintf(out + o, n - o, "%d", (int) v);
    } else if (type == 6) {
        if (!u32(r, &len) || (unsigned) (r->end - r->p) < len) return;
        out[o++] = '"';
        for (unsigned i = 0; i < len && o < n - 8; i++) {
            unsigned char c = r->p[i];
            if (c >= 32 && c < 127) out[o++] = (char) c;
            else o += snprintf(out + o, n - o, "\\x%02x", c);
        }
        out[o++] = '"'; out[o] = 0;
        r->p += (len + 3) & ~3u;
    } else if (type == 7) {
        double dv;
        if (r->end - r->p < 8) return;
        memcpy(&dv, r->p, 8); r->p += 8;
        snprintf(out + o, n - o, "%.6f", dv);
    } else {
        /* unknown type: its size is unknown too, so show what is left and stop */
        o += snprintf(out + o, n - o, "<type %u:", type);
        while (r->p < r->end && o < n - 8) o += snprintf(out + o, n - o, " %02x", *r->p++);
        strcat(out, ">");
        r->p = r->end;
    }
}

/* log the first few messages of every id in full, then one in a hundred */
static void log_unknown(int id, const unsigned char *d, int len)
{
    static struct { int id; unsigned n; } seen[64];
    static char out[640];
    rd_t r = { d + 8, d + len };
    int i;
    for (i = 0; i < 63 && seen[i].n && seen[i].id != id; i++) {}
    seen[i].id = id;
    if (seen[i].n++ >= 8 && seen[i].n % 100) return;
    out[0] = 0;
    dump(&r, out, sizeof out, 0);
    nlog("appcom: from port %u, %d bytes, #%u: %s", d[4] | (d[5] << 8), len, seen[i].n, out);
}

static void datagram(const unsigned char *d, int len)
{
    rd_t r = { d + 8, d + len };
    unsigned type, count;
    int id = 0, action = -1, iv;
    char s[7][96], tmp[8];
    if (len < 20) return;
    if (!u32(&r, &type) || type != 4 || !u32(&r, &count)) return;
    if (field(&r, &id, tmp, sizeof tmp) != 8) return;
    if (id == 11012 || id == 11011) {
        /* Navigon, once a second, seen on a device:
         *   [11012, [Double(longitude), Double(latitude), Bin(country, UTF-16)]]
         *   [11011, [Int(speed, km/h), Int(speed limit, -1 unknown), Int, Int, Bin(country)]]
         * type 7 is an 8-byte double */
        rd_t q = r;
        unsigned t7;
        log_unknown(id, d, len);
        if (!u32(&q, &type) || type != 4 || !u32(&q, &count)) return;
        if (id == 11011) {
            int limit = 0;
            if (field(&q, &iv, tmp, sizeof tmp) != 8) return;
            if (field(&q, &limit, tmp, sizeof tmp) != 8) limit = 0;
            gps_feed_speed(iv, limit);
            return;
        }
        {
            double lon, lat;
            if (!u32(&q, &t7) || t7 != 7 || q.end - q.p < 8) return;
            memcpy(&lon, q.p, 8); q.p += 8;
            if (!u32(&q, &t7) || t7 != 7 || q.end - q.p < 8) return;
            memcpy(&lat, q.p, 8);
            gps_feed_position(lat, lon);
        }
        return;
    }
    if (id != 12) { log_unknown(id, d, len); return; }
    if (!u32(&r, &type) || type != 4 || !u32(&r, &count)) return;
    if (field(&r, &action, tmp, sizeof tmp) != 8) return;
    memset(s, 0, sizeof s);
    for (int i = 0; i < 7; i++)
        if (field(&r, &iv, s[i], sizeof s[i]) != 6) break;
    nlog("appcom: message 12 action %d: '%s' '%s' '%s' '%s' '%s' '%s'", action, s[0], s[1], s[2], s[3], s[4], s[5]);
    if (action != 0) return;
    {
        dest_t *dst = calloc(1, sizeof *dst);
        /* street number, postal code city, country */
        snprintf(dst->query, sizeof dst->query, "%s%s%s%s%s%s%s%s%s", s[1], s[2][0] ? " " : "", s[2],
                 (s[1][0] || s[2][0]) && (s[3][0] || s[4][0]) ? ", " : "", s[4], s[4][0] && s[3][0] ? " " : "", s[3],
                 s[5][0] ? ", " : "", s[5]);
        strncpy(dst->name, s[0], sizeof dst->name - 1);
        PostMessageW(g_notify, WM_APP_DEST, 0, (LPARAM) dst);
    }
}

static DWORD WINAPI listener(LPVOID arg)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa;
    static unsigned char buf[8192];
    (void) arg;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons((u_short) cfg.appcom_port); sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *) &sa, sizeof sa) != 0) {
        nlog("appcom: cannot bind UDP %d (%d)", cfg.appcom_port, WSAGetLastError());
        return 1;
    }
    nlog("appcom: listening on UDP %d", cfg.appcom_port);
    for (;;) {
        int n = recvfrom(s, (char *) buf, sizeof buf, 0, NULL, NULL);
        if (n > 0) datagram(buf, n);
        else Sleep(200);
    }
}

/* Docked, the unit is heard through the car radio, and the radio plays it only
 * when the VW menu asks for that. The menu does so for whoever announces a
 * sound with message 29 to the group Volume:
 *   [29, [priority, sound type, released, -1, -1]]
 * Sound type 2 is navigation advice: the radio lowers its own source while it
 * lasts. The receivers keep one entry per priority (lower wins); Navigon uses
 * 4, the media player 5, a phone call 1. The members of the group are
 * Navigon, the phone app, the menu, the media player and the picture viewer. */
void appcom_sound(int released)
{
    static const unsigned short group[] = { 27011, 27015, 27017, 27018, 27019 };
    static SOCKET s = INVALID_SOCKET;
    unsigned v[] = { 0, (unsigned) cfg.appcom_port, 4, 2, 8, 29, 4, 5,
                     8, (unsigned) cfg.audio_claim, 8, 2, 8, (unsigned) released, 8, 0xFFFFFFFFu, 8, 0xFFFFFFFFu };
    struct sockaddr_in to;
    if (cfg.audio_claim <= 0) return;
    if (s == INVALID_SOCKET) s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCKET) return;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET; to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (int i = 0; i < 5; i++) {
        to.sin_port = htons(group[i]);
        sendto(s, (const char *) v, sizeof v, 0, (struct sockaddr *) &to, sizeof to);
    }
}

void appcom_init(HWND notify)
{
    g_notify = notify;
    if (cfg.appcom_port > 0) CloseHandle(CreateThread(NULL, 0, listener, NULL, 0, NULL));
}
