/*
 * acspy: transparent UDP proxy that logs AppCom traffic between the VW apps.
 *
 *   acspy.exe 27111:27011 [27117:27017 ...]
 *
 * Each LPORT:RPORT pair listens on 127.0.0.1:LPORT and forwards datagrams to
 * 127.0.0.1:RPORT; whatever comes back from RPORT goes to the last sender.
 * Point an app at LPORT by editing the <Port> of the target in that app's
 * NgAppCom.xml. Every datagram is hex-dumped to \acspy.log and the kernel
 * debug output (ACSPY: lines in the emulator's serial.log).
 */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static CRITICAL_SECTION g_lock;
static FILE *g_log;   /* opened per dump so the file can be fetched while running */

static void dump(const char *tag, const unsigned char *d, int n)
{
    char line[200];
    EnterCriticalSection(&g_lock);
    g_log = _wfopen(L"\\acspy.log", L"a");
    snprintf(line, sizeof line, "%s %d bytes @%lu", tag, n, GetTickCount());
    { wchar_t w[220]; wsprintfW(w, L"ACSPY: %hs", line); OutputDebugStringW(w); }
    if (g_log) fprintf(g_log, "%s\n", line);
    for (int off = 0; off < n && off < 2048; off += 16) {
        char *p = line;
        p += sprintf(p, "  %04x ", off);
        for (int i = 0; i < 16; i++)
            p += (off + i < n) ? sprintf(p, "%02x ", d[off + i]) : sprintf(p, "   ");
        *p++ = ' ';
        for (int i = 0; i < 16 && off + i < n; i++)
            *p++ = (d[off + i] >= 32 && d[off + i] < 127) ? d[off + i] : '.';
        *p = 0;
        if (g_log) fprintf(g_log, "%s\n", line);
    }
    if (g_log) { fclose(g_log); g_log = NULL; }
    LeaveCriticalSection(&g_lock);
}

typedef struct { int lport, rport; } map_t;

static DWORD WINAPI worker(LPVOID arg)
{
    map_t *m = (map_t *) arg;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in me, target, client, from;
    memset(&me, 0, sizeof me); me.sin_family = AF_INET; me.sin_port = htons((u_short) m->lport);
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *) &me, sizeof me) != 0) {
        char msg[80]; snprintf(msg, sizeof msg, "bind %d failed: %d", m->lport, WSAGetLastError());
        dump(msg, NULL, 0); return 1;
    }
    memset(&target, 0, sizeof target); target.sin_family = AF_INET; target.sin_port = htons((u_short) m->rport);
    target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    memset(&client, 0, sizeof client);
    static unsigned char buf[65536];
    char tag[64];
    for (;;) {
        int fl = sizeof from;
        int n = recvfrom(s, (char *) buf, sizeof buf, 0, (struct sockaddr *) &from, &fl);
        if (n < 0) { snprintf(tag, sizeof tag, "recvfrom(%d) error %d", m->lport, WSAGetLastError()); dump(tag, NULL, 0); Sleep(100); continue; }
        if (ntohs(from.sin_port) == m->rport) {          /* answer from the target */
            snprintf(tag, sizeof tag, "%d <- %d (reply)", m->lport, m->rport);
            dump(tag, buf, n);
            if (client.sin_port) sendto(s, (const char *) buf, n, 0, (struct sockaddr *) &client, sizeof client);
        } else {
            client = from;
            snprintf(tag, sizeof tag, "%d -> %d (from port %d)", m->lport, m->rport, ntohs(from.sin_port));
            dump(tag, buf, n);
            sendto(s, (const char *) buf, n, 0, (struct sockaddr *) &target, sizeof target);
        }
    }
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdline, int show)
{
    (void) hInst; (void) hPrev; (void) show;
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    InitializeCriticalSection(&g_lock);
    static map_t maps[8];
    int nmaps = 0;
    wchar_t *p = cmdline;
    while (p && *p && nmaps < 8) {
        while (*p == L' ') p++;
        if (!*p) break;
        maps[nmaps].lport = (int) wcstol(p, &p, 10);
        if (*p == L':') maps[nmaps].rport = (int) wcstol(p + 1, &p, 10);
        if (maps[nmaps].lport && maps[nmaps].rport) {
            char tag[64]; snprintf(tag, sizeof tag, "proxy %d -> %d", maps[nmaps].lport, maps[nmaps].rport);
            dump(tag, NULL, 0);
            CreateThread(NULL, 0, worker, &maps[nmaps], 0, NULL);
            nmaps++;
        }
        while (*p && *p != L' ') p++;
    }
    if (!nmaps) { MessageBoxW(NULL, L"usage: acspy.exe LPORT:RPORT [LPORT:RPORT ...]", L"acspy", MB_OK); return 2; }
    Sleep(INFINITE);
    return 0;
}
