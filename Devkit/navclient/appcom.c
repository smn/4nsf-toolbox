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

static void datagram(const unsigned char *d, int len)
{
    rd_t r = { d + 8, d + len };
    unsigned type, count;
    int id = 0, action = -1, iv;
    char s[7][96], tmp[8];
    if (len < 24) return;
    if (!u32(&r, &type) || type != 4 || !u32(&r, &count)) return;
    if (field(&r, &id, tmp, sizeof tmp) != 8) return;
    if (id != 12) { nlog("appcom: message %d ignored", id); return; }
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

void appcom_init(HWND notify)
{
    g_notify = notify;
    if (cfg.appcom_port > 0) CloseHandle(CreateThread(NULL, 0, listener, NULL, 0, NULL));
}
