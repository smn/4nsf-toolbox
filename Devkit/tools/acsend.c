/*
 * acsend: send one AppCom message (the VW apps' UDP IPC) from the command line.
 *
 *   acsend.exe PORT FROMPORT MSGID [field ...]
 *   FROMPORT is only written into the header (the receiver routes answers by
 *   it); pick the port of the application you are impersonating.
 *     i:123        Int (type 8)
 *     s:text       string as UTF-8 bytes, Binary (type 6); '+' stands for a space
 *     w:text       string as UTF-16LE, Binary (type 6); '+' stands for a space
 *     _            empty Binary
 *     [ ... ]      nested List (type 4); spaces around the brackets
 *   e.g.  acsend.exe 27011 27015 12 [ i:1 s:Name s:Street s:12 s:10115 s:Berlin s:DEU _ ]
 *
 * Wire format (see Devkit/tools/acdecode.py): u32 ticket=0, u32 fromport,
 * List[ Int(msgid), fields... ]; Binary = u32 len, bytes, zero padding to a
 * multiple of 4. Fields are put directly into that list;
 * use [ ] when the receiver expects a single nested list. Prints the bytes
 * sent to the kernel log (ACSEND:) and exits 0 on success.
 */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static unsigned char buf[65536];
static int len;

static void put32(unsigned v) { buf[len++] = v; buf[len++] = v >> 8; buf[len++] = v >> 16; buf[len++] = v >> 24; }

/* parse tokens from *pp until ']' or end; returns number of elements written */
static int build(wchar_t **pp, int depth)
{
    int count = 0;
    for (;;) {
        wchar_t *p = *pp;
        while (*p == L' ') p++;
        if (!*p) { *pp = p; return count; }
        if (*p == L']') { *pp = p + 1; return count; }
        wchar_t *end = p;
        while (*end && *end != L' ') end++;
        int n = (int) (end - p);
        if (n == 1 && p[0] == L'[') {
            *pp = end;
            int at = len;
            put32(4); put32(0);
            int items = build(pp, depth + 1);
            buf[at + 4] = items; buf[at + 5] = items >> 8; buf[at + 6] = items >> 16; buf[at + 7] = items >> 24;
            count++;
            continue;
        }
        if (n == 1 && p[0] == L'_') { put32(6); put32(0); }
        else if (n > 2 && p[0] == L'i' && p[1] == L':') { put32(8); put32((unsigned) wcstol(p + 2, NULL, 0)); }
        else if (n > 2 && (p[0] == L's' || p[0] == L'w') && p[1] == L':') {
            for (int k = 2; k < n; k++) if (p[k] == L'+') p[k] = L' ';
            put32(6);
            int m;
            if (p[0] == L's') {
                m = WideCharToMultiByte(CP_UTF8, 0, p + 2, n - 2, (char *) buf + len + 4, 4096, NULL, NULL);
                put32(m); len += m;
            } else {
                m = (n - 2) * 2;
                put32(m); memcpy(buf + len, p + 2, m); len += m;
            }
            while (len & 3) buf[len++] = 0;      /* pad to a multiple of 4 */
        } else {
            wchar_t msg[200]; wsprintfW(msg, L"ACSEND: bad token '%.*s'", n, p); OutputDebugStringW(msg);
            exit(2);
        }
        count++;
        *pp = end;
    }
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdline, int show)
{
    (void) hInst; (void) hPrev; (void) show;
    wchar_t *p = cmdline;
    int port = (int) wcstol(p, &p, 10);
    int from = (int) wcstol(p, &p, 10);
    int id = (int) wcstol(p, &p, 10);
    if (!port || !id) { MessageBoxW(NULL, L"usage: acsend.exe PORT FROMPORT MSGID [i:N s:text w:text _ [ ... ]]", L"acsend", MB_OK); return 2; }
    len = 0;
    put32(0); put32(from);
    put32(4); int countpos = len; put32(0);
    put32(8); put32(id);
    int items = 1 + build(&p, 0);
    buf[countpos] = items; buf[countpos + 1] = items >> 8;

    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons((u_short) port); sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = sendto(s, (const char *) buf, len, 0, (struct sockaddr *) &sa, sizeof sa);
    wchar_t msg[300]; wsprintfW(msg, L"ACSEND: id %d to port %d from %d: %d bytes -> %d (err %d)", id, port, from, len, rc, WSAGetLastError());
    OutputDebugStringW(msg);
    Sleep(500);          /* CE drops a loopback datagram if the socket closes at once */
    closesocket(s);
    return rc == len ? 0 : 1;
}
